#include "ssd/ssd_musc.h"
#include "ssd/ssd_chan.h"
#include "ssd/ssd_err.h"
#include "ssd/ssd_init.h"
#include "ssd/ssd_mem.h"
#include "ssd/ssd_seq.h"
#include "ssd/ssd_wave.h"
#include "zohar/za.h"

void x1_SsdInitMusicTrackRec(SsdSequence *sequence);
int x1_SsdGetSeqWorkSize(SsdMusicData *data);
int x1_SsdCheckMidiChannel(SsdSequence *sequence);
void x1_SsdSetDataAddress(SsdSequence *sequence);

/* Adds a sequence from data and starts it at volume over fade. Returns the sequence id or an error code. */
int x1_ssd_SsdPlaySequence(void *data, int volume, int fade) {
    int sequenceId = x1_ssd_SsdAddSequenceData(data);
    if (sequenceId >= 0) {
        x1_ssd_SsdStartSequence(sequenceId, volume, fade);
    }
    return sequenceId;
}

/* Adds a sequence as a sound effect, at the effect volume. Returns the sequence id or an error code. */
int x1_ssd_SsdAddSeqEffectData(struct SsdMusicData *data) {
    int sequenceId = x1_ssd_SsdAddSequenceData(data);
    if (sequenceId >= 0) {
        SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
        sequence->output_volume = x1_SsdWork.effect_volume;
        sequence->is_effect = 1;
        x1_SsdSetMidiDeviceOutputVolume(sequence->device, sequence->output_volume);
    }
    return sequenceId;
}

/*
 * Creates a sequence from music data: copies the data, allocates the work memory,
 * track table and MIDI device, then links the sequence in. Returns the sequence id
 * or an error code.
 */
int x1_ssd_SsdAddSequenceData(SsdMusicData *data) {
    SsdMusicData *source;
    SsdSequence *sequence;
    int sequenceId;
    int size;
    int channels;
    short error = x1_SsdCheckData(data, SSD_MUSIC_DATA_SIGNATURE);

    source = data;
    if (error != 0) {
        x1_SsdErrorProc(error, x1_SsdPtrToOffset(data));
        return error;
    }
    sequenceId = data->file_id;
    if (x1_SsdGetSequencePtr(sequenceId) != 0) {
        x1_SsdWarringProc(SSD_WARNING_SEQUENCE_EXISTS, sequenceId);
        return SSD_WARNING_SEQUENCE_EXISTS;
    }
    /* Copy the data into memory the sequence owns. */
    size = data->size;
    data = x1_SsdNewPtr(size);
    if (data == 0) {
        x1_SsdErrorProc(SSD_ERROR_NO_MEMORY, x1_SsdPtrToOffset(source));
        return SSD_ERROR_NO_MEMORY;
    }
    x1_SsdMemoryCopy(data, source, size);
    size = x1_SsdGetSeqWorkSize(data);
    if (x1_ssd_SsdGetMemoryFreeSize() < size) {
        x1_SsdErrorProc(SSD_ERROR_NO_MEMORY, x1_SsdPtrToOffset(data));
        x1_SsdDisposePtr(data);
        return SSD_ERROR_NO_MEMORY;
    }
    sequence = x1_SsdNewPtr(sizeof(SsdSequence));
    if (sequence == 0) {
        x1_SsdErrorProc(SSD_ERROR_NO_SEQUENCE_MEMORY, x1_SsdPtrToOffset(data));
        x1_SsdDisposePtr(data);
        return SSD_ERROR_NO_SEQUENCE_MEMORY;
    }
    sequence->signature = SSD_MUSIC_SEQUENCE_SIGNATURE;
    sequence->next = 0;
    sequence->data = data;
    sequence->tracks = 0;
    sequence->device = 0;
    sequence->tracks = x1_SsdNewPtr(data->track_count * sizeof(SsdTrack));
    if (sequence->tracks == 0) {
        x1_SsdErrorProc(SSD_ERROR_NO_TRACK_MEMORY, x1_SsdPtrToOffset(data));
        x1_SsdDisposeSequenceBuffer(sequence);
        return SSD_ERROR_NO_TRACK_MEMORY;
    }
    channels = data->midi_channel_count;
    if (channels == 0) {
        channels = x1_SsdCheckMidiChannel(sequence);
    }
    sequence->device = x1_SsdNewMidiDevice(channels, SSD_ALLOCATION_SEARCH, &data->settings.voice_range);
    if (sequence->device == 0) {
        x1_SsdErrorProc(SSD_ERROR_NO_MIDI_DEVICE, x1_SsdPtrToOffset(data));
        x1_SsdDisposeSequenceBuffer(sequence);
        return SSD_ERROR_NO_MIDI_DEVICE;
    }
    sequence->device->group = ZA_GROUP_MUSIC;
    x1_SsdSetDataAddress(sequence);
    x1_SsdInitSequence(sequence);
    x1_SsdSetSeqReverb(sequence);
    sequence->priority = data->priority;
    sequence->mode = 0;
    sequence->output_volume = x1_SsdWork.sequence_volume;
    sequence->is_effect = 0;
    x1_SsdSetMidiDeviceOutputVolume(sequence->device, sequence->output_volume);
    sequence->stop_callback = 0;
    sequence->signal = 0;
    sequence->unmodeled_c0 = 0;
    x1_SsdLinkSequence(sequence);
    return sequenceId;
}

/* Stops the sequence if it is playing, unlinks it and frees its buffers. */
int x1_ssd_SsdDisposeSequence(int sequenceId) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
    short error;

    if (sequence == 0) {
        x1_SsdErrorProc(SSD_ERROR_SEQUENCE_NOT_FOUND, sequenceId);
        return SSD_ERROR_SEQUENCE_NOT_FOUND;
    }
    error = x1_SsdCheckData(sequence->data, SSD_MUSIC_DATA_SIGNATURE);
    if (error != 0) {
        x1_SsdErrorProc(error, sequenceId);
        return error;
    }
    if (sequence->flags & SSD_SEQUENCE_PLAYING) {
        x1_ssd_SsdStopSequence(sequenceId);
    }
    x1_SsdUnlinkSequence(sequence);
    x1_SsdDisposeSequenceBuffer(sequence);
    return 0;
}

/* Returns sequenceId when that sequence is in the list, else the not-found error code. */
int x1_SsdCheckSequence(int sequenceId) {
    SsdSequence *sequence = x1_SsdWork.sequences;
    while (sequence != 0) {
        if (sequence->sequence_id == sequenceId) {
            return sequenceId;
        }
        sequence = sequence->next;
    }
    return SSD_ERROR_SEQUENCE_NOT_FOUND;
}

/* Resets a sequence's tracks, then ramps its master volume to volume over fade. */
void x1_ssd_SsdStartSequence(int sequenceId, int volume, int fade) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
    short error;

    if (sequence == 0) {
        x1_SsdErrorProc(SSD_ERROR_NO_SEQUENCE, 0);
        return;
    }
    if (sequence->flags & SSD_SEQUENCE_PLAYING) {
        x1_ssd_SsdStopSequence(sequenceId);
    }
    error = x1_SsdCheckSumMusicData(sequence->data);
    if (error != 0) {
        x1_SsdErrorProc(error, x1_SsdPtrToOffset(sequence->data));
        return;
    }
    x1_SsdInitSequence(sequence);
    x1_SsdInitMusicTrackRec(sequence);
    sequence->master_volume.current.value = 0;
    sequence->flags |= SSD_SEQUENCE_STOPPED;
    x1_ssd_SsdSetSeqMasterVolume(sequenceId, volume, fade);
}

/* Ramps a sequence's master volume to volume over fade. */
void x1_ssd_SsdResumeSequence(int sequenceId, int volume, int fade) {
    if (x1_SsdGetSequencePtr(sequenceId) == 0) {
        x1_SsdErrorProc(SSD_ERROR_NO_SEQUENCE, 0);
    } else {
        x1_ssd_SsdSetSeqMasterVolume(sequenceId, volume, fade);
    }
}

void x1_ssd_SsdStopSequence(int sequenceId) {
    struct SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
    if (sequence == 0) {
        x1_SsdErrorProc(SSD_ERROR_NO_SEQUENCE, 0);
    } else {
        x1_SsdStoppingSequence(sequence);
    }
}

/* Fades a running sequence's master volume to zero over fade. */
void x1_ssd_SsdPauseSequence(int sequenceId, int fade) {
    SsdSequence *sequence = x1_SsdGetSequencePtr(sequenceId);
    if (sequence == 0) {
        x1_SsdErrorProc(SSD_ERROR_NO_SEQUENCE, 0);
    } else if (!(sequence->flags & SSD_SEQUENCE_STOPPED)) {
        x1_ssd_SsdSetSeqMasterVolume(sequenceId, 0, fade);
    }
}

/* Resets every track of a sequence to its initial state: timing, gate, note, velocity, volume and pan. */
void x1_SsdInitMusicTrackRec(SsdSequence *sequence) {
    SsdTrack *track = sequence->tracks;
    int index;
    int *timestamp;
    int initialGateRatio;
    int initialKey;
    int initialVelocity;
    int initialVolume;
    int initialPan;
    int initialLoopDepth;
    x1_SsdGetWSPtrBank(sequence->bank);
    index = 0;
    timestamp = &x1_SsdWork.interrupt_count;
    initialGateRatio = SSD_TRACK_GATE_RATIO_DEFAULT;
    initialKey = SSD_NOTE_MIDDLE_C;
    initialVelocity = SSD_TRACK_MUSIC_VELOCITY_DEFAULT;
    initialVolume = SSD_FIXED_VOLUME_DEFAULT;
    initialPan = SSD_PANPOT_CENTER_FIXED;
    initialLoopDepth = SSD_TRACK_LOOP_NONE;

    do {
        unsigned short flags = track->flags;
        track->timestamp = *timestamp;
        track->effect_id = 0;
        track->priority = 0;
        flags |= SSD_TRACK_ACTIVE | SSD_TRACK_REST | track->attributes;
        track->flags = flags;
        track->control_flags = 0;
        track->bank_id = sequence->bank;
        track->stream = track->begin;
        track->jump = 0;
        track->gate = 0;
        track->gate_ticks = 0;
        track->gate_state = 0;
        track->wait = 0;
        track->delta = 0;
        track->duration = 0;
        track->gate_ratio = initialGateRatio;
        track->octave = initialKey;
        track->note = initialKey;
        track->last_note = initialKey;
        track->velocity.remaining = 0;
        track->velocity.current.value = initialVelocity;
        track->pitch.remaining = 0;
        track->pitch.current.value = 0;
        track->volume.remaining = 0;
        track->volume.current.value = initialVolume;
        track->pan.remaining = 0;
        track->pan.current.value = initialPan;
        track->loop_depth = initialLoopDepth;
        track++;
        index++;
    } while (index < sequence->track_count);
}

/* Returns one more than the highest MIDI channel that a track chunk uses. */
int x1_SsdCheckMidiChannel(SsdSequence *sequence) {
    int scanning = 1;
    int highestChannel = 0;
    SsdMusicChunk *chunk = sequence->data->chunks;

    do {
        if (chunk->type != SSD_CHUNK_END) {
            if (chunk->type == SSD_CHUNK_TRACK) {
                if (highestChannel < chunk->body.track.midi_channel) {
                    highestChannel = chunk->body.track.midi_channel;
                }
            }
        } else {
            scanning = 0;
        }
        chunk = (SsdMusicChunk *)((unsigned char *)chunk + chunk->size);
    } while (scanning);
    return highestChannel + 1;
}

/* Walks the chunks of a sequence's data and records its metadata, patch chunk, and each track's events and channel. */
void x1_SsdSetDataAddress(SsdSequence *sequence) {
    int scanning = 1;
    int trackIndex = 0;
    SsdMusicChunk *chunk = sequence->data->chunks;
    SsdTrack *track = sequence->tracks;

    do {
        switch (chunk->type) {
        case SSD_CHUNK_METADATA: sequence->metadata = (char *)chunk->body.track.parameters; break;
        case SSD_CHUNK_TRACK:
            track->index = trackIndex;
            track->begin = chunk->body.track.events;
            track->midi_channel = chunk->body.track.midi_channel;
            track->channel = &sequence->device->channels[chunk->body.track.midi_channel];
            track->attributes = chunk->body.track.attributes;
            trackIndex++;
            track->flags = 0;
            track++;
            break;
        case SSD_CHUNK_PATCH: sequence->patch_chunk = chunk; break;
        case SSD_CHUNK_END: scanning = 0; break;
        }
        chunk = (SsdMusicChunk *)((unsigned char *)chunk + chunk->size);
    } while (scanning);
}

/* Returns the work memory a sequence needs: its track table plus a fixed part, or -1 for a bad signature. */
int x1_SsdGetSeqWorkSize(SsdMusicData *data) {
    if (data->signature != SSD_MUSIC_DATA_SIGNATURE) {
        return -1;
    }
    /* The original's fixed part was 292 bytes: its sequence record of 196 bytes and 96 more. */
    return data->track_count * sizeof(SsdTrack) + sizeof(SsdSequence) + 96;
}
