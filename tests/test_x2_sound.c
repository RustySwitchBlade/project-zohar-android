/* The sound system of Episode II (games/x2/port/x2_sound*.c) on a voice bank of the test, rendered
 * offline with za_bank_render and no device.
 *
 * The test builds its data in memory, from the layouts of documentation/formats/sound.md: a .vsf
 * with the placeholder sample, a looping sample and a one-shot sample of 4-bit ADPCM, a .prj with
 * an identity program and a program whose key has two layers and follows the note, a format 0
 * MIDI file with the loop marks of the songs, and a stereo ADX stream encoded here. It checks:
 *   - a note produces sound, its note off releases it to silence, a one-shot key ends by itself
 *   - the two layers of a key start two voices, and a key that follows the note is an octave
 *     higher twelve notes above its root
 *   - the unit volume scales a held note at once
 *   - a sequence advances, jumps back at its loop end mark, and without repeat ends
 *   - the ADX decoder reproduces the encoded signal, and the stream player plays it through the
 *     bank and reaches its end
 *   - a stream that is fed in pieces, as a movie player feeds the ADX stream of a movie, plays
 *     the same samples as the same stream started from memory, keeps its memory small, waits
 *     for bytes that are late and ends after the last one. */
#include "x2_sound.h"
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

#define BANK_SLOT 1
#define BANK_ADDRESS 0x5000
#define SE_UNIT 4
#define SE_CHANNEL 1
#define MUSIC_UNIT 0
#define MUSIC_PLAYER 1
#define SEQUENCE_ID 0x101
#define NOTE_LOOP 1
#define NOTE_ONE_SHOT 2
#define PROGRAM_LAYERED 1
#define CHUNK_FRAMES 480
#define AUDIBLE 400
#define SILENT 4

static ZaBank *bank;

/* ---- Writing little- and big-endian numbers ---- */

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

/* ---- Rendering ---- */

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

    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        ZaVoiceInfo info;

        za_voice_info(bank, voice, &info);
        if (info.active)
            count++;
    }
    return count;
}

static int active_voices_in_core(int core) {
    int count = 0;
    int first = core * ZA_VOICES_PER_CORE;
    int voice;

    for (voice = first; voice < first + ZA_VOICES_PER_CORE; voice++) {
        ZaVoiceInfo info;

        za_voice_info(bank, voice, &info);
        if (info.active)
            count++;
    }
    return count;
}

static int find_first_active_voice(void) {
    int voice;

    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        ZaVoiceInfo info;

        za_voice_info(bank, voice, &info);
        if (info.active)
            return voice;
    }
    return -1;
}

/* A MIDI message word in the game's layout. */
static uint32_t message(int status, int data1, int data2) {
    return ((uint32_t)status << 8) | ((uint32_t)data1 << 16) | ((uint32_t)data2 << 24);
}

/* ---- The sample bank ---- */

#define SQUARE_SHIFT 4 /* a nibble of 7 is 7 << 12 >> 4 = 1792 */
#define LOOP_DATA_BLOCKS 8
#define ONE_SHOT_DATA_BLOCKS 100

/* One block of a square wave: 14 samples high, 14 low, filter 0. */
static void square_block(uint8_t *block, int flags) {
    block[0] = SQUARE_SHIFT;
    block[1] = (uint8_t)flags;
    memset(block + 2, 0x77, 7);
    memset(block + 9, 0x99, 7);
}

/* ADPCM data of a sample, padded with zero blocks to a multiple of 64 bytes. Returns its size. */
static uint32_t build_sample_data(uint8_t *out, bool looping) {
    int blocks = 0;
    int i;

    memset(out, 0, 16); /* every real sample starts with a block of zeros */
    blocks++;
    if (looping) {
        for (i = 0; i < LOOP_DATA_BLOCKS; i++) {
            int flags = i == 0 ? 0x06 : i == LOOP_DATA_BLOCKS - 1 ? 0x03 : 0x02;

            square_block(out + blocks++ * 16, flags);
        }
    } else {
        static const uint8_t end_block[16] = {0x00, 0x07, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77,
                                              0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77};

        for (i = 0; i < ONE_SHOT_DATA_BLOCKS; i++)
            square_block(out + blocks++ * 16, i == ONE_SHOT_DATA_BLOCKS - 1 ? 0x01 : 0x00);
        memcpy(out + blocks++ * 16, end_block, 16);
    }
    while (blocks % 4 != 0)
        memset(out + blocks++ * 16, 0, 16);
    return (uint32_t)blocks * 16;
}

static void sample_record(uint8_t *record, unsigned rate, uint32_t size, const char *name) {
    memset(record, 0, 40);
    put16(record + 0x08, rate);
    put16(record + 0x0A, 60);
    put32(record + 0x0C, rate * 4096 / 48000);
    put32(record + 0x14, size);
    strncpy((char *)record + 0x18, name, 16);
}

/* Builds the .vsf: the placeholder, a looping sample and a one-shot sample. */
static size_t build_vsf(uint8_t *out) {
    uint8_t data[(ONE_SHOT_DATA_BLOCKS + 8) * 16];
    size_t position = 0x18;
    uint32_t total = 0;
    uint32_t size;
    int i;

    memcpy(out, "VSFp", 4);
    put32(out + 4, 0x10);
    put32(out + 8, 3);
    put32(out + 0x10, 0);
    put32(out + 0x14, 0x10000);

    /* The placeholder: 64 bytes that are not ADPCM. */
    sample_record(out + position, 48000, 64, "-- no sample --");
    position += 40;
    for (i = 0; i < 64; i++)
        out[position + i] = (uint8_t)(0x5A ^ i * 7);
    position += 64;
    total += 64;

    size = build_sample_data(data, true);
    sample_record(out + position, 48000, size, "loop.wav");
    memcpy(out + position + 40, data, size);
    position += 40 + size;
    total += size;

    size = build_sample_data(data, false);
    sample_record(out + position, 48000, size, "shot.wav");
    memcpy(out + position + 40, data, size);
    position += 40 + size;
    total += size;

    put32(out + 0x0C, total);
    return position;
}

/* ---- The project ---- */

static void layer(uint8_t *p, int sample, int pan, int fine_tune, int key_follow, int one_shot) {
    put16(p + 0x00, (unsigned)sample);
    put16(p + 0x02, 0x808F);
    put16(p + 0x04, 0xDFE6);
    p[0x06] = 127;
    p[0x07] = (uint8_t)pan;
    p[0x08] = 0;
    p[0x09] = (uint8_t)(int8_t)fine_tune;
    p[0x0A] = (uint8_t)key_follow;
    p[0x0B] = 0;
    p[0x0C] = (uint8_t)one_shot;
    p[0x0D] = 2;
}

#define PRJ_KEYS 4
#define PRJ_PROGRAMS 2

/* Builds the .prj: key 0 over the placeholder, key 1 the loop (ends at note off), key 2 the
 * one-shot, key 3 the loop on both layers, panned apart and following the note. Program 0 maps
 * notes 0 to 3 to the keys of the same number, program 1 maps every note to key 3. */
static size_t build_prj(uint8_t *out) {
    size_t keys = 0x30;
    size_t programs = keys + PRJ_KEYS * 0x30;
    size_t end = programs + 16 + PRJ_PROGRAMS * 0x180;
    int note;

    memset(out, 0, end);
    memcpy(out, "PRJp", 4);
    put32(out + 4, 0x18);
    put32(out + 8, PRJ_KEYS);
    put32(out + 0x0C, PRJ_PROGRAMS);
    strcpy((char *)out + 0x10, "test");
    memcpy(out + 0x20, "KEYp", 4);
    put32(out + 0x24, 8 + PRJ_KEYS * 0x30);
    put32(out + 0x28, PRJ_KEYS);
    put32(out + 0x2C, 0x30);

    layer(out + keys + 0 * 0x30, 0, 64, 0, 0, 0xFF);
    layer(out + keys + 0 * 0x30 + 0x10, 0, 64, 0, 0, 0xFF);
    layer(out + keys + 1 * 0x30, 1, 64, 0, 0, 0x00);
    layer(out + keys + 1 * 0x30 + 0x10, 0, 64, 0, 0, 0xFF);
    layer(out + keys + 2 * 0x30, 2, 64, 0, 0, 0xFF);
    layer(out + keys + 2 * 0x30 + 0x10, 0, 64, 0, 0, 0xFF);
    layer(out + keys + 3 * 0x30, 1, 0, 0, 0xFF, 0x00);
    layer(out + keys + 3 * 0x30 + 0x10, 1, 127, 0, 0xFF, 0x00);

    memcpy(out + programs, "PRGp", 4);
    put32(out + programs + 4, 8 + PRJ_PROGRAMS * 0x180);
    put32(out + programs + 8, PRJ_PROGRAMS);
    put32(out + programs + 12, 0x180);
    for (note = 0; note < 128; note++) {
        uint8_t *p0 = out + programs + 16;
        uint8_t *p1 = p0 + 0x180;

        p0[0x13] = 127;
        p1[0x13] = 127;
        put16(p0 + 0x40 + note * 2, note < PRJ_KEYS ? (unsigned)note : 0xFFFF);
        put16(p1 + 0x40 + note * 2, 3);
    }
    return end;
}

/* ---- The song ----
 * Format 0, 480 ticks per quarter note, 120 beats per minute: a tick is 50 output frames. The loop
 * marks stand at tick 0 and tick 480, so one turn of the loop is 24,000 frames. */
#define SONG_LOOP_FRAMES 24000

static size_t build_smf(uint8_t *out) {
    static const uint8_t track[] = {
        0x00, 0xFF, 0x51,          0x03,          0x07, 0xA1, 0x20, /* tempo 500,000 us */
        0x00, 0xB0, 0x00,          BANK_SLOT,                       /* bank select */
        0x00, 0xC0, 0x00,                                           /* program 0 */
        0x00, 0xB0, 0x63,          0x00,                            /* loop start mark */
        0x00, 0x90, NOTE_ONE_SHOT, 0x7F,                            /* note on */
        0x81, 0x70, 0x90,          NOTE_ONE_SHOT, 0x00,             /* 240 ticks later: its end */
        0x81, 0x70, 0xB0,          0x63,          0x01,             /* 240 ticks later: loop end mark */
        0x00, 0xFF, 0x2F,          0x00,                            /* end of track */
    };

    memcpy(out, "MThd", 4);
    put32be(out + 4, 6);
    put16be(out + 8, 0);
    put16be(out + 10, 1);
    put16be(out + 12, 480);
    memcpy(out + 14, "MTrk", 4);
    put32be(out + 18, sizeof(track));
    memcpy(out + 22, track, sizeof(track));
    return 22 + sizeof(track);
}

/* ---- ADX ---- */

#define ADX_SAMPLES 4800
#define ADX_FRAMES ((ADX_SAMPLES + 31) / 32)
#define ADX_DATA 0x28
#define ADX_AMPLITUDE 12000.0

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

static int16_t adx_signal(int channel, int n) {
    double frequency = channel == 0 ? 1000.0 : 500.0;

    return (int16_t)lrint(ADX_AMPLITUDE * sin(2.0 * 3.14159265358979323846 * frequency * n / 48000.0));
}

/* A stereo stream without a loop: a 1 kHz sine on the left, 500 Hz on the right. */
static size_t build_adx(uint8_t *out) {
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
    out[0x07] = 2;
    put32be(out + 0x08, 48000);
    put32be(out + 0x0C, ADX_SAMPLES);
    put16be(out + 0x10, 500);
    out[0x12] = 4;
    memcpy(out + 0x22, "(c)CRI", 6);
    x2_adx_coefficients(500, 48000, coefficient);
    for (frame = 0; frame < ADX_FRAMES; frame++) {
        int channel;

        for (channel = 0; channel < 2; channel++) {
            int16_t x[32];
            int i;

            for (i = 0; i < 32; i++) {
                int n = frame * 32 + i;

                x[i] = n < ADX_SAMPLES ? adx_signal(channel, n) : 0;
            }
            adx_encode_frame(x, coefficient, history[channel], out + position);
            position += 18;
        }
    }
    /* The end mark: 0x8001, a length of 14, 14 bytes of filler. */
    put16be(out + position, 0x8001);
    put16be(out + position + 2, 14);
    memset(out + position + 4, 0, 14);
    return position + 18;
}

/* ---- Tests ---- */

static void send_note(int unit, int channel, int program, int note) {
    CHECK_INT(x2_snd_midi_queue(unit, message(0xB0 | channel, 0, BANK_SLOT)), 0);
    CHECK_INT(x2_snd_midi_queue(unit, message(0xB0 | channel, 10, 64)), 0);
    CHECK_INT(x2_snd_midi_queue(unit, message(0xB0 | channel, 11, 127)), 0);
    CHECK_INT(x2_snd_midi_queue(unit, message(0xC0 | channel, program, 0)), 0);
    CHECK_INT(x2_snd_midi_queue(unit, message(0x90 | channel, note, 127)), 0);
    x2_snd_midi_flush();
}

static void test_notes(void) {
    int peak;
    int voice;
    int follow = 0;

    /* A looping key plays until its note off, then releases to silence. */
    send_note(SE_UNIT, SE_CHANNEL, 0, NOTE_LOOP);
    peak = render_peak(4800);
    printf("loop note: peak %d\n", peak);
    CHECK(peak > AUDIBLE);
    CHECK_INT(active_voices(), 1);
    /* A centred note gives each side 0.7071 of the full level (the quarter circle pan). */
    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        ZaVoiceInfo info;

        za_voice_info(bank, voice, &info);
        if (info.active) {
            /* the bank reports a volume word of 0x3FFF as 0x7FFE */
            CHECK(info.volume_left > 0x7FFF * 69 / 100 && info.volume_left < 0x7FFF * 73 / 100);
            CHECK(abs(info.volume_left - info.volume_right) <= 4);
        }
    }
    peak = render_peak(48000);
    CHECK(peak > AUDIBLE); /* still held: the loop goes on */
    x2_snd_midi(SE_UNIT, message(0x80 | SE_CHANNEL, NOTE_LOOP, 0));
    render_peak(48000);
    peak = render_peak(4800);
    CHECK(peak <= SILENT);
    CHECK_INT(active_voices(), 0);

    /* A one-shot key ends by itself, without a note off. */
    send_note(SE_UNIT, SE_CHANNEL, 0, NOTE_ONE_SHOT);
    peak = render_peak(1200);
    printf("one-shot note: peak %d\n", peak);
    CHECK(peak > AUDIBLE);
    render_peak(48000);
    CHECK(render_peak(4800) <= SILENT);
    CHECK_INT(active_voices(), 0);

    /* The note of the placeholder key and a note the program does not map play nothing. */
    send_note(SE_UNIT, SE_CHANNEL, 0, 0);
    send_note(SE_UNIT, SE_CHANNEL, 0, 100);
    CHECK(render_peak(4800) <= SILENT);
    CHECK_INT(active_voices(), 0);

    /* Two layers: two voices; following the note, note 72 is an octave above the root key 60. */
    send_note(SE_UNIT, SE_CHANNEL, PROGRAM_LAYERED, 72);
    CHECK(render_peak(4800) > AUDIBLE);
    CHECK_INT(active_voices(), 2);
    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        ZaVoiceInfo info;

        za_voice_info(bank, voice, &info);
        if (info.active && info.pitch == 2 * ZA_PITCH_UNITY)
            follow++;
    }
    CHECK_INT(follow, 2);
    x2_snd_midi(SE_UNIT, message(0x90 | SE_CHANNEL, 72, 0)); /* velocity 0 is a note off */
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    /* The unit volume scales a held note at once. */
    send_note(SE_UNIT, SE_CHANNEL, 0, NOTE_LOOP);
    CHECK(render_peak(4800) > AUDIBLE);
    x2_snd_set_unit_volume(SE_UNIT, 0);
    render_peak(480);
    CHECK(render_peak(4800) <= SILENT);
    x2_snd_set_unit_volume(SE_UNIT, 127);
    CHECK(render_peak(4800) > AUDIBLE);
    x2_snd_all_sound_off();
    render_peak(480);
    CHECK(render_peak(4800) <= SILENT);
    render_peak(48000);
    CHECK_INT(active_voices(), 0);
}

static void test_sequence(void) {
    uint8_t smf[256];
    size_t size = build_smf(smf);
    int turn;

    CHECK_INT(x2_snd_sequence_load(SEQUENCE_ID, smf, size), 0);
    CHECK_INT(x2_snd_sequence_play(MUSIC_UNIT, SEQUENCE_ID, MUSIC_PLAYER, 1), 0);
    /* Each turn of the loop starts the one-shot note again. */
    for (turn = 0; turn < 6; turn++) {
        int peak = render_peak(SONG_LOOP_FRAMES);

        CHECK(peak > AUDIBLE);
    }
    printf("sequence: %d loops in %d frames\n", x2_snd_sequence_loops(MUSIC_PLAYER), 6 * SONG_LOOP_FRAMES);
    CHECK(x2_snd_sequence_loops(MUSIC_PLAYER) >= 5);
    CHECK(x2_snd_sequence_loops(MUSIC_PLAYER) <= 6);
    CHECK(x2_snd_sequence_playing(MUSIC_PLAYER));

    /* A held player keeps its place and plays nothing. */
    x2_snd_sequence_pause(MUSIC_PLAYER, 1);
    render_peak(48000);
    turn = x2_snd_sequence_loops(MUSIC_PLAYER);
    CHECK(render_peak(SONG_LOOP_FRAMES * 2) <= SILENT);
    CHECK_INT(x2_snd_sequence_loops(MUSIC_PLAYER), turn);
    x2_snd_sequence_pause(MUSIC_PLAYER, 0);
    CHECK(render_peak(SONG_LOOP_FRAMES) > AUDIBLE);
    x2_snd_sequence_stop(MUSIC_UNIT, MUSIC_PLAYER);
    CHECK(!x2_snd_sequence_playing(MUSIC_PLAYER));

    /* Without repeat the marks are ignored and the song ends. */
    CHECK_INT(x2_snd_sequence_play(MUSIC_UNIT, SEQUENCE_ID, MUSIC_PLAYER, 0), 0);
    CHECK(render_peak(SONG_LOOP_FRAMES / 2) > AUDIBLE);
    render_peak(SONG_LOOP_FRAMES * 2);
    CHECK(!x2_snd_sequence_playing(MUSIC_PLAYER));
    CHECK_INT(x2_snd_sequence_loops(MUSIC_PLAYER), 0);
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    x2_snd_sequence_free(SEQUENCE_ID);
    CHECK(x2_snd_sequence_play(MUSIC_UNIT, SEQUENCE_ID, MUSIC_PLAYER, 1) < 0);
}

static void test_adx(void) {
    static uint8_t adx[ADX_DATA + ADX_FRAMES * 36 + 18];
    static int16_t decoded[2][ADX_FRAMES * 32];
    static int16_t output[(ADX_SAMPLES + 4800) * 2];
    size_t size = build_adx(adx);
    X2AdxInfo info;
    int16_t coefficient[2];
    int16_t history[2][2] = {{0, 0}, {0, 0}};
    X2SndStream *stream;
    int worst = 0;
    int frame;
    int i;
    int offset;
    int best_offset = -1;
    int best_error = 1 << 30;
    int state;

    CHECK_INT(sizeof(adx), size);
    CHECK_INT(x2_adx_parse(adx, size, &info), 0);
    CHECK_INT(info.channels, 2);
    CHECK_INT(info.rate, 48000);
    CHECK_INT(info.samples, ADX_SAMPLES);
    CHECK_INT(info.data_offset, ADX_DATA);
    CHECK_INT(info.has_loop, 0);
    x2_adx_coefficients(500, 48000, coefficient);
    CHECK_INT(info.coefficient[0], coefficient[0]);
    CHECK_INT(info.coefficient[1], coefficient[1]);
    printf("adx coefficients for 500 Hz at 48 kHz: %d %d\n", coefficient[0], coefficient[1]);

    /* The decoder against the signal that was encoded. */
    for (frame = 0; frame < ADX_FRAMES; frame++) {
        int channel;

        for (channel = 0; channel < 2; channel++)
            CHECK_INT(x2_adx_decode_frame(adx + ADX_DATA + frame * 36 + channel * 18, 18, info.coefficient,
                                          history[channel], decoded[channel] + frame * 32),
                      0);
    }
    {
        /* CRI ADX standard type 3 stores (scale - 1) in the 13-bit scale field: raw 0 -> scale 1. */
        uint8_t unit_frame[18];
        int16_t zero_coeff[2] = {0, 0};
        int16_t unit_history[2] = {0, 0};
        int16_t unit_out[32];

        memset(unit_frame, 0, sizeof(unit_frame));
        put16be(unit_frame, 0x0000); /* raw scale 0 -> effective scale 1 */
        unit_frame[2] = 0x79;        /* high nibble +7, low nibble -7 */
        CHECK_INT(x2_adx_decode_frame(unit_frame, 18, zero_coeff, unit_history, unit_out), 0);
        CHECK_INT(unit_out[0], 7);
        CHECK_INT(unit_out[1], -7);
        CHECK_INT(unit_out[2], 0);

        /* High bits 13..14 are masked; bit 15 is the end mark. */
        unit_history[0] = 0;
        unit_history[1] = 0;
        put16be(unit_frame, 0x6001); /* (0x6001 & 0x1FFF) + 1 == 2 */
        CHECK_INT(x2_adx_decode_frame(unit_frame, 18, zero_coeff, unit_history, unit_out), 0);
        CHECK_INT(unit_out[0], 14);
        CHECK_INT(unit_out[1], -14);
    }
    {
        /* After the last frame comes the end mark. */
        int16_t spare_history[2] = {history[0][0], history[0][1]};
        int16_t spare[32];

        CHECK_INT(x2_adx_decode_frame(adx + ADX_DATA + ADX_FRAMES * 36, 18, info.coefficient, spare_history, spare), 1);
    }
    for (i = 0; i < ADX_SAMPLES; i++) {
        int channel;

        for (channel = 0; channel < 2; channel++) {
            int error = abs(decoded[channel][i] - adx_signal(channel, i));

            if (error > worst)
                worst = error;
        }
    }
    printf("adx decoder: largest error %d of %d\n", worst, (int)ADX_AMPLITUDE);
    CHECK(worst < (int)(ADX_AMPLITUDE * 0.03));

    /* The stream player through the bank. */
    stream = x2_snd_stream_create();
    CHECK(stream != NULL);
    x2_snd_stream_set_volume(stream, 0);
    x2_snd_stream_set_loop(stream, 1);
    CHECK_INT(x2_snd_stream_start_memory(stream, adx, size), 0);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_PLAYING);
    for (i = 0; i < (int)(sizeof(output) / sizeof(output[0]) / 2); i += CHUNK_FRAMES)
        za_bank_render(bank, output + i * 2, CHUNK_FRAMES);
    /* The output starts at a tick boundary of the bank: find where it lines up with the decoded
     * stream. */
    for (offset = 0; offset < 2400; offset++) {
        int error = 0;

        for (i = 0; i < ADX_SAMPLES && error < best_error; i++) {
            int e = abs(output[(offset + i) * 2] - decoded[0][i]) + abs(output[(offset + i) * 2 + 1] - decoded[1][i]);

            if (e > error)
                error = e;
        }
        if (error < best_error) {
            best_error = error;
            best_offset = offset;
        }
    }
    printf("stream player: output lines up at frame %d, largest difference %d\n", best_offset, best_error);
    CHECK(best_offset >= 0);
    CHECK(best_error <= 8);
    render_peak(4800);
    state = x2_snd_stream_status(stream);
    CHECK_INT(state, X2_SND_STREAM_PLAYEND);
    CHECK_INT(x2_snd_stream_loop_count(stream), 0);
    CHECK(render_peak(4800) <= SILENT);

    /* A held player is ready but silent until released. */
    x2_snd_stream_pause(stream, 1);
    CHECK_INT(x2_snd_stream_start_memory(stream, adx, size), 0);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_PLAYING);
    CHECK(render_peak(2400) <= SILENT);
    x2_snd_stream_pause(stream, 0);
    CHECK(render_peak(2400) > AUDIBLE);
    x2_snd_stream_stop(stream);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_STOP);
    CHECK(render_peak(2400) <= SILENT);

    /* Data that is not ADX, and a truncated ADX header shorter than ADX_MIN_HEADER. */
    CHECK(x2_snd_stream_start_memory(stream, "not a stream at all", 20) < 0);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_ERROR);
    CHECK(x2_snd_stream_start_memory(stream, adx, 10) < 0);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_ERROR);
    x2_snd_stream_destroy(stream);
}

/* ---- A fed stream ---- */

#define FED_FRAMES 40000 /* ADX frames of each channel: 26.7 seconds */
#define FED_PIECE 1000
#define FED_AHEAD 9000

/* An ADX stream of noise-like frames, which cannot decode to silence. */
static size_t build_fed_adx(uint8_t *out) {
    uint32_t seed = 12345;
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
    put32be(out + 0x0C, (uint32_t)FED_FRAMES * 32);
    put16be(out + 0x10, 500);
    out[0x12] = 4;
    memcpy(out + 0x22, "(c)CRI", 6);
    for (frame = 0; frame < FED_FRAMES * 2; frame++) {
        int i;

        put16be(out + position, (unsigned)(40 + (frame * 7) % 120));
        for (i = 0; i < 16; i++) {
            seed = seed * 1664525u + 1013904223u;
            out[position + 2 + i] = (uint8_t)(seed >> 24);
        }
        position += 18;
    }
    put16be(out + position, 0x8001);
    put16be(out + position + 2, 14);
    memset(out + position + 4, 0, 14);
    return position + 18;
}

static void test_fed(void) {
    static uint8_t adx[ADX_DATA + FED_FRAMES * 36 + 18];
    static int16_t reference[(size_t)FED_FRAMES * 32 * 2 + 9600];
    static int16_t played[(size_t)FED_FRAMES * 32 * 2 + 9600];
    size_t size = build_fed_adx(adx);
    size_t fed = 0;
    size_t total_frames = 0;
    size_t first_difference = (size_t)-1;
    X2SndStream *stream = x2_snd_stream_create();
    int rounds = 0;
    size_t i;

    CHECK(stream != NULL);
    if (stream == NULL)
        return;
    x2_snd_stream_set_volume(stream, 0);

    /* The reference: the same bytes from memory. */
    CHECK_INT(x2_snd_stream_start_memory(stream, adx, size), 0);
    for (i = 0; i < sizeof(reference) / sizeof(reference[0]) / 2; i += CHUNK_FRAMES)
        za_bank_render(bank, reference + i * 2, CHUNK_FRAMES);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_PLAYEND);
    x2_snd_stream_stop(stream);

    /* A fed stream waits for its header, and a stream that was not started fed takes no bytes. */
    CHECK_INT(x2_snd_stream_feed(stream, adx, 100), Z_ERROR_INVALID_ARGUMENT);
    CHECK_INT(x2_snd_stream_start_fed(stream), 0);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_DECINFO);
    CHECK_INT(x2_snd_stream_feed(stream, adx, 20), 0);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_DECINFO);
    CHECK_INT(x2_snd_stream_feed(stream, adx + 20, ADX_DATA + 1000 - 20), 0);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_PREP);
    fed = ADX_DATA + 1000;
    /* Short of a preroll the player is not playing yet, with a preroll it is. */
    CHECK_INT(x2_snd_stream_feed(stream, adx + fed, FED_AHEAD), 0);
    fed += FED_AHEAD;
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_PLAYING);
    CHECK_INT(x2_snd_stream_fed_pending(stream), fed - ADX_DATA);

    /* Held, it plays nothing. Released, it plays what the memory stream played. */
    x2_snd_stream_pause(stream, 1);
    CHECK(render_peak(2400) <= SILENT);
    CHECK_INT(x2_snd_stream_fed_pending(stream), fed - ADX_DATA);
    x2_snd_stream_pause(stream, 0);
    while (x2_snd_stream_status(stream) != X2_SND_STREAM_PLAYEND && rounds < 4000) {
        /* Keep it fed ahead by FED_AHEAD bytes of the stream. */
        while (fed < size && x2_snd_stream_fed_pending(stream) < FED_AHEAD) {
            size_t piece = size - fed < FED_PIECE ? size - fed : FED_PIECE;

            CHECK_INT(x2_snd_stream_feed(stream, adx + fed, piece), 0);
            fed += piece;
        }
        if (fed == size)
            x2_snd_stream_feed_end(stream);
        if (total_frames + CHUNK_FRAMES > sizeof(played) / sizeof(played[0]) / 2)
            break;
        za_bank_render(bank, played + total_frames * 2, CHUNK_FRAMES);
        total_frames += CHUNK_FRAMES;
        rounds++;
        /* The first rounds ran from the held state: the output began after 2400 silent frames. */
    }
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_PLAYEND);
    CHECK_INT(fed, size);
    /* The reference began at frame 0 of its render and the fed stream after 2400 frames of
     * held output, which the held render above did not record: both start at their first frame. */
    for (i = 0; i < (size_t)FED_FRAMES * 32 * 2; i++) {
        if (played[i] != reference[i] && first_difference == (size_t)-1)
            first_difference = i;
    }
    printf("fed stream: %zu output frames, first difference at %lld\n", total_frames, (long long)first_difference);
    CHECK(first_difference == (size_t)-1);
    CHECK(total_frames >= (size_t)FED_FRAMES * 32);
    /* After the end, nothing more comes and nothing more is taken. */
    CHECK(render_peak(2400) <= SILENT);
    CHECK_INT(x2_snd_stream_feed(stream, adx, 10), Z_ERROR_INVALID_ARGUMENT);

    /* A stream that runs dry plays silence and goes on when bytes come. */
    CHECK_INT(x2_snd_stream_start_fed(stream), 0);
    CHECK_INT(x2_snd_stream_feed(stream, adx, ADX_DATA + 4096), 0);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_PLAYING);
    CHECK(render_peak(48000) > AUDIBLE); /* 4096 bytes are 3,640 samples, then the player waits */
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_PLAYING);
    CHECK(render_peak(4800) <= SILENT);
    CHECK_INT(x2_snd_stream_feed(stream, adx + ADX_DATA + 4096, 8192), 0);
    CHECK(render_peak(4800) > AUDIBLE);
    /* The end of the bytes ends the stream although its header promises more. */
    x2_snd_stream_feed_end(stream);
    render_peak(48000);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_PLAYEND);

    /* A truncated fed stream whose header never completes promotes to ERROR on feed_end. */
    CHECK_INT(x2_snd_stream_start_fed(stream), 0);
    CHECK_INT(x2_snd_stream_feed(stream, adx, 10), 0);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_DECINFO);
    x2_snd_stream_feed_end(stream);
    CHECK_INT(x2_snd_stream_status(stream), X2_SND_STREAM_ERROR);
    x2_snd_stream_destroy(stream);
}

/* ---- Additional driver tests (KORGIVAG / CRI_ADXI fidelity) ---- */

#define EXTRA_BANK_SLOT 4
#define EXTRA_KEYS 6
#define EXTRA_PROGRAMS 2

static void layer_full(uint8_t *p, int sample, int pan, int fine_tune, int key_follow, int group, int one_shot,
                       int mode) {
    put16(p + 0x00, (unsigned)sample);
    put16(p + 0x02, 0x808F);
    put16(p + 0x04, 0xDFE6);
    p[0x06] = 127;
    p[0x07] = (uint8_t)pan;
    p[0x08] = 0;
    p[0x09] = (uint8_t)(int8_t)fine_tune;
    p[0x0A] = (uint8_t)key_follow;
    p[0x0B] = (uint8_t)group;
    p[0x0C] = (uint8_t)one_shot;
    p[0x0D] = (uint8_t)mode;
}

/* Builds a .prj in EXTRA_BANK_SLOT:
 *   key 0: Core 0 (mode 2), looping, key_follow, group 0
 *   key 1: Core 1 (mode 1), looping, key_follow, group 0
 *   key 2: Core 0 (mode 2), looping, one_shot=0xFF, group 1 (choke group 1)
 *   key 3: Core 0 (mode 2), looping, one_shot=0, group 1 (chokes key 2)
 *   key 4: Core 0 (mode 2), two layers, looping, key_follow, group 0
 *   key 5: Core 0 (mode 2), looping, key_follow=0, group 0
 * Program 0: lfo_wave = 0x84 (parabolic/sine + key sync), maps notes 0..5 -> keys 0..5, 60..72 -> key 0.
 * Program 1: lfo_wave = 0x84, maps all notes -> key 1 (Core 1). */
static size_t build_extra_prj(uint8_t *out) {
    size_t keys = 0x30;
    size_t programs = keys + EXTRA_KEYS * 0x30;
    size_t end = programs + 16 + EXTRA_PROGRAMS * 0x180;
    int note;

    memset(out, 0, end);
    memcpy(out, "PRJp", 4);
    put32(out + 4, 0x18);
    put32(out + 8, EXTRA_KEYS);
    put32(out + 0x0C, EXTRA_PROGRAMS);
    strcpy((char *)out + 0x10, "extra");
    memcpy(out + 0x20, "KEYp", 4);
    put32(out + 0x24, 8 + EXTRA_KEYS * 0x30);
    put32(out + 0x28, EXTRA_KEYS);
    put32(out + 0x2C, 0x30);

    layer_full(out + keys + 0 * 0x30, 1, 64, 0, 0xFF, 0, 0x00, 2);
    layer_full(out + keys + 0 * 0x30 + 0x10, 0, 64, 0, 0, 0, 0xFF, 2);
    layer_full(out + keys + 1 * 0x30, 1, 64, 0, 0xFF, 0, 0x00, 1);
    layer_full(out + keys + 1 * 0x30 + 0x10, 0, 64, 0, 0, 0, 0xFF, 1);
    layer_full(out + keys + 2 * 0x30, 1, 64, 0, 0x00, 1, 0xFF, 2);
    layer_full(out + keys + 2 * 0x30 + 0x10, 0, 64, 0, 0, 0, 0xFF, 2);
    layer_full(out + keys + 3 * 0x30, 1, 64, 0, 0x00, 1, 0x00, 2);
    layer_full(out + keys + 3 * 0x30 + 0x10, 0, 64, 0, 0, 0, 0xFF, 2);
    layer_full(out + keys + 4 * 0x30, 1, 0, 0, 0xFF, 0, 0x00, 2);
    layer_full(out + keys + 4 * 0x30 + 0x10, 1, 127, 0, 0xFF, 0, 0x00, 2);
    layer_full(out + keys + 5 * 0x30, 1, 64, 0, 0x00, 0, 0x00, 2);
    layer_full(out + keys + 5 * 0x30 + 0x10, 0, 64, 0, 0, 0, 0xFF, 2);

    memcpy(out + programs, "PRGp", 4);
    put32(out + programs + 4, 8 + EXTRA_PROGRAMS * 0x180);
    put32(out + programs + 8, EXTRA_PROGRAMS);
    put32(out + programs + 12, 0x180);
    for (note = 0; note < 128; note++) {
        uint8_t *p0 = out + programs + 16;
        uint8_t *p1 = p0 + 0x180;
        unsigned k0 = note < EXTRA_KEYS ? (unsigned)note : (note >= 60 && note <= 72) ? 0u : 0xFFFFu;

        p0[0x13] = 127;
        p0[0x18] = 0x84; /* parabolic/sine + key sync */
        p1[0x13] = 127;
        p1[0x18] = 0x84;
        put16(p0 + 0x40 + note * 2, k0);
        put16(p1 + 0x40 + note * 2, 1);
    }
    return end;
}

static void reset_channel_for_extra(int unit, int channel, int program) {
    x2_snd_channel_reset(unit, channel);
    x2_snd_midi(unit, message(0xB0 | channel, 0, EXTRA_BANK_SLOT));
    x2_snd_midi(unit, message(0xC0 | channel, program, 0));
}

static void test_reverb_unified_and_core_split(void) {
    int peak;

    /* Simulate x2_seBgmPlay: sets FX 1 volume to 0, then the song sends NRPN 2/16 (Hall) and 3/16 (127).
     * Because both write the same unified volume register, reverb MUST be audible on Core 1. */
    x2_snd_set_effect_type(0, ZA_REVERB_OFF);
    x2_snd_set_effect_volume(0, 0);
    x2_snd_set_effect_type(1, ZA_REVERB_OFF);
    x2_snd_set_effect_volume(1, 0);

    reset_channel_for_extra(MUSIC_UNIT, 0, 1); /* program 1 -> key 1 (Core 1) */
    x2_snd_midi(MUSIC_UNIT, message(0xB0, 99, 2));
    x2_snd_midi(MUSIC_UNIT, message(0xB0, 98, 16));
    x2_snd_midi(MUSIC_UNIT, message(0xB0, 6, ZA_REVERB_STUDIO_A));
    x2_snd_midi(MUSIC_UNIT, message(0xB0, 99, 3));
    x2_snd_midi(MUSIC_UNIT, message(0xB0, 98, 16));
    x2_snd_midi(MUSIC_UNIT, message(0xB0, 6, 127));
    x2_snd_midi(MUSIC_UNIT, message(0xB0, 91, 127)); /* reverb send on */
    x2_snd_midi(MUSIC_UNIT, message(0x90, 60, 127));
    CHECK(render_peak(12000) > AUDIBLE);
    CHECK_INT(active_voices_in_core(1), 1);
    CHECK_INT(active_voices_in_core(0), 0);

    /* Silence dry voice; Core 1 reverb tail must remain audible. */
    x2_snd_all_sound_off();
    render_peak(480);
    peak = render_peak(12000);
    printf("reverb tail on Core 1 after NRPN 3/16: peak %d\n", peak);
    CHECK(peak > 50);

    /* Setting FX 1 volume to 0 mutes the reverb return immediately. */
    x2_snd_set_effect_volume(1, 0);
    render_peak(480);
    CHECK(render_peak(2400) <= SILENT);

    /* FX 1 applies ONLY to Core 1, NOT Core 0: clear Core 1 reverb, re-enable FX 1, play on Core 0. */
    x2_snd_set_effect_type(1, ZA_REVERB_OFF);
    x2_snd_set_effect_type(1, ZA_REVERB_STUDIO_A);
    x2_snd_set_effect_volume(1, 127);
    reset_channel_for_extra(SE_UNIT, 0, 0); /* program 0, note 60 -> key 0 (Core 0) */
    x2_snd_midi(SE_UNIT, message(0xB0, 91, 127));
    x2_snd_midi(SE_UNIT, message(0x90, 60, 127));
    CHECK(render_peak(12000) > AUDIBLE);
    CHECK_INT(active_voices_in_core(0), 1);
    CHECK_INT(active_voices_in_core(1), 0);
    x2_snd_all_sound_off();
    render_peak(480);
    CHECK(render_peak(12000) <= SILENT);

    x2_snd_set_effect_type(1, ZA_REVERB_OFF);
    x2_snd_set_effect_volume(1, 0);
    render_peak(4800);
    CHECK_INT(active_voices(), 0);
}

static void test_pitch_bend_vibrato_tune_porta(void) {
    ZaVoiceInfo info;
    int voice;
    int step;
    int min_pitch = 0x7FFF;
    int max_pitch = 0;
    int frozen_pitch;

    /* RPN 0/0 clamped to 24 semitones: half bend up (+0.5 * 24 = +12 semitones = 2x pitch). */
    reset_channel_for_extra(SE_UNIT, 0, 0);
    x2_snd_midi(SE_UNIT, message(0xB0, 101, 0));
    x2_snd_midi(SE_UNIT, message(0xB0, 100, 0));
    x2_snd_midi(SE_UNIT, message(0xB0, 6, 127));  /* unclamped would saturate to 0x3FFF */
    x2_snd_midi(SE_UNIT, message(0xE0, 0, 0x60)); /* 0x3000 = +0.5 full bend */
    x2_snd_midi(SE_UNIT, message(0x90, 60, 127));
    voice = find_first_active_voice();
    CHECK(voice >= 0);
    za_voice_info(bank, voice, &info);
    CHECK_INT(info.pitch, 2 * ZA_PITCH_UNITY);
    x2_snd_all_sound_off();
    render_peak(4800);

    /* Vibrato: CC 27 = 0 freezes LFO; CC 27 = 63 + CC 1 = 127 reaches ~±2 semitones. */
    reset_channel_for_extra(SE_UNIT, 0, 0);
    x2_snd_midi(SE_UNIT, message(0xB0, 27, 0));   /* freeze LFO */
    x2_snd_midi(SE_UNIT, message(0xB0, 1, 127));  /* full modulation */
    x2_snd_midi(SE_UNIT, message(0x90, 60, 127)); /* key-sync phase = 0 -> wave = 0 */
    voice = find_first_active_voice();
    CHECK(voice >= 0);
    za_voice_info(bank, voice, &info);
    CHECK_INT(info.pitch, ZA_PITCH_UNITY);
    render_peak(12000); /* 250 ms: must stay frozen */
    za_voice_info(bank, voice, &info);
    CHECK_INT(info.pitch, ZA_PITCH_UNITY);

    /* Unfreeze LFO at default frequency 63 (~5.05 Hz) and check ±2 semitone excursion. */
    x2_snd_midi(SE_UNIT, message(0xB0, 27, 63));
    for (step = 0; step < 50; step++) {
        render_peak(240); /* 5 ms */
        za_voice_info(bank, voice, &info);
        if ((int)info.pitch < min_pitch)
            min_pitch = info.pitch;
        if ((int)info.pitch > max_pitch)
            max_pitch = info.pitch;
    }
    printf("vibrato CC1=127 CC27=63: pitch range %d..%d\n", min_pitch, max_pitch);
    CHECK(max_pitch > 4500 && max_pitch < 4650);
    CHECK(min_pitch < 3750 && min_pitch > 3600);

    /* Freezing mid-cycle holds the current pitch steady. */
    x2_snd_midi(SE_UNIT, message(0xB0, 27, 0));
    za_voice_info(bank, voice, &info);
    frozen_pitch = info.pitch;
    render_peak(4800);
    za_voice_info(bank, voice, &info);
    CHECK_INT(info.pitch, frozen_pitch);
    x2_snd_all_sound_off();
    render_peak(4800);

    /* Fine tune (CC 19 and RPN 0/1) in 1/64-semitone units. */
    reset_channel_for_extra(SE_UNIT, 0, 0);
    x2_snd_midi(SE_UNIT, message(0x90, 60, 127));
    voice = find_first_active_voice();
    CHECK(voice >= 0);
    x2_snd_midi(SE_UNIT, message(0xB0, 19, 96)); /* +32/64 = +0.5 semitone (~4216) */
    za_voice_info(bank, voice, &info);
    CHECK(abs((int)info.pitch - 4216) <= 2);
    x2_snd_midi(SE_UNIT, message(0xB0, 101, 0));
    x2_snd_midi(SE_UNIT, message(0xB0, 100, 1));
    x2_snd_midi(SE_UNIT, message(0xB0, 6, 32)); /* -32/64 = -0.5 semitone (~3979) */
    za_voice_info(bank, voice, &info);
    CHECK(abs((int)info.pitch - 3979) <= 2);
    x2_snd_all_sound_off();
    render_peak(4800);

    /* Portamento (CC 5 > 0) glides smoothly from previous note to new note. */
    reset_channel_for_extra(SE_UNIT, 0, 0);
    x2_snd_midi(SE_UNIT, message(0xB0, 5, 32));
    x2_snd_midi(SE_UNIT, message(0x90, 60, 127));
    x2_snd_midi(SE_UNIT, message(0x80, 60, 0));
    render_peak(48000);
    CHECK_INT(active_voices(), 0);
    x2_snd_midi(SE_UNIT, message(0x90, 72, 127));
    voice = find_first_active_voice();
    CHECK(voice >= 0);
    za_voice_info(bank, voice, &info);
    CHECK_INT(info.pitch, ZA_PITCH_UNITY); /* starts at previous note 60 */
    render_peak(4800);                     /* 100 ms: mid-glide */
    za_voice_info(bank, voice, &info);
    CHECK(info.pitch > ZA_PITCH_UNITY && info.pitch < 2 * ZA_PITCH_UNITY);
    render_peak(24000); /* 500 ms: glide complete */
    za_voice_info(bank, voice, &info);
    CHECK_INT(info.pitch, 2 * ZA_PITCH_UNITY);
    x2_snd_all_sound_off();
    render_peak(4800);
    CHECK_INT(active_voices(), 0);
}

static void test_choke_and_polyphony(void) {
    /* Same-note polyphony on music unit when group == 0: two strikes produce two voices, each note_off releases one. */
    reset_channel_for_extra(MUSIC_UNIT, 0, 0);
    x2_snd_midi(MUSIC_UNIT, message(0x90, 60, 127));
    x2_snd_midi(MUSIC_UNIT, message(0x90, 60, 127));
    render_peak(480);
    CHECK_INT(active_voices(), 2);
    x2_snd_midi(MUSIC_UNIT, message(0x80, 60, 0));
    render_peak(48000);
    CHECK_INT(active_voices(), 1);
    x2_snd_midi(MUSIC_UNIT, message(0x80, 60, 0));
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    /* Two-layer same-note polyphony: first note_off releases only the first stereo pair. */
    x2_snd_midi(MUSIC_UNIT, message(0x90, 4, 127)); /* key 4 = 2 layers */
    x2_snd_midi(MUSIC_UNIT, message(0x90, 4, 127));
    render_peak(480);
    CHECK_INT(active_voices(), 4);
    x2_snd_midi(MUSIC_UNIT, message(0x80, 4, 0));
    render_peak(48000);
    CHECK_INT(active_voices(), 2);
    x2_snd_midi(MUSIC_UNIT, message(0x80, 4, 0));
    render_peak(48000);
    CHECK_INT(active_voices(), 0);

    /* Exclusive choke group (KEYp +0x0B = 1): note 3 chokes one-shot note 2 on the same channel. */
    x2_snd_midi(MUSIC_UNIT, message(0x90, 2, 127)); /* key 2: group 1, one-shot looping */
    x2_snd_midi(MUSIC_UNIT, message(0x80, 2, 0));   /* one-shot ignores note_off */
    render_peak(4800);
    CHECK_INT(active_voices(), 1);
    x2_snd_midi(MUSIC_UNIT, message(0x90, 3, 127)); /* key 3: group 1 -> chokes note 2 */
    x2_snd_midi(MUSIC_UNIT, message(0x80, 3, 0));
    render_peak(48000);
    CHECK_INT(active_voices(), 0);
}

static void test_effect_restart_and_one_shot_loop(void) {
    static const struct {
        int note, voices;
    } looping_keys[] = {{60, 1}, {4, 2}}; /* 1-layer and 2-layer looping SE */
    size_t i;
    int strike;

    /* Repeated strikes of a looping SE replace the previous instance so one stop clears it. */
    reset_channel_for_extra(SE_UNIT, 0, 0);
    for (i = 0; i < sizeof(looping_keys) / sizeof(looping_keys[0]); i++) {
        for (strike = 0; strike < 4; strike++) {
            x2_snd_midi(SE_UNIT, message(0x90, looping_keys[i].note, 127));
            render_peak(4800);
            CHECK_INT(active_voices(), looping_keys[i].voices);
        }
        x2_snd_midi(SE_UNIT, message(0x80, looping_keys[i].note, 0));
        render_peak(48000);
        CHECK_INT(active_voices(), 0);
    }

    /* A one-shot SE over a looping ADPCM sample (like CF_KUK11[5] in the fishing minigame)
     * stops automatically after one playback pass (ENDX) even without note_off, and rapid
     * re-triggers never stack. */
    reset_channel_for_extra(SE_UNIT, 0, 0);
    x2_snd_midi(SE_UNIT, message(0x90, 2, 127)); /* key 2: looping, one_shot=0xFF */
    render_peak(96);                             /* 2 ms: before first ENDX (5.25 ms) */
    CHECK_INT(active_voices(), 1);
    x2_snd_midi(SE_UNIT, message(0x90, 2, 127)); /* rapid re-trigger replaces active voice */
    render_peak(4800);                           /* past ENDX + release decay */
    CHECK_INT(active_voices(), 0);

    /* Stopping a looping one-shot SE before ENDX (like CF_KUK[10] window wiping via
     * x2_seVoiceStop: CC_EXPRESSION=0 + note_off) releases it immediately so a later start
     * does not unmute or stack a previous instance. */
    reset_channel_for_extra(SE_UNIT, 0, 0);
    x2_snd_midi(SE_UNIT, message(0x90, 2, 127));
    render_peak(96);
    CHECK_INT(active_voices(), 1);
    x2_snd_midi(SE_UNIT, message(0xB0, 11, 0));
    x2_snd_midi(SE_UNIT, message(0x80, 2, 0));
    render_peak(4800);
    CHECK_INT(active_voices(), 0);

    /* Non-looping one-shot effects still overlap polyphonically and ignore note_off. */
    send_note(SE_UNIT, SE_CHANNEL, 0, NOTE_ONE_SHOT);
    render_peak(480);
    send_note(SE_UNIT, SE_CHANNEL, 0, NOTE_ONE_SHOT);
    x2_snd_midi(SE_UNIT, message(0x80 | SE_CHANNEL, NOTE_ONE_SHOT, 0));
    render_peak(480);
    CHECK_INT(active_voices(), 2);
    render_peak(48000);
    CHECK_INT(active_voices(), 0);
}

static void test_cores_and_priority(void) {
    int i;
    int found_high_pitch;

    /* Core 0 (voices 0..23) vs Core 1 (voices 24..47) routing by (layer->mode & 1). */
    reset_channel_for_extra(MUSIC_UNIT, 0, 0); /* key 0 -> Core 0 */
    reset_channel_for_extra(MUSIC_UNIT, 1, 1); /* key 1 -> Core 1 */
    x2_snd_midi(MUSIC_UNIT, message(0x90 | 0, 60, 127));
    CHECK_INT(active_voices_in_core(0), 1);
    CHECK_INT(active_voices_in_core(1), 0);
    x2_snd_midi(MUSIC_UNIT, message(0x90 | 1, 60, 127));
    CHECK_INT(active_voices_in_core(0), 1);
    CHECK_INT(active_voices_in_core(1), 1);
    x2_snd_all_sound_off();
    render_peak(4800);
    CHECK_INT(active_voices(), 0);

    /* Priority polarity: 0 = highest, 127 = lowest. Fill Core 0 with 23 prio-0 voices and 1 prio-127
     * voice (at note 72 = 2x pitch). A prio-64 note must steal the prio-127 voice. */
    reset_channel_for_extra(MUSIC_UNIT, 0, 0);
    reset_channel_for_extra(MUSIC_UNIT, 1, 0);
    reset_channel_for_extra(MUSIC_UNIT, 2, 0);
    x2_snd_set_channel_priority(MUSIC_UNIT, 0, 0);
    x2_snd_set_channel_priority(MUSIC_UNIT, 1, 127);
    x2_snd_set_channel_priority(MUSIC_UNIT, 2, 64);
    for (i = 0; i < 23; i++)
        x2_snd_midi(MUSIC_UNIT, message(0x90 | 0, 60, 127));
    x2_snd_midi(MUSIC_UNIT, message(0x90 | 1, 72, 127)); /* unique pitch 2 * ZA_PITCH_UNITY */
    CHECK_INT(active_voices_in_core(0), 24);
    CHECK_INT(active_voices_in_core(1), 0);

    x2_snd_midi(MUSIC_UNIT, message(0x90 | 2, 60, 127)); /* steals prio-127 voice */
    CHECK_INT(active_voices_in_core(0), 24);
    found_high_pitch = 0;
    for (i = 0; i < ZA_VOICES_PER_CORE; i++) {
        ZaVoiceInfo info;

        za_voice_info(bank, i, &info);
        if (info.active && info.pitch == 2 * ZA_PITCH_UNITY)
            found_high_pitch++;
    }
    CHECK_INT(found_high_pitch, 0);

    /* Always steal even when every voice in the core has higher priority (0) than the new note (127). */
    x2_snd_all_sound_off();
    render_peak(4800);
    for (i = 0; i < ZA_VOICES_PER_CORE; i++)
        x2_snd_midi(MUSIC_UNIT, message(0x90 | 0, 60, 127));
    CHECK_INT(active_voices_in_core(0), 24);
    x2_snd_midi(MUSIC_UNIT, message(0x90 | 1, 72, 127)); /* prio 127 still steals oldest prio-0 voice */
    found_high_pitch = 0;
    for (i = 0; i < ZA_VOICES_PER_CORE; i++) {
        ZaVoiceInfo info;

        za_voice_info(bank, i, &info);
        if (info.active && info.pitch == 2 * ZA_PITCH_UNITY)
            found_high_pitch++;
    }
    CHECK_INT(found_high_pitch, 1);

    x2_snd_set_channel_priority(MUSIC_UNIT, 0, 0);
    x2_snd_set_channel_priority(MUSIC_UNIT, 1, 0);
    x2_snd_set_channel_priority(MUSIC_UNIT, 2, 0);
    x2_snd_all_sound_off();
    render_peak(4800);
    CHECK_INT(active_voices(), 0);
}

static void test_sequence_loop_sustain_and_fast_stop(void) {
    /* A looping song starts two looping notes before loop_start without note_off:
     *   - note 60 (key 0: !one_shot): must be released normally at loop_end (CC 99 = 1) so it
     *     does not stick and drone across loops.
     *   - note 2  (key 2: one_shot):  must survive loop_end so percussion/one-shots ring out,
     *     while x2_snd_sequence_stop must fast-release even one-shots. */
    static const uint8_t track[] = {
        0x00, 0xFF, 0x51, 0x03,
        0x07, 0xA1, 0x20,                  /* tempo 500,000 us */
        0x00, 0xB0, 0x00, EXTRA_BANK_SLOT, /* bank select */
        0x00, 0xC0, 0x00,                  /* program 0 */
        0x00, 0x90, 0x3C, 0x7F,            /* note 60 (looping, !one_shot) */
        0x00, 0x90, 0x02, 0x7F,            /* note 2  (looping, one_shot) */
        0x00, 0xB0, 0x63, 0x00,            /* loop start */
        0x81, 0x70, 0xB0, 0x63,
        0x01, /* 240 ticks later: loop end */
        0x00, 0xFF, 0x2F, 0x00,
    };
    uint8_t smf[128];
    size_t smf_size;

    memcpy(smf, "MThd", 4);
    put32be(smf + 4, 6);
    put16be(smf + 8, 0);
    put16be(smf + 10, 1);
    put16be(smf + 12, 480);
    memcpy(smf + 14, "MTrk", 4);
    put32be(smf + 18, sizeof(track));
    memcpy(smf + 22, track, sizeof(track));
    smf_size = 22 + sizeof(track);

    CHECK_INT(x2_snd_sequence_load(0x202, smf, smf_size), 0);
    CHECK_INT(x2_snd_sequence_play(MUSIC_UNIT, 0x202, MUSIC_PLAYER, 1), 0);
    render_peak(6000); /* 120 ticks: before first loop jump */
    CHECK_INT(x2_snd_sequence_loops(MUSIC_PLAYER), 0);
    CHECK_INT(active_voices(), 2); /* both !one_shot and one_shot playing */

    render_peak(SONG_LOOP_FRAMES * 2); /* crosses multiple loop jumps */
    CHECK(x2_snd_sequence_loops(MUSIC_PLAYER) >= 2);
    CHECK_INT(active_voices(), 1); /* !one_shot released on loop jump; one_shot survived */

    /* Stop releases with fast exponential release rate (0x26): decays even one-shots within ~25 ms. */
    x2_snd_sequence_stop(MUSIC_UNIT, MUSIC_PLAYER);
    render_peak(4800);
    CHECK_INT(active_voices(), 0);
    x2_snd_sequence_free(0x202);
}

static void test_loop_mark_disarms_fx_nrpn(void) {
    /* Mirrors 012_lasdan.mid (Space Time Anomaly):
     *   - Channel 0 configures FX1 Echo via NRPNs ending on 3/19 = 60 (feedback = 60).
     *   - Channel 0 then sends CC 99 = 0 (loop start / NRPN MSB = 0).
     *   - Later, Channel 0 sends CC 6 = 0 (Data Entry = 0 during a Channel Reset).
     * Because CC 99 = 0 must disarm NRPN 3/19, FX1 feedback must stay 60 rather than being
     * overwritten to 0 (which leaves ZA_REVERB_ECHO at its -99.22% default vWALL). */
    static const uint8_t track[] = {
        0x00, 0xFF, 0x51, 0x03,
        0x07, 0xA1, 0x20,                  /* tempo 500,000 us */
        0x00, 0xB0, 0x00, EXTRA_BANK_SLOT, /* bank select */
        0x00, 0xC0, 0x01,                  /* program 1 -> Core 1 */
        0x00, 0xB0, 0x5B, 0x7F,            /* reverb send = 127 */
        0x00, 0xB0, 0x63, 0x02,
        0x00, 0xB0, 0x62, 0x10,
        0x00, 0xB0, 0x06, ZA_REVERB_ECHO, /* NRPN 2/16 = ECHO */
        0x00, 0xB0, 0x63, 0x03,
        0x00, 0xB0, 0x62, 0x10,
        0x00, 0xB0, 0x06, 100, /* NRPN 3/16 = vol 100 */
        0x00, 0xB0, 0x63, 0x03,
        0x00, 0xB0, 0x62, 0x11,
        0x00, 0xB0, 0x06, 64, /* NRPN 3/17 = pan 64 */
        0x00, 0xB0, 0x63, 0x03,
        0x00, 0xB0, 0x62, 0x12,
        0x00, 0xB0, 0x06, 117, /* NRPN 3/18 = delay 117 */
        0x00, 0xB0, 0x63, 0x03,
        0x00, 0xB0, 0x62, 0x13,
        0x00, 0xB0, 0x06, 60,   /* NRPN 3/19 = feedback 60 */
        0x00, 0xB0, 0x63, 0x00, /* loop start (CC 99 = 0) -> must disarm NRPN 3/19 */
        0x00, 0xB0, 0x06, 0x00, /* Channel Reset Data Entry = 0 -> must NOT clobber feedback */
        0x00, 0x90, 0x3C, 0x7F, /* note 60 on Core 1 */
        0x81, 0x70, 0x80, 0x3C,
        0x00, /* 240 ticks (250 ms) later: note off */
        0x00, 0xFF, 0x2F, 0x00,
    };
    uint8_t smf[256];
    size_t smf_size;
    int tail_early;
    int tail_late;

    memcpy(smf, "MThd", 4);
    put32be(smf + 4, 6);
    put16be(smf + 8, 0);
    put16be(smf + 10, 1);
    put16be(smf + 12, 480);
    memcpy(smf + 14, "MTrk", 4);
    put32be(smf + 18, sizeof(track));
    memcpy(smf + 22, track, sizeof(track));
    smf_size = 22 + sizeof(track);

    x2_snd_set_effect_type(1, ZA_REVERB_OFF);
    x2_snd_set_effect_volume(1, 0);
    x2_snd_channel_reset(MUSIC_UNIT, 0);

    CHECK_INT(x2_snd_sequence_load(0x203, smf, smf_size), 0);
    CHECK_INT(x2_snd_sequence_play(MUSIC_UNIT, 0x203, MUSIC_PLAYER, 1), 0);
    CHECK(render_peak(14400) > AUDIBLE); /* 300 ms: note plays + releases */
    CHECK_INT(active_voices(), 0);

    /* Early echo tail (~0.3..1.0 s) is audible, then decays rapidly with feedback = 60 (~-47%). */
    tail_early = render_peak(33600);
    CHECK(tail_early > 100);
    render_peak(48000 * 3); /* 3 s decay */
    tail_late = render_peak(24000);
    printf("echo tail after CC 99=0 + CC 6=0: early %d, late %d\n", tail_early, tail_late);
    CHECK(tail_late < tail_early / 10);

    x2_snd_sequence_free(0x203);
    x2_snd_set_effect_type(1, ZA_REVERB_OFF);
    x2_snd_set_effect_volume(1, 0);
    render_peak(4800);
}

static size_t build_adx_custom(uint8_t *out, int channels, uint32_t rate, int frames, int16_t (*signal_fn)(int, int)) {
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
    x2_adx_coefficients(500, rate, coefficient);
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

static int16_t adx_ramp_signal(int channel, int n) {
    (void)channel;
    return (int16_t)(1000 + n * 200);
}

static void test_adx_mono_and_resample(void) {
    static uint8_t mono_adx[ADX_DATA + 16 * 18 + 18];
    static uint8_t half_rate_adx[ADX_DATA + 4 * 36 + 18];
    static int16_t out_buf[480 * 2];
    size_t mono_size = build_adx_custom(mono_adx, 1, 48000, 16, adx_signal);
    size_t half_size = build_adx_custom(half_rate_adx, 2, 24000, 4, adx_ramp_signal);
    X2SndStream *stream;
    ZaPcmStreamInfo pinfo;
    int first_nz = -1;
    int i;

    stream = x2_snd_stream_create();
    CHECK(stream != NULL);
    if (stream == NULL)
        return;

    /* Mono ADX stream gets CRI constant-power center pan (180 / 255). */
    x2_snd_stream_set_volume(stream, 0);
    CHECK_INT(x2_snd_stream_start_memory(stream, mono_adx, mono_size), 0);
    za_pcm_stream_info(bank, 0, &pinfo);
    CHECK_INT(pinfo.volume_left, (ZA_PCM_VOLUME_UNITY * 180) / 255);
    CHECK_INT(pinfo.volume_right, (ZA_PCM_VOLUME_UNITY * 180) / 255);
    x2_snd_stream_stop(stream);

    /* 24 kHz linear resampler first-frame startup: output[1] must interpolate between x[0] and x[1],
     * NOT repeat x[0] multiple times. */
    CHECK_INT(x2_snd_stream_start_memory(stream, half_rate_adx, half_size), 0);
    za_pcm_stream_info(bank, 0, &pinfo);
    CHECK_INT(pinfo.volume_left, ZA_PCM_VOLUME_UNITY);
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

        /* x[0] ~= 1000, x[1] ~= 1200, so s0 ~= 1000, s1 ~= 1100 (interpolated!), s2 ~= 1200. */
        CHECK(s1 > s0 + 40);
        CHECK(s2 > s1 + 40);
    }
    x2_snd_stream_destroy(stream);
}

int main(void) {
    static uint8_t vsf[4096];
    static uint8_t prj[2048];
    static uint8_t extra_prj[2048];
    size_t vsf_size;
    size_t prj_size;
    size_t extra_prj_size;

    CHECK_INT(zmem_reserve((size_t)64 << 20), Z_OK);
    bank = za_bank_create(ZA_SOUND_MEMORY_SIZE, X2_SND_VOICES);
    CHECK(bank != NULL);
    if (bank == NULL)
        return 1;
    za_bank_set_interpolation(bank, ZA_INTERPOLATION_NONE);
    CHECK_INT(x2_snd_init_with_bank(bank), 0);
    CHECK(x2_snd_bank() == bank);

    vsf_size = build_vsf(vsf);
    prj_size = build_prj(prj);
    extra_prj_size = build_extra_prj(extra_prj);
    CHECK(vsf_size <= sizeof(vsf));
    CHECK(prj_size <= sizeof(prj));
    CHECK(extra_prj_size <= sizeof(extra_prj));
    CHECK_INT(x2_snd_bank_load_vsf(BANK_SLOT, vsf, vsf_size, BANK_ADDRESS), 0);
    CHECK_INT(x2_snd_bank_load_prj(BANK_SLOT, prj, prj_size), 0);
    CHECK_INT(x2_snd_bank_load_vsf(EXTRA_BANK_SLOT, vsf, vsf_size, 0), 0);
    CHECK_INT(x2_snd_bank_load_prj(EXTRA_BANK_SLOT, extra_prj, extra_prj_size), 0);
    /* A bank without an address goes where no loaded bank is. */
    CHECK_INT(x2_snd_bank_load_vsf(2, vsf, 0, 0), 0);
    CHECK_INT(x2_snd_bank_load_prj(2, prj, 0), 0);
    CHECK(x2_snd_bank_load_vsf(3, "VSFx", 4, 0) < 0);

    test_notes();
    test_sequence();
    test_adx();
    test_fed();
    test_reverb_unified_and_core_split();
    test_pitch_bend_vibrato_tune_porta();
    test_choke_and_polyphony();
    test_effect_restart_and_one_shot_loop();
    test_cores_and_priority();
    test_sequence_loop_sustain_and_fast_stop();
    test_loop_mark_disarms_fx_nrpn();
    test_adx_mono_and_resample();

    x2_snd_shutdown();
    CHECK(x2_snd_bank() == NULL);
    za_bank_destroy(bank);
    zmem_release();

    printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
