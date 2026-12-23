/* The stream rings between the game and the driver's streams (games/x1/src/audio/ssd/ssd_strm.c).
 *
 * On the console these rings lived in the sound processor's module that received the game's
 * calls. The expected values below are taken from that module's code: the status word (bit 0
 * from the driver, bit 1 while queued data has not run out, free slots from bit 8 up), whole
 * chunks only while slots are free, the end of a channel after two empty refills, the end
 * mask of mono channels, the split of interleaved stereo data over two mono channels with the
 * recorded size of the first chunk being everything that was left, the stop at once that
 * empties the rings, and the start that forgets the queued-data state.
 *
 * The driver's stream functions are replaced here by recorders, so the test sees exactly what
 * the rings hand to the driver. The data is synthetic: the rings do not look into it. */
#include "ssd/ssd_strm.h"
#include "x1_sound_hw.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef printf

static int failures;
#define CHECK_INT(actual, expected)                                                                                    \
    do {                                                                                                               \
        long long actual_value = (long long)(actual);                                                                  \
        long long expected_value = (long long)(expected);                                                              \
        if (actual_value != expected_value) {                                                                          \
            failures++;                                                                                                \
            fprintf(stderr, "%s:%d: %s is %lld, expected %lld\n", __FILE__, __LINE__, #actual, actual_value,           \
                    expected_value);                                                                                   \
        }                                                                                                              \
    } while (0)
#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition);                              \
        }                                                                                                              \
    } while (0)

/* ---- Recorders for the driver's stream functions ---- */

#define DRIVER_PLAYING 1

static void (*fill_callback)(void *);
static void *fill_argument;
static int init_bytes;
static int init_channels;
static int dispose_calls;
static int play_volume, play_ticks, play_pitch;
static int stop_ticks;
static const void *last_stereo;
static const void *last_pcm;
static const unsigned char *last_mono[8];
static int last_mono_bytes[8];

void x1_ssd_SsdInitVagStreamStereo(int bytes, void (*callback)(void *), void *arg) {
    init_bytes = bytes;
    init_channels = 2;
    fill_callback = callback;
    fill_argument = arg;
}

void x1_ssd_SsdInitVagStreamMono(int bytes, int channels, void (*callback)(void *), void *arg) {
    init_bytes = bytes;
    init_channels = channels;
    fill_callback = callback;
    fill_argument = arg;
}

void x1_ssd_SsdInitPcmStream(int bytes, void (*callback)(void *), void *context) {
    init_bytes = bytes;
    init_channels = 0;
    fill_callback = callback;
    fill_argument = context;
}

void x1_ssd_SsdDisposeVagStream(void) {
    dispose_calls++;
}

void x1_ssd_SsdDisposePcmStream(void) {
    dispose_calls++;
}

void x1_ssd_SsdPlayVagStream(int volume, int ticks, int pitch) {
    play_volume = volume;
    play_ticks = ticks;
    play_pitch = pitch;
}

void x1_ssd_SsdStopVagStream(int ticks) {
    stop_ticks = ticks;
}

int x1_SsdGetVagStreamStatus(void) {
    return DRIVER_PLAYING;
}

int x1_ssd_SsdGetPcmStreamStatus(void) {
    return DRIVER_PLAYING;
}

int x1_ssd_SsdGetVagStreamParam(int channel, int *first, int *second, int *third) {
    *first = 11 + channel;
    *second = 22 + channel;
    *third = 33 + channel;
    return DRIVER_PLAYING;
}

void x1_ssd_SsdSetVagStreamDataStereo(const void *source) {
    last_stereo = source;
}

void x1_ssd_SsdSetVagStreamDataMono(int channel, const unsigned char *source, int bytes) {
    if (channel >= 0 && channel < 8) {
        last_mono[channel] = source;
        last_mono_bytes[channel] = bytes;
    }
}

void x1_ssd_SsdSetPcmStreamData(const void *source) {
    last_pcm = source;
}

/* ---- Helpers ---- */

#define CHUNK 0x1000
#define SLOTS 4
#define BLOCK 1024

static void fill_pattern(unsigned char *data, int size, int seed) {
    int index;

    for (index = 0; index < size; index++)
        data[index] = (unsigned char)(seed * 31 + index * 7 + (index >> 10));
}

static int status_word(int free_slots, int active) {
    return DRIVER_PLAYING | (active ? SSD_EE_STREAM_STATUS_ACTIVE : 0) | (free_slots << SSD_EE_STREAM_STATUS_FREE_SHIFT);
}

static void refill(void) {
    fill_callback(fill_argument);
}

/* ---- Stereo stream ---- */

static void run_stereo(void) {
    static unsigned char first[3 * CHUNK];
    static unsigned char second[2 * CHUNK];
    int index;

    fill_pattern(first, sizeof(first), 1);
    fill_pattern(second, sizeof(second), 2);
    x1_SsdInitEEVagStreamStereo(CHUNK, SLOTS);
    CHECK_INT(init_bytes, CHUNK);
    CHECK(fill_callback != NULL);
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), status_word(SLOTS, 0));

    /* Three chunks go in, then one of the two of the second call: the ring is full. */
    x1_SsdSetEEVagStreamDataStereo(0, first, sizeof(first));
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), status_word(1, 1));
    x1_SsdSetEEVagStreamDataStereo(0, second, sizeof(second));
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), status_word(0, 1));

    /* The refills take the chunks in their order, copies of the game's data. */
    for (index = 0; index < 4; index++) {
        const unsigned char *expected = index < 3 ? first + index * CHUNK : second;

        refill();
        CHECK(last_stereo != NULL && last_stereo != expected && memcmp(last_stereo, expected, CHUNK) == 0);
    }
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), status_word(SLOTS, 1));

    /* The first empty refill only counts down. The second ends the channel. */
    refill();
    CHECK(last_stereo == NULL);
    CHECK_INT(x1_SsdEETakeStreamFinished(), 0);
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), status_word(SLOTS, 1));
    refill();
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), status_word(SLOTS, 0));
    CHECK_INT(x1_SsdEETakeStreamFinished(), 1);
    CHECK_INT(x1_SsdEETakeStreamFinished(), 0);
    refill();
    CHECK_INT(x1_SsdEETakeStreamFinished(), 0);

    /* A start forgets the queued-data state but keeps the queued chunks. */
    x1_SsdSetEEVagStreamDataStereo(0, first, CHUNK);
    x1_SsdPlayEEVagStream(127, 30, 0x1000);
    CHECK_INT(play_volume, 127);
    CHECK_INT(play_ticks, 30);
    CHECK_INT(play_pitch, 0x1000);
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), status_word(SLOTS - 1, 0));
    /* With no data set since the start, empty refills end nothing. */
    refill();
    refill();
    refill();
    CHECK_INT(x1_SsdEETakeStreamFinished(), 0);

    /* A stop over time keeps the rings, a stop at once empties them. */
    x1_SsdSetEEVagStreamDataStereo(0, first, 2 * CHUNK);
    x1_SsdStopEEVagStream(10);
    CHECK_INT(stop_ticks, 10);
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), status_word(SLOTS - 2, 1));
    x1_SsdStopEEVagStream(0);
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), status_word(SLOTS, 0));

    dispose_calls = 0;
    x1_SsdDisposeEEVagStream();
    CHECK_INT(dispose_calls, 1);
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), -1);
}

/* ---- Mono stream with stereo data split over two channels ---- */

static void run_mono(void) {
    static unsigned char interleaved[4 * CHUNK];
    static unsigned char single[CHUNK + CHUNK / 2];
    int status[4];
    int first, second, third;
    int side;
    int block;

    fill_pattern(interleaved, sizeof(interleaved), 3);
    fill_pattern(single, sizeof(single), 4);
    x1_SsdInitEEVagStreamMono(CHUNK, 2, SLOTS);
    CHECK_INT(init_channels, 2);

    /* 16 KiB of interleaved data: 8 KiB per channel, two chunks each. */
    x1_SsdSetEEVagStreamDataStereo(0, interleaved, sizeof(interleaved));
    memset(status, 0, sizeof(status));
    CHECK_INT(x1_SsdGetEEVagStreamStatusAll(status, 4), 0);
    CHECK_INT(status[0], status_word(SLOTS - 2, 1));
    CHECK_INT(status[1], status_word(SLOTS - 2, 1));
    CHECK_INT(status[2], 0);

    /* First refill: the first chunk of each channel holds its 1 KiB blocks in order, and
     * records only the 4 KiB chunk written to the slot. */
    refill();
    for (side = 0; side < 2; side++) {
        CHECK(last_mono[side] != NULL);
        CHECK_INT(last_mono_bytes[side], CHUNK);
        for (block = 0; block < CHUNK / BLOCK && last_mono[side] != NULL; block++)
            CHECK(memcmp(last_mono[side] + block * BLOCK, interleaved + (2 * block + side) * BLOCK, BLOCK) == 0);
    }
    refill();
    for (side = 0; side < 2; side++) {
        CHECK_INT(last_mono_bytes[side], CHUNK);
        for (block = 0; block < CHUNK / BLOCK && last_mono[side] != NULL; block++)
            CHECK(memcmp(last_mono[side] + block * BLOCK,
                         interleaved + (2 * (block + CHUNK / BLOCK) + side) * BLOCK, BLOCK) == 0);
    }
    refill();
    CHECK(last_mono[0] == NULL && last_mono[1] == NULL);
    CHECK_INT(x1_SsdEETakeStreamFinished(), 0);
    refill();
    CHECK_INT(x1_SsdEETakeStreamFinished(), 3);

    /* Mono data for channel 1: a whole chunk, then the half chunk that is left. */
    x1_SsdSetEEVagStreamDataMono(1, single, sizeof(single));
    CHECK_INT(x1_SsdGetEEVagStreamStatusMono(1, &first, &second, &third), status_word(SLOTS - 2, 1));
    CHECK_INT(first, 12);
    CHECK_INT(second, 23);
    CHECK_INT(third, 34);
    CHECK_INT(x1_SsdGetEEVagStreamStatusMono(0, &first, &second, &third), status_word(SLOTS, 0));
    refill();
    CHECK(last_mono[0] == NULL);
    CHECK_INT(last_mono_bytes[1], CHUNK);
    CHECK(last_mono[1] != NULL && memcmp(last_mono[1], single, CHUNK) == 0);
    refill();
    CHECK_INT(last_mono_bytes[1], CHUNK / 2);
    CHECK(last_mono[1] != NULL && memcmp(last_mono[1], single + CHUNK, CHUNK / 2) == 0);

    /* Clearing one channel leaves the other. */
    x1_SsdSetEEVagStreamDataMono(0, single, CHUNK);
    x1_SsdSetEEVagStreamDataMono(1, single, CHUNK);
    x1_SsdEEClearRingBuffer(1);
    CHECK_INT(x1_SsdGetEEVagStreamStatusAll(status, 4), 0);
    CHECK_INT(status[0], status_word(SLOTS - 1, 1));
    CHECK_INT(status[1], status_word(SLOTS, 0));
    x1_SsdEEClearRingBuffer(-1);
    CHECK_INT(x1_SsdGetEEVagStreamStatusAll(status, 4), 0);
    CHECK_INT(status[0], status_word(SLOTS, 0));
    x1_SsdDisposeEEVagStream();
}

/* ---- Raw sample stream ---- */

static void run_pcm(void) {
    static unsigned char data[2 * 0x800];
    uint64_t reports;

    fill_pattern(data, sizeof(data), 5);
    x1_SsdInitEEPcmStream(0x800, 3);
    CHECK_INT(init_bytes, 0x800);
    CHECK_INT(x1_SsdGetEEPcmStreamStatus(), status_word(3, 0));
    /* A guard of the port: the VAG entry points do nothing while the raw stream is open,
     * where the original read a VAG ring that did not exist. It reports through the fault
     * channel, once. */
    reports = zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG);
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), -1);
    CHECK(zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG) == reports + 1);
    CHECK_INT(x1_SsdGetEEVagStreamStatusStereo(), -1);
    CHECK(zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG) == reports + 1);
    CHECK_INT(x1_SsdSetEEPcmStreamData(data, sizeof(data)), 2);
    CHECK_INT(x1_SsdSetEEPcmStreamData(data, sizeof(data)), 1);
    /* The raw stream's status word has no queued-data bit. */
    CHECK_INT(x1_SsdGetEEPcmStreamStatus(), status_word(0, 0));
    refill();
    CHECK(last_pcm != NULL && memcmp(last_pcm, data, 0x800) == 0);
    refill();
    CHECK(last_pcm != NULL && memcmp(last_pcm, data + 0x800, 0x800) == 0);
    refill();
    CHECK(last_pcm != NULL && memcmp(last_pcm, data, 0x800) == 0);
    refill();
    CHECK(last_pcm == NULL);
    CHECK_INT(x1_SsdEETakeStreamFinished(), 0);
    refill();
    CHECK_INT(x1_SsdEETakeStreamFinished(), 1);
    x1_SsdDisposeEEPcmStream();
    CHECK_INT(x1_SsdGetEEPcmStreamStatus(), -1);

    /* A ring of no slots: the original's allocator gave the 16-byte header and the stream
     * started, with a ring that is always full. */
    reports = zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG);
    x1_SsdInitEEPcmStream(0x800, 0);
    CHECK_INT(x1_SsdGetEEPcmStreamStatus(), status_word(0, 0));
    CHECK_INT(x1_SsdSetEEPcmStreamData(data, sizeof(data)), 0);
    CHECK(zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG) == reports);
    x1_SsdDisposeEEPcmStream();
}

int main(void) {
    ZaBank *bank;

    if (zmem_reserve((size_t)16 << 20) != Z_OK) {
        fprintf(stderr, "no game memory\n");
        return 1;
    }
    bank = za_bank_create(ZA_SOUND_MEMORY_SIZE, X1_SOUND_HW_VOICES);
    if (bank == NULL || x1_sound_hw_start_with_bank(bank) != 0) {
        fprintf(stderr, "no voice bank\n");
        return 1;
    }
    /* The game's calls hold the driver mutex, as the fill callbacks do inside the mix. */
    x1_sound_hw_lock();
    run_stereo();
    run_mono();
    run_pcm();
    x1_sound_hw_unlock();
    x1_sound_hw_stop();
    za_bank_destroy(bank);
    if (failures != 0) {
        printf("stream rings: %d failure(s)\n", failures);
        return 1;
    }
    printf("stream rings: stereo, split mono, mono and raw sample rings behave as on the console\n");
    return 0;
}
