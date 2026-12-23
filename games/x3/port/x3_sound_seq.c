/* Cues of the sound driver (x3_sound.h): tone cues and the item programs of sequence cues with
 * their event streams.
 *
 * The cue table T3 (formats/sound.md): its first byte is the last entry, entry i from 1 on holds the
 * offset of its item list, its group and its flags (kind 8 or 9 in the low nibble). An item list is
 * the last item and the offsets of the items, all counted from T3. The game names a cue by bank slot,
 * kind, group and item index (seBankRegister numbers the entries from the last one down). No bank of
 * the discs has two entries of the same kind and group.
 *
 * A tone cue item (kind 9): c0, then layers "df TT LL XX" (key record ((XX & 0x0F) << 7) | (TT & 0x7F)
 * of T4 at level LL & 0x7F on MIDI channel 15, followed by a VLQ wait in ms when (XX & 0x80) == 0),
 * or "a0 00 80" for a silent item, and ff at the end.
 *
 * A sequence cue item (kind 8) is a program of four-byte words after its head (40 00 01 00, the
 * first byte read as the priority of the cue):
 *   0x80A00012  stop other running sequence cues on the same bank slot and key-off its sequence voices
 *   0x80A01900  reset per-MIDI-channel pitch bend to 64 (and apply T0 defaults if not yet initialized)
 *   0x00oooooo  play the event stream at item + o, then go on with the next word
 *   0x91oooooo  play the event stream at item + o, then end (o = 0 ends at once)
 *   0x90oooooo  go on with the word at item + o (the loops of ambient sounds)
 *
 * An event stream: MIDI-like events with a status byte (note 0x9n, controller 0xBn, program 0xCn,
 * pitch bend 0xEn with one data byte) or running status. When the last data byte of an event has bit
 * 7 set, the bit is dropped and no wait follows, else a wait in milliseconds follows as a MIDI
 * variable-length number. A note of velocity 0 is a note off. ff 2f 00 ends the stream. Events are
 * played on the driver's tick: an event at time T after the stream's start plays at the first tick
 * at or after T. */
#include "x3_sound_internal.h"

#include "zohar/zlog.h"

#include <string.h>

#define ITEM_TONE_START 0xC0
#define ITEM_TONE_SILENT 0xA0
#define ITEM_END 0xFF
#define KIND_SEQUENCE 8
#define KIND_TONE 9

#define WORD_KIND(word) ((word) >> 24)
#define WORD_OFFSET(word) ((word) & 0xFFFFFFu)
#define WORD_PLAY 0x00
#define WORD_PLAY_END 0x91
#define WORD_GOTO 0x90
#define WORD_PARAMETER 0x80
#define PARAM_STOP_SLOT_SEQ 0x80A00012u
#define PARAM_RESET_BEND 0x80A01900u

#define CC_DATA_ENTRY 6
#define CC_VOLUME 7
#define CC_PAN 10
#define CC_RPN_LSB 100
#define CC_RPN_MSB 101
#define CC_ALL_SOUND_OFF 120
#define CC_ALL_NOTES_OFF 123
#define PARAMETER_NONE 0x7F
#define BEND_RANGE_DEFAULT 2

/* The most events, and program words, one channel plays in one tick: a bound for data that would
 * loop without a wait. */
#define STEPS_PER_TICK 4096

static const uint8_t *bank_bytes(const X3SndChannel *ch) {
    return x3_snd.slots[ch->slot].table;
}

static uint32_t bank_size(const X3SndChannel *ch) {
    return x3_snd.slots[ch->slot].table_size;
}

void x3_snd_midi_defaults(X3SndChannel *ch) {
    int i;

    for (i = 0; i < X3_SND_MIDI_CHANNELS; i++) {
        X3SndMidiChannel *m = &ch->midi[i];

        memset(m, 0, sizeof(*m));
        m->volume = 127;
        m->expression = 127;
        m->pan = 64;
        m->bend = 64;
        m->bend_range = BEND_RANGE_DEFAULT;
        m->parameter_msb = PARAMETER_NONE;
        m->parameter_lsb = PARAMETER_NONE;
    }
}

static void apply_t0_defaults(X3SndChannel *ch) {
    const X3SndBankSlot *s;
    int m;

    if (ch->t0_applied || ch->slot >= X3_SND_BANK_SLOTS)
        return;
    s = &x3_snd.slots[ch->slot];
    if (!s->loaded)
        return;
    for (m = 0; m < X3_SND_MIDI_CHANNELS; m++) {
        uint8_t prog = s->midi_program[m];
        int sample_slot;

        if (prog != 0xFF && x3_snd_bank_program(ch->slot, prog, &sample_slot) != NULL)
            ch->midi[m].program = prog;
    }
    ch->t0_applied = true;
}

bool x3_snd_cue_prepare(int channel) {
    X3SndChannel *ch = &x3_snd.channels[channel];
    const X3SndBankSlot *s = &x3_snd.slots[ch->slot];
    const uint8_t *b = s->table;
    uint32_t t3 = s->t3;
    uint32_t list = 0;
    int last;
    int entry;

    ch->generation = s->generation;
    if (!s->loaded || t3 == 0 || t3 + 4 > s->table_size)
        return false;
    last = b[t3];
    for (entry = last + 1; entry >= 1; entry--) {
        uint32_t at = t3 + 4 * (uint32_t)entry;

        if (at + 4 > s->table_size)
            return false;
        if ((b[at + 3] & 0x0F) == ch->kind && b[at + 2] == ch->group) {
            list = t3 + x3_snd_le16(b + at);
            break;
        }
    }
    if (list == 0 || list + 4 > s->table_size || (uint32_t)ch->index > x3_snd_le32(b + list) ||
        list + 8 + 4 * (uint32_t)ch->index > s->table_size)
        return false;
    ch->item = t3 + x3_snd_le32(b + list + 4 + 4 * (uint32_t)ch->index);
    return ch->item < s->table_size;
}

/* ---- Event streams ---- */

static bool read_wait(const uint8_t *b, uint32_t end, uint32_t *at, uint32_t *value) {
    uint32_t result = 0;
    int i;

    for (i = 0; i < 4; i++) {
        uint8_t byte;

        if (*at >= end)
            return false;
        byte = b[(*at)++];
        result = (result << 7) | (byte & 0x7F);
        if (!(byte & 0x80)) {
            *value = result;
            return true;
        }
    }
    return false;
}

/* Plays one event of a kind-9 tone cue stream (0xDF TT LL XX, 0xA0 silent/delay, 0xFF end).
 * Returns false at the end of the item. */
static bool tone_stream_event(int channel) {
    X3SndChannel *ch = &x3_snd.channels[channel];
    const X3SndBankSlot *s = &x3_snd.slots[ch->slot];
    const uint8_t *b = s->table;
    uint32_t end = s->table_size;
    uint8_t status;

    if (ch->stream >= end)
        return false;
    status = b[ch->stream];
    if (status & 0x80) {
        ch->stream++;
    } else {
        status = ch->running_status;
        if (!(status & 0x80))
            return false;
    }
    if (status == ITEM_END)
        return false;
    ch->running_status = status;
    if ((status & 0xF0) == 0xD0) {
        uint8_t tt;
        uint8_t ll;
        uint8_t xx;
        int key;
        int level;

        if (ch->stream + 3 > end)
            return false;
        tt = b[ch->stream++];
        ll = b[ch->stream++];
        xx = b[ch->stream++];
        key = ((xx & 0x0F) << 7) | (tt & 0x7F);
        level = ll & 0x7F;
        if (key < s->key_count)
            x3_snd_voice_start(channel, 15, X3_SND_REFERENCE_NOTE, level, ch->slot, ch->slot, &s->keys[key], false,
                               key);
        if ((xx & 0x80) == 0) {
            uint32_t ms;

            if (!read_wait(b, end, &ch->stream, &ms))
                return false;
            ch->event_ms += ms;
        }
        return true;
    }
    if (status == ITEM_TONE_SILENT) {
        uint8_t d1;

        if (ch->stream + 2 > end || (b[ch->stream] & 0x80) != 0)
            return false;
        ch->stream++;
        d1 = b[ch->stream++];
        if ((d1 & 0x80) == 0) {
            uint32_t ms;

            if (!read_wait(b, end, &ch->stream, &ms))
                return false;
            ch->event_ms += ms;
        }
        return true;
    }
    {
        int count = (status & 0xF0) == 0xC0 || (status & 0xF0) == 0xE0 ? 1 : 2;
        bool wait = true;
        int i;

        for (i = 0; i < count; i++) {
            uint8_t d;

            if (ch->stream >= end)
                return false;
            d = b[ch->stream++];
            if (d & 0x80) {
                wait = false;
                break;
            }
        }
        if (wait) {
            uint32_t ms;

            if (!read_wait(b, end, &ch->stream, &ms))
                return false;
            ch->event_ms += ms;
        }
    }
    return true;
}

/* Silences a voice at once: its volume goes to 0 and it is released. */
static void voice_silence(int voice) {
    ZaVoiceParams params;

    memset(&params, 0, sizeof(params));
    za_voice_set(x3_snd.bank, voice, &params, ZA_VOICE_VOLUME_LEFT | ZA_VOICE_VOLUME_RIGHT);
    za_voice_key(x3_snd.bank, 0, (uint64_t)1 << voice);
    x3_snd.voices[voice].used = false;
    x3_snd.voices[voice].held = false;
}

static void control_change(int channel, int midi, int controller, int value) {
    X3SndMidiChannel *m = &x3_snd.channels[channel].midi[midi];

    switch (controller) {
    case CC_VOLUME:
        m->volume = (uint8_t)value;
        x3_snd_channel_levels(channel, midi);
        break;
    case CC_PAN:
        m->pan = (uint8_t)value;
        x3_snd_channel_levels(channel, midi);
        break;
    case CC_RPN_LSB: m->parameter_lsb = (uint8_t)value; break;
    case CC_RPN_MSB: m->parameter_msb = (uint8_t)value; break;
    case CC_DATA_ENTRY:
        if (m->parameter_msb == 0 && m->parameter_lsb == 0) {
            m->bend_range = (uint8_t)value;
            x3_snd_channel_pitch(channel, midi);
        }
        break;
    case CC_ALL_SOUND_OFF: {
        int voice;

        for (voice = 0; voice < X3_SND_VOICES; voice++) {
            const X3SndVoice *v = &x3_snd.voices[voice];

            if (v->used && v->sequence && v->channel == channel && v->midi == midi)
                voice_silence(voice);
        }
        break;
    }
    case CC_ALL_NOTES_OFF: {
        int note;

        for (note = 0; note < 128; note++)
            x3_snd_voice_note_off(channel, midi, note);
        break;
    }
    default: break; /* controller 38 (data entry LSB) and the others have no effect */
    }
}

static void note_on(int channel, int midi, int note, int velocity) {
    X3SndChannel *ch = &x3_snd.channels[channel];
    const X3SndTone *tone;
    int sample_slot;

    /* SNDFI.IRX 0x6844..0x6888: velocity 0 is Note Off; velocity > 0 starts a new voice without
     * cutting existing voices of the same note. */
    if (velocity == 0) {
        x3_snd_voice_note_off(channel, midi, note);
        return;
    }
    tone = x3_snd_bank_program(ch->slot, ch->midi[midi].program, &sample_slot);
    if (tone != NULL)
        x3_snd_voice_start(channel, midi, note, velocity, ch->slot, sample_slot, tone, true, 0);
}

/* Plays one event. Returns false at the end of the stream. */
static bool stream_event(int channel) {
    X3SndChannel *ch = &x3_snd.channels[channel];
    const uint8_t *b = bank_bytes(ch);
    uint32_t end = bank_size(ch);
    uint8_t status;
    int data[2] = {0, 0};
    int count;
    int midi;
    int i;
    bool wait = true;

    if (ch->stream >= end)
        return false;
    status = b[ch->stream];
    if (status & 0x80) {
        ch->stream++;
    } else {
        status = ch->running_status;
        if (!(status & 0x80))
            return false;
    }
    if (status == 0xFF)
        return false; /* ff 2f 00, the only meta event of the streams */
    ch->running_status = status;
    count = (status & 0xF0) == 0xC0 || (status & 0xF0) == 0xD0 || (status & 0xF0) == 0xE0 ? 1 : 2;
    for (i = 0; i < count; i++) {
        if (ch->stream >= end)
            return false;
        data[i] = b[ch->stream++];
        if (data[i] & 0x80) {
            data[i] &= 0x7F;
            wait = false;
            break;
        }
    }
    midi = status & 0x0F;
    switch (status & 0xF0) {
    case 0x80: x3_snd_voice_note_off(channel, midi, data[0]); break;
    case 0x90: note_on(channel, midi, data[0], data[1]); break;
    case 0xB0: control_change(channel, midi, data[0], data[1]); break;
    case 0xC0: {
        int sample_slot;

        /* SNDFI.IRX 0x7ac8..0x7ad4: ignore out-of-range / unused program changes. */
        if (x3_snd_bank_program(ch->slot, data[0], &sample_slot) != NULL)
            ch->midi[midi].program = (uint8_t)data[0];
        break;
    }
    case 0xE0:
        ch->midi[midi].bend = (uint8_t)data[0];
        x3_snd_channel_pitch(channel, midi);
        break;
    default: break;
    }
    if (wait) {
        uint32_t ms;

        if (!read_wait(b, end, &ch->stream, &ms))
            return false;
        ch->event_ms += ms;
    }
    return true;
}

static void stream_begin(X3SndChannel *ch, uint32_t at, bool end_after) {
    ch->stream_active = true;
    ch->end_after_stream = end_after;
    ch->stream = at;
    ch->running_status = 0;
    ch->clock_ms = 0;
    ch->event_ms = 0;
}

/* Runs the item program and the stream of a channel up to its clock. */
static void program_run(int channel) {
    X3SndChannel *ch = &x3_snd.channels[channel];
    const uint8_t *b = bank_bytes(ch);
    uint32_t end = bank_size(ch);
    int steps = 0;

    while (ch->running && steps++ < STEPS_PER_TICK) {
        uint32_t word;

        if (ch->stream_active) {
            bool ok;

            if (ch->event_ms > ch->clock_ms)
                return;
            ok = ch->kind == KIND_TONE ? tone_stream_event(channel) : stream_event(channel);
            if (ok)
                continue;
            ch->stream_active = false;
            if (ch->end_after_stream)
                ch->running = false;
            continue;
        }
        if (ch->word + 4 > end) {
            ch->running = false;
            break;
        }
        word = x3_snd_le32(b + ch->word);
        ch->word += 4;
        switch (WORD_KIND(word)) {
        case WORD_PLAY:
            if (WORD_OFFSET(word) != 0)
                stream_begin(ch, ch->item + WORD_OFFSET(word), false);
            break;
        case WORD_PLAY_END:
            if (WORD_OFFSET(word) == 0)
                ch->running = false;
            else
                stream_begin(ch, ch->item + WORD_OFFSET(word), true);
            break;
        case WORD_GOTO: ch->word = ch->item + WORD_OFFSET(word); break;
        case WORD_PARAMETER:
            if (word == PARAM_STOP_SLOT_SEQ) {
                int other;

                for (other = 1; other < X3_SND_CHANNELS; other++) {
                    X3SndChannel *c = &x3_snd.channels[other];

                    if (other != channel && c->running && c->kind == KIND_SEQUENCE && c->slot == ch->slot) {
                        c->running = false;
                        c->stream_active = false;
                    }
                }
                x3_snd_slot_seq_key_off(ch->slot);
            } else if (word == PARAM_RESET_BEND) {
                int m;

                for (m = 0; m < X3_SND_MIDI_CHANNELS; m++) {
                    ch->midi[m].bend = 64;
                    x3_snd_channel_pitch(channel, m);
                }
                apply_t0_defaults(ch);
            }
            break;
        default: ch->running = false; break;
        }
    }
}

void x3_snd_cue_start(int channel) {
    X3SndChannel *ch = &x3_snd.channels[channel];
    const uint8_t *b = bank_bytes(ch);

    ch->running = false;
    ch->stream_active = false;
    ch->t0_applied = false;
    x3_snd_midi_defaults(ch);
    if (ch->kind == KIND_TONE) {
        if (ch->item >= bank_size(ch) || b[ch->item] != ITEM_TONE_START)
            return;
        ch->priority = 64;
        ch->running = true;
        stream_begin(ch, ch->item + 1, true);
        program_run(channel);
        return;
    }
    if (ch->kind != KIND_SEQUENCE || ch->item + 4 > bank_size(ch))
        return;
    apply_t0_defaults(ch);
    /* The first byte of the head as the priority of the cue: 0x40 in every item. Assumption until
     * compared with the original's sound. */
    ch->priority = b[ch->item] & 0x7F;
    ch->word = ch->item + 4;
    ch->running = true;
    program_run(channel);
}

void x3_snd_sequences_tick(void) {
    int channel;

    for (channel = 1; channel < X3_SND_CHANNELS; channel++) {
        X3SndChannel *ch = &x3_snd.channels[channel];

        if (!ch->running || ch->paused)
            continue;
        if (!x3_snd.slots[ch->slot].loaded || x3_snd.slots[ch->slot].generation != ch->generation) {
            x3_snd_channel_release(channel);
            ch->running = false;
            ch->stream_active = false;
            continue;
        }
        if (ch->stream_active)
            ch->clock_ms += X3_SND_TICK_MS;
        program_run(channel);
    }
}

bool x3_snd_cue_running(int channel) {
    return x3_snd.channels[channel].running;
}
