/* The game's sound module on the sound driver, against the converted pack.
 *
 * What the control thread does at boot: start the sound, load the effect bank REGIST into
 * bank 0, read the wave bank REGIST2 and send it. Then sound effects of the title screen
 * through the per-frame queue and directly, a music sequence when the pack has one, a
 * stream fed by hand through the stream calls, and a stream from a file of the pack through
 * the module's own stream functions. The test renders the voice bank itself, 480 frames per
 * simulated game frame.
 *
 * The expected values come from the original code of main/xgl_sound.c and of the driver
 * calls it makes:
 *   - a driver call is complete when it returns: SsdGetResultValue is 0 after a call that
 *     reports a value and 1 after one that does not, never negative
 *   - SsdAddWaveData returns the bank id of the file's header, and SsdSpuDmaCompleted(0) is
 *     0 after it
 *   - xglSoundLoadSwd returns the file size rounded up to 2048 bytes
 *   - an effect queued with xglSoundEffectNormalID starts when the queue is handed over
 *
 * Exit code 77 means that the pack is not there and the test was skipped. The boot sounds
 * are written to a wave file outside the repository for listening. */
#include "main/ssd_1.h"
#include "main/ssd_2.h"
#include "main/ssd_3.h"
#include "main/ssd_init.h"
#include "main/xgl_cd.h"
#include "main/xgl_sound.h"
#include "ssd/ssd_init.h"
#include "x1_files.h"
#include "x1_sound_hw.h"
#include "zohar/zfs.h"
#include "zohar/zmem.h"
#include "x1_test_data.h"

#undef printf

#define PACK_PATH X1_TEST_MAIN_PACK
#define OUTPUT_PATH X1_TEST_OUTPUT("x1_boot_sound.wav")
#define MUSIC_NAME "Umnmode"
#define MUSIC_FILE "data\\sound\\smd\\Umnmode.SMD"
#define STREAM_FILE "data\\yajima\\gameover.vds"

#define FRAME_FRAMES 480
#define GAME_FRAMES_PER_SECOND (ZA_OUTPUT_RATE / FRAME_FRAMES)
#define SECONDS 3
#define GAME_FRAMES (SECONDS * GAME_FRAMES_PER_SECOND)
#define TOTAL_FRAMES (GAME_FRAMES * FRAME_FRAMES)
#define WORK_BYTES (16 << 20)
#define SECTOR 2048

/* Functions of the ported files that no shared header declares. */
void x1_xglSoundInitial(void);
void x1_xglSoundReset(void);
void x1_xglSendSePacket(void);
void x1_xglSoundLoadEffect(const char *file_name, void *buffer, int bank);
int x1_xglSoundLoadSwd(const char *file_name, void *buffer);
void x1_xglSoundLoadRequestSmd(const char *file_name, void *buffer);
void x1_xglSoundEffectStopDirect(int soundEffectId);
void x1_xglSoundSequenceStop(void);
void x1_xglSoundStreamOpenPcm(int stream, const char *source);

/* ---- Stand-ins for game symbols of files that this test does not link ---- */
unsigned char x1_PadData[0x68];
unsigned char *x1_WorkEnd;
struct {
    unsigned char unmodeled_00[4];
    void *player;
} x1_GameLoopState;
static unsigned int random_state;
static int debug_prints;

/* The entries of the game's threads, which the thread module names. No thread runs here. */
void x1_xglRenderEntry(void) {}
void x1_xglStudioEntry(void) {}
void x1_ControlEntry(void) {}

/* The game's random numbers come from main/xgl_2.c. A fixed sequence stands in. */
unsigned short x1_xglSRand(void) {
    random_state = random_state * 1103515245u + 12345u;
    return (unsigned short)(random_state >> 16);
}

int x1_F2I(float value) {
    return (int)value;
}

void x1_xglFontDebugPrintf(int x, int y, const char *format, ...) {
    debug_prints++;
}

/* ---- Checks ---- */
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

static unsigned int read_u16(const unsigned char *bytes) {
    return bytes[0] | (bytes[1] << 8);
}

static unsigned int read_u32(const unsigned char *bytes) {
    return bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | ((unsigned int)bytes[3] << 24);
}

static long long magnitude(const int16_t *samples, int count) {
    long long sum = 0;
    int index;

    for (index = 0; index < count; index++)
        sum += samples[index] < 0 ? -samples[index] : samples[index];
    return sum;
}

static uint64_t active_voices(ZaBank *bank) {
    uint64_t mask = 0;
    int voice;

    for (voice = 0; voice < X1_SOUND_HW_VOICES; voice++) {
        ZaVoiceInfo info;

        za_voice_info(bank, voice, &info);
        if (info.active)
            mask |= (uint64_t)1 << voice;
    }
    return mask;
}

/* A new voice bank under the hardware layer and the game's sound start on it. */
static ZaBank *sound_start(void) {
    ZaBank *bank = za_bank_create(ZA_SOUND_MEMORY_SIZE, X1_SOUND_HW_VOICES);
    int bank_index;
    int value = -1;

    CHECK(bank != NULL);
    CHECK_INT(x1_sound_hw_start_with_bank(bank), 0);
    memset(&x1_SsdWork, 0, sizeof(x1_SsdWork));
    random_state = 1;
    x1_xglSoundInitial();
    /* The bank of the test is kept, and the driver runs on it. */
    CHECK(x1_sound_hw_bank() == bank);
    CHECK(x1_SsdWork.flags & SSD_FLAG_INITIALIZED);
    CHECK(x1_SsdWork.effect_sequence != NULL);
    CHECK(x1_SsdGetResultValue(&value) >= 0);
    for (bank_index = 0; bank_index < SOUND_EFFECT_BANKS; bank_index++) {
        CHECK_INT(x1_SoundWork.effect_banks[bank_index].handle, SOUND_HANDLE_NONE);
        CHECK_INT(x1_SoundWork.effect_banks[bank_index].file_handle, SOUND_HANDLE_NONE);
    }
    CHECK_INT(x1_SoundWork.channels[0].sequence, SOUND_HANDLE_NONE);
    CHECK_INT(x1_SoundWork.packet_count, 0);
    CHECK_INT(x1_SoundWork.stream.playback.type, SOUND_STREAM_NONE);
    /* A second start changes nothing. */
    x1_SsdInit(0x40000);
    CHECK(x1_SsdWork.flags & SSD_FLAG_INITIALIZED);
    return bank;
}

static void sound_stop(ZaBank *bank) {
    x1_SsdQuit();
    CHECK_INT(x1_SsdWork.flags & SSD_FLAG_INITIALIZED, 0);
    /* Without the driver a call does nothing. */
    x1_SsdStopAllEffect();
    x1_sound_hw_stop();
    za_bank_destroy(bank);
}

/* The driver's answer to whether a wave bank or an effect file is loaded: its id, or -1. The
 * check functions return 0 and leave the answer in the reply, as the original's did. */
static int loaded_wave_bank(int id) {
    int value = -9;

    CHECK_INT(x1_SsdCheckWaveData(id), 0);
    CHECK_INT(x1_SsdGetResultValue(&value), 0);
    return value;
}

static int loaded_effect_file(int id) {
    int value = -9;

    CHECK_INT(x1_SsdCheckEffectData(id), 0);
    CHECK_INT(x1_SsdGetResultValue(&value), 0);
    return value;
}

typedef struct BootResult {
    int16_t *samples; /* TOTAL_FRAMES stereo frames */
    uint64_t voices;  /* voices seen active */
    unsigned int ticks;
    long long magnitude;
    long long effect_magnitude; /* the first 0.3 s, before the music */
    int effect_handle;
    int wave_id;
    int music;
    int music_handle;
} BootResult;

/* The boot sequence of the control thread and three seconds of sound. */
static void run_boot(int with_checks, BootResult *result) {
    ZaBank *bank = sound_start();
    unsigned char *work = x1_WorkEnd;
    RssdRpcResponse reply;
    unsigned char *memory;
    unsigned int body_size;
    unsigned int body_offset;
    unsigned int ticks_before;
    int value;
    int status;
    int size;
    int frame;

    /* x1_ControlEntry: the effect bank REGIST into bank 0. */
    x1_xglSoundLoadEffect("REGIST", work, 0);
    result->effect_handle = x1_SoundWork.effect_banks[0].handle;
    CHECK(x1_SoundWork.effect_banks[0].handle != SOUND_HANDLE_NONE);
    CHECK(x1_SoundWork.effect_banks[0].file_handle != SOUND_HANDLE_NONE);
    /* The buffer holds the effect file, read after the wave bank. */
    CHECK(memcmp(work, "seds", 4) == 0);
    CHECK_INT(x1_SoundWork.effect_banks[0].file_handle, read_u16(work + 0x0e));
    CHECK_INT(x1_SoundWork.effect_banks[0].handle, read_u16(work + 0x1c));
    CHECK_INT(loaded_wave_bank(x1_SoundWork.effect_banks[0].handle), x1_SoundWork.effect_banks[0].handle);
    CHECK_INT(loaded_effect_file(x1_SoundWork.effect_banks[0].file_handle), x1_SoundWork.effect_banks[0].file_handle);
    /* The last driver call was SsdAddEffectData, which reports the file id. */
    value = -1;
    CHECK_INT(x1_SsdGetResultValue(&value), 0);
    CHECK_INT(value, x1_SoundWork.effect_banks[0].file_handle);

    /* x1_ControlEntry: the wave bank REGIST2, read and sent as it is. */
    size = x1_xglSoundLoadSwd("sed\\REGIST2", work);
    CHECK(size > 0);
    CHECK_INT(size % SECTOR, 0);
    CHECK_INT(size, x1_xglCdGetFileSize("data\\sound\\sed\\REGIST2.SWD") + SECTOR - 1 & -SECTOR);
    CHECK(memcmp(work, "swdm", 4) == 0);
    result->wave_id = x1_SsdAddWaveData(work, 0, 0);
    CHECK_INT(result->wave_id, read_u16(work + 0x12));
    CHECK_INT(x1_SsdSpuDmaCompleted(0), 0);
    value = -1;
    CHECK_INT(x1_SsdGetResultValue(&value), 0);
    CHECK_INT(value, result->wave_id);
    CHECK_INT(x1_SsdGetResultParam(&reply), 0);
    CHECK_INT(reply.value, result->wave_id);
    body_size = read_u32(work + 0x24);
    body_offset = read_u32(work + 0x28);
    CHECK_INT(reply.arguments[2], body_size);
    if (with_checks && reply.arguments[0] != 0) {
        /* The whole body is in the sound memory, also the part after the first 64 KiB. */
        memory = malloc(body_size);
        za_bank_read(bank, (uint32_t)reply.arguments[1], memory, body_size);
        CHECK(memcmp(memory, work + body_offset, body_size) == 0);
        free(memory);
        printf("wave bank 0x%04x: %u bytes at 0x%06x of the sound memory, sent in %u pieces\n", result->wave_id,
               body_size, (unsigned int)reply.arguments[1],
               (read_u32(work + 8) + RSSD_TRANSFER_MAX - 1) / RSSD_TRANSFER_MAX);
    }
    /* A bank that is loaded is reported by the driver and keeps its id. */
    CHECK_INT(x1_SsdAddWaveData(work, 0, 0), result->wave_id);
    /* A buffer without the file's tag is refused. */
    memset(work, 0, 64);
    CHECK_INT(x1_SsdAddWaveData(work, 0, 0), -1);

    /* The title screen's decide sound through the queue. It starts at the hand-over. */
    CHECK_INT(x1_xglSoundEffectCheckID(SE_DECIDE), 0);
    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
    CHECK_INT(x1_SoundWork.packet_count, 1);
    CHECK_INT(x1_SoundWork.packets[0].command, 0x70);
    CHECK_INT(x1_SoundWork.packets[0].arguments[0], (result->effect_handle << 16) + SE_DECIDE);
    CHECK_INT(x1_xglSoundEffectCheckID(SE_DECIDE), 0);
    CHECK_INT(active_voices(bank), 0);
    x1_xglSendSePacket();
    CHECK_INT(x1_SoundWork.packet_count, 0);
    CHECK_INT(x1_SoundWork.packets[0].command, 0);
    /* The hand-over is a call without a result. */
    CHECK_INT(x1_SsdGetResultValue(&value), 1);
    CHECK_INT(x1_xglSoundEffectCheckID(SE_DECIDE), 1);
    CHECK_INT(x1_xglSoundEffectCheckID(-1), 1);
    /* An effect of a bank that is not loaded is not queued. */
    x1_xglSoundEffectNormalID((5 << 16) + 1, 0);
    CHECK_INT(x1_SoundWork.packet_count, 0);

    result->music = x1_xglCdGetFileSize(MUSIC_FILE) > 0;
    result->samples = calloc(TOTAL_FRAMES * 2, sizeof(int16_t));
    result->voices = 0;
    ticks_before = x1_SsdWork.interrupt_count;
    for (frame = 0; frame < GAME_FRAMES; frame++) {
        if (frame == 10)
            x1_xglSoundEffectNormalDirect(SE_CURSOR);
        if (frame == 20)
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        if (frame == 30) {
            result->effect_magnitude = magnitude(result->samples, frame * FRAME_FRAMES * 2);
            if (result->music) {
                /* Music: the wave bank and the sequence of the same name into channel 0, started at once. */
                x1_xglSoundLoadRequestSmd(MUSIC_NAME, work);
                result->music_handle = x1_SoundWork.channels[0].sequence;
                CHECK(result->music_handle != SOUND_HANDLE_NONE);
                CHECK(memcmp(work, "smdm", 4) == 0);
                CHECK_INT(result->music_handle, read_u16(work + 0x0e));
                /* The last call was SsdStartSequence. */
                CHECK_INT(x1_SsdGetResultValue(&value), 1);
                status = x1_SsdGetSeqPlayStatus(result->music_handle);
                CHECK_INT(x1_SsdGetResultValue(&value), 0);
                CHECK_INT(value, status);
                CHECK_INT(status & 0xffff, 1);
            }
        }
        if (frame == 250 && result->music) {
            x1_xglSoundSequenceStop();
            CHECK_INT(x1_SsdGetSeqPlayStatus(result->music_handle) & 0xffff, 0);
        }
        x1_xglSendSePacket();
        za_bank_render(bank, result->samples + frame * FRAME_FRAMES * 2, FRAME_FRAMES);
        result->voices |= active_voices(bank);
    }
    result->ticks = x1_SsdWork.interrupt_count - ticks_before;
    result->magnitude = magnitude(result->samples, TOTAL_FRAMES * 2);
    CHECK_INT(za_bank_frames_rendered(bank), TOTAL_FRAMES);
    CHECK_INT(x1_SsdWork.errors.sequence_code, 0);

    /* Clearing a bank disposes of its effect file and its wave bank. */
    x1_xglSoundLoadEffect(0, 0, 0);
    CHECK_INT(x1_SoundWork.effect_banks[0].handle, SOUND_HANDLE_NONE);
    CHECK_INT(x1_SoundWork.effect_banks[0].file_handle, SOUND_HANDLE_NONE);
    CHECK_INT(loaded_wave_bank(result->effect_handle), -1);
    x1_xglSoundReset();
    CHECK_INT(x1_SoundWork.channels[0].sequence, SOUND_HANDLE_NONE);
    sound_stop(bank);
}

/* ---- A stream fed by hand ---- */

#define CHUNK_BYTES 4096
#define CHUNK_SLOTS 4
#define STREAM_CHUNKS 16

static unsigned char stream_chunks[STREAM_CHUNKS][CHUNK_BYTES];
static int stream_ends;
static int stream_end_channel = -1;
static int stream_end_argument;

/* A square wave as sample packets: filter 0, shift 4 or 5, nibbles +7 and -7. A chunk is
 * four blocks of 1024 bytes: left, right, left, right. */
static void make_stream_chunks(void) {
    int chunk;
    int block;
    int packet;
    int byte;

    for (chunk = 0; chunk < STREAM_CHUNKS; chunk++) {
        for (block = 0; block < 4; block++) {
            int side = block & 1;

            for (packet = 0; packet < 64; packet++) {
                unsigned char *out = stream_chunks[chunk] + block * 1024 + packet * 16;

                out[0] = side == 0 ? 0x04 : 0x05;
                out[1] = 0;
                for (byte = 2; byte < 16; byte++)
                    out[byte] = ((packet + byte / (4 + side * 3)) & 1) ? 0x77 : 0x99;
            }
        }
    }
}

static void stream_ended(int channel, void *argument) {
    int *value = argument;

    stream_ends++;
    stream_end_channel = channel;
    *value = 1;
}

/* The stream calls as xglSoundStreamMain makes them: ask for the status, queue a chunk when
 * a ring slot is free. The driver's stream takes the chunks from the ring inside the mix. */
static void run_stream_ring(void) {
    ZaBank *bank = sound_start();
    int16_t samples[FRAME_FRAMES * 2];
    long long left = 0;
    long long right = 0;
    int status = 0;
    int sent = 0;
    int frame;
    int index;
    int least_free = CHUNK_SLOTS;

    make_stream_chunks();
    stream_ends = 0;
    /* No stream is open. */
    x1_SsdGetVagStreamStatusStereo();
    CHECK_INT(x1_SsdGetResultValue(&status), 0);
    CHECK_INT(status, -1);

    x1_SsdSetStreamEndCallback(stream_ended, &stream_end_argument);
    x1_SsdInitVagStreamStereo(CHUNK_BYTES, CHUNK_SLOTS);
    CHECK_INT(x1_SsdGetResultValue(&status), 1);
    x1_SsdPlayVagStream(SOUND_VOLUME_MAX, 0, 0x1000);
    x1_SsdGetVagStreamStatusStereo();
    CHECK_INT(x1_SsdGetResultValue(&status), 0);
    /* Playing, nothing queued, four free slots. */
    CHECK_INT(status, (CHUNK_SLOTS << 8) | 1);
    /* The ring takes four chunks and no fifth. */
    for (index = 0; index < CHUNK_SLOTS + 1; index++)
        x1_SsdSetVagStreamDataStereo(0, stream_chunks[index], CHUNK_BYTES);
    x1_SsdGetVagStreamStatusStereo();
    x1_SsdGetResultValue(&status);
    CHECK_INT(status, 3);
    sent = CHUNK_SLOTS;

    for (frame = 0; frame < 2 * GAME_FRAMES_PER_SECOND; frame++) {
        x1_SsdGetVagStreamStatusStereo();
        x1_SsdGetResultValue(&status);
        if ((status >> 8) < least_free)
            least_free = status >> 8;
        if ((status >> 8) != 0 && sent < STREAM_CHUNKS) {
            x1_SsdSetVagStreamDataStereo(0, stream_chunks[sent], CHUNK_BYTES);
            sent++;
        }
        x1_xglSendSePacket();
        za_bank_render(bank, samples, FRAME_FRAMES);
        for (index = 0; index < FRAME_FRAMES; index++) {
            left += samples[index * 2] < 0 ? -samples[index * 2] : samples[index * 2];
            right += samples[index * 2 + 1] < 0 ? -samples[index * 2 + 1] : samples[index * 2 + 1];
        }
    }
    /* 16 chunks of 3584 frames are 1.2 seconds: all were taken, and the ring ran empty. One
     * end notification came for channel 0, delivered by the per-frame hand-over. */
    CHECK_INT(sent, STREAM_CHUNKS);
    CHECK_INT(least_free, 0);
    x1_SsdGetVagStreamStatusStereo();
    x1_SsdGetResultValue(&status);
    CHECK_INT(status, (CHUNK_SLOTS << 8) | 1);
    CHECK_INT(stream_ends, 1);
    CHECK_INT(stream_end_channel, 0);
    CHECK_INT(stream_end_argument, 1);
    CHECK(left > 100000);
    CHECK(right > 100000);
    CHECK(x1_SsdWork.irq_interrupt_count >= 2 * STREAM_CHUNKS);
    printf("stream by hand: %d chunks, %u address interrupts, magnitude left %lld right %lld, %d end notification\n",
           sent, x1_SsdWork.irq_interrupt_count, left, right, stream_ends);

    x1_SsdStopVagStream(0);
    x1_SsdDisposeVagStream();
    x1_SsdGetVagStreamStatusStereo();
    x1_SsdGetResultValue(&status);
    CHECK_INT(status, -1);
    za_bank_render(bank, samples, FRAME_FRAMES);
    za_bank_render(bank, samples, FRAME_FRAMES);
    CHECK_INT(magnitude(samples, FRAME_FRAMES * 2), 0);
    x1_SsdSetStreamEndCallback(NULL, NULL);
    sound_stop(bank);
}

/* ---- A stream from a file ---- */

/* The module's own stream: opened on a file of the pack, fed once per frame by
 * xglSoundStreamMain. The file layer's service thread refills the stream's ring on each of
 * its turns. Here the test takes that turn itself. */
static void run_file_stream(void) {
    ZaBank *bank;
    int16_t samples[FRAME_FRAMES * 2];
    long long sum = 0;
    int file_size = x1_xglCdGetFileSize(STREAM_FILE);
    int fed = 0;
    int waited = 0;
    int ended = 0;
    int frame;

    if (file_size <= 0) {
        printf("stream from a file: skipped, the pack has no %s\n", STREAM_FILE);
        return;
    }
    bank = sound_start();
    debug_prints = 0;
    x1_xglSoundStreamOpenVagStereoParam(0, STREAM_FILE, 0x1000, SOUND_VOLUME_MAX);
    CHECK_INT(x1_SoundWork.stream.playback.type, SOUND_STREAM_VAG_STEREO);
    CHECK_INT(x1_SoundWork.stream.cd.file_byte_count, file_size);
    for (frame = 0; frame < 2 * GAME_FRAMES_PER_SECOND; frame++) {
        int status;

        x1_xglCdStreamReadRingCore(&x1_SoundWork.stream.cd);
        status = x1_xglSoundStreamMain();
        if (status == 1)
            fed++;
        else if (status == 0)
            waited++;
        else
            ended++;
        x1_xglSendSePacket();
        za_bank_render(bank, samples, FRAME_FRAMES);
        sum += magnitude(samples, FRAME_FRAMES * 2);
    }
    /* Two seconds at 3584 frames per chunk are 26 chunks, and 4 more fill the ring. */
    CHECK(fed >= 26 && fed <= 31);
    CHECK_INT(ended, 0);
    CHECK_INT(fed + waited, 2 * GAME_FRAMES_PER_SECOND);
    CHECK_INT(debug_prints, 2 * GAME_FRAMES_PER_SECOND);
    CHECK(sum > 100000);
    CHECK(active_voices(bank) & ((uint64_t)3 << 44));
    printf("stream from %s: %d bytes, %d chunks fed in 2 seconds, magnitude %lld\n", STREAM_FILE, file_size, fed, sum);
    x1_xglSoundStreamStop(0);
    CHECK_INT(x1_SoundWork.stream.playback.type, SOUND_STREAM_NONE);
    CHECK_INT(x1_SoundWork.stream.cd.descriptor, -1);
    CHECK_INT(x1_xglSoundStreamMain(), -1);
    za_bank_render(bank, samples, FRAME_FRAMES);
    za_bank_render(bank, samples, FRAME_FRAMES);
    CHECK_INT(magnitude(samples, FRAME_FRAMES * 2), 0);
    sound_stop(bank);
}

/* Streams of <= 8 KiB, 8..16 KiB, and > 16 KiB must all play completely without being wiped
 * to silence by ring wrap-around, then pad with silence and stop cleanly. */
static void run_short_streams(ZfsSystem *original_files) {
    static const int sizes[] = {4096, 8192, 12288, 16384, 20480};
    long long sums[5] = {0, 0, 0, 0, 0};
    const char *key = "short_stream.vds";
    const char *path = X1_TEST_OUTPUT("x1_short_stream.vds");
    int case_index;

    make_stream_chunks();
    mkdir(ZOHAR_TEST_OUTPUT_DIR, 0755);
    for (case_index = 0; case_index < 5; case_index++) {
        ZfsSystem *short_fs;
        ZaBank *bank;
        FILE *out;
        int16_t samples[FRAME_FRAMES * 2];
        long long sum = 0;
        int ended = 0;
        int frame;

        out = fopen(path, "wb");
        CHECK(out != NULL);
        if (out == NULL)
            continue;
        CHECK_INT(fwrite(stream_chunks, 1, (size_t)sizes[case_index], out), sizes[case_index]);
        fclose(out);

        short_fs = zfs_create(1);
        CHECK(short_fs != NULL);
        CHECK_INT(zfs_mount_files(short_fs, &key, &path, 1, 0), Z_OK);
        x1_files_set_system(short_fs);

        bank = sound_start();
        x1_xglSoundStreamOpenVagStereoParam(0, key, 0x1000, SOUND_VOLUME_MAX);
        CHECK_INT(x1_SoundWork.stream.playback.type, SOUND_STREAM_VAG_STEREO);
        for (frame = 0; frame < 3 * GAME_FRAMES_PER_SECOND; frame++) {
            int status;

            x1_xglCdStreamReadRingCore(&x1_SoundWork.stream.cd);
            status = x1_xglSoundStreamMain();
            x1_xglSendSePacket();
            za_bank_render(bank, samples, FRAME_FRAMES);
            sum += magnitude(samples, FRAME_FRAMES * 2);
            if (status == -1) {
                ended = 1;
                break;
            }
        }
        CHECK_INT(ended, 1);
        CHECK_INT(x1_SoundWork.stream.playback.type, SOUND_STREAM_NONE);
        CHECK(sum > 100000);
        sums[case_index] = sum;
        za_bank_render(bank, samples, FRAME_FRAMES);
        za_bank_render(bank, samples, FRAME_FRAMES);
        CHECK_INT(magnitude(samples, FRAME_FRAMES * 2), 0);
        sound_stop(bank);

        x1_files_set_system(original_files);
        zfs_destroy(short_fs);
        remove(path);
    }
    /* Longer streams must deliver more audio than shorter ones (chunks 2..3 were not wiped). */
    CHECK(sums[2] > sums[1]);
    CHECK(sums[3] > sums[2]);
    CHECK(sums[4] > sums[3]);
    printf("short streams: 4KiB=%lld 8KiB=%lld 12KiB=%lld 16KiB=%lld 20KiB=%lld\n", sums[0], sums[1], sums[2], sums[3],
           sums[4]);
}

/* Regression checks for stream teardown: quitting while a VAG stream is open must not crash,
 * and xglSoundStreamStop must dispose streams whose status low byte is already 0 so later
 * streams can open cleanly. */
static void run_stream_lifecycle_regressions(ZfsSystem *original_files) {
    const char *key = "lifecycle_stream.vds";
    const char *path = X1_TEST_OUTPUT("x1_lifecycle_stream.vds");
    ZfsSystem *temp_fs;
    ZaBank *bank;
    FILE *out;
    int status = 0;

    /* Calling x1_SsdQuit() while a VAG stream is open must dispose cleanly without crashing. */
    bank = sound_start();
    x1_SsdInitVagStreamStereo(CHUNK_BYTES, CHUNK_SLOTS);
    x1_SsdPlayVagStream(SOUND_VOLUME_MAX, 0, 0x1000);
    x1_SsdGetVagStreamStatusStereo();
    CHECK_INT(x1_SsdGetResultValue(&status), 0);
    CHECK_INT(status, (CHUNK_SLOTS << 8) | 1);
    sound_stop(bank);

    /* Calling x1_xglSoundStreamStop after status low byte is 0 must still dispose the stream
     * so subsequent VAG and PCM stream opens succeed. */
    make_stream_chunks();
    mkdir(ZOHAR_TEST_OUTPUT_DIR, 0755);
    out = fopen(path, "wb");
    CHECK(out != NULL);
    if (out == NULL)
        return;
    CHECK_INT(fwrite(stream_chunks, 1, 8192, out), 8192);
    fclose(out);

    temp_fs = zfs_create(1);
    CHECK(temp_fs != NULL);
    CHECK_INT(zfs_mount_files(temp_fs, &key, &path, 1, 0), Z_OK);
    x1_files_set_system(temp_fs);

    bank = sound_start();

    /* VAG stereo: stop underlying stream (status low byte -> 0), then xglSoundStreamStop. */
    x1_xglSoundStreamOpenVagStereoParam(0, key, 0x1000, SOUND_VOLUME_MAX);
    CHECK_INT(x1_SoundWork.stream.playback.type, SOUND_STREAM_VAG_STEREO);
    x1_SsdStopVagStream(0);
    x1_SsdGetVagStreamStatusStereo();
    CHECK_INT(x1_SsdGetResultValue(&status), 0);
    CHECK(status != -1);
    CHECK_INT(status & 0xff, 0);
    x1_xglSoundStreamStop(0);
    CHECK_INT(x1_SoundWork.stream.playback.type, SOUND_STREAM_NONE);
    x1_SsdGetVagStreamStatusStereo();
    CHECK_INT(x1_SsdGetResultValue(&status), 0);
    CHECK_INT(status, -1);

    /* Calling VAG volume setter after disposal through the game wrapper must not crash. */
    x1_SsdSetVagStreamVolume(-1, 64, 0);

    /* Subsequent VAG stereo open must succeed. */
    x1_xglSoundStreamOpenVagStereoParam(0, key, 0x1000, SOUND_VOLUME_MAX);
    x1_SsdGetVagStreamStatusStereo();
    CHECK_INT(x1_SsdGetResultValue(&status), 0);
    CHECK_INT(status & 0xff, 1);
    x1_xglSoundStreamStop(0);

    /* PCM: stop underlying stream (status low byte -> 0), then xglSoundStreamStop. */
    x1_xglSoundStreamOpenPcm(0, key);
    CHECK_INT(x1_SoundWork.stream.playback.type, SOUND_STREAM_PCM);
    x1_SsdStopPcmStream(0);
    x1_SsdGetPcmStreamStatus();
    CHECK_INT(x1_SsdGetResultValue(&status), 0);
    CHECK(status != -1);
    CHECK_INT(status & 0xff, 0);
    x1_xglSoundStreamStop(0);
    CHECK_INT(x1_SoundWork.stream.playback.type, SOUND_STREAM_NONE);
    x1_SsdGetPcmStreamStatus();
    CHECK_INT(x1_SsdGetResultValue(&status), 0);
    CHECK_INT(status, -1);

    /* Subsequent PCM open must succeed. */
    x1_xglSoundStreamOpenPcm(0, key);
    x1_SsdGetPcmStreamStatus();
    CHECK_INT(x1_SsdGetResultValue(&status), 0);
    CHECK_INT(status & 0xff, 1);
    x1_xglSoundStreamStop(0);

    sound_stop(bank);
    x1_files_set_system(original_files);
    zfs_destroy(temp_fs);
    remove(path);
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
    ZfsSystem *files;
    FILE *probe = fopen(PACK_PATH, "rb");
    BootResult first;
    BootResult second;
    int identical;
    int voices = 0;
    int voice;

    if (!probe) {
        printf("skipped: %s does not exist\n", PACK_PATH);
        return 77;
    }
    fclose(probe);
    files = zfs_create(2);
    if (!files || zfs_mount_pack(files, PACK_PATH, 0, 0) != 0) {
        printf("cannot mount %s\n", PACK_PATH);
        return 1;
    }
    CHECK_INT(zmem_reserve((size_t)64 << 20), Z_OK);
    x1_files_set_system(files);
    x1_xglCdInitial();
    x1_WorkEnd = malloc(WORK_BYTES);

    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    run_boot(1, &first);
    run_boot(0, &second);
    identical = first.samples != NULL && second.samples != NULL &&
                memcmp(first.samples, second.samples, TOTAL_FRAMES * 2 * sizeof(int16_t)) == 0;
    CHECK_INT(first.ticks, X1_SOUND_HW_TICK_RATE * SECONDS);
    CHECK(first.voices != 0);
    CHECK(first.effect_magnitude > 10000);
    CHECK(first.magnitude > first.effect_magnitude);
    CHECK_INT(second.voices, first.voices);
    CHECK_INT(second.magnitude, first.magnitude);
    CHECK(identical);
    for (voice = 0; voice < X1_SOUND_HW_VOICES; voice++)
        voices += (int)((first.voices >> voice) & 1);
    printf("boot: effect bank handle 0x%04x, wave bank 0x%04x, music %s", first.effect_handle, first.wave_id,
           first.music ? MUSIC_NAME : "none in the pack");
    if (first.music)
        printf(" (sequence 0x%04x)", first.music_handle);
    printf("\nboot: %u ticks, %d voices keyed on (mask 0x%012llx), magnitude %lld (effects alone %lld), two runs %s\n",
           first.ticks, voices, (unsigned long long)first.voices, first.magnitude, first.effect_magnitude,
           identical ? "identical" : "DIFFERENT");
    mkdir(ZOHAR_TEST_OUTPUT_DIR, 0755);
    if (first.samples != NULL && write_wave_file(OUTPUT_PATH, first.samples, TOTAL_FRAMES) == 0)
        printf("wrote %s\n", OUTPUT_PATH);

    run_stream_ring();
    run_file_stream();
    run_short_streams(files);
    run_stream_lifecycle_regressions(files);

    free(first.samples);
    free(second.samples);
    free(x1_WorkEnd);
    x1_files_set_system(NULL);
    zfs_destroy(files);
    zmem_release();
    printf("%d checks, %d failures\n", checks, failures);
    if (failures != 0)
        return 1;
    printf("test_x1_sound_game: all checks passed\n");
    return 0;
}
