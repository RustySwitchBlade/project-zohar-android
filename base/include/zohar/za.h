/* Audio voice bank: a native sample player with the voice model of the original
 * console's sound hardware. The game's sound driver sets voice parameters and
 * reads two values back (envelope level and end flags). The audio device pulls
 * mixed frames.
 *
 * Output is 48 kHz stereo, 16 bit, saturated. Up to 48 voices in two cores of 24.
 * Voice v belongs to core v / 24 and has bit v % 24 in that core's switch masks.
 *
 * Signal path, as on the hardware: the output of core 0 is the external input of core 1,
 * and the output of core 1 is the output of the bank. Each core sums its dry voices and,
 * for core 1, its external input scaled by the core's input volume and the PCM streams
 * scaled by their volumes, saturates the sum to 16 bits, adds its reverb output scaled by
 * the reverb depth (the reverb takes only the core's own voices that send to it), saturates
 * again and applies its master volume. The output of each core is a 16-bit signal. A voice
 * of core 0 therefore passes the master volume of core 0, the input volume of core 1 and
 * the master volume of core 1. Neither the external input nor the streams feed core 1's
 * reverb.
 *
 * Sample data is 4-bit ADPCM in 16-byte blocks of 28 samples, read from a sound
 * memory image owned by the bank. Addresses are byte offsets into that image and
 * wrap at its size.
 *
 * Pitch is 4.12 fixed point. 0x1000 consumes exactly one source sample per output
 * frame, so a sample recorded at 48 kHz plays at its natural speed with 0x1000 and
 * a sample recorded at 44.1 kHz needs 0x0EB3. A step above 0x3FFF (a pitch word, or a step
 * raised by pitch modulation) plays at 0x4000, as on the hardware.
 *
 * Mixing is pulled and deterministic: za_bank_render produces frames from the bank
 * state alone. The bank has no clock and starts no thread.
 *
 * Threads. Every function takes the bank's mutex for its own duration, so any
 * function may be called from any thread. The mutex is recursive. za_lock and
 * za_unlock hold it across a group of calls, which is how one driver call or one
 * driver tick becomes atomic against the mixer. Callbacks (tick, address, stream
 * pull) run on the thread that calls za_bank_render with the mutex held, and may
 * call any function of this interface except za_bank_destroy and za_bank_render.
 * No function waits for anything other than this mutex. */
#ifndef ZOHAR_ZA_H
#define ZOHAR_ZA_H

#include "zohar/zbase.h"

ZOHAR_EXTERN_C_BEGIN

typedef struct ZaBank ZaBank;

#define ZA_OUTPUT_RATE 48000
#define ZA_CORES 2
#define ZA_VOICES_PER_CORE 24
#define ZA_MAX_VOICES 48
#define ZA_SOUND_MEMORY_SIZE ((uint32_t)2 << 20)
#define ZA_BLOCK_BYTES 16
#define ZA_BLOCK_SAMPLES 28
#define ZA_PITCH_UNITY 0x1000
#define ZA_PITCH_MAX 0x3FFF
#define ZA_ENVELOPE_MAX 0x7FFF
#define ZA_ADDRESS_SLOTS 2
#define ZA_PCM_STREAMS 8
#define ZA_PCM_STREAM_CAPACITY 32768 /* frames a stream's ring buffer holds */
#define ZA_PCM_VOLUME_UNITY 0x8000

/* Flag byte of an ADPCM block (the second byte). */
#define ZA_BLOCK_END 0x01        /* after this block continue at the loop address and set the end flag */
#define ZA_BLOCK_REPEAT 0x02     /* with ZA_BLOCK_END: keep playing. Without it the voice is muted and stops */
#define ZA_BLOCK_LOOP_START 0x04 /* this block's address becomes the loop address */

/* ---- Bank ---- */

/* sound_memory_size is a multiple of 16 and at least 16. voice_count is 1 to 48.
 * A new bank has all voices idle, master volumes at maximum, every voice's dry
 * switch on, noise, pitch modulation and reverb sends off, reverb type off.
 * Returns null on a bad argument. Thread safety: any thread. */
ZaBank *za_bank_create(uint32_t sound_memory_size, int voice_count);
/* Thread safety: no other thread may be inside or enter a function of this bank. */
void za_bank_destroy(ZaBank *b);
int za_bank_voice_count(ZaBank *b);

/* Sound memory. Ranges that pass the end wrap to offset 0. Thread safety: any
 * thread. The data is in place when the call returns. */
void za_bank_write(ZaBank *b, uint32_t address, const void *data, uint32_t size);
void za_bank_read(ZaBank *b, uint32_t address, void *out, uint32_t size);

/* ---- Voices ---- */

/* Volume words (voice and master) have the layout of the hardware register:
 *   bit 15 clear: fixed volume. Bits 0 to 14 are a signed 15-bit value, 0x3FFF is
 *                 full scale and negative values invert the phase.
 *   bit 15 set:   sweep. Bit 14 exponential, bit 13 decrease, bit 12 inverted
 *                 phase, bits 2 to 6 rate shift, bits 0 to 1 rate step. The level
 *                 moves from its current magnitude toward full scale or zero at
 *                 the envelope's rate law (see below).
 *
 * Envelope words:
 *   envelope1: bit 15 attack exponential, bits 10 to 14 attack shift, bits 8 to 9
 *              attack step, bits 4 to 7 decay shift, bits 0 to 3 sustain level
 *              (the level is (n + 1) * 0x800).
 *   envelope2: bit 15 sustain exponential, bit 14 sustain decrease, bits 8 to 12
 *              sustain shift, bits 6 to 7 sustain step, bit 5 release exponential,
 *              bits 0 to 4 release shift.
 * Rate law, for a shift s and step bits n:
 *   wait  = 1 << max(0, s - 11) output frames between level changes
 *   delta = (7 - n) << max(0, 11 - s) when increasing, (-8 + n) << max(0, 11 - s)
 *           when decreasing. Decay and release always use n = 0.
 *   exponential increase: wait is multiplied by 4 while the level is above 0x6000
 *   exponential decrease: delta = (delta * level) >> 15, rounded toward minus infinity
 *   a rate with all seven bits set (shift 31, step 3) never changes the level
 * The level is clamped to 0..0x7FFF. Attack ends when the level reaches 0x7FFF,
 * decay ends when the level is at or below the sustain level, release ends at 0
 * and the voice then stops. The test for the end of decay is also made when attack
 * ends, so with sustain level 15 (0x8000) decay takes no step.
 * Within one output frame the voice is mixed with the current level first and the
 * envelope then advances, so with wait 1 the level after n frames is n * delta. */
typedef struct ZaVoiceParams {
    uint32_t sample_start;             /* offset into the sound memory image */
    uint32_t loop_start;               /* offset into the sound memory image */
    uint16_t pitch;                    /* 4.12 */
    int16_t volume_left, volume_right; /* volume words */
    uint16_t envelope1, envelope2;     /* the original envelope words */
} ZaVoiceParams;

#define ZA_VOICE_SAMPLE_START 0x01u
#define ZA_VOICE_LOOP_START 0x02u
#define ZA_VOICE_PITCH 0x04u
#define ZA_VOICE_VOLUME_LEFT 0x08u
#define ZA_VOICE_VOLUME_RIGHT 0x10u
#define ZA_VOICE_ENVELOPE1 0x20u
#define ZA_VOICE_ENVELOPE2 0x40u
#define ZA_VOICE_ALL 0x7Fu

/* Sets the fields named in dirty_mask. The sample start is used at the next key on.
 * The loop address follows the hardware's documented rule: key on sets it to the sample
 * start, a block with ZA_BLOCK_LOOP_START sets it to that block's address when the voice
 * reaches the block, and a loop start written here sets it at once. Whichever came last
 * is used at the next block with ZA_BLOCK_END, so a block with the loop start flag that
 * the voice reaches after a written loop start replaces it. Thread safety: any thread. */
void za_voice_set(ZaBank *b, int voice, const ZaVoiceParams *params, uint32_t dirty_mask);

/* Bit v of each mask is voice v. Key on restarts a voice at its sample start with
 * envelope level 0 in the attack phase and clears its end flag. The voice is heard
 * from the next mixed frame. Key off moves a playing voice to the release phase.
 * Key on is applied before key off. Thread safety: any thread. */
void za_voice_key(ZaBank *b, uint64_t key_on_mask, uint64_t key_off_mask);

/* The current envelope level, 0 to 0x7FFF. 0 for an idle voice. Thread safety: any thread. */
uint16_t za_voice_envelope(ZaBank *b, int voice);

/* End flags: bit v is set when voice v finished a block that carries ZA_BLOCK_END.
 * Key on clears the voice's bit, za_voice_end_clear clears the bits of its mask.
 * Thread safety: any thread. */
uint64_t za_voice_end_flags(ZaBank *b);
void za_voice_end_clear(ZaBank *b, uint64_t mask);

typedef enum ZaEnvelopePhase {
    ZA_PHASE_OFF = 0,
    ZA_PHASE_ATTACK = 1,
    ZA_PHASE_DECAY = 2,
    ZA_PHASE_SUSTAIN = 3,
    ZA_PHASE_RELEASE = 4
} ZaEnvelopePhase;

/* State of a voice for the driver, the inspector and tests. */
typedef struct ZaVoiceInfo {
    bool active;            /* false before the first key on, after a mute block and after release reached 0 */
    int phase;              /* ZaEnvelopePhase */
    uint16_t envelope;      /* current level */
    uint32_t block_address; /* address of the block being played */
    uint32_t loop_address;
    int sample_index;                  /* 0 to 27, the sample of the block at the play position */
    uint16_t fraction;                 /* 12 fractional bits of the play position */
    int16_t sample;                    /* the voice's last sample before the envelope and volumes */
    int16_t volume_left, volume_right; /* current volume levels, -0x8000 to 0x7FFF */
    uint16_t pitch;                    /* the pitch set for the voice, 4.12 */
    uint32_t sample_start;             /* the sample start set for the voice */
} ZaVoiceInfo;
void za_voice_info(ZaBank *b, int voice, ZaVoiceInfo *out);

/* ---- Cores ---- */

/* Switch masks of one core, bit n for the core's voice n.
 *   noise:       the voice outputs the core's noise source instead of its sample
 *   pitch_mod:   the voice's pitch step is scaled by the previous voice's output
 *                after its envelope: step * (output + 0x8000) >> 15. Voice 0 of a
 *                core is never modulated.
 *   reverb_send: the voice feeds the core's reverb
 *   dry:         the voice feeds the core's direct mix
 * Thread safety: any thread. */
void za_core_switches(ZaBank *b, int core, uint32_t noise, uint32_t pitch_mod, uint32_t reverb_send, uint32_t dry);
/* Master volume words of one core. They scale the core's direct mix and its reverb output. */
void za_core_volume(ZaBank *b, int core, int16_t left, int16_t right);
/* The volume of a core's external input, a plain signed 16-bit value (0x7FFF passes the
 * signal with a loss of one part in 32768, negative values invert). Core 1's external
 * input is the output of core 0. Nothing is connected to core 0's. A new bank has 0x7FFF
 * on core 1 and 0 on core 0, the values the sound library leaves after its start-up. */
void za_core_input_volume(ZaBank *b, int core, int16_t left, int16_t right);
/* The noise clock, 0 to 0x3F: bits 2 to 5 shift, bits 0 to 1 step. Higher is faster. */
void za_core_noise_clock(ZaBank *b, int core, int clock);

/* ---- Reverb ---- */

/* Room types, numbered as the original sound library numbers them. */
typedef enum ZaReverbType {
    ZA_REVERB_OFF = 0,
    ZA_REVERB_ROOM = 1,
    ZA_REVERB_STUDIO_A = 2, /* small studio */
    ZA_REVERB_STUDIO_B = 3, /* medium studio */
    ZA_REVERB_STUDIO_C = 4, /* large studio */
    ZA_REVERB_HALL = 5,
    ZA_REVERB_SPACE = 6, /* space echo */
    ZA_REVERB_ECHO = 7,  /* echo with feedback */
    ZA_REVERB_DELAY = 8, /* single echo */
    ZA_REVERB_PIPE = 9,  /* half echo */
    ZA_REVERB_TYPE_COUNT = 10
} ZaReverbType;

/* depth_left and depth_right scale the reverb output, 0x7FFF is full and negative
 * values invert. delay applies to ZA_REVERB_ECHO and ZA_REVERB_DELAY only (1 to 127
 * replace the room's echo time, 127 is the room's own, about 0.74 s); feedback applies
 * to ZA_REVERB_ECHO only (1 to 127 replace its feedback amount; ZA_REVERB_DELAY is a
 * single echo with no feedback). Any other value keeps the room's own. */
typedef struct ZaReverbParams {
    int type;
    int16_t depth_left, depth_right;
    int delay, feedback;
} ZaReverbParams;

/* Selects the room and depth of one core's reverb. The work buffer is cleared when
 * the type, delay or feedback changes, and kept when only the depth changes.
 * Thread safety: any thread. */
void za_reverb_set(ZaBank *b, int core, const ZaReverbParams *params);
/* While disabled the reverb takes no new input and does not update its work
 * buffer, and its output keeps reading the buffer, as on the hardware. A core's
 * reverb starts disabled. Thread safety: any thread. */
void za_reverb_enable(ZaBank *b, int core, bool enable);
/* A reverb whose input history is silent and whose network has gone a whole turn of its work
 * buffer without changing a sample repeats that turn exactly, and the mixer then takes the
 * results it kept instead of running the network again: the output is the same sample for
 * sample. The shortcut is on in a new bank unless the environment variable
 * ZOHAR_AUDIO_REVERB_SHORTCUT is "0" (a developer option for checking that sameness).
 * Thread safety: any thread. */
void za_bank_set_reverb_shortcut(ZaBank *b, bool on);
/* Output frames, summed over the cores, that the shortcut gave since the bank was created. */
uint64_t za_bank_reverb_settled_frames(ZaBank *b);

/* ---- Address callback ---- */

/* Calls callback(user) from za_bank_render each time a voice starts to read the
 * 16-byte block that contains address. There are ZA_ADDRESS_SLOTS independent
 * slots, one for each core of the original, and voices of both cores trigger
 * every slot. The callback runs after the frame in which the block was entered,
 * before the next frame is mixed. A block entered by key on is reported in the
 * next mixed frame. A null callback clears the slot. Thread safety: any thread. */
void za_bank_set_address_callback(ZaBank *b, int slot, uint32_t address, void (*callback)(void *user), void *user);

/* ---- Tick ---- */

/* Calls tick(user) from za_bank_render every frames_per_tick output frames in
 * sample time, before the first frame of each period. The first call comes before
 * the next mixed frame. A null tick or a period of 0 stops it. Thread safety: any thread. */
void za_bank_set_tick(ZaBank *b, int frames_per_tick, void (*tick)(void *user), void *user);

/* ---- PCM streams ---- */

/* Two stereo 16-bit inputs at 48 kHz, the sound data input of core 1: mixed into core
 * 1's dry sum with their volumes, so core 1's master volume applies to them, and not sent
 * to its reverb. A stream is fed by pushing frames into its ring buffer or by a pull
 * callback. When a stream has no data it is silent. */

/* Appends frames to the ring buffer. Returns the number of frames taken, which is
 * less than frames when the buffer is full. Thread safety: any thread. */
int za_pcm_stream_write(ZaBank *b, int stream, const int16_t *stereo, int frames);
/* Frames waiting in the ring buffer. */
int za_pcm_stream_queued(ZaBank *b, int stream);
/* Drops the frames waiting in the ring buffer. */
void za_pcm_stream_clear(ZaBank *b, int stream);
/* The pull callback writes up to frames stereo frames and returns how many it
 * wrote. The rest of the request is silence. While a pull callback is set the ring
 * buffer is not played. A null callback returns the stream to its ring buffer. */
typedef int (*ZaPcmPull)(void *user, int16_t *stereo_out, int frames);
void za_pcm_stream_set_pull(ZaBank *b, int stream, ZaPcmPull pull, void *user);
/* 0x8000 (ZA_PCM_VOLUME_UNITY) passes samples unchanged. Range -0x8000 to 0x8000.
 * A new stream has unity volume. */
void za_pcm_stream_set_volume(ZaBank *b, int stream, int32_t left, int32_t right);

/* State of a stream, for the inspector. */
typedef struct ZaPcmStreamInfo {
    int queued;                   /* frames waiting in the ring buffer */
    bool pulled;                  /* a pull callback feeds the stream */
    int32_t volume_left, volume_right;
} ZaPcmStreamInfo;
void za_pcm_stream_info(ZaBank *b, int stream, ZaPcmStreamInfo *out);

/* ---- Mix groups ----
 *
 * Every voice and every PCM stream can carry a group tag, and the mix stage scales each group by a
 * level of its own, after the driver has computed the voice's volume and before the voice enters
 * its core's sums, the reverb send included. The driver's own volumes are not touched: its
 * levels and the group levels multiply. The levels are process-wide and apply to every bank: a
 * game sets the tags (it knows what each voice plays), the program sets the levels (the player
 * chose them). A level changes by a short ramp (10 ms from silence to full) per output frame,
 * counted in output frames, so a change is heard without a click and a rendered file does not
 * depend on the wall clock. A group at level 1 and a master at level 1 leave the mix exactly as
 * it was: the scaling is not applied at all.
 *
 * The master level scales the whole output of the bank, tagged or not. A voice or stream
 * without a tag (ZA_GROUP_NONE, the start value) follows the master level only. */
typedef enum ZaGroup {
    ZA_GROUP_NONE = 0, /* untagged: master level only */
    ZA_GROUP_MUSIC,    /* sequenced music and streamed music */
    ZA_GROUP_EFFECTS,  /* sound effects */
    ZA_GROUP_VOICES,   /* spoken lines */
    ZA_GROUP_MOVIES,   /* the sound of movies */
    ZA_GROUP_COUNT
} ZaGroup;

/* Tags a voice or a PCM stream with a group (the tag of a voice holds until it is changed, also
 * across key on). A value outside the groups is ZA_GROUP_NONE. Thread safety: any thread. */
void za_voice_set_group(ZaBank *b, int voice, int group);
void za_pcm_stream_set_group(ZaBank *b, int stream, int group);
/* The level of a group (1 to 4 of ZaGroup) or of the whole mix, 0.0 to 1.0, for every bank, also
 * those made later. The banks ramp toward it as they render. ZA_GROUP_NONE has no level.
 * Thread safety: any thread. */
void za_mix_set_group_level(int group, float level);
void za_mix_set_master_level(float level);
float za_mix_group_level(int group);
float za_mix_master_level(void);
/* The level a bank's group is at now, the ramp's present value, 0.0 to 1.0, for tests. */
float za_bank_group_level_now(ZaBank *b, int group);

/* ---- Mixing ---- */

typedef enum ZaInterpolation {
    ZA_INTERPOLATION_TABLE = 0, /* four-point interpolation through the hardware's 512-entry table */
    ZA_INTERPOLATION_NONE = 1   /* the most recent decoded sample, for tests and debugging */
} ZaInterpolation;
void za_bank_set_interpolation(ZaBank *b, int mode);

/* Writes frames stereo frames (left, right) to stereo_out. Takes the mutex once
 * per tick period, so driver calls on other threads get in between ticks.
 * Thread safety: one thread at a time, normally the audio device's thread. */
void za_bank_render(ZaBank *b, int16_t *stereo_out, int frames);
/* Frames rendered since the bank was created. */
uint64_t za_bank_frames_rendered(ZaBank *b);
/* The largest absolute sample of the left and the right output, 0 to 32768, over the frames
 * rendered since the last call, which starts the next measurement. For a peak meter. */
void za_bank_take_peak(ZaBank *b, int *left, int *right);

/* The driver mutex. Recursive. Thread safety: any thread. */
void za_lock(ZaBank *b);
void za_unlock(ZaBank *b);

/* ---- ADPCM blocks ----
 *
 * The voices' decoder and an encoder, for code that turns sound into blocks or back: an export
 * of a game's sound, or sound that a game hands to its driver as blocks. previous1 and previous2
 * carry the decoder's history from block to block and start at 0. */

/* Decodes one 16-byte block to 28 samples, as a voice does. */
void za_adpcm_decode_block(const uint8_t block[ZA_BLOCK_BYTES], int16_t out[ZA_BLOCK_SAMPLES], int32_t *previous1,
                           int32_t *previous2);
/* Encodes 28 samples into one block with the given flag byte (ZA_BLOCK_): of the five filters and
 * the thirteen shifts, the pair whose decoded block lies nearest the samples, by the sum of the
 * squared differences. The history is advanced as the decoder advances it on the block written. */
void za_adpcm_encode_block(const int16_t in[ZA_BLOCK_SAMPLES], uint8_t flags, uint8_t out[ZA_BLOCK_BYTES],
                           int32_t *previous1, int32_t *previous2);

ZOHAR_EXTERN_C_END

#endif
