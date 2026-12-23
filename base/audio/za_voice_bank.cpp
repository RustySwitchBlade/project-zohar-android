#include "zohar/za.h"

#include "za_reverb.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <vector>

namespace {

using za::clamp16;

/* ---- Interpolation table ---- */

/* The interpolation table of the hardware family: 512 weights in units of 1/32768 that
 * resemble a Gaussian bell. These are measured values of the sound chip, as published in the
 * public hardware documentation of the family (the sound processor chapter of the "psx-spx"
 * reference), not computed ones. The four weights used for one output sample sum to 0x7F7F
 * to 0x7F81, slightly less than one, which the hardware does too.
 *
 * Layout: entry n is the weight of a sample at a distance of (511.5 - n) / 256 sample periods
 * from the play position. */
const int16_t kInterpolation[512] = {
    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,    -1,
    0,     0,     0,     0,     0,     0,     0,     1,     1,     1,     1,     2,     2,     2,     3,     3,
    3,     4,     4,     5,     5,     6,     7,     7,     8,     9,     9,     10,    11,    12,    13,    14,
    15,    16,    17,    18,    19,    21,    22,    24,    25,    27,    28,    30,    32,    33,    35,    37,
    39,    41,    44,    46,    48,    51,    53,    56,    58,    61,    64,    67,    70,    73,    77,    80,
    84,    87,    91,    95,    99,    103,   107,   111,   116,   120,   125,   130,   135,   140,   145,   150,
    156,   161,   167,   173,   179,   186,   192,   199,   205,   212,   219,   227,   234,   242,   250,   257,
    266,   274,   283,   291,   300,   309,   319,   328,   338,   348,   358,   369,   379,   390,   401,   412,
    424,   436,   448,   460,   473,   485,   498,   512,   525,   539,   553,   567,   582,   597,   612,   627,
    643,   659,   675,   692,   708,   726,   743,   761,   779,   797,   816,   835,   854,   874,   894,   914,
    935,   956,   977,   999,   1020,  1043,  1066,  1089,  1112,  1136,  1160,  1184,  1209,  1234,  1260,  1286,
    1312,  1339,  1366,  1394,  1422,  1450,  1479,  1508,  1537,  1567,  1598,  1628,  1660,  1691,  1723,  1756,
    1789,  1822,  1856,  1890,  1924,  1959,  1995,  2031,  2067,  2104,  2141,  2179,  2217,  2256,  2295,  2334,
    2374,  2415,  2456,  2497,  2539,  2582,  2624,  2668,  2712,  2756,  2801,  2846,  2892,  2938,  2985,  3032,
    3079,  3128,  3176,  3225,  3275,  3325,  3376,  3427,  3479,  3531,  3584,  3637,  3691,  3745,  3799,  3855,
    3910,  3967,  4023,  4081,  4138,  4197,  4255,  4315,  4374,  4435,  4495,  4557,  4619,  4681,  4744,  4807,
    4871,  4935,  5000,  5065,  5131,  5197,  5264,  5332,  5399,  5468,  5536,  5606,  5676,  5746,  5817,  5888,
    5959,  6032,  6104,  6177,  6251,  6325,  6400,  6475,  6550,  6626,  6702,  6779,  6856,  6934,  7012,  7091,
    7170,  7249,  7329,  7409,  7490,  7571,  7653,  7735,  7817,  7900,  7983,  8066,  8150,  8234,  8319,  8404,
    8489,  8575,  8661,  8748,  8834,  8922,  9009,  9097,  9185,  9273,  9362,  9451,  9541,  9630,  9720,  9811,
    9901,  9992,  10083, 10174, 10266, 10358, 10450, 10542, 10635, 10727, 10820, 10913, 11007, 11100, 11194, 11288,
    11382, 11476, 11571, 11665, 11760, 11855, 11950, 12045, 12140, 12236, 12331, 12427, 12522, 12618, 12714, 12809,
    12905, 13001, 13097, 13193, 13289, 13385, 13481, 13577, 13673, 13769, 13865, 13961, 14056, 14152, 14248, 14343,
    14439, 14534, 14630, 14725, 14820, 14915, 15010, 15104, 15199, 15293, 15387, 15481, 15575, 15669, 15762, 15855,
    15948, 16041, 16133, 16226, 16317, 16409, 16500, 16592, 16682, 16773, 16863, 16953, 17042, 17131, 17220, 17308,
    17396, 17484, 17571, 17658, 17744, 17830, 17916, 18001, 18086, 18170, 18254, 18337, 18420, 18502, 18584, 18665,
    18746, 18826, 18905, 18985, 19063, 19141, 19219, 19295, 19372, 19447, 19522, 19597, 19671, 19744, 19816, 19888,
    19959, 20030, 20100, 20169, 20238, 20306, 20373, 20439, 20505, 20570, 20634, 20698, 20760, 20822, 20884, 20944,
    21004, 21063, 21121, 21178, 21235, 21290, 21345, 21399, 21452, 21505, 21556, 21607, 21657, 21706, 21754, 21801,
    21848, 21893, 21938, 21982, 22025, 22066, 22107, 22148, 22187, 22225, 22262, 22299, 22334, 22369, 22402, 22435,
    22467, 22498, 22527, 22556, 22584, 22611, 22637, 22662, 22686, 22709, 22731, 22752, 22772, 22791, 22809, 22826,
    22842, 22857, 22872, 22885, 22897, 22908, 22918, 22927, 22935, 22942, 22948, 22953, 22957, 22960, 22962, 22963,
};

/* ---- ADPCM ---- */

/* Predictor coefficients of the five filters in units of 1/64: previous sample, the one before. */
const int kPredictor[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};

/* Decodes one 16-byte block to 28 samples. previous1 and previous2 carry the
 * predictor history from block to block. */
void decode_block(const uint8_t *block, int16_t *out, int32_t *previous1, int32_t *previous2) {
    int shift = block[0] & 15;
    int filter = block[0] >> 4;
    if (shift > 12)
        shift = 9; /* the hardware treats the three unused shift values this way */
    if (filter > 4)
        filter = 0; /* not defined by the hardware family, decoded without prediction */
    const int k1 = kPredictor[filter][0], k2 = kPredictor[filter][1];
    int32_t p1 = *previous1, p2 = *previous2;
    for (int i = 0; i < ZA_BLOCK_SAMPLES; i++) {
        const int nibble = (block[2 + i / 2] >> ((i & 1) * 4)) & 15;
        const int32_t delta = static_cast<int16_t>(nibble << 12) >> shift;
        const int32_t sample = clamp16(delta + ((p1 * k1 + p2 * k2 + 32) >> 6));
        out[i] = static_cast<int16_t>(sample);
        p2 = p1;
        p1 = sample;
    }
    *previous1 = p1;
    *previous2 = p2;
}

/* Evaluates the squared-error score of encoding 28 samples with one filter and one shift without
 * packing nibbles, stopping early once error reaches limit. */
int64_t score_block_with(const int16_t *in, int filter, int shift, int32_t p1, int32_t p2, int64_t limit) {
    const int k1 = kPredictor[filter][0], k2 = kPredictor[filter][1];
    int64_t error = 0;
    for (int i = 0; i < ZA_BLOCK_SAMPLES; i++) {
        const int32_t prediction = (p1 * k1 + p2 * k2 + 32) >> 6;
        const int64_t scaled = (static_cast<int64_t>(in[i]) - prediction) * (int64_t{1} << shift);
        int nibble = static_cast<int>((scaled + (scaled >= 0 ? 2048 : -2048)) / 4096);
        nibble = nibble < -8 ? -8 : nibble > 7 ? 7 : nibble;
        const int32_t delta = static_cast<int16_t>((nibble & 15) << 12) >> shift;
        const int32_t sample = clamp16(delta + prediction);
        const int64_t difference = static_cast<int64_t>(sample) - in[i];
        error += difference * difference;
        if (limit >= 0 && error >= limit)
            return error;
        p2 = p1;
        p1 = sample;
    }
    return error;
}

/* Encodes 28 samples with one filter and one shift into block, from the history in previous1 and
 * previous2, which are advanced, and returns the sum of the squared differences of the decoded
 * samples from the samples. */
int64_t encode_block_with(const int16_t *in, int filter, int shift, uint8_t *block, int32_t *previous1,
                          int32_t *previous2) {
    const int k1 = kPredictor[filter][0], k2 = kPredictor[filter][1];
    int32_t p1 = *previous1, p2 = *previous2;
    int64_t error = 0;
    block[0] = static_cast<uint8_t>((filter << 4) | shift);
    std::memset(block + 2, 0, ZA_BLOCK_BYTES - 2);
    for (int i = 0; i < ZA_BLOCK_SAMPLES; i++) {
        const int32_t prediction = (p1 * k1 + p2 * k2 + 32) >> 6;
        /* The nibble whose delta, (nibble << 12) >> shift, lies nearest the difference. */
        const int64_t scaled = (static_cast<int64_t>(in[i]) - prediction) * (int64_t{1} << shift);
        int nibble = static_cast<int>((scaled + (scaled >= 0 ? 2048 : -2048)) / 4096);
        nibble = nibble < -8 ? -8 : nibble > 7 ? 7 : nibble;
        const int32_t delta = static_cast<int16_t>((nibble & 15) << 12) >> shift;
        const int32_t sample = clamp16(delta + prediction);
        const int64_t difference = static_cast<int64_t>(sample) - in[i];
        error += difference * difference;
        block[2 + i / 2] = static_cast<uint8_t>(block[2 + i / 2] | ((nibble & 15) << ((i & 1) * 4)));
        p2 = p1;
        p1 = sample;
    }
    *previous1 = p1;
    *previous2 = p2;
    return error;
}

/* ---- Rate law shared by envelopes and volume sweeps ---- */

struct RateStep {
    uint32_t wait; /* output frames between level changes, 0 for never */
    int32_t delta;
};

RateStep rate_step(int shift, int step_bits, bool decrease, bool exponential, int32_t level) {
    RateStep r;
    if (shift == 31 && step_bits == 3) {
        r.wait = 0;
        r.delta = 0;
        return r;
    }
    r.wait = 1u << (shift > 11 ? shift - 11 : 0);
    r.delta = (decrease ? -8 + step_bits : 7 - step_bits) * (1 << (shift < 11 ? 11 - shift : 0));
    if (exponential && !decrease && level > 0x6000)
        r.wait *= 4;
    if (exponential && decrease)
        r.delta = (r.delta * level) >> 15;
    return r;
}

/* ---- Volume with sweep ---- */

struct Volume {
    uint16_t word = 0;
    int32_t magnitude = 0; /* sweep level, 0..0x7FFF */
    int32_t level = 0;     /* the level in use, -0x8000..0x7FFF */
    uint32_t wait = 0;

    void set(uint16_t w) {
        const uint16_t prev = word;
        word = w;
        if (!(w & 0x8000)) {
            wait = 0;
            level = static_cast<int16_t>(static_cast<uint16_t>(w << 1));
            magnitude = level < 0 ? (level == -0x8000 ? 0x7FFF : -level) : level;
        } else {
            if ((prev & 0xE07Fu) != (w & 0xE07Fu))
                wait = 0;
            level = (w & 0x1000) ? -magnitude : magnitude;
        }
    }
    void frame() {
        if (!(word & 0x8000))
            return;
        const bool decrease = (word & 0x2000) != 0;
        const RateStep r = rate_step((word >> 2) & 31, word & 3, decrease, (word & 0x4000) != 0, magnitude);
        if (r.wait == 0)
            return;
        if (wait == 0)
            wait = r.wait;
        if (--wait > 0)
            return;
        magnitude += r.delta;
        if (magnitude < 0)
            magnitude = 0;
        if (magnitude > 0x7FFF)
            magnitude = 0x7FFF;
        level = (word & 0x1000) ? -magnitude : magnitude;
    }
};

/* ---- Voice ---- */

struct Voice {
    /* Parameters. */
    uint32_t start = 0;
    uint16_t pitch = 0;
    uint16_t envelope1 = 0, envelope2 = 0;
    Volume volume[2];
    uint8_t group = ZA_GROUP_NONE; /* the mix group the voice's output is scaled by */

    /* Play state. */
    bool active = false;
    uint32_t address = 0; /* the block being played */
    uint32_t loop = 0;
    uint8_t flags = 0; /* flag byte of the block being played */
    int16_t block[ZA_BLOCK_SAMPLES] = {};
    int sample_index = 0;
    uint32_t fraction = 0;   /* 12 bits */
    int32_t history[4] = {}; /* the four most recent samples, oldest first */
    int32_t previous1 = 0, previous2 = 0;
    int32_t sample = 0; /* last sample before the envelope */
    int32_t output = 0; /* last sample after the envelope */

    /* Envelope. */
    int phase = ZA_PHASE_OFF;
    int32_t level = 0;
    uint32_t envelope_wait = 0;
};

struct Core {
    uint32_t noise = 0, pitch_mod = 0, reverb_send = 0, dry = 0x00FFFFFF;
    Volume master[2];
    int noise_clock = 0;
    int32_t noise_timer = 0;
    uint16_t noise_level = 1;
    za::Reverb reverb;
    int32_t depth[2] = {0, 0};
    int32_t input_volume[2] = {0, 0}; /* external input volume, a plain signed 16-bit value */
};

struct AddressSlot {
    uint32_t address = 0;
    void (*callback)(void *) = nullptr;
    void *user = nullptr;
};

struct Stream {
    std::vector<int16_t> ring; /* allocated at the first write */
    uint32_t read = 0, count = 0;
    ZaPcmPull pull = nullptr;
    void *pull_user = nullptr;
    int32_t volume[2] = {ZA_PCM_VOLUME_UNITY, ZA_PCM_VOLUME_UNITY};
    uint8_t group = ZA_GROUP_NONE;
};

const int kChunkFrames = 256;

/* ---- Mix group levels ----
 * Levels are 16.16 fixed point, 0x10000 for full level. The targets are process-wide and set from
 * any thread; each bank ramps its own present levels toward them while it renders. */
const int32_t kLevelUnity = 0x10000;
/* A ramp from silence to full lasts 480 output frames (10 ms): one step per frame. */
const int32_t kLevelStep = kLevelUnity / 480 + 1;
/* The index of the master level in the arrays of levels. */
const int kMaster = ZA_GROUP_COUNT;

std::atomic<int32_t> g_level_target[ZA_GROUP_COUNT + 1] = {kLevelUnity, kLevelUnity, kLevelUnity,
                                                           kLevelUnity, kLevelUnity, kLevelUnity};

int32_t level_to_fixed(float level) {
    if (!(level > 0.0f))
        return 0;
    if (level >= 1.0f)
        return kLevelUnity;
    return static_cast<int32_t>(level * static_cast<float>(kLevelUnity) + 0.5f);
}

/* The sample scaled by a level; a full level passes it unchanged. */
inline int32_t scaled(int32_t sample, int32_t level) {
    return level == kLevelUnity ? sample : static_cast<int32_t>((static_cast<int64_t>(sample) * level) >> 16);
}

} // namespace

struct ZaBank {
    std::recursive_mutex mutex;
    std::vector<uint8_t> memory;
    int voice_count = 0;
    Voice voices[ZA_MAX_VOICES];
    Core cores[ZA_CORES];
    uint64_t end_flags = 0;
    AddressSlot slots[ZA_ADDRESS_SLOTS];
    uint32_t pending_slots = 0;
    Stream streams[ZA_PCM_STREAMS];
    int interpolation = ZA_INTERPOLATION_TABLE;
    int frames_per_tick = 0;
    int tick_countdown = 0;
    void (*tick)(void *) = nullptr;
    void *tick_user = nullptr;
    uint64_t frames_rendered = 0;
    int peak[2] = {0, 0}; /* largest absolute output samples since za_bank_take_peak */
    /* The levels of the mix groups and of the master as this bank plays them now, and what they
     * ramp toward (read from the process-wide targets once per piece of rendering). */
    int32_t level_now[ZA_GROUP_COUNT + 1] = {kLevelUnity, kLevelUnity, kLevelUnity, kLevelUnity, kLevelUnity, kLevelUnity};
    int32_t level_goal[ZA_GROUP_COUNT + 1] = {kLevelUnity, kLevelUnity, kLevelUnity, kLevelUnity, kLevelUnity, kLevelUnity};
    bool levels_active = false; /* some level is not full, or ramps toward another */
};

namespace {

using Guard = std::lock_guard<std::recursive_mutex>;

bool valid_voice(const ZaBank *b, int voice) {
    return b && voice >= 0 && voice < b->voice_count;
}
bool valid_core(const ZaBank *b, int core) {
    return b && core >= 0 && core < ZA_CORES;
}
bool valid_stream(const ZaBank *b, int stream) {
    return b && stream >= 0 && stream < ZA_PCM_STREAMS;
}

/* Reads the block at the voice's address, notes address callbacks and decodes it. */
void load_block(ZaBank *b, Voice &v) {
    const uint32_t size = static_cast<uint32_t>(b->memory.size());
    v.address %= size;
    uint8_t wrapped[ZA_BLOCK_BYTES];
    const uint8_t *bytes;
    if (v.address + ZA_BLOCK_BYTES <= size) {
        bytes = b->memory.data() + v.address;
    } else {
        for (uint32_t i = 0; i < ZA_BLOCK_BYTES; i++)
            wrapped[i] = b->memory[(v.address + i) % size];
        bytes = wrapped;
    }
    for (int s = 0; s < ZA_ADDRESS_SLOTS; s++) {
        const AddressSlot &slot = b->slots[s];
        if (slot.callback && (slot.address + size - v.address) % size < ZA_BLOCK_BYTES)
            b->pending_slots |= 1u << s;
    }
    v.flags = bytes[1];
    /* A block with the loop start flag copies its address into the loop address whenever the
     * voice reaches it, also over an address written by hand before. */
    if (v.flags & ZA_BLOCK_LOOP_START)
        v.loop = v.address;
    decode_block(bytes, v.block, &v.previous1, &v.previous2);
}

void stop_voice(Voice &v) {
    v.active = false;
    v.phase = ZA_PHASE_OFF;
    v.level = 0;
    v.envelope_wait = 0;
    v.output = 0;
}

void key_on(ZaBank *b, int index) {
    Voice &v = b->voices[index];
    v.active = true;
    v.address = v.start;
    v.loop = v.start % static_cast<uint32_t>(b->memory.size());
    v.previous1 = v.previous2 = 0;
    v.history[0] = v.history[1] = v.history[2] = 0;
    v.fraction = 0;
    v.sample_index = 0;
    v.sample = v.output = 0;
    v.phase = ZA_PHASE_ATTACK;
    v.level = 0;
    v.envelope_wait = 0;
    b->end_flags &= ~(1ull << index);
    load_block(b, v);
    v.history[3] = v.block[0];
}

/* Moves the play position one source sample forward. */
void advance_sample(ZaBank *b, int index) {
    Voice &v = b->voices[index];
    if (++v.sample_index == ZA_BLOCK_SAMPLES) {
        v.sample_index = 0;
        if (v.flags & ZA_BLOCK_END) {
            b->end_flags |= 1ull << index;
            v.address = v.loop;
            if (!(v.flags & ZA_BLOCK_REPEAT)) {
                stop_voice(v);
                return;
            }
        } else {
            v.address += ZA_BLOCK_BYTES;
        }
        load_block(b, v);
    }
    v.history[0] = v.history[1];
    v.history[1] = v.history[2];
    v.history[2] = v.history[3];
    v.history[3] = v.block[v.sample_index];
}

/* One output frame of the envelope generator. */
void envelope_frame(Voice &v) {
    /* Whenever envelope_wait > 1, the active phase has a non-zero wait (every phase change or
     * rate register edit resets envelope_wait to 0) and level does not change until wait hits 0. */
    if (v.envelope_wait > 1) {
        v.envelope_wait--;
        return;
    }
    int shift = 0, step_bits = 0;
    bool decrease = false, exponential = false;
    switch (v.phase) {
    case ZA_PHASE_ATTACK:
        shift = (v.envelope1 >> 10) & 31;
        step_bits = (v.envelope1 >> 8) & 3;
        exponential = (v.envelope1 & 0x8000) != 0;
        break;
    case ZA_PHASE_DECAY:
        shift = (v.envelope1 >> 4) & 15;
        decrease = true;
        exponential = true;
        break;
    case ZA_PHASE_SUSTAIN:
        shift = (v.envelope2 >> 8) & 31;
        step_bits = (v.envelope2 >> 6) & 3;
        decrease = (v.envelope2 & 0x4000) != 0;
        exponential = (v.envelope2 & 0x8000) != 0;
        break;
    case ZA_PHASE_RELEASE:
        shift = v.envelope2 & 31;
        decrease = true;
        exponential = (v.envelope2 & 0x20) != 0;
        break;
    default: return;
    }
    const RateStep r = rate_step(shift, step_bits, decrease, exponential, v.level);
    if (r.wait != 0) {
        if (v.envelope_wait == 0)
            v.envelope_wait = r.wait;
        if (--v.envelope_wait > 0)
            return;
        v.level += r.delta;
        if (v.level < 0)
            v.level = 0;
        if (v.level > ZA_ENVELOPE_MAX)
            v.level = ZA_ENVELOPE_MAX;
    }
    switch (v.phase) {
    case ZA_PHASE_ATTACK:
        if (v.level < ZA_ENVELOPE_MAX)
            break;
        v.phase = ZA_PHASE_DECAY;
        [[fallthrough]]; /* the highest sustain level is above the maximum, decay then takes no step */
    case ZA_PHASE_DECAY:
        if (v.level <= ((v.envelope1 & 15) + 1) * 0x800)
            v.phase = ZA_PHASE_SUSTAIN;
        break;
    case ZA_PHASE_RELEASE:
        if (v.level == 0)
            stop_voice(v);
        break;
    default: break;
    }
}

int32_t interpolate(const ZaBank *b, const Voice &v) {
    if (b->interpolation == ZA_INTERPOLATION_NONE)
        return v.history[3];
    /* Bits 4 to 11 of the play position choose the four weights. Each product is scaled
     * before the sum, as the hardware does. */
    const int16_t *g = kInterpolation;
    const uint32_t i = (v.fraction >> 4) & 255;
    const int32_t sum = ((g[255 - i] * v.history[0]) >> 15) + ((g[511 - i] * v.history[1]) >> 15) +
                        ((g[256 + i] * v.history[2]) >> 15) + ((g[i] * v.history[3]) >> 15);
    return clamp16(sum);
}

void noise_frame(Core &c) {
    c.noise_timer -= 4 + (c.noise_clock & 3);
    if (c.noise_timer >= 0)
        return;
    const uint32_t n = c.noise_level;
    const uint32_t bit = ((n >> 15) ^ (n >> 12) ^ (n >> 11) ^ (n >> 10) ^ 1u) & 1u;
    c.noise_level = static_cast<uint16_t>((n << 1) | bit);
    const int32_t reload = 0x20000 >> ((c.noise_clock >> 2) & 15);
    c.noise_timer += reload;
    if (c.noise_timer < 0)
        c.noise_timer += reload;
}

/* Moves each present level one step toward its goal. */
void step_levels(ZaBank *b) {
    for (int g = 1; g <= kMaster; g++) {
        int32_t &now = b->level_now[g];
        const int32_t goal = b->level_goal[g];
        if (now < goal)
            now = now + kLevelStep > goal ? goal : now + kLevelStep;
        else if (now > goal)
            now = now - kLevelStep < goal ? goal : now - kLevelStep;
    }
}

/* Reads the process-wide goals. A bank whose levels are all full and whose goals are full too
 * takes the plain path. */
void load_level_goals(ZaBank *b) {
    bool active = false;
    for (int g = 1; g <= kMaster; g++) {
        b->level_goal[g] = g_level_target[g].load(std::memory_order_relaxed);
        active = active || b->level_goal[g] != kLevelUnity || b->level_now[g] != kLevelUnity;
    }
    b->levels_active = active;
}

/* The samples of one frame of every PCM stream input: a left and a right one for each. */
constexpr int kStreamLanes = ZA_PCM_STREAMS * 2;

/* Mixes one output frame. stream_in holds one stereo frame per active stream in active_streams. */
void mix_frame(ZaBank *b, const int16_t *stream_in, uint32_t active_streams, int16_t *out) {
    if (b->levels_active)
        step_levels(b);
    /* The output of the core mixed last: core 0's is core 1's external input, core 1's is the
     * output of the bank. */
    int32_t core_out[2] = {0, 0};
    for (int ci = 0; ci < ZA_CORES; ci++) {
        Core &c = b->cores[ci];
        noise_frame(c);
        int32_t dry[2] = {0, 0}, wet[2] = {0, 0};
        if (ci > 0) {
            for (int side = 0; side < 2; side++)
                dry[side] += (core_out[side] * c.input_volume[side]) >> 15;
        }
        if (ci == ZA_CORES - 1 && active_streams != 0) {
            for (uint32_t mask = active_streams; mask != 0; mask &= mask - 1) {
                const int st = std::countr_zero(mask);
                const Stream &stream = b->streams[st];
                for (int side = 0; side < 2; side++)
                    dry[side] += scaled(static_cast<int32_t>((static_cast<int64_t>(stream_in[st * 2 + side]) *
                                                              stream.volume[side]) >> 15),
                                        b->level_now[stream.group]);
            }
        }
        int32_t previous_output = 0;
        for (int n = 0; n < ZA_VOICES_PER_CORE; n++) {
            const int index = ci * ZA_VOICES_PER_CORE + n;
            if (index >= b->voice_count)
                break;
            Voice &v = b->voices[index];
            v.volume[0].frame();
            v.volume[1].frame();
            if (!v.active) {
                previous_output = 0;
                continue;
            }
            const uint32_t bit = 1u << n;

            int64_t step = v.pitch;
            if (n > 0 && (c.pitch_mod & bit))
                step = (step * (static_cast<int64_t>(previous_output) + 0x8000)) >> 15;
            /* The hardware replaces any step above 0x3FFF by 0x4000, and never steps backwards. */
            if (step < 0)
                step = 0;
            else if (step > ZA_PITCH_MAX)
                step = ZA_PITCH_MAX + 1;

            v.sample = (c.noise & bit) ? static_cast<int16_t>(c.noise_level) : interpolate(b, v);
            v.output = (v.sample * v.level) >> 15;
            const int32_t group_level = b->level_now[v.group];
            const int32_t left = scaled((v.output * v.volume[0].level) >> 15, group_level);
            const int32_t right = scaled((v.output * v.volume[1].level) >> 15, group_level);
            if (c.dry & bit) {
                dry[0] += left;
                dry[1] += right;
            }
            if (c.reverb_send & bit) {
                wet[0] += left;
                wet[1] += right;
            }
            previous_output = v.output;

            envelope_frame(v);
            if (v.active) {
                v.fraction += static_cast<uint32_t>(step);
                while (v.fraction >= 0x1000 && v.active) {
                    v.fraction -= 0x1000;
                    advance_sample(b, index);
                }
                v.fraction &= 0xFFF;
            }
        }
        int32_t reverb_out[2];
        c.reverb.frame(wet[0], wet[1], &reverb_out[0], &reverb_out[1]);
        for (int side = 0; side < 2; side++) {
            c.master[side].frame();
            const int32_t sum = clamp16(clamp16(dry[side]) + ((reverb_out[side] * c.depth[side]) >> 15));
            core_out[side] = clamp16((sum * c.master[side].level) >> 15);
        }
    }
    out[0] = static_cast<int16_t>(scaled(core_out[0], b->level_now[kMaster]));
    out[1] = static_cast<int16_t>(scaled(core_out[1], b->level_now[kMaster]));

    /* Address callbacks of this frame. A callback may change its own slot. A block
     * entered by a key on inside a callback is reported after the next frame. */
    const uint32_t pending = b->pending_slots;
    b->pending_slots = 0;
    for (int s = 0; pending != 0 && s < ZA_ADDRESS_SLOTS; s++) {
        const AddressSlot slot = b->slots[s];
        if ((pending & (1u << s)) && slot.callback)
            slot.callback(slot.user);
    }
}

/* Fills one stereo frame per active stream for each of n frames:
 * in[frame * kStreamLanes + stream * 2 + side]. Returns bitmask of active streams. */
uint32_t gather_streams(ZaBank *b, int16_t *in, int n) {
    uint32_t active_mask = 0;
    int16_t pulled[kChunkFrames * 2];
    for (int s = 0; s < ZA_PCM_STREAMS; s++) {
        Stream &st = b->streams[s];
        int got = 0;
        if (st.pull) {
            std::memset(pulled, 0, sizeof(int16_t) * 2 * static_cast<size_t>(n));
            got = st.pull(st.pull_user, pulled, n);
            if (got < 0)
                got = 0;
            if (got > n)
                got = n;
        } else if (st.count > 0) {
            got = st.count < static_cast<uint32_t>(n) ? static_cast<int>(st.count) : n;
            const uint32_t ugot = static_cast<uint32_t>(got);
            const uint32_t first = std::min<uint32_t>(ugot, ZA_PCM_STREAM_CAPACITY - st.read);
            std::memcpy(pulled, &st.ring[st.read * 2], static_cast<size_t>(first) * 2 * sizeof(int16_t));
            if (first < ugot) {
                const uint32_t second = ugot - first;
                std::memcpy(pulled + first * 2, st.ring.data(), static_cast<size_t>(second) * 2 * sizeof(int16_t));
            }
            st.read = (st.read + ugot) % ZA_PCM_STREAM_CAPACITY;
            st.count -= ugot;
        }
        if (got == 0)
            continue;
        active_mask |= 1u << s;
        for (int i = 0; i < got; i++) {
            in[i * kStreamLanes + s * 2] = pulled[i * 2];
            in[i * kStreamLanes + s * 2 + 1] = pulled[i * 2 + 1];
        }
        for (int i = got; i < n; i++) {
            in[i * kStreamLanes + s * 2] = 0;
            in[i * kStreamLanes + s * 2 + 1] = 0;
        }
    }
    return active_mask;
}

} // namespace

/* ---- Interface ---- */

extern "C" {

ZaBank *za_bank_create(uint32_t sound_memory_size, int voice_count) {
    if (sound_memory_size < ZA_BLOCK_BYTES || sound_memory_size % ZA_BLOCK_BYTES != 0 || voice_count < 1 ||
        voice_count > ZA_MAX_VOICES)
        return nullptr;
    ZaBank *b = new (std::nothrow) ZaBank;
    if (!b)
        return nullptr;
    b->memory.assign(sound_memory_size, 0);
    b->voice_count = voice_count;
    for (Core &c : b->cores) {
        c.master[0].set(0x3FFF);
        c.master[1].set(0x3FFF);
    }
    b->cores[1].input_volume[0] = b->cores[1].input_volume[1] = 0x7FFF;
    b->level_now[0] = b->level_goal[0] = kLevelUnity;
    bool levels_active = false;
    for (int g = 1; g <= kMaster; g++) {
        const int32_t target = g_level_target[g].load(std::memory_order_relaxed);
        b->level_now[g] = target;
        b->level_goal[g] = target;
        levels_active = levels_active || target != kLevelUnity;
    }
    b->levels_active = levels_active;
    const char *shortcut = std::getenv("ZOHAR_AUDIO_REVERB_SHORTCUT");
    if (shortcut && shortcut[0] == '0') {
        for (Core &c : b->cores)
            c.reverb.set_shortcut(false);
    }
    return b;
}

void za_bank_destroy(ZaBank *b) {
    delete b;
}

int za_bank_voice_count(ZaBank *b) {
    return b ? b->voice_count : 0;
}

void za_bank_write(ZaBank *b, uint32_t address, const void *data, uint32_t size) {
    if (!b || !data)
        return;
    Guard guard(b->mutex);
    const uint32_t total = static_cast<uint32_t>(b->memory.size());
    const uint8_t *src = static_cast<const uint8_t *>(data);
    address %= total;
    while (size > 0) {
        const uint32_t n = size < total - address ? size : total - address;
        std::memcpy(b->memory.data() + address, src, n);
        src += n;
        size -= n;
        address = 0;
    }
}

void za_bank_read(ZaBank *b, uint32_t address, void *out, uint32_t size) {
    if (!b || !out)
        return;
    Guard guard(b->mutex);
    const uint32_t total = static_cast<uint32_t>(b->memory.size());
    uint8_t *dst = static_cast<uint8_t *>(out);
    address %= total;
    while (size > 0) {
        const uint32_t n = size < total - address ? size : total - address;
        std::memcpy(dst, b->memory.data() + address, n);
        dst += n;
        size -= n;
        address = 0;
    }
}

void za_voice_set(ZaBank *b, int voice, const ZaVoiceParams *params, uint32_t dirty_mask) {
    if (!valid_voice(b, voice) || !params)
        return;
    Guard guard(b->mutex);
    Voice &v = b->voices[voice];
    if (dirty_mask & ZA_VOICE_SAMPLE_START)
        v.start = params->sample_start;
    if (dirty_mask & ZA_VOICE_LOOP_START)
        v.loop = params->loop_start % static_cast<uint32_t>(b->memory.size());
    if (dirty_mask & ZA_VOICE_PITCH)
        v.pitch = params->pitch;
    if (dirty_mask & ZA_VOICE_VOLUME_LEFT)
        v.volume[0].set(static_cast<uint16_t>(params->volume_left));
    if (dirty_mask & ZA_VOICE_VOLUME_RIGHT)
        v.volume[1].set(static_cast<uint16_t>(params->volume_right));
    if (dirty_mask & ZA_VOICE_ENVELOPE1) {
        const uint16_t changed = v.envelope1 ^ params->envelope1;
        v.envelope1 = params->envelope1;
        if ((v.phase == ZA_PHASE_ATTACK && (changed & 0xFF00u)) || (v.phase == ZA_PHASE_DECAY && (changed & 0x00F0u)))
            v.envelope_wait = 0;
    }
    if (dirty_mask & ZA_VOICE_ENVELOPE2) {
        const uint16_t changed = v.envelope2 ^ params->envelope2;
        v.envelope2 = params->envelope2;
        if ((v.phase == ZA_PHASE_SUSTAIN && (changed & 0xDFC0u)) ||
            (v.phase == ZA_PHASE_RELEASE && (changed & 0x003Fu)))
            v.envelope_wait = 0;
    }
}

void za_voice_key(ZaBank *b, uint64_t key_on_mask, uint64_t key_off_mask) {
    if (!b)
        return;
    Guard guard(b->mutex);
    for (int i = 0; i < b->voice_count; i++) {
        if (key_on_mask & (1ull << i))
            key_on(b, i);
    }
    for (int i = 0; i < b->voice_count; i++) {
        Voice &v = b->voices[i];
        if ((key_off_mask & (1ull << i)) && v.active) {
            v.phase = ZA_PHASE_RELEASE;
            v.envelope_wait = 0;
            if (v.level == 0)
                stop_voice(v);
        }
    }
}

uint16_t za_voice_envelope(ZaBank *b, int voice) {
    if (!valid_voice(b, voice))
        return 0;
    Guard guard(b->mutex);
    return static_cast<uint16_t>(b->voices[voice].level);
}

uint64_t za_voice_end_flags(ZaBank *b) {
    if (!b)
        return 0;
    Guard guard(b->mutex);
    return b->end_flags;
}

void za_voice_end_clear(ZaBank *b, uint64_t mask) {
    if (!b)
        return;
    Guard guard(b->mutex);
    b->end_flags &= ~mask;
}

void za_voice_info(ZaBank *b, int voice, ZaVoiceInfo *out) {
    if (!out)
        return;
    std::memset(out, 0, sizeof(*out));
    if (!valid_voice(b, voice))
        return;
    Guard guard(b->mutex);
    const Voice &v = b->voices[voice];
    out->active = v.active;
    out->phase = v.phase;
    out->envelope = static_cast<uint16_t>(v.level);
    out->block_address = v.address;
    out->loop_address = v.loop;
    out->sample_index = v.sample_index;
    out->fraction = static_cast<uint16_t>(v.fraction);
    out->sample = static_cast<int16_t>(v.sample);
    out->volume_left = static_cast<int16_t>(v.volume[0].level);
    out->volume_right = static_cast<int16_t>(v.volume[1].level);
    out->pitch = v.pitch;
    out->sample_start = v.start;
}

void za_core_switches(ZaBank *b, int core, uint32_t noise, uint32_t pitch_mod, uint32_t reverb_send, uint32_t dry) {
    if (!valid_core(b, core))
        return;
    Guard guard(b->mutex);
    Core &c = b->cores[core];
    c.noise = noise & 0x00FFFFFF;
    c.pitch_mod = pitch_mod & 0x00FFFFFF;
    c.reverb_send = reverb_send & 0x00FFFFFF;
    c.dry = dry & 0x00FFFFFF;
}

void za_core_volume(ZaBank *b, int core, int16_t left, int16_t right) {
    if (!valid_core(b, core))
        return;
    Guard guard(b->mutex);
    b->cores[core].master[0].set(static_cast<uint16_t>(left));
    b->cores[core].master[1].set(static_cast<uint16_t>(right));
}

void za_core_input_volume(ZaBank *b, int core, int16_t left, int16_t right) {
    if (!valid_core(b, core))
        return;
    Guard guard(b->mutex);
    b->cores[core].input_volume[0] = left;
    b->cores[core].input_volume[1] = right;
}

void za_core_noise_clock(ZaBank *b, int core, int clock) {
    if (!valid_core(b, core))
        return;
    Guard guard(b->mutex);
    b->cores[core].noise_clock = clock & 0x3F;
}

void za_reverb_set(ZaBank *b, int core, const ZaReverbParams *params) {
    if (!valid_core(b, core) || !params)
        return;
    Guard guard(b->mutex);
    Core &c = b->cores[core];
    c.reverb.configure(params->type, params->delay, params->feedback);
    c.depth[0] = params->depth_left;
    c.depth[1] = params->depth_right;
}

void za_bank_set_reverb_shortcut(ZaBank *b, bool on) {
    if (!b)
        return;
    Guard guard(b->mutex);
    for (Core &c : b->cores)
        c.reverb.set_shortcut(on);
}

uint64_t za_bank_reverb_settled_frames(ZaBank *b) {
    if (!b)
        return 0;
    Guard guard(b->mutex);
    uint64_t frames = 0;
    for (const Core &c : b->cores)
        frames += c.reverb.settled_frames();
    return frames;
}

void za_reverb_enable(ZaBank *b, int core, bool enable) {
    if (!valid_core(b, core))
        return;
    Guard guard(b->mutex);
    b->cores[core].reverb.set_enabled(enable);
}

void za_bank_set_address_callback(ZaBank *b, int slot, uint32_t address, void (*callback)(void *user), void *user) {
    if (!b || slot < 0 || slot >= ZA_ADDRESS_SLOTS)
        return;
    Guard guard(b->mutex);
    AddressSlot &s = b->slots[slot];
    s.address = address % static_cast<uint32_t>(b->memory.size());
    s.callback = callback;
    s.user = user;
    b->pending_slots &= ~(1u << slot);
}

void za_bank_set_tick(ZaBank *b, int frames_per_tick, void (*tick)(void *user), void *user) {
    if (!b)
        return;
    Guard guard(b->mutex);
    b->frames_per_tick = (tick && frames_per_tick > 0) ? frames_per_tick : 0;
    b->tick = b->frames_per_tick ? tick : nullptr;
    b->tick_user = user;
    b->tick_countdown = 0;
}

int za_pcm_stream_write(ZaBank *b, int stream, const int16_t *stereo, int frames) {
    if (!valid_stream(b, stream) || !stereo || frames <= 0)
        return 0;
    Guard guard(b->mutex);
    Stream &st = b->streams[stream];
    if (st.ring.empty())
        st.ring.assign(static_cast<size_t>(ZA_PCM_STREAM_CAPACITY) * 2, 0);
    const uint32_t space = ZA_PCM_STREAM_CAPACITY - st.count;
    const uint32_t n = static_cast<uint32_t>(frames) < space ? static_cast<uint32_t>(frames) : space;
    if (n > 0) {
        const uint32_t write_pos = (st.read + st.count) % ZA_PCM_STREAM_CAPACITY;
        const uint32_t first = std::min<uint32_t>(n, ZA_PCM_STREAM_CAPACITY - write_pos);
        std::memcpy(&st.ring[write_pos * 2], stereo, static_cast<size_t>(first) * 2 * sizeof(int16_t));
        if (first < n) {
            const uint32_t second = n - first;
            std::memcpy(st.ring.data(), stereo + first * 2, static_cast<size_t>(second) * 2 * sizeof(int16_t));
        }
        st.count += n;
    }
    return static_cast<int>(n);
}

int za_pcm_stream_queued(ZaBank *b, int stream) {
    if (!valid_stream(b, stream))
        return 0;
    Guard guard(b->mutex);
    return static_cast<int>(b->streams[stream].count);
}

void za_pcm_stream_info(ZaBank *b, int stream, ZaPcmStreamInfo *out) {
    if (!out)
        return;
    std::memset(out, 0, sizeof(*out));
    if (!valid_stream(b, stream))
        return;
    Guard guard(b->mutex);
    const Stream &s = b->streams[stream];
    out->queued = static_cast<int>(s.count);
    out->pulled = s.pull != nullptr;
    out->volume_left = s.volume[0];
    out->volume_right = s.volume[1];
}

void za_pcm_stream_clear(ZaBank *b, int stream) {
    if (!valid_stream(b, stream))
        return;
    Guard guard(b->mutex);
    b->streams[stream].read = 0;
    b->streams[stream].count = 0;
}

void za_pcm_stream_set_pull(ZaBank *b, int stream, ZaPcmPull pull, void *user) {
    if (!valid_stream(b, stream))
        return;
    Guard guard(b->mutex);
    b->streams[stream].pull = pull;
    b->streams[stream].pull_user = user;
}

void za_voice_set_group(ZaBank *b, int voice, int group) {
    if (!valid_voice(b, voice))
        return;
    Guard guard(b->mutex);
    b->voices[voice].group = static_cast<uint8_t>(group > ZA_GROUP_NONE && group < ZA_GROUP_COUNT ? group : ZA_GROUP_NONE);
}

void za_pcm_stream_set_group(ZaBank *b, int stream, int group) {
    if (!valid_stream(b, stream))
        return;
    Guard guard(b->mutex);
    b->streams[stream].group = static_cast<uint8_t>(group > ZA_GROUP_NONE && group < ZA_GROUP_COUNT ? group : ZA_GROUP_NONE);
}

void za_mix_set_group_level(int group, float level) {
    if (group > ZA_GROUP_NONE && group < ZA_GROUP_COUNT)
        g_level_target[group].store(level_to_fixed(level), std::memory_order_relaxed);
}

void za_mix_set_master_level(float level) {
    g_level_target[kMaster].store(level_to_fixed(level), std::memory_order_relaxed);
}

float za_mix_group_level(int group) {
    if (!(group > ZA_GROUP_NONE && group < ZA_GROUP_COUNT))
        return 1.0f;
    return static_cast<float>(g_level_target[group].load(std::memory_order_relaxed)) / static_cast<float>(kLevelUnity);
}

float za_mix_master_level(void) {
    return static_cast<float>(g_level_target[kMaster].load(std::memory_order_relaxed)) / static_cast<float>(kLevelUnity);
}

float za_bank_group_level_now(ZaBank *b, int group) {
    if (!b || group < ZA_GROUP_NONE || group >= ZA_GROUP_COUNT)
        return 1.0f;
    Guard guard(b->mutex);
    return static_cast<float>(b->level_now[group]) / static_cast<float>(kLevelUnity);
}

void za_pcm_stream_set_volume(ZaBank *b, int stream, int32_t left, int32_t right) {
    if (!valid_stream(b, stream))
        return;
    Guard guard(b->mutex);
    auto limit = [](int32_t v) { return v < -0x8000 ? -0x8000 : (v > 0x8000 ? 0x8000 : v); };
    b->streams[stream].volume[0] = limit(left);
    b->streams[stream].volume[1] = limit(right);
}

void za_bank_set_interpolation(ZaBank *b, int mode) {
    if (!b)
        return;
    Guard guard(b->mutex);
    b->interpolation = mode == ZA_INTERPOLATION_NONE ? ZA_INTERPOLATION_NONE : ZA_INTERPOLATION_TABLE;
}

void za_bank_render(ZaBank *b, int16_t *stereo_out, int frames) {
    if (!b || !stereo_out)
        return;
    int16_t stream_in[kChunkFrames * kStreamLanes];
    while (frames > 0) {
        Guard guard(b->mutex);
        if (b->tick && b->tick_countdown <= 0) {
            void (*tick)(void *) = b->tick;
            void *user = b->tick_user;
            b->tick_countdown = b->frames_per_tick;
            tick(user);
            if (b->tick && b->tick_countdown <= 0)
                b->tick_countdown = b->frames_per_tick; /* the callback set a new period */
        }
        int n = frames < kChunkFrames ? frames : kChunkFrames;
        if (b->tick && b->tick_countdown < n)
            n = b->tick_countdown;
        const uint32_t active_streams = gather_streams(b, stream_in, n);
        load_level_goals(b);
        for (int i = 0; i < n; i++) {
            mix_frame(b, stream_in + i * kStreamLanes, active_streams, stereo_out + i * 2);
            for (int side = 0; side < 2; side++) {
                int level = stereo_out[i * 2 + side];
                level = level < 0 ? -level : level;
                if (level > b->peak[side])
                    b->peak[side] = level;
            }
        }
        stereo_out += n * 2;
        frames -= n;
        b->frames_rendered += static_cast<uint64_t>(n);
        if (b->tick)
            b->tick_countdown -= n;
    }
}

uint64_t za_bank_frames_rendered(ZaBank *b) {
    if (!b)
        return 0;
    Guard guard(b->mutex);
    return b->frames_rendered;
}

void za_bank_take_peak(ZaBank *b, int *left, int *right) {
    int peak[2] = {0, 0};
    if (b) {
        Guard guard(b->mutex);
        peak[0] = b->peak[0];
        peak[1] = b->peak[1];
        b->peak[0] = b->peak[1] = 0;
    }
    if (left)
        *left = peak[0];
    if (right)
        *right = peak[1];
}

void za_lock(ZaBank *b) {
    if (b)
        b->mutex.lock();
}

void za_unlock(ZaBank *b) {
    if (b)
        b->mutex.unlock();
}

} // extern "C"

void za_adpcm_decode_block(const uint8_t block[ZA_BLOCK_BYTES], int16_t out[ZA_BLOCK_SAMPLES], int32_t *previous1,
                           int32_t *previous2) {
    decode_block(block, out, previous1, previous2);
}

void za_adpcm_encode_block(const int16_t in[ZA_BLOCK_SAMPLES], uint8_t flags, uint8_t out[ZA_BLOCK_BYTES],
                           int32_t *previous1, int32_t *previous2) {
    int64_t best = -1;
    int best_filter = 0;
    int best_shift = 0;
    const int32_t init_p1 = *previous1, init_p2 = *previous2;
    for (int filter = 0; filter < 5; filter++) {
        const int k1 = kPredictor[filter][0], k2 = kPredictor[filter][1];
        int32_t p1 = init_p1, p2 = init_p2;
        int32_t max_abs = 0;
        for (int i = 0; i < ZA_BLOCK_SAMPLES; i++) {
            const int32_t pred = (p1 * k1 + p2 * k2 + 32) >> 6;
            const int32_t diff = static_cast<int32_t>(in[i]) - pred;
            const int32_t ad = diff < 0 ? -diff : diff;
            if (ad > max_abs)
                max_abs = ad;
            p2 = p1;
            p1 = in[i];
        }
        int base_shift = 12;
        while (base_shift > 0 && max_abs > (7 << (12 - base_shift)))
            base_shift--;
        const int s_lo = base_shift > 0 ? base_shift - 1 : 0;
        const int s_hi = base_shift < 12 ? base_shift + 1 : 12;
        for (int shift = s_lo; shift <= s_hi; shift++) {
            const int64_t error = score_block_with(in, filter, shift, init_p1, init_p2, best);
            if (best < 0 || error < best) {
                best = error;
                best_filter = filter;
                best_shift = shift;
                if (best == 0)
                    break;
            }
        }
        if (best == 0)
            break;
    }
    encode_block_with(in, best_filter, best_shift, out, previous1, previous2);
    out[1] = flags;
}
