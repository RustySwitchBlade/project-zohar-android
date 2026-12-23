/* Episode I's editable forms of sound (x1_sound_forms.h).
 *
 * A wave bank file ("swdm"): a header of 0x40 bytes (the file's size at 0x08, the flags at 0x10, the
 * bank number at 0x12, the counts of samples and programs at 0x14 and 0x15, the address in sound
 * memory at 0x20, the bytes of sample data at 0x24 and where they start at 0x28), then chunks of a
 * 16-byte header (kind, size) up to the end chunk: kind 3 the sample records of 32 bytes (the offset
 * of the sample's data, a loop offset that the driver does not use, volume, pan, the base pitch in
 * 1/256 semitones, the two envelope words, a name of 16 bytes), kind 4 the programs (a table of
 * offsets and programs with their splits, which name the samples they play). The sample data follows:
 * each sample's blocks up to its end block, a closing block and, after the last, zeros up to a
 * multiple of 64 bytes. Records may share the data of a sample.
 *
 * The driver plays a sample at middle C (key 60) with the pitch 0x1000 * 2^(base pitch / 3072), where
 * 0x1000 is one sample per output frame at 48 kHz (ssd_voic.c, x1_SsdNoteToPitch), so the rate of a
 * sample is 48000 * 2^(base pitch / 3072), and a sound of another rate takes the base pitch
 * 3072 * log2(rate / 48000).
 *
 * A battle sound container: a word with the number of blocks, a word with the file's size, the
 * offsets of the blocks, then the blocks one after the other: effect data and a wave bank in turn
 * (ov01/snd.c, sndContainerBlock).
 *
 * A voice stream: the blocks of the samples without a header, mono, or stereo in 1024-byte pieces
 * of the left channel and of the right in turn (ssd_strm.c). A channel ends at the block with the end
 * flag, then a closing block and zeros. The scripts give the rate when they start a stream, 48000
 * for every stream of the game (Sound.streamPlay), so the form is at 48000 Hz. */
#include "x1_sound_forms.h"

#include "engine/zgc_form_place.h"
#include "engine/zgc_sound.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>

namespace x1 {

namespace {

constexpr size_t kSwdHeader = 0x40;
constexpr size_t kSwdChunkHeader = 16;
constexpr size_t kSwdRecord = 32;
constexpr size_t kSwdProgramSplits = 0x60;
constexpr size_t kSwdSplit = 16;
constexpr uint32_t kChunkEnd = 0;
constexpr uint32_t kChunkSamples = 3;
constexpr uint32_t kChunkPrograms = 4;
constexpr size_t kBodyAlignment = 64;
constexpr size_t kStreamPiece = 1024;
constexpr uint32_t kStreamRate = 48000;
constexpr double kOutputRate = 48000.0;
constexpr double kPitchSteps = 3072.0; /* base pitch steps to an octave: 12 semitones of 256 */

/* The largest wave bank of the game at each address of sound memory (test_sound_forms finds them
 * again on the user's data and checks this table). */
const struct {
    uint32_t address, room;
} kBankRooms[] = {
    {0x8000, 98112},  {0x20000, 507456}, {0x48000, 320768},  {0x60000, 65344},   {0x70000, 64704},
    {0x98000, 28800}, {0xA8000, 62976},  {0xB0000, 1162176}, {0xD8000, 1048512}, {0x1E0000, 95936},
};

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

std::string hex(uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%X", value);
    return text;
}

uint32_t rate_of_pitch(int base_pitch) {
    return static_cast<uint32_t>(std::lround(kOutputRate * std::exp2(base_pitch / kPitchSteps)));
}

long pitch_of_rate(uint32_t rate) {
    return std::lround(kPitchSteps * std::log2(rate / kOutputRate));
}

/* ---- Wave banks ---- */

struct SwdRecord {
    size_t at = 0; /* of the record in the file */
    uint32_t offset = 0;
    int base_pitch = 0;
    std::string name;
};

struct Swd {
    uint16_t bank = 0;
    uint32_t address = 0, body_size = 0, body_start = 0;
    std::vector<SwdRecord> records;
    /* The programs that play each record, as text. */
    std::vector<std::string> players;
};

bool swd_parse(const uint8_t *data, size_t size, Swd &out, std::string &error) {
    out = Swd();
    if (size < kSwdHeader + kSwdChunkHeader || std::memcmp(data, "swdm", 4) != 0) {
        error = "it is not a wave bank";
        return false;
    }
    out.bank = get_u16(data + 0x12);
    const unsigned program_count = data[0x15];
    out.address = get_u32(data + 0x20);
    out.body_size = get_u32(data + 0x24);
    out.body_start = get_u32(data + 0x28);
    if (out.body_start > size || out.body_size > size - out.body_start) {
        error = "its sample data does not lie in it";
        return false;
    }
    size_t at = kSwdHeader, records_at = 0, records_bytes = 0, programs_at = 0, programs_bytes = 0;
    for (;;) {
        if (at + 4 > out.body_start) {
            error = "its chunks do not end before the sample data";
            return false;
        }
        const uint32_t kind = get_u16(data + at);
        const uint32_t length = get_u16(data + at + 2);
        if (kind == kChunkEnd)
            break;
        if (length < kSwdChunkHeader || at + length > out.body_start) {
            error = "a chunk does not lie in it";
            return false;
        }
        if (kind == kChunkSamples) {
            records_at = at + kSwdChunkHeader;
            records_bytes = length - kSwdChunkHeader;
        } else if (kind == kChunkPrograms) {
            programs_at = at + kSwdChunkHeader;
            programs_bytes = length - kSwdChunkHeader;
        }
        at += length;
    }
    for (size_t i = 0; i < records_bytes / kSwdRecord; i++) {
        const uint8_t *r = data + records_at + i * kSwdRecord;
        SwdRecord record;
        record.at = records_at + i * kSwdRecord;
        record.offset = get_u32(r);
        record.base_pitch = static_cast<int16_t>(get_u16(r + 10));
        const char *name = reinterpret_cast<const char *>(r + 16);
        record.name.assign(name, strnlen(name, 16));
        out.records.push_back(record);
    }
    out.players.assign(out.records.size(), std::string());
    for (unsigned p = 0; p < program_count && (p + 1) * 2 <= programs_bytes; p++) {
        const size_t offset = get_u16(data + programs_at + p * 2);
        if (offset == 0 || offset + kSwdProgramSplits > programs_bytes)
            continue;
        const uint8_t *program = data + programs_at + offset;
        for (unsigned s = 0; s < program[3]; s++) {
            if (offset + kSwdProgramSplits + (s + 1) * kSwdSplit > programs_bytes)
                break;
            const uint8_t *split = program + kSwdProgramSplits + s * kSwdSplit;
            if (split[0] >= out.players.size())
                continue;
            std::string &text = out.players[split[0]];
            text += (text.empty() ? "program " : ", program ") + std::to_string(p) + " (keys " +
                    std::to_string(split[2]) + "-" + std::to_string(split[3]) + ")";
        }
    }
    return true;
}

/* The record that owns each distinct offset of sample data: the first that names it. */
std::map<uint32_t, size_t> swd_owners(const Swd &swd) {
    std::map<uint32_t, size_t> owners;
    for (size_t i = 0; i < swd.records.size(); i++)
        owners.emplace(swd.records[i].offset, i);
    return owners;
}

/* The end of the extent of the sample data at offset: the next offset or the end of the data. */
uint32_t extent_end(const std::map<uint32_t, size_t> &owners, uint32_t offset, uint32_t body_size) {
    auto next = owners.upper_bound(offset);
    return next == owners.end() ? body_size : std::min(next->first, body_size);
}

bool swd_sample(const uint8_t *data, const Swd &swd, uint32_t offset, zgc::AdpcmSample &sample) {
    if (offset >= swd.body_size)
        return false;
    return zgc::adpcm_sample_read(data + swd.body_start + offset, swd.body_size - offset, sample);
}

void swd_export(const std::string &label, const uint8_t *data, const Swd &swd, const std::string &prefix,
                const SoundFormWriter &form, int &count, std::string &index) {
    const std::map<uint32_t, size_t> owners = swd_owners(swd);
    const uint32_t room = sound_bank_room(swd.address);
    index += "# " + label + ": wave bank " + std::to_string(swd.bank) + ", " + std::to_string(swd.records.size()) +
             " samples, " + std::to_string(swd.body_size) + " bytes of sample data at " + hex(swd.address) +
             " in sound memory, room for " + std::to_string(room ? room : swd.body_size) + " bytes\n";
    index += "# sample  file  rate  loop (start-end in samples)  name  played by\n";
    for (size_t i = 0; i < swd.records.size(); i++) {
        const SwdRecord &r = swd.records[i];
        const std::string name = prefix + two_digits(i) + ".wav";
        std::string line = two_digits(i) + "  ";
        const size_t owner = owners.at(r.offset);
        zgc::AdpcmSample sample;
        if (owner != i) {
            line += "-  same data as sample " + two_digits(owner);
        } else if (!swd_sample(data, swd, r.offset, sample)) {
            line += "-  its data has no end block";
        } else {
            zgc::Sound sound;
            sound.rate = rate_of_pitch(r.base_pitch);
            sound.channels = 1;
            zgc::adpcm_sample_decode(sample, sound.samples);
            if (sample.looped) {
                sound.looped = true;
                sound.loop_start = static_cast<uint32_t>(sample.loop_block * zgc::kAdpcmBlockSamples);
                sound.loop_end = static_cast<uint32_t>(sound.frames());
            }
            std::vector<uint8_t> wav;
            zgc::wav_write(sound, wav);
            form(name, wav);
            count++;
            line += name + "  " + std::to_string(sound.rate) + "  " +
                    (sound.looped ? std::to_string(sound.loop_start) + "-" + std::to_string(sound.loop_end)
                                  : std::string("none"));
        }
        line += "  " + (r.name.empty() ? std::string("-") : r.name) + "  " +
                (swd.players[i].empty() ? std::string("-") : swd.players[i]);
        index += line + "\n";
    }
}

/* Builds a wave bank from the forms named <prefix>NN.wav. changed tells whether any differs. */
bool swd_import(const std::string &label, const uint8_t *data, size_t size, const std::string &prefix,
                const std::map<std::string, const ZGameFormFile *> &forms, std::vector<uint8_t> &out, bool &changed,
                std::string &error) {
    changed = false;
    Swd swd;
    std::string why;
    if (!swd_parse(data, size, swd, why)) {
        error = label + ": " + why;
        return false;
    }
    const std::map<uint32_t, size_t> owners = swd_owners(swd);
    std::map<size_t, const ZGameFormFile *> wavs;
    for (const auto &f : forms) {
        if (f.first.compare(0, prefix.size(), prefix) != 0)
            continue;
        const std::string rest = f.first.substr(prefix.size());
        size_t n = 0, digits = 0;
        while (digits < rest.size() && rest[digits] >= '0' && rest[digits] <= '9')
            n = n * 10 + static_cast<size_t>(rest[digits++] - '0');
        if (digits < 2 || rest.substr(digits) != ".wav")
            continue;
        const std::string where = zgc::form_place(label, f.first);
        if (n >= swd.records.size()) {
            error = where + ": the bank has no sample " + two_digits(n) + " (it has " +
                    std::to_string(swd.records.size()) + ")";
            return false;
        }
        const size_t owner = owners.at(swd.records[n].offset);
        if (owner != n) {
            error = where + ": sample " + two_digits(n) + " plays the data of sample " + two_digits(owner) + "; edit " +
                    prefix + two_digits(owner) + ".wav";
            return false;
        }
        wavs[n] = f.second;
    }
    /* The sample data, extent by extent. */
    std::vector<uint8_t> body;
    const uint32_t first = owners.empty() ? swd.body_size : std::min(owners.begin()->first, swd.body_size);
    const uint8_t *old_body = data + swd.body_start;
    body.insert(body.end(), old_body, old_body + first);
    std::map<uint32_t, uint32_t> moved;
    std::map<size_t, int> pitch_change;
    for (const auto &o : owners) {
        if (o.first >= swd.body_size) {
            moved[o.first] = o.first;
            continue;
        }
        const uint32_t end = extent_end(owners, o.first, swd.body_size);
        moved[o.first] = static_cast<uint32_t>(body.size());
        auto wav = wavs.find(o.second);
        zgc::AdpcmSample sample;
        if (wav == wavs.end()) {
            body.insert(body.end(), old_body + o.first, old_body + end);
            continue;
        }
        const std::string where = zgc::form_place(label, prefix + two_digits(o.second) + ".wav");
        if (!swd_sample(data, swd, o.first, sample)) {
            error = where + ": the original sample has no end block, so it cannot be replaced";
            return false;
        }
        if (o.first + sample.blocks.size() > end) {
            error = where + ": the data of the sample holds the start of another sample, so it cannot be replaced";
            return false;
        }
        zgc::Sound sound;
        if (!zgc::wav_read(wav->second->data, wav->second->size, sound, why)) {
            error = where + ": " + why;
            return false;
        }
        std::vector<int16_t> pcm;
        zgc::adpcm_sample_decode(sample, pcm);
        const SwdRecord &record = swd.records[o.second];
        const uint32_t rate = rate_of_pitch(record.base_pitch);
        if (sound.rate != rate) {
            const long pitch = pitch_of_rate(sound.rate);
            if (pitch < -32768 || pitch > 32767) {
                error = where + ": its rate of " + std::to_string(sound.rate) + " Hz is out of the range of a sample";
                return false;
            }
            pitch_change[o.second] = static_cast<int>(pitch) - record.base_pitch;
            changed = true;
        }
        if (zgc::adpcm_sample_same(sample, pcm, sound)) {
            body.insert(body.end(), old_body + o.first, old_body + end);
            continue;
        }
        zgc::AdpcmSample edited;
        if (!zgc::adpcm_sample_encode(sample, pcm, sound, edited, why)) {
            error = where + ": " + why;
            return false;
        }
        body.insert(body.end(), edited.blocks.begin(), edited.blocks.end());
        body.insert(body.end(), old_body + o.first + sample.blocks.size(), old_body + end);
        changed = true;
    }
    if (!changed) {
        out.assign(data, data + size);
        return true;
    }
    body.resize((body.size() + kBodyAlignment - 1) / kBodyAlignment * kBodyAlignment, 0);
    const uint32_t room = sound_bank_room(swd.address) ? sound_bank_room(swd.address) : swd.body_size;
    if (body.size() > room) {
        error = label + ": the samples of the bank take " + std::to_string(body.size()) +
                " bytes of sound memory, more than the " + std::to_string(room) +
                " bytes the game gives the banks at " + hex(swd.address) +
                ": shorten the edited sounds or give them a lower rate";
        return false;
    }
    out.assign(data, data + swd.body_start);
    out.insert(out.end(), body.begin(), body.end());
    out.insert(out.end(), data + swd.body_start + swd.body_size, data + size);
    set_u32(out.data() + 0x08, static_cast<uint32_t>(out.size()));
    set_u32(out.data() + 0x24, static_cast<uint32_t>(body.size()));
    for (size_t i = 0; i < swd.records.size(); i++) {
        const SwdRecord &r = swd.records[i];
        set_u32(out.data() + r.at, moved[r.offset]);
        auto change = pitch_change.find(owners.at(r.offset));
        if (change != pitch_change.end())
            set_u16(out.data() + r.at + 10,
                    static_cast<uint16_t>(std::clamp(r.base_pitch + change->second, -32768, 32767)));
    }
    return true;
}

/* ---- Battle sound containers ---- */

bool is_battle_container_path(const std::string &path) {
    const std::string lower = lower_text(path);
    return lower.rfind("data\\yamamoto\\snd\\sed\\", 0) == 0 && ends_with(lower, ".bin");
}

/* The places of a container's blocks, or false when it is none. */
bool container_blocks(const uint8_t *data, size_t size, std::vector<uint32_t> &offsets) {
    offsets.clear();
    if (size < 8)
        return false;
    const uint32_t count = get_u32(data);
    if (count == 0 || count % 2 != 0 || get_u32(data + 4) != size || 8 + static_cast<uint64_t>(count) * 4 > size)
        return false;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t at = get_u32(data + 8 + i * 4);
        if (at < 8 + count * 4 || at > size || (!offsets.empty() && at < offsets.back()))
            return false;
        offsets.push_back(at);
    }
    for (uint32_t i = 1; i < count; i += 2)
        if (size - offsets[i] < 4 || std::memcmp(data + offsets[i], "swdm", 4) != 0)
            return false;
    return true;
}

/* ---- Voice streams ---- */

int stream_channels(const std::string &path) {
    const std::string lower = lower_text(path);
    return ends_with(lower, ".vdm") ? 1 : ends_with(lower, ".vds") ? 2 : 0;
}

struct StreamChannel {
    std::vector<uint8_t> bytes; /* the channel's blocks one after the other */
    size_t blocks = 0;          /* up to the end block, which counts */
    bool has_end = false;
    std::vector<int16_t> pcm;
};

bool stream_split(const uint8_t *data, size_t size, int channels, std::vector<StreamChannel> &out) {
    out.assign(static_cast<size_t>(channels), StreamChannel());
    const size_t group = kStreamPiece * static_cast<size_t>(channels);
    if (size % (channels == 1 ? zgc::kAdpcmBlockBytes : group) != 0)
        return false;
    if (channels == 1)
        out[0].bytes.assign(data, data + size);
    else
        for (size_t at = 0; at < size; at += group)
            for (size_t c = 0; c < out.size(); c++)
                out[c].bytes.insert(out[c].bytes.end(), data + at + c * kStreamPiece,
                                    data + at + (c + 1) * kStreamPiece);
    for (StreamChannel &c : out) {
        const size_t total = c.bytes.size() / zgc::kAdpcmBlockBytes;
        c.blocks = total;
        for (size_t i = 0; i < total; i++)
            if (c.bytes[i * zgc::kAdpcmBlockBytes + 1] & zgc::kAdpcmEnd) {
                c.blocks = i + 1;
                c.has_end = true;
                break;
            }
        c.pcm.resize(c.blocks * zgc::kAdpcmBlockSamples);
        zgc::AdpcmHistory history;
        for (size_t i = 0; i < c.blocks; i++)
            zgc::adpcm_decode_block(c.bytes.data() + i * zgc::kAdpcmBlockBytes,
                                    c.pcm.data() + i * zgc::kAdpcmBlockSamples, history);
    }
    return true;
}

void stream_sound(const std::vector<StreamChannel> &channels, zgc::Sound &sound) {
    size_t frames = 0;
    for (const StreamChannel &c : channels)
        frames = std::max(frames, c.pcm.size());
    sound = zgc::Sound();
    sound.rate = kStreamRate;
    sound.channels = static_cast<int>(channels.size());
    sound.samples.assign(frames * channels.size(), 0);
    for (size_t c = 0; c < channels.size(); c++)
        for (size_t i = 0; i < channels[c].pcm.size(); i++)
            sound.samples[i * channels.size() + c] = channels[c].pcm[i];
}

int stream_import(const std::string &path, const uint8_t *data, size_t size, int channel_count,
                  const ZGameFormFile *form, std::vector<uint8_t> &out, std::string &error) {
    const std::string where = zgc::form_place(path, "sound.wav");
    std::vector<StreamChannel> channels;
    if (!stream_split(data, size, channel_count, channels)) {
        error = path + ": the stream is not made of whole pieces of its channels";
        return Z_ERROR_FORMAT;
    }
    zgc::Sound sound, original;
    std::string why;
    if (!zgc::wav_read(form->data, form->size, sound, why)) {
        error = where + ": " + why;
        return Z_ERROR_FORMAT;
    }
    if (sound.channels != channel_count) {
        error = where + ": it has " + std::to_string(sound.channels) + " channels; the stream has " +
                std::to_string(channel_count);
        return Z_ERROR_FORMAT;
    }
    if (sound.rate != kStreamRate) {
        zgc::Sound resampled;
        zgc::resample(sound, kStreamRate, resampled);
        sound = std::move(resampled);
    }
    stream_sound(channels, original);
    if (sound.samples == original.samples) {
        out.assign(data, data + size);
        return Z_OK;
    }
    const size_t frames = sound.frames();
    const size_t blocks = (frames + zgc::kAdpcmBlockSamples - 1) / zgc::kAdpcmBlockSamples;
    if (blocks == 0) {
        error = where + ": it holds no sound";
        return Z_ERROR_FORMAT;
    }
    std::vector<std::vector<uint8_t>> built(channels.size());
    size_t longest = 0;
    for (size_t c = 0; c < channels.size(); c++) {
        const StreamChannel &old = channels[c];
        std::vector<int16_t> pcm(blocks * zgc::kAdpcmBlockSamples, 0);
        for (size_t i = 0; i < frames; i++)
            pcm[i] = sound.samples[i * channels.size() + c];
        auto flag_of = [&](size_t i) { return old.bytes[i * zgc::kAdpcmBlockBytes + 1]; };
        const uint8_t body_flag = old.blocks >= 2 ? flag_of(old.blocks - 2) : 0;
        std::vector<uint8_t> flags(blocks);
        for (size_t i = 0; i < blocks; i++)
            flags[i] = i + 1 < old.blocks ? flag_of(i) : body_flag;
        if (old.has_end)
            flags[blocks - 1] = flag_of(old.blocks - 1);
        zgc::adpcm_encode_keeping(pcm.data(), blocks, flags.data(), old.bytes.data(), old.blocks, old.pcm.data(),
                                  built[c]);
        if (old.has_end)
            built[c].insert(built[c].end(), old.bytes.begin() + static_cast<long>(old.blocks * zgc::kAdpcmBlockBytes),
                            old.bytes.end());
        longest = std::max(longest, built[c].size());
    }
    longest = (longest + kStreamPiece - 1) / kStreamPiece * kStreamPiece;
    out.clear();
    for (std::vector<uint8_t> &c : built)
        c.resize(longest, 0);
    for (size_t at = 0; at < longest; at += kStreamPiece)
        for (const std::vector<uint8_t> &c : built)
            out.insert(out.end(), c.begin() + static_cast<long>(at), c.begin() + static_cast<long>(at + kStreamPiece));
    return Z_OK;
}

} // namespace

uint32_t sound_bank_room(uint32_t address) {
    for (const auto &r : kBankRooms)
        if (r.address == address && r.room)
            return r.room;
    return 0;
}

std::vector<SoundBankUse> sound_banks_of(const std::string &path, const uint8_t *data, size_t size) {
    std::vector<SoundBankUse> banks;
    std::string why;
    auto add = [&](const uint8_t *p, size_t n) {
        Swd swd;
        if (swd_parse(p, n, swd, why))
            banks.push_back({swd.address, swd.body_size});
    };
    std::vector<uint32_t> offsets;
    if (size >= 4 && std::memcmp(data, "swdm", 4) == 0)
        add(data, size);
    else if (is_battle_container_path(path) && container_blocks(data, size, offsets))
        for (size_t i = 1; i < offsets.size(); i += 2)
            add(data + offsets[i], (i + 1 < offsets.size() ? offsets[i + 1] : size) - offsets[i]);
    return banks;
}

int sound_export_forms(const std::string &path, const uint8_t *data, size_t size, const SoundFormWriter &form,
                       std::string &error) {
    if (!data)
        return 0;
    std::string index, why;
    int count = 0;
    std::vector<uint32_t> offsets;
    if (size >= 4 && std::memcmp(data, "swdm", 4) == 0) {
        Swd swd;
        if (!swd_parse(data, size, swd, why)) {
            error = path + ": " + why;
            return Z_ERROR_FORMAT;
        }
        swd_export(path, data, swd, "", form, count, index);
    } else if (is_battle_container_path(path) && container_blocks(data, size, offsets)) {
        index = "# " + path + ": a battle sound container of " + std::to_string(offsets.size() / 2) +
                " pairs of effect data and wave bank\n";
        for (size_t i = 1; i < offsets.size(); i += 2) {
            const size_t end = i + 1 < offsets.size() ? offsets[i + 1] : size;
            const std::string prefix = "bank" + std::to_string(i / 2) + "/";
            Swd swd;
            if (!swd_parse(data + offsets[i], end - offsets[i], swd, why)) {
                error = path + ", bank " + std::to_string(i / 2) + ": " + why;
                return Z_ERROR_FORMAT;
            }
            index += "\n";
            swd_export(path + ", " + prefix, data + offsets[i], swd, prefix, form, count, index);
        }
    } else if (const int channels = stream_channels(path)) {
        std::vector<StreamChannel> split;
        if (!stream_split(data, size, channels, split)) {
            error = path + ": the stream is not made of whole pieces of its channels";
            return Z_ERROR_FORMAT;
        }
        zgc::Sound sound;
        stream_sound(split, sound);
        std::vector<uint8_t> wav;
        zgc::wav_write(sound, wav);
        form("sound.wav", wav);
        return 1;
    } else {
        return 0;
    }
    form("index.txt", std::vector<uint8_t>(index.begin(), index.end()));
    return count + 1;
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
    std::vector<uint32_t> offsets;
    bool changed = false;
    if (size >= 4 && std::memcmp(data, "swdm", 4) == 0) {
        return swd_import(path, data, size, "", wavs, out, changed, error) ? Z_OK : Z_ERROR_FORMAT;
    }
    if (is_battle_container_path(path) && container_blocks(data, size, offsets)) {
        std::vector<std::vector<uint8_t>> blocks;
        for (size_t i = 0; i < offsets.size(); i++) {
            const size_t end = i + 1 < offsets.size() ? offsets[i + 1] : size;
            blocks.emplace_back(data + offsets[i], data + end);
            if (i % 2 == 0)
                continue;
            std::vector<uint8_t> bank;
            bool bank_changed = false;
            if (!swd_import(path, blocks.back().data(), blocks.back().size(), "bank" + std::to_string(i / 2) + "/",
                            wavs, bank, bank_changed, error))
                return Z_ERROR_FORMAT;
            if (bank_changed) {
                blocks.back() = std::move(bank);
                changed = true;
            }
        }
        if (!changed) {
            out.assign(data, data + size);
            return Z_OK;
        }
        out.assign(data, data + offsets[0]);
        for (size_t i = 0; i < blocks.size(); i++) {
            set_u32(out.data() + 8 + i * 4, static_cast<uint32_t>(out.size()));
            out.insert(out.end(), blocks[i].begin(), blocks[i].end());
        }
        set_u32(out.data() + 4, static_cast<uint32_t>(out.size()));
        return Z_OK;
    }
    if (const int channels = stream_channels(path)) {
        auto wav = wavs.find("sound.wav");
        if (wav == wavs.end())
            return Z_ERROR_UNSUPPORTED;
        return stream_import(path, data, size, channels, wav->second, out, error);
    }
    return Z_ERROR_UNSUPPORTED;
}

} // namespace x1
