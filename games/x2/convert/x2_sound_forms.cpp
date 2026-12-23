/* Episode II's editable forms of sound (x2_sound_forms.h).
 *
 * A sample bank: a 24-byte header ("VSFp", 0x10, the sample count at 0x08, the bytes of sample data
 * at 0x0C), then for each sample a 40-byte record (the rate at 0x08, the root key at 0x0A, the pitch
 * at 0x0C, the bytes of its data at 0x14, a name of 16 bytes at 0x18) directly followed by its data:
 * the blocks up to the end block, a closing block and sometimes more. Sample 0 and the samples named
 * "-- no sample --" are placeholders whose data is no sound (port/x2_sound_bank.c). The pitch is the
 * rate in units of 48000 / 4096, rounded down, which the driver plays (x2_sound.c).
 *
 * The driver places a bank in sound memory at an address of the game's table or at the first free
 * place at a multiple of 256 bytes, beside the other banks the game holds at the same time, so a bank
 * keeps to the room of its original: its sample data rounded up to 256 bytes.
 *
 * An ADX stream: a big-endian header, frames of 18 bytes of each channel in turn, an end mark 0x8001
 * with the size of what follows it (port/x2_sound_adx.c). A header of version 4 that reaches 0x38
 * holds the loop: whether there is one at 0x24, its first sample at 0x28 and the byte of its frame at
 * 0x2C, the sample after its last at 0x30 and the byte after its last frame at 0x34. */
#include "x2_sound_forms.h"

#include "engine/zgc_form_place.h"
#include "engine/zgc_sound.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

namespace x2 {

namespace {

constexpr size_t kVsfHeader = 0x18;
constexpr size_t kVsfRecord = 40;
constexpr size_t kVsfRate = 0x08;
constexpr size_t kVsfPitch = 0x0C;
constexpr size_t kVsfSize = 0x14;
constexpr size_t kVsfName = 0x18;
constexpr uint32_t kVsfRateMax = 0xFFFF;
constexpr uint32_t kPlacementAlign = 0x100;
constexpr uint32_t kOutputRate = 48000;
constexpr uint32_t kPitchUnity = 0x1000;
const char kPlaceholderName[] = "-- no sample --";

constexpr size_t kPrjChunkHeader = 8;
constexpr size_t kPrjLayerBytes = 0x10;

constexpr uint16_t kAdxSignature = 0x8000;
constexpr size_t kAdxMinHeader = 0x14;
constexpr size_t kAdxLoopHeaderEnd = 0x38;
constexpr size_t kAdxNewLoopHeader = 0x40;
constexpr size_t kAdxSector = 0x800;

uint16_t get_u16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | p[1] << 8);
}

uint32_t get_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

void set_u16(uint8_t *p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value);
    p[1] = static_cast<uint8_t>(value >> 8);
}

void set_u32(uint8_t *p, uint32_t value) {
    for (int i = 0; i < 4; i++)
        p[i] = static_cast<uint8_t>(value >> (8 * i));
}

uint16_t be16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] << 8 | p[1]);
}

uint32_t be32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 |
           p[3];
}

void set_be16(uint8_t *p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value >> 8);
    p[1] = static_cast<uint8_t>(value);
}

void set_be32(uint8_t *p, uint32_t value) {
    for (int i = 0; i < 4; i++)
        p[i] = static_cast<uint8_t>(value >> (24 - 8 * i));
}

std::string lower_text(std::string text) {
    for (char &c : text)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return text;
}

bool ends_with(const std::string &text, const char *suffix) {
    const size_t n = std::strlen(suffix);
    return text.size() >= n && text.compare(text.size() - n, n, suffix) == 0;
}

std::string two_digits(size_t n) {
    char text[16];
    std::snprintf(text, sizeof(text), "%02zu", n);
    return text;
}

/* ---- Sample banks ---- */

struct VsfSample {
    size_t record = 0; /* where the record starts */
    uint32_t rate = 0, pitch = 0, size = 0;
    std::string name;
    bool placeholder = false;
};

bool vsf_parse(const uint8_t *data, size_t size, std::vector<VsfSample> &out, std::string &error) {
    out.clear();
    if (size < kVsfHeader || std::memcmp(data, "VSFp", 4) != 0) {
        error = "it is not a sample bank";
        return false;
    }
    const uint32_t count = get_u32(data + 0x08);
    size_t at = kVsfHeader;
    for (uint32_t i = 0; i < count; i++) {
        if (at + kVsfRecord > size || get_u32(data + at + kVsfSize) > size - at - kVsfRecord) {
            error = "sample " + std::to_string(i) + " does not lie in the file";
            return false;
        }
        VsfSample s;
        s.record = at;
        s.rate = get_u16(data + at + kVsfRate);
        s.pitch = get_u32(data + at + kVsfPitch);
        s.size = get_u32(data + at + kVsfSize);
        const char *name = reinterpret_cast<const char *>(data + at + kVsfName);
        s.name.assign(name, strnlen(name, 16));
        s.placeholder = i == 0 || s.name.rfind(kPlaceholderName, 0) == 0;
        out.push_back(s);
        at += kVsfRecord + s.size;
    }
    return true;
}

/* The keys of the project beside a bank that play each sample. */
std::vector<std::string> vsf_players(ZfsSystem *files, const std::string &path, size_t samples) {
    std::vector<std::string> players(samples);
    if (!files || !ends_with(lower_text(path), ".vsf"))
        return players;
    const std::string project = path.substr(0, path.size() - 4) + ".prj";
    ZfsFile *file = zfs_open(files, project.c_str());
    if (!file)
        return players;
    std::vector<uint8_t> data(static_cast<size_t>(std::max<int64_t>(zfs_size(file), 0)));
    const bool read = zfs_read(file, 0, data.data(), static_cast<int64_t>(data.size())) == Z_OK;
    zfs_close(file);
    if (!read || data.size() < kPrjChunkHeader || std::memcmp(data.data(), "PRJp", 4) != 0)
        return players;
    const size_t keys = kPrjChunkHeader + get_u32(data.data() + 4);
    if (keys + kPrjChunkHeader + 8 > data.size() || std::memcmp(data.data() + keys, "KEYp", 4) != 0)
        return players;
    const uint32_t key_count = get_u32(data.data() + keys + 8);
    const uint32_t entry = get_u32(data.data() + keys + 12);
    for (uint32_t k = 0; k < key_count; k++) {
        const size_t at = keys + 16 + static_cast<size_t>(k) * entry;
        if (entry < 2 * kPrjLayerBytes || at + entry > data.size())
            break;
        for (int layer = 0; layer < 2; layer++) {
            const uint32_t sample = get_u16(data.data() + at + layer * kPrjLayerBytes);
            if ((layer == 1 && sample == 0) || sample >= samples)
                continue;
            std::string &text = players[sample];
            text += (text.empty() ? "key " : ", key ") + std::to_string(k) + (layer ? " (layer 2)" : "");
        }
    }
    return players;
}

int vsf_export(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size, const SoundFormWriter &form,
               std::string &error) {
    std::vector<VsfSample> samples;
    std::string why;
    if (!vsf_parse(data, size, samples, why)) {
        error = path + ": " + why;
        return Z_ERROR_FORMAT;
    }
    const std::vector<std::string> players = vsf_players(files, path, samples.size());
    const uint32_t total = get_u32(data + 0x0C);
    std::string index = "# " + path + ": " + std::to_string(samples.size()) + " samples, " + std::to_string(total) +
                        " bytes of sample data, room for " +
                        std::to_string((total + kPlacementAlign - 1) / kPlacementAlign * kPlacementAlign) +
                        " bytes\n# sample  file  rate  loop (start-end in samples)  name  played by\n";
    int count = 0;
    for (size_t i = 0; i < samples.size(); i++) {
        const VsfSample &s = samples[i];
        std::string line = two_digits(i) + "  ";
        zgc::AdpcmSample sample;
        if (s.placeholder) {
            line += "-  a placeholder that plays nothing";
        } else if (!zgc::adpcm_sample_read(data + s.record + kVsfRecord, s.size, sample)) {
            line += "-  its data has no end block";
        } else {
            zgc::Sound sound;
            sound.rate = s.rate;
            sound.channels = 1;
            zgc::adpcm_sample_decode(sample, sound.samples);
            if (sample.looped) {
                sound.looped = true;
                sound.loop_start = static_cast<uint32_t>(sample.loop_block * zgc::kAdpcmBlockSamples);
                sound.loop_end = static_cast<uint32_t>(sound.frames());
            }
            std::vector<uint8_t> wav;
            zgc::wav_write(sound, wav);
            const std::string name = two_digits(i) + ".wav";
            form(name, wav);
            count++;
            line += name + "  " + std::to_string(s.rate) + "  " +
                    (sound.looped ? std::to_string(sound.loop_start) + "-" + std::to_string(sound.loop_end)
                                  : std::string("none"));
        }
        line += "  " + (s.name.empty() ? std::string("-") : s.name) + "  " +
                (players[i].empty() ? std::string("-") : players[i]);
        index += line + "\n";
    }
    form("index.txt", std::vector<uint8_t>(index.begin(), index.end()));
    return count + 1;
}

int vsf_import(const std::string &path, const uint8_t *data, size_t size,
               const std::map<std::string, const ZGameFormFile *> &wavs, std::vector<uint8_t> &out,
               std::string &error) {
    std::vector<VsfSample> samples;
    std::string why;
    if (!vsf_parse(data, size, samples, why)) {
        error = path + ": " + why;
        return Z_ERROR_FORMAT;
    }
    std::map<size_t, const ZGameFormFile *> edits;
    for (const auto &w : wavs) {
        const std::string &name = w.first;
        size_t n = 0, digits = 0;
        while (digits < name.size() && name[digits] >= '0' && name[digits] <= '9')
            n = n * 10 + static_cast<size_t>(name[digits++] - '0');
        if (digits < 2 || name.substr(digits) != ".wav")
            continue;
        const std::string where = zgc::form_place(path, name);
        if (n >= samples.size()) {
            error = where + ": the bank has no sample " + two_digits(n) + " (it has " + std::to_string(samples.size()) +
                    ")";
            return Z_ERROR_FORMAT;
        }
        if (samples[n].placeholder) {
            error = where + ": sample " + two_digits(n) + " is a placeholder, which the driver never plays";
            return Z_ERROR_FORMAT;
        }
        edits[n] = w.second;
    }
    if (edits.empty())
        return Z_ERROR_UNSUPPORTED;
    out.assign(data, data + kVsfHeader);
    bool changed = false;
    uint32_t total = 0;
    for (size_t i = 0; i < samples.size(); i++) {
        const VsfSample &s = samples[i];
        const uint8_t *record = data + s.record;
        const uint8_t *body = record + kVsfRecord;
        const size_t at = out.size();
        out.insert(out.end(), record, record + kVsfRecord);
        auto edit = edits.find(i);
        zgc::AdpcmSample sample;
        if (edit == edits.end()) {
            out.insert(out.end(), body, body + s.size);
            total += s.size;
            continue;
        }
        const std::string where = zgc::form_place(path, two_digits(i) + ".wav");
        if (!zgc::adpcm_sample_read(body, s.size, sample)) {
            error = where + ": the original sample has no end block, so it cannot be replaced";
            return Z_ERROR_FORMAT;
        }
        zgc::Sound sound;
        if (!zgc::wav_read(edit->second->data, edit->second->size, sound, why)) {
            error = where + ": " + why;
            return Z_ERROR_FORMAT;
        }
        if (sound.rate != s.rate) {
            if (sound.rate > kVsfRateMax) {
                error = where + ": its rate of " + std::to_string(sound.rate) +
                        " Hz is above the highest a sample's record holds, " + std::to_string(kVsfRateMax) + " Hz";
                return Z_ERROR_FORMAT;
            }
            const bool plain = s.rate != 0 && s.pitch == s.rate * kPitchUnity / kOutputRate;
            const uint32_t pitch = plain || s.rate == 0
                                       ? sound.rate * kPitchUnity / kOutputRate
                                       : static_cast<uint32_t>(static_cast<uint64_t>(s.pitch) * sound.rate / s.rate);
            set_u16(out.data() + at + kVsfRate, sound.rate);
            set_u32(out.data() + at + kVsfPitch, pitch);
            changed = true;
        }
        std::vector<int16_t> pcm;
        zgc::adpcm_sample_decode(sample, pcm);
        if (zgc::adpcm_sample_same(sample, pcm, sound)) {
            out.insert(out.end(), body, body + s.size);
            total += s.size;
            continue;
        }
        zgc::AdpcmSample edited;
        if (!zgc::adpcm_sample_encode(sample, pcm, sound, edited, why)) {
            error = where + ": " + why;
            return Z_ERROR_FORMAT;
        }
        const size_t bytes = edited.blocks.size() + (s.size - sample.blocks.size());
        out.insert(out.end(), edited.blocks.begin(), edited.blocks.end());
        out.insert(out.end(), body + sample.blocks.size(), body + s.size);
        set_u32(out.data() + at + kVsfSize, static_cast<uint32_t>(bytes));
        total += static_cast<uint32_t>(bytes);
        changed = true;
    }
    if (!changed) {
        out.assign(data, data + size);
        return Z_OK;
    }
    const uint32_t old_total = get_u32(data + 0x0C);
    const uint32_t room = (old_total + kPlacementAlign - 1) / kPlacementAlign * kPlacementAlign;
    if (total > room) {
        error = path + ": the samples of the bank take " + std::to_string(total) +
                " bytes of sound memory, more than the " + std::to_string(room) +
                " bytes of its original's place: shorten the edited sounds or give them a lower rate";
        return Z_ERROR_RANGE;
    }
    set_u32(out.data() + 0x0C, total);
    const size_t end = samples.empty() ? kVsfHeader : samples.back().record + kVsfRecord + samples.back().size;
    out.insert(out.end(), data + end, data + size);
    return Z_OK;
}

/* ---- ADX streams ---- */

struct Adx {
    size_t data_offset = 0;
    int channels = 0;
    uint32_t rate = 0, samples = 0;
    int cutoff = 0;
    int16_t coefficient[2] = {};
    int16_t history[2][2] = {};
    bool loop_fields = false, looped = false;
    uint32_t loop_start = 0, loop_end = 0;
    size_t frames = 0;   /* frames of each channel before the end mark */
    size_t played = 0;   /* samples of each channel: the stated count, or fewer when the frames end before it */
    size_t end_mark = 0; /* where the end mark is */
};

bool adx_parse(const uint8_t *p, size_t size, Adx &out, std::string &error) {
    out = Adx();
    if (size < kAdxMinHeader || be16(p) != kAdxSignature) {
        error = "it is not an ADX stream";
        return false;
    }
    const size_t mark = be16(p + 2);
    out.data_offset = mark + 4;
    if (mark < 2 || out.data_offset > size || std::memcmp(p + mark - 2, "(c)CRI", 6) != 0 || p[4] != 3 ||
        p[5] != zgc::kAdxFrameBytes || p[6] != 4 || p[7] < 1 || p[7] > 2) {
        error = "it is not an ADX stream of 18-byte frames and one or two channels";
        return false;
    }
    if (out.data_offset > 0x13 && (p[0x13] == 8 || p[0x13] == 9)) {
        error = "the stream is encrypted";
        return false;
    }
    out.channels = p[7];
    out.rate = be32(p + 0x08);
    out.samples = be32(p + 0x0C);
    out.cutoff = be16(p + 0x10);
    if (out.rate == 0) {
        error = "the stream states no rate";
        return false;
    }
    zgc::adx_coefficients(out.cutoff, out.rate, out.coefficient);
    if (out.data_offset >= 0x20)
        for (int c = 0; c < 2; c++) {
            out.history[c][0] = static_cast<int16_t>(be16(p + 0x18 + c * 4));
            out.history[c][1] = static_cast<int16_t>(be16(p + 0x1A + c * 4));
        }
    out.loop_fields = p[0x12] == 4 && out.data_offset >= kAdxLoopHeaderEnd;
    if (out.loop_fields && be32(p + 0x24) != 0) {
        const uint32_t start = be32(p + 0x28), end = be32(p + 0x30);
        if (start < end && end <= out.samples) {
            out.looped = true;
            out.loop_start = start;
            out.loop_end = end;
        }
    }
    /* The player stops at the end mark, which some files of the discs hold before the stated count. */
    const size_t stated = (out.samples + zgc::kAdxFrameSamples - 1) / zgc::kAdxFrameSamples;
    const size_t group = zgc::kAdxFrameBytes * static_cast<size_t>(out.channels);
    size_t frames = 0;
    while (frames < stated && out.data_offset + (frames + 1) * group <= size &&
           !(p[out.data_offset + frames * group] & 0x80))
        frames++;
    out.frames = frames;
    out.played = std::min<size_t>(out.samples, frames * zgc::kAdxFrameSamples);
    out.end_mark = out.data_offset + frames * group;
    return true;
}

/* The decoded samples of every frame, interleaved. */
void adx_decode(const uint8_t *data, const Adx &adx, std::vector<int16_t> &out) {
    const size_t channels = static_cast<size_t>(adx.channels);
    const size_t frames = adx.frames;
    out.assign(frames * zgc::kAdxFrameSamples * channels, 0);
    int16_t history[2][2];
    std::memcpy(history, adx.history, sizeof(history));
    int16_t decoded[zgc::kAdxFrameSamples];
    for (size_t f = 0; f < frames; f++)
        for (size_t c = 0; c < channels; c++) {
            zgc::adx_decode_frame(data + adx.data_offset + (f * channels + c) * zgc::kAdxFrameBytes, adx.coefficient,
                                  history[c], decoded);
            for (size_t i = 0; i < zgc::kAdxFrameSamples; i++)
                out[(f * zgc::kAdxFrameSamples + i) * channels + c] = decoded[i];
        }
}

int adx_export(const std::string &path, const uint8_t *data, size_t size, const SoundFormWriter &form,
               std::string &error) {
    Adx adx;
    std::string why;
    if (!adx_parse(data, size, adx, why)) {
        error = path + ": " + why;
        return Z_ERROR_FORMAT;
    }
    zgc::Sound sound;
    sound.rate = adx.rate;
    sound.channels = adx.channels;
    adx_decode(data, adx, sound.samples);
    sound.samples.resize(adx.played * static_cast<size_t>(adx.channels));
    if (adx.looped) {
        const uint32_t loop_end = std::min<uint32_t>(adx.loop_end, static_cast<uint32_t>(adx.played));
        if (adx.loop_start < loop_end) {
            sound.looped = true;
            sound.loop_start = adx.loop_start;
            sound.loop_end = loop_end;
        }
    }
    std::vector<uint8_t> wav;
    zgc::wav_write(sound, wav);
    form("sound.wav", wav);
    return 1;
}

int adx_import(const std::string &path, const uint8_t *data, size_t size, const ZGameFormFile *form,
               std::vector<uint8_t> &out, std::string &error) {
    const std::string where = zgc::form_place(path, "sound.wav");
    Adx adx;
    std::string why;
    if (!adx_parse(data, size, adx, why)) {
        error = path + ": " + why;
        return Z_ERROR_FORMAT;
    }
    zgc::Sound sound;
    if (!zgc::wav_read(form->data, form->size, sound, why)) {
        error = where + ": " + why;
        return Z_ERROR_FORMAT;
    }
    if (sound.channels < 1 || sound.channels > 2) {
        error = where + ": it has " + std::to_string(sound.channels) + " channels; a stream has one or two";
        return Z_ERROR_FORMAT;
    }
    const size_t frames = sound.frames();
    if (frames == 0) {
        error = where + ": it holds no sound";
        return Z_ERROR_FORMAT;
    }
    bool looped = adx.looped;
    uint32_t loop_start = adx.loop_start, loop_end = adx.loop_end;
    if (sound.has_loop_chunk) {
        looped = sound.looped;
        loop_start = sound.loop_start;
        loop_end = sound.loop_end;
    } else if (looped) {
        if (loop_end >= adx.played || loop_end > frames)
            loop_end = static_cast<uint32_t>(frames);
        if (loop_start >= loop_end) {
            error = where + ": it has no loop of its own and the original's loop starts at sample " +
                    std::to_string(loop_start) + ", past its end";
            return Z_ERROR_FORMAT;
        }
    }
    std::vector<int16_t> original;
    adx_decode(data, adx, original);
    const size_t channels = static_cast<size_t>(sound.channels);
    const bool same_shape = sound.channels == adx.channels && sound.rate == adx.rate;
    if (same_shape && frames == adx.played && looped == adx.looped &&
        (!looped || (loop_start == adx.loop_start && loop_end == adx.loop_end)) &&
        std::equal(sound.samples.begin(), sound.samples.end(), original.begin())) {
        out.assign(data, data + size);
        return Z_OK;
    }
    /* The header: the original's, or a longer one when a loop needs fields it does not have. */
    std::vector<uint8_t> header(data, data + adx.data_offset);
    int16_t history[2][2];
    std::memcpy(history, adx.history, sizeof(history));
    if (looped && !adx.loop_fields) {
        header.assign(kAdxNewLoopHeader, 0);
        std::memcpy(header.data(), data, kAdxMinHeader);
        if (data[0x12] == 4 && adx.data_offset >= 0x20)
            std::memcpy(header.data() + 0x18, data + 0x18, 8);
        else
            std::memset(history, 0, sizeof(history));
        header[0x12] = 4;
        header[0x13] = 0;
        set_be16(header.data() + 2, kAdxNewLoopHeader - 4);
        std::memcpy(header.data() + kAdxNewLoopHeader - 6, "(c)CRI", 6);
    }
    const size_t data_offset = header.size();
    header[7] = static_cast<uint8_t>(sound.channels);
    set_be32(header.data() + 0x08, sound.rate);
    set_be32(header.data() + 0x0C, static_cast<uint32_t>(frames));
    int16_t coefficient[2];
    zgc::adx_coefficients(adx.cutoff, sound.rate, coefficient);
    const size_t frame_count = (frames + zgc::kAdxFrameSamples - 1) / zgc::kAdxFrameSamples;
    const size_t group = zgc::kAdxFrameBytes * channels;
    if (header.size() >= kAdxLoopHeaderEnd && header[0x12] == 4) {
        set_be32(header.data() + 0x24, looped ? 1 : 0);
        set_be32(header.data() + 0x28, looped ? loop_start : 0);
        set_be32(header.data() + 0x2C,
                 looped ? static_cast<uint32_t>(data_offset + loop_start / zgc::kAdxFrameSamples * group) : 0);
        set_be32(header.data() + 0x30, looped ? loop_end : 0);
        set_be32(header.data() + 0x34,
                 looped ? static_cast<uint32_t>(
                              data_offset + ((loop_end + zgc::kAdxFrameSamples - 1) / zgc::kAdxFrameSamples) * group)
                        : 0);
        if (looped && be16(header.data() + 0x22) == 0)
            set_be16(header.data() + 0x22, 1);
    }
    out = header;
    out.reserve(data_offset + frame_count * group + kAdxSector);
    const size_t original_frames = adx.frames;
    int16_t in[zgc::kAdxFrameSamples], decoded[zgc::kAdxFrameSamples], reencoded[zgc::kAdxFrameSamples];
    for (size_t f = 0; f < frame_count; f++)
        for (size_t c = 0; c < channels; c++) {
            for (size_t i = 0; i < zgc::kAdxFrameSamples; i++) {
                const size_t frame = f * zgc::kAdxFrameSamples + i;
                in[i] = frame < frames ? sound.samples[frame * channels + c] : 0;
            }
            uint8_t bytes[zgc::kAdxFrameBytes];
            bool kept = false;
            if (same_shape && f < original_frames) {
                bool equal = true;
                for (size_t i = 0; i < zgc::kAdxFrameSamples && equal; i++)
                    equal = original[(f * zgc::kAdxFrameSamples + i) * channels + c] == in[i];
                if (equal) {
                    const uint8_t *orig = data + adx.data_offset + (f * channels + c) * zgc::kAdxFrameBytes;
                    int16_t keep_history[2] = {history[c][0], history[c][1]};
                    zgc::adx_decode_frame(orig, coefficient, keep_history, decoded);
                    int64_t keep_error = 0;
                    for (size_t i = 0; i < zgc::kAdxFrameSamples; i++) {
                        const int64_t diff = static_cast<int64_t>(decoded[i]) - in[i];
                        keep_error += diff * diff;
                    }
                    if (keep_error == 0) {
                        std::memcpy(bytes, orig, zgc::kAdxFrameBytes);
                        history[c][0] = keep_history[0];
                        history[c][1] = keep_history[1];
                        kept = true;
                    } else {
                        int16_t enc_history[2] = {history[c][0], history[c][1]};
                        zgc::adx_encode_frame(in, coefficient, enc_history, bytes);
                        int16_t check_history[2] = {history[c][0], history[c][1]};
                        zgc::adx_decode_frame(bytes, coefficient, check_history, reencoded);
                        int64_t enc_error = 0;
                        for (size_t i = 0; i < zgc::kAdxFrameSamples; i++) {
                            const int64_t diff = static_cast<int64_t>(reencoded[i]) - in[i];
                            enc_error += diff * diff;
                        }
                        if (keep_error <= enc_error) {
                            std::memcpy(bytes, orig, zgc::kAdxFrameBytes);
                            history[c][0] = keep_history[0];
                            history[c][1] = keep_history[1];
                        } else {
                            history[c][0] = enc_history[0];
                            history[c][1] = enc_history[1];
                        }
                        kept = true;
                    }
                }
            }
            if (!kept)
                zgc::adx_encode_frame(in, coefficient, history[c], bytes);
            out.insert(out.end(), bytes, bytes + zgc::kAdxFrameBytes);
        }
    /* The end mark and what follows it: up to the next sector when the original ends at one, else as
     * long as the original's. */
    size_t after = size >= adx.end_mark + 4 ? size - adx.end_mark - 4 : 0;
    if (size % kAdxSector == 0)
        after = (kAdxSector - (out.size() + 4) % kAdxSector) % kAdxSector;
    const size_t mark = out.size();
    out.resize(mark + 4 + after, 0);
    out[mark] = 0x80;
    out[mark + 1] = 0x01;
    set_be16(out.data() + mark + 2, static_cast<uint32_t>(after));
    return Z_OK;
}

} // namespace

bool adx_decode_stream(const uint8_t *data, size_t size, std::vector<int16_t> &samples, int &channels, uint32_t &rate,
                       std::string &error) {
    Adx adx;
    if (!adx_parse(data, size, adx, error))
        return false;
    adx_decode(data, adx, samples);
    samples.resize(adx.played * static_cast<size_t>(adx.channels));
    channels = adx.channels;
    rate = adx.rate;
    return true;
}

int sound_export_forms(ZfsSystem *files, const std::string &path, const uint8_t *data, size_t size,
                       const SoundFormWriter &form, std::string &error) {
    if (!data)
        return 0;
    if (size >= 4 && std::memcmp(data, "VSFp", 4) == 0)
        return vsf_export(files, path, data, size, form, error);
    if (ends_with(lower_text(path), ".adx"))
        return adx_export(path, data, size, form, error);
    return 0;
}

int sound_import_forms(const std::string &path, const uint8_t *data, size_t size, const ZGameFormFile *forms, int count,
                       std::vector<uint8_t> &out, std::string &error) {
    std::map<std::string, const ZGameFormFile *> wavs;
    for (int i = 0; i < count; i++) {
        const std::string name = forms[i].name ? forms[i].name : "";
        const std::string lower = lower_text(name);
        if (ends_with(lower, ".wav"))
            wavs[lower] = &forms[i];
    }
    if (wavs.empty() || !data)
        return Z_ERROR_UNSUPPORTED;
    if (size >= 4 && std::memcmp(data, "VSFp", 4) == 0)
        return vsf_import(path, data, size, wavs, out, error);
    if (ends_with(lower_text(path), ".adx")) {
        auto wav = wavs.find("sound.wav");
        if (wav == wavs.end())
            return Z_ERROR_UNSUPPORTED;
        return adx_import(path, data, size, wav->second, out, error);
    }
    return Z_ERROR_UNSUPPORTED;
}

} // namespace x2
