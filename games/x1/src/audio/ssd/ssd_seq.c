#include "ssd/ssd_seq.h"
#include "ssd/ssd_chan.h"
#include "ssd/ssd_dma.h"
#include "ssd/ssd_err.h"
#include "ssd/ssd_init.h"
#include "ssd/ssd_mem.h"
#include "ssd/ssd_musc.h"
#include "ssd/ssd_out.h"

void x1_ssd_SsdGetTimeCode(unsigned int ticks, SsdTimeCode *timeCode);
void x1_SsdStartingSequence(SsdSequence *sequence);
void x1_SsdGetSeqPlayTime(int sequence_id, SsdTimeCode *out);
void x1_ssd_SsdSetSeqPanpotFader(int id, int track, signed char fader);
void x1_SsdSetSeqStopCallback(int sequence_id, SsdSequenceStopCallback callback);
SsdSequence *x1_SsdGetSeqLyric(int sequenceId);
SsdSequence *x1_SsdSetSeqABRepeat(int sequenceId);
void x1_SsdGetPlayMeasure(int sequence_id);
void x1_ssd_SsdSetSeqNoteFader(int id, int track, short fader);
int x1_SsdGetSeqCuePoint(void);

/* Resets a sequence to its defaults, taking the settings from its music data when present, and resets the device and
 * its channels. */
void x1_SsdInitSequence(SsdSequence *sequence) {
    SsdMusicData *data = sequence->data;
    sequence->active_tracks = 0;
    sequence->flags = 0;
    if (data != 0) {
        int note;
        int pan;
        sequence->sequence_id = data->file_id;
        sequence->bank = data->bank;
        sequence->track_count = data->track_count;
        note = data->settings.master.note;
        pan = data->settings.master.pan;
        sequence->note = note;
        sequence->pan = pan;
        sequence->reverb_mode = data->reverb_mode;
        sequence->reverb_depth = sequence->reverb_target_depth = data->reverb_depth << 8;
        sequence->reverb_delay = data->reverb_parameters[0];
        sequence->reverb_feedback = data->reverb_parameters[1];
        sequence->options = data->options;
        /* The original also left note and pan in the next two argument registers. The function reads only the
         * priority. */
        x1_SsdSetMidiDevicePriority(sequence->device, data->channel_priority);
    } else {
        sequence->sequence_id = 0;
        sequence->track_count = 0;
        sequence->bank = 0;
    }
    sequence->tempo.value = SSD_TEMPO_DEFAULT << 16;
    sequence->noise_clock = 0;
    sequence->tempo_duration = 0;
    sequence->clock = 0;
    sequence->clock_step = 25165;
    sequence->interrupts = 0;
    sequence->play_ticks = 0;
    sequence->play_time = 0;
    sequence->unmodeled_58 = 0;
    sequence->measure = 0;
    sequence->beat = 0;
    sequence->beat_tick = 0;
    sequence->beats_per_measure = 4;
    sequence->ticks_per_beat = 96;
    sequence->time_denominator = 4;
    sequence->time_numerator = 4;
    sequence->timing_mode = 0;
    sequence->master_tempo.current.value = SSD_MASTER_TEMPO_NORMAL << 16;
    sequence->master_tempo.remaining = 0;
    sequence->master_note.current.value = 0;
    sequence->master_note.remaining = 0;
    sequence->master_volume.current.value = SSD_MIDI_VALUE_MAX << 16;
    sequence->master_volume.remaining = 0;
    sequence->master_pan.current.value = 0;
    sequence->master_pan.remaining = 0;
    x1_SsdResetMidiDeviceParam(sequence->device, sequence->bank);
    x1_SsdResetChannelAll(sequence->device, sequence->bank);
    sequence->random_state = x1_SsdGetRSRandom();
}

/* Adds the sequence to the front of the sequence list with interrupts disabled. */
void x1_SsdLinkSequence(SsdSequence *sequence) {
    x1_sound_hw_lock();
    sequence->next = x1_SsdWork.sequences;
    x1_SsdWork.sequences = sequence;
    x1_sound_hw_unlock();
}

/* Removes the sequence from the list and returns 0. Reports and returns SSD_ERROR_SEQUENCE_NOT_FOUND when it is not
 * listed. */
int x1_SsdUnlinkSequence(SsdSequence *sequence) {
    SsdSequence *current;
    SsdSequence *previous;

    x1_sound_hw_lock();
    current = x1_SsdWork.sequences;
    previous = 0;
    while (current != 0) {
        if (current == sequence) {
            break;
        }
        previous = current;
        current = previous->next;
    }
    if (current == 0) {
        x1_sound_hw_unlock();
        x1_SsdErrorProc(SSD_ERROR_SEQUENCE_NOT_FOUND, x1_SsdPtrToOffset(sequence));
        return SSD_ERROR_SEQUENCE_NOT_FOUND;
    }
    if (previous != 0) {
        previous->next = sequence->next;
    } else {
        x1_SsdWork.sequences = sequence->next;
    }
    x1_sound_hw_unlock();
    return 0;
}

/* Frees the sequence's track, data and device buffers, then the sequence itself. */
void x1_SsdDisposeSequenceBuffer(SsdSequence *sequence) {
    if (sequence->tracks != 0)
        x1_SsdDisposePtr(sequence->tracks);
    if (sequence->data != 0)
        x1_SsdDisposePtr(sequence->data);
    if (sequence->device != 0)
        x1_SsdDisposeMidiDevice(sequence->device);
    x1_SsdDisposePtr(sequence);
}

/* Returns the SSD_SEQ_STATUS flags of a sequence, or SSD_ERROR_SEQUENCE_NOT_FOUND. */
int x1_ssd_SsdGetSeqPlayStatus(int sequenceId) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
    int flags = 0;
    if (sequence == 0) {
        flags = SSD_ERROR_SEQUENCE_NOT_FOUND;
    } else if (sequence->flags & SSD_SEQUENCE_PLAYING) {
        flags = SSD_SEQ_STATUS_PLAYING;
        if (sequence->flags & SSD_SEQUENCE_STOPPED) {
            flags = SSD_SEQ_STATUS_STOPPED;
        }
        if (sequence->master_tempo.remaining != 0) {
            flags |= SSD_SEQ_STATUS_TEMPO_RAMP;
        }
        if (sequence->master_note.remaining != 0) {
            flags |= SSD_SEQ_STATUS_NOTE_RAMP;
        }
        if (sequence->master_volume.remaining != 0) {
            flags |= SSD_SEQ_STATUS_VOLUME_RAMP;
        }
        if (sequence->master_pan.remaining != 0) {
            flags |= SSD_SEQ_STATUS_PAN_RAMP;
        }
    }
    return flags;
}

/* Sets the master tempo to bpm: at once when ticks is 0, otherwise as a ramp over ticks. bpm 0 means the normal tempo.
 */
void x1_ssd_SsdSetSeqMasterTempo(int id, int bpm, int ticks) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(id);
    int difference;
    if (sequence == 0)
        return;
    if (bpm == 0)
        bpm = SSD_MASTER_TEMPO_NORMAL;
    x1_sound_hw_lock();
    sequence->master_tempo.target = bpm << 16;
    if (ticks == 0) {
        sequence->master_tempo.current.value = bpm << 16;
        sequence->clock_step = (((sequence->tempo.parts.integer * SSD_TEMPO_CLOCK_SCALE) >> 8) *
                                sequence->master_tempo.current.parts.integer) >>
                               8;
        sequence->master_tempo.remaining = 0;
    } else {
        difference = (bpm << 16) - sequence->master_tempo.current.value;
        if (difference != 0) {
            sequence->master_tempo.remaining = ticks;
            sequence->master_tempo.step = difference / ticks;
        } else {
            sequence->master_tempo.remaining = 0;
            sequence->master_tempo.step = 0;
        }
    }
    x1_sound_hw_unlock();
}

/* Sets the master note at once when duration is 0, otherwise as a ramp over duration ticks. */
void x1_ssd_SsdSetSeqMasterNote(int sequenceId, int note, int duration) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
    int target = note << 16;
    if (sequence != 0) {
        sequence->master_note.target = target;
        if (duration == 0) {
            sequence->master_note.current.value = target;
            sequence->master_note.remaining = 0;
            x1_SsdSetMidiDeviceNote(sequence->device, note);
        } else {
            int difference = target - sequence->master_note.current.value;
            if (difference != 0) {
                sequence->master_note.step = difference / duration;
                sequence->master_note.remaining = duration;
            } else {
                sequence->master_note.remaining = 0;
                sequence->master_note.step = 0;
            }
        }
    }
}

/* Sets the master volume at once or as a ramp over ticks. A volume of 0 marks the sequence to stop. */
void x1_ssd_SsdSetSeqMasterVolume(int id, int volume, int ticks) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(id);
    int target;
    int difference;
    if (sequence == 0)
        return;
    if (!(sequence->flags & (SSD_SEQUENCE_PLAYING | SSD_SEQUENCE_STOPPED)))
        return;
    target = volume << 16;
    sequence->master_volume.target = target;
    if (ticks == 0) {
        sequence->master_volume.current.value = target;
        sequence->master_volume.remaining = 0;
        x1_SsdSetMidiDeviceVolume(sequence->device, volume);
    } else {
        difference = target - sequence->master_volume.current.value;
        if (difference == 0) {
            sequence->master_volume.remaining = 0;
            sequence->master_volume.step = 0;
            return;
        }
        sequence->master_volume.remaining = ticks;
        sequence->master_volume.step = difference / ticks;
    }
    if (volume != 0) {
        x1_SsdStartingSequence(sequence);
    } else {
        sequence->flags |= SSD_SEQUENCE_STOP_PENDING;
        if (ticks == 0)
            x1_SsdStoppingSequence(sequence);
    }
}

/* Sets the master pan at once when duration is 0, otherwise as a ramp over duration ticks. */
void x1_ssd_SsdSetSeqMasterPanpot(int sequenceId, int pan, int duration) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
    int target = pan << 16;
    if (sequence != 0) {
        sequence->master_pan.target = target;
        if (duration == 0) {
            sequence->master_pan.current.value = target;
            sequence->master_pan.remaining = 0;
            x1_SsdSetMidiDevicePanpot(sequence->device, pan);
        } else {
            int difference = target - sequence->master_pan.current.value;
            if (difference != 0) {
                sequence->master_pan.step = difference / duration;
                sequence->master_pan.remaining = duration;
            } else {
                sequence->master_pan.remaining = 0;
                sequence->master_pan.step = 0;
            }
        }
    }
}

/* Programs the reverb of each core that the sequence's options select, then enables it. */
void x1_SsdSetSeqReverb(SsdSequence *sequence) {
    int first;
    int second;
    x1_ssd_SsdSpuDmaCompleted(1);
    if (sequence->reverb_mode == SSD_REVERB_MODE_SKIP)
        return;
    second = 0;
    first = 0;
    if (sequence->options & SSD_SEQUENCE_REVERB_CORE0) {
        first = x1_ssd_SsdSetReverbParameter(sequence->reverb_mode, sequence->reverb_depth, sequence->reverb_delay,
                                             sequence->reverb_feedback);
    }
    if (sequence->options & SSD_SEQUENCE_REVERB_CORE1) {
        second = x1_ssd_SsdSetReverbParameter(SSD_REVERB_MODE_CORE1 | (sequence->reverb_mode & 0xff),
                                              sequence->reverb_depth, sequence->reverb_delay,
                                              sequence->reverb_feedback);
    }
    if (first != 0) {
        x1_SsdReverbClearCompleted(0, 1);
        x1_SsdEnableReverbParam(0);
    }
    if (second != 0) {
        x1_SsdReverbClearCompleted(1, 1);
        x1_SsdEnableReverbParam(1);
    }
}

/* Applies muteMask to the tracks after the first, muting or unmuting each one. */
void x1_ssd_SsdSetSeqMute(int sequenceId, int muteMask) {
    SsdSequence *sequence;
    sequence = x1_SsdGetSequencePtr(sequenceId);
    if (sequence != 0) {
        int trackIndex = 0;
        SsdTrack *track = sequence->tracks + 1;
        int remaining = sequence->track_count - 1;
        if (remaining != 0) {
            int firstTrackBit = 1;
            do {
                unsigned short flagBits = track->flags;
                remaining--;
                if (track->flags != 0) {
                    if (muteMask & (firstTrackBit << trackIndex)) {
                        if (!(flagBits & SSD_TRACK_MUTED)) {
                            track->flags = flagBits | SSD_TRACK_MUTED;
                            track->attributes |= SSD_TRACK_MUTED;
                            x1_SsdCutoffChannel(track->channel);
                        }
                    } else if (flagBits & SSD_TRACK_MUTED) {
                        unsigned int unmutedFlags = flagBits & 0xfffd;
                        track->flags = unmutedFlags;
                        track->attributes &= ~SSD_TRACK_MUTED;
                    }
                } else {
                    if (muteMask & (firstTrackBit << trackIndex)) {
                        track->attributes |= SSD_TRACK_MUTED;
                    } else {
                        track->attributes &= ~SSD_TRACK_MUTED;
                    }
                }
                trackIndex++;
                track++;
            } while (remaining != 0);
        }
    }
}

void x1_ssd_SsdSetSeqNoteFader(int id, int track, short fader) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(id);
    SsdTrack *record;
    SsdChannel *channel;
    if (sequence != 0) {
        record = &sequence->tracks[track];
        channel = record->channel;
        channel->fader_note = fader;
        x1_SsdSetChannelVoiceEvent(channel, SSD_VOICE_EVENT_PITCH);
    }
}

/* Sets a track's volume fader and recomputes its channel volume from the channel volume and expression. */
void x1_ssd_SsdSetSeqVolumeFader(int sequenceId, int trackIndex, int volume) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
    if (sequence != 0) {
        SsdTrack *track = sequence->tracks + trackIndex;
        SsdChannel *channel = track->channel;
        int output = channel->channel_volume * channel->expression * volume / (SSD_MIDI_VALUE_MAX * SSD_MIDI_VALUE_MAX);
        channel->fader_volume = volume;
        channel->volume = output;
        x1_SsdSetChannelVoiceEvent(channel, SSD_VOICE_EVENT_VOLUME);
    }
}

void x1_ssd_SsdSetSeqPanpotFader(int id, int track, signed char fader) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(id);
    SsdTrack *record;
    SsdChannel *channel;
    if (sequence != 0) {
        record = &sequence->tracks[track];
        channel = record->channel;
        channel->fader_panpot = fader;
        x1_SsdSetChannelVoiceEvent(channel, SSD_VOICE_EVENT_VOLUME);
    }
}

/* Applies patch set patchNumber of the sequence's patch chunk to its tracks. A negative number applies none. */
void x1_ssd_SsdSetSeqPatchNumber(int sequenceId, int patchNumber) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
    if (sequence != 0) {
        SsdMusicChunk *chunk = sequence->patch_chunk;
        if (chunk != 0) {
            if (chunk->body.patch.patch_count == 0) {
                x1_SsdErrorProc(SSD_ERROR_NO_PATCHES, 0);
            } else if (chunk->body.patch.patch_count - 1 < patchNumber) {
                x1_SsdErrorProc(SSD_ERROR_PATCH_INDEX, 0);
            } else {
                void *patchSet;
                if (patchNumber >= 0) {
                    unsigned short offset = chunk->body.patch.offsets[patchNumber];
                    patchSet = 0;
                    if (offset != 0) {
                        patchSet = (unsigned char *)chunk + offset;
                    }
                } else {
                    patchSet = 0;
                }
                x1_ssd_SsdSetTrackPatchSet(sequenceId, patchSet);
            }
        }
    }
}

/* Resets the track faders, then applies the note, volume and panpot of each entry of patches when it is not null. */
void x1_ssd_SsdSetTrackPatchSet(int id, const SsdTrackPatchSet *patches) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(id);
    const SsdTrackPatch *entry;
    int index;
    int count;
    if (sequence != 0) {
        x1_SsdResetChannelFader(sequence->device, 1);
        if (patches != 0) {
            count = patches->count;
            entry = (const SsdTrackPatch *)(patches + 1);
            x1_sound_hw_lock();
            for (index = 0; index < count; index++, entry++) {
                SsdTrack *track = &sequence->tracks[entry->track];
                SsdChannel *channel = track->channel;
                int volume = channel->channel_volume;
                int expression = channel->expression;
                int fader = entry->volume;
                volume *= expression;
                volume *= fader;
                volume /= SSD_MIDI_VALUE_MAX * SSD_MIDI_VALUE_MAX;
                channel->fader_note = entry->note;
                channel->fader_volume = fader;
                channel->fader_panpot = entry->panpot;
                channel->volume = volume;
                x1_SsdSetChannelVoiceEvent(channel, SSD_VOICE_EVENT_PITCH | SSD_VOICE_EVENT_VOLUME);
            }
            x1_sound_hw_unlock();
        }
    }
}

struct SsdSequence *x1_SsdSetSeqABRepeat(int sequenceId) {
    return x1_SsdGetSequencePtr(sequenceId);
}

/* Writes the sequence's play time to out as a time code. */
void x1_SsdGetSeqPlayTime(int sequence_id, SsdTimeCode *out) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequence_id);
    if (sequence != 0) {
        x1_ssd_SsdGetTimeCode(sequence->play_time >> 8, out);
        out->play_ticks = sequence->play_ticks;
    }
}

/* Converts ticks to hours, minutes, seconds and SMPTE frames. */
void x1_ssd_SsdGetTimeCode(unsigned int ticks, SsdTimeCode *timeCode) {
    unsigned int seconds = ticks / SSD_TICKS_PER_SECOND;
    unsigned int frameUnits;
    unsigned int minutes;
    unsigned int hours;
    ticks %= SSD_TICKS_PER_SECOND;
    frameUnits = ticks * SSD_SMPTE_FRAMES_PER_SECOND;
    minutes = seconds / 60;
    hours = minutes / 60;

    timeCode->subframes = 0;
    timeCode->ticks = ticks;
    timeCode->seconds = seconds - minutes * 60;
    timeCode->frames = frameUnits / SSD_TICKS_PER_SECOND;
    timeCode->hours = hours;
    timeCode->minutes = minutes - hours * 60;
}

void x1_SsdGetPlayMeasure(int sequence_id) {
    x1_SsdGetSequencePtr(sequence_id);
}

struct SsdSequence *x1_SsdGetSeqLyric(int sequenceId) {
    return x1_SsdGetSequencePtr(sequenceId);
}

int x1_SsdGetSeqCuePoint(void) {
    return 0;
}

void x1_ssd_SsdSetSeqSignal(int sequenceId, int signal) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
    if (sequence != 0) {
        sequence->signal = signal;
    }
}

void x1_SsdSetSeqStopCallback(int sequence_id, SsdSequenceStopCallback callback) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequence_id);
    if (sequence != 0) {
        sequence->stop_callback = callback;
    }
}

/* Returns the listed sequence with sequenceId, or 0 when there is none. */
SsdSequence *x1_SsdGetSequencePtr(int sequenceId) {
    SsdSequence *sequence = x1_SsdWork.sequences;
    while (sequence != 0) {
        if (sequence->sequence_id == sequenceId) {
            break;
        }
        sequence = sequence->next;
    }
    return sequence;
}

/* Starts a sequence that is not playing: sets up its reverb and marks it playing. */
void x1_SsdStartingSequence(SsdSequence *sequence) {
    if ((sequence->flags & SSD_SEQUENCE_PLAYING) == 0) {
        x1_SsdSetSeqReverb(sequence);
        sequence->flags =
            (sequence->flags & ~(SSD_SEQUENCE_STOPPED | SSD_SEQUENCE_STOP_PENDING)) | SSD_SEQUENCE_PLAYING;
    }
}

/* Cuts off the device of a playing sequence and marks it stopped. */
void x1_SsdStoppingSequence(SsdSequence *sequence) {
    if (sequence->flags & SSD_SEQUENCE_PLAYING) {
        x1_sound_hw_lock();
        x1_SsdCutoffDevive(sequence->device);
        sequence->flags = (sequence->flags & 0x7dff) | SSD_SEQUENCE_STOPPED;
        x1_sound_hw_unlock();
    }
}
