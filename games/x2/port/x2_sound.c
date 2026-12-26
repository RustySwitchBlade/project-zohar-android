/* The sound driver of x2_sound.h: start and stop, units and channels, MIDI messages, the voices
 * and the way from a note to a sound.
 *
 * From a note to a sound (formats/sound.md):
 *   1. The channel's bank select names the bank slot, a .vsf and .prj pair.
 *   2. The channel's program maps the note to a key. 0xFFFF in the map is a silent note.
 *   3. Layer 1 of the key always plays; layer 2 plays when its sample index is not 0. A layer
 *      over a placeholder sample plays nothing.
 *   4. The layer's sample gives the place in sound memory and the pitch; the layer gives the
 *      envelope words, the volume, the pan and the tuning.
 *   5. The flags of the ADPCM blocks decide whether the voice loops or ends by itself; the bank
 *      follows them.
 *
 * Levels. A voice's volume is the product of the layer volume, the velocity, the channel volume
 * and expression, the unit volume and the program volume, each out of 127 and each squared (the
 * original driver module's curve), times full scale of a voice volume word (0x3FFF). The pan of
 * the layer and the pan of the channel add (64 is the centre of both). The pan shares the level
 * between the sides on a quarter circle: all left at 0 and 1, all right at 127, 0.7071 of the level
 * on each side at the centre. In mono output both sides take the centre.
 *
 * Pitch. The voice starts from the sample's pitch value. A key that follows the note moves it by
 * the distance of the note from the sample's root key; the sample's fine tune is subtracted, the
 * layer's coarse tune adds semitones, the layer's and channel's fine tune add 1/64 semitone each;
 * portamento glides from the channel's last note, pitch bend adds up to its range in semitones
 * (2 at the start, clamped to 24), and modulation adds a vibrato of up to ±2 semitones at the
 * channel's LFO frequency. */
#include "x2_sound_internal.h"

#include "zohar/zlog.h"

#include <math.h>
#include <string.h>

X2SndState x2_snd;

#define LEVEL_MAX 127
#define PAN_CENTRE 64
#define BEND_CENTRE 0x2000
#define BEND_RANGE_DEFAULT 2
#define BEND_RANGE_MAX 24
#define PRIORITY_DEFAULT 0 /* 0 = highest priority, 127 = lowest */
#define VOICE_VOLUME_FULL 0x3FFF
#define REVERB_DEPTH_FULL 0x7FFF
#define TUNE_STEPS_PER_SEMITONE 64
#define TUNE_STEPS_PER_OCTAVE (12 * TUNE_STEPS_PER_SEMITONE)
#define MOD_RANGE_DEFAULT 2 /* ±2 semitones at modulation 127 */
#define LFO_FREQ_DEFAULT 63 /* ~5.05 Hz: 63^2 / 65536 per 12 ms */
#define LFO_PHASE_SCALE (ZA_OUTPUT_RATE * 12u / 1000u)
#define LFO_PHASE_PERIOD (65536u * LFO_PHASE_SCALE)
#define ADSR2_FAST_RELEASE 0x0026u /* exponential release shift 6 (ChannelAllSoundOff) */
#define PARAMETER_NONE 0x7F

/* Controllers. */
#define CC_BANK 0
#define CC_MODULATION 1
#define CC_PORTAMENTO 5
#define CC_DATA_ENTRY 6
#define CC_VOLUME 7
#define CC_PAN 10
#define CC_EXPRESSION 11
#define CC_FINE_TUNE 19
#define CC_LFO_FREQ 27
#define CC_REVERB 91
#define CC_NRPN_LSB 98
#define CC_NRPN_MSB 99
#define CC_RPN_LSB 100
#define CC_RPN_MSB 101
#define CC_ALL_SOUND_OFF 120
#define CC_ALL_NOTES_OFF 123

/* The parameters of the effect units (non-registered, MSB/LSB). High nibble of LSB selects FX 0
 * (Core 0) or FX 1 (Core 1): 2/0 & 2/16 mode, 3/0 & 3/16 volume, 3/1 & 3/17 pan, 3/2 & 3/18 delay,
 * 3/3 & 3/19 feedback. */
#define FX_PARAMETER_MODE_MSB 2
#define FX_PARAMETER_MSB 3

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x2.sound");
    return channel;
}

void x2_snd_lock(void) {
    if (x2_snd.bank != NULL)
        za_lock(x2_snd.bank);
}

void x2_snd_unlock(void) {
    if (x2_snd.bank != NULL)
        za_unlock(x2_snd.bank);
}

static bool unit_valid(int unit) {
    return unit >= 0 && unit < X2_SND_UNITS;
}

static bool channel_valid(int channel) {
    return channel >= 0 && channel < X2_SND_CHANNELS;
}

static int clamp_int(int value, int low, int high) {
    return value < low ? low : value > high ? high : value;
}

/* ---- Voices ---- */

static bool voice_active(int voice) {
    ZaVoiceInfo info;

    za_voice_info(x2_snd.bank, voice, &info);
    return info.active;
}

/* The driver's volume curve: each level of 0 to 127 enters a voice's volume as its square (the
 * Pow2Curve table of the original driver module, 32767 * (n / 127)^2). */
static double level_curve(int level) {
    double x = (double)level / LEVEL_MAX;

    return x * x;
}

/* Quarter-circle pan curve (PanCurve table: cos and sin, 0.7071 each at the centre). In mono
 * output both sides take the centre. */
static void pan_weights(int pan, double *left, double *right) {
    int p = x2_snd.stereo ? clamp_int(pan, 0, LEVEL_MAX) : PAN_CENTRE;
    double angle = (p <= 1 ? 0.0 : (p - 1) / (double)(LEVEL_MAX - 1)) * (3.14159265358979323846 / 2.0);

    *left = cos(angle);
    *right = sin(angle);
}

static void voice_levels(const X2SndVoice *v, int16_t *left, int16_t *right) {
    const X2SndChannel *ch = &x2_snd.units[v->unit].channels[v->channel];
    double level = VOICE_VOLUME_FULL * level_curve(v->layer_volume) * level_curve(v->velocity) *
                   level_curve(v->program_volume) * level_curve(ch->volume) * level_curve(ch->expression) *
                   level_curve(x2_snd.units[v->unit].volume);
    double pan_left;
    double pan_right;

    pan_weights(v->layer_pan + ch->pan - PAN_CENTRE, &pan_left, &pan_right);
    *left = (int16_t)(level * pan_left);
    *right = (int16_t)(level * pan_right);
}

static int32_t lfo_wave_sample(uint8_t wave_type, uint16_t phase) {
    switch (wave_type) {
    case 0: /* sawtooth */ return (int16_t)phase;
    case 1: { /* reverse sawtooth */ int32_t v = -(int32_t)(int16_t)phase; return v > 32767 ? 32767 : v;
    }
    case 2: /* square */ return (phase & 0x8000u) ? -32768 : 32767;
    case 3: /* triangle */
        if (phase < 0x4000u)
            return (int32_t)phase * 2;
        if (phase < 0xC000u) {
            int32_t v = 65536 - (int32_t)phase * 2;

            return v > 32767 ? 32767 : v;
        }
        return (int32_t)phase * 2 - 131072;
    case 4: /* parabolic / sine */
    default: {
        int32_t u = (int32_t)(phase & 0x7FFFu);
        int32_t y = (int32_t)(((int64_t)u * (32768 - u)) >> 13);

        if (y > 32767)
            y = 32767;
        return (phase & 0x8000u) ? -y : y;
    }
    }
}

static uint16_t voice_pitch(const X2SndVoice *v) {
    const X2SndChannel *ch = &x2_snd.units[v->unit].channels[v->channel];
    double steps = v->tune + ch->fine_tune + v->porta_offset;
    double pitch;

    steps += (double)((int)ch->bend - BEND_CENTRE) * ch->bend_range * TUNE_STEPS_PER_SEMITONE / BEND_CENTRE;
    if (ch->modulation != 0) {
        uint16_t phase = (uint16_t)((v->lfo_phase / LFO_PHASE_SCALE) & 0xFFFFu);
        int32_t wave = lfo_wave_sample(v->lfo_wave & 0x7Fu, phase);
        int32_t mod_256 = (wave * (MOD_RANGE_DEFAULT * ((int32_t)ch->modulation << 1))) >> 15;

        steps += (double)mod_256 * (TUNE_STEPS_PER_SEMITONE / 256.0);
    }
    pitch = v->sample_pitch * exp2(steps / TUNE_STEPS_PER_OCTAVE);
    if (pitch > ZA_PITCH_MAX)
        pitch = ZA_PITCH_MAX;
    if (pitch < 0)
        pitch = 0;
    return (uint16_t)pitch;
}

static void voice_apply_volume(int voice) {
    ZaVoiceParams params;

    memset(&params, 0, sizeof(params));
    voice_levels(&x2_snd.voices[voice], &params.volume_left, &params.volume_right);
    za_voice_set(x2_snd.bank, voice, &params, ZA_VOICE_VOLUME_LEFT | ZA_VOICE_VOLUME_RIGHT);
}

static void voice_apply_pitch(int voice) {
    ZaVoiceParams params;

    memset(&params, 0, sizeof(params));
    params.pitch = voice_pitch(&x2_snd.voices[voice]);
    za_voice_set(x2_snd.bank, voice, &params, ZA_VOICE_PITCH);
}

static void switches_apply(int core) {
    za_core_switches(x2_snd.bank, core, 0, 0, x2_snd.reverb_send[core], 0xFFFFFF);
}

static void voice_apply_reverb(int voice) {
    const X2SndVoice *v = &x2_snd.voices[voice];
    int core = voice / ZA_VOICES_PER_CORE;
    uint32_t bit = 1u << (voice % ZA_VOICES_PER_CORE);
    uint32_t before = x2_snd.reverb_send[core];

    if (v->used && x2_snd.units[v->unit].channels[v->channel].reverb != 0)
        x2_snd.reverb_send[core] |= bit;
    else
        x2_snd.reverb_send[core] &= ~bit;
    if (x2_snd.reverb_send[core] != before)
        switches_apply(core);
}

static double tick_ms(void) {
    return 1000.0 * X2_SND_TICK_FRAMES / ZA_OUTPUT_RATE;
}

/* Silences a voice at once: its volume goes to 0 and it is released. */
static void voice_silence(int voice) {
    ZaVoiceParams params;

    memset(&params, 0, sizeof(params));
    za_voice_set(x2_snd.bank, voice, &params, ZA_VOICE_VOLUME_LEFT | ZA_VOICE_VOLUME_RIGHT);
    za_voice_key(x2_snd.bank, 0, (uint64_t)1 << voice);
    x2_snd.voices[voice].held = false;
    x2_snd.voices[voice].released = false;
    x2_snd.voices[voice].used = false;
    voice_apply_reverb(voice);
}

static void voice_release(int voice) {
    X2SndVoice *v = &x2_snd.voices[voice];

    v->held = false;
    v->released = true;
    za_voice_key(x2_snd.bank, 0, (uint64_t)1 << voice);
}

/* Releases a voice with KORGIVAG's fast exponential release rate (0x26 in ADSR2 low 6 bits). */
static void voice_fast_release(int voice) {
    X2SndVoice *v = &x2_snd.voices[voice];
    ZaVoiceParams params;

    memset(&params, 0, sizeof(params));
    v->envelope2 = (uint16_t)((v->envelope2 & ~0x003Fu) | ADSR2_FAST_RELEASE);
    params.envelope2 = v->envelope2;
    za_voice_set(x2_snd.bank, voice, &params, ZA_VOICE_ENVELOPE2);
    voice_release(voice);
}

/* Takes a voice from the target core's 24-voice pool: an idle voice first, otherwise always steals
 * the lowest-priority voice (largest (priority << 8) | (released ? 0x80 : 0), oldest among ties). */
static int voice_allocate(int core) {
    int first = core * ZA_VOICES_PER_CORE;
    int end = first + ZA_VOICES_PER_CORE;
    int best = first;
    int voice;

    for (voice = first; voice < end; voice++) {
        if (!x2_snd.voices[voice].used || !voice_active(voice)) {
            x2_snd.voices[voice].used = false;
            return voice;
        }
    }
    for (voice = first + 1; voice < end; voice++) {
        const X2SndVoice *v = &x2_snd.voices[voice];
        const X2SndVoice *b = &x2_snd.voices[best];
        int v_key = ((int)v->priority << 8) | (v->released ? 0x80 : 0);
        int b_key = ((int)b->priority << 8) | (b->released ? 0x80 : 0);

        if (v_key != b_key) {
            if (v_key > b_key)
                best = voice;
            continue;
        }
        if ((int32_t)(v->age - b->age) < 0)
            best = voice;
    }
    return best;
}

static bool layer_playable(const X2SndBankSlot *bank, const X2SndLayer *layer, int layer_index) {
    const X2SndSample *sample;

    if (layer_index > 0 && layer->sample == 0)
        return false;
    if (layer->sample >= bank->sample_count)
        return false;
    sample = &bank->samples[layer->sample];
    return !sample->silent && sample->size >= ZA_BLOCK_BYTES;
}

static void channel_choke(int unit, int channel, uint8_t group) {
    int voice;

    if (group == 0)
        return;
    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        const X2SndVoice *v = &x2_snd.voices[voice];

        if (v->used && !v->released && v->unit == unit && v->channel == channel && v->group == group)
            voice_release(voice);
    }
}

/* Starts one layer of a key. */
static void layer_start(int unit, int channel, int note, int velocity, int slot, const X2SndProgram *program,
                        const X2SndLayer *layer, int layer_index, int player, uint32_t note_id) {
    const X2SndBankSlot *bank = &x2_snd.slots[slot];
    const X2SndChannel *ch = &x2_snd.units[unit].channels[channel];
    const X2SndSample *sample = &bank->samples[layer->sample];
    int core = (layer->mode & 1) != 0 ? 1 : 0;
    ZaVoiceParams params;
    X2SndVoice *v;
    int voice;

    voice = voice_allocate(core);
    v = &x2_snd.voices[voice];
    memset(v, 0, sizeof(*v));
    v->used = true;
    v->held = true;
    v->released = false;
    v->one_shot = layer->one_shot != 0;
    v->loops = sample->loops;
    v->unit = (uint8_t)unit;
    v->channel = (uint8_t)channel;
    v->note = (uint8_t)note;
    v->slot = (uint8_t)slot;
    v->layer = (uint8_t)layer_index;
    v->group = layer->group;
    v->player = (int8_t)player;
    v->priority = ch->priority;
    v->velocity = (uint8_t)velocity;
    v->layer_volume = layer->volume;
    v->layer_pan = layer->pan;
    v->program_volume = program->volume;
    v->lfo_wave = program->lfo_wave;
    v->lfo_phase = (program->lfo_wave & 0x80u) != 0 ? 0u : ch->lfo_phase;
    v->sample_pitch = sample->pitch;
    v->envelope2 = layer->envelope2;
    v->tune = (layer->key_follow != 0 ? (note - sample->root_key) * TUNE_STEPS_PER_SEMITONE : 0) +
              layer->coarse_tune * TUNE_STEPS_PER_SEMITONE + layer->fine_tune - sample->fine_tune;
    v->age = x2_snd.voice_age++;
    v->note_id = note_id;
    if (ch->portamento > 0 && ch->last_note >= 0 && ch->last_note != note && layer->key_follow != 0) {
        double time_ms = 10.0 + (double)ch->portamento * (double)ch->portamento * 0.25;
        double ticks = time_ms / tick_ms();

        v->porta_offset = (double)(ch->last_note - note) * TUNE_STEPS_PER_SEMITONE;
        v->porta_step = fabs(v->porta_offset) / ticks;
    }

    memset(&params, 0, sizeof(params));
    params.sample_start = sample->address;
    params.loop_start = sample->address;
    params.pitch = voice_pitch(v);
    voice_levels(v, &params.volume_left, &params.volume_right);
    params.envelope1 = layer->envelope1;
    params.envelope2 = layer->envelope2;
    za_voice_set(x2_snd.bank, voice, &params, ZA_VOICE_ALL);
    /* The mix group: unit 0 plays the music, units 1 to 4 the sound effects (x2_sound.h). */
    za_voice_set_group(x2_snd.bank, voice, unit == 0 ? ZA_GROUP_MUSIC : ZA_GROUP_EFFECTS);
    voice_apply_reverb(voice);
    za_voice_key(x2_snd.bank, (uint64_t)1 << voice, 0);
}

static void note_off(int unit, int channel, int note) {
    int voice;
    int oldest = -1;
    uint32_t target_note_id;

    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        const X2SndVoice *v = &x2_snd.voices[voice];

        if (!v->used || !v->held || v->unit != unit || v->channel != channel || v->note != note)
            continue;
        if (oldest < 0 || (int32_t)(v->age - x2_snd.voices[oldest].age) < 0)
            oldest = voice;
    }
    if (oldest < 0)
        return;
    target_note_id = x2_snd.voices[oldest].note_id;
    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        X2SndVoice *v = &x2_snd.voices[voice];

        if (!v->used || !v->held || v->note_id != target_note_id)
            continue;
        v->held = false;
        /* A one-shot key plays to its end; on sound effect units, a looping sample has no
         * natural end, so note off still releases it. */
        if (!v->one_shot || (unit != X2_SND_MUSIC_UNIT && v->loops))
            voice_release(voice);
    }
}

/* On sound effect units, a looping effect keeps a single active instance per (unit, channel, note)
 * so repeated triggers do not stack voices that only receive a single stop (or none). Music keeps
 * full same-note polyphony, and non-looping one-shot effects still overlap. */
static void effect_restart(int unit, int channel, int note) {
    int voice;

    if (unit == X2_SND_MUSIC_UNIT)
        return;
    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        const X2SndVoice *v = &x2_snd.voices[voice];

        if (v->used && !v->released && v->loops && v->unit == unit && v->channel == channel && v->note == note)
            voice_release(voice);
    }
}

static void note_on(int unit, int channel, int note, int velocity, int player) {
    X2SndChannel *ch = &x2_snd.units[unit].channels[channel];
    const X2SndBankSlot *bank;
    const X2SndProgram *program;
    const X2SndKey *key;
    uint16_t key_index;
    bool play0;
    bool play1;
    uint32_t note_id;

    if (velocity == 0) {
        note_off(unit, channel, note);
        return;
    }
    if (ch->bank >= X2_SND_BANK_SLOTS)
        return;
    bank = &x2_snd.slots[ch->bank];
    if (!bank->has_samples || !bank->has_project || ch->program >= bank->program_count)
        return;
    program = &bank->programs[ch->program];
    key_index = program->note_map[note];
    if (key_index == X2_SND_NOTE_SILENT || key_index >= bank->key_count)
        return;
    key = &bank->keys[key_index];
    play0 = layer_playable(bank, &key->layer[0], 0);
    play1 = layer_playable(bank, &key->layer[1], 1);
    if (!play0 && !play1)
        return;
    if (play0)
        channel_choke(unit, channel, key->layer[0].group);
    if (play1)
        channel_choke(unit, channel, key->layer[1].group);
    effect_restart(unit, channel, note);
    note_id = ++x2_snd.next_note_id;
    if (play0)
        layer_start(unit, channel, note, velocity, ch->bank, program, &key->layer[0], 0, player, note_id);
    if (play1)
        layer_start(unit, channel, note, velocity, ch->bank, program, &key->layer[1], 1, player, note_id);
    ch->last_note = (int8_t)note;
}

void x2_snd_release_player(int player) {
    int voice;

    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        X2SndVoice *v = &x2_snd.voices[voice];

        if (v->used && v->player == player)
            voice_fast_release(voice);
    }
}

void x2_snd_release_player_looping(int player) {
    int voice;

    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        X2SndVoice *v = &x2_snd.voices[voice];

        if (v->used && v->player == player && v->held && !v->one_shot)
            voice_release(voice);
    }
}

/* ---- The effect units ---- */

static void effect_apply(int core) {
    const X2SndEffect *e;
    ZaReverbParams params;
    double level;
    double pan_left;
    double pan_right;

    if (x2_snd.bank == NULL || core < 0 || core >= ZA_CORES)
        return;
    e = &x2_snd.effects[core];
    memset(&params, 0, sizeof(params));
    params.type = e->type >= 0 && e->type < ZA_REVERB_TYPE_COUNT ? e->type : ZA_REVERB_OFF;
    level = REVERB_DEPTH_FULL * level_curve(e->volume);
    pan_weights(e->pan, &pan_left, &pan_right);
    params.depth_left = (int16_t)(level * pan_left);
    params.depth_right = (int16_t)(level * pan_right);
    params.delay = e->delay;
    params.feedback = e->feedback;
    za_reverb_set(x2_snd.bank, core, &params);
    za_reverb_enable(x2_snd.bank, core, params.type != ZA_REVERB_OFF);
}

static void effect_parameter(int msb, int lsb, int value) {
    int fx = lsb >> 4;
    int param = lsb & 0x0F;
    X2SndEffect *e;

    if (fx < 0 || fx >= ZA_CORES)
        return;
    e = &x2_snd.effects[fx];
    if (msb == FX_PARAMETER_MODE_MSB && param == 0) {
        if (value < ZA_REVERB_TYPE_COUNT)
            e->type = value;
    } else if (msb == FX_PARAMETER_MSB && param == 0) {
        e->volume = (uint8_t)value;
    } else if (msb == FX_PARAMETER_MSB && param == 1) {
        e->pan = (uint8_t)value;
    } else if (msb == FX_PARAMETER_MSB && param == 2) {
        e->delay = (uint8_t)value;
    } else if (msb == FX_PARAMETER_MSB && param == 3) {
        e->feedback = (uint8_t)value;
    } else {
        return;
    }
    effect_apply(fx);
}

/* ---- Channels and messages ---- */

static void channel_defaults(X2SndChannel *ch) {
    uint8_t priority = ch->priority;

    memset(ch, 0, sizeof(*ch));
    ch->volume = LEVEL_MAX;
    ch->expression = LEVEL_MAX;
    ch->pan = PAN_CENTRE;
    ch->lfo_freq = LFO_FREQ_DEFAULT;
    ch->last_note = -1;
    ch->bend = BEND_CENTRE;
    ch->bend_range = BEND_RANGE_DEFAULT;
    ch->parameter_msb = PARAMETER_NONE;
    ch->parameter_lsb = PARAMETER_NONE;
    ch->priority = priority;
}

typedef enum ChannelUpdate { UPDATE_VOLUME, UPDATE_PITCH, UPDATE_REVERB } ChannelUpdate;

static void channel_update(int unit, int channel, ChannelUpdate what) {
    int voice;

    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        const X2SndVoice *v = &x2_snd.voices[voice];

        if (!v->used || v->unit != unit || v->channel != channel)
            continue;
        if (what == UPDATE_VOLUME)
            voice_apply_volume(voice);
        else if (what == UPDATE_PITCH)
            voice_apply_pitch(voice);
        else
            voice_apply_reverb(voice);
    }
}

static void data_entry(int unit, int channel, int value) {
    X2SndChannel *ch = &x2_snd.units[unit].channels[channel];

    if (ch->parameter_registered) {
        if (ch->parameter_msb == 0 && ch->parameter_lsb == 0) {
            ch->bend_range = (uint8_t)clamp_int(value, 0, BEND_RANGE_MAX);
            channel_update(unit, channel, UPDATE_PITCH);
        } else if (ch->parameter_msb == 0 && ch->parameter_lsb == 1) {
            ch->fine_tune = (int8_t)(value - 64);
            channel_update(unit, channel, UPDATE_PITCH);
        }
        return;
    }
    effect_parameter(ch->parameter_msb, ch->parameter_lsb, value);
}

static void control_change(int unit, int channel, int controller, int value) {
    X2SndChannel *ch = &x2_snd.units[unit].channels[channel];
    int voice;

    switch (controller) {
    case CC_BANK: ch->bank = (uint8_t)value; break;
    case CC_MODULATION:
        ch->modulation = (uint8_t)value;
        channel_update(unit, channel, UPDATE_PITCH);
        break;
    case CC_PORTAMENTO: ch->portamento = (uint8_t)value; break;
    case CC_DATA_ENTRY: data_entry(unit, channel, value); break;
    case CC_VOLUME:
        ch->volume = (uint8_t)value;
        channel_update(unit, channel, UPDATE_VOLUME);
        break;
    case CC_PAN:
        ch->pan = (uint8_t)value;
        channel_update(unit, channel, UPDATE_VOLUME);
        break;
    case CC_EXPRESSION:
        ch->expression = (uint8_t)value;
        channel_update(unit, channel, UPDATE_VOLUME);
        break;
    case CC_FINE_TUNE:
        ch->fine_tune = (int8_t)(value - 64);
        channel_update(unit, channel, UPDATE_PITCH);
        break;
    case CC_LFO_FREQ: ch->lfo_freq = (uint8_t)value; break;
    case CC_REVERB:
        ch->reverb = (uint8_t)value;
        channel_update(unit, channel, UPDATE_REVERB);
        break;
    case CC_NRPN_LSB:
        ch->parameter_lsb = (uint8_t)value;
        ch->parameter_registered = false;
        break;
    case CC_NRPN_MSB:
        ch->parameter_msb = (uint8_t)value;
        ch->parameter_registered = false;
        break;
    case CC_RPN_LSB:
        ch->parameter_lsb = (uint8_t)value;
        ch->parameter_registered = true;
        break;
    case CC_RPN_MSB:
        ch->parameter_msb = (uint8_t)value;
        ch->parameter_registered = true;
        break;
    case CC_ALL_SOUND_OFF:
        for (voice = 0; voice < X2_SND_VOICES; voice++) {
            const X2SndVoice *v = &x2_snd.voices[voice];

            if (v->used && v->unit == unit && v->channel == channel)
                voice_silence(voice);
        }
        break;
    case CC_ALL_NOTES_OFF:
        for (voice = 0; voice < X2_SND_VOICES; voice++) {
            const X2SndVoice *v = &x2_snd.voices[voice];

            if (v->used && v->held && v->unit == unit && v->channel == channel)
                voice_release(voice);
        }
        break;
    default: break;
    }
}

void x2_snd_dispatch(int unit, int status, int data1, int data2, int player) {
    int channel = status & 0x0F;
    X2SndChannel *ch;

    if (x2_snd.bank == NULL || !unit_valid(unit))
        return;
    ch = &x2_snd.units[unit].channels[channel];
    data1 &= 0x7F;
    data2 &= 0x7F;
    switch (status & 0xF0) {
    case 0x80: note_off(unit, channel, data1); break;
    case 0x90: note_on(unit, channel, data1, data2, player); break;
    case 0xB0: control_change(unit, channel, data1, data2); break;
    case 0xC0: ch->program = (uint8_t)data1; break;
    case 0xE0:
        ch->bend = (uint16_t)(data1 | (data2 << 7));
        channel_update(unit, channel, UPDATE_PITCH);
        break;
    default: break; /* key and channel pressure are not used */
    }
}

void x2_snd_midi(int unit, uint32_t message) {
    x2_snd_lock();
    x2_snd_dispatch(unit, (int)X2_SND_MIDI_STATUS(message), (int)X2_SND_MIDI_DATA1(message),
                    (int)X2_SND_MIDI_DATA2(message), -1);
    x2_snd_unlock();
}

int x2_snd_midi_queue(int unit, uint32_t message) {
    int result = -1;

    x2_snd_lock();
    if (x2_snd.queue_count < X2_SND_BATCH_MESSAGES && unit_valid(unit)) {
        x2_snd.queue[x2_snd.queue_count].unit = (uint8_t)unit;
        x2_snd.queue[x2_snd.queue_count].message = message;
        x2_snd.queue_count++;
        result = 0;
    }
    x2_snd_unlock();
    return result;
}

void x2_snd_midi_flush(void) {
    int i;

    x2_snd_lock();
    for (i = 0; i < x2_snd.queue_count; i++) {
        uint32_t message = x2_snd.queue[i].message;

        x2_snd_dispatch(x2_snd.queue[i].unit, (int)X2_SND_MIDI_STATUS(message), (int)X2_SND_MIDI_DATA1(message),
                        (int)X2_SND_MIDI_DATA2(message), -1);
    }
    x2_snd.queue_count = 0;
    x2_snd_unlock();
}

void x2_snd_channel_reset(int unit, int channel) {
    if (!unit_valid(unit) || !channel_valid(channel))
        return;
    x2_snd_lock();
    channel_defaults(&x2_snd.units[unit].channels[channel]);
    if (x2_snd.bank != NULL) {
        channel_update(unit, channel, UPDATE_VOLUME);
        channel_update(unit, channel, UPDATE_PITCH);
        channel_update(unit, channel, UPDATE_REVERB);
    }
    x2_snd_unlock();
}

void x2_snd_set_channel_priority(int unit, int channel, int priority) {
    if (!unit_valid(unit) || !channel_valid(channel))
        return;
    x2_snd_lock();
    x2_snd.units[unit].channels[channel].priority = (uint8_t)clamp_int(priority, 0, LEVEL_MAX);
    x2_snd_unlock();
}

/* ---- Units and output ---- */

void x2_snd_set_unit_volume(int unit, int level) {
    int voice;

    if (!unit_valid(unit))
        return;
    x2_snd_lock();
    x2_snd.units[unit].volume = (uint8_t)clamp_int(level, 0, LEVEL_MAX);
    if (x2_snd.bank != NULL) {
        for (voice = 0; voice < X2_SND_VOICES; voice++) {
            if (x2_snd.voices[voice].used && x2_snd.voices[voice].unit == unit)
                voice_apply_volume(voice);
        }
    }
    x2_snd_unlock();
}

/* Effect unit 0 drives Core 0 reverb; effect unit 1 drives Core 1 reverb. */
void x2_snd_set_effect_volume(int effect, int level) {
    if (effect < 0 || effect >= ZA_CORES)
        return;
    x2_snd_lock();
    x2_snd.effects[effect].volume = (uint8_t)clamp_int(level, 0, LEVEL_MAX);
    effect_apply(effect);
    x2_snd_unlock();
}

void x2_snd_set_effect_type(int effect, int type) {
    if (effect < 0 || effect >= ZA_CORES)
        return;
    x2_snd_lock();
    x2_snd.effects[effect].type = type >= 0 && type < ZA_REVERB_TYPE_COUNT ? type : ZA_REVERB_OFF;
    effect_apply(effect);
    x2_snd_unlock();
}

void x2_snd_set_stereo(int stereo) {
    int voice;
    int core;

    x2_snd_lock();
    x2_snd.stereo = stereo != 0;
    if (x2_snd.bank != NULL) {
        for (voice = 0; voice < X2_SND_VOICES; voice++) {
            if (x2_snd.voices[voice].used)
                voice_apply_volume(voice);
        }
        for (core = 0; core < ZA_CORES; core++)
            effect_apply(core);
    }
    x2_snd_unlock();
}

void x2_snd_all_sound_off(void) {
    int voice;

    if (x2_snd.bank == NULL)
        return;
    x2_snd_lock();
    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        if (x2_snd.voices[voice].used)
            voice_silence(voice);
    }
    x2_snd_unlock();
}

void x2_snd_all_sound_off_except_voice(int unit, int slot, int note) {
    int voice;

    if (x2_snd.bank == NULL)
        return;
    x2_snd_lock();
    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        const X2SndVoice *v = &x2_snd.voices[voice];

        if (!v->used)
            continue;
        if (v->player < 0 && v->unit == unit && v->slot == slot && v->note == note)
            continue;
        voice_silence(voice);
    }
    x2_snd_unlock();
}

/* ---- The tick ---- */

static void lfo_channels_tick(void) {
    int unit;
    int channel;

    for (unit = 0; unit < X2_SND_UNITS; unit++) {
        for (channel = 0; channel < X2_SND_CHANNELS; channel++) {
            X2SndChannel *ch = &x2_snd.units[unit].channels[channel];

            if (ch->lfo_freq != 0) {
                uint32_t delta = (uint32_t)ch->lfo_freq * ch->lfo_freq * X2_SND_TICK_FRAMES;

                ch->lfo_phase = (ch->lfo_phase + delta) % LFO_PHASE_PERIOD;
            }
        }
    }
}

static void voices_tick(void) {
    uint64_t end_flags = za_voice_end_flags(x2_snd.bank);
    int voice;

    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        X2SndVoice *v = &x2_snd.voices[voice];
        const X2SndChannel *ch;
        bool pitch_dirty = false;

        if (!v->used)
            continue;
        if (!voice_active(voice)) {
            v->used = false;
            v->held = false;
            v->released = false;
            voice_apply_reverb(voice);
            continue;
        }
        /* A one-shot effect over a looping ADPCM sample (such as CF_KUK11[5] in the fishing
         * minigame, which never receives note_off) stops once SPU2 sets ENDX after one pass. */
        if (v->unit != X2_SND_MUSIC_UNIT && v->one_shot && v->loops && !v->released &&
            (end_flags & ((uint64_t)1 << voice)) != 0)
            voice_release(voice);
        ch = &x2_snd.units[v->unit].channels[v->channel];
        if (ch->lfo_freq != 0) {
            uint32_t delta = (uint32_t)ch->lfo_freq * ch->lfo_freq * X2_SND_TICK_FRAMES;

            v->lfo_phase = (v->lfo_phase + delta) % LFO_PHASE_PERIOD;
            if (ch->modulation != 0)
                pitch_dirty = true;
        }
        if (v->porta_offset != 0.0) {
            if (v->porta_offset > 0.0) {
                v->porta_offset -= v->porta_step;
                if (v->porta_offset < 0.0)
                    v->porta_offset = 0.0;
            } else {
                v->porta_offset += v->porta_step;
                if (v->porta_offset > 0.0)
                    v->porta_offset = 0.0;
            }
            pitch_dirty = true;
        }
        if (pitch_dirty)
            voice_apply_pitch(voice);
    }
}

/* Runs inside za_bank_render with the bank's mutex held. */
static void driver_tick(void *user) {
    (void)user;
    lfo_channels_tick();
    voices_tick();
    x2_snd_sequences_tick(X2_SND_TICK_FRAMES);
}

static void tick_start(void) {
    za_bank_set_tick(x2_snd.bank, X2_SND_TICK_FRAMES, driver_tick, NULL);
}

void x2_snd_suspend(void) {
    if (x2_snd.bank == NULL)
        return;
    x2_snd_lock();
    x2_snd_sequence_stop_all();
    x2_snd_all_sound_off();
    za_bank_set_tick(x2_snd.bank, 0, NULL, NULL);
    x2_snd.suspended = true;
    x2_snd_unlock();
}

void x2_snd_resume(void) {
    if (x2_snd.bank == NULL)
        return;
    x2_snd_lock();
    if (x2_snd.suspended)
        tick_start();
    x2_snd.suspended = false;
    x2_snd_unlock();
}

/* ---- Start and stop ---- */

static void state_reset(void) {
    int unit;
    int channel;
    int core;

    memset(&x2_snd, 0, sizeof(x2_snd));
    x2_snd.stereo = true;
    for (core = 0; core < ZA_CORES; core++)
        x2_snd.effects[core].pan = PAN_CENTRE;
    for (unit = 0; unit < X2_SND_UNITS; unit++) {
        x2_snd.units[unit].volume = LEVEL_MAX;
        for (channel = 0; channel < X2_SND_CHANNELS; channel++) {
            x2_snd.units[unit].channels[channel].priority = PRIORITY_DEFAULT;
            channel_defaults(&x2_snd.units[unit].channels[channel]);
        }
    }
}

int x2_snd_init_with_bank(ZaBank *bank) {
    int core;

    if (bank == NULL || za_bank_voice_count(bank) < X2_SND_VOICES)
        return -1;
    if (x2_snd.bank != NULL)
        x2_snd_shutdown();
    state_reset();
    x2_snd.scope = zmem_scope_open(ZMEM_PROCESS, "x2 sound");
    za_lock(bank);
    x2_snd.bank = bank;
    for (core = 0; core < ZA_CORES; core++) {
        switches_apply(core);
        effect_apply(core);
    }
    tick_start();
    za_unlock(bank);
    return 0;
}

int x2_snd_init(void) {
    ZaBank *bank;

    if (x2_snd.bank != NULL)
        return 0;
    bank = za_bank_create(ZA_SOUND_MEMORY_SIZE, X2_SND_VOICES);
    if (bank == NULL) {
        zlog_write(log_channel(), ZLOG_ERROR, "the voice bank cannot be created");
        return -1;
    }
    if (x2_snd_init_with_bank(bank) != 0) {
        za_bank_destroy(bank);
        return -1;
    }
    x2_snd.owns_bank = true;
    x2_snd.device = za_dev_open(bank);
    if (x2_snd.device == NULL)
        zlog_write(log_channel(), ZLOG_WARN, "no sound output, the game runs silent");
    return 0;
}

void x2_snd_shutdown(void) {
    ZaBank *bank = x2_snd.bank;

    if (bank == NULL)
        return;
    x2_snd_streams_shutdown();
    za_lock(bank);
    za_bank_set_tick(bank, 0, NULL, NULL);
    x2_snd_sequence_stop_all();
    x2_snd_all_sound_off();
    za_unlock(bank);
    if (x2_snd.device != NULL)
        za_dev_close(x2_snd.device);
    x2_snd_sequences_shutdown();
    x2_snd_banks_shutdown();
    if (x2_snd.owns_bank)
        za_bank_destroy(bank);
    if (x2_snd.scope != NULL)
        zmem_scope_close(x2_snd.scope);
    state_reset();
}

ZaBank *x2_snd_bank(void) {
    return x2_snd.bank;
}

void x2_snd_update(void) {
    x2_snd_streams_update();
}
