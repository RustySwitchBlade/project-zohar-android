#include "za_reverb.h"

#include "zohar/za.h"

#include <algorithm>

namespace za {

namespace {

/* Field order of a room's coefficient set. Names starting with "d" and "m" are
 * positions in the work buffer in units of four samples at the family's original
 * reverb rate of 22.05 kHz. Names starting with "v" are signed gains, 0x8000 is -1. */
enum Field {
    dAPF1,
    dAPF2,
    vIIR,
    vCOMB1,
    vCOMB2,
    vCOMB3,
    vCOMB4,
    vWALL,
    vAPF1,
    vAPF2,
    mLSAME,
    mRSAME,
    mLCOMB1,
    mRCOMB1,
    mLCOMB2,
    mRCOMB2,
    dLSAME,
    dRSAME,
    mLDIFF,
    mRDIFF,
    mLCOMB3,
    mRCOMB3,
    mLCOMB4,
    mRCOMB4,
    dLDIFF,
    dRDIFF,
    mLAPF1,
    mRAPF1,
    mLAPF2,
    mRAPF2,
    vLIN,
    vRIN,
    kFieldCount
};

struct Room {
    uint32_t work_bytes; /* size of the work area in bytes of 16-bit samples at 22.05 kHz */
    uint16_t field[kFieldCount];
};

/* The room coefficient sets of the hardware family, indexed by ZaReverbType.
 * These are data of the original sound library, not generated values. */
const Room kRooms[ZA_REVERB_TYPE_COUNT] = {
    /* off */
    {0x10, {0}},
    /* room */
    {0x26C0, {0x007D, 0x005B, 0x6D80, 0x54B8, 0xBED0, 0x0000, 0x0000, 0xBA80, 0x5800, 0x5300, 0x04D6,
              0x0333, 0x03F0, 0x0227, 0x0374, 0x01EF, 0x0334, 0x01B5, 0x0000, 0x0000, 0x0000, 0x0000,
              0x0000, 0x0000, 0x0000, 0x0000, 0x01B4, 0x0136, 0x00B8, 0x005C, 0x8000, 0x8000}},
    /* studio A, small */
    {0x1F40, {0x0033, 0x0025, 0x70F0, 0x4FA8, 0xBCE0, 0x4410, 0xC0F0, 0x9C00, 0x5280, 0x4EC0, 0x03E4,
              0x031B, 0x03A4, 0x02AF, 0x0372, 0x0266, 0x031C, 0x025D, 0x025C, 0x018E, 0x022F, 0x0135,
              0x01D2, 0x00B7, 0x018F, 0x00B5, 0x00B4, 0x0080, 0x004C, 0x0026, 0x8000, 0x8000}},
    /* studio B, medium */
    {0x4840, {0x00B1, 0x007F, 0x70F0, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xB4C0, 0x5280, 0x4EC0, 0x0904,
              0x076B, 0x0824, 0x065F, 0x07A2, 0x0616, 0x076C, 0x05ED, 0x05EC, 0x042E, 0x050F, 0x0305,
              0x0462, 0x02B7, 0x042F, 0x0265, 0x0264, 0x01B2, 0x0100, 0x0080, 0x8000, 0x8000}},
    /* studio C, large */
    {0x6FE0, {0x00E3, 0x00A9, 0x6F60, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xA680, 0x5680, 0x52C0, 0x0DFB,
              0x0B58, 0x0D09, 0x0A3C, 0x0BD9, 0x0973, 0x0B59, 0x08DA, 0x08D9, 0x05E9, 0x07EC, 0x04B0,
              0x06EF, 0x03D2, 0x05EA, 0x031D, 0x031C, 0x0238, 0x0154, 0x00AA, 0x8000, 0x8000}},
    /* hall */
    {0xADE0, {0x01A5, 0x0139, 0x6000, 0x5000, 0x4C00, 0xB800, 0xBC00, 0xC000, 0x6000, 0x5C00, 0x15BA,
              0x11BB, 0x14C2, 0x10BD, 0x11BC, 0x0DC1, 0x11C0, 0x0DC3, 0x0DC0, 0x09C1, 0x0BC4, 0x07C1,
              0x0A00, 0x06CD, 0x09C2, 0x05C1, 0x05C0, 0x041A, 0x0274, 0x013A, 0x8000, 0x8000}},
    /* space echo */
    {0xF6C0, {0x033D, 0x0231, 0x7E00, 0x5000, 0xB400, 0xB000, 0x4C00, 0xB000, 0x6000, 0x5400, 0x1ED6,
              0x1A31, 0x1D14, 0x183B, 0x1BC2, 0x16B2, 0x1A32, 0x15EF, 0x15EE, 0x1055, 0x1334, 0x0F2D,
              0x11F6, 0x0C5D, 0x1056, 0x0AE1, 0x0AE0, 0x07A2, 0x0464, 0x0232, 0x8000, 0x8000}},
    /* echo */
    {0x18040, {0x0001, 0x0001, 0x7FFF, 0x7FFF, 0x0000, 0x0000, 0x0000, 0x8100, 0x0000, 0x0000, 0x1FFF,
               0x0FFF, 0x1005, 0x0005, 0x0000, 0x0000, 0x1005, 0x0005, 0x0000, 0x0000, 0x0000, 0x0000,
               0x0000, 0x0000, 0x0000, 0x0000, 0x1004, 0x1002, 0x0004, 0x0002, 0x8000, 0x8000}},
    /* delay */
    {0x18040, {0x0001, 0x0001, 0x7FFF, 0x7FFF, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x1FFF,
               0x0FFF, 0x1005, 0x0005, 0x0000, 0x0000, 0x1005, 0x0005, 0x0000, 0x0000, 0x0000, 0x0000,
               0x0000, 0x0000, 0x0000, 0x0000, 0x1004, 0x1002, 0x0004, 0x0002, 0x8000, 0x8000}},
    /* pipe, half echo */
    {0x3C00, {0x0017, 0x0013, 0x70F0, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0x8500, 0x5F80, 0x54C0, 0x0371,
              0x02AF, 0x02E5, 0x01DF, 0x02B0, 0x01D7, 0x0358, 0x026A, 0x01D6, 0x011E, 0x012D, 0x00B1,
              0x011F, 0x0059, 0x01A0, 0x00E3, 0x0058, 0x0040, 0x0028, 0x0014, 0x8000, 0x8000}},
};

/* Positions are in units of 8 bytes, four 16-bit samples of the work buffer. The console of
 * the original runs its reverb at 24 kHz (half of its 48 kHz output) on these same sets, which
 * the family's older chip ran at 22.05 kHz: the sound driver sizes the work area for a room
 * with these values (0x6FE0 bytes for Studio C), so the rooms are not stretched to keep the
 * older chip's timing. */
uint32_t samples_from_units(uint32_t units) {
    return units * 4u;
}

/* The 10 symmetric non-zero even-index tap pairs of the hardware's 39-tap half-band filter
 * (indices 2*j and 38 - 2*j, in units of 1/32768; all odd taps are 0 except the centre tap 19
 * which is 16384 = 1 << 14). Sum of |taps| = 47526, so 47526 * 32768 < INT32_MAX: folding
 * symmetric pairs tap * (a + b) is 100% bit-exact with no int32 overflow. */
const int32_t kHalfTaps[10] = {-1, 2, -10, 35, -103, 266, -616, 1332, -2960, 10246};

int32_t gain(uint16_t word) {
    return static_cast<int16_t>(word);
}

} // namespace

void Reverb::configure(int type, int delay, int feedback) {
    if (type < 0 || type >= ZA_REVERB_TYPE_COUNT)
        type = ZA_REVERB_OFF;
    const bool has_delay = type == ZA_REVERB_ECHO || type == ZA_REVERB_DELAY;
    const bool has_feedback = type == ZA_REVERB_ECHO;
    if (!has_delay || delay < 1 || delay > 127)
        delay = 0;
    if (!has_feedback || feedback < 1 || feedback > 127)
        feedback = 0;
    if (type == type_ && delay == delay_ && feedback == feedback_ && (type == ZA_REVERB_OFF || !buffer_.empty()))
        return;
    type_ = type;
    delay_ = delay;
    feedback_ = feedback;
    position_ = 0;
    odd_ = false;
    input_count_ = output_count_ = 0;
    settled_ = false;
    settled_steps_ = 0;
    silent_frames_ = kInputHistory; /* both histories are cleared below */
    zero_results_ = kOutputHistory;
    for (int side = 0; side < 2; side++) {
        for (int16_t &v : input_[side])
            v = 0;
        for (int16_t &v : output_[side])
            v = 0;
    }
    if (type == ZA_REVERB_OFF) {
        buffer_.clear();
        turn_.clear();
        return;
    }

    uint32_t f[kFieldCount];
    for (int i = 0; i < kFieldCount; i++)
        f[i] = kRooms[type].field[i];
    if (delay != 0) {
        /* The echo rooms place their taps at a fixed distance plus the echo time.
         * 127 gives the room's own positions. */
        const uint32_t whole = (static_cast<uint32_t>(delay) << 13) / 127u;
        const uint32_t half = (static_cast<uint32_t>(delay) << 12) / 127u;
        f[mLSAME] = whole - f[dAPF1];
        f[mRSAME] = half - f[dAPF2];
        f[mLCOMB1] = f[mRCOMB1] + half;
        f[dLSAME] = f[dRSAME] + half;
        f[mLAPF1] = f[mLAPF2] + half;
        f[mRAPF1] = f[mRAPF2] + half;
    }
    if (feedback != 0)
        f[vWALL] = static_cast<uint16_t>(-(feedback << 8));

    const uint32_t size = kRooms[type].work_bytes / 2u;
    buffer_.assign(size, 0);
    /* A cleared network with a silent input gives zeros at every position: it is settled. */
    turn_.assign(static_cast<size_t>(size) * 4u, 0);
    settled_ = shortcut_;
    cleared_ = true;

    auto at = [&](Field field) { return samples_from_units(f[field]) % size; };
    apf1_delay_ = samples_from_units(f[dAPF1]);
    apf2_delay_ = samples_from_units(f[dAPF2]);
    apf1_back_ = size - apf1_delay_ % size;
    apf2_back_ = size - apf2_delay_ % size;
    iir_ = gain(static_cast<uint16_t>(f[vIIR]));
    wall_ = gain(static_cast<uint16_t>(f[vWALL]));
    apf1_gain_ = gain(static_cast<uint16_t>(f[vAPF1]));
    apf2_gain_ = gain(static_cast<uint16_t>(f[vAPF2]));
    for (int i = 0; i < 4; i++)
        comb_gain_[i] = gain(static_cast<uint16_t>(f[vCOMB1 + i]));

    left_.same = at(mLSAME);
    left_.same_source = at(dLSAME);
    left_.diff = at(mLDIFF);
    left_.diff_source = at(dRDIFF);
    left_.comb[0] = at(mLCOMB1);
    left_.comb[1] = at(mLCOMB2);
    left_.comb[2] = at(mLCOMB3);
    left_.comb[3] = at(mLCOMB4);
    left_.apf1 = at(mLAPF1);
    left_.apf2 = at(mLAPF2);
    left_.input_gain = gain(static_cast<uint16_t>(f[vLIN]));

    right_.same = at(mRSAME);
    right_.same_source = at(dRSAME);
    right_.diff = at(mRDIFF);
    right_.diff_source = at(dLDIFF);
    right_.comb[0] = at(mRCOMB1);
    right_.comb[1] = at(mRCOMB2);
    right_.comb[2] = at(mRCOMB3);
    right_.comb[3] = at(mRCOMB4);
    right_.apf1 = at(mRAPF1);
    right_.apf2 = at(mRAPF2);
    right_.input_gain = gain(static_cast<uint16_t>(f[vRIN]));
}

/* position_ is below the buffer size and every tap offset below twice the size (the taps that
 * look back add the size first), so two subtractions at most give what the remainder gives. */
static inline uint32_t wrap(uint32_t at, uint32_t size) {
    if (at >= size)
        at -= size;
    if (at >= size)
        at -= size;
    return at;
}

int32_t Reverb::read(uint32_t offset) const {
    const uint32_t size = static_cast<uint32_t>(buffer_.size());
    return buffer_[wrap(position_ + offset, size)];
}

void Reverb::write(uint32_t offset, int32_t value) {
    if (!enabled_)
        return;
    const uint32_t size = static_cast<uint32_t>(buffer_.size());
    int16_t &sample = buffer_[wrap(position_ + offset, size)];
    const int16_t v = static_cast<int16_t>(clamp16(value));
    if (sample != v) {
        sample = v;
        changed_ = true;
        cleared_ = false;
    }
}

void Reverb::set_enabled(bool enabled) {
    /* A disabled reverb does not write: the turn it repeats is not the enabled one's, unless the
     * buffer is still cleared, where a write would write zeros. */
    if (enabled != enabled_ && !cleared_) {
        settled_ = false;
        settled_steps_ = 0;
    }
    enabled_ = enabled;
}

void Reverb::set_shortcut(bool on) {
    shortcut_ = on;
    settled_ = false;
    settled_steps_ = 0;
}

/* Called after the step made at work buffer position at, with the midpoints that followed it. */
void Reverb::note_step(uint32_t at, int32_t middle_left, int32_t middle_right) {
    if (!shortcut_ || changed_ || silent_frames_ < kInputHistory) {
        settled_steps_ = 0;
        return;
    }
    const uint32_t newest = (output_count_ - 1u) % kOutputHistory;
    int16_t *entry = &turn_[static_cast<size_t>(at) * 4u];
    entry[0] = output_[0][newest];
    entry[1] = output_[1][newest];
    entry[2] = static_cast<int16_t>(middle_left);
    entry[3] = static_cast<int16_t>(middle_right);
    /* A midpoint takes the latest twenty results: the first steps of a quiet run still see
     * results from before it, so the run must outlast a turn by the output history. */
    if (++settled_steps_ >= static_cast<uint32_t>(buffer_.size()) + kOutputHistory)
        settled_ = true;
}

int32_t Reverb::side_step(const Side &s, int32_t in) {
    const uint32_t size = static_cast<uint32_t>(buffer_.size());
    const int32_t input = (in * s.input_gain) >> 15;

    /* Reflections: a one-pole low-pass of input plus wall feedback, same side and cross side. */
    const int32_t same_previous = read(s.same + size - 1);
    const int32_t same_target = clamp16(input + ((read(s.same_source) * wall_) >> 15));
    const int32_t same_delta = static_cast<int32_t>((static_cast<int64_t>(same_target - same_previous) * iir_) >> 15);
    write(s.same, same_delta + same_previous);
    const int32_t diff_previous = read(s.diff + size - 1);
    const int32_t diff_target = clamp16(input + ((read(s.diff_source) * wall_) >> 15));
    const int32_t diff_delta = static_cast<int32_t>((static_cast<int64_t>(diff_target - diff_previous) * iir_) >> 15);
    write(s.diff, diff_delta + diff_previous);

    /* Early echoes: four taps. */
    int32_t out = 0;
    for (int i = 0; i < 4; i++)
        out += (read(s.comb[i]) * comb_gain_[i]) >> 15;
    out = clamp16(out);

    /* Two all-pass filters in series. */
    int32_t delayed = read(s.apf1 + apf1_back_);
    out = clamp16(out - ((delayed * apf1_gain_) >> 15));
    write(s.apf1, out);
    out = clamp16(((out * apf1_gain_) >> 15) + delayed);

    delayed = read(s.apf2 + apf2_back_);
    out = clamp16(out - ((delayed * apf2_gain_) >> 15));
    write(s.apf2, out);
    out = clamp16(((out * apf2_gain_) >> 15) + delayed);
    return out;
}

void Reverb::step(int32_t in_left, int32_t in_right) {
    const uint32_t at = output_count_ % kOutputHistory;
    output_[0][at] = static_cast<int16_t>(clamp16(side_step(left_, in_left)));
    output_[1][at] = static_cast<int16_t>(clamp16(side_step(right_, in_right)));
    output_count_++;
    position_ = wrap(position_ + 1, static_cast<uint32_t>(buffer_.size()));
    if (output_[0][at] != 0 || output_[1][at] != 0)
        zero_results_ = 0;
    else if (zero_results_ < kOutputHistory)
        zero_results_++;
}

/* The filtered input at the newest 48 kHz frame. */
int32_t Reverb::downsample(int side) const {
    if (silent_frames_ >= kInputHistory)
        return 0; /* every tap reads a zero */
    const int16_t *in = input_[side];
    const uint32_t base = input_count_ - 1u;
    constexpr uint32_t kMask = static_cast<uint32_t>(kInputHistory - 1);
    int32_t sum = static_cast<int32_t>(in[(base - 19u) & kMask]) * 16384;
    for (uint32_t j = 0; j < 10u; j++) {
        const uint32_t k = j * 2u;
        const int32_t a = in[(base - k) & kMask];
        const int32_t b = in[(base - (38u - k)) & kMask];
        sum += kHalfTaps[j] * (a + b);
    }
    return clamp16(sum >> 15);
}

/* The output half way between the 24 kHz results ten and nine steps back: the even taps of
 * the filter over the latest twenty results, with the gain of the zero-stuffed upsampling. */
int32_t Reverb::upsample_midpoint(int side) const {
    if (zero_results_ >= 20)
        return 0; /* every tap reads a zero */
    const int16_t *out = output_[side];
    const uint32_t base = output_count_ - 1u;
    constexpr uint32_t kMask = static_cast<uint32_t>(kOutputHistory - 1);
    int32_t sum = 0;
    for (uint32_t j = 0; j < 10u; j++) {
        const int32_t a = out[(base - j) & kMask];
        const int32_t b = out[(base - (19u - j)) & kMask];
        sum += kHalfTaps[j] * (a + b);
    }
    return clamp16((sum * 2) >> 15);
}

void Reverb::frame(int32_t in_left, int32_t in_right, int32_t *out_left, int32_t *out_right) {
    if (type_ == ZA_REVERB_OFF || buffer_.empty()) {
        *out_left = 0;
        *out_right = 0;
        return;
    }
    const int16_t left = static_cast<int16_t>(clamp16(in_left));
    const int16_t right = static_cast<int16_t>(clamp16(in_right));
    if (left != 0 || right != 0) {
        silent_frames_ = 0;
        settled_ = false;
        settled_steps_ = 0;
    } else if (silent_frames_ < kInputHistory) {
        silent_frames_++;
    }
    const uint32_t at = input_count_ % kInputHistory;
    input_[0][at] = left;
    input_[1][at] = right;
    input_count_++;
    if (odd_ && settled_) {
        /* The network would compute what it computed one turn ago at this position. */
        const int16_t *entry = &turn_[static_cast<size_t>(position_) * 4u];
        const uint32_t out_at = output_count_ % kOutputHistory;
        output_[0][out_at] = entry[0];
        output_[1][out_at] = entry[1];
        output_count_++;
        position_ = wrap(position_ + 1, static_cast<uint32_t>(buffer_.size()));
        if (entry[0] != 0 || entry[1] != 0)
            zero_results_ = 0;
        else if (zero_results_ < kOutputHistory)
            zero_results_++;
        *out_left = entry[2];
        *out_right = entry[3];
        settled_frames_ += 2;
    } else if (odd_) {
        /* Second frame of a pair: run the network on the filtered input, then output the
         * point half way between the results ten and nine steps back. */
        const uint32_t step_at = position_;
        changed_ = false;
        step(downsample(0), downsample(1));
        *out_left = upsample_midpoint(0);
        *out_right = upsample_midpoint(1);
        note_step(step_at, *out_left, *out_right);
    } else {
        /* First frame: the result nine steps back itself (the filter's centre tap). */
        *out_left = output_[0][(output_count_ - 10u) % kOutputHistory];
        *out_right = output_[1][(output_count_ - 10u) % kOutputHistory];
    }
    odd_ = !odd_;
}

} // namespace za
