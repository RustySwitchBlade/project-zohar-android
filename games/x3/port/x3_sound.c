/* The sound driver of x3_sound.h: start and stop, the queue of the game's channel calls, the
 * commands, the voices and the laws by which a voice sounds.
 *
 * From a cue to a sound (formats/sound.md, x3_sound_seq.c for the cues):
 *   1. A tone cue layer names a key record of T4, a note of an event stream plays the tone of its
 *      channel's program (T1). Both give a sample, a tune in cents against 48 kHz, a volume, a pan and
 *      the two envelope words of a voice.
 *   2. The sample lies in sound memory in the range of the bank slot that owns it: the bank itself,
 *      or the bank it links to.
 *   3. The flags of the ADPCM blocks decide whether the voice loops or ends by itself, the bank
 *      follows them.
 *
 * The laws below are not visible in the game code. Each is one function or constant marked
 * "assumption until compared with the original's sound", so that a comparison can settle it in one
 * place. */
#include "x3_sound_internal.h"

#include "zohar/zlog.h"

#include <math.h>
#include <string.h>

X3SndState x3_snd;

#define LEVEL_MAX 127
#define PAN_CENTRE 64
#define BEND_CENTRE 64
#define VOICE_VOLUME_FULL 0x3FFF
#define PRIORITY_DEFAULT 64
#define SEQ_PRIORITY_BASE_DEFAULT 0x7Du
#define TONE_PRIORITY_BASE_DEFAULT 0x7Fu
#define CENTS_PER_SEMITONE 100
#define CENTS_PER_OCTAVE 1200.0

/* The command words of the game (architecture/audio.md, "The SNDF client"). */
#define COMMAND_STOP_ALL 0xA0000100u
#define COMMAND_STOP_SLOT 0xA0001100u
#define COMMAND_PAUSE 0xA0000500u
#define COMMAND_RESUME 0xA0000600u
#define COMMAND_STEREO 0xA0000800u
#define COMMAND_MONO 0xA0000900u
#define COMMAND_SEQ_PRIORITY_BASE 0xA0320000u

/* The bits of the mix register of a core that the voices use: to the reverb, and dry. */
#define MIX_VOICES_WET 0x300u
#define MIX_VOICES_DRY 0xC00u

/* The room of the reverb. The original driver chose it itself (its module names the sound library's
 * effect call), and which room is not known. Assumption until compared with the original's sound. */
#define REVERB_ROOM ZA_REVERB_STUDIO_C

int x3_snd_log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x3.sound");
    return channel;
}

void x3_snd_lock(void) {
    if (x3_snd.bank != NULL)
        za_lock(x3_snd.bank);
}

void x3_snd_unlock(void) {
    if (x3_snd.bank != NULL)
        za_unlock(x3_snd.bank);
}

static int clamp_int(int value, int low, int high) {
    return value < low ? low : value > high ? high : value;
}

static bool channel_valid(int channel) {
    return channel >= 1 && channel < X3_SND_CHANNELS;
}

static bool voice_active(int voice) {
    ZaVoiceInfo info;

    za_voice_info(x3_snd.bank, voice, &info);
    return info.active;
}

/* ---- The laws (from SNDFI.IRX) ---- */

/* Pan shaping S-curve from SNDFI.IRX (.data 0x12218, used at 0x50b8). */
static const uint8_t s_sndfi_pan_table[128] = {
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   1,   1,   1,   1,
      1,   2,   2,   2,   2,   3,   3,   4,   4,   5,   5,   6,   7,   7,   8,   9,
     10,  11,  12,  13,  14,  15,  16,  17,  19,  20,  21,  23,  24,  26,  28,  29,
     31,  33,  35,  37,  39,  41,  43,  46,  48,  50,  52,  54,  56,  58,  60,  62,
     64,  66,  68,  70,  72,  74,  76,  78,  80,  82,  84,  87,  89,  91,  93,  94,
     96,  98, 100, 101, 103, 104, 106, 107, 108, 110, 111, 112, 113, 114, 115, 116,
    117, 118, 119, 119, 120, 121, 121, 122, 123, 123, 124, 124, 124, 125, 125, 125,
    126, 126, 126, 126, 126, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127,
};

static int32_t sra32(int32_t x, int shift) {
    if (x >= 0)
        return x >> shift;
    return -((int32_t)(((uint32_t)(-x) + ((1u << shift) - 1u)) >> shift));
}

static uint32_t next_rng(void) {
    uint32_t x = x3_snd.rng_state;

    if (x == 0)
        x = 0x12345678u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    x3_snd.rng_state = x;
    return x;
}

/* Looks up a 0..127 velocity / layer level in the bank's T2 curve table (0..255), matching
 * SNDFI.IRX 0x4d60. Falls back to linear scaling when a bank carries no T2 table. */
static uint32_t velocity_curve(int slot, int sample_slot, int curve, int level) {
    const X3SndBankSlot *s = &x3_snd.slots[slot];

    level = clamp_int(level, 0, LEVEL_MAX);
    if ((!s->loaded || s->t2 == 0 || s->t2_curves == 0) && sample_slot >= 0 && sample_slot < X3_SND_BANK_SLOTS)
        s = &x3_snd.slots[sample_slot];
    if (s->loaded && s->t2 != 0 && s->t2_curves > 0 && s->table != NULL) {
        uint32_t idx = (uint32_t)curve < s->t2_curves ? (uint32_t)curve : 0u;
        uint32_t at = s->t2 + 4u + idx * 128u + (uint32_t)level;

        if (at < s->table_size)
            return s->table[at];
    }
    return level == 0 ? 1u : (uint32_t)((level * 255) / LEVEL_MAX);
}

/* One linear multiply-shift stage of SNDFI.IRX 0x4d8c..0x4f2c: (v * factor) >> shift, +1 if nonzero. */
static uint32_t sndfi_scale(uint32_t v, uint32_t factor, int shift) {
    v = (v * factor) >> shift;
    if (v != 0)
        v++;
    return v;
}

/* The volume of a voice (0..255), matching SNDFI.IRX 0x4d24: velocity through T2, then linear
 * scaling by tone volume (0..255 >> 8), MIDI CC7 (and expression kept at 127 since SNDFI.IRX
 * ignores CC11), game channel volume (>> 7) and master volume (127 >> 7). */
static uint32_t voice_level(const X3SndVoice *v) {
    const X3SndChannel *ch = &x3_snd.channels[v->channel];
    uint32_t vol = velocity_curve(v->slot, v->sample_slot, v->vel_curve, v->level);

    vol = sndfi_scale(vol, v->tone_volume, 8);
    if (v->sequence) {
        const X3SndMidiChannel *m = &ch->midi[v->midi];

        vol = sndfi_scale(vol, m->volume, 7);
        vol = sndfi_scale(vol, m->expression, 7);
    }
    vol = sndfi_scale(vol, ch->volume, 7);
    vol = sndfi_scale(vol, LEVEL_MAX, 7);
    return vol > 255u ? 255u : vol;
}

/* The pan of a voice (0 left, 64 centre, 127 right), matching SNDFI.IRX 0x511c: an explicit game
 * channel pan overrides the tone/MIDI pan; otherwise bit 7 of tone pan selects the MIDI channel's
 * CC10 pan (centre for tone cues). */
static int voice_pan(const X3SndVoice *v) {
    const X3SndChannel *ch = &x3_snd.channels[v->channel];
    int pan;

    if (!ch->centre)
        pan = ch->pan;
    else if (v->tone_pan_from_midi)
        pan = v->sequence ? ch->midi[v->midi].pan : PAN_CENTRE;
    else
        pan = v->tone_pan;
    return clamp_int(pan, 0, LEVEL_MAX);
}

/* Balance S-curve pan law of SNDFI.IRX 0x50b8 + 0x4088: centre (64) gives 64/64 on both sides
 * (vol * 64 -> 0..0x3FC0). In mono output both sides take the average of L and R. */
static void pan_law(uint32_t vol, int pan, int16_t *left, int16_t *right) {
    uint32_t pv = s_sndfi_pan_table[clamp_int(pan, 0, LEVEL_MAX)];
    uint32_t pl;
    uint32_t pr;
    int32_t vl;
    int32_t vr;

    if (pv < 64u) {
        pl = 64u;
        pr = pv;
    } else if (pv == 64u) {
        pl = 64u;
        pr = 64u;
    } else {
        pl = 127u - pv;
        pr = 64u;
    }
    vl = (int32_t)(vol * pl);
    vr = (int32_t)(vol * pr);
    if (!x3_snd.stereo) {
        vl = (vl + vr) >> 1;
        vr = vl;
    }
    *left = (int16_t)clamp_int(vl, 0, VOICE_VOLUME_FULL);
    *right = (int16_t)clamp_int(vr, 0, VOICE_VOLUME_FULL);
}

/* The pitch of a voice as an SPU2 4.12 pitch word, matching SNDFI.IRX 0x5518 + 0x577c:
 * positive pitch bend adds +1 so bend=127 reaches full +bend_up semitones, and cents >= 2400
 * returns 0x4000 (which SNDFI.IRX rejects at Note On and skips on live bend updates). */
static uint16_t voice_pitch(const X3SndVoice *v) {
    int32_t cents = v->cents;
    double pitch;

    if (v->sequence) {
        const X3SndMidiChannel *m = &x3_snd.channels[v->channel].midi[v->midi];
        int32_t delta = (int32_t)m->bend - BEND_CENTRE;

        if (delta != 0) {
            int32_t range;
            int32_t prod;
            int32_t semi;
            int32_t frac;

            if (delta > 0) {
                delta += 1;
                range = v->bend_up > 0 ? v->bend_up : m->bend_range;
            } else {
                range = v->bend_down > 0 ? v->bend_down : m->bend_range;
            }
            prod = delta * (range << 8);
            semi = sra32(prod, 14);
            frac = (sra32(prod, 6) & 0xFF) >> 2;
            cents += semi * CENTS_PER_SEMITONE + (frac * CENTS_PER_SEMITONE) / BEND_CENTRE;
        }
    }
    if (cents >= 2400)
        return 0x4000u;
    pitch = ZA_PITCH_UNITY * exp2((double)cents / CENTS_PER_OCTAVE);
    if (pitch >= 0x4000)
        return 0x4000u;
    if (pitch < 0)
        return 0;
    return (uint16_t)pitch;
}

static void core_switches_apply(int core) {
    uint32_t bits = x3_snd.mix_bits[core];
    uint32_t wet = (bits & MIX_VOICES_WET) ? x3_snd.voice_wet_mask[core] : 0u;
    uint32_t dry = (bits & MIX_VOICES_DRY) ? x3_snd.voice_dry_mask[core] : 0u;

    za_core_switches(x3_snd.bank, core, 0, 0, wet, dry);
}

static uint8_t voice_base_mix(int slot, int midi, const X3SndTone *tone) {
    if ((tone->mix & 0x80) == 0)
        return tone->mix & 0x0Fu;
    if (slot >= 0 && slot < X3_SND_BANK_SLOTS && x3_snd.slots[slot].loaded &&
        midi >= 0 && midi < X3_SND_MIDI_CHANNELS)
        return x3_snd.slots[slot].midi_mix[midi];
    return 0x0Fu;
}

static uint8_t voice_resolve_mix(int channel, uint8_t base_mix) {
    uint8_t mix = base_mix;

    if (channel > 0 && channel < 256) {
        uint8_t en = x3_snd.enabled[channel];

        if (en == 1)
            mix |= 0x0Cu;
        else if (en == 2)
            mix &= 0x33u;
    }
    return mix;
}

static void voice_apply_mix(int voice) {
    const X3SndVoice *v = &x3_snd.voices[voice];
    uint8_t mix = voice_resolve_mix(v->channel, v->base_mix);
    int core = voice / ZA_VOICES_PER_CORE;
    uint32_t bit = 1u << (voice % ZA_VOICES_PER_CORE);

    if (mix & 0x0Cu)
        x3_snd.voice_wet_mask[core] |= bit;
    else
        x3_snd.voice_wet_mask[core] &= ~bit;
    if (mix & 0x03u)
        x3_snd.voice_dry_mask[core] |= bit;
    else
        x3_snd.voice_dry_mask[core] &= ~bit;
    core_switches_apply(core);
}

/* ---- Voices ---- */

static void voice_apply_volume(int voice) {
    const X3SndVoice *v = &x3_snd.voices[voice];
    ZaVoiceParams params;

    memset(&params, 0, sizeof(params));
    if (!v->frozen)
        pan_law(voice_level(v), voice_pan(v), &params.volume_left, &params.volume_right);
    za_voice_set(x3_snd.bank, voice, &params, ZA_VOICE_VOLUME_LEFT | ZA_VOICE_VOLUME_RIGHT);
}

static void voice_apply_pitch(int voice) {
    ZaVoiceParams params;

    memset(&params, 0, sizeof(params));
    if (x3_snd.voices[voice].frozen) {
        params.pitch = 0;
    } else {
        uint16_t pitch = voice_pitch(&x3_snd.voices[voice]);

        /* SNDFI.IRX 0x6574: skip writing SPU2 pitch when out of hardware range (>= 0x4000). */
        if (pitch > ZA_PITCH_MAX)
            return;
        params.pitch = pitch;
    }
    za_voice_set(x3_snd.bank, voice, &params, ZA_VOICE_PITCH);
}

static void voice_release(int voice) {
    x3_snd.voices[voice].held = false;
    za_voice_key(x3_snd.bank, 0, (uint64_t)1 << voice);
}

/* Takes a voice for a note of the given priority (0 = highest, 255 = lowest, matching SNDFI.IRX):
 * an idle voice first, else the one of the lowest priority (largest value) not outranking the new
 * note, released voices before held ones and the oldest among equals. -1 when every voice strictly
 * outranks the incoming note. */
static int voice_allocate(int priority) {
    int best = -1;
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        if (!x3_snd.voices[voice].used || !voice_active(voice)) {
            x3_snd.voices[voice].used = false;
            return voice;
        }
    }
    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        const X3SndVoice *v = &x3_snd.voices[voice];
        const X3SndVoice *b;

        if (v->priority < priority)
            continue;
        if (best < 0) {
            best = voice;
            continue;
        }
        b = &x3_snd.voices[best];
        if (v->held != b->held) {
            if (!v->held)
                best = voice;
            continue;
        }
        if (v->priority != b->priority) {
            if (v->priority > b->priority)
                best = voice;
            continue;
        }
        if ((int32_t)(v->age - b->age) < 0)
            best = voice;
    }
    return best;
}

/* Enforces a T4 key record's voice-limit group (+0x14..+0x17, matching SNDFI.IRX 0x4740):
 *   - 0x80-only: caps same slot + same key_index (releases oldest)
 *   - 0x01 / 0x02: caps same slot + same voice_group
 *   - 0x04 / 0x08: caps globally across slots by voice_group
 * When at max_voices in group mode, rejects Note On if all active voices in the group outrank
 * new_priority (v->priority <= new_priority for 0x02/0x08, v->priority < new_priority for
 * 0x01/0x04), otherwise releases the lowest-priority (largest priority value, oldest on tie) voice. */
static bool voice_group_limit(int slot, uint16_t key_index, const X3SndTone *tone, uint8_t new_priority) {
    uint8_t flags = tone->poly_flags & 0x8Fu;
    bool same_key;
    bool slot_scoped;
    bool strict;

    if (flags == 0 || tone->max_voices == 0)
        return true;
    same_key = (flags & 0x0Fu) == 0;
    slot_scoped = (flags & 0x03u) != 0;
    strict = (flags & 0x0Au) != 0;

    for (;;) {
        int count = 0;
        int eligible_count = 0;
        int victim = -1;
        int voice;

        for (voice = 0; voice < X3_SND_VOICES; voice++) {
            const X3SndVoice *v = &x3_snd.voices[voice];
            uint8_t vflags;

            if (!v->used || !v->held || v->sequence)
                continue;
            if (!voice_active(voice)) {
                x3_snd.voices[voice].used = false;
                x3_snd.voices[voice].held = false;
                continue;
            }
            vflags = v->poly_flags & 0x8Fu;
            if (same_key) {
                if (vflags != 0x80u || v->slot != slot || v->key_index != key_index)
                    continue;
            } else if (slot_scoped) {
                if ((vflags & 0x03u) == 0 || v->slot != slot || v->voice_group != tone->voice_group)
                    continue;
            } else if ((flags & 0x0Cu) != 0) {
                if ((vflags & 0x0Cu) == 0 || v->voice_group != tone->voice_group)
                    continue;
            } else {
                return true;
            }
            count++;
            if (same_key) {
                eligible_count++;
                if (victim < 0 || (int32_t)(v->age - x3_snd.voices[victim].age) < 0)
                    victim = voice;
            } else {
                bool eligible = strict ? (v->priority > new_priority) : (v->priority >= new_priority);

                if (!eligible)
                    continue;
                eligible_count++;
                if (victim < 0 || v->priority > x3_snd.voices[victim].priority ||
                    (v->priority == x3_snd.voices[victim].priority &&
                     (int32_t)(v->age - x3_snd.voices[victim].age) < 0))
                    victim = voice;
            }
        }
        if (count < tone->max_voices)
            return true;
        if (victim < 0 || eligible_count < count - tone->max_voices + 1)
            return false;
        voice_release(victim);
    }
}

void x3_snd_voice_start(int channel, int midi, int note, int level, int slot, int sample_slot, const X3SndTone *tone,
                        bool sequence, int key_index) {
    const X3SndChannel *ch = &x3_snd.channels[channel];
    int owner = -1;
    const X3SndBankSlot *bank;
    const X3SndSample *sample;
    ZaVoiceParams params;
    X3SndVoice pending;
    X3SndVoice *v;
    uint16_t pitch;
    uint8_t base_prio;
    int voice;

    if (tone == NULL || !tone->used)
        return;
    owner = x3_snd_bank_sample_owner(sample_slot);
    if (owner < 0)
        return;
    bank = &x3_snd.slots[owner];
    if (tone->sample >= bank->sample_count)
        return;
    sample = &bank->samples[tone->sample];
    if (sample->size < ZA_BLOCK_BYTES)
        return;

    memset(&pending, 0, sizeof(pending));
    pending.used = true;
    pending.held = true;
    pending.channel = (uint8_t)channel;
    pending.midi = (uint8_t)midi;
    pending.note = (uint8_t)note;
    pending.slot = (uint8_t)slot;
    pending.sample_slot = (uint8_t)owner;
    pending.sequence = sequence;
    base_prio = sequence ? x3_snd.seq_priority_base : TONE_PRIORITY_BASE_DEFAULT;
    pending.stop_immune = (tone->priority_byte & 0x80u) != 0;
    {
        unsigned int sum = (unsigned int)tone->priority_byte + (unsigned int)base_prio;
        pending.priority = pending.stop_immune ? 0u : (uint8_t)(sum > 255u ? 255u : sum);
    }
    pending.base_mix = voice_base_mix(slot, midi, tone);
    pending.level = (uint8_t)clamp_int(level, 0, LEVEL_MAX);
    pending.tone_volume = tone->volume;
    pending.tone_pan = tone->pan;
    pending.tone_pan_from_midi = tone->pan_from_midi;
    pending.vel_curve = tone->vel_curve;
    pending.bend_up = tone->bend_up;
    pending.bend_down = tone->bend_down;
    pending.cents = tone->tune;
    if (sequence)
        pending.cents += (note - X3_SND_REFERENCE_NOTE) * CENTS_PER_SEMITONE;
    /* SNDFI.IRX 0x5660..0x56b8: random pitch detune in [-detune, +detune - 1] cents, cached per voice. */
    if (tone->detune > 0) {
        uint32_t span = (uint32_t)tone->detune * 2u;
        int32_t offset = (int32_t)(next_rng() % span) - (int32_t)tone->detune;

        pending.cents += offset;
    }
    pending.frozen = ch->paused;
    pending.has_group = !sequence && tone->has_group;
    pending.poly_flags = tone->poly_flags;
    pending.voice_group = tone->voice_group;
    pending.key_index = (uint16_t)key_index;

    /* SNDFI.IRX 0x3bf4: notes whose pitch reaches >= 0x4000 (cents >= +2400) are rejected before
     * allocating or starting a voice. */
    pitch = voice_pitch(&pending);
    if (pitch > ZA_PITCH_MAX)
        return;

    if (!sequence && tone->has_group &&
        !voice_group_limit(slot, (uint16_t)key_index, tone, pending.priority))
        return;
    voice = voice_allocate(pending.priority);
    if (voice < 0)
        return;
    pending.age = x3_snd.voice_age++;
    v = &x3_snd.voices[voice];
    *v = pending;

    voice_apply_mix(voice);

    memset(&params, 0, sizeof(params));
    params.sample_start = sample->address;
    params.loop_start = sample->address;
    params.pitch = v->frozen ? 0 : pitch;
    if (!v->frozen)
        pan_law(voice_level(v), voice_pan(v), &params.volume_left, &params.volume_right);
    params.envelope1 = tone->envelope1;
    params.envelope2 = tone->envelope2;
    za_voice_set(x3_snd.bank, voice, &params, ZA_VOICE_ALL);
    /* Everything the driver plays is a sound effect or an ambient sound, the music is streamed. */
    za_voice_set_group(x3_snd.bank, voice, ZA_GROUP_EFFECTS);
    za_voice_key(x3_snd.bank, (uint64_t)1 << voice, 0);
}

void x3_snd_voice_note_off(int channel, int midi, int note) {
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        X3SndVoice *v = &x3_snd.voices[voice];

        if (v->used && v->held && v->sequence && v->channel == channel && v->midi == midi && v->note == note)
            voice_release(voice);
    }
}

void x3_snd_channel_levels(int channel, int midi) {
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        const X3SndVoice *v = &x3_snd.voices[voice];

        if (v->used && v->channel == channel && (midi < 0 || (v->sequence && v->midi == midi)))
            voice_apply_volume(voice);
    }
}

void x3_snd_channel_pitch(int channel, int midi) {
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        const X3SndVoice *v = &x3_snd.voices[voice];

        if (v->used && v->sequence && v->channel == channel && v->midi == midi)
            voice_apply_pitch(voice);
    }
}

void x3_snd_channel_release(int channel) {
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        const X3SndVoice *v = &x3_snd.voices[voice];

        if (v->used && v->held && v->channel == channel)
            voice_release(voice);
    }
}

void x3_snd_slot_seq_key_off(int slot) {
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        const X3SndVoice *v = &x3_snd.voices[voice];

        if (v->used && v->held && v->sequence && v->slot == slot)
            voice_release(voice);
    }
}

static void channel_detach(int channel) {
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        X3SndVoice *v = &x3_snd.voices[voice];

        if (!v->used || v->channel != channel)
            continue;
        if (v->held)
            voice_release(voice);
        v->channel = 0;
    }
}

/* Silences the voices whose cue belongs to the slot, or whose sample lies in its range, at once:
 * the slot's memory is about to change. */
void x3_snd_slot_silence(int slot) {
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        X3SndVoice *v = &x3_snd.voices[voice];
        ZaVoiceParams params;

        if (!v->used || (v->slot != slot && v->sample_slot != slot))
            continue;
        memset(&params, 0, sizeof(params));
        za_voice_set(x3_snd.bank, voice, &params, ZA_VOICE_VOLUME_LEFT | ZA_VOICE_VOLUME_RIGHT);
        za_voice_key(x3_snd.bank, 0, (uint64_t)1 << voice);
        v->used = false;
        v->held = false;
    }
}

/* Holds or frees the voices of a channel for the pause command: a held voice keeps its place in its
 * sample (pitch 0) and is silent. Assumption until compared with the original's sound (the game's
 * callers show only that ambient loops and steps stop where they are and go on after). */
static void channel_freeze(int channel, bool frozen) {
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        X3SndVoice *v = &x3_snd.voices[voice];

        if (!v->used || v->channel != channel || v->frozen == frozen)
            continue;
        v->frozen = frozen;
        voice_apply_pitch(voice);
        voice_apply_volume(voice);
    }
}

/* ---- Channel calls ---- */

static void channel_stop(int channel) {
    X3SndChannel *ch = &x3_snd.channels[channel];

    x3_snd_channel_release(channel);
    ch->running = false;
    ch->stream_active = false;
    ch->paused = false;
}

static void call_apply(const X3SndQueued *q) {
    X3SndChannel *ch = &x3_snd.channels[q->channel];
    int i;

    switch (q->call) {
    case X3_SND_CALL_START:
        /* A new cue on a channel ends the one it played: its program stops, its voices go on to their
         * release and are detached from the channel so new channel volume/pan/centre/playing calls do
         * not alter or count the previous cue's releasing tails. */
        channel_detach(q->channel);
        ch->running = false;
        ch->stream_active = false;
        ch->paused = false;
        ch->prepared = false;
        ch->slot = (uint8_t)q->a;
        ch->kind = (uint8_t)q->b;
        ch->group = (uint8_t)q->c;
        ch->index = (uint8_t)q->d;
        ch->prepared = x3_snd_cue_prepare(q->channel);
        break;
    case X3_SND_CALL_NOTE_ON:
        if (ch->prepared && x3_snd.slots[ch->slot].loaded && x3_snd.slots[ch->slot].generation == ch->generation)
            x3_snd_cue_start(q->channel);
        break;
    case X3_SND_CALL_KEY_OFF: channel_stop(q->channel); break;
    case X3_SND_CALL_VOLUME:
        ch->volume = (uint8_t)clamp_int(q->a, 0, LEVEL_MAX);
        x3_snd_channel_levels(q->channel, -1);
        break;
    case X3_SND_CALL_PAN:
        ch->pan = (uint8_t)clamp_int(q->a & 0xFF, 0, LEVEL_MAX);
        ch->centre = false;
        x3_snd_channel_levels(q->channel, -1);
        break;
    case X3_SND_CALL_CENTRE:
        ch->centre = true;
        x3_snd_channel_levels(q->channel, -1);
        break;
    case X3_SND_CALL_ENABLE: {
        int ch_num = q->a & 0xFF;

        x3_snd.enabled[ch_num] = (uint8_t)q->b;
        if (ch_num > 0 && ch_num < X3_SND_CHANNELS) {
            for (i = 0; i < X3_SND_VOICES; i++) {
                if (x3_snd.voices[i].used && x3_snd.voices[i].channel == ch_num)
                    voice_apply_mix(i);
            }
        }
        break;
    }
    case X3_SND_CALL_COMMAND:
        switch (q->word) {
        case COMMAND_STOP_ALL:
            for (i = 1; i < X3_SND_CHANNELS; i++) {
                x3_snd.channels[i].running = false;
                x3_snd.channels[i].stream_active = false;
                x3_snd.channels[i].paused = false;
            }
            for (i = 0; i < X3_SND_VOICES; i++) {
                X3SndVoice *v = &x3_snd.voices[i];

                if (!v->used)
                    continue;
                if (v->stop_immune) {
                    if (v->frozen && v->held && v->channel != 0) {
                        v->frozen = false;
                        voice_apply_pitch(i);
                        voice_apply_volume(i);
                    }
                } else if (v->held) {
                    voice_release(i);
                }
            }
            break;
        case COMMAND_STOP_SLOT:
            for (i = 1; i < X3_SND_CHANNELS; i++) {
                if (x3_snd.channels[i].prepared && x3_snd.channels[i].slot == q->a) {
                    x3_snd.channels[i].running = false;
                    x3_snd.channels[i].stream_active = false;
                    x3_snd.channels[i].paused = false;
                }
            }
            for (i = 0; i < X3_SND_VOICES; i++) {
                X3SndVoice *v = &x3_snd.voices[i];

                if (!v->used || v->slot != q->a)
                    continue;
                if (v->stop_immune) {
                    if (v->frozen && v->held && v->channel != 0) {
                        v->frozen = false;
                        voice_apply_pitch(i);
                        voice_apply_volume(i);
                    }
                } else if (v->held) {
                    voice_release(i);
                }
            }
            break;
        case COMMAND_PAUSE:
            for (i = 1; i < X3_SND_CHANNELS; i++) {
                X3SndChannel *c = &x3_snd.channels[i];

                if (c->running || c->prepared) {
                    c->paused = true;
                    channel_freeze(i, true);
                }
            }
            break;
        case COMMAND_RESUME:
            for (i = 1; i < X3_SND_CHANNELS; i++) {
                if (x3_snd.channels[i].paused) {
                    x3_snd.channels[i].paused = false;
                    channel_freeze(i, false);
                }
            }
            break;
        case COMMAND_STEREO:
        case COMMAND_MONO:
            x3_snd.stereo = q->word == COMMAND_STEREO;
            for (i = 0; i < X3_SND_VOICES; i++) {
                if (x3_snd.voices[i].used && x3_snd.voices[i].channel != 0)
                    voice_apply_volume(i);
            }
            break;
        case COMMAND_SEQ_PRIORITY_BASE:
            x3_snd.seq_priority_base = (uint8_t)q->b;
            break;
        default: {
            static uint32_t logged;

            if (logged != q->word) {
                logged = q->word;
                zlog_write(x3_snd_log_channel(), ZLOG_INFO, "driver command 0x%08X (argument 0x%X) has no known effect",
                           q->word, q->b);
            }
            break;
        }
        }
        break;
    default: break;
    }
}

static int queue_push(X3SndCall call, int channel, int a, int b, int c, int d, uint32_t word) {
    X3SndQueued *q;
    int result = 0;

    x3_snd_lock();
    if (!x3_snd.started) {
        result = X3_SNDF_ERROR_NOT_STARTED;
    } else if (x3_snd.queue_count >= X3_SND_QUEUE) {
        zlog_write(x3_snd_log_channel(), ZLOG_WARN, "the driver's call queue is full, a call is dropped");
        result = -1;
    } else {
        q = &x3_snd.queue[(x3_snd.queue_head + x3_snd.queue_count) % X3_SND_QUEUE];
        q->call = (uint8_t)call;
        q->channel = (uint8_t)channel;
        q->a = a;
        q->b = b;
        q->c = c;
        q->d = d;
        q->word = word;
        x3_snd.queue_count++;
    }
    x3_snd_unlock();
    return result;
}

static void queue_apply(int limit) {
    while (x3_snd.queue_count > 0 && limit-- > 0) {
        X3SndQueued q = x3_snd.queue[x3_snd.queue_head];

        x3_snd.queue_head = (x3_snd.queue_head + 1) % X3_SND_QUEUE;
        x3_snd.queue_count--;
        call_apply(&q);
    }
}

/* Applies every call queued so far: before a bank operation, which the port does at once, so that the
 * calls the game made before it keep their order. Under the lock. */
void x3_snd_queue_flush(void) {
    queue_apply(X3_SND_QUEUE);
}

void x3_sndf_drain(void) {
    if (x3_snd.bank == NULL)
        return;
    x3_snd_lock();
    queue_apply(X3_SND_QUEUE);
    x3_snd_unlock();
}

int x3_sndf_channel_start(int channel, int slot, int kind, int group, int index) {
    if (!channel_valid(channel) || slot < 0 || slot >= X3_SND_BANK_SLOTS)
        return X3_SNDF_ERROR_ARGUMENT;
    return queue_push(X3_SND_CALL_START, channel, slot, kind, group, index, 0);
}

int x3_sndf_note_on(int channel) {
    return channel_valid(channel) ? queue_push(X3_SND_CALL_NOTE_ON, channel, 0, 0, 0, 0, 0) : X3_SNDF_ERROR_ARGUMENT;
}

int x3_sndf_key_off(int channel) {
    return channel_valid(channel) ? queue_push(X3_SND_CALL_KEY_OFF, channel, 0, 0, 0, 0, 0) : X3_SNDF_ERROR_ARGUMENT;
}

int x3_sndf_volume(int channel, int volume) {
    return channel_valid(channel) ? queue_push(X3_SND_CALL_VOLUME, channel, volume, 0, 0, 0, 0) : X3_SNDF_ERROR_ARGUMENT;
}

int x3_sndf_pan(int channel, int pan) {
    return channel_valid(channel) ? queue_push(X3_SND_CALL_PAN, channel, pan, 0, 0, 0, 0) : X3_SNDF_ERROR_ARGUMENT;
}

int x3_sndf_centre(int channel) {
    return channel_valid(channel) ? queue_push(X3_SND_CALL_CENTRE, channel, 0, 0, 0, 0, 0) : X3_SNDF_ERROR_ARGUMENT;
}

int x3_sndf_enable(int number, int state) {
    if (number == 0)
        return X3_SNDF_ERROR_ARGUMENT;
    /* The original sent the state 1 as it is and any other value as 2. */
    return queue_push(X3_SND_CALL_ENABLE, 0, number, state == 1 ? 1 : 2, 0, 0, 0);
}

void x3_sndf_command(int target, uint32_t word, int argument) {
    queue_push(X3_SND_CALL_COMMAND, 0, target, argument, 0, 0, word);
}

void x3_sndf_upload_block(uint32_t word, int argument) {
    zlog_write(x3_snd_log_channel(), ZLOG_DEBUG, "driver block 0x%08X, 0x%X accepted", word, argument);
}

int x3_sndf_playing(int channel) {
    int playing = 0;
    int voice;
    int i;

    if (!channel_valid(channel) || x3_snd.bank == NULL)
        return 0;
    x3_snd_lock();
    if (x3_snd_cue_running(channel))
        playing = 1;
    for (voice = 0; voice < X3_SND_VOICES && !playing; voice++) {
        if (x3_snd.voices[voice].used && x3_snd.voices[voice].channel == channel && voice_active(voice))
            playing = 1;
    }
    for (i = 0; i < x3_snd.queue_count && !playing; i++) {
        const X3SndQueued *q = &x3_snd.queue[(x3_snd.queue_head + i) % X3_SND_QUEUE];

        if (q->call == X3_SND_CALL_NOTE_ON && q->channel == channel)
            playing = 1;
    }
    x3_snd_unlock();
    return playing;
}

/* ---- Setup and the cores ---- */

void x3_sndf_setup(uint32_t table_work_bytes, uint32_t sample_area_bytes) {
    x3_snd_lock();
    x3_snd.table_work_bytes = table_work_bytes;
    x3_snd.sample_area_bytes = sample_area_bytes;
    x3_snd_unlock();
}

void x3_sndf_start(void) {
    x3_snd_lock();
    x3_snd.started = x3_snd.bank != NULL;
    x3_snd_unlock();
}

static void reverb_apply(int core) {
    ZaReverbParams params;
    bool wet = (x3_snd.mix_bits[core] & MIX_VOICES_WET) != 0;

    if (x3_snd.bank == NULL)
        return;
    memset(&params, 0, sizeof(params));
    params.type = x3_snd.reverb_loaded ? x3_snd.reverb_mode[core] : REVERB_ROOM;
    params.depth_left = x3_snd.effect_return[core][0];
    params.depth_right = x3_snd.effect_return[core][1];
    params.delay = x3_snd.reverb_loaded ? x3_snd.reverb_delay[core] : 0;
    params.feedback = x3_snd.reverb_loaded ? x3_snd.reverb_feedback[core] : 0;
    za_reverb_set(x3_snd.bank, core, &params);
    za_reverb_enable(x3_snd.bank, core, wet);
}

void x3_snd_reverb_apply_all(void) {
    int core;

    for (core = 0; core < ZA_CORES; core++)
        reverb_apply(core);
}

void x3_snd_effect_return_write(int core, int side, int value) {
    if (core < 0 || core >= ZA_CORES || side < 0 || side > 1 || x3_snd.bank == NULL)
        return;
    x3_snd_lock();
    /* The register is 16 bits wide: a level of 127 times 0x102 (0x80FE) reads as a negative depth, an
     * inverted reverb, as on the console. No preset of the game reaches it. */
    x3_snd.effect_return[core][side] = (int16_t)(uint16_t)value;
    reverb_apply(core);
    x3_snd_unlock();
}

int x3_snd_effect_return_read(int core, int side) {
    if (core < 0 || core >= ZA_CORES || side < 0 || side > 1)
        return 0;
    return (uint16_t)x3_snd.effect_return[core][side];
}

void x3_snd_core_mix(int core, uint32_t bits) {
    if (core < 0 || core >= ZA_CORES || x3_snd.bank == NULL)
        return;
    x3_snd_lock();
    x3_snd.mix_bits[core] = bits;
    core_switches_apply(core);
    reverb_apply(core);
    x3_snd_unlock();
}

/* ---- The tick ---- */

static void voices_tick(void) {
    int voice;

    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        X3SndVoice *v = &x3_snd.voices[voice];

        if (v->used && !voice_active(voice)) {
            v->used = false;
            v->held = false;
        }
    }
}

/* Runs inside za_bank_render with the bank's mutex held. */
static void driver_tick(void *user) {
    (void)user;
    x3_snd_sequences_tick();
    voices_tick();
}

/* ---- Start and stop ---- */

static void state_reset(void) {
    int channel;
    int core;

    memset(&x3_snd, 0, sizeof(x3_snd));
    x3_snd.stereo = true;
    x3_snd.seq_priority_base = SEQ_PRIORITY_BASE_DEFAULT;
    x3_snd.rng_state = 0x12345678u;
    for (core = 0; core < ZA_CORES; core++) {
        x3_snd.mix_bits[core] = MIX_VOICES_DRY;
        x3_snd.voice_wet_mask[core] = 0xFFFFFFu;
        x3_snd.voice_dry_mask[core] = 0xFFFFFFu;
        x3_snd.reverb_mode[core] = REVERB_ROOM;
    }
    for (channel = 0; channel < X3_SND_CHANNELS; channel++) {
        x3_snd.channels[channel].volume = LEVEL_MAX;
        x3_snd.channels[channel].pan = PAN_CENTRE;
        x3_snd.channels[channel].centre = true;
        x3_snd.channels[channel].priority = PRIORITY_DEFAULT;
        x3_snd_midi_defaults(&x3_snd.channels[channel]);
    }
}

int x3_snd_init_with_bank(ZaBank *bank) {
    int core;

    if (bank == NULL || za_bank_voice_count(bank) < X3_SND_VOICES)
        return -1;
    if (x3_snd.bank != NULL)
        x3_snd_shutdown();
    state_reset();
    x3_snd.scope = zmem_scope_open(ZMEM_PROCESS, "x3 sound");
    za_lock(bank);
    x3_snd.bank = bank;
    for (core = 0; core < ZA_CORES; core++)
        za_core_switches(bank, core, 0, 0, 0, 0xFFFFFF);
    za_bank_set_tick(bank, X3_SND_TICK_FRAMES, driver_tick, NULL);
    za_unlock(bank);
    return 0;
}

int x3_snd_init(void) {
    ZaBank *bank;

    if (x3_snd.bank != NULL)
        return 0;
    bank = za_bank_create(ZA_SOUND_MEMORY_SIZE, X3_SND_VOICES);
    if (bank == NULL) {
        zlog_write(x3_snd_log_channel(), ZLOG_ERROR, "the voice bank cannot be created");
        return -1;
    }
    if (x3_snd_init_with_bank(bank) != 0) {
        za_bank_destroy(bank);
        return -1;
    }
    x3_snd.owns_bank = true;
    x3_snd.device = za_dev_open(bank);
    if (x3_snd.device == NULL)
        zlog_write(x3_snd_log_channel(), ZLOG_WARN, "no sound output, the game runs silent");
    return 0;
}

void x3_snd_shutdown(void) {
    ZaBank *bank = x3_snd.bank;
    int voice;

    if (bank == NULL)
        return;
    x3_snd_streams_shutdown();
    za_lock(bank);
    za_bank_set_tick(bank, 0, NULL, NULL);
    for (voice = 0; voice < X3_SND_VOICES; voice++) {
        ZaVoiceParams params;

        memset(&params, 0, sizeof(params));
        za_voice_set(bank, voice, &params, ZA_VOICE_VOLUME_LEFT | ZA_VOICE_VOLUME_RIGHT);
    }
    za_voice_key(bank, 0, ~(uint64_t)0 >> (64 - X3_SND_VOICES));
    za_unlock(bank);
    if (x3_snd.device != NULL)
        za_dev_close(x3_snd.device);
    x3_snd_banks_shutdown();
    if (x3_snd.owns_bank)
        za_bank_destroy(bank);
    if (x3_snd.scope != NULL)
        zmem_scope_close(x3_snd.scope);
    state_reset();
}

ZaBank *x3_snd_bank(void) {
    return x3_snd.bank;
}

void x3_snd_update(void) {
    x3_snd_streams_update();
}
