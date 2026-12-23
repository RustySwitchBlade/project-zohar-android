#include "ssd/ssd_main.h"
#include "ssd/ssd_chan.h"
#include "ssd/ssd_data.h"
#include "ssd/ssd_dev.h"
#include "ssd/ssd_init.h"
#include "ssd/ssd_lfo.h"
#include "ssd/ssd_midi.h"
#include "ssd/ssd_out.h"
#include "ssd/ssd_seq.h"
#include "ssd/ssd_trap.h"
#include "ssd/ssd_voic.h"

/* Sequence stream opcodes. Commands start at 0x80 and SsdSeqFuncTrap is indexed by opcode - 0x80. */
#define SSD_SEQ_COMMAND_BASE 0x80
#define SSD_SEQ_REST 0x88
#define SSD_SEQ_TIE 0x89
#define SSD_SEQ_STOP 0x90
#define SSD_SEQ_LOOP_END 0x99
#define SSD_SEQ_LOOP_ESCAPE 0x9a
#define SSD_SEQ_SLUR_OFF 0xc1

/* Gate ratio (sixteenths of the note length) that plays the whole note. */
#define SSD_TRACK_GATE_RATIO_FULL 16

#define SSD_NOTES_PER_OCTAVE 12

void x1_SsdDeviceVoiceEvent(SsdMidiDevice *device);
void x1_SsdCommonControl(SsdGlobalWork *work);
void x1_SsdMainSequenceProcess(SsdGlobalWork *work);
void x1_SsdMidiTrackSequence(void);
void x1_SsdGetEnvx(void);
void x1_SsdVoiceEvent(void);
void x1_SsdNormalTrackEffect(SsdSequence *sequence);
void x1_SsdNormalTrackGate(SsdSequence *sequence);
void x1_SsdNormalTrackSequence(SsdSequence *sequence);
void x1_SsdEffectTrackSequence(SsdSequence *sequence);

/* The driver's tick, 500 times per second: runs the sequence, MIDI, LFO and voice processing and the registered
 * processes. */
void x1_SsdSeqInterruptProcess(SsdGlobalWork *work) {
    SsdProc *callback;

    if (work->flags & SSD_FLAG_SUSPENDED) {
        return;
    }
    if (++work->interrupt_count & 1) {
        x1_SsdCommonControl(work);
    }
    x1_SsdMainSequenceProcess(work);
    x1_SsdMidiTrackSequence();
    x1_SsdGetEnvx();
    x1_SsdLfoControlProc(work);
    x1_SsdVoiceEvent();
    x1_SsdSetVoiceKeyon();
    x1_SsdSetVoiceKeyoff();

    callback = x1_SsdWork.processes;
    while (callback != 0) {
        SsdProcCallback process = callback->callback;
        void *argument = callback->argument;
        callback = callback->next;
        process(work, argument);
    }
    /* The original added the timer counts this pass took to processing_ticks. The tick now
     * runs inside the mix and its cost is not measured, so only the passes are counted. */
    ++work->measured_interrupts;
}

/* Advances the master and CD fades and applies the output volumes that changed. */
void x1_SsdCommonControl(SsdGlobalWork *work) {
    if (work->master_fade.remaining != 0) {
        x1_SsdCalculateModulate(&work->master_fade);
        work->master_depth = work->master_fade.current.value >> 16;
        x1_SsdSetVolumeRec(work->master_depth, &work->master_volume, 0);
        work->output_flags |= SSD_OUTPUT_MASTER_VOLUME;
    }
    if (work->cd_fade.remaining != 0) {
        x1_SsdCalculateModulate(&work->cd_fade);
        work->cd_depth = work->cd_fade.current.value >> 16;
        x1_SsdSetVolumeRec(work->cd_depth, &work->cd_volume, 0);
        work->output_flags |= SSD_OUTPUT_CD_VOLUME;
    }
    if (work->output_flags != 0) {
        if (work->output_flags & SSD_OUTPUT_MASTER_VOLUME) {
            x1_SsdSetMasterVolume(0, work->master_volume.left, work->master_volume.right);
        }
        work->output_flags = 0;
    }
}

/* Advances each active sequence: applies its master ramps, then runs its track passes for each elapsed clock tick. */
void x1_SsdMainSequenceProcess(SsdGlobalWork *work) {
    SsdSequence *sequence = work->sequences;

    while (sequence != 0) {
        if (sequence->flags < 0) {
            int clock;
            int tempo;
            if (sequence->master_tempo.remaining != 0) {
                x1_SsdCalculateModulate(&sequence->master_tempo);
                sequence->clock_step = ((sequence->tempo.parts.integer * SSD_TEMPO_CLOCK_SCALE >> 8) *
                                        (sequence->master_tempo.current.value >> 16)) >>
                                       8;
            }
            if (sequence->master_note.remaining != 0) {
                x1_SsdCalculateModulate(&sequence->master_note);
                x1_SsdSetMidiDeviceNote(sequence->device, sequence->master_note.current.value >> 16);
            }
            if (sequence->master_volume.remaining != 0) {
                x1_SsdCalculateModulate(&sequence->master_volume);
                x1_SsdSetMidiDeviceVolume(sequence->device, sequence->master_volume.current.value >> 16);
            }
            if (sequence->master_pan.remaining != 0) {
                x1_SsdCalculateModulate(&sequence->master_pan);
                x1_SsdSetMidiDevicePanpot(sequence->device, sequence->master_pan.current.value >> 16);
            }
            ++sequence->interrupts;
            tempo = sequence->master_tempo.current.value >> 16;
            clock = sequence->clock - sequence->clock_step;
            sequence->clock = clock;
            sequence->play_time += tempo;
            /* Run one track pass per elapsed clock tick. */
            if (clock < 0) {
                do {
                    sequence->clock += 65536;
                    if (++sequence->beat_tick == sequence->ticks_per_beat) {
                        sequence->beat_tick = 0;
                        if (++sequence->beat >= sequence->beats_per_measure) {
                            sequence->beat = 0;
                            ++sequence->measure;
                        }
                    }
                    sequence->active_tracks = 0;
                    x1_SsdNormalTrackEffect(sequence);
                    x1_SsdNormalTrackGate(sequence);
                    switch (sequence->mode) {
                    case 0: x1_SsdNormalTrackSequence(sequence); break;
                    case 1: x1_SsdEffectTrackSequence(sequence); break;
                    }
                    if (sequence->active_tracks == 0) {
                        sequence->flags &= ~SSD_SEQUENCE_PLAYING;
                        break;
                    }
                    ++sequence->play_ticks;
                    if (sequence->master_volume.current.value == 0) {
                        sequence->flags = (sequence->flags | SSD_SEQUENCE_STOPPED) &
                                          ~(SSD_SEQUENCE_PLAYING | SSD_SEQUENCE_STOP_PENDING);
                        x1_SsdCutoffDevive(sequence->device);
                    }
                } while (sequence->clock < 0);
            }
        }
        sequence = sequence->next;
    }
}

/* Decodes and clears the queued MIDI events of the first queue. */
void x1_SsdMidiTrackSequence(void) {
    int count = x1_SsdMidi.queues[0].count;
    SsdMidiDevice *device = x1_SsdMidi.device;
    unsigned int *message = x1_SsdMidi.queues[0].events;

    x1_SsdMidi.queues[0].count = 0;
    while (count != 0) {
        --count;
        x1_SsdMidiEventDecode(device, *message++);
    }
}

/* Advances the pitch, volume, pan and fade-out ramps of each active track and updates its channel. */
void x1_SsdNormalTrackEffect(SsdSequence *sequence) {
    int remaining = sequence->track_count;
    SsdTrack *part = sequence->tracks;

    while (remaining != 0) {
        --remaining;
        if (part->flags < 0) {
            unsigned short effects = part->control_flags;
            unsigned short events = 0;
            SsdChannel *channel = part->channel;

            if (effects & SSD_TRACK_CONTROL_PITCH_RAMP) {
                if (!(effects & 2)) {
                    if (--part->pitch.remaining == 0) {
                        part->pitch.current.value = part->pitch.target;
                        effects &= ~SSD_TRACK_CONTROL_PITCH_RAMP;
                    } else {
                        part->pitch.current.value += part->pitch.step;
                    }
                }
                channel->pitch_offset = part->pitch.current.value;
                events |= SSD_VOICE_EVENT_PITCH;
            }
            if (effects & SSD_TRACK_CONTROL_VOLUME_RAMP) {
                signed char volume;
                if (--part->volume.remaining == 0) {
                    part->volume.current.value = part->volume.target;
                    effects &= ~SSD_TRACK_CONTROL_VOLUME_RAMP;
                } else {
                    part->volume.current.value += part->volume.step;
                }
                volume = part->volume.current.value >> 16;
                channel->channel_volume = volume;
                channel->volume =
                    volume * channel->expression * channel->fader_volume / (SSD_MIDI_VALUE_MAX * SSD_MIDI_VALUE_MAX);
                events |= SSD_VOICE_EVENT_VOLUME;
            }
            if (effects & SSD_TRACK_CONTROL_PAN_RAMP) {
                if (--part->pan.remaining == 0) {
                    part->pan.current.value = part->pan.target;
                    effects &= ~SSD_TRACK_CONTROL_PAN_RAMP;
                } else {
                    part->pan.current.value += part->pan.step;
                }
                channel->panpot = part->pan.current.value;
                events |= SSD_VOICE_EVENT_VOLUME;
            }
            if (effects & SSD_TRACK_CONTROL_FADE_OUT) {
                if (--part->velocity.remaining == 0) {
                    x1_SsdCutoffChannel(part->channel);
                    events = 0;
                    effects = 0;
                    part->flags = 0;
                } else {
                    part->velocity.current.value += part->velocity.step;
                    x1_SsdSetChannelVoiceVelocity(part->channel, (signed char)(part->velocity.current.value >> 16));
                }
            }
            part->control_flags = effects;
            if (events != 0) {
                x1_SsdSetChannelVoiceEvent(part->channel, events);
            }
        }
        ++part;
    }
}

/* Counts down the duration of each sounding voice and keys it off when the count reaches zero. */
void x1_SsdNormalTrackGate(SsdSequence *track) {
    SsdMidiDevice *device = track->device;
    int remaining = device->channel_count;
    SsdChannel *channel = device->channels;

    while (remaining != 0) {
        SsdVoice *voice = channel->voices;
        --remaining;
        while (voice != 0) {
            unsigned int gate = voice->duration;
            if (gate != 0) {
                if (--gate == 0) {
                    x1_SsdKeyoffChannelVoice(channel, voice);
                }
                voice->duration = gate;
            }
            voice = voice->next;
        }
        ++channel;
    }
}

/* Reads the stream of each active track: notes are keyed on, other opcodes go through SsdSeqFuncTrap. */
void x1_SsdNormalTrackSequence(SsdSequence *sequence) {
    int remaining = sequence->track_count;
    SsdTrack *part = sequence->tracks;

    while (remaining != 0) {
        --remaining;
        if (part->flags < 0) {
            unsigned char *stream;
            ++sequence->active_tracks;
            stream = part->stream;
            if (stream != 0) {
                do {
                    unsigned char opcode;
                    if (part->wait != 0) {
                        break;
                    }
                    opcode = *stream++;
                    if ((signed char)opcode < 0) {
                        stream = x1_SsdSeqFuncTrap[opcode - SSD_SEQ_COMMAND_BASE](sequence, part, stream);
                    } else {
                        SsdMidiEvent note;
                        unsigned char attributes;
                        int bytes;
                        unsigned int duration;

                        note.velocity = opcode;
                        part->velocity.current.value = opcode << 16;
                        attributes = *stream++;
                        bytes = attributes >> 6;
                        part->octave += (((attributes >> 4) & 3) - 1) * SSD_NOTES_PER_OCTAVE;
                        note.key = part->octave + (attributes & 15);
                        if (bytes != 0) {
                            duration = 0;
                            while (bytes-- != 0) {
                                duration <<= 8;
                                duration += *stream++;
                            }
                            part->duration = duration;
                        } else {
                            duration = part->duration;
                        }
                        note.duration = duration;
                        if (!(part->flags & SSD_TRACK_MUTED)) {
                            x1_SsdKeyonChannel(part->channel, &note);
                        }
                    }
                } while (part->flags < 0);
            }
            --part->wait;
            part->stream = stream;
        }
        ++part;
    }
}

/* Plays an effect sequence: reads each track's notes, following jumps and loops, and keys them on. */
void x1_SsdEffectTrackSequence(SsdSequence *sequence) {
    SsdTrack *part = sequence->tracks;
    int remaining = sequence->track_count;
    SsdMidiEvent note;
    int duration;
    unsigned char *stream;
    unsigned char opcode;
    unsigned char trigger = 1;
    int jump_command = SSD_SEQ_STOP;

    sequence->active_tracks = 0;
    do {
        if ((unsigned short)part->flags != 0) {

            ++sequence->active_tracks;
            note.trigger = 0;
            stream = part->stream;
            if (stream == 0) {
                ++part;
                continue;
            }
            while (part->wait == 0) {
                part->flags &= ~(SSD_TRACK_NOTE | SSD_TRACK_SLURRED | SSD_TRACK_REST);
                note.velocity = part->velocity.current.value >> 16;
                note.key = part->note;
                do {
                    opcode = *stream++;
                    if ((signed char)opcode >= 0) {
                        int velocity = part->velocity.current.value >> 16;
                        int pitch;
                        duration = stream[0] + (stream[1] << 8);
                        note.velocity = velocity;
                        pitch = part->octave + (opcode & 15);
                        note.duration = duration;
                        note.key = pitch;
                        part->wait = duration;
                        stream += 2;
                        part->flags |= SSD_TRACK_NOTE;
                        note.trigger = trigger;
                    } else {
                        stream = x1_SsdSeqFuncTrap[opcode - SSD_SEQ_COMMAND_BASE](sequence, part, stream);
                        if (part->flags >= 0) {
                            break;
                        }
                        if (part->flags & SSD_TRACK_NOTE) {
                            note.duration = part->wait;
                            note.trigger = trigger;
                        }
                    }
                } while (!(part->flags & (SSD_TRACK_NOTE | SSD_TRACK_REST)));
                part->stream = stream;
                if (part->flags & SSD_TRACK_ACTIVE) {
                    int loop_depth;
                    if (part->flags & SSD_TRACK_SLUR_MODE) {
                        part->flags |= SSD_TRACK_SLURRED;
                    }
                    loop_depth = part->loop_depth < 4 ? (int)part->loop_depth : -1;
                    while ((signed char)(opcode = *stream) < 0) {
                        int hold_command = SSD_SEQ_TIE;
                        int repeat_command = SSD_SEQ_LOOP_END;
                        int exit_command = SSD_SEQ_LOOP_ESCAPE;
                        if (opcode == jump_command) {
                            stream = part->jump;
                            if (stream != 0) {
                                continue;
                            } else {
                                break;
                            }
                        } else if (opcode == SSD_SEQ_REST || opcode == SSD_SEQ_SLUR_OFF) {
                            part->flags &= ~SSD_TRACK_SLURRED;
                            break;
                        } else if (opcode == hold_command) {
                            part->flags |= SSD_TRACK_SLURRED;
                            break;
                        } else {
                            if (opcode == repeat_command && loop_depth >= 0) {
                                if (part->loops[loop_depth].remaining != 0) {
                                    stream = part->loops[loop_depth].x1_start;
                                    continue;
                                }
                                --loop_depth;
                            }
                            if (opcode == exit_command && loop_depth >= 0 && part->loops[loop_depth].remaining == 0) {
                                stream = part->loops[loop_depth].escape;
                                --loop_depth;
                            } else {
                                stream += x1_SsdSeqFuncLength[opcode - SSD_SEQ_COMMAND_BASE];
                            }
                        }
                    }
                } else {
                    break;
                }
            }
            if (part->flags >= 0) {
                --part->wait;
                ++part;
                continue;
            }
            /* Key on the note that was read, with the gate ratio applied to its duration. */
            if (note.trigger != 0) {
                SsdChannel *channel = part->channel;
                duration = note.duration;
                if (duration != -1) {
                    int ratio = part->gate_ratio;
                    switch (ratio) {
                    case SSD_TRACK_GATE_RATIO_FULL: break;
                    case SSD_TRACK_GATE_RATIO_DEFAULT:
                        duration -= 2;
                        duration = duration > 0 ? duration : 1;
                        break;
                    default:
                        duration = (duration * ratio) >> 4;
                        duration = duration > 0 ? duration : 1;
                        break;
                    }
                }
                note.duration = duration;
                part->last_note = part->note = note.key;
                x1_SsdKeyonChannel(channel, &note);
                if (part->flags & SSD_TRACK_SLURRED) {
                    channel->flags |= SSD_CHANNEL_SLUR;
                } else {
                    channel->flags &= ~SSD_CHANNEL_SLUR;
                }
            }
            --part->wait;
        }
        ++part;
    } while (--remaining != 0);
}

void x1_SsdVoiceEvent(void) {
    SsdMidiDevice *device = x1_SsdWork.devices;

    while (device != 0) {
        x1_SsdDeviceVoiceEvent(device);
        device = device->next;
    }
}

/* Applies the pending events of each voice of a device: volume, pitch, key on and key off. */
void x1_SsdDeviceVoiceEvent(SsdMidiDevice *device) {
    int left;
    int right;
    int volume;
    int pan;
    if (!(device->state & SSD_DEVICE_SKIP)) {
        int remaining = device->channel_count;
        SsdChannel *channel;
        short unity_volume;

        if (remaining == 0) {
            return;
        }
        channel = device->channels;

        do {
            SsdVoice *voice = channel->voices;
            unity_volume = SSD_PAN_UNITY_GAIN;
            --remaining;
            while (voice != 0) {
                unsigned short events = voice->events;
                if (events & SSD_VOICE_EVENT_VOLUME) {
                    int gain;
                    volume = channel->volume * voice->velocity / 63;

                    volume -= (volume * voice->lfo.volume) >> 14;
                    if (volume > SSD_SPU_VOLUME_MAX) {
                        volume = SSD_SPU_VOLUME_MAX;
                    }
                    if (volume < -SSD_SPU_VOLUME_MAX) {
                        volume = -SSD_SPU_VOLUME_MAX;
                    }
                    volume = ((device->master_volume >> 8) * volume) >> 23;
                    gain = volume * volume;
                    if (volume < 0) {
                        gain = -gain;
                    }
                    pan = voice->lfo.pan + ((channel->panpot + device->master_panpot) >> 8);
                    pan += channel->fader_panpot * 256 - 16384;
                    pan += voice->base_panpot * 256 - 16384;
                    volume = gain;
                    if (pan > SSD_PAN_RANGE) {
                        pan = SSD_PAN_RANGE;
                    }
                    if (pan < 0) {
                        pan = 0;
                    }
                    if (x1_SsdWork.output_mode != SSD_OUTPUT_MONO) {
                        if (pan < SSD_PAN_CENTER) {
                            right = pan * SSD_PAN_CENTER_GAIN / SSD_PAN_CENTER;
                            left = unity_volume - pan * SSD_PAN_ATTENUATION / SSD_PAN_CENTER;
                        } else {
                            pan = SSD_PAN_RANGE - pan;
                            left = pan * SSD_PAN_CENTER_GAIN / SSD_PAN_CENTER;
                            right = unity_volume - pan * SSD_PAN_ATTENUATION / SSD_PAN_CENTER;
                        }
                        left = (left * volume) >> 15;
                        right = (right * volume) >> 15;
                    } else {
                        left = right = (volume * SSD_PAN_CENTER_GAIN) >> 15;
                    }
                    voice->left_volume = left & 0x7fff;
                    voice->right_volume = right & 0x7fff;
                    voice->flags |= SSD_VOICE_FLAG_VOLUME;
                }
                /* The pitch is the note plus transpose, LFO and master note offsets. */
                if (events & SSD_VOICE_EVENT_PITCH) {
                    int note = voice->note + channel->transpose + voice->lfo.pitch;
                    note += (channel->pitch_offset + device->master_note) >> 16;
                    if (note < 0) {
                        note = 0;
                    } else if (note > 32767) {
                        note = 32767;
                    }
                    voice->pitch = x1_SsdNoteToPitch((short)note) & SSD_VOICE_PITCH_MAX;
                    voice->flags |= SSD_VOICE_FLAG_PITCH;
                }
                if ((events & SSD_VOICE_EVENT_KEYON) && !(channel->flags & 1)) {
                    x1_SsdKeyonVoice(voice);
                    voice->key_state |= 9;
                }
                if (events & SSD_VOICE_EVENT_KEYOFF) {
                    x1_SsdKeyoffVoice(voice);
                    events = 0;
                    voice->key_state &= 0xfffe;
                } else {
                    events = 0;
                }
                voice->events = events;
                voice = voice->next;
            }
            ++channel;
        } while (remaining != 0);
    }
}

/* Reads the current envelope level of every voice into its record (the upper seven bits). */
void x1_SsdGetEnvx(void) {
    SsdVoice *record = x1_SsdWork.voices;
    int core;
    int voice;

    for (core = 0; core < SSD_CORE_COUNT; ++core) {
        for (voice = 0; voice < SSD_CORE_VOICE_COUNT; ++voice) {
            record->allocation.envx = x1_sound_hw_voice_level(core * SSD_CORE_VOICE_COUNT + voice) >> 8;
            ++record;
        }
    }
}

void x1_SsdCalculateModulate(SsdRamp *ramp) {
    if (--ramp->remaining != 0) {
        ramp->current.value += ramp->step;
    } else {
        ramp->current.value = ramp->target;
    }
}
