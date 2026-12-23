/* The sound driver's hardware requests on the base's voice bank. See x1_sound_hw.h for the
 * meaning of each request and where it goes. */
#include "x1_sound_hw.h"

#include "zohar/za_dev.h"
#include "zohar/zmem.h"

#include <string.h>

#define BLOCK_BYTES 1024
#define BLOCK_SIDE_BYTES 512
#define BLOCK_FRAMES 256
/* The address interrupt uses the slot of the second core, as the driver did. */
#define ADDRESS_SLOT 1
/* The block input is the first stream of the bank. The second stays free for movies. */
#define BLOCK_STREAM 0

typedef struct SoundHw {
    ZaBank *bank;
    ZaDevice *device;
    ZmemScope *scope;
    bool owns_bank;

    /* What the driver wrote last, for the requests that read a value back. */
    uint16_t envelope1[X1_SOUND_HW_VOICES];
    uint16_t envelope2[X1_SOUND_HW_VOICES];
    uint32_t noise[X1_SOUND_HW_CORES];
    uint32_t pitch_modulation[X1_SOUND_HW_CORES];
    uint32_t reverb_send[X1_SOUND_HW_CORES];
    uint32_t dry[X1_SOUND_HW_CORES];
    X1SoundReverb reverb[X1_SOUND_HW_CORES];

    void (*tick)(void *user);
    void *tick_user;

    void (*address_handler)(void *user);
    void *address_user;
    uint32_t address;
    bool address_enabled;

    void (*block_handler)(void *user);
    void *block_user;
    const uint8_t *block_buffer;
    int block_bytes;
    int block_position; /* byte offset of the block being played */
    int block_frame;    /* frame inside that block, 0 to 255 */

    /* Key-ons since the start, for the sound probe: all of them, and those of voices whose
     * volume words were not both 0. */
    unsigned int key_ons;
    unsigned int key_ons_with_volume;

    int stream_group; /* the mix group of the stream voices keyed on from now (x1_sound_hw_stream_group) */
} SoundHw;

static SoundHw hw;

static bool voice_valid(int voice) {
    return hw.bank != NULL && voice >= 0 && voice < X1_SOUND_HW_VOICES;
}

static bool core_valid(int core) {
    return hw.bank != NULL && core >= 0 && core < X1_SOUND_HW_CORES;
}

/* ---- Start and stop ---- */

static void reset_state(void) {
    int core;

    memset(&hw, 0, sizeof(hw));
    hw.stream_group = ZA_GROUP_VOICES;
    /* A new bank has every voice in the dry mix and nothing else switched on. */
    for (core = 0; core < X1_SOUND_HW_CORES; core++)
        hw.dry[core] = 0xffffff;
}

int x1_sound_hw_start_with_bank(ZaBank *bank) {
    if (bank == NULL)
        return -1;
    if (hw.bank != NULL)
        x1_sound_hw_stop();
    reset_state();
    hw.bank = bank;
    za_pcm_stream_set_group(bank, BLOCK_STREAM, ZA_GROUP_VOICES);
    hw.scope = zmem_scope_open(ZMEM_PROCESS, "x1 sound driver");
    return 0;
}

int x1_sound_hw_start(void) {
    ZaBank *bank = za_bank_create(ZA_SOUND_MEMORY_SIZE, X1_SOUND_HW_VOICES);
    int result;

    if (bank == NULL)
        return -1;
    result = x1_sound_hw_start_with_bank(bank);
    if (result != 0) {
        za_bank_destroy(bank);
        return result;
    }
    hw.owns_bank = true;
    hw.device = za_dev_open(bank);
    return 0;
}

void x1_sound_hw_stop(void) {
    if (hw.bank == NULL)
        return;
    za_lock(hw.bank);
    za_bank_set_tick(hw.bank, 0, NULL, NULL);
    za_bank_set_address_callback(hw.bank, ADDRESS_SLOT, 0, NULL, NULL);
    za_pcm_stream_set_pull(hw.bank, BLOCK_STREAM, NULL, NULL);
    za_unlock(hw.bank);
    if (hw.device != NULL)
        za_dev_close(hw.device);
    if (hw.owns_bank)
        za_bank_destroy(hw.bank);
    if (hw.scope != NULL)
        zmem_scope_close(hw.scope);
    reset_state();
}

ZaBank *x1_sound_hw_bank(void) {
    return hw.bank;
}

void x1_sound_hw_lock(void) {
    if (hw.bank != NULL)
        za_lock(hw.bank);
}

void x1_sound_hw_unlock(void) {
    if (hw.bank != NULL)
        za_unlock(hw.bank);
}

void *x1_sound_hw_alloc(unsigned int size) {
    if (hw.scope == NULL)
        return NULL;
    return zmem_alloc(hw.scope, size, 16, "sound driver");
}

void x1_sound_hw_free(void *memory) {
    if (memory != NULL)
        zmem_free(memory);
}

/* ---- Voices ---- */

void x1_sound_hw_voice_group(int voice, int group) {
    if (voice_valid(voice))
        za_voice_set_group(hw.bank, voice, group);
}

void x1_sound_hw_stream_group(int group) {
    hw.stream_group = group;
}

int x1_sound_hw_stream_group_get(void) {
    return hw.stream_group;
}

void x1_sound_hw_voice_volume(int voice, int left, int right) {
    ZaVoiceParams params;

    if (!voice_valid(voice))
        return;
    memset(&params, 0, sizeof(params));
    params.volume_left = (int16_t)left;
    params.volume_right = (int16_t)right;
    za_voice_set(hw.bank, voice, &params, ZA_VOICE_VOLUME_LEFT | ZA_VOICE_VOLUME_RIGHT);
}

void x1_sound_hw_voice_pitch(int voice, int pitch) {
    ZaVoiceParams params;

    if (!voice_valid(voice))
        return;
    memset(&params, 0, sizeof(params));
    params.pitch = (uint16_t)pitch;
    za_voice_set(hw.bank, voice, &params, ZA_VOICE_PITCH);
}

void x1_sound_hw_voice_envelope1(int voice, int word) {
    ZaVoiceParams params;

    if (!voice_valid(voice))
        return;
    memset(&params, 0, sizeof(params));
    params.envelope1 = (uint16_t)word;
    hw.envelope1[voice] = (uint16_t)word;
    za_voice_set(hw.bank, voice, &params, ZA_VOICE_ENVELOPE1);
}

void x1_sound_hw_voice_envelope2(int voice, int word) {
    ZaVoiceParams params;

    if (!voice_valid(voice))
        return;
    memset(&params, 0, sizeof(params));
    params.envelope2 = (uint16_t)word;
    hw.envelope2[voice] = (uint16_t)word;
    za_voice_set(hw.bank, voice, &params, ZA_VOICE_ENVELOPE2);
}

int x1_sound_hw_voice_envelope1_read(int voice) {
    return voice_valid(voice) ? hw.envelope1[voice] : 0;
}

int x1_sound_hw_voice_envelope2_read(int voice) {
    return voice_valid(voice) ? hw.envelope2[voice] : 0;
}

void x1_sound_hw_voice_start_address(int voice, unsigned int address) {
    ZaVoiceParams params;

    if (!voice_valid(voice))
        return;
    memset(&params, 0, sizeof(params));
    params.sample_start = address;
    za_voice_set(hw.bank, voice, &params, ZA_VOICE_SAMPLE_START);
}

void x1_sound_hw_voice_loop_address(int voice, unsigned int address) {
    ZaVoiceParams params;

    if (!voice_valid(voice))
        return;
    memset(&params, 0, sizeof(params));
    params.loop_start = address;
    za_voice_set(hw.bank, voice, &params, ZA_VOICE_LOOP_START);
}

int x1_sound_hw_voice_level(int voice) {
    return voice_valid(voice) ? za_voice_envelope(hw.bank, voice) : 0;
}

/* ---- Cores ---- */

static uint64_t core_mask(int core, unsigned int mask) {
    return (uint64_t)(mask & 0xffffff) << (core * X1_SOUND_HW_CORE_VOICES);
}

void x1_sound_hw_key_on(int core, unsigned int mask) {
    int n;

    if (!core_valid(core))
        return;
    for (n = 0; n < X1_SOUND_HW_CORE_VOICES; n++) {
        ZaVoiceInfo info;

        if (!(mask & (1u << n)))
            continue;
        za_voice_info(hw.bank, core * X1_SOUND_HW_CORE_VOICES + n, &info);
        hw.key_ons++;
        if (info.volume_left != 0 || info.volume_right != 0)
            hw.key_ons_with_volume++;
    }
    za_voice_key(hw.bank, core_mask(core, mask), 0);
}

void x1_sound_hw_key_on_counts(unsigned int *all, unsigned int *with_volume) {
    *all = hw.key_ons;
    *with_volume = hw.key_ons_with_volume;
}

unsigned long x1_sound_hw_keyed_voices(void) {
    return hw.key_ons;
}

void x1_sound_hw_key_off(int core, unsigned int mask) {
    if (core_valid(core))
        za_voice_key(hw.bank, 0, core_mask(core, mask));
}

static void write_switches(int core) {
    za_core_switches(hw.bank, core, hw.noise[core], hw.pitch_modulation[core], hw.reverb_send[core], hw.dry[core]);
}

void x1_sound_hw_pitch_modulation(int core, unsigned int mask) {
    if (!core_valid(core))
        return;
    hw.pitch_modulation[core] = mask & 0xffffff;
    write_switches(core);
}

void x1_sound_hw_noise(int core, unsigned int mask) {
    if (!core_valid(core))
        return;
    hw.noise[core] = mask & 0xffffff;
    write_switches(core);
}

void x1_sound_hw_reverb_send(int core, unsigned int mask) {
    if (!core_valid(core))
        return;
    hw.reverb_send[core] = mask & 0xffffff;
    write_switches(core);
}

void x1_sound_hw_dry(int core, unsigned int mask) {
    if (!core_valid(core))
        return;
    hw.dry[core] = mask & 0xffffff;
    write_switches(core);
}

void x1_sound_hw_master_volume(int core, int left, int right) {
    if (core_valid(core))
        za_core_volume(hw.bank, core, (int16_t)(left & 0x7fff), (int16_t)(right & 0x7fff));
}

void x1_sound_hw_input_volume(int core, int left, int right) {
    if (core_valid(core))
        za_core_input_volume(hw.bank, core, (int16_t)left, (int16_t)right);
}

/* ---- Reverb ---- */

void x1_sound_hw_reverb_read(int core, X1SoundReverb *out) {
    if (core_valid(core))
        *out = hw.reverb[core];
    else
        memset(out, 0, sizeof(*out));
}

void x1_sound_hw_reverb_write(int core, const X1SoundReverb *reverb) {
    ZaReverbParams params;

    if (!core_valid(core))
        return;
    hw.reverb[core] = *reverb;
    params.type = reverb->mode >= 0 && reverb->mode < ZA_REVERB_TYPE_COUNT ? reverb->mode : ZA_REVERB_OFF;
    params.depth_left = reverb->depth_left;
    params.depth_right = reverb->depth_right;
    params.delay = reverb->delay;
    params.feedback = reverb->feedback;
    za_reverb_set(hw.bank, core, &params);
}

void x1_sound_hw_reverb_enable(int core, int enabled) {
    if (core_valid(core))
        za_reverb_enable(hw.bank, core, enabled != 0);
}

/* ---- Sound memory ---- */

void x1_sound_hw_write(unsigned int address, const void *data, unsigned int size) {
    if (hw.bank != NULL && data != NULL && size != 0)
        za_bank_write(hw.bank, address, data, size);
}

void x1_sound_hw_read(unsigned int address, void *out, unsigned int size) {
    if (hw.bank != NULL && out != NULL && size != 0)
        za_bank_read(hw.bank, address, out, size);
}

/* ---- Tick ---- */

void x1_sound_hw_tick_set(void (*tick)(void *user), void *user) {
    hw.tick = tick;
    hw.tick_user = user;
    x1_sound_hw_tick_run(tick != NULL);
}

void x1_sound_hw_tick_run(int run) {
    if (hw.bank == NULL)
        return;
    if (run && hw.tick != NULL)
        za_bank_set_tick(hw.bank, X1_SOUND_HW_TICK_FRAMES, hw.tick, hw.tick_user);
    else
        za_bank_set_tick(hw.bank, 0, NULL, NULL);
}

/* ---- Interrupt at a sound memory address ---- */

static void address_reached(void *user) {
    if (hw.address_enabled && hw.address_handler != NULL)
        hw.address_handler(hw.address_user);
}

static void address_apply(void) {
    if (hw.bank == NULL)
        return;
    if (hw.address_enabled && hw.address_handler != NULL)
        za_bank_set_address_callback(hw.bank, ADDRESS_SLOT, hw.address, address_reached, NULL);
    else
        za_bank_set_address_callback(hw.bank, ADDRESS_SLOT, 0, NULL, NULL);
}

void x1_sound_hw_address_handler(void (*handler)(void *user), void *user) {
    x1_sound_hw_lock();
    hw.address_handler = handler;
    hw.address_user = user;
    address_apply();
    x1_sound_hw_unlock();
}

void x1_sound_hw_address_set(unsigned int address) {
    x1_sound_hw_lock();
    hw.address = address;
    address_apply();
    x1_sound_hw_unlock();
}

void x1_sound_hw_address_enable(int enabled) {
    x1_sound_hw_lock();
    hw.address_enabled = enabled != 0;
    address_apply();
    x1_sound_hw_unlock();
}

/* ---- Block input ---- */

static int16_t block_sample(const uint8_t *bytes) {
    return (int16_t)(uint16_t)(bytes[0] | (bytes[1] << 8));
}

/* Called by the bank for the frames it mixes next. Runs with the bank's mutex held. */
static int block_pull(void *user, int16_t *stereo_out, int frames) {
    int produced = 0;
    int half_bytes;

    if (hw.block_buffer == NULL || hw.block_bytes < BLOCK_BYTES)
        return 0;
    half_bytes = hw.block_bytes / 2;
    while (produced < frames && hw.block_buffer != NULL) {
        const uint8_t *block = hw.block_buffer + hw.block_position;

        stereo_out[produced * 2] = block_sample(block + hw.block_frame * 2);
        stereo_out[produced * 2 + 1] = block_sample(block + BLOCK_SIDE_BYTES + hw.block_frame * 2);
        produced++;
        if (++hw.block_frame == BLOCK_FRAMES) {
            int before = hw.block_position >= half_bytes;
            int after;

            hw.block_frame = 0;
            hw.block_position += BLOCK_BYTES;
            if (hw.block_position + BLOCK_BYTES > hw.block_bytes)
                hw.block_position = 0;
            after = hw.block_position >= half_bytes;
            /* The half that was just played is free for new data. */
            if (before != after && hw.block_handler != NULL)
                hw.block_handler(hw.block_user);
        }
    }
    return produced;
}

void x1_sound_hw_block_handler(void (*handler)(void *user), void *user) {
    x1_sound_hw_lock();
    hw.block_handler = handler;
    hw.block_user = user;
    x1_sound_hw_unlock();
}

void x1_sound_hw_block_start(const void *buffer, int bytes) {
    if (hw.bank == NULL)
        return;
    x1_sound_hw_lock();
    hw.block_buffer = buffer;
    hw.block_bytes = bytes;
    hw.block_position = 0;
    hw.block_frame = 0;
    za_pcm_stream_set_pull(hw.bank, BLOCK_STREAM, buffer != NULL ? block_pull : NULL, NULL);
    x1_sound_hw_unlock();
}

void x1_sound_hw_block_stop(void) {
    if (hw.bank == NULL)
        return;
    x1_sound_hw_lock();
    hw.block_buffer = NULL;
    hw.block_bytes = 0;
    za_pcm_stream_set_pull(hw.bank, BLOCK_STREAM, NULL, NULL);
    x1_sound_hw_unlock();
}

int x1_sound_hw_block_half(void) {
    return hw.block_bytes > 0 && hw.block_position >= hw.block_bytes / 2;
}

void x1_sound_hw_block_volume(int left, int right) {
    if (hw.bank != NULL)
        za_pcm_stream_set_volume(hw.bank, BLOCK_STREAM, left, right);
}
