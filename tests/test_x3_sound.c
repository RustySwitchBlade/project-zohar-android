/* The sound system of Episode III (games/x3/port/x3_sound*.c) on a voice bank of the test, rendered offline with
 * za_bank_render and no device.
 *
 * The test builds a DTPK bank in memory (formats/sound.md): one looping sample of 4-bit ADPCM, a tone for the
 * sequence cues, a key record for the tone cues, and a cue table with a tone cue (kind 9) and a sequence cue (kind 8)
 * whose event stream plays one note for 100 ms. It also builds a stereo ADX stream. It checks:
 *   - a bank larger than its slot's share is refused, a bank within it is registered
 *   - a tone cue sounds once its calls are drained, reports itself playing, and its key off releases it to silence
 *   - a sequence cue plays its note and ends by itself when its stream ends
 *   - the pause command holds the voices and the resume command gives them back
 *   - the effect return keeps the value written, cut to 16 bits as the original's registers do
 *   - an ADX stream started from memory with a size of 0 takes its size from its header, plays and ends, and its
 *     play time counts in hundredths of a second */
#include "x3_sound.h"
#include "zohar/za.h"
#include "zohar/zmem.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static int checks;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            printf("FAILED line %d: %s\n", __LINE__, #condition);                                                      \
        }                                                                                                              \
    } while (0)

#define CHECK_INT(actual, expected)                                                                                    \
    do {                                                                                                               \
        long long actual_value = (long long)(actual);                                                                  \
        long long expected_value = (long long)(expected);                                                              \
        checks++;                                                                                                      \
        if (actual_value != expected_value) {                                                                          \
            failures++;                                                                                                \
            printf("FAILED line %d: %s is %lld, expected %lld\n", __LINE__, #actual, actual_value, expected_value);    \
        }                                                                                                              \
    } while (0)

#define CHUNK_FRAMES 480
#define AUDIBLE 400
#define SILENT 4

#define BANK_SLOT 1
#define CHANNEL 1
#define KIND_SEQUENCE 8
#define KIND_TONE 9
#define GROUP_TONE 2
#define GROUP_SEQUENCE 3

/* The bank: the tables up to TABLE_SIZE, then the sample area. */
#define TABLE_SIZE 0x800
#define T0_AT 0xC0
#define T3_AT 0x100
#define T4_AT 0x280
#define T1_AT 0x340
#define T2_AT 0x400
#define T6_AT 0x500
#define T8_AT 0x580
#define SAMPLE_BLOCKS 32
#define VAGD_BYTES 0x10
#define SAMPLE_AREA (VAGD_BYTES + SAMPLE_BLOCKS * 16)
#define BANK_BYTES (TABLE_SIZE + SAMPLE_AREA)
/* The envelope of the tone and the key: the fastest attack, a full sustain level, held, a fast release. */
#define ENVELOPE1 0x000F
#define ENVELOPE2 0x1FC0

static ZaBank *bank;

static void put16(uint8_t *p, unsigned value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static void put16be(uint8_t *p, unsigned value) {
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static void put32be(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

/* Renders frames output frames and returns the largest absolute sample. */
static int render_peak(int frames) {
    static int16_t buffer[CHUNK_FRAMES * 2];
    int peak = 0;

    while (frames > 0) {
        int n = frames < CHUNK_FRAMES ? frames : CHUNK_FRAMES;
        int i;

        za_bank_render(bank, buffer, n);
        for (i = 0; i < n * 2; i++) {
            int v = abs(buffer[i]);

            if (v > peak)
                peak = v;
        }
        frames -= n;
    }
    return peak;
}

static int active_voices(void) {
    int count = 0;
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        ZaVoiceInfo info;

        za_voice_info(bank, voice, &info);
        if (info.active)
            count++;
    }
    return count;
}

/* ---- The bank ---- */

/* A square wave: 14 samples high, 14 low, filter 0. The first block starts the loop, the last ends it. */
static void square_block(uint8_t *block, int flags) {
    block[0] = 4;
    block[1] = (uint8_t)flags;
    memset(block + 2, 0x77, 7);
    memset(block + 9, 0x99, 7);
}

static void build_bank(uint8_t *b) {
    int i;

    memset(b, 0, BANK_BYTES);
    memcpy(b, "ps2_DTPK", 8);
    put32(b + 0x08, 0x4C02);
    put32(b + 0x0C, BANK_BYTES);
    put32(b + 0x10, TABLE_SIZE);
    put32(b + 0x18, SAMPLE_AREA);
    put32(b + 0x1C, TABLE_SIZE);
    memcpy(b + 0x60, "ps2_TBLD", 8);
    put32(b + 0x84, 0x1234);
    put32(b + 0x98 + 4 * 0, T0_AT);
    put32(b + 0x98 + 4 * 1, T1_AT);
    put32(b + 0x98 + 4 * 2, T2_AT);
    put32(b + 0x98 + 4 * 3, T3_AT);
    put32(b + 0x98 + 4 * 4, T4_AT);
    put32(b + 0x98 + 4 * 6, T6_AT);
    put32(b + 0x98 + 4 * 8, T8_AT);

    /* T0: two groups — group 0 has offset 0 (skipped), group 1 sets MIDI ch 15 (T4) mix = 0x0F. */
    put16(b + T0_AT + 0x00, 1);
    put16(b + T0_AT + 0x02, 0);
    put16(b + T0_AT + 0x04, 8);
    b[T0_AT + 0x08] = 0;
    b[T0_AT + 0x10 + 0x00] = 0x80;
    b[T0_AT + 0x10 + 0x01] = 15;
    b[T0_AT + 0x10 + 0x03] = 0;
    b[T0_AT + 0x10 + 0x09] = 0x0F;

    /* T3: two entries: tone cue (4 items: immediate, 50 ms VLQ delayed, detuned, stop-immune) and
     * sequence cue (6 items: normal note, bend=127 note, pitch >= 0x4000 note, out-of-range 0xC0,
     * 0x80A00012, 0x80A01900 pitch-bend reset on active voice). */
    b[T3_AT] = 1;
    put16(b + T3_AT + 4, 0x10);
    b[T3_AT + 6] = GROUP_TONE;
    b[T3_AT + 7] = KIND_TONE;
    put16(b + T3_AT + 8, 0x28);
    b[T3_AT + 10] = GROUP_SEQUENCE;
    b[T3_AT + 11] = KIND_SEQUENCE;
    put32(b + T3_AT + 0x10, 3);
    put32(b + T3_AT + 0x14, 0x48);
    put32(b + T3_AT + 0x18, 0x50);
    put32(b + T3_AT + 0x1C, 0x60);
    put32(b + T3_AT + 0x20, 0x68);
    put32(b + T3_AT + 0x28, 5);
    put32(b + T3_AT + 0x2C, 0x70);
    put32(b + T3_AT + 0x30, 0x90);
    put32(b + T3_AT + 0x34, 0xB0);
    put32(b + T3_AT + 0x38, 0xD0);
    put32(b + T3_AT + 0x3C, 0xF0);
    put32(b + T3_AT + 0x40, 0x110);
    {
        /* Tone item 0: key record 0 at full level, no wait (XX=0x80). */
        static const uint8_t tone[] = {0xC0, 0xDF, 0x00, 0x7F, 0x80, 0xFF};
        /* Tone item 1: key 0 at t=0, 50 ms VLQ wait (0x32), then key 1 at t=50 ms. */
        static const uint8_t tone_delay[] = {0xC0, 0xDF, 0x00, 0x7F, 0x00, 0x32, 0xDF, 0x01, 0x7F, 0x80, 0xFF};
        /* Tone item 2: key record 2 (random detune +/-200 cents) at full level. */
        static const uint8_t tone_detune[] = {0xC0, 0xDF, 0x02, 0x7F, 0x80, 0xFF};
        /* Tone item 3: key record 3 (stop_immune: priority_byte 0x80) at full level. */
        static const uint8_t tone_immune[] = {0xC0, 0xDF, 0x03, 0x7F, 0x80, 0xFF};
        /* Sequence item 0: program 0, note 60 vel 127 for 100 ms, note off, end. */
        static const uint8_t sequence[] = {0x40, 0x00, 0x01, 0x00, 0x08, 0x00, 0x00, 0x91, 0xC0, 0x00, 0x00,
                                           0x90, 0x3C, 0x7F, 0x64, 0x3C, 0x00, 0x00, 0xFF, 0x2F, 0x00};
        /* Sequence item 1: program 0, bend=127 (+24 semitones), note 48 vel 40 (exact +1200c = 0x2000). */
        static const uint8_t seq_bend[] = {0x40, 0x00, 0x01, 0x00, 0x08, 0x00, 0x00, 0x91, 0xC0, 0x80,
                                           0xE0, 0xFF, 0x90, 0x30, 0x28, 0x64, 0x30, 0x00, 0x00, 0xFF, 0x2F, 0x00};
        /* Sequence item 2: program 0, bend=127 (+24 semitones), note 60 (+2400c -> 0x4000 -> rejected). */
        static const uint8_t seq_over[] = {0x40, 0x00, 0x01, 0x00, 0x08, 0x00, 0x00, 0x91, 0xC0, 0x80,
                                           0xE0, 0xFF, 0x90, 0x3C, 0x7F, 0x64, 0x3C, 0x00, 0x00, 0xFF, 0x2F, 0x00};
        /* Sequence item 3: program 0, then out-of-range program 99 (ignored), then note 60 vel 127. */
        static const uint8_t seq_bad_prog[] = {0x40, 0x00, 0x01, 0x00, 0x08, 0x00, 0x00, 0x91, 0xC0, 0x80, 0xC0,
                                               0xE3, 0x90, 0x3C, 0x7F, 0x64, 0x3C, 0x00, 0x00, 0xFF, 0x2F, 0x00};
        /* Sequence item 4: 0x80A00012 (stop other sequence cues on slot) then note 60 for 100 ms. */
        static const uint8_t seq_stop_slot[] = {0x40, 0x00, 0x01, 0x00, 0x12, 0x00, 0xA0, 0x80,
                                                0x0C, 0x00, 0x00, 0x91, 0xC0, 0x80, 0x90, 0x3C,
                                                0x7F, 0x64, 0x3C, 0x00, 0x00, 0xFF, 0x2F, 0x00};
        /* Sequence item 5: stream A plays note 48 with bend=127 (0x2000) for 50 ms, then 0x80A01900
         * resets bend to 64 (must immediately drop active voice pitch to 0x0800), then stream B holds
         * for 50 ms before note off. */
        static const uint8_t seq_reset_bend[] = {
            0x40, 0x00, 0x01, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x19, 0xA0, 0x80, 0x20, 0x00, 0x00, 0x91,
            0xC0, 0x80, 0xE0, 0xFF, 0x90, 0x30, 0x7F, 0x32, 0xFF, 0x2F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0xB0, 0x07, 0x7F, 0x32, 0x90, 0x30, 0x00, 0x00, 0xFF, 0x2F, 0x00};

        memcpy(b + T3_AT + 0x48, tone, sizeof(tone));
        memcpy(b + T3_AT + 0x50, tone_delay, sizeof(tone_delay));
        memcpy(b + T3_AT + 0x60, tone_detune, sizeof(tone_detune));
        memcpy(b + T3_AT + 0x68, tone_immune, sizeof(tone_immune));
        memcpy(b + T3_AT + 0x70, sequence, sizeof(sequence));
        memcpy(b + T3_AT + 0x90, seq_bend, sizeof(seq_bend));
        memcpy(b + T3_AT + 0xB0, seq_over, sizeof(seq_over));
        memcpy(b + T3_AT + 0xD0, seq_bad_prog, sizeof(seq_bad_prog));
        memcpy(b + T3_AT + 0xF0, seq_stop_slot, sizeof(seq_stop_slot));
        memcpy(b + T3_AT + 0x110, seq_reset_bend, sizeof(seq_reset_bend));
    }

    /* T2: one 128-byte quadratic velocity curve (1..255, vel=40 -> 34, vel=127 -> 255). */
    put32(b + T2_AT, 0);
    for (i = 0; i < 128; i++) {
        int v = (i * i * 255) / (127 * 127);

        b[T2_AT + 4 + i] = (uint8_t)(v > 0 ? v : 1);
    }
    b[T2_AT + 4 + 40] = 34;

    /* T4: four key records:
     *   key 0: pan=0x80, mix=0x80 (T0 ch 15 -> 0x0F), vol=0xFF, voice-limit group 0 max 1
     *   key 1: pan=0x80, mix=0x03, vol=0xFF, no voice-limit group (for delayed layer check)
     *   key 2: pan=0x80, mix=0x03, vol=0xFF, detune=200 cents
     *   key 3: pan=0x80, mix=0x03, vol=0xFF, priority_byte=0x80 (stop_immune) */
    put16(b + T4_AT + 0x10, 3);
    b[T4_AT + 0x30 + 0x02] = 0;
    b[T4_AT + 0x30 + 0x07] = 0x80;
    b[T4_AT + 0x30 + 0x08] = 0x80;
    b[T4_AT + 0x30 + 0x09] = 0xFF;
    put16(b + T4_AT + 0x30 + 0x0C, 0);
    put16(b + T4_AT + 0x30 + 0x0E, ENVELOPE1);
    put16(b + T4_AT + 0x30 + 0x10, ENVELOPE2);
    b[T4_AT + 0x30 + 0x14] = 0x81;
    b[T4_AT + 0x30 + 0x15] = 0x00;
    b[T4_AT + 0x30 + 0x17] = 0x01;

    b[T4_AT + 0x50 + 0x02] = 0;
    b[T4_AT + 0x50 + 0x07] = 0x80;
    b[T4_AT + 0x50 + 0x08] = 0x03;
    b[T4_AT + 0x50 + 0x09] = 0xFF;
    put16(b + T4_AT + 0x50 + 0x0E, ENVELOPE1);
    put16(b + T4_AT + 0x50 + 0x10, ENVELOPE2);

    b[T4_AT + 0x70 + 0x02] = 0;
    b[T4_AT + 0x70 + 0x07] = 0x80;
    b[T4_AT + 0x70 + 0x08] = 0x03;
    b[T4_AT + 0x70 + 0x09] = 0xFF;
    put16(b + T4_AT + 0x70 + 0x0C, 200);
    put16(b + T4_AT + 0x70 + 0x0E, ENVELOPE1);
    put16(b + T4_AT + 0x70 + 0x10, ENVELOPE2);

    b[T4_AT + 0x90 + 0x02] = 0;
    b[T4_AT + 0x90 + 0x07] = 0x80;
    b[T4_AT + 0x90 + 0x08] = 0x03;
    b[T4_AT + 0x90 + 0x09] = 0xFF;
    put16(b + T4_AT + 0x90 + 0x0E, ENVELOPE1);
    put16(b + T4_AT + 0x90 + 0x10, ENVELOPE2);
    b[T4_AT + 0x90 + 0x16] = 0x80;

    /* T6: one reverb preset (Room on both cores for fast reverb test response). */
    put32(b + T6_AT + 0x00, 0);
    put32(b + T6_AT + 0x04, 8);
    put32(b + T6_AT + 0x08 + 0x00, 1);
    put32(b + T6_AT + 0x08 + 0x08, ZA_REVERB_ROOM);
    put32(b + T6_AT + 0x08 + 0x1C, ZA_REVERB_ROOM);

    /* T8: one looping sample right after the header of the sample area. */
    put32(b + T8_AT, 0);
    put32(b + T8_AT + 4, VAGD_BYTES);
    put16(b + T8_AT + 4 + 8, 4);
    put16(b + T8_AT + 4 + 10, 48000);
    put32(b + T8_AT + 4 + 12, SAMPLE_BLOCKS * 16);

    /* T1: one tone in use (bend +/-24, pan=0x80 MIDI, mix=0x80 T0, vol=0xFF). */
    put16(b + T1_AT + 2, 4);
    put16(b + T1_AT + 4, 0);
    put16(b + T1_AT + 6, 0x10);
    b[T1_AT + 4 + 0x10 + 0x29] = 24;
    b[T1_AT + 4 + 0x10 + 0x2A] = 24;
    b[T1_AT + 4 + 0x10 + 0x30] = 127;
    b[T1_AT + 4 + 0x10 + 0x32] = 0;
    b[T1_AT + 4 + 0x10 + 0x33] = 1;
    b[T1_AT + 4 + 0x10 + 0x37] = 0x80;
    b[T1_AT + 4 + 0x10 + 0x38] = 0x80;
    b[T1_AT + 4 + 0x10 + 0x39] = 0xFF;
    put16(b + T1_AT + 4 + 0x10 + 0x3E, ENVELOPE1);
    put16(b + T1_AT + 4 + 0x10 + 0x40, ENVELOPE2);

    memcpy(b + TABLE_SIZE, "ps2_VAGD", 8);
    put32(b + TABLE_SIZE + 8, 0x4C02);
    put32(b + TABLE_SIZE + 12, SAMPLE_AREA);
    for (i = 0; i < SAMPLE_BLOCKS; i++)
        square_block(b + TABLE_SIZE + VAGD_BYTES + 16 * i, i == 0 ? 0x06 : i == SAMPLE_BLOCKS - 1 ? 0x03 : 0x02);
}

/* The shares of the bank slots: slot BANK_SLOT gets room for the bank, or too little when small. */
static void set_shares(int small) {
    int32_t keys[X3_SND_BANK_SLOTS];
    int32_t values[X3_SND_BANK_SLOTS];

    memset(keys, 0, sizeof(keys));
    memset(values, 0, sizeof(values));
    keys[0] = 0x4000;
    values[0] = 0x10000;
    keys[BANK_SLOT] = small ? 0x100 : TABLE_SIZE;
    values[BANK_SLOT] = 0x1000;
    CHECK_INT(x3_sndf_pair_table(keys, values), 0);
}

static void start_cue(int kind, int group) {
    CHECK_INT(x3_sndf_channel_start(CHANNEL, BANK_SLOT, kind, group, 0), 0);
    CHECK_INT(x3_sndf_note_on(CHANNEL), 0);
    CHECK_INT(x3_sndf_volume(CHANNEL, 127), 0);
    CHECK_INT(x3_sndf_centre(CHANNEL), 0);
    x3_sndf_drain();
}

static void test_cues(void) {
    static uint8_t data[BANK_BYTES];
    int peak;

    build_bank(data);
    {
        /* A slot with a {0, 0} share is unallocated in the layout mode and stays idle when skipped. */
        int32_t keys[X3_SND_BANK_SLOTS];
        int32_t values[X3_SND_BANK_SLOTS];

        memset(keys, 0, sizeof(keys));
        memset(values, 0, sizeof(values));
        keys[0] = 0x4000;
        values[0] = 0x10000;
        CHECK_INT(x3_sndf_pair_table(keys, values), 0);
        CHECK(x3_sndf_bank_register(BANK_SLOT, data) < 0);
        CHECK_INT(x3_sndf_bank_status(BANK_SLOT), X3_SNDF_BANK_IDLE);
    }
    set_shares(1);
    CHECK(x3_sndf_bank_register(BANK_SLOT, data) < 0);
    CHECK_INT(x3_sndf_bank_status(BANK_SLOT), X3_SNDF_BANK_ERROR);
    set_shares(0);
    CHECK_INT(x3_sndf_bank_register(BANK_SLOT, data), 0);
    CHECK_INT(x3_sndf_bank_status(BANK_SLOT), X3_SNDF_BANK_DONE);

    /* A tone cue holds its looping sample until its key off. */
    start_cue(KIND_TONE, GROUP_TONE);
    peak = render_peak(4800);
    printf("tone cue: peak %d, %d voices\n", peak, active_voices());
    CHECK(peak > AUDIBLE);
    CHECK_INT(active_voices(), 1);
    CHECK_INT(x3_sndf_playing(CHANNEL), 1);
    CHECK(render_peak(24000) > AUDIBLE);

    /* Pause and resume. */
    x3_sndf_command(0, 0xA0000500, 0);
    x3_sndf_drain();
    render_peak(480);
    CHECK(render_peak(4800) <= SILENT);
    x3_sndf_command(CHANNEL, 0xA0000600, 0);
    x3_sndf_drain();
    CHECK(render_peak(4800) > AUDIBLE);

    CHECK_INT(x3_sndf_key_off(CHANNEL), 0);
    x3_sndf_drain();
    render_peak(48000);
    CHECK(render_peak(4800) <= SILENT);
    CHECK_INT(active_voices(), 0);
    CHECK_INT(x3_sndf_playing(CHANNEL), 0);

    /* A second channel in the same T4 voice-limit group (max 1) releases the first channel's loop. */
    start_cue(KIND_TONE, GROUP_TONE);
    CHECK(render_peak(4800) > AUDIBLE);
    CHECK_INT(x3_sndf_playing(CHANNEL), 1);
    CHECK_INT(x3_sndf_channel_start(CHANNEL + 1, BANK_SLOT, KIND_TONE, GROUP_TONE, 0), 0);
    CHECK_INT(x3_sndf_note_on(CHANNEL + 1), 0);
    CHECK_INT(x3_sndf_volume(CHANNEL + 1, 127), 0);
    CHECK_INT(x3_sndf_centre(CHANNEL + 1), 0);
    x3_sndf_drain();
    render_peak(48000);
    CHECK_INT(x3_sndf_playing(CHANNEL), 0);
    CHECK_INT(x3_sndf_playing(CHANNEL + 1), 1);
    CHECK_INT(x3_sndf_key_off(CHANNEL + 1), 0);
    x3_sndf_drain();
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    /* A sequence cue plays its note for 100 ms and ends by itself. */
    start_cue(KIND_SEQUENCE, GROUP_SEQUENCE);
    peak = render_peak(2400);
    printf("sequence cue: peak %d\n", peak);
    CHECK(peak > AUDIBLE);
    render_peak(48000);
    CHECK(render_peak(4800) <= SILENT);
    CHECK_INT(x3_sndf_playing(CHANNEL), 0);

    /* Positive pitch bend=127 adds +1 (exact +2400c with bend_up=24) and velocity uses T2 curve. */
    CHECK_INT(x3_sndf_channel_start(CHANNEL, BANK_SLOT, KIND_SEQUENCE, GROUP_SEQUENCE, 1), 0);
    CHECK_INT(x3_sndf_note_on(CHANNEL), 0);
    CHECK_INT(x3_sndf_volume(CHANNEL, 127), 0);
    CHECK_INT(x3_sndf_centre(CHANNEL), 0);
    x3_sndf_drain();
    render_peak(480);
    {
        ZaVoiceInfo info;

        za_voice_info(bank, 0, &info);
        CHECK(info.active);
        CHECK_INT(info.pitch, 0x2000);
        /* T2[40]=34 -> 34 * 64 = 2176 SPU2 fixed volume word (reported << 1 = 4352 in ZaVoiceInfo). */
        CHECK_INT(info.volume_left, 34 * 64 * 2);
        CHECK_INT(info.volume_right, 34 * 64 * 2);
    }
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    /* A note whose pitched cents reach >= +2400 (SPU2 pitch >= 0x4000) is rejected at Note On. */
    CHECK_INT(x3_sndf_channel_start(CHANNEL, BANK_SLOT, KIND_SEQUENCE, GROUP_SEQUENCE, 2), 0);
    CHECK_INT(x3_sndf_note_on(CHANNEL), 0);
    CHECK_INT(x3_sndf_volume(CHANNEL, 127), 0);
    CHECK_INT(x3_sndf_centre(CHANNEL), 0);
    x3_sndf_drain();
    CHECK(render_peak(4800) <= SILENT);
    CHECK_INT(active_voices(), 0);
    render_peak(48000);

    /* Out-of-range 0xC0 program change is ignored and keeps the previous valid program. */
    CHECK_INT(x3_sndf_channel_start(CHANNEL, BANK_SLOT, KIND_SEQUENCE, GROUP_SEQUENCE, 3), 0);
    CHECK_INT(x3_sndf_note_on(CHANNEL), 0);
    CHECK_INT(x3_sndf_volume(CHANNEL, 127), 0);
    CHECK_INT(x3_sndf_centre(CHANNEL), 0);
    x3_sndf_drain();
    CHECK(render_peak(2400) > AUDIBLE);
    CHECK_INT(active_voices(), 1);
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    /* Kind-9 tone cue VLQ delay: key 0 starts at t=0, key 1 starts after the 50 ms wait. */
    CHECK_INT(x3_sndf_channel_start(CHANNEL, BANK_SLOT, KIND_TONE, GROUP_TONE, 1), 0);
    CHECK_INT(x3_sndf_note_on(CHANNEL), 0);
    CHECK_INT(x3_sndf_volume(CHANNEL, 127), 0);
    CHECK_INT(x3_sndf_centre(CHANNEL), 0);
    x3_sndf_drain();
    render_peak(1200);
    CHECK_INT(active_voices(), 1);
    CHECK_INT(x3_sndf_playing(CHANNEL), 1);
    render_peak(2400);
    CHECK_INT(active_voices(), 2);
    CHECK_INT(x3_sndf_key_off(CHANNEL), 0);
    x3_sndf_drain();
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    /* Random detune (T4 +0x0C = 200 cents): pitches fall within +/-200 cents and vary across notes. */
    {
        uint16_t pitches[4];
        int p;
        int varied = 0;

        for (p = 0; p < 4; p++) {
            ZaVoiceInfo info;

            CHECK_INT(x3_sndf_channel_start(CHANNEL + p, BANK_SLOT, KIND_TONE, GROUP_TONE, 2), 0);
            CHECK_INT(x3_sndf_note_on(CHANNEL + p), 0);
            CHECK_INT(x3_sndf_volume(CHANNEL + p, 127), 0);
            CHECK_INT(x3_sndf_centre(CHANNEL + p), 0);
            x3_sndf_drain();
            render_peak(240);
            za_voice_info(bank, p, &info);
            CHECK(info.active);
            pitches[p] = info.pitch;
            CHECK(pitches[p] >= 3645 && pitches[p] <= 4602);
            if (p > 0 && pitches[p] != pitches[0])
                varied = 1;
        }
        CHECK(varied);
        for (p = 0; p < 4; p++)
            CHECK_INT(x3_sndf_key_off(CHANNEL + p), 0);
        x3_sndf_drain();
        render_peak(48000);
        CHECK_INT(active_voices(), 0);
    }

    /* x3_sndf_enable() forces per-channel reverb send OFF (state != 1) and ON (state == 1) both
     * at Note On and live on active voices. Core 0 is set wet-only (0x300) to isolate reverb. */
    x3_snd_core_mix(0, 0x300);
    x3_snd_effect_return_write(0, 0, 0x4000);
    x3_snd_effect_return_write(0, 1, 0x4000);
    CHECK_INT(x3_sndf_enable(CHANNEL, 0), 0);
    start_cue(KIND_TONE, GROUP_TONE);
    CHECK(render_peak(12000) <= SILENT);
    CHECK_INT(x3_sndf_enable(CHANNEL, 1), 0);
    x3_sndf_drain();
    CHECK(render_peak(12000) > AUDIBLE);
    CHECK_INT(x3_sndf_enable(CHANNEL, 0), 0);
    x3_sndf_drain();
    render_peak(192000);
    CHECK(render_peak(4800) <= SILENT);
    CHECK_INT(x3_sndf_key_off(CHANNEL), 0);
    x3_sndf_drain();
    x3_snd_core_mix(0, 0xC00);
    x3_snd_effect_return_write(0, 0, 0);
    x3_snd_effect_return_write(0, 1, 0);
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    /* Sequence 0x80A00012 stops other running sequence cues on the same bank slot and releases
     * their voices. */
    start_cue(KIND_SEQUENCE, GROUP_SEQUENCE);
    render_peak(480);
    CHECK_INT(x3_sndf_playing(CHANNEL), 1);
    CHECK_INT(x3_sndf_channel_start(CHANNEL + 1, BANK_SLOT, KIND_SEQUENCE, GROUP_SEQUENCE, 4), 0);
    CHECK_INT(x3_sndf_note_on(CHANNEL + 1), 0);
    CHECK_INT(x3_sndf_volume(CHANNEL + 1, 127), 0);
    CHECK_INT(x3_sndf_centre(CHANNEL + 1), 0);
    x3_sndf_drain();
    render_peak(1200);
    CHECK_INT(x3_sndf_playing(CHANNEL), 0);
    CHECK_INT(x3_sndf_playing(CHANNEL + 1), 1);
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    /* X3_SND_CALL_START releases and detaches old voices so new channel volume/playing calls do
     * not alter or count the previous cue's releasing tails. */
    start_cue(KIND_TONE, GROUP_TONE);
    render_peak(480);
    CHECK_INT(x3_sndf_playing(CHANNEL), 1);
    CHECK_INT(x3_sndf_channel_start(CHANNEL, BANK_SLOT, KIND_TONE, GROUP_TONE, 0), 0);
    CHECK_INT(x3_sndf_volume(CHANNEL, 0), 0);
    x3_sndf_drain();
    {
        ZaVoiceInfo info;

        za_voice_info(bank, 0, &info);
        CHECK(info.active);
        CHECK(info.volume_left > 0);
        CHECK_INT(x3_sndf_playing(CHANNEL), 0);
    }
    CHECK_INT(x3_sndf_volume(CHANNEL, 127), 0);
    x3_sndf_drain();
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    /* A paused stop_immune voice must be unfrozen (not left permanently frozen) on STOP_ALL and
     * STOP_SLOT. */
    {
        ZaVoiceInfo info;

        CHECK_INT(x3_sndf_channel_start(CHANNEL, BANK_SLOT, KIND_TONE, GROUP_TONE, 3), 0);
        CHECK_INT(x3_sndf_note_on(CHANNEL), 0);
        CHECK_INT(x3_sndf_volume(CHANNEL, 127), 0);
        CHECK_INT(x3_sndf_centre(CHANNEL), 0);
        x3_sndf_drain();
        CHECK(render_peak(2400) > AUDIBLE);
        CHECK_INT(active_voices(), 1);

        x3_sndf_command(0, 0xA0000500, 0); /* PAUSE */
        x3_sndf_drain();
        render_peak(480);
        CHECK(render_peak(2400) <= SILENT);
        za_voice_info(bank, 0, &info);
        CHECK(info.active);
        CHECK_INT(info.pitch, 0);
        CHECK_INT(info.volume_left, 0);

        x3_sndf_command(0, 0xA0000100, 0); /* STOP_ALL */
        x3_sndf_drain();
        za_voice_info(bank, 0, &info);
        CHECK(info.active);
        CHECK_INT(info.pitch, ZA_PITCH_UNITY);
        CHECK(info.volume_left > 0);
        CHECK(render_peak(2400) > AUDIBLE);

        x3_sndf_command(0, 0xA0000500, 0); /* PAUSE again */
        x3_sndf_drain();
        za_voice_info(bank, 0, &info);
        CHECK_INT(info.pitch, 0);
        CHECK_INT(info.volume_left, 0);

        x3_sndf_command(BANK_SLOT, 0xA0001100, 0); /* STOP_SLOT */
        x3_sndf_drain();
        za_voice_info(bank, 0, &info);
        CHECK(info.active);
        CHECK_INT(info.pitch, ZA_PITCH_UNITY);
        CHECK(info.volume_left > 0);
        CHECK(render_peak(2400) > AUDIBLE);

        CHECK_INT(x3_sndf_key_off(CHANNEL), 0);
        x3_sndf_drain();
        render_peak(48000);
        CHECK_INT(active_voices(), 0);
    }

    /* Sequence 0x80A01900 resets MIDI pitch bend to 64 and immediately updates active voices. */
    {
        ZaVoiceInfo info;

        CHECK_INT(x3_sndf_channel_start(CHANNEL, BANK_SLOT, KIND_SEQUENCE, GROUP_SEQUENCE, 5), 0);
        CHECK_INT(x3_sndf_note_on(CHANNEL), 0);
        CHECK_INT(x3_sndf_volume(CHANNEL, 127), 0);
        CHECK_INT(x3_sndf_centre(CHANNEL), 0);
        x3_sndf_drain();
        render_peak(480); /* 10 ms: note 48 with bend=127 -> +1200c -> 0x2000 */
        za_voice_info(bank, 0, &info);
        CHECK(info.active);
        CHECK_INT(info.pitch, 0x2000);

        render_peak(2400); /* +50 ms: crosses stream A end -> 0x80A01900 -> stream B */
        za_voice_info(bank, 0, &info);
        CHECK(info.active);
        CHECK_INT(info.pitch, 0x0800); /* note 48 unbent = -1200c = 0x0800 */

        render_peak(48000);
        CHECK_INT(active_voices(), 0);
    }

    /* x3_sndf_drain() drains the entire queue so a cue burst after >128 calls is not split across
     * frame boundaries. */
    {
        int q;

        for (q = 0; q < 130; q++)
            CHECK_INT(x3_sndf_volume(CHANNEL + 2, 127), 0);
        CHECK_INT(x3_sndf_channel_start(CHANNEL, BANK_SLOT, KIND_TONE, GROUP_TONE, 0), 0);
        CHECK_INT(x3_sndf_note_on(CHANNEL), 0);
        CHECK_INT(x3_sndf_volume(CHANNEL, 127), 0);
        CHECK_INT(x3_sndf_centre(CHANNEL), 0);
        x3_sndf_drain();
        CHECK(render_peak(2400) > AUDIBLE);
        CHECK_INT(x3_sndf_playing(CHANNEL), 1);
        CHECK_INT(x3_sndf_key_off(CHANNEL), 0);
        x3_sndf_drain();
        render_peak(48000);
        CHECK_INT(active_voices(), 0);
    }

    /* A cue the bank does not have plays nothing. */
    start_cue(KIND_TONE, 7);
    CHECK(render_peak(4800) <= SILENT);

    CHECK_INT(x3_sndf_bank_release(BANK_SLOT), 0);
}

static void test_effect_return(void) {
    x3_snd_effect_return_write(0, 0, 0x3000);
    CHECK_INT(x3_snd_effect_return_read(0, 0), 0x3000);
    /* A value wider than the 16-bit register reads back cut to 16 bits, as the register reads. */
    x3_snd_effect_return_write(1, 1, 0x180FE);
    CHECK_INT(x3_snd_effect_return_read(1, 1), 0x80FE);
}

/* ---- ADX ---- */

#define ADX_SAMPLES 9600
#define ADX_FRAMES ((ADX_SAMPLES + 31) / 32)
#define ADX_DATA 0x28

/* A stereo stream of loud frames without a loop: every nibble alternates between 7 and -8. */
static size_t build_adx(uint8_t *out) {
    size_t position = ADX_DATA;
    int frame;

    memset(out, 0, ADX_DATA);
    put16be(out + 0x00, 0x8000);
    put16be(out + 0x02, ADX_DATA - 4);
    out[0x04] = 3;
    out[0x05] = 18;
    out[0x06] = 4;
    out[0x07] = 2;
    put32be(out + 0x08, 48000);
    put32be(out + 0x0C, ADX_SAMPLES);
    put16be(out + 0x10, 500);
    out[0x12] = 4;
    memcpy(out + 0x22, "(c)CRI", 6);
    for (frame = 0; frame < ADX_FRAMES * 2; frame++) {
        put16be(out + position, 200);
        memset(out + position + 2, 0x78, 16);
        position += 18;
    }
    put16be(out + position, 0x8001);
    put16be(out + position + 2, 14);
    memset(out + position + 4, 0, 14);
    return position + 18;
}

/* Encodes one frame of one channel, closed loop: the scale covers the largest prediction error of
 * the frame, and each nibble is chosen against the history the decoder will have. */
static void adx_encode_frame(const int16_t *x, const int16_t coefficient[2], int16_t history[2], uint8_t *out) {
    int largest = 0;
    int last = history[0];
    int before = history[1];
    int scale;
    int i;

    for (i = 0; i < 32; i++) {
        int previous = i > 0 ? x[i - 1] : history[0];
        int previous2 = i > 1 ? x[i - 2] : i == 1 ? history[0] : history[1];
        int error = x[i] - ((coefficient[0] * previous + coefficient[1] * previous2) >> 12);

        if (abs(error) > largest)
            largest = abs(error);
    }
    scale = largest / 7 + 1;
    if (scale > 0x2000)
        scale = 0x2000;
    put16be(out, (unsigned)(scale - 1));
    memset(out + 2, 0, 16);
    for (i = 0; i < 32; i++) {
        int prediction = (coefficient[0] * last + coefficient[1] * before) >> 12;
        int error = x[i] - prediction;
        int nibble = error >= 0 ? (error + scale / 2) / scale : -((-error + scale / 2) / scale);
        int sample;

        if (nibble > 7)
            nibble = 7;
        if (nibble < -8)
            nibble = -8;
        sample = nibble * scale + prediction;
        if (sample > 32767)
            sample = 32767;
        if (sample < -32768)
            sample = -32768;
        out[2 + i / 2] |= (uint8_t)((i & 1) ? (nibble & 0x0F) : ((nibble & 0x0F) << 4));
        before = last;
        last = sample;
    }
    history[0] = (int16_t)last;
    history[1] = (int16_t)before;
}

static size_t build_adx_custom(uint8_t *out, int channels, uint32_t rate, int frames,
                               int16_t (*signal_fn)(int, int)) {
    int16_t coefficient[2];
    int16_t history[2][2] = {{0, 0}, {0, 0}};
    size_t position = ADX_DATA;
    int frame;

    memset(out, 0, ADX_DATA);
    put16be(out + 0x00, 0x8000);
    put16be(out + 0x02, ADX_DATA - 4);
    out[0x04] = 3;
    out[0x05] = 18;
    out[0x06] = 4;
    out[0x07] = (uint8_t)channels;
    put32be(out + 0x08, rate);
    put32be(out + 0x0C, (uint32_t)(frames * 32));
    put16be(out + 0x10, 500);
    out[0x12] = 4;
    memcpy(out + 0x22, "(c)CRI", 6);
    x3_adx_coefficients(500, rate, coefficient);
    for (frame = 0; frame < frames; frame++) {
        int ch;

        for (ch = 0; ch < channels; ch++) {
            int16_t x[32];
            int i;

            for (i = 0; i < 32; i++)
                x[i] = signal_fn(ch, frame * 32 + i);
            adx_encode_frame(x, coefficient, history[ch], out + position);
            position += 18;
        }
    }
    put16be(out + position, 0x8001);
    put16be(out + position + 2, 14);
    memset(out + position + 4, 0, 14);
    return position + 18;
}

static int16_t adx_sine_signal(int channel, int n) {
    (void)channel;
    return (int16_t)lrint(12000.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * n / 48000.0));
}

static int16_t adx_ramp_signal(int channel, int n) {
    (void)channel;
    return (int16_t)(1000 + n * 200);
}

static void test_adx(void) {
    static uint8_t adx[ADX_DATA + ADX_FRAMES * 36 + 18];
    static uint8_t mono_adx[ADX_DATA + 16 * 18 + 18];
    static uint8_t half_rate_adx[ADX_DATA + 4 * 36 + 18];
    static int16_t out_buf[480 * 2];
    X3SndStream *stream;
    ZaPcmStreamInfo pinfo;
    size_t mono_size;
    size_t half_size;
    int hundredths;
    int first_nz = -1;
    int i;

    /* CRI ADX standard type 3 stores (scale - 1) in the 13-bit scale field: raw 0 -> scale 1. */
    {
        uint8_t unit_frame[18];
        int16_t zero_coeff[2] = {0, 0};
        int16_t unit_history[2] = {0, 0};
        int16_t unit_out[32];

        memset(unit_frame, 0, sizeof(unit_frame));
        put16be(unit_frame, 0x0000); /* raw scale 0 -> effective scale 1 */
        unit_frame[2] = 0x79;        /* high nibble +7, low nibble -7 */
        CHECK_INT(x3_adx_decode_frame(unit_frame, 18, zero_coeff, unit_history, unit_out), 0);
        CHECK_INT(unit_out[0], 7);
        CHECK_INT(unit_out[1], -7);
        CHECK_INT(unit_out[2], 0);

        /* High bits 13..14 are masked; bit 15 is the end mark. */
        unit_history[0] = 0;
        unit_history[1] = 0;
        put16be(unit_frame, 0x6001); /* (0x6001 & 0x1FFF) + 1 == 2 */
        CHECK_INT(x3_adx_decode_frame(unit_frame, 18, zero_coeff, unit_history, unit_out), 0);
        CHECK_INT(unit_out[0], 14);
        CHECK_INT(unit_out[1], -14);

        put16be(unit_frame, 0x8001);
        CHECK_INT(x3_adx_decode_frame(unit_frame, 18, zero_coeff, unit_history, unit_out), 1);
    }

    CHECK_INT(build_adx(adx), sizeof(adx));
    stream = x3_snd_stream_create();
    CHECK(stream != NULL);
    if (stream == NULL)
        return;
    x3_snd_stream_set_volume(stream, 0);
    CHECK_INT(x3_snd_stream_start_memory(stream, adx, 0), 0);
    CHECK_INT(x3_snd_stream_status(stream), X3_SND_STREAM_PLAYING);
    CHECK(render_peak(4800) > AUDIBLE);
    hundredths = x3_snd_stream_time_hundredths(stream);
    printf("adx stream: %d hundredths after 4800 frames\n", hundredths);
    CHECK(hundredths >= 8 && hundredths <= 11);
    render_peak(9600);
    CHECK_INT(x3_snd_stream_status(stream), X3_SND_STREAM_PLAYEND);
    CHECK(render_peak(4800) <= SILENT);
    /* Bytes that are not ADX have no size to take; truncated header promotes to ERROR. */
    CHECK(x3_snd_stream_start_memory(stream, "not a stream at all", 0) < 0);
    CHECK(x3_snd_stream_start_memory(stream, adx, 10) < 0);
    CHECK_INT(x3_snd_stream_status(stream), X3_SND_STREAM_ERROR);
    CHECK_INT(x3_snd_stream_start_fed(stream), 0);
    CHECK_INT(x3_snd_stream_feed(stream, adx, 10), 0);
    CHECK_INT(x3_snd_stream_status(stream), X3_SND_STREAM_DECINFO);
    x3_snd_stream_feed_end(stream);
    CHECK_INT(x3_snd_stream_status(stream), X3_SND_STREAM_ERROR);

    /* Mono ADX stream gets CRI constant-power center pan (180 / 255). */
    mono_size = build_adx_custom(mono_adx, 1, 48000, 16, adx_sine_signal);
    CHECK_INT(x3_snd_stream_start_memory(stream, mono_adx, mono_size), 0);
    za_pcm_stream_info(bank, 0, &pinfo);
    CHECK_INT(pinfo.volume_left, (ZA_PCM_VOLUME_UNITY * 180) / 255);
    CHECK_INT(pinfo.volume_right, (ZA_PCM_VOLUME_UNITY * 180) / 255);
    x3_snd_stream_stop(stream);

    /* 24 kHz linear resampler 2-stage priming: output[1] must interpolate between x[0] and x[1],
     * NOT flat-hold x[0]. Also verifies stereo volume is restored after a mono stream. */
    half_size = build_adx_custom(half_rate_adx, 2, 24000, 4, adx_ramp_signal);
    CHECK_INT(x3_snd_stream_start_memory(stream, half_rate_adx, half_size), 0);
    za_pcm_stream_info(bank, 0, &pinfo);
    CHECK_INT(pinfo.volume_left, ZA_PCM_VOLUME_UNITY);
    CHECK_INT(pinfo.volume_right, ZA_PCM_VOLUME_UNITY);
    za_bank_render(bank, out_buf, 480);
    for (i = 0; i < 480; i++) {
        if (out_buf[i * 2] != 0) {
            first_nz = i;
            break;
        }
    }
    CHECK(first_nz >= 0 && first_nz + 3 < 480);
    if (first_nz >= 0 && first_nz + 3 < 480) {
        int s0 = out_buf[first_nz * 2];
        int s1 = out_buf[(first_nz + 1) * 2];
        int s2 = out_buf[(first_nz + 2) * 2];

        /* x[0] ~= 1000, x[1] ~= 1200, so s0 ~= 1000, s1 ~= 1100 (interpolated), s2 ~= 1200. */
        CHECK(s1 > s0 + 40);
        CHECK(s2 > s1 + 40);
    }

    x3_snd_stream_destroy(stream);
}

int main(void) {
    CHECK_INT(zmem_reserve((size_t)64 << 20), Z_OK);
    bank = za_bank_create(ZA_SOUND_MEMORY_SIZE, X3_SND_VOICES);
    CHECK(bank != NULL);
    if (bank == NULL)
        return 1;
    za_bank_set_interpolation(bank, ZA_INTERPOLATION_NONE);
    CHECK_INT(x3_snd_init_with_bank(bank), 0);
    CHECK(x3_snd_bank() == bank);
    CHECK_INT(x3_sndf_bank_register(BANK_SLOT, "ps2_DTPK"), X3_SNDF_ERROR_NOT_STARTED);
    x3_sndf_setup(0x35100, 0x1D9000);
    x3_sndf_start();

    test_cues();
    test_effect_return();
    test_adx();

    x3_snd_shutdown();
    CHECK(x3_snd_bank() == NULL);
    za_bank_destroy(bank);
    zmem_release();

    printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
