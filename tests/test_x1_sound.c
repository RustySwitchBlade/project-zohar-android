/* The game's sound driver on the voice bank: start-up, the wave bank REGIST.SWD with its
 * sample table, the effect file REGIST.SED, effect 1 rendered for two seconds, the order of
 * voice allocation with the envelope level read back, a stereo stream fed through the address
 * interrupt and the raw sample stream.
 *
 * The data comes from the user's converted pack. Exit code 77 means that the pack or one of
 * the two files is not there and the test was skipped. The two seconds of effect 1 are
 * written to a wave file outside the repository for listening. */
#include "ssd/ssd_init.h"
#include "ssd/ssd_chan.h"
#include "ssd/ssd_pcm.h"
#include "ssd/ssd_sec.h"
#include "ssd/ssd_seq.h"
#include "ssd/ssd_trap.h"
#include "ssd/ssd_vag.h"
#include "x1_sound_hw.h"
#include "zohar/zfs.h"
#include "zohar/zmem.h"
#include "x1_test_data.h"

#undef printf

#define PACK_PATH X1_TEST_MAIN_PACK
#define WAVE_BANK_KEY "data\\sound\\sed\\REGIST.SWD"
#define EFFECT_KEY "data\\sound\\sed\\REGIST.SED"
#define OUTPUT_PATH X1_TEST_OUTPUT("x1_effect1.wav")

#define BLOCK_FRAMES 480
#define SECONDS 2
#define TOTAL_FRAMES (ZA_OUTPUT_RATE * SECONDS)
#define WORK_BYTES 0x40000
/* The game sent a wave bank in pieces of 64 KiB. */
#define SEND_BYTES 0x10000

void *x1_ssd_SsdQuit(void);
void x1_ssd_SsdSetVagStreamDataStereo(const void *source);
void x1_ssd_SsdSetVagStreamPitch(int channel, int pitch);
void x1_ssd_SsdSetVagStreamPanpot(int channel, int pan);

static int failures;
#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition);                              \
        }                                                                                                              \
    } while (0)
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

static unsigned int read_u16(const unsigned char *bytes) {
    return bytes[0] | (bytes[1] << 8);
}

static unsigned int read_u32(const unsigned char *bytes) {
    return bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | ((unsigned int)bytes[3] << 24);
}

static unsigned char *read_entry(const ZpkPack *pack, const char *key, size_t *size) {
    int64_t index = zpk_find(pack, key, 0);
    ZpkEntryInfo info;
    unsigned char *data;

    if (index < 0 || zpk_entry_info(pack, (uint64_t)index, &info) != Z_OK)
        return NULL;
    data = malloc(info.size + 16);
    if (data == NULL || zpk_read(pack, (uint64_t)index, 0, data, info.size) != Z_OK) {
        free(data);
        return NULL;
    }
    *size = info.size;
    return data;
}

static int transfer_callbacks;
static int transfer_last_result;

static void transfer_done(int result, void *argument) {
    transfer_callbacks++;
    transfer_last_result = result;
}

/* Starts the hardware layer on a new bank and the driver on a new work area, the way the
 * remote module's start-up did: reset the sound hardware, allocate the work area, SsdInit. */
static ZaBank *driver_start(void) {
    ZaBank *bank = za_bank_create(ZA_SOUND_MEMORY_SIZE, X1_SOUND_HW_VOICES);
    void *work;

    CHECK(bank != NULL);
    CHECK_INT(x1_sound_hw_start_with_bank(bank), 0);
    CHECK(x1_sound_hw_bank() == bank);
    memset(&x1_SsdWork, 0, sizeof(x1_SsdWork));
    work = x1_sound_hw_alloc(WORK_BYTES);
    CHECK(work != NULL);
    CHECK(x1_ssd_SsdInit(work, WORK_BYTES, 0) == work);
    return bank;
}

static void driver_stop(ZaBank *bank) {
    CHECK(x1_ssd_SsdQuit() != NULL);
    x1_sound_hw_stop();
    za_bank_destroy(bank);
}

/* Sends the wave bank the way the game did: the first piece with SsdAddWaveData, the rest
 * with SsdNextWaveData. Returns the bank id. */
static int send_wave_bank(unsigned char *file, size_t size) {
    size_t sent = size < SEND_BYTES ? size : SEND_BYTES;
    int bank_id = x1_ssd_SsdAddWaveData(file, (int)sent, 0);

    while (sent < size) {
        size_t piece = size - sent < SEND_BYTES ? size - sent : SEND_BYTES;

        CHECK_INT(x1_ssd_SsdNextWaveData(file + sent, (int)piece), bank_id);
        sent += piece;
    }
    return bank_id;
}

/* The state after SsdInit, from the documentation of the original start-up. */
static void check_start_state(void) {
    SsdSequence *effects = x1_SsdWork.effect_sequence;

    CHECK(x1_SsdWork.flags & SSD_FLAG_INITIALIZED);
    CHECK_INT(x1_SsdWork.timer_interval, 96);
    CHECK_INT(X1_SOUND_HW_TICK_FRAMES, 96);
    CHECK_INT(x1_SsdWork.master_depth, 16383);
    CHECK_INT(x1_SsdWork.output_mode, SSD_OUTPUT_STEREO);
    CHECK(effects != NULL);
    if (effects != NULL) {
        CHECK_INT(effects->sequence_id, SSD_EFFECT_SEQUENCE_ID);
        CHECK_INT(effects->track_count, 44);
        CHECK_INT(effects->device->channel_count, 44);
        CHECK_INT(effects->tracks[43].voice_index, 43);
        CHECK(x1_SsdWork.sequences == effects);
    }
    /* The map of the sound memory: system area, driver block, stream block, the two reverb areas. */
    CHECK_INT(x1_SsdWork.stream_buffer, 0x6000);
    CHECK_INT(x1_SsdWork.cores.reverb[0].work_handle, 0x200000 - 0x6fe0);
    CHECK_INT(x1_SsdWork.cores.reverb[1].work_handle, 0x1e0000 - 0x6fe0);
    CHECK_INT(x1_SsdWork.cores.reverb[0].mode, 4);
    CHECK_INT(x1_SsdWork.cores.reverb[0].depth, 10240);
    CHECK_INT(x1_SsdGetSpuMemoryFree(), 0x1d9020 - 0x8000);
}

/* Compares the loaded bank with values read from the file by its documented layout: a
 * 64-byte header, then chunk 3 with a 16-byte chunk header and 32 bytes per sample. */
static void check_wave_bank(ZaBank *bank, int bank_id, const unsigned char *file, size_t size) {
    unsigned int file_bank_id = read_u16(file + 0x12);
    unsigned int sample_count = file[0x14];
    unsigned int spu_address = read_u32(file + 0x20);
    unsigned int body_size = read_u32(file + 0x24);
    unsigned int body_offset = read_u32(file + 0x28);
    const unsigned char *records = file + 0x50;
    SsdWaveBank *wave = x1_SsdGetWSPtrBank(bank_id);
    unsigned char *memory;
    unsigned int index;
    unsigned int real_samples = 0;

    CHECK(memcmp(file, "swdm", 4) == 0);
    CHECK_INT(read_u32(file + 8), size);
    CHECK_INT(read_u16(file + 0x40), 3);
    CHECK_INT(read_u16(file + 0x42), 16 + 32 * sample_count);
    CHECK_INT(body_offset + body_size, size);
    CHECK_INT(bank_id, file_bank_id);
    CHECK_INT(x1_ssd_SsdCheckWaveData(bank_id), bank_id);
    CHECK(wave != NULL);
    if (wave == NULL)
        return;
    CHECK_INT(wave->signature, SSD_WAVE_BANK_SIGNATURE);
    CHECK_INT(wave->bank_id, file_bank_id);
    CHECK_INT(wave->sample_count, sample_count);
    CHECK_INT(wave->program_count, file[0x15]);
    CHECK_INT(wave->spu_address, spu_address);
    CHECK_INT(wave->body_size, body_size);
    /* REGIST.SWD: 24 samples at 0x8000, as the format documentation shows. */
    CHECK_INT(sample_count, 24);
    CHECK_INT(spu_address, 0x8000);
    for (index = 0; index < sample_count; index++) {
        const unsigned char *record = records + 32 * index;
        const SsdWaveSample *sample = &wave->samples[index];

        CHECK_INT(sample->body_offset, read_u32(record));
        CHECK_INT(sample->loop_offset, read_u32(record + 4));
        CHECK_INT(sample->volume, record[8]);
        CHECK_INT(sample->pan, record[9]);
        CHECK_INT(sample->base_pitch, (short)read_u16(record + 10));
        CHECK_INT(sample->adsr1, read_u16(record + 12));
        CHECK_INT(sample->adsr2, read_u16(record + 14));
        CHECK(memcmp(sample->name, record + 16, 16) == 0);
        if (record[8] != 0)
            real_samples++;
    }
    CHECK(real_samples > 0);
    /* Sample 0 of the file, from the documentation's dump. */
    CHECK_INT(wave->samples[0].loop_offset, 0x00060000);
    CHECK_INT(wave->samples[0].volume, 127);
    CHECK_INT(wave->samples[0].adsr1, 0x80ff);
    CHECK_INT(wave->samples[0].adsr2, 0xdfe6);
    CHECK(strcmp(wave->samples[0].name, "sine857.aif") == 0);
    /* The body is in the sound memory at the bank's address. */
    memory = malloc(body_size);
    za_bank_read(bank, spu_address, memory, body_size);
    CHECK(memcmp(memory, file + body_offset, body_size) == 0);
    free(memory);
    /* One callback per piece sent, each with the result of a finished transfer. */
    CHECK_INT(transfer_callbacks, (int)((size + SEND_BYTES - 1) / SEND_BYTES));
    CHECK_INT(transfer_last_result, SSD_DMA_RESULT_DONE);
    printf("wave bank 0x%04x: %u samples (%u with data), %u bytes at 0x%06x\n", file_bank_id, sample_count,
           real_samples, body_size, spu_address);
}

typedef struct RunResult {
    int16_t *samples; /* TOTAL_FRAMES stereo frames */
    unsigned int ticks;
    uint64_t keyed_voices; /* voices seen active */
    int peak_envelope;
    long long magnitude;
    unsigned int effect_id;
} RunResult;

/* The whole sequence on fresh state: start, load, play the effect, render two seconds. */
static void run_effect(unsigned char *wave_file, size_t wave_size, unsigned char *effect_file, size_t effect_size,
                       int check_tables, RunResult *result) {
    ZaBank *bank = driver_start();
    unsigned int effect_count = read_u16(effect_file + 0x1a);
    unsigned int effect_index = 0;
    unsigned int ticks_before;
    int bank_id;
    int file_id;
    int block;
    int voice;
    int index;

    if (check_tables)
        check_start_state();
    transfer_callbacks = 0;
    x1_SsdSetWaveTransCallback(transfer_done, NULL);
    bank_id = send_wave_bank(wave_file, wave_size);
    if (check_tables)
        check_wave_bank(bank, bank_id, wave_file, wave_size);

    file_id = x1_ssd_SsdAddEffectData((SsdEffectData *)effect_file);
    CHECK_INT(file_id, read_u16(effect_file + 0x0e));
    CHECK_INT(x1_ssd_SsdCheckEffectData(file_id), file_id);
    /* The file's link word is 0 on disc and the driver's copy is the only file in the list. */
    CHECK(x1_SsdWork.effect_sets != NULL);
    if (x1_SsdWork.effect_sets != NULL) {
        CHECK_INT(x1_SsdWork.effect_sets->next, 0);
        CHECK_INT(x1_SsdWork.effect_sets->effect_count, effect_count);
        CHECK_INT(x1_SsdWork.effect_sets->effect_offsets[1], read_u16(effect_file + 0x34 + 2));
    }
    /* Effect 1, or the first effect the file has. */
    for (index = 1; index < (int)effect_count; index++) {
        if (read_u16(effect_file + 0x34 + 2 * index) != 0) {
            effect_index = index;
            break;
        }
    }
    CHECK(effect_index != 0);
    result->effect_id = ((unsigned int)file_id << 16) | effect_index;
    CHECK_INT(x1_ssd_SsdCheckPlayEffect(result->effect_id, 0), 0);
    x1_sound_hw_lock();
    x1_ssd_SsdPlayEffectNormal(result->effect_id, 1);
    x1_sound_hw_unlock();
    CHECK_INT(x1_SsdWork.errors.function_code, 0);
    CHECK_INT(x1_ssd_SsdCheckPlayEffect(result->effect_id, 0), 1);
    CHECK_INT(x1_ssd_SsdCheckPlayEffect(result->effect_id, 1), 1);
    CHECK_INT(x1_ssd_SsdCheckPlayEffect(result->effect_id, 2), 0);

    result->samples = calloc(TOTAL_FRAMES * 2, sizeof(int16_t));
    result->keyed_voices = 0;
    result->peak_envelope = 0;
    ticks_before = x1_SsdWork.interrupt_count;
    for (block = 0; block < TOTAL_FRAMES / BLOCK_FRAMES; block++) {
        za_bank_render(bank, result->samples + block * BLOCK_FRAMES * 2, BLOCK_FRAMES);
        for (voice = 0; voice < X1_SOUND_HW_VOICES; voice++) {
            ZaVoiceInfo info;

            za_voice_info(bank, voice, &info);
            if (info.active)
                result->keyed_voices |= (uint64_t)1 << voice;
            if (info.envelope > result->peak_envelope)
                result->peak_envelope = info.envelope;
        }
    }
    result->ticks = x1_SsdWork.interrupt_count - ticks_before;
    result->magnitude = 0;
    for (index = 0; index < TOTAL_FRAMES * 2; index++)
        result->magnitude += result->samples[index] < 0 ? -result->samples[index] : result->samples[index];
    CHECK_INT(za_bank_frames_rendered(bank), TOTAL_FRAMES);
    CHECK_INT(x1_SsdWork.errors.sequence_code, 0);
    driver_stop(bank);
}

/* ---- Stereo stream ---- */

#define STREAM_CHUNK_BYTES 4096 /* the game's chunk: 1 KiB blocks, left, right, left, right */
#define STREAM_PACKETS 512      /* 16-byte packets of test data per side */

static unsigned char stream_data[2][STREAM_PACKETS * 16];
static int stream_position;
static int stream_requests;

/* A square wave as sample packets: filter 0, shift 12 - magnitude, nibbles +7 and -7. */
static void make_stream_data(void) {
    int side;
    int packet;
    int byte;

    for (side = 0; side < 2; side++) {
        for (packet = 0; packet < STREAM_PACKETS; packet++) {
            unsigned char *out = stream_data[side] + packet * 16;

            out[0] = side == 0 ? 0x04 : 0x05;
            out[1] = 0;
            for (byte = 2; byte < 16; byte++)
                out[byte] = ((packet + byte / (4 + side * 3)) & 1) ? 0x77 : 0x99;
        }
    }
}

/* The driver asks for the next chunk. This is what the remote module's ring did. */
static void stream_fill(void *context) {
    unsigned char chunk[STREAM_CHUNK_BYTES];
    int block;

    stream_requests++;
    if (stream_position + 2048 > STREAM_PACKETS * 16) {
        x1_ssd_SsdSetVagStreamDataStereo(NULL);
        return;
    }
    for (block = 0; block < 2; block++) {
        memcpy(chunk + block * 2048, stream_data[0] + stream_position + block * 1024, 1024);
        memcpy(chunk + block * 2048 + 1024, stream_data[1] + stream_position + block * 1024, 1024);
    }
    stream_position += 2048;
    x1_ssd_SsdSetVagStreamDataStereo(chunk);
}

/* A stereo stream on voices 44 and 45: the address interrupt paces the refills, and the
 * stream consumes its data at the play rate. */
static void run_stream(void) {
    ZaBank *bank = driver_start();
    int16_t block_samples[BLOCK_FRAMES * 2];
    long long left = 0;
    long long right = 0;
    int block;
    int index;
    ZaVoiceInfo info;

    make_stream_data();
    stream_position = 0;
    stream_requests = 0;
    x1_sound_hw_lock();
    x1_ssd_SsdInitVagStreamStereo(STREAM_CHUNK_BYTES, stream_fill, NULL);
    x1_ssd_SsdPlayVagStream(127, 0, 0x1000);
    x1_sound_hw_unlock();
    CHECK_INT(x1_SsdGetVagStreamStatus(), SSD_STREAM_PLAYING);
    /* One second: 48000 samples are 1714 packets per side, more than the 512 of test data. */
    for (block = 0; block < ZA_OUTPUT_RATE / BLOCK_FRAMES; block++) {
        za_bank_render(bank, block_samples, BLOCK_FRAMES);
        for (index = 0; index < BLOCK_FRAMES; index++) {
            left += block_samples[index * 2] < 0 ? -block_samples[index * 2] : block_samples[index * 2];
            right += block_samples[index * 2 + 1] < 0 ? -block_samples[index * 2 + 1] : block_samples[index * 2 + 1];
        }
        if (block == 10) {
            za_voice_info(bank, 44, &info);
            CHECK(info.active);
            CHECK(info.block_address >= 0x6000 && info.block_address < 0x6800);
            za_voice_info(bank, 45, &info);
            CHECK(info.active);
            CHECK(info.block_address >= 0x6800 && info.block_address < 0x7000);
        }
    }
    /* All the data was taken, and requests went on at the play rate: one per 2048 bytes per
     * side, which is 128 packets of 28 samples. */
    CHECK_INT(stream_position, STREAM_PACKETS * 16);
    CHECK(stream_requests >= ZA_OUTPUT_RATE / (128 * 28) - 1 && stream_requests <= ZA_OUTPUT_RATE / (128 * 28) + 2);
    CHECK(x1_SsdWork.irq_interrupt_count >= 24 && x1_SsdWork.irq_interrupt_count <= 28);
    CHECK(left > 100000);
    CHECK(right > 100000);
    printf("stream: %d requests, %u address interrupts, magnitude left %lld right %lld\n", stream_requests,
           x1_SsdWork.irq_interrupt_count, left, right);
    x1_sound_hw_lock();
    x1_ssd_SsdStopVagStream(0);
    x1_ssd_SsdDisposeVagStream();
    x1_sound_hw_unlock();
    CHECK_INT(x1_SsdGetVagStreamStatus(), SSD_STREAM_STOPPED);
    for (block = 0; block < 20; block++)
        za_bank_render(bank, block_samples, BLOCK_FRAMES);
    za_voice_info(bank, 44, &info);
    CHECK(!info.active);
    driver_stop(bank);
}

/* ---- Voice allocation ---- */

static SsdVoice *key_on(SsdChannel *channel, int key) {
    SsdMidiEvent event;
    SsdVoice *voice;

    memset(&event, 0, sizeof(event));
    event.trigger = 1;
    event.velocity = 100;
    event.key = (unsigned char)key;
    x1_sound_hw_lock();
    x1_SsdKeyonChannel(channel, &event);
    x1_sound_hw_unlock();
    for (voice = channel->voices; voice != NULL; voice = voice->next) {
        if (voice->key == key)
            return voice;
    }
    return NULL;
}

static void key_off(SsdChannel *channel, int key) {
    SsdMidiEvent event;

    memset(&event, 0, sizeof(event));
    event.key = (unsigned char)key;
    x1_sound_hw_lock();
    x1_SsdKeyoffChannel(channel, &event);
    x1_sound_hw_unlock();
}

static void render_ticks(ZaBank *bank, int ticks) {
    int16_t samples[X1_SOUND_HW_TICK_FRAMES * 2];

    while (ticks-- > 0)
        za_bank_render(bank, samples, X1_SOUND_HW_TICK_FRAMES);
}

/* A channel that searches voices 0 to 2 for each note. The order the driver's allocation
 * words give: a free voice first, then the voice with the lowest word, which is the released
 * voice with the lowest envelope level when there is one. */
static void run_voice_allocation(unsigned char *wave_file, size_t wave_size) {
    ZaBank *bank = driver_start();
    SsdVoiceRange range = {0, 2};
    SsdMidiDevice *device;
    SsdChannel *channel;
    SsdVoice *voice;
    unsigned int word1;
    unsigned int word2;
    int bank_id;

    x1_SsdSetWaveTransCallback(NULL, NULL);
    bank_id = send_wave_bank(wave_file, wave_size);
    x1_sound_hw_lock();
    device = x1_SsdNewMidiDevice(1, SSD_ALLOCATION_SEARCH, &range);
    x1_SsdResetMidiDeviceParam(device, bank_id);
    x1_SsdResetChannelAll(device, bank_id);
    channel = device->channels;
    /* Sample 0 is a looping sine, so a held note keeps its envelope up. */
    x1_SsdSetChannelWave(channel, 0);
    x1_sound_hw_unlock();
    CHECK(channel->wave_data != NULL);

    voice = key_on(channel, 60);
    CHECK(voice == &x1_SsdWork.voices[0]);
    render_ticks(bank, 5);
    voice = key_on(channel, 61);
    CHECK(voice == &x1_SsdWork.voices[1]);
    voice = key_on(channel, 62);
    CHECK(voice == &x1_SsdWork.voices[2]);
    render_ticks(bank, 10);
    /* The envelope level read back from the bank is in each held voice's word. */
    CHECK(x1_SsdWork.voices[0].allocation.envx > 0x40);
    CHECK(x1_SsdWork.voices[1].allocation.envx > 0x40);
    CHECK(x1_SsdWork.voices[2].allocation.envx > 0x40);
    CHECK(x1_SsdWork.voices[0].allocation.priority >= 0x100);
    CHECK(za_voice_envelope(bank, 0) > 0x4000);

    /* Every voice of the range is held by this channel at the same level. A held voice's word
     * (0x100 plus its level) is below the channel's own (0x1ff), so the first of them is taken. */
    voice = key_on(channel, 63);
    CHECK(voice == &x1_SsdWork.voices[0]);
    render_ticks(bank, 4);

    /* Voice 1 is released first and is the quietest when the next note comes. */
    key_off(channel, 61);
    render_ticks(bank, 2);
    key_off(channel, 62);
    render_ticks(bank, 2);
    word1 = x1_SsdWork.voices[1].allocation.priority;
    word2 = x1_SsdWork.voices[2].allocation.priority;
    CHECK(word1 > 0);
    CHECK(word1 < word2);
    CHECK(word2 < 0x100);
    CHECK(x1_SsdWork.voices[0].allocation.priority >= 0x100);
    voice = key_on(channel, 64);
    CHECK(voice == &x1_SsdWork.voices[1]);
    printf("voice allocation: released words 0x%02x and 0x%02x, the quieter voice was taken\n", word1, word2);

    /* Voice 2 falls silent and is then free. A free voice ends the search. */
    render_ticks(bank, 100);
    CHECK_INT(x1_SsdWork.voices[2].allocation.priority, 0);
    CHECK_INT(za_voice_envelope(bank, 2), 0);
    voice = key_on(channel, 65);
    CHECK(voice == &x1_SsdWork.voices[2]);

    x1_sound_hw_lock();
    x1_SsdDisposeMidiDevice(device);
    x1_sound_hw_unlock();
    driver_stop(bank);
}

/* ---- Raw sample stream ---- */

#define PCM_HALF_BYTES 2048
static int pcm_requests;

static void pcm_fill(void *context) {
    int16_t data[PCM_HALF_BYTES / 2];
    int block;
    int index;

    pcm_requests++;
    for (block = 0; block < PCM_HALF_BYTES / 1024; block++) {
        for (index = 0; index < 256; index++) {
            data[block * 512 + index] = 8000;
            data[block * 512 + 256 + index] = -4000;
        }
    }
    x1_ssd_SsdSetPcmStreamData(data);
}

/* The looped block input: the fill callback runs once per half of the buffer, 512 frames. */
static void run_pcm_stream(void) {
    ZaBank *bank = driver_start();
    int16_t samples[BLOCK_FRAMES * 2];
    int block;

    pcm_requests = 0;
    x1_sound_hw_lock();
    x1_ssd_SsdInitPcmStream(PCM_HALF_BYTES, pcm_fill, NULL);
    x1_ssd_SsdPlayPcmStream(127, 0);
    x1_sound_hw_unlock();
    CHECK_INT(x1_ssd_SsdGetPcmStreamStatus(), SSD_STREAM_PLAYING);
    for (block = 0; block < ZA_OUTPUT_RATE / BLOCK_FRAMES; block++)
        za_bank_render(bank, samples, BLOCK_FRAMES);
    CHECK(pcm_requests >= ZA_OUTPUT_RATE / 512 - 1 && pcm_requests <= ZA_OUTPUT_RATE / 512 + 1);
    /* The volume 127 gives the level 127 * 127 * 2 of 32768. */
    CHECK(samples[BLOCK_FRAMES * 2 - 2] >= 7800 && samples[BLOCK_FRAMES * 2 - 2] <= 8000);
    CHECK(samples[BLOCK_FRAMES * 2 - 1] <= -3900 && samples[BLOCK_FRAMES * 2 - 1] >= -4000);
    printf("raw stream: %d requests, last frame %d %d\n", pcm_requests, samples[BLOCK_FRAMES * 2 - 2],
           samples[BLOCK_FRAMES * 2 - 1]);
    x1_sound_hw_lock();
    x1_ssd_SsdStopPcmStream(0);
    x1_ssd_SsdDisposePcmStream();
    x1_sound_hw_unlock();
    za_bank_render(bank, samples, BLOCK_FRAMES);
    CHECK_INT(samples[BLOCK_FRAMES * 2 - 2], 0);
    driver_stop(bank);
}

/* Regression checks for sound driver fixes: double-init guard, timed ramp targets,
 * surround master volume masking, reverb mode -1/-2 handling, voice allocation protection,
 * note-to-pitch clamping, unplayed VAG stream disposal, and wave effect bounds. */
static void run_regression_checks(unsigned char *wave_file, size_t wave_size) {
    ZaBank *bank = driver_start();
    SsdVoiceRange range = {0, 2};
    SsdMidiDevice *device;
    SsdChannel *channel;
    SsdSequence seq;
    SsdRamp saved_cd_fade;
    int bank_id;
    int i;

    /* Double-init guard must reject re-initialization when SSD_FLAG_INITIALIZED is set. */
    x1_SsdResetFuncErrorCode();
    CHECK(x1_ssd_SsdInit(x1_SsdWork.main_memory.first, WORK_BYTES, 0) == NULL);
    CHECK_INT(x1_SsdWork.errors.function_code, (signed char)SSD_ERROR_ALREADY_INITIALIZED);

    /* Timed ramps for master volume, CD volume, and sequence master tempo must end at target. */
    x1_ssd_SsdSetSpuVolume(8192, 4);
    CHECK_INT(x1_SsdWork.master_fade.target, 8192 << 16);
    x1_ssd_SsdSetCDVolume(4096, 4);
    CHECK_INT(x1_SsdWork.cd_fade.target, 4096 << 16);
    x1_SsdWork.effect_sequence->clock = 1000000;
    x1_SsdWork.effect_sequence->flags |= SSD_SEQUENCE_PLAYING;
    x1_ssd_SsdSetSeqMasterTempo(SSD_EFFECT_SEQUENCE_ID, 512, 4);
    CHECK_INT(x1_SsdWork.effect_sequence->master_tempo.target, 512 << 16);
    render_ticks(bank, 10);
    CHECK_INT(x1_SsdWork.master_fade.remaining, 0);
    CHECK_INT(x1_SsdWork.master_depth, 8192);
    CHECK_INT(x1_SsdWork.cd_fade.remaining, 0);
    CHECK_INT(x1_SsdWork.cd_depth, 4096);
    CHECK_INT(x1_SsdWork.effect_sequence->master_tempo.remaining, 0);
    CHECK_INT(x1_SsdWork.effect_sequence->master_tempo.current.value, 512 << 16);
    x1_SsdWork.effect_sequence->flags &= ~SSD_SEQUENCE_PLAYING;

    /* Surround mode must mask negative core master volume with 0x7fff (fixed inverted phase),
     * while preserving signed negative reverb depths. */
    x1_ssd_SsdSetSpuVolume(SSD_MASTER_VOLUME_DEFAULT, 0);
    x1_ssd_SsdSetOutputMode(SSD_OUTPUT_SURROUND);
    CHECK_INT((unsigned short)x1_SsdWork.master_volume.left,
              (unsigned short)((-SSD_MASTER_VOLUME_DEFAULT) & 0x7fff));
    CHECK_INT(x1_SsdWork.master_volume.right, SSD_MASTER_VOLUME_DEFAULT);
    CHECK_INT(x1_SsdWork.cores.reverb[0].volume.right, -x1_SsdWork.cores.reverb[0].depth);
    x1_ssd_SsdSetOutputMode(SSD_OUTPUT_STEREO);

    /* Reverb mode SSD_REVERB_MODE_NONE (-1) must update core 0 without OOB write or mode change. */
    saved_cd_fade = x1_SsdWork.cd_fade;
    CHECK_INT(x1_ssd_SsdSetReverbParameter(SSD_REVERB_MODE_NONE, 1234, 10, 20), 0);
    CHECK(memcmp(&x1_SsdWork.cd_fade, &saved_cd_fade, sizeof(saved_cd_fade)) == 0);
    CHECK_INT(x1_SsdWork.cores.reverb[0].mode, SSD_REVERB_ROOM_DEFAULT);
    CHECK_INT(x1_SsdWork.cores.reverb[0].depth, 1234);
    CHECK_INT(x1_SsdWork.cores.reverb[0].delay, 10);
    CHECK_INT(x1_SsdWork.cores.reverb[0].feedback, 20);

    /* Sequence reverb with -2 (skip) and -1 (keep mode) must work for both cores. */
    memset(&seq, 0, sizeof(seq));
    seq.options = SSD_SEQUENCE_REVERB_CORE0 | SSD_SEQUENCE_REVERB_CORE1;
    seq.reverb_mode = SSD_REVERB_MODE_SKIP;
    seq.reverb_depth = 5678;
    seq.reverb_delay = 30;
    seq.reverb_feedback = 40;
    x1_SsdSetSeqReverb(&seq);
    CHECK_INT(x1_SsdWork.cores.reverb[0].mode, SSD_REVERB_ROOM_DEFAULT);
    CHECK_INT(x1_SsdWork.cores.reverb[0].depth, 1234);
    CHECK_INT(x1_SsdWork.cores.reverb[1].mode, SSD_REVERB_ROOM_DEFAULT);
    seq.reverb_mode = SSD_REVERB_MODE_NONE;
    x1_SsdSetSeqReverb(&seq);
    CHECK_INT(x1_SsdWork.cores.reverb[0].mode, SSD_REVERB_ROOM_DEFAULT);
    CHECK_INT(x1_SsdWork.cores.reverb[0].depth, 5678);
    CHECK_INT(x1_SsdWork.cores.reverb[1].mode, SSD_REVERB_ROOM_DEFAULT);
    CHECK_INT(x1_SsdWork.cores.reverb[1].depth, 5678);

    /* Voice allocator must not steal voices[range->last] when all voices have higher priority. */
    x1_sound_hw_lock();
    device = x1_SsdNewMidiDevice(1, SSD_ALLOCATION_SEARCH, &range);
    channel = device->channels;
    channel->priority = 0;
    for (i = 0; i <= 2; i++)
        x1_SsdWork.voices[i].allocation.priority = 0xa0000;
    CHECK(x1_SsdGetKeyonVoice(channel, &range) == NULL);
    CHECK_INT(x1_SsdWork.voices[2].allocation.priority, 0xa0000);
    for (i = 0; i <= 2; i++)
        x1_SsdWork.voices[i].allocation.priority = 0;
    x1_SsdDisposeMidiDevice(device);
    x1_sound_hw_unlock();

    /* Note-to-pitch must clamp negative and overflowed note values safely. */
    CHECK_INT(x1_SsdNoteToPitch(-1), x1_SsdNoteToPitch(0));
    CHECK_INT(x1_SsdNoteToPitch(-32768), x1_SsdNoteToPitch(0));
    CHECK_INT(x1_SsdNoteToPitch(0x7500), x1_SsdNoteToPitch(0x74ff));
    CHECK_INT(x1_SsdNoteToPitch(0x7fff), x1_SsdNoteToPitch(0x74ff));

    /* Disposing an unplayed VAG stream must release its reserved voices. */
    x1_sound_hw_lock();
    x1_ssd_SsdInitVagStreamStereo(STREAM_CHUNK_BYTES, stream_fill, NULL);
    x1_sound_hw_unlock();
    CHECK(x1_SsdWork.voices[44].allocation.priority >= 0xa0000);
    CHECK(x1_SsdWork.voices[45].allocation.priority >= 0xa0000);
    x1_sound_hw_lock();
    x1_ssd_SsdDisposeVagStream();
    x1_sound_hw_unlock();
    CHECK(x1_SsdWork.voices[44].allocation.priority < 0x100);
    CHECK(x1_SsdWork.voices[45].allocation.priority < 0x100);

    /* Calling VAG stream setters after disposal must not crash on freed voice pointers. */
    x1_sound_hw_lock();
    x1_ssd_SsdSetVagStreamVolume(-1, 64, 0);
    x1_ssd_SsdSetVagStreamVolume(0, 32, 0);
    x1_ssd_SsdSetVagStreamPanpot(-1, 64);
    x1_ssd_SsdSetVagStreamPanpot(0, 64);
    x1_ssd_SsdSetVagStreamPitch(0, 0x1000);
    x1_ssd_SsdSetVagStreamParam(0, 0x1000, 64, 64);
    x1_sound_hw_unlock();

    /* Relative tempo opcode 0x9d must sign-extend its operand byte. */
    {
        unsigned char tempo_events[2] = {0xf6, 0x05}; /* -10, then +5 */
        unsigned char *next_event;

        memset(&seq, 0, sizeof(seq));
        seq.tempo.value = 120 << 16;
        seq.master_tempo.current.value = SSD_MASTER_TEMPO_NORMAL << 16;
        next_event = x1_SsdSeqFuncTrap[0x9d - 0x80](&seq, NULL, tempo_events);
        CHECK(next_event == tempo_events + 1);
        CHECK_INT(seq.tempo.value, 110 << 16);
        CHECK_INT(seq.tempo.parts.integer, 110);
        CHECK(seq.clock_step > 0);
        next_event = x1_SsdSeqFuncTrap[0x9d - 0x80](&seq, NULL, next_event);
        CHECK(next_event == tempo_events + 2);
        CHECK_INT(seq.tempo.value, 115 << 16);
        CHECK_INT(seq.tempo.parts.integer, 115);
    }

    /* Wave effect playback must reject sample_index == sample_count (off-by-one). */
    x1_SsdSetWaveTransCallback(NULL, NULL);
    bank_id = send_wave_bank(wave_file, wave_size);
    x1_SsdResetFuncErrorCode();
    x1_sound_hw_lock();
    x1_ssd_SsdPlayWaveNormal(((unsigned int)bank_id << 16) | 24, 1);
    x1_sound_hw_unlock();
    CHECK_INT(x1_SsdWork.errors.function_code, (signed char)SSD_ERROR_BAD_EFFECT_SAMPLE);

    driver_stop(bank);
}

static void write_le(FILE *file, unsigned int value, int bytes) {
    while (bytes-- > 0) {
        fputc(value & 0xff, file);
        value >>= 8;
    }
}

static int write_wave_file(const char *path, const int16_t *samples, int frames) {
    FILE *file = fopen(path, "wb");
    int index;

    if (file == NULL)
        return -1;
    fwrite("RIFF", 1, 4, file);
    write_le(file, 36 + frames * 4, 4);
    fwrite("WAVEfmt ", 1, 8, file);
    write_le(file, 16, 4);
    write_le(file, 1, 2);
    write_le(file, 2, 2);
    write_le(file, ZA_OUTPUT_RATE, 4);
    write_le(file, ZA_OUTPUT_RATE * 4, 4);
    write_le(file, 4, 2);
    write_le(file, 16, 2);
    fwrite("data", 1, 4, file);
    write_le(file, frames * 4, 4);
    for (index = 0; index < frames * 2; index++)
        write_le(file, (uint16_t)samples[index], 2);
    return fclose(file);
}

int main(void) {
    ZpkPack *pack;
    unsigned char *wave_file;
    unsigned char *effect_file;
    size_t wave_size = 0;
    size_t effect_size = 0;
    RunResult first;
    RunResult second;
    int error = 0;
    int voices = 0;
    int voice;

    pack = zpk_open(PACK_PATH, &error);
    if (pack == NULL) {
        printf("skipped: no pack at %s\n", PACK_PATH);
        return 77;
    }
    wave_file = read_entry(pack, WAVE_BANK_KEY, &wave_size);
    effect_file = read_entry(pack, EFFECT_KEY, &effect_size);
    zpk_close(pack);
    if (wave_file == NULL || effect_file == NULL) {
        printf("skipped: the pack has no %s or no %s\n", WAVE_BANK_KEY, EFFECT_KEY);
        return 77;
    }
    CHECK_INT(zmem_reserve((size_t)64 << 20), Z_OK);

    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    run_effect(wave_file, wave_size, effect_file, effect_size, 1, &first);
    run_effect(wave_file, wave_size, effect_file, effect_size, 0, &second);

    /* 2 seconds at 500 ticks per second. */
    CHECK_INT(first.ticks, X1_SOUND_HW_TICK_RATE * SECONDS);
    CHECK_INT(second.ticks, first.ticks);
    CHECK(first.keyed_voices != 0);
    CHECK(first.peak_envelope > 0);
    CHECK(first.magnitude > 100000);
    CHECK_INT(second.keyed_voices, first.keyed_voices);
    CHECK_INT(second.magnitude, first.magnitude);
    CHECK(first.samples != NULL && second.samples != NULL &&
          memcmp(first.samples, second.samples, TOTAL_FRAMES * 2 * sizeof(int16_t)) == 0);
    for (voice = 0; voice < X1_SOUND_HW_VOICES; voice++)
        voices += (int)((first.keyed_voices >> voice) & 1);
    printf("effect 0x%08x: %u ticks, %d voices keyed on (mask 0x%012llx), peak envelope 0x%04x, magnitude %lld, "
           "two runs %s\n",
           first.effect_id, first.ticks, voices, (unsigned long long)first.keyed_voices, first.peak_envelope,
           first.magnitude,
           first.samples != NULL && second.samples != NULL &&
                   memcmp(first.samples, second.samples, TOTAL_FRAMES * 2 * sizeof(int16_t)) == 0
               ? "identical"
               : "DIFFERENT");
    mkdir(ZOHAR_TEST_OUTPUT_DIR, 0755);
    if (first.samples != NULL && write_wave_file(OUTPUT_PATH, first.samples, TOTAL_FRAMES) == 0)
        printf("wrote %s\n", OUTPUT_PATH);

    run_voice_allocation(wave_file, wave_size);
    run_stream();
    run_pcm_stream();
    run_regression_checks(wave_file, wave_size);

    free(first.samples);
    free(second.samples);
    free(wave_file);
    free(effect_file);
    zmem_release();
    if (failures != 0) {
        printf("%d checks failed\n", failures);
        return 1;
    }
    printf("test_x1_sound: all checks passed\n");
    return 0;
}
