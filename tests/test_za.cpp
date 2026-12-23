#include "zohar/za.h"
#include "ztest.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {

/* ---- Helpers ---- */

/* Builds one ADPCM block from 28 four-bit codes. */
void make_block(uint8_t *out, int shift, int filter, int flags, const int *codes) {
    out[0] = static_cast<uint8_t>((filter << 4) | shift);
    out[1] = static_cast<uint8_t>(flags);
    for (int i = 0; i < 14; i++)
        out[2 + i] = static_cast<uint8_t>((codes[i * 2] & 15) | ((codes[i * 2 + 1] & 15) << 4));
}

void constant_codes(int *codes, int value) {
    for (int i = 0; i < 28; i++)
        codes[i] = value;
}

/* The decoding rule, written again from its definition. */
void reference_decode(int shift, int filter, const int *codes, int *p1, int *p2, int *out) {
    static const int k[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
    for (int i = 0; i < 28; i++) {
        int code = codes[i] & 15;
        if (code >= 8)
            code -= 16;
        int value = code * 4096;
        /* Floor division by a power of two. */
        int delta = value >= 0 ? value >> shift : -((-value + (1 << shift) - 1) >> shift);
        int predicted = *p1 * k[filter][0] + *p2 * k[filter][1] + 32;
        predicted = predicted >= 0 ? predicted / 64 : -((-predicted + 63) / 64);
        int s = delta + predicted;
        if (s > 32767)
            s = 32767;
        if (s < -32768)
            s = -32768;
        out[i] = s;
        *p2 = *p1;
        *p1 = s;
    }
}

uint32_t lcg_state = 12345;
uint32_t lcg() {
    lcg_state = lcg_state * 1664525u + 1013904223u;
    return lcg_state >> 8;
}

/* Envelope words: attack to the maximum in three frames, no decay, sustain held, fast linear release. */
const uint16_t kFastEnvelope1 = 0x000F;
const uint16_t kHoldEnvelope2 = 0x1FC0;

ZaBank *new_bank() {
    ZaBank *b = za_bank_create(ZA_SOUND_MEMORY_SIZE, ZA_MAX_VOICES);
    za_bank_set_interpolation(b, ZA_INTERPOLATION_NONE);
    return b;
}

void set_voice(ZaBank *b, int voice, uint32_t start, uint16_t pitch, int16_t left, int16_t right,
               uint16_t envelope1 = kFastEnvelope1, uint16_t envelope2 = kHoldEnvelope2) {
    ZaVoiceParams p{};
    p.sample_start = start;
    p.pitch = pitch;
    p.volume_left = left;
    p.volume_right = right;
    p.envelope1 = envelope1;
    p.envelope2 = envelope2;
    za_voice_set(b, voice, &p, ZA_VOICE_ALL & ~ZA_VOICE_LOOP_START);
}

void render(ZaBank *b, int frames, std::vector<int16_t> *out = nullptr) {
    std::vector<int16_t> local(static_cast<size_t>(frames) * 2);
    za_bank_render(b, local.data(), frames);
    if (out)
        out->insert(out->end(), local.begin(), local.end());
}

ZaVoiceInfo info_of(ZaBank *b, int voice) {
    ZaVoiceInfo info;
    za_voice_info(b, voice, &info);
    return info;
}

int mix_scale(int sample, int envelope, int volume, int master) {
    int v = (sample * envelope) >> 15;
    v = (v * volume) >> 15;
    return (v * master) >> 15;
}

/* The output of core 0 after core 1: its external input volume (plain, 0x7FFF by default) and
 * its master volume level (0x7FFE for the default word 0x3FFF). */
int through_core1(int core0_output, int input = 0x7FFF, int master1 = 0x7FFE) {
    const int v = (core0_output * input) >> 15;
    return (v * master1) >> 15;
}

/* ---- Tests ---- */

void test_create_and_memory() {
    ZTEST_CHECK(za_bank_create(0, 48) == nullptr);
    ZTEST_CHECK(za_bank_create(1000, 48) == nullptr);
    ZTEST_CHECK(za_bank_create(1024, 0) == nullptr);
    ZTEST_CHECK(za_bank_create(1024, 49) == nullptr);
    ZaBank *b = za_bank_create(1024, 4);
    ZTEST_CHECK(b != nullptr);
    ZTEST_CHECK_EQ(za_bank_voice_count(b), 4);
    uint8_t data[32], back[32];
    for (int i = 0; i < 32; i++)
        data[i] = static_cast<uint8_t>(i + 1);
    za_bank_write(b, 100, data, 32);
    za_bank_read(b, 100, back, 32);
    ZTEST_CHECK(std::memcmp(data, back, 32) == 0);
    /* A range that passes the end wraps to the start. */
    za_bank_write(b, 1024 - 8, data, 32);
    std::memset(back, 0, sizeof(back));
    za_bank_read(b, 0, back, 24);
    ZTEST_CHECK(std::memcmp(data + 8, back, 24) == 0);
    za_bank_read(b, 1024 - 8, back, 32);
    ZTEST_CHECK(std::memcmp(data, back, 32) == 0);
    /* An idle bank is silent. */
    std::vector<int16_t> out;
    render(b, 64, &out);
    bool silent = true;
    for (int16_t s : out)
        silent = silent && s == 0;
    ZTEST_CHECK(silent);
    ZTEST_CHECK_EQ(za_bank_frames_rendered(b), 64);
    za_bank_destroy(b);
}

void test_decode() {
    /* Values worked out by hand. */
    {
        ZaBank *b = new_bank();
        int codes[28] = {7, 8, 1, 0xF};
        uint8_t block[16];
        make_block(block, 0, 0, 0, codes);
        za_bank_write(b, 0x100, block, 16);
        int small[28] = {1, 0xF, 7, 8};
        make_block(block, 12, 0, 0, small);
        za_bank_write(b, 0x110, block, 16);
        /* Filter 1: each sample adds 60/64 of the previous one. */
        int decay[28] = {1, 0, 0, 0};
        make_block(block, 0, 1, 0, decay);
        za_bank_write(b, 0x120, block, 16);
        set_voice(b, 0, 0x100, 0x1000, 0x3FFF, 0x3FFF);
        za_voice_key(b, 1, 0);
        const int expected[] = {0x7000, -0x8000, 0x1000, -0x1000};
        for (int i = 0; i < 28; i++) {
            render(b, 1);
            ZTEST_CHECK_EQ(info_of(b, 0).sample, i < 4 ? expected[i] : 0);
        }
        const int expected_small[] = {1, -1, 7, -8};
        for (int i = 0; i < 28; i++) {
            render(b, 1);
            ZTEST_CHECK_EQ(info_of(b, 0).sample, i < 4 ? expected_small[i] : 0);
        }
        const int expected_decay[] = {4096, 3840, 3600, 3375, 3164};
        for (int i = 0; i < 5; i++) {
            render(b, 1);
            ZTEST_CHECK_EQ(info_of(b, 0).sample, expected_decay[i]);
        }
        za_bank_destroy(b);
    }
    /* Saturation: filter 1 with the largest code climbs past the 16-bit range. */
    {
        ZaBank *b = new_bank();
        int codes[28];
        uint8_t block[16];
        constant_codes(codes, 7);
        make_block(block, 0, 1, 0, codes);
        za_bank_write(b, 0, block, 16);
        constant_codes(codes, 8);
        make_block(block, 0, 1, 0, codes);
        za_bank_write(b, 16, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF);
        za_voice_key(b, 1, 0);
        render(b, 1);
        ZTEST_CHECK_EQ(info_of(b, 0).sample, 28672);
        render(b, 1);
        ZTEST_CHECK_EQ(info_of(b, 0).sample, 32767);
        render(b, 28);
        ZTEST_CHECK_EQ(info_of(b, 0).sample, -32768);
        za_bank_destroy(b);
    }
    /* Every filter, several shifts, random codes, three consecutive blocks. */
    for (int filter = 0; filter < 5; filter++) {
        for (int shift : {0, 3, 7, 10, 12}) {
            ZaBank *b = new_bank();
            int expected[84];
            int p1 = 0, p2 = 0;
            for (int n = 0; n < 3; n++) {
                int codes[28];
                for (int &c : codes)
                    c = static_cast<int>(lcg() & 15);
                uint8_t block[16];
                make_block(block, shift, filter, 0, codes);
                za_bank_write(b, 0x2000 + static_cast<uint32_t>(n) * 16, block, 16);
                reference_decode(shift, filter, codes, &p1, &p2, expected + n * 28);
            }
            set_voice(b, 5, 0x2000, 0x1000, 0x3FFF, 0x3FFF);
            za_voice_key(b, 1ull << 5, 0);
            int mismatches = 0;
            for (int i = 0; i < 84; i++) {
                render(b, 1);
                if (info_of(b, 5).sample != expected[i])
                    mismatches++;
            }
            ZTEST_CHECK_EQ(mismatches, 0);
            za_bank_destroy(b);
        }
    }
    /* Shift values above 12 decode as shift 9. */
    {
        ZaBank *b = new_bank();
        int codes[28] = {1, 0xF};
        uint8_t block[16];
        make_block(block, 13, 0, 0, codes);
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF);
        za_voice_key(b, 1, 0);
        render(b, 1);
        ZTEST_CHECK_EQ(info_of(b, 0).sample, 8);
        render(b, 1);
        ZTEST_CHECK_EQ(info_of(b, 0).sample, -8);
        za_bank_destroy(b);
    }
}

void test_loop_flags() {
    int codes[28];
    for (int i = 0; i < 28; i++)
        codes[i] = (i % 7) + 1;
    uint8_t block[16];

    /* A one-block sample that loops onto itself repeats. */
    {
        ZaBank *b = new_bank();
        make_block(block, 2, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
        za_bank_write(b, 0x400, block, 16);
        set_voice(b, 2, 0x400, 0x1000, 0x3FFF, 0x3FFF);
        za_voice_key(b, 1ull << 2, 0);
        int mismatches = 0;
        for (int i = 0; i < 28 * 5; i++) {
            if (i == 27)
                ZTEST_CHECK_EQ(za_voice_end_flags(b), 0);
            render(b, 1);
            if (info_of(b, 2).sample != ((i % 28) % 7 + 1) * 1024)
                mismatches++;
        }
        ZTEST_CHECK_EQ(mismatches, 0);
        ZTEST_CHECK_EQ(za_voice_end_flags(b), 1ull << 2);
        ZTEST_CHECK(info_of(b, 2).active);
        ZTEST_CHECK_EQ(info_of(b, 2).block_address, 0x400);
        za_voice_end_clear(b, 1ull << 2);
        ZTEST_CHECK_EQ(za_voice_end_flags(b), 0);
        za_bank_destroy(b);
    }
    /* An end block without the repeat flag silences the voice and sets the end flag. */
    {
        ZaBank *b = new_bank();
        make_block(block, 0, 0, 0, codes);
        za_bank_write(b, 0x400, block, 16);
        make_block(block, 0, 0, ZA_BLOCK_END, codes);
        za_bank_write(b, 0x410, block, 16);
        set_voice(b, 0, 0x400, 0x1000, 0x3FFF, 0x3FFF);
        za_voice_key(b, 1, 0);
        std::vector<int16_t> out;
        render(b, 55, &out);
        ZTEST_CHECK(info_of(b, 0).active);
        ZTEST_CHECK_EQ(za_voice_end_flags(b), 0);
        ZTEST_CHECK(out[54 * 2] != 0);
        render(b, 1, &out);
        ZTEST_CHECK(out[55 * 2] != 0); /* the last sample of the end block is still heard */
        ZTEST_CHECK(!info_of(b, 0).active);
        ZTEST_CHECK_EQ(za_voice_end_flags(b), 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0);
        out.clear();
        render(b, 100, &out);
        bool silent = true;
        for (int16_t s : out)
            silent = silent && s == 0;
        ZTEST_CHECK(silent);
        /* Key on clears the end flag. */
        za_voice_key(b, 1, 0);
        ZTEST_CHECK_EQ(za_voice_end_flags(b), 0);
        za_bank_destroy(b);
    }
    /* Loop target: the sample start by default, a block with the loop start flag, or an address set by hand. */
    {
        ZaBank *b = new_bank();
        make_block(block, 0, 0, 0, codes);
        za_bank_write(b, 0x800, block, 16);
        za_bank_write(b, 0x810, block, 16);
        make_block(block, 0, 0, ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
        za_bank_write(b, 0x820, block, 16);
        set_voice(b, 0, 0x800, 0x1000, 0x3FFF, 0x3FFF);
        za_voice_key(b, 1, 0);
        render(b, 84);
        ZTEST_CHECK_EQ(info_of(b, 0).block_address, 0x800);

        make_block(block, 0, 0, ZA_BLOCK_LOOP_START, codes);
        za_bank_write(b, 0x810, block, 16);
        za_voice_key(b, 1, 0);
        render(b, 84);
        ZTEST_CHECK_EQ(info_of(b, 0).block_address, 0x810);
        ZTEST_CHECK_EQ(info_of(b, 0).loop_address, 0x810);

        /* A loop start written before the voice reaches a block with the loop start flag is
         * replaced by that block's address, as the hardware copies the address of every such
         * block it meets. */
        za_voice_key(b, 1, 0);
        ZaVoiceParams p{};
        p.loop_start = 0x820;
        za_voice_set(b, 0, &p, ZA_VOICE_LOOP_START);
        ZTEST_CHECK_EQ(info_of(b, 0).loop_address, 0x820);
        render(b, 28);
        ZTEST_CHECK_EQ(info_of(b, 0).block_address, 0x810);
        ZTEST_CHECK_EQ(info_of(b, 0).loop_address, 0x810);
        render(b, 56);
        ZTEST_CHECK_EQ(info_of(b, 0).block_address, 0x810);

        /* Written after the last block with the flag, the loop start is used at the end block. */
        za_voice_key(b, 1, 0);
        render(b, 30);
        ZTEST_CHECK_EQ(info_of(b, 0).loop_address, 0x810);
        za_voice_set(b, 0, &p, ZA_VOICE_LOOP_START);
        render(b, 54);
        ZTEST_CHECK_EQ(info_of(b, 0).block_address, 0x820);
        ZTEST_CHECK_EQ(info_of(b, 0).loop_address, 0x820);

        /* Key on sets the loop address back to the sample start. A one-shot sample without a
         * flagged block then loops to its start, and a block with the flag reached later
         * (here the loop target itself) keeps setting it. */
        make_block(block, 0, 0, 0, codes);
        za_bank_write(b, 0x810, block, 16);
        za_voice_key(b, 1, 0);
        ZTEST_CHECK_EQ(info_of(b, 0).loop_address, 0x800);
        render(b, 84);
        ZTEST_CHECK_EQ(info_of(b, 0).block_address, 0x800);
        make_block(block, 0, 0, ZA_BLOCK_LOOP_START, codes);
        za_bank_write(b, 0x900, block, 16);
        make_block(block, 0, 0, ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
        za_bank_write(b, 0x910, block, 16);
        za_voice_key(b, 1, 0);
        p.loop_start = 0x900;
        za_voice_set(b, 0, &p, ZA_VOICE_LOOP_START);
        render(b, 84);
        ZTEST_CHECK_EQ(info_of(b, 0).block_address, 0x900);
        ZTEST_CHECK_EQ(info_of(b, 0).loop_address, 0x900);
        render(b, 28 * 4);
        ZTEST_CHECK_EQ(info_of(b, 0).loop_address, 0x900);
        za_bank_destroy(b);
    }
}

void test_pitch() {
    ZaBank *b = new_bank();
    int codes[28];
    constant_codes(codes, 1);
    uint8_t block[16];
    make_block(block, 0, 0, 0, codes);
    for (uint32_t n = 0; n < 8; n++) {
        za_bank_write(b, 0x1000 + n * 16, block, 16);
        za_bank_write(b, 0x3000 + n * 16, block, 16);
        za_bank_write(b, 0x5000 + n * 16, block, 16);
    }
    set_voice(b, 0, 0x1000, 0x1000, 0, 0);
    set_voice(b, 1, 0x3000, 0x0800, 0, 0);
    set_voice(b, 2, 0x5000, 0x0C00, 0, 0);
    za_voice_key(b, 7, 0);
    ZTEST_CHECK_EQ(info_of(b, 0).block_address, 0x1000);
    ZTEST_CHECK_EQ(info_of(b, 0).sample_index, 0);
    render(b, 1);
    ZTEST_CHECK_EQ(info_of(b, 0).sample_index, 1);
    ZTEST_CHECK_EQ(info_of(b, 1).sample_index, 0);
    ZTEST_CHECK_EQ(info_of(b, 1).fraction, 0x800);
    ZTEST_CHECK_EQ(info_of(b, 2).sample_index, 0);
    ZTEST_CHECK_EQ(info_of(b, 2).fraction, 0xC00);
    render(b, 1);
    ZTEST_CHECK_EQ(info_of(b, 1).sample_index, 1);
    ZTEST_CHECK_EQ(info_of(b, 1).fraction, 0);
    ZTEST_CHECK_EQ(info_of(b, 2).sample_index, 1);
    ZTEST_CHECK_EQ(info_of(b, 2).fraction, 0x800);
    render(b, 54);
    /* 56 frames: 56 samples at 0x1000, 28 at 0x0800, 42 at 0x0C00. */
    ZTEST_CHECK_EQ(info_of(b, 0).block_address, 0x1020);
    ZTEST_CHECK_EQ(info_of(b, 0).sample_index, 0);
    ZTEST_CHECK_EQ(info_of(b, 1).block_address, 0x3010);
    ZTEST_CHECK_EQ(info_of(b, 1).sample_index, 0);
    ZTEST_CHECK_EQ(info_of(b, 2).block_address, 0x5010);
    ZTEST_CHECK_EQ(info_of(b, 2).sample_index, 14);
    /* A pitch above 0x3FFF plays at 0x4000, four samples per frame, as on the hardware. */
    ZaVoiceParams p{};
    p.pitch = 0xFFFF;
    za_voice_set(b, 0, &p, ZA_VOICE_PITCH);
    za_voice_key(b, 1, 0);
    render(b, 4);
    ZTEST_CHECK_EQ(info_of(b, 0).sample_index, 16);
    ZTEST_CHECK_EQ(info_of(b, 0).fraction, 0);
    p.pitch = 0x3FFF;
    za_voice_set(b, 0, &p, ZA_VOICE_PITCH);
    za_voice_key(b, 1, 0);
    render(b, 4);
    ZTEST_CHECK_EQ(info_of(b, 0).sample_index, 15);
    ZTEST_CHECK_EQ(info_of(b, 0).fraction, 0xFFC);
    za_bank_destroy(b);
}

void test_envelope() {
    int codes[28];
    constant_codes(codes, 4);
    uint8_t block[16];
    make_block(block, 0, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);

    /* Linear attack, shift 10, step bits 0: wait 1 frame, delta 7 << 1 = 14.
     * 0x7FFF / 14 = 2340.5, so the maximum is reached by the 2341st step. */
    {
        ZaBank *b = new_bank();
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF, static_cast<uint16_t>((10 << 10) | 0x0F), kHoldEnvelope2);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0);
        za_voice_key(b, 1, 0);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0);
        ZTEST_CHECK_EQ(info_of(b, 0).phase, ZA_PHASE_ATTACK);
        int mismatches = 0;
        for (int n = 1; n <= 2340; n++) {
            render(b, 1);
            if (za_voice_envelope(b, 0) != n * 14)
                mismatches++;
        }
        ZTEST_CHECK_EQ(mismatches, 0);
        ZTEST_CHECK_EQ(info_of(b, 0).phase, ZA_PHASE_ATTACK);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0x7FFF);
        ZTEST_CHECK_EQ(info_of(b, 0).phase, ZA_PHASE_SUSTAIN);
        /* Sustain with the never-changing rate holds. */
        render(b, 5000);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0x7FFF);

        /* Linear release, shift 5: delta -8 << 6 = -512 per frame, 64 steps from 0x7FFF. */
        ZaVoiceParams p{};
        p.envelope2 = static_cast<uint16_t>(kHoldEnvelope2 | 5);
        za_voice_set(b, 0, &p, ZA_VOICE_ENVELOPE2);
        za_voice_key(b, 0, 1);
        ZTEST_CHECK_EQ(info_of(b, 0).phase, ZA_PHASE_RELEASE);
        mismatches = 0;
        for (int n = 1; n <= 63; n++) {
            render(b, 1);
            if (za_voice_envelope(b, 0) != 0x7FFF - n * 512)
                mismatches++;
        }
        ZTEST_CHECK_EQ(mismatches, 0);
        ZTEST_CHECK(info_of(b, 0).active);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0);
        ZTEST_CHECK(!info_of(b, 0).active);
        ZTEST_CHECK_EQ(info_of(b, 0).phase, ZA_PHASE_OFF);
        za_bank_destroy(b);
    }
    /* Linear attack, shift 13: wait 4 frames, delta 7. ceil(0x7FFF / 7) = 4681 steps. */
    {
        ZaBank *b = new_bank();
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF, static_cast<uint16_t>((13 << 10) | 0x0F), kHoldEnvelope2);
        za_voice_key(b, 1, 0);
        render(b, 3);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 7);
        render(b, 396);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 700);
        render(b, 4 * 4681 - 400 - 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 4680 * 7);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0x7FFF);
        za_bank_destroy(b);
    }
    /* Step bits: shift 11 with step bits 3 gives delta 4 per frame. */
    {
        ZaBank *b = new_bank();
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF, static_cast<uint16_t>((11 << 10) | (3 << 8) | 0x0F), kHoldEnvelope2);
        za_voice_key(b, 1, 0);
        render(b, 1000);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 4000);
        za_bank_destroy(b);
    }
    /* Exponential attack, shift 10: 14 per frame up to the first level above 0x6000
     * (1756 steps, level 24584), then one step every 4 frames (585 steps): 4096 frames. */
    {
        ZaBank *b = new_bank();
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF, static_cast<uint16_t>(0x8000 | (10 << 10) | 0x0F), kHoldEnvelope2);
        za_voice_key(b, 1, 0);
        render(b, 1756);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 24584);
        render(b, 3);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 24584);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 24598);
        render(b, 4095 - 1760);
        ZTEST_CHECK(za_voice_envelope(b, 0) < 0x7FFF);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0x7FFF);
        za_bank_destroy(b);
    }
    /* Decay to sustain level 7 (0x4000), then exponential release to zero. */
    {
        ZaBank *b = new_bank();
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF, static_cast<uint16_t>((4 << 4) | 7),
                  static_cast<uint16_t>(kHoldEnvelope2 | 0x20 | 8));
        za_voice_key(b, 1, 0);
        render(b, 3);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0x7FFF);
        ZTEST_CHECK_EQ(info_of(b, 0).phase, ZA_PHASE_DECAY);
        /* Decay shift 4: delta = (-8 << 7) * level >> 15. */
        int level = 0x7FFF, frames = 0, mismatches = 0;
        while (level > 0x4000 && frames < 10000) {
            level += (-1024 * level) >> 15;
            render(b, 1);
            frames++;
            if (za_voice_envelope(b, 0) != level)
                mismatches++;
        }
        ZTEST_CHECK_EQ(mismatches, 0);
        ZTEST_CHECK(frames > 10 && frames < 100);
        ZTEST_CHECK_EQ(info_of(b, 0).phase, ZA_PHASE_SUSTAIN);
        render(b, 1000);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), level);

        za_voice_key(b, 0, 1);
        int previous = level;
        bool monotonic = true;
        frames = 0;
        while (info_of(b, 0).active && frames < 100000) {
            render(b, 1);
            frames++;
            int now = za_voice_envelope(b, 0);
            /* Release shift 8: delta = (-8 << 3) * level >> 15, at least one step down. */
            int expected = previous + ((-64 * previous) >> 15);
            if (expected < 0)
                expected = 0;
            monotonic = monotonic && now == expected && now < previous;
            previous = now;
        }
        ZTEST_CHECK(monotonic);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0);
        ZTEST_CHECK(frames > 1000 && frames < 10000);
        za_bank_destroy(b);
    }
}

void test_volumes() {
    ZaBank *b = new_bank();
    int codes[28];
    constant_codes(codes, 4); /* 0x4000 */
    uint8_t block[16];
    make_block(block, 0, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
    za_bank_write(b, 0, block, 16);
    int16_t out[2];

    /* Nothing sounds before key on. */
    set_voice(b, 0, 0, 0x1000, 0x3FFF, 0);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], 0);
    ZTEST_CHECK(!info_of(b, 0).active);

    za_voice_key(b, 1, 0);
    ZTEST_CHECK(info_of(b, 0).active);
    /* The attack of the fast envelope: 0, 14336, 28672, then the maximum. */
    const int levels[] = {0, 14336, 28672, 0x7FFF, 0x7FFF};
    for (int level : levels) {
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), level);
        za_bank_render(b, out, 1);
        ZTEST_CHECK_EQ(out[0], through_core1(mix_scale(0x4000, level, 0x7FFE, 0x7FFE)));
        ZTEST_CHECK_EQ(out[1], 0);
    }
    /* Left only, right only, both, half, inverted. */
    const struct {
        int16_t left, right;
        int level_left, level_right;
    } cases[] = {{0x3FFF, 0, 0x7FFE, 0},
                 {0, 0x3FFF, 0, 0x7FFE},
                 {0x3FFF, 0x3FFF, 0x7FFE, 0x7FFE},
                 {0x2000, 0x1000, 0x4000, 0x2000},
                 {0x6000, 0x7FFF, -0x4000, -2}};
    for (const auto &c : cases) {
        ZaVoiceParams p{};
        p.volume_left = c.left;
        p.volume_right = c.right;
        za_voice_set(b, 0, &p, ZA_VOICE_VOLUME_LEFT | ZA_VOICE_VOLUME_RIGHT);
        za_bank_render(b, out, 1);
        ZTEST_CHECK_EQ(info_of(b, 0).volume_left, c.level_left);
        ZTEST_CHECK_EQ(info_of(b, 0).volume_right, c.level_right);
        ZTEST_CHECK_EQ(out[0], through_core1(mix_scale(0x4000, 0x7FFF, c.level_left, 0x7FFE)));
        ZTEST_CHECK_EQ(out[1], through_core1(mix_scale(0x4000, 0x7FFF, c.level_right, 0x7FFE)));
    }
    ZTEST_CHECK_EQ(mix_scale(0x4000, 0x7FFF, 0x4000, 0x7FFE), 8190);

    /* Master volume, per side. */
    set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF);
    za_core_volume(b, 0, 0x2000, 0x0800);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], through_core1(mix_scale(0x4000, 0x7FFF, 0x7FFE, 0x4000)));
    ZTEST_CHECK_EQ(out[1], through_core1(mix_scale(0x4000, 0x7FFF, 0x7FFE, 0x1000)));
    za_core_volume(b, 0, 0, 0);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], 0);
    ZTEST_CHECK_EQ(out[1], 0);
    za_core_volume(b, 0, 0x3FFF, 0x3FFF);

    /* The dry switch removes the voice from the mix. */
    za_core_switches(b, 0, 0, 0, 0, 0x00FFFFFE);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], 0);
    za_core_switches(b, 0, 0, 0, 0, 0x00FFFFFF);

    /* Sweep: linear increase with shift 8 adds 7 << 3 = 56 per frame from the current level. */
    ZaVoiceParams p{};
    p.volume_left = 0x0100; /* level 0x200 */
    za_voice_set(b, 0, &p, ZA_VOICE_VOLUME_LEFT);
    p.volume_left = static_cast<int16_t>(0x8000 | (8 << 2));
    za_voice_set(b, 0, &p, ZA_VOICE_VOLUME_LEFT);
    render(b, 10);
    ZTEST_CHECK_EQ(info_of(b, 0).volume_left, 0x200 + 560);
    render(b, 1000);
    ZTEST_CHECK_EQ(info_of(b, 0).volume_left, 0x7FFF);
    /* Linear decrease with shift 8 subtracts 64 per frame down to zero. */
    p.volume_left = static_cast<int16_t>(0xA000 | (8 << 2));
    za_voice_set(b, 0, &p, ZA_VOICE_VOLUME_LEFT);
    render(b, 10);
    ZTEST_CHECK_EQ(info_of(b, 0).volume_left, 0x7FFF - 640);
    render(b, 1000);
    ZTEST_CHECK_EQ(info_of(b, 0).volume_left, 0);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], 0);
    ZTEST_CHECK(out[1] != 0);

    /* The second core's voices pass its master volume only. */
    set_voice(b, 0, 0, 0x1000, 0, 0);
    set_voice(b, 24, 0, 0x1000, 0x3FFF, 0x1000);
    za_voice_key(b, 1ull << 24, 0);
    render(b, 4);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], mix_scale(0x4000, 0x7FFF, 0x7FFE, 0x7FFE));
    ZTEST_CHECK_EQ(out[1], mix_scale(0x4000, 0x7FFF, 0x2000, 0x7FFE));
    za_core_volume(b, 1, 0, 0);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], 0);

    /* The sum of many loud voices saturates instead of wrapping: inside core 0 before its
     * master volume, then inside core 1, where core 0's output joins core 1's voices, before
     * core 1's master volume. With core 1's master at 0 nothing of core 0 is heard either. */
    za_voice_key(b, 0, 1ull << 24);
    render(b, 10);
    for (int v = 0; v < 8; v++) {
        set_voice(b, v, 0, 0x1000, 0x3FFF, 0x6000);
        set_voice(b, 24 + v, 0, 0x1000, 0x3FFF, 0x6000);
    }
    za_voice_key(b, 0xFF, 0);
    render(b, 4);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], 0);
    ZTEST_CHECK_EQ(out[1], 0);
    za_core_volume(b, 1, 0x3FFF, 0x3FFF);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], through_core1((32767 * 0x7FFE) >> 15));
    ZTEST_CHECK_EQ(out[1], through_core1((-32768 * 0x7FFE) >> 15));
    za_voice_key(b, 0xFFull << 24, 0);
    render(b, 4);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], (32767 * 0x7FFE) >> 15);
    ZTEST_CHECK_EQ(out[1], (-32768 * 0x7FFE) >> 15);
    za_bank_destroy(b);
}

void test_interpolation_table() {
    /* The hardware's table at position 0 of a constant 0x4000: the four weights are entries
     * 0x0FF, 0x1FF, 0x100 and 0x000 (0x12C7, 0x59B3, 0x1307, -1), each product scaled
     * on its own: 2403 + 11481 + 2435 - 1 = 16318. */
    {
        ZaBank *b = za_bank_create(4096, 1);
        int codes[28];
        constant_codes(codes, 4);
        uint8_t block[16];
        make_block(block, 0, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF);
        za_voice_key(b, 1, 0);
        render(b, 1);
        ZTEST_CHECK_EQ(info_of(b, 0).sample, -1); /* entry 0x000 (-1) times the first sample, scaled down to -1 */
        render(b, 10);
        ZTEST_CHECK_EQ(info_of(b, 0).sample, 16318);
        za_bank_destroy(b);
    }
    /* At any position a constant signal comes out at its level times the sum of the four
     * weights, 0x7F7F to 0x7F81 of 0x8000 (about -0.03 dB). */
    ZaBank *b = za_bank_create(4096, 2);
    int codes[28];
    constant_codes(codes, 4);
    uint8_t block[16];
    make_block(block, 0, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
    za_bank_write(b, 0, block, 16);
    set_voice(b, 0, 0, 0x0555, 0x3FFF, 0x3FFF);
    za_voice_key(b, 1, 0);
    render(b, 1);
    ZTEST_CHECK(info_of(b, 0).sample < 0x4000 / 2); /* the first sample fades in through the kernel */
    render(b, 20);
    int worst = 0;
    for (int i = 0; i < 200; i++) {
        render(b, 1);
        int error = std::abs(info_of(b, 0).sample - 0x4000);
        worst = error > worst ? error : worst;
    }
    ZTEST_CHECK(worst <= 0x4000 * 0x81 / 0x8000 + 4);
    za_bank_destroy(b);
}

void test_key() {
    ZaBank *b = new_bank();
    int codes[28];
    for (int i = 0; i < 28; i++)
        codes[i] = (i % 7) + 1;
    uint8_t block[16];
    make_block(block, 0, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
    za_bank_write(b, 0x40, block, 16);
    set_voice(b, 3, 0x40, 0x1000, 0x3FFF, 0x3FFF, kFastEnvelope1, kHoldEnvelope2 /* release shift 0 */);

    /* Key off on an idle voice does nothing. */
    za_voice_key(b, 0, 1ull << 3);
    ZTEST_CHECK(!info_of(b, 3).active);

    za_voice_key(b, 1ull << 3, 0);
    render(b, 40);
    ZTEST_CHECK_EQ(info_of(b, 3).sample_index, 12);
    ZTEST_CHECK_EQ(za_voice_end_flags(b), 1ull << 3);
    ZTEST_CHECK_EQ(za_voice_envelope(b, 3), 0x7FFF);

    /* Key on again restarts the sample and the envelope and clears the end flag. */
    za_voice_key(b, 1ull << 3, 0);
    ZTEST_CHECK_EQ(info_of(b, 3).sample_index, 0);
    ZTEST_CHECK_EQ(za_voice_envelope(b, 3), 0);
    ZTEST_CHECK_EQ(info_of(b, 3).phase, ZA_PHASE_ATTACK);
    ZTEST_CHECK_EQ(za_voice_end_flags(b), 0);
    render(b, 10);

    /* Key off: release at shift 0 takes 16384 per frame, the voice stops after two frames. */
    za_voice_key(b, 0, 1ull << 3);
    ZTEST_CHECK_EQ(info_of(b, 3).phase, ZA_PHASE_RELEASE);
    ZTEST_CHECK_EQ(za_voice_envelope(b, 3), 0x7FFF);
    int16_t out[2];
    za_bank_render(b, out, 1);
    ZTEST_CHECK(out[0] != 0);
    ZTEST_CHECK_EQ(za_voice_envelope(b, 3), 0x7FFF - 16384);
    render(b, 1);
    ZTEST_CHECK_EQ(za_voice_envelope(b, 3), 0);
    ZTEST_CHECK(!info_of(b, 3).active);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], 0);

    /* Key on and key off in one call leave the voice idle. */
    za_voice_key(b, 1ull << 3, 1ull << 3);
    ZTEST_CHECK(!info_of(b, 3).active);

    /* Voices outside the bank are ignored. */
    ZaBank *small = za_bank_create(1024, 2);
    za_voice_key(small, ~0ull, 0);
    ZTEST_CHECK_EQ(za_voice_envelope(small, 2), 0);
    ZTEST_CHECK_EQ(za_voice_envelope(small, -1), 0);
    za_bank_destroy(small);
    za_bank_destroy(b);
}

int address_hits = 0;
void on_address(void *user) {
    address_hits++;
    if (user)
        (*static_cast<int *>(user))++;
}

void test_address_callback() {
    ZaBank *b = new_bank();
    int codes[28];
    constant_codes(codes, 1);
    uint8_t block[16];
    make_block(block, 0, 0, 0, codes);
    for (uint32_t n = 0; n < 3; n++)
        za_bank_write(b, 0x1000 + n * 16, block, 16);
    make_block(block, 0, 0, ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
    za_bank_write(b, 0x1030, block, 16);

    /* An address inside the third block. The voice enters it after 56 samples. */
    int user_hits = 0;
    address_hits = 0;
    za_bank_set_address_callback(b, 0, 0x1020 + 5, on_address, &user_hits);
    set_voice(b, 30, 0x1000, 0x1000, 0, 0);
    za_voice_key(b, 1ull << 30, 0);
    render(b, 55);
    ZTEST_CHECK_EQ(address_hits, 0);
    render(b, 1);
    ZTEST_CHECK_EQ(address_hits, 1);
    ZTEST_CHECK_EQ(user_hits, 1);
    render(b, 111);
    ZTEST_CHECK_EQ(address_hits, 1);
    /* The sample loops over four blocks: the block is entered again 112 frames later. */
    render(b, 1);
    ZTEST_CHECK_EQ(address_hits, 2);

    /* At half pitch the same block is reached after 112 frames. */
    set_voice(b, 30, 0x1000, 0x0800, 0, 0);
    za_voice_key(b, 1ull << 30, 0);
    address_hits = 0;
    render(b, 111);
    ZTEST_CHECK_EQ(address_hits, 0);
    render(b, 1);
    ZTEST_CHECK_EQ(address_hits, 1);

    /* The second slot is independent. A block entered by key on is reported in the next frame. */
    za_bank_set_address_callback(b, 1, 0x1000, on_address, nullptr);
    address_hits = 0;
    za_voice_key(b, 1ull << 30, 0);
    ZTEST_CHECK_EQ(address_hits, 0);
    render(b, 1);
    ZTEST_CHECK_EQ(address_hits, 1);

    /* A cleared slot does not fire. */
    za_bank_set_address_callback(b, 0, 0, nullptr, nullptr);
    za_bank_set_address_callback(b, 1, 0, nullptr, nullptr);
    address_hits = 0;
    render(b, 500);
    ZTEST_CHECK_EQ(address_hits, 0);
    za_bank_destroy(b);
}

/* The signal path: core 0's output is core 1's external input. */
void test_core_routing() {
    ZaBank *b = new_bank();
    int codes[28];
    constant_codes(codes, 4); /* 0x4000 */
    uint8_t block[16];
    make_block(block, 0, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
    za_bank_write(b, 0, block, 16);
    int16_t out[2];
    const int full = 0x7FFF; /* envelope after the attack */

    /* One voice on core 0 and one on core 1, each alone. */
    set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF);
    set_voice(b, 24, 0, 0x1000, 0x3FFF, 0x3FFF);
    za_voice_key(b, 1, 0);
    render(b, 4);
    za_bank_render(b, out, 1);
    const int core0_alone = through_core1(mix_scale(0x4000, full, 0x7FFE, 0x7FFE));
    ZTEST_CHECK_EQ(out[0], core0_alone);
    ZTEST_CHECK_EQ(core0_alone, 16379); /* 0x4000 through four volumes of about one */

    /* Core 1's master volume scales core 0's voices too: a master of half on both cores
     * gives core 0's voices a quarter, core 1's voices a half. */
    za_core_volume(b, 0, 0x2000, 0x2000);
    za_core_volume(b, 1, 0x2000, 0x2000);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], through_core1(mix_scale(0x4000, full, 0x7FFE, 0x4000), 0x7FFF, 0x4000));
    ZTEST_CHECK_EQ(out[0], 4095);
    za_voice_key(b, 0, 1);
    render(b, 200);
    za_voice_key(b, 1ull << 24, 0);
    render(b, 4);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], mix_scale(0x4000, full, 0x7FFE, 0x4000));
    ZTEST_CHECK_EQ(out[0], 8191);

    /* Core 1's input volume scales core 0's output only, and inverts it when negative, as the
     * driver's surround mode does on the right side. */
    za_core_volume(b, 0, 0x3FFF, 0x3FFF);
    za_core_volume(b, 1, 0x3FFF, 0x3FFF);
    za_voice_key(b, 0, 1ull << 24);
    render(b, 200);
    za_voice_key(b, 1, 0);
    render(b, 4);
    za_core_input_volume(b, 1, 0x4000, -0x7FFF);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], through_core1(mix_scale(0x4000, full, 0x7FFE, 0x7FFE), 0x4000));
    ZTEST_CHECK_EQ(out[1], through_core1(mix_scale(0x4000, full, 0x7FFE, 0x7FFE), -0x7FFF));
    ZTEST_CHECK(out[1] < 0);
    za_core_input_volume(b, 1, 0, 0);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], 0);
    /* Core 0's own input volume has nothing connected to it. */
    za_core_input_volume(b, 0, 0x7FFF, 0x7FFF);
    za_core_input_volume(b, 1, 0x7FFF, 0x7FFF);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], core0_alone);

    /* A master fade on both cores: core 0's voices fall with the square of the fade. */
    za_core_volume(b, 0, 0x1000, 0x1000); /* level 0x2000, a quarter */
    za_core_volume(b, 1, 0x1000, 0x1000);
    za_bank_render(b, out, 1);
    ZTEST_CHECK_EQ(out[0], through_core1(mix_scale(0x4000, full, 0x7FFE, 0x2000), 0x7FFF, 0x2000));
    ZTEST_CHECK_EQ(out[0], 1023); /* -24.1 dB against 16379, a quarter is -12.0 dB */
    za_core_volume(b, 0, 0x3FFF, 0x3FFF);
    za_core_volume(b, 1, 0x3FFF, 0x3FFF);

    /* Core 0's reverb returns into core 0's output, so it reaches the output through core 1's
     * input, and core 1's reverb does not take core 0's output: with core 1's reverb on and
     * core 0's off, a voice of core 0 that sends to the reverb is heard dry only. */
    ZaReverbParams r{};
    r.type = ZA_REVERB_ECHO;
    r.depth_left = r.depth_right = 0x7FFF;
    za_reverb_set(b, 1, &r);
    za_reverb_enable(b, 1, true);
    za_core_switches(b, 0, 0, 0, 1, 1);
    std::vector<int16_t> tail;
    za_voice_key(b, 0, 1);
    render(b, 8, &tail);
    tail.clear();
    render(b, 48000, &tail);
    bool silent = true;
    for (int16_t v : tail)
        silent = silent && v == 0;
    ZTEST_CHECK(silent);
    /* The same voice on core 1 does feed core 1's reverb: its echo is heard after the voice ends. */
    za_core_switches(b, 1, 0, 0, 1, 1);
    za_voice_key(b, 1ull << 24, 0);
    render(b, 8);
    za_voice_key(b, 0, 1ull << 24);
    tail.clear();
    render(b, 48000, &tail);
    int peak = 0;
    for (size_t i = 2000; i < tail.size(); i++)
        peak = std::max(peak, std::abs(static_cast<int>(tail[i])));
    ZTEST_CHECK(peak > 100);
    za_bank_destroy(b);
}

int pull_calls = 0;
int pull_constant(void *user, int16_t *out, int frames) {
    pull_calls++;
    int limit = *static_cast<int *>(user);
    int n = frames < limit ? frames : limit;
    for (int i = 0; i < n; i++) {
        out[i * 2] = 1000;
        out[i * 2 + 1] = -2000;
    }
    *static_cast<int *>(user) = limit - n;
    return n;
}

void test_pcm_streams() {
    ZaBank *b = new_bank();
    std::vector<int16_t> ramp(200);
    for (int i = 0; i < 100; i++) {
        ramp[static_cast<size_t>(i) * 2] = static_cast<int16_t>(i * 100);
        ramp[static_cast<size_t>(i) * 2 + 1] = static_cast<int16_t>(-i * 300);
    }
    /* The streams enter core 1 and pass its master volume (level 0x7FFE for the default word):
     * a unity stream volume passes the samples with core 1's master applied only. */
    auto master1 = [](int x) { return (x * 0x7FFE) >> 15; };
    ZTEST_CHECK_EQ(za_pcm_stream_write(b, 0, ramp.data(), 100), 100);
    ZTEST_CHECK_EQ(za_pcm_stream_queued(b, 0), 100);
    std::vector<int16_t> out;
    render(b, 120, &out);
    ZTEST_CHECK_EQ(za_pcm_stream_queued(b, 0), 0);
    int mismatches = 0;
    for (size_t i = 0; i < 200; i++)
        mismatches += out[i] != master1(ramp[i]);
    ZTEST_CHECK_EQ(mismatches, 0);
    bool silent = true;
    for (size_t i = 200; i < 240; i++)
        silent = silent && out[i] == 0;
    ZTEST_CHECK(silent);

    /* Scaled by the stream's volume, per side. */
    za_pcm_stream_set_volume(b, 0, 0x4000, -0x2000);
    za_pcm_stream_write(b, 0, ramp.data(), 100);
    out.clear();
    render(b, 100, &out);
    mismatches = 0;
    for (int i = 0; i < 100; i++) {
        if (out[static_cast<size_t>(i) * 2] != master1(i * 50))
            mismatches++;
        if (out[static_cast<size_t>(i) * 2 + 1] != master1((-i * 300 * -0x2000) >> 15))
            mismatches++;
    }
    ZTEST_CHECK_EQ(mismatches, 0);

    /* Core 0's master volume does not touch the streams, core 1's does. */
    za_core_volume(b, 0, 0, 0);
    za_pcm_stream_set_volume(b, 0, ZA_PCM_VOLUME_UNITY, ZA_PCM_VOLUME_UNITY);
    za_pcm_stream_write(b, 0, ramp.data() + 20, 1);
    out.clear();
    render(b, 1, &out);
    ZTEST_CHECK_EQ(out[0], master1(1000));
    za_core_volume(b, 1, 0x2000, 0);
    za_pcm_stream_write(b, 0, ramp.data() + 20, 1);
    out.clear();
    render(b, 1, &out);
    ZTEST_CHECK_EQ(out[0], 500);
    ZTEST_CHECK_EQ(out[1], 0);
    za_core_volume(b, 1, 0x3FFF, 0x3FFF);

    /* The second stream by pull callback, mixed with the first. */
    int available = 150;
    pull_calls = 0;
    za_pcm_stream_set_pull(b, 1, pull_constant, &available);
    za_pcm_stream_set_volume(b, 1, 0x4000, 0x4000);
    za_pcm_stream_write(b, 0, ramp.data(), 100);
    out.clear();
    render(b, 200, &out);
    ZTEST_CHECK(pull_calls >= 1);
    ZTEST_CHECK_EQ(available, 0);
    mismatches = 0;
    for (int i = 0; i < 200; i++) {
        int left = master1((i < 100 ? i * 100 : 0) + (i < 150 ? 500 : 0));
        int right = master1((i < 100 ? -i * 300 : 0) + (i < 150 ? -1000 : 0));
        if (out[static_cast<size_t>(i) * 2] != left || out[static_cast<size_t>(i) * 2 + 1] != right)
            mismatches++;
    }
    ZTEST_CHECK_EQ(mismatches, 0);
    za_pcm_stream_set_pull(b, 1, nullptr, nullptr);

    /* The ring buffer takes what fits. */
    std::vector<int16_t> big(static_cast<size_t>(ZA_PCM_STREAM_CAPACITY) * 2 + 200, 7);
    ZTEST_CHECK_EQ(za_pcm_stream_write(b, 1, big.data(), ZA_PCM_STREAM_CAPACITY + 100), ZA_PCM_STREAM_CAPACITY);
    ZTEST_CHECK_EQ(za_pcm_stream_write(b, 1, big.data(), 10), 0);
    render(b, 1000);
    ZTEST_CHECK_EQ(za_pcm_stream_queued(b, 1), ZA_PCM_STREAM_CAPACITY - 1000);
    ZTEST_CHECK_EQ(za_pcm_stream_write(b, 1, big.data(), 5000), 1000);
    za_pcm_stream_clear(b, 1);
    ZTEST_CHECK_EQ(za_pcm_stream_queued(b, 1), 0);
    /* A stream number past the last one takes nothing, and the last one takes data. */
    ZTEST_CHECK_EQ(za_pcm_stream_write(b, ZA_PCM_STREAMS, big.data(), 10), 0);
    ZTEST_CHECK_EQ(za_pcm_stream_write(b, ZA_PCM_STREAMS - 1, big.data(), 10), 10);
    za_pcm_stream_clear(b, ZA_PCM_STREAMS - 1);
    za_bank_destroy(b);
}

int tick_count = 0;
uint64_t tick_frames[16];
void on_tick(void *user) {
    if (tick_count < 16)
        tick_frames[tick_count] = za_bank_frames_rendered(static_cast<ZaBank *>(user));
    tick_count++;
}

void test_tick() {
    ZaBank *b = new_bank();
    tick_count = 0;
    za_bank_set_tick(b, 96, on_tick, b);
    render(b, 480);
    ZTEST_CHECK_EQ(tick_count, 5);
    render(b, 1);
    ZTEST_CHECK_EQ(tick_count, 6);
    render(b, 95);
    ZTEST_CHECK_EQ(tick_count, 6);
    render(b, 1000);
    ZTEST_CHECK_EQ(tick_count, 6 + 11); /* frames 576 to 1575 hold the ticks at 576, 672 ... 1536 */
    for (int i = 0; i < 16; i++)
        ZTEST_CHECK_EQ(tick_frames[i], static_cast<uint64_t>(i) * 96);
    za_bank_set_tick(b, 0, nullptr, nullptr);
    render(b, 1000);
    ZTEST_CHECK_EQ(tick_count, 17);
    za_bank_destroy(b);
}

void test_noise_and_pitch_modulation() {
    /* Noise replaces the sample of the selected voice and changes over time. */
    {
        ZaBank *b = new_bank();
        set_voice(b, 1, 0, 0x1000, 0x3FFF, 0x3FFF);
        za_core_switches(b, 0, 1u << 1, 0, 0, 0x00FFFFFF);
        za_core_noise_clock(b, 0, 0x3F);
        za_voice_key(b, 1ull << 1, 0);
        int changes = 0, positive = 0, negative = 0, previous = 0;
        for (int i = 0; i < 4000; i++) {
            render(b, 1);
            int s = info_of(b, 1).sample;
            if (s != previous)
                changes++;
            if (s > 0)
                positive++;
            if (s < 0)
                negative++;
            previous = s;
        }
        ZTEST_CHECK(changes > 1000);
        ZTEST_CHECK(positive > 500 && negative > 500);

        /* A slower clock changes the value less often. */
        za_core_noise_clock(b, 0, 0x20);
        int slow_changes = 0;
        for (int i = 0; i < 4000; i++) {
            render(b, 1);
            int s = info_of(b, 1).sample;
            if (s != previous)
                slow_changes++;
            previous = s;
        }
        ZTEST_CHECK(slow_changes > 0 && slow_changes < changes / 4);
        za_bank_destroy(b);
    }
    /* Pitch modulation: voice 1 follows the output of voice 0. */
    {
        ZaBank *b = new_bank();
        int codes[28];
        constant_codes(codes, 4);
        uint8_t block[16];
        make_block(block, 0, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
        za_bank_write(b, 0, block, 16);
        constant_codes(codes, 1);
        make_block(block, 0, 0, 0, codes);
        for (uint32_t n = 0; n < 64; n++)
            za_bank_write(b, 0x1000 + n * 16, block, 16);
        set_voice(b, 0, 0, 0x1000, 0, 0);
        za_voice_key(b, 1, 0);
        render(b, 8); /* voice 0 now outputs (0x4000 * 0x7FFF) >> 15 = 16383 every frame */
        set_voice(b, 1, 0x1000, 0x1000, 0, 0);
        za_core_switches(b, 0, 0, 1u << 1, 0, 0x00FFFFFF);
        za_voice_key(b, 1ull << 1, 0);
        const uint32_t step = (0x1000u * (16383u + 0x8000u)) >> 15;
        ZTEST_CHECK_EQ(step, 6143);
        render(b, 1);
        ZTEST_CHECK_EQ(info_of(b, 1).sample_index, 1);
        ZTEST_CHECK_EQ(info_of(b, 1).fraction, 6143 - 4096);
        render(b, 99);
        const uint32_t position = step * 100;
        ZTEST_CHECK_EQ(info_of(b, 1).block_address, 0x1000 + (position >> 12) / 28 * 16);
        ZTEST_CHECK_EQ(info_of(b, 1).sample_index, (position >> 12) % 28);
        ZTEST_CHECK_EQ(info_of(b, 1).fraction, position & 0xFFF);
        /* Voice 0 of a core is never modulated. */
        za_core_switches(b, 0, 0, 1u, 0, 0x00FFFFFF);
        za_voice_key(b, 1, 0);
        render(b, 10);
        ZTEST_CHECK_EQ(info_of(b, 0).sample_index, 10);
        ZTEST_CHECK_EQ(info_of(b, 0).fraction, 0);
        za_bank_destroy(b);
    }
}

/* A script of writes that uses most features, applied to a bank. */
void scripted_setup(ZaBank *b, bool table_interpolation) {
    za_bank_set_interpolation(b, table_interpolation ? ZA_INTERPOLATION_TABLE : ZA_INTERPOLATION_NONE);
    lcg_state = 777;
    for (uint32_t n = 0; n < 32; n++) {
        int codes[28];
        for (int &c : codes)
            c = static_cast<int>(lcg() & 15);
        uint8_t block[16];
        int flags = n == 0 ? ZA_BLOCK_LOOP_START : (n == 31 ? ZA_BLOCK_END | ZA_BLOCK_REPEAT : 0);
        make_block(block, 4 + static_cast<int>(n % 5), static_cast<int>(n % 5), flags, codes);
        za_bank_write(b, 0x8000 + n * 16, block, 16);
    }
    for (int v = 0; v < 12; v++) {
        int voice = v * 4;
        set_voice(b, voice, 0x8000 + static_cast<uint32_t>(v) * 32, static_cast<uint16_t>(0x400 + v * 0x333),
                  static_cast<int16_t>(0x0400 + v * 0x100), static_cast<int16_t>(0x1000 - v * 0x100),
                  static_cast<uint16_t>(0x8000 | ((8 + v) << 10) | (5 << 4) | 9),
                  static_cast<uint16_t>(0xC000 | (14 << 8) | 0x20 | 12));
    }
    za_core_switches(b, 0, 1u << 20, 1u << 4, 0x00000FFF, 0x00FFFFFF);
    za_core_switches(b, 1, 0, 1u << 4, 0x00FFF000, 0x00FFFFFF);
    za_core_noise_clock(b, 0, 0x30);
    ZaReverbParams hall = {ZA_REVERB_HALL, 0x3000, 0x3000, 0, 0};
    ZaReverbParams studio = {ZA_REVERB_STUDIO_B, 0x2000, -0x2000, 0, 0};
    za_reverb_set(b, 0, &hall);
    za_reverb_set(b, 1, &studio);
    za_reverb_enable(b, 0, true);
    za_reverb_enable(b, 1, true);
    za_core_volume(b, 0, 0x3000, 0x3000);
    za_voice_key(b, 0x0000111111111111ull, 0);
}

void test_determinism() {
    for (int table = 0; table < 2; table++) {
        ZaBank *a = za_bank_create(ZA_SOUND_MEMORY_SIZE, ZA_MAX_VOICES);
        ZaBank *b = za_bank_create(ZA_SOUND_MEMORY_SIZE, ZA_MAX_VOICES);
        scripted_setup(a, table != 0);
        scripted_setup(b, table != 0);
        const int total = 20000;
        std::vector<int16_t> out_a(static_cast<size_t>(total) * 2), out_b(static_cast<size_t>(total) * 2);
        /* The first bank renders in one call, the second in uneven pieces, with the
         * same key off at the same frame. */
        za_bank_render(a, out_a.data(), 9000);
        za_voice_key(a, 0, 0x0000000000111111ull);
        za_bank_render(a, out_a.data() + 9000 * 2, total - 9000);
        int done = 0, piece = 1;
        bool keyed_off = false;
        while (done < total) {
            int n = piece;
            if (!keyed_off && done + n > 9000)
                n = 9000 - done;
            if (n > total - done)
                n = total - done;
            za_bank_render(b, out_b.data() + static_cast<size_t>(done) * 2, n);
            done += n;
            if (done == 9000 && !keyed_off) {
                za_voice_key(b, 0, 0x0000000000111111ull);
                keyed_off = true;
            }
            piece = piece * 3 % 701 + 1;
        }
        ZTEST_CHECK(out_a == out_b);
        long long energy = 0;
        for (int16_t s : out_a)
            energy += std::abs(static_cast<int>(s));
        ZTEST_CHECK(energy > 100000); /* the script is audible */
        za_bank_destroy(a);
        za_bank_destroy(b);
    }
}

/* Plays a short burst on voice 0 and returns frames of output. */
std::vector<int16_t> burst_response(int type, bool send, bool dry, bool enable, int frames, int delay = 0,
                                    int feedback = 0) {
    ZaBank *b = new_bank();
    int codes[28];
    constant_codes(codes, 6);
    uint8_t block[16];
    make_block(block, 0, 0, ZA_BLOCK_END, codes);
    za_bank_write(b, 0, block, 16);
    set_voice(b, 0, 0, 0x1000, 0x1800, 0x1000);
    za_core_switches(b, 0, 0, 0, send ? 1u : 0u, dry ? 0x00FFFFFFu : 0u);
    ZaReverbParams params = {type, 0x7FFF, 0x7FFF, delay, feedback};
    za_reverb_set(b, 0, &params);
    za_reverb_enable(b, 0, enable);
    za_voice_key(b, 1, 0);
    std::vector<int16_t> out;
    render(b, frames, &out);
    za_bank_destroy(b);
    return out;
}

long long energy_of(const std::vector<int16_t> &out, int first_frame, int last_frame) {
    long long sum = 0;
    for (int i = first_frame * 2; i < last_frame * 2 && i < static_cast<int>(out.size()); i++)
        sum += static_cast<long long>(out[static_cast<size_t>(i)]) * out[static_cast<size_t>(i)];
    return sum;
}

int peak_of(const std::vector<int16_t> &out, int first_frame, int last_frame) {
    int peak = 0;
    for (int i = first_frame * 2; i < last_frame * 2 && i < static_cast<int>(out.size()); i++) {
        int a = std::abs(static_cast<int>(out[static_cast<size_t>(i)]));
        peak = a > peak ? a : peak;
    }
    return peak;
}

void test_reverb() {
    const int second = ZA_OUTPUT_RATE;
    /* Room type off leaves the dry signal unchanged, with the send on or off. */
    const std::vector<int16_t> dry_only = burst_response(ZA_REVERB_OFF, false, true, false, 2000);
    ZTEST_CHECK(burst_response(ZA_REVERB_OFF, true, true, true, 2000) == dry_only);
    ZTEST_CHECK(peak_of(dry_only, 0, 28) > 1000);
    ZTEST_CHECK_EQ(energy_of(dry_only, 28, 2000), 0);
    /* A room without a send from any voice also leaves it unchanged. */
    ZTEST_CHECK(burst_response(ZA_REVERB_HALL, false, true, true, 2000) == dry_only);
    /* A disabled reverb takes no input. */
    ZTEST_CHECK_EQ(energy_of(burst_response(ZA_REVERB_HALL, true, false, false, second), 0, second), 0);

    /* Rooms with a dense tail: the tail is there after the burst and dies away. */
    const int rooms[] = {ZA_REVERB_ROOM, ZA_REVERB_STUDIO_A, ZA_REVERB_STUDIO_B, ZA_REVERB_STUDIO_C,
                         ZA_REVERB_HALL, ZA_REVERB_SPACE,    ZA_REVERB_PIPE};
    for (int type : rooms) {
        const std::vector<int16_t> wet = burst_response(type, true, false, true, 12 * second);
        const long long early = energy_of(wet, 0, second);
        const long long middle = energy_of(wet, 2 * second, 3 * second);
        const long long late = energy_of(wet, 11 * second, 12 * second);
        if (std::getenv("ZA_TEST_VERBOSE"))
            printf("room %d: early %lld middle %lld late %lld peak %d\n", type, early, middle, late,
                   peak_of(wet, 0, 12 * second));
        ZTEST_CHECK(early > 0);
        ZTEST_CHECK(energy_of(wet, 100, second) > 0); /* output continues after the 28-frame burst */
        ZTEST_CHECK(middle < early);
        ZTEST_CHECK(late * 1000 < early);
        ZTEST_CHECK(peak_of(wet, 0, second) > 100);
        /* The integer filters settle within two units of zero, not always at zero. */
        ZTEST_CHECK(peak_of(wet, 11 * second, 12 * second) <= 2);
        ZTEST_CHECK(peak_of(wet, 0, 12 * second) < 32767);
        /* With the dry path on, the tail follows the dry burst. */
        const std::vector<int16_t> both = burst_response(type, true, true, true, second);
        ZTEST_CHECK(std::equal(dry_only.begin(), dry_only.begin() + 20, both.begin()));
        ZTEST_CHECK(energy_of(both, 28, second) > 0);
    }

    /* Delay: one echo, then silence, ignoring feedback (single-tap delay). Echo: repeats that get weaker. */
    {
        const std::vector<int16_t> wet = burst_response(ZA_REVERB_DELAY, true, false, true, 6 * second);
        if (std::getenv("ZA_TEST_VERBOSE")) {
            for (int s = 0; s < 6; s++)
                printf("delay second %d: %lld\n", s, energy_of(wet, s * second, (s + 1) * second));
        }
        ZTEST_CHECK(energy_of(wet, 0, 2 * second) > 0);
        ZTEST_CHECK(peak_of(wet, 0, second) > 100);
        ZTEST_CHECK(peak_of(wet, second, 6 * second) <= 2);

        /* Passing a non-zero feedback to ZA_REVERB_DELAY must not add repeating feedback taps,
         * while delay still controls the single echo's timing. */
        const std::vector<int16_t> delay_fb0 = burst_response(ZA_REVERB_DELAY, true, false, true, 6 * second, 64, 0);
        const std::vector<int16_t> delay_fb120 = burst_response(ZA_REVERB_DELAY, true, false, true, 6 * second, 64, 120);
        ZTEST_CHECK(delay_fb120 == delay_fb0);
        ZTEST_CHECK(peak_of(delay_fb120, 0, second) > 100);
        ZTEST_CHECK(peak_of(delay_fb120, second, 6 * second) <= 2);

        const std::vector<int16_t> delay_near = burst_response(ZA_REVERB_DELAY, true, false, true, second, 30, 120);
        int first_delay_far = 0, first_delay_near = 0;
        while (first_delay_far < second && wet[static_cast<size_t>(first_delay_far) * 2] == 0 &&
               wet[static_cast<size_t>(first_delay_far) * 2 + 1] == 0)
            first_delay_far++;
        while (first_delay_near < second && delay_near[static_cast<size_t>(first_delay_near) * 2] == 0 &&
               delay_near[static_cast<size_t>(first_delay_near) * 2 + 1] == 0)
            first_delay_near++;
        ZTEST_CHECK(first_delay_near < first_delay_far);
    }
    {
        const std::vector<int16_t> wet = burst_response(ZA_REVERB_ECHO, true, false, true, 8 * second, 127, 64);
        if (std::getenv("ZA_TEST_VERBOSE")) {
            for (int s = 0; s < 8; s++)
                printf("echo second %d: %lld\n", s, energy_of(wet, s * second, (s + 1) * second));
        }
        const long long first = energy_of(wet, 0, 2 * second);
        const long long later = energy_of(wet, 4 * second, 6 * second);
        ZTEST_CHECK(first > 0);
        ZTEST_CHECK(later > 0);
        ZTEST_CHECK(later < first);
        /* A shorter delay setting brings the first echo earlier. */
        const std::vector<int16_t> near = burst_response(ZA_REVERB_ECHO, true, false, true, second, 30, 64);
        int first_far = 0, first_near = 0;
        while (first_far < second && wet[static_cast<size_t>(first_far) * 2] == 0 &&
               wet[static_cast<size_t>(first_far) * 2 + 1] == 0)
            first_far++;
        while (first_near < second && near[static_cast<size_t>(first_near) * 2] == 0 &&
               near[static_cast<size_t>(first_near) * 2 + 1] == 0)
            first_near++;
        if (std::getenv("ZA_TEST_VERBOSE"))
            printf("first echo: delay 127 at frame %d, delay 30 at frame %d\n", first_far, first_near);
        ZTEST_CHECK(first_near < first_far);
        /* The echo room's positions are taken as samples at 24 kHz: the comb reads what the
         * reflection wrote 0x1FFF - 0x1005 = 0xFFA units of four samples earlier, 16360 steps
         * of 24 kHz or 32720 output frames. The all-pass taps add 8 steps and the two passes
         * of the resampling filter about 40 frames. The burst lasts 28 frames. */
        ZTEST_CHECK(first_far >= 32720 && first_far <= 32720 + 16 + 60);
        /* ZA_REVERB_ECHO with feedback == 0 keeps the room's default feedback (repeats continue). */
        const std::vector<int16_t> echo_default_fb = burst_response(ZA_REVERB_ECHO, true, false, true, 4 * second, 64, 0);
        ZTEST_CHECK(energy_of(echo_default_fb, 2 * second, 4 * second) > 0);
    }

    /* Reflection IIR saturation on a full-scale transient: driving opposite full-scale steps timed
     * with wall feedback must saturate cleanly instead of overflowing signed 32-bit multiplication
     * and wrapping polarity. */
    {
        ZaBank *b = new_bank();
        int codes[28];
        uint8_t block[16];
        constant_codes(codes, 7);
        make_block(block, 0, 1, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
        za_bank_write(b, 0x0, block, 16);
        constant_codes(codes, 8);
        make_block(block, 0, 1, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
        za_bank_write(b, 0x10, block, 16);
        /* Two voices per polarity saturate the reverb send cleanly to +32767 or -32768. */
        set_voice(b, 0, 0x0, 0x1000, 0x3FFF, 0x3FFF);
        set_voice(b, 1, 0x0, 0x1000, 0x3FFF, 0x3FFF);
        set_voice(b, 2, 0x10, 0x1000, 0x3FFF, 0x3FFF);
        set_voice(b, 3, 0x10, 0x1000, 0x3FFF, 0x3FFF);
        za_core_switches(b, 0, 0, 0, 0, 0);
        za_voice_key(b, 0xFu, 0);
        render(b, 8); /* reach full envelope and saturated +/-32767..32768 samples */

        ZaReverbParams params = {ZA_REVERB_ECHO, 0x7FFF, 0x7FFF, 1, 127};
        za_reverb_set(b, 0, &params);
        za_reverb_enable(b, 0, true);

        std::vector<int16_t> out;
        /* Delay 1 gives a 208-frame reflection feedback loop. Prime the delay line so that at
         * frame ~267 input (+32768) and wall feedback (+32511) sum to +65279 while same_previous
         * is -32768; without saturation/64-bit math this wraps negative and latches at -32768. */
        za_core_switches(b, 0, 0, 0, 0xCu, 0); /* wet = -32768 */
        render(b, 40, &out);
        za_core_switches(b, 0, 0, 0, 0x3u, 0); /* wet = +32767 */
        render(b, 80, &out);
        za_core_switches(b, 0, 0, 0, 0x0u, 0); /* wet = 0 */
        render(b, 88, &out);
        za_core_switches(b, 0, 0, 0, 0x3u, 0); /* wet = +32767 */
        render(b, 40, &out);
        za_core_switches(b, 0, 0, 0, 0xCu, 0); /* wet = -32768 */
        render(b, 80, &out);
        za_core_switches(b, 0, 0, 0, 0x0u, 0); /* wet = 0 */
        render(b, 372, &out);

        /* The echo of frames 248..327 arrives at frames ~511..590 and must stay strongly positive. */
        int min_l = 32767, min_r = 32767;
        for (int f = 530; f <= 570; f++) {
            min_l = std::min(min_l, static_cast<int>(out[static_cast<size_t>(f) * 2]));
            min_r = std::min(min_r, static_cast<int>(out[static_cast<size_t>(f) * 2 + 1]));
        }
        ZTEST_CHECK(min_l > 20000);
        ZTEST_CHECK(min_r > 20000);

        /* Exercise full-scale alternating transients across all active presets to guard against
         * any signed overflow across room coefficient sets. */
        for (int type = ZA_REVERB_ROOM; type < ZA_REVERB_TYPE_COUNT; type++) {
            ZaReverbParams p = {type, 0x7FFF, 0x7FFF, 1, 127};
            za_reverb_set(b, 0, &p);
            std::vector<int16_t> stress;
            for (int step = 0; step < 200; step++) {
                za_core_switches(b, 0, 0, 0, (step & 1) ? 0x3u : 0xCu, 0);
                render(b, 64, &stress);
            }
            ZTEST_CHECK(peak_of(stress, 0, static_cast<int>(stress.size() / 2)) > 0);
        }
        za_bank_destroy(b);
    }

    /* The depth scales the reverb output, and changing only the depth keeps the tail. */
    {
        ZaBank *b = new_bank();
        int codes[28];
        constant_codes(codes, 6);
        uint8_t block[16];
        make_block(block, 0, 0, ZA_BLOCK_END, codes);
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x1800, 0x1800);
        za_core_switches(b, 0, 0, 0, 1, 0);
        ZaReverbParams params = {ZA_REVERB_HALL, 0x7FFF, 0x7FFF, 0, 0};
        za_reverb_set(b, 0, &params);
        za_reverb_enable(b, 0, true);
        za_voice_key(b, 1, 0);
        std::vector<int16_t> full, none, again;
        render(b, second / 2, &full);
        params.depth_left = params.depth_right = 0;
        za_reverb_set(b, 0, &params);
        render(b, second / 2, &none);
        params.depth_left = params.depth_right = 0x7FFF;
        za_reverb_set(b, 0, &params);
        render(b, second / 2, &again);
        ZTEST_CHECK(energy_of(full, 0, second / 2) > 0);
        ZTEST_CHECK_EQ(energy_of(none, 0, second / 2), 0);
        ZTEST_CHECK(energy_of(again, 0, second / 2) > 0);
        /* Selecting another room clears the work buffer. */
        params.type = ZA_REVERB_ROOM;
        za_reverb_set(b, 0, &params);
        std::vector<int16_t> cleared;
        render(b, second / 2, &cleared);
        ZTEST_CHECK_EQ(energy_of(cleared, 0, second / 2), 0);
        za_bank_destroy(b);
    }
}

void test_lock() {
    ZaBank *b = new_bank();
    int codes[28];
    constant_codes(codes, 3);
    uint8_t block[16];
    make_block(block, 0, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);
    za_bank_write(b, 0, block, 16);
    /* The mutex is recursive. */
    za_lock(b);
    za_lock(b);
    set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF);
    za_unlock(b);
    za_unlock(b);
    /* One thread mixes while this one makes driver calls under the lock. */
    std::thread mixer([b] {
        std::vector<int16_t> out(480 * 2);
        for (int i = 0; i < 200; i++)
            za_bank_render(b, out.data(), 480);
    });
    for (int i = 0; i < 2000; i++) {
        za_lock(b);
        set_voice(b, i % 48, 0, static_cast<uint16_t>(0x800 + i), 0x1000, 0x1000);
        za_voice_key(b, 1ull << (i % 48), 1ull << ((i + 24) % 48));
        (void)za_voice_envelope(b, i % 48);
        za_unlock(b);
    }
    mixer.join();
    ZTEST_CHECK_EQ(za_bank_frames_rendered(b), 200 * 480);
    za_bank_destroy(b);
}

void test_initial_mix_level() {
    int codes[28];
    constant_codes(codes, 4);
    uint8_t block[16];
    make_block(block, 0, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);

    /* A bank created while global master/group levels are already muted or lowered must start
     * immediately at those targets with zero initial 10 ms ramp burst. */
    za_mix_set_master_level(0.0f);
    za_mix_set_group_level(ZA_GROUP_MUSIC, 0.25f);
    {
        ZaBank *b = new_bank();
        ZTEST_CHECK_EQ(za_bank_group_level_now(b, ZA_GROUP_MUSIC), 0.25f);
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF);
        za_voice_set_group(b, 0, ZA_GROUP_MUSIC);
        za_voice_key(b, 1, 0);
        std::vector<int16_t> out;
        render(b, 64, &out);
        bool silent = true;
        for (int16_t s : out)
            silent = silent && s == 0;
        ZTEST_CHECK(silent);
        za_bank_destroy(b);
    }

    za_mix_set_master_level(1.0f);
    za_mix_set_group_level(ZA_GROUP_MUSIC, 0.0f);
    {
        ZaBank *b = new_bank();
        ZTEST_CHECK_EQ(za_bank_group_level_now(b, ZA_GROUP_MUSIC), 0.0f);
        ZTEST_CHECK_EQ(za_bank_group_level_now(b, ZA_GROUP_EFFECTS), 1.0f);
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF);
        za_voice_set_group(b, 0, ZA_GROUP_MUSIC);
        za_voice_key(b, 1, 0);
        std::vector<int16_t> out;
        render(b, 64, &out);
        bool silent = true;
        for (int16_t s : out)
            silent = silent && s == 0;
        ZTEST_CHECK(silent);
        za_bank_destroy(b);
    }

    za_mix_set_master_level(1.0f);
    za_mix_set_group_level(ZA_GROUP_MUSIC, 1.0f);
}

void test_envelope_and_sweep_wait_preservation() {
    int codes[28];
    constant_codes(codes, 4);
    uint8_t block[16];
    make_block(block, 0, 0, ZA_BLOCK_LOOP_START | ZA_BLOCK_END | ZA_BLOCK_REPEAT, codes);

    /* Redundant envelope writes or writes affecting non-active phases must preserve envelope_wait. */
    {
        ZaBank *b = new_bank();
        za_bank_write(b, 0, block, 16);
        const uint16_t slow_attack = static_cast<uint16_t>((13 << 10) | 0x0F); /* wait 4, delta +7 */
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF, slow_attack, kHoldEnvelope2);
        za_voice_key(b, 1, 0);
        render(b, 2);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0);
        ZaVoiceParams p{};
        p.envelope1 = slow_attack;                           /* unchanged */
        p.envelope2 = static_cast<uint16_t>(kHoldEnvelope2 | 5); /* release change during attack */
        za_voice_set(b, 0, &p, ZA_VOICE_ENVELOPE1 | ZA_VOICE_ENVELOPE2);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 7);

        /* Changing the active phase's rate resets envelope_wait so the faster rate acts at once. */
        render(b, 2);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 7);
        p.envelope1 = static_cast<uint16_t>((11 << 10) | 0x0F); /* wait 1, delta +7 */
        za_voice_set(b, 0, &p, ZA_VOICE_ENVELOPE1);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 14);
        za_bank_destroy(b);
    }

    /* In sustain, rewriting envelope1 or changing release bits in envelope2 preserves sustain wait. */
    {
        ZaBank *b = new_bank();
        za_bank_write(b, 0, block, 16);
        const uint16_t slow_sustain = static_cast<uint16_t>(0x4000 | (13 << 8) | 5); /* wait 4, delta -8 */
        set_voice(b, 0, 0, 0x1000, 0x3FFF, 0x3FFF, kFastEnvelope1, slow_sustain);
        za_voice_key(b, 1, 0);
        render(b, 3);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0x7FFF);
        ZTEST_CHECK_EQ(info_of(b, 0).phase, ZA_PHASE_SUSTAIN);
        render(b, 2);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0x7FFF);
        ZaVoiceParams p{};
        p.envelope1 = static_cast<uint16_t>((13 << 10) | 0x0F);
        p.envelope2 = static_cast<uint16_t>(0x4000 | (13 << 8) | 10); /* only release shift changed */
        za_voice_set(b, 0, &p, ZA_VOICE_ENVELOPE1 | ZA_VOICE_ENVELOPE2);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0x7FFF);
        render(b, 1);
        ZTEST_CHECK_EQ(za_voice_envelope(b, 0), 0x7FFF - 8);
        za_bank_destroy(b);
    }

    /* Rewriting an identical volume sweep word preserves the sweep wait counter. */
    {
        ZaBank *b = new_bank();
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x1000, 0x0100, 0);
        const int16_t slow_sweep = static_cast<int16_t>(0x8000 | (13 << 2)); /* wait 4, delta +7 */
        ZaVoiceParams p{};
        p.volume_left = slow_sweep;
        za_voice_set(b, 0, &p, ZA_VOICE_VOLUME_LEFT);
        render(b, 2);
        ZTEST_CHECK_EQ(info_of(b, 0).volume_left, 0x200);
        za_voice_set(b, 0, &p, ZA_VOICE_VOLUME_LEFT); /* redundant write */
        render(b, 1);
        ZTEST_CHECK_EQ(info_of(b, 0).volume_left, 0x200);
        render(b, 1);
        ZTEST_CHECK_EQ(info_of(b, 0).volume_left, 0x200 + 7);
        za_bank_destroy(b);
    }
}

} // namespace

/* The settled shortcut of the reverb gives the output the network gives, sample for sample:
 * silence before the first sound, a burst, a silence long enough for the network to settle, a
 * second burst and its tail, on a bank with the shortcut and on one without. */
void test_reverb_settled() {
    const int second = ZA_OUTPUT_RATE;
    int settled_rooms = 0;
    for (int type = 0; type < ZA_REVERB_TYPE_COUNT; type++) {
        const bool echo = type == ZA_REVERB_ECHO || type == ZA_REVERB_DELAY;
        std::vector<int16_t> out[2];
        uint64_t before_sound = 0, after_tail = 0, total = 0;
        for (int shortcut = 0; shortcut < 2; shortcut++) {
            ZaBank *b = new_bank();
            za_bank_set_reverb_shortcut(b, shortcut != 0);
            int codes[28];
            for (int i = 0; i < 28; i++)
                codes[i] = (i * 5 + 3) % 16 - 8;
            uint8_t block[16];
            make_block(block, 1, 1, ZA_BLOCK_END, codes);
            za_bank_write(b, 0, block, 16);
            set_voice(b, 0, 0, 0x0800, 0x3000, 0x2000);
            za_core_switches(b, 0, 0, 0, 1u, 0x00FFFFFFu);
            ZaReverbParams params = {type, 0x7FFF, 0x6000, echo ? 64 : 0, echo ? 64 : 0};
            za_reverb_set(b, 0, &params);
            za_reverb_enable(b, 0, true);
            render(b, 3 * second, &out[shortcut]);
            const uint64_t silent = za_bank_reverb_settled_frames(b);
            for (int burst = 0; burst < 2; burst++) {
                for (int k = 0; k < 20; k++) {
                    za_voice_key(b, 1, 0);
                    render(b, 300, &out[shortcut]);
                }
                render(b, burst == 0 ? 12 * second : 3 * second, &out[shortcut]);
                if (burst == 0 && shortcut)
                    after_tail = za_bank_reverb_settled_frames(b) - silent;
            }
            if (shortcut) {
                before_sound = silent;
                total = za_bank_reverb_settled_frames(b);
            } else {
                ZTEST_CHECK_EQ(za_bank_reverb_settled_frames(b), 0u);
            }
            za_bank_destroy(b);
        }
        if (std::getenv("ZA_TEST_VERBOSE"))
            printf("room %d: settled frames before the sound %llu, in the first tail %llu, in all %llu\n", type,
                   static_cast<unsigned long long>(before_sound), static_cast<unsigned long long>(after_tail),
                   static_cast<unsigned long long>(total));
        ZTEST_CHECK(out[0].size() == out[1].size());
        ZTEST_CHECK(out[0] == out[1]);
        ZTEST_CHECK(energy_of(out[0], 3 * second, 4 * second) > 0);
        /* Before the first sound the network is silent and settles after one turn of its buffer
         * (2.05 s for the largest rooms). */
        if (type != ZA_REVERB_OFF)
            ZTEST_CHECK(before_sound > 0);
        if (after_tail > 0)
            settled_rooms++;
    }
    /* Some rooms settle again after a sound: their residue stops changing. */
    ZTEST_CHECK(settled_rooms > 0);

    /* A random sequence of sounds, silences, enables and room changes on both cores. */
    std::vector<int16_t> out[2];
    uint64_t settled = 0;
    for (int shortcut = 0; shortcut < 2; shortcut++) {
        ZaBank *b = new_bank();
        za_bank_set_reverb_shortcut(b, shortcut != 0);
        int codes[28];
        for (int i = 0; i < 28; i++)
            codes[i] = (i * 7 + 1) % 16 - 8;
        uint8_t block[16];
        make_block(block, 2, 2, ZA_BLOCK_END, codes);
        za_bank_write(b, 0, block, 16);
        set_voice(b, 0, 0, 0x0900, 0x2800, 0x3000);
        set_voice(b, ZA_VOICES_PER_CORE, 0, 0x0700, 0x3000, 0x2000);
        za_core_switches(b, 0, 0, 0, 1u, 0x00FFFFFFu);
        za_core_switches(b, 1, 0, 0, 1u, 0x00FFFFFFu);
        uint32_t seed = 77;
        auto next = [&](uint32_t range) {
            seed = seed * 1103515245u + 12345u;
            return (seed >> 8) % range;
        };
        for (int segment = 0; segment < 60; segment++) {
            const int core = static_cast<int>(next(2));
            switch (next(5)) {
            case 0: za_voice_key(b, core == 0 ? 1ull : 1ull << ZA_VOICES_PER_CORE, 0); break;
            case 1: za_reverb_enable(b, core, next(3) != 0); break;
            case 2: {
                const int type = static_cast<int>(next(ZA_REVERB_TYPE_COUNT));
                ZaReverbParams params = {type, 0x6000, 0x7FFF, 1 + static_cast<int>(next(127)),
                                         1 + static_cast<int>(next(127))};
                za_reverb_set(b, core, &params);
                break;
            }
            default: break;
            }
            render(b, static_cast<int>(next(3 * second)), &out[shortcut]);
        }
        if (shortcut)
            settled = za_bank_reverb_settled_frames(b);
        za_bank_destroy(b);
    }
    if (std::getenv("ZA_TEST_VERBOSE"))
        printf("random sequence: %zu frames, %llu settled\n", out[0].size() / 2, static_cast<unsigned long long>(settled));
    ZTEST_CHECK(out[0] == out[1]);
    ZTEST_CHECK(settled > 0);
}

int main() {
    test_create_and_memory();
    test_decode();
    test_loop_flags();
    test_pitch();
    test_envelope();
    test_volumes();
    test_interpolation_table();
    test_key();
    test_address_callback();
    test_core_routing();
    test_pcm_streams();
    test_tick();
    test_noise_and_pitch_modulation();
    test_determinism();
    test_reverb();
    test_reverb_settled();
    test_lock();
    test_initial_mix_level();
    test_envelope_and_sweep_wait_preservation();
    ZTEST_END();
}
