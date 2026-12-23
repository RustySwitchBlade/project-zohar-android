/* Episode III's editable forms of sound (x3_sound_forms.h).
 *
 * A DTPK bank (port/x3_sound_bank.c): a header ("ps2_DTPK", 0x4C02, the bank size at 0x0C, the table size at 0x10,
 * the sample area size at 0x18, the table area at 0x1C), the table header ("ps2_TBLD", ten table offsets at 0x98)
 * and from the table area on the sample area ("ps2_VAGD") with the ADPCM data of the samples. Table T8 is a word
 * holding the last sample index and 16-byte records: the offset of the sample in the sample area, the loop word at
 * 0x08 (4 for a looped sample), the rate at 0x0A and the bytes at 0x0C. The tones of T1 (0x50 bytes, sample index at
 * 0x32) and the key records of T4 (0x20 bytes from 0x30, sample index at 0x02) name the samples they play. A bank
 * without a sample area plays the samples of the bank it is linked to.
 *
 * A bank list: a word with the bytes of the end table, the end of each bank counted from the first bank, which
 * starts at the table's size rounded up to 64 bytes. Each bank also starts at a multiple of 64.
 *
 * The driver gives each sample the place of its offset in the slot's share of sound memory, so an edited sample keeps
 * to the room up to the next sample (or the end of the area). The tones play a sample at the pitch of their tune, in
 * cents against 48 kHz, and the rate of the record is not read: an edited sample keeps the rate of its original.
 *
 * An ADX stream: a big-endian header, frames of 18 bytes of each channel in turn, an end mark 0x8001 with the size
 * of what follows it (port/x3_sound_adx.c). A header of version 4 that reaches 0x38 holds the loop. */
#include "x3_sound_forms.h"

#include "engine/zgc_form_place.h"
#include "engine/zgc_sound.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

namespace x3 {

namespace {

constexpr uint32_t kDtpkVersion = 0x4C02;
constexpr size_t kDtpkTableSize = 0x10;
constexpr size_t kDtpkSampleSize = 0x18;
constexpr size_t kDtpkTableArea = 0x1C;
constexpr size_t kDtpkTbld = 0x60;
constexpr size_t kDtpkTables = 0x98;
constexpr size_t kDtpkTablesStart = 0xC0;
constexpr size_t kDtpkHeaderEnd = kDtpkTables + 10 * 4;
constexpr size_t kSampleRecord = 16;
constexpr uint32_t kSampleLoopWord = 4;
constexpr size_t kToneBytes = 0x50;
constexpr size_t kToneSample = 0x32;
constexpr size_t kToneInUse = 0x33;
constexpr size_t kKeysLast = 0x10;
constexpr size_t kKeysFirst = 0x30;
constexpr size_t kKeyBytes = 0x20;
constexpr size_t kKeySample = 0x02;
constexpr size_t kListAlign = 64;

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

size_t align_up(size_t value, size_t align) {
    return (value + align - 1) / align * align;
}

/* ---- DTPK banks ---- */

struct DtpkSample {
    size_t record = 0; /* where the record starts, in the bank */
    size_t offset = 0; /* where the data starts, in the bank */
    uint32_t size = 0, rate = 0;
    size_t room = 0; /* bytes up to the next sample or the end of the area */
    bool looped = false;
    std::string players;
};

struct DtpkBank {
    size_t start = 0; /* where the bank starts in the file */
    size_t size = 0;
    std::vector<DtpkSample> samples;
};

bool dtpk_is(const uint8_t *p, size_t size) {
    /* Of each mark's eight bytes the last four are checked: the first four name the console, a name that the
     * program does not hold. */
    return size >= kDtpkHeaderEnd && std::memcmp(p + 4, "DTPK", 4) == 0 && get_u32(p + 8) == kDtpkVersion &&
           std::memcmp(p + kDtpkTbld + 4, "TBLD", 4) == 0;
}

void add_player(std::vector<DtpkSample> &samples, size_t sample, const std::string &who) {
    if (sample >= samples.size())
        return;
    std::string &text = samples[sample].players;
    text += (text.empty() ? "" : ", ") + who;
}

/* Reads the samples of the bank at b (size bytes). A bank without a sample area has none. */
bool dtpk_parse(const uint8_t *b, size_t size, std::vector<DtpkSample> &out, std::string &error) {
    out.clear();
    if (!dtpk_is(b, size)) {
        error = "it is not a DTPK bank";
        return false;
    }
    const uint32_t table_size = get_u32(b + kDtpkTableSize);
    const uint32_t sample_size = get_u32(b + kDtpkSampleSize);
    const uint32_t table_area = get_u32(b + kDtpkTableArea);
    if (table_size < kDtpkTablesStart || table_size > size ||
        (sample_size != 0 && (table_area < table_size || static_cast<uint64_t>(table_area) + sample_size > size))) {
        error = "its sizes do not agree";
        return false;
    }
    uint32_t tables[10];
    for (int i = 0; i < 10; i++) {
        tables[i] = get_u32(b + kDtpkTables + 4 * i);
        if (tables[i] != 0 && (tables[i] < kDtpkTablesStart || tables[i] >= table_size)) {
            error = "a table lies outside the tables";
            return false;
        }
    }
    if (tables[8] == 0 || sample_size == 0)
        return true;
    if (static_cast<uint64_t>(tables[8]) + 4 > table_size) {
        error = "its sample table lies outside the tables";
        return false;
    }
    const uint64_t count = static_cast<uint64_t>(get_u32(b + tables[8])) + 1;
    if (static_cast<uint64_t>(tables[8]) + 4 + count * kSampleRecord > table_size) {
        error = "its sample table lies outside the tables";
        return false;
    }
    for (uint64_t i = 0; i < count; i++) {
        const size_t r = tables[8] + 4 + static_cast<size_t>(i) * kSampleRecord;
        DtpkSample s;
        s.record = r;
        const uint32_t offset = get_u32(b + r);
        s.size = get_u32(b + r + 12);
        s.rate = get_u16(b + r + 10);
        s.looped = get_u16(b + r + 8) == kSampleLoopWord;
        if (static_cast<uint64_t>(offset) + s.size > sample_size) {
            error = "sample " + std::to_string(i) + " lies outside the sample area";
            return false;
        }
        s.offset = table_area + offset;
        out.push_back(s);
    }
    /* The room of each sample: up to the next sample that starts after it, or the end of the area. */
    for (DtpkSample &s : out) {
        size_t end = table_area + sample_size;
        for (const DtpkSample &t : out)
            if (t.offset > s.offset && t.offset < end)
                end = t.offset;
        s.room = end - s.offset;
    }
    if (tables[1] != 0 && tables[1] + 4 <= table_size) {
        const size_t inner = tables[1] + get_u16(b + tables[1] + 2);
        if (inner + 2 <= table_size) {
            const size_t tones = static_cast<size_t>(get_u16(b + inner)) + 1;
            for (size_t i = 0; i < tones && inner + 4 + 2 * i <= table_size; i++) {
                const size_t at = inner + get_u16(b + inner + 2 + 2 * i);
                if (at + kToneBytes <= table_size && b[at + kToneInUse] != 0)
                    add_player(out, b[at + kToneSample], "tone " + std::to_string(i));
            }
        }
    }
    if (tables[4] != 0 && tables[4] + kKeysFirst <= table_size) {
        const size_t keys = static_cast<size_t>(get_u16(b + tables[4] + kKeysLast)) + 1;
        for (size_t i = 0; i < keys && tables[4] + kKeysFirst + (i + 1) * kKeyBytes <= table_size; i++)
            add_player(out, b[tables[4] + kKeysFirst + i * kKeyBytes + kKeySample], "key " + std::to_string(i));
    }
    return true;
}

/* The banks of a file: one, or the entries of a list. False when the file is neither. */
bool dtpk_banks(const uint8_t *data, size_t size, std::vector<DtpkBank> &banks, bool &list, std::string &error) {
    banks.clear();
    list = false;
    if (dtpk_is(data, size)) {
        DtpkBank bank;
        bank.size = size;
        if (!dtpk_parse(data, size, bank.samples, error))
            return false;
        banks.push_back(bank);
        return true;
    }
    if (size < 4)
        return false;
    const uint32_t table_bytes = get_u32(data);
    if (table_bytes == 0 || table_bytes % 4 != 0 || 4 + static_cast<size_t>(table_bytes) > size)
        return false;
    const size_t first = align_up(table_bytes, kListAlign);
    size_t start = first;
    list = true;
    for (size_t i = 0; i < table_bytes / 4; i++) {
        const size_t end = first + align_up(get_u32(data + 4 + 4 * i), kListAlign);
        DtpkBank bank;
        bank.start = start;
        if (end > start) {
            if (start >= size || end > size + kListAlign || !dtpk_is(data + start, std::min(end, size) - start)) {
                banks.clear();
                list = false;
                return false;
            }
            bank.size = std::min(end, size) - start;
            std::string why;
            if (!dtpk_parse(data + start, bank.size, bank.samples, why)) {
                error = "entry " + std::to_string(i) + ": " + why;
                return false;
            }
            start = end;
        }
        banks.push_back(bank);
    }
    return !banks.empty();
}

std::string sample_name(bool list, size_t entry, size_t sample) {
    return (list ? "e" + std::to_string(entry) + "-" : std::string()) + two_digits(sample) + ".wav";
}

int dtpk_export(const std::string &path, const uint8_t *data, size_t size, const SoundFormWriter &form,
                std::string &error) {
    std::vector<DtpkBank> banks;
    bool list = false;
    std::string why;
    if (!dtpk_banks(data, size, banks, list, why)) {
        if (why.empty())
            return 0;
        error = path + ": " + why;
        return Z_ERROR_FORMAT;
    }
    std::string index = "# " + path + (list ? ": a list of " + std::to_string(banks.size()) + " banks" : ": one bank") +
                        "\n# file  rate  loop (start-end in samples)  room in bytes  played by\n";
    int count = 0;
    for (size_t e = 0; e < banks.size(); e++) {
        const DtpkBank &bank = banks[e];
        if (list)
            index += "# entry " + std::to_string(e) + ": " +
                     (bank.size == 0 ? std::string("empty")
                                     : std::to_string(bank.samples.size()) + " samples" +
                                           (bank.samples.empty() ? " (it plays those of its linked bank)" : "")) +
                     "\n";
        for (size_t i = 0; i < bank.samples.size(); i++) {
            const DtpkSample &s = bank.samples[i];
            const std::string name = sample_name(list, e, i);
            std::string line = name + "  ";
            zgc::AdpcmSample sample;
            if (s.size == 0 || !zgc::adpcm_sample_read(data + bank.start + s.offset, s.size, sample)) {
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
                form(name, wav);
                count++;
                line += std::to_string(s.rate) + "  " +
                        (sound.looped ? std::to_string(sound.loop_start) + "-" + std::to_string(sound.loop_end)
                                      : std::string("none"));
            }
            line += "  " + std::to_string(s.room) + "  " + (s.players.empty() ? std::string("-") : s.players);
            index += line + "\n";
        }
    }
    if (count == 0)
        return 0;
    form("index.txt", std::vector<uint8_t>(index.begin(), index.end()));
    return count + 1;
}

/* Reads "NN.wav" or "eE-NN.wav". */
bool parse_sample_name(const std::string &name, bool list, size_t &entry, size_t &sample) {
    size_t at = 0;
    entry = 0;
    if (list) {
        if (name.empty() || name[0] != 'e')
            return false;
        at = 1;
        const size_t begin = at;
        while (at < name.size() && name[at] >= '0' && name[at] <= '9')
            entry = entry * 10 + static_cast<size_t>(name[at++] - '0');
        if (at == begin || at >= name.size() || name[at] != '-')
            return false;
        at++;
    }
    const size_t begin = at;
    sample = 0;
    while (at < name.size() && name[at] >= '0' && name[at] <= '9')
        sample = sample * 10 + static_cast<size_t>(name[at++] - '0');
    return at - begin >= 2 && name.substr(at) == ".wav";
}

int dtpk_import(const std::string &path, const uint8_t *data, size_t size,
                const std::map<std::string, const ZGameFormFile *> &wavs, std::vector<uint8_t> &out,
                std::string &error) {
    std::vector<DtpkBank> banks;
    bool list = false;
    std::string why;
    if (!dtpk_banks(data, size, banks, list, why)) {
        if (why.empty())
            return Z_ERROR_UNSUPPORTED;
        error = path + ": " + why;
        return Z_ERROR_FORMAT;
    }
    struct Edit {
        size_t entry, sample;
        const ZGameFormFile *form;
    };
    std::vector<Edit> edits;
    for (const auto &w : wavs) {
        size_t entry = 0, sample = 0;
        if (!parse_sample_name(w.first, list, entry, sample))
            continue;
        const std::string where = zgc::form_place(path, w.first);
        if (entry >= banks.size() || sample >= banks[entry].samples.size()) {
            error = where + ": the file has no such sample";
            return Z_ERROR_FORMAT;
        }
        edits.push_back({entry, sample, w.second});
    }
    if (edits.empty())
        return Z_ERROR_UNSUPPORTED;
    out.assign(data, data + size);
    bool changed = false;
    for (const Edit &edit : edits) {
        const DtpkBank &bank = banks[edit.entry];
        const DtpkSample &s = bank.samples[edit.sample];
        const std::string where = zgc::form_place(path, sample_name(list, edit.entry, edit.sample));
        const uint8_t *body = data + bank.start + s.offset;
        zgc::AdpcmSample sample;
        if (!zgc::adpcm_sample_read(body, s.size, sample)) {
            error = where + ": the original sample has no end block, so it cannot be replaced";
            return Z_ERROR_FORMAT;
        }
        zgc::Sound sound;
        if (!zgc::wav_read(edit.form->data, edit.form->size, sound, why)) {
            error = where + ": " + why;
            return Z_ERROR_FORMAT;
        }
        if (sound.rate != s.rate) {
            error = where + ": its rate is " + std::to_string(sound.rate) + " Hz and the original's " +
                    std::to_string(s.rate) +
                    " Hz: the tones play a sample at the pitch of their tune, so an edited sample keeps the original's rate";
            return Z_ERROR_FORMAT;
        }
        std::vector<int16_t> pcm;
        zgc::adpcm_sample_decode(sample, pcm);
        if (zgc::adpcm_sample_same(sample, pcm, sound))
            continue;
        zgc::AdpcmSample edited;
        if (!zgc::adpcm_sample_encode(sample, pcm, sound, edited, why)) {
            error = where + ": " + why;
            return Z_ERROR_FORMAT;
        }
        if (edited.blocks.size() > s.room) {
            error = where + ": it takes " + std::to_string(edited.blocks.size()) + " bytes of sound memory, more than the " +
                    std::to_string(s.room) + " bytes of its original's place: shorten it";
            return Z_ERROR_RANGE;
        }
        uint8_t *place = out.data() + bank.start + s.offset;
        std::memcpy(place, edited.blocks.data(), edited.blocks.size());
        if (edited.blocks.size() < s.size)
            std::memset(place + edited.blocks.size(), 0, s.size - edited.blocks.size());
        uint8_t *record = out.data() + bank.start + s.record;
        set_u32(record + 12, static_cast<uint32_t>(edited.blocks.size()));
        if (edited.looped)
            set_u16(record + 8, kSampleLoopWord);
        else if (s.looped)
            set_u16(record + 8, 0);
        changed = true;
    }
    if (!changed)
        out.assign(data, data + size);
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

int sound_export_forms(const std::string &path, const uint8_t *data, size_t size, const SoundFormWriter &form,
                       std::string &error) {
    if (!data)
        return 0;
    const std::string lower = lower_text(path);
    if (ends_with(lower, ".adx"))
        return adx_export(path, data, size, form, error);
    if (ends_with(lower, ".dap") || ends_with(lower, ".dat") || dtpk_is(data, size))
        return dtpk_export(path, data, size, form, error);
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
    const std::string lower = lower_text(path);
    if (ends_with(lower, ".adx")) {
        auto wav = wavs.find("sound.wav");
        if (wav == wavs.end())
            return Z_ERROR_UNSUPPORTED;
        return adx_import(path, data, size, wav->second, out, error);
    }
    if (ends_with(lower, ".dap") || ends_with(lower, ".dat") || dtpk_is(data, size))
        return dtpk_import(path, data, size, wavs, out, error);
    return Z_ERROR_UNSUPPORTED;
}

} // namespace x3
