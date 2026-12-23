#include "ssd/ssd_chan.h"
#include "ssd/ssd_init.h"
#include "ssd/ssd_lfo.h"
#include "ssd/ssd_mem.h"
#include "ssd/ssd_voic.h"
#include "ssd/ssd_wave.h"
#include "zohar/za.h"

int x1_SsdGetNewDeivceID(void);
void x1_SsdLinkMidiDevice(SsdMidiDevice *device);
void x1_SsdUnlinkMidiDevice(SsdMidiDevice *device);
void x1_SsdResumeDeviceChannel(SsdMidiDevice *device);
void x1_SsdResumeChannel(SsdChannel *channel);
void x1_SsdSuspendDeviceChannel(SsdMidiDevice *device);
void x1_SsdSuspendChannel(SsdChannel *channel);
void x1_SsdSetMidiDeviceMasterValue(SsdMidiDevice *device, unsigned int note, unsigned int volume, unsigned int panpot);
void x1_SsdEnvxKeyoff(SsdChannel *channel);
void x1_SsdLinkChannelVoice(SsdChannel *channel, SsdVoice *voice);
void x1_SsdKeyonChannelWave(SsdChannel *channel, SsdMidiEvent *event);
void x1_SsdKeyonChannelProgram(SsdChannel *channel, SsdMidiEvent *event);
SsdProgramSplit *x1_SsdGetProgramSplitPtr(SsdProgram *program, int key);
void x1_SsdForceKeyoffChannel(SsdChannel *channel, const SsdMidiEvent *event);
void x1_SsdForceKeyoffChannelVoice(SsdChannel *channel, SsdVoice *voice);
void x1_SsdSetChannelAdsr(SsdChannel *channel, int adsr1, int adsr2);

/*
 * Allocates a MIDI device with channel_count channels and links it into the device list.
 * An out-of-range voice_range bound is reset to the first or last voice.
 */
SsdMidiDevice *x1_SsdNewMidiDevice(int channel_count, int allocation_mode, const SsdVoiceRange *voice_range) {
    SsdMidiDevice *device = x1_SsdNewPtr(sizeof(*device) - sizeof(SsdChannel) + channel_count * sizeof(SsdChannel));
    if (device == 0)
        return 0;
    device->state = 0;
    device->id = x1_SsdGetNewDeivceID();
    device->channel_count = channel_count;
    device->output_volume = SSD_MIDI_VALUE_MAX;
    device->group = ZA_GROUP_EFFECTS; /* the sequences of music change it */
    if (voice_range != 0) {
        device->voice_range = *voice_range;
        if (device->voice_range.first >= SSD_VOICE_COUNT)
            device->voice_range.first = 0;
        if (device->voice_range.last >= SSD_VOICE_COUNT)
            device->voice_range.last = SSD_VOICE_COUNT - 1;
    } else {
        device->voice_range.first = 0;
        device->voice_range.last = SSD_VOICE_COUNT - 1;
    }
    {
        int index;
        SsdChannel *channel = device->channels;
        for (index = 0; index < channel_count;) {
            channel->flags = 0;
            channel->ordinal = index++;
            channel->priority = 0;
            channel->allocation_mode = allocation_mode;
            channel->voice_range = device->voice_range;
            channel->voices = 0;
            channel->device = device;
            ++channel;
        }
    }
    x1_SsdLinkMidiDevice(device);
    x1_SsdResetChannelFader(device, 0);
    return device;
}

void x1_SsdDisposeMidiDevice(SsdMidiDevice *device) {
    x1_SsdResetChannelAll(device, 0);
    x1_SsdUnlinkMidiDevice(device);
    x1_SsdDisposePtr(device);
}

/* Returns the lowest device id from 1 that no linked device uses, or -1 when ids 1 to 254 are all taken. */
int x1_SsdGetNewDeivceID(void) {
    int id = 1;
    SsdMidiDevice *device;
    for (;;) {
        device = x1_SsdWork.devices;
        while (device != 0) {
            if (device->id == id)
                break;
            device = device->next;
        }
        if (device == 0)
            break;
        ++id;
        if (id >= 255) {
            id = -1;
            break;
        }
    }
    return id;
}

void x1_SsdLinkMidiDevice(SsdMidiDevice *device) {
    SsdMidiDevice *tail = x1_SsdWork.devices;
    if (tail != 0) {
        while (tail->next != 0)
            tail = tail->next;
        tail->next = device;
    } else {
        x1_SsdWork.devices = device;
    }
}

void x1_SsdUnlinkMidiDevice(SsdMidiDevice *device) {
    SsdMidiDevice *previous = x1_SsdWork.devices;
    if (previous == device) {
        x1_SsdWork.devices = previous->next;
    } else {
        while (previous->next != device)
            previous = previous->next;
        previous->next = device->next;
    }
}

void x1_SsdResumeDeviceAll(void) {
    SsdMidiDevice *device = x1_SsdWork.devices;
    while (device != 0) {
        x1_SsdResumeDeviceChannel(device);
        device = device->next;
    }
}

void x1_SsdResumeDeviceChannel(SsdMidiDevice *device) {
    int remaining = device->channel_count;
    SsdChannel *channel = device->channels;
    while (remaining != 0) {
        x1_SsdResumeChannel(channel);
        --remaining;
        ++channel;
    }
}

/* Marks every voice on the channel for a volume, pitch and ADSR update. */
void x1_SsdResumeChannel(SsdChannel *channel) {
    SsdVoice *voice = channel->voices;
    while (voice != 0) {
        voice->flags |= SSD_VOICE_FLAG_VOLUME | SSD_VOICE_FLAG_PITCH | SSD_VOICE_FLAG_ADSR1 | SSD_VOICE_FLAG_ADSR2;
        voice = voice->next;
    }
}

void x1_SsdSuspendDeviceAll(void) {
    SsdMidiDevice *device = x1_SsdWork.devices;
    while (device != 0) {
        x1_SsdSuspendDeviceChannel(device);
        device = device->next;
    }
}

void x1_SsdSuspendDeviceChannel(SsdMidiDevice *device) {
    int remaining = device->channel_count;
    SsdChannel *channel = device->channels;
    while (remaining != 0) {
        x1_SsdSuspendChannel(channel);
        --remaining;
        ++channel;
    }
}

/* Mutes every voice on the channel and rewrites its ADSR registers. */
void x1_SsdSuspendChannel(SsdChannel *channel) {
    SsdVoice *voice = channel->voices;
    while (voice != 0) {
        int hardware_voice = voice->core * SSD_CORE_VOICE_COUNT + voice->number;
        unsigned short adsr;
        x1_sound_hw_voice_volume(hardware_voice, 0, 0);
        x1_sound_hw_voice_pitch(hardware_voice, 0);
        adsr = x1_sound_hw_voice_envelope1_read(hardware_voice);
        adsr |= 0x7f00;
        x1_sound_hw_voice_envelope1(hardware_voice, adsr);
        x1_sound_hw_voice_envelope2(hardware_voice,
                                    (x1_sound_hw_voice_envelope2_read(hardware_voice) & 0xe000) | 0x1fe6);
        voice = voice->next;
    }
}

void x1_SsdResetMidiDeviceParam(SsdMidiDevice *device, int flags) {
    int volume = (device->output_volume + 1) * 128;
    device->reset_flags = flags;
    device->volume = SSD_MIDI_VALUE_MAX;
    if (volume != 0)
        --volume;
    device->master_volume = volume * 512;
    device->master_note = 0;
    device->master_panpot = 0;
}

/* Cuts off and resets every channel of the device. A negative flags value selects the stored reset flags. */
void x1_SsdResetChannelAll(SsdMidiDevice *device, int flags) {
    int remaining = device->channel_count;
    SsdChannel *channel = device->channels;
    if (flags < 0)
        flags = device->reset_flags;
    while (remaining != 0) {
        x1_SsdCutoffChannel(channel);
        x1_SsdResetChannel(channel, flags);
        --remaining;
        ++channel;
    }
}

void x1_SsdResetChannel(SsdChannel *channel, int bank) {
    channel->effects = SSD_VOICE_EFFECT_DRY;
    channel->program_type = SSD_PROGRAM_TYPE_WAVE;
    channel->program_index = -1;
    channel->flags = 0;
    channel->bank = bank;
    channel->wave_index = 0;
    channel->transpose = 0;
    channel->pitch_bend = 0;
    channel->channel_volume = SSD_CHANNEL_VOLUME_DEFAULT;
    channel->pitch_offset = 0;
    channel->voices = 0;
    channel->bank_data = 0;
    channel->wave_data = 0;
    channel->program_data = 0;
    channel->expression = SSD_MIDI_VALUE_MAX;
    channel->panpot = SSD_PANPOT_CENTER_FIXED;
    channel->pitch_bend_sensitivity = SSD_PITCH_BEND_SENSITIVITY_DEFAULT;
    channel->volume = channel->fader_volume * SSD_CHANNEL_VOLUME_DEFAULT * SSD_MIDI_VALUE_MAX /
                      (SSD_MIDI_VALUE_MAX * SSD_MIDI_VALUE_MAX);
    x1_SsdInitLfoWork(&channel->lfo);
}

void x1_SsdResetChannelFader(SsdMidiDevice *device, int propagate) {
    int remaining = device->channel_count;
    SsdChannel *channel = device->channels;
    int reset_volume;
    int reset_panpot;
    if (remaining != 0) {
        reset_volume = SSD_MIDI_VALUE_MAX;
        reset_panpot = SSD_MIDI_PAN_CENTER;
        do {
            channel->fader_note = 0;
            channel->fader_volume = reset_volume;
            channel->fader_panpot = reset_panpot;
            if (propagate != 0) {
                int volume = channel->channel_volume;
                int expression = channel->expression;
                channel->volume = volume * expression / SSD_MIDI_VALUE_MAX;
                x1_SsdSetChannelVoiceEvent(channel, SSD_VOICE_EVENT_PITCH | SSD_VOICE_EVENT_VOLUME);
            }
            --remaining;
            ++channel;
        } while (remaining != 0);
    }
}

void x1_SsdSetMidiDevicePriority(SsdMidiDevice *device, unsigned char priority) {
    SsdChannel *channel = device->channels;
    int remaining = device->channel_count;
    while (remaining != 0) {
        channel->priority = priority;
        --remaining;
        ++channel;
    }
}

void x1_SsdSetMidiDeviceMasterValue(SsdMidiDevice *device, unsigned int note, unsigned int volume,
                                    unsigned int panpot) {
    device->master_note = note << 16;
    device->master_volume = volume << 16;
    device->master_panpot = panpot << 16;
    x1_SsdSetChannelAllVoiceEvent(device, SSD_VOICE_EVENT_PITCH | SSD_VOICE_EVENT_VOLUME);
}

void x1_SsdSetMidiDeviceNote(SsdMidiDevice *device, unsigned int note) {
    device->master_note = note << 16;
    x1_SsdSetChannelAllVoiceEvent(device, SSD_VOICE_EVENT_PITCH);
}

void x1_SsdSetMidiDeviceVolume(SsdMidiDevice *device, int volume) {
    device->volume = volume;
    volume = (volume + 1) * (device->output_volume + 1);
    if (volume != 0)
        --volume;
    device->master_volume = volume * 512;
    x1_SsdSetChannelAllVoiceEvent(device, SSD_VOICE_EVENT_VOLUME);
}

void x1_SsdSetMidiDevicePanpot(SsdMidiDevice *device, int panpot) {
    device->master_panpot = (panpot - SSD_MIDI_PAN_CENTER) * 131072;
    x1_SsdSetChannelAllVoiceEvent(device, SSD_VOICE_EVENT_VOLUME);
}

void x1_SsdSetMidiDeviceOutputVolume(SsdMidiDevice *device, int volume) {
    device->output_volume = volume;
    volume = (device->volume + 1) * (volume + 1);
    if (volume != 0)
        --volume;
    device->master_volume = volume * 512;
    x1_SsdSetChannelAllVoiceEvent(device, SSD_VOICE_EVENT_VOLUME);
}

void x1_SsdCutoffDevive(SsdMidiDevice *device) {
    int remaining = device->channel_count;
    SsdChannel *channel = device->channels;
    while (remaining != 0) {
        x1_SsdCutoffChannel(channel);
        --remaining;
        ++channel;
    }
}

void x1_SsdCutoffChannel(SsdChannel *channel) {
    while (channel->voices != 0)
        x1_SsdUnlinkChannelVoice(channel->voices);
}

void x1_SsdEnvxKeyoff(SsdChannel *channel) {
    SsdVoice *voice = channel->voices;

    while (voice != 0) {
        SsdVoice *next = voice->next;

        if (voice->allocation.envx == 0)
            x1_SsdUnlinkChannelVoice(voice);
        voice = next;
    }
}

void x1_SsdLinkChannelVoice(SsdChannel *channel, SsdVoice *voice) {
    if (voice->channel != 0)
        x1_SsdUnlinkChannelVoice(voice);
    voice->next = channel->voices;
    channel->voices = voice;
    voice->channel = channel;
}

/* Unlinks the voice from its channel and clears its key state and next link. */
void x1_SsdUnlinkChannelVoice(SsdVoice *voice) {
    SsdChannel *channel = voice->channel;

    if (channel != 0) {
        SsdVoice *previous = channel->voices;

        if (previous == voice) {
            channel->voices = voice->next;
        } else {
            while (previous->next != voice)
                previous = previous->next;
            previous->next = voice->next;
        }
        voice->channel = 0;
    }
    voice->key_state = 0;
    voice->next = 0;
    x1_SsdCutoffUnlinkVoice(voice);
}

/* Sets the event bits on every voice of every channel of the device. */
void x1_SsdSetChannelAllVoiceEvent(SsdMidiDevice *device, unsigned short events) {
    int channels_remaining = device->channel_count;
    SsdChannel *channel = device->channels;

    while (channels_remaining != 0) {
        --channels_remaining;
        x1_SsdSetChannelVoiceEvent(channel, events);
        ++channel;
    }
}

void x1_SsdSetChannelVoiceEvent(SsdChannel *channel, unsigned short events) {
    SsdVoice *voice = channel->voices;

    while (voice != 0) {
        voice->events |= events;
        voice = voice->next;
    }
}

void x1_SsdSetChannelVoiceVelocity(SsdChannel *channel, int velocity) {
    SsdVoice *voice = channel->voices;
    velocity = velocity << 24;
    if (voice == 0)
        return;
process_voice:
    voice->velocity = (velocity >> 24) * voice->base_velocity;
    voice->events |= SSD_VOICE_EVENT_VOLUME;
    voice = voice->next;
    if (voice != 0)
        goto process_voice;
}

/* Adds the effect bits to the channel and to its voices, and the flags to its voices. */
void x1_SsdSetChannelHWEffectOn(SsdChannel *channel, unsigned char effects, unsigned short flags) {
    SsdVoice *voice = channel->voices;

    channel->effects = effects | channel->effects;
    while (voice != 0) {
        voice->effects |= effects;
        voice->flags |= flags;
        voice = voice->next;
    }
}

/* Clears the effect bits on the channel and on its voices, and sets the flags on its voices. */
void x1_SsdSetChannelHWEffectOff(SsdChannel *channel, unsigned char effects, unsigned short flags) {
    SsdVoice *voice = channel->voices;

    effects = ~effects;
    channel->effects = effects & channel->effects;
    while (voice != 0) {
        voice->effects &= effects;
        voice->flags |= flags;
        voice = voice->next;
    }
}

void x1_SsdKeyonChannel(SsdChannel *channel, SsdMidiEvent *event) {
    if ((channel->flags & SSD_CHANNEL_SLUR) == 0)
        x1_SsdForceKeyoffChannel(channel, event);
    switch (channel->program_type) {
    case SSD_PROGRAM_TYPE_WAVE: x1_SsdKeyonChannelWave(channel, event); break;
    case SSD_PROGRAM_TYPE_PROGRAM: x1_SsdKeyonChannelProgram(channel, event); break;
    }
}

/*
 * Starts a voice for a wave channel from the current wave sample and the channel settings.
 * A channel that no wave or program event reached since its reset has no sample: the
 * battle victory jingle (JINGLE2.SMD) plays notes on twelve such tracks. The original
 * read the sample record and the bank through the null pointers, from the start of the
 * sound processor's memory, and keyed a voice on whatever it found there. Here such a note
 * keys no voice.
 */
void x1_SsdKeyonChannelWave(SsdChannel *channel, SsdMidiEvent *event) {
    SsdWaveSample *wave = channel->wave_data;
    SsdWaveBank *bank = channel->bank_data;
    unsigned int sample_address;
    SsdVoice *voice;

    if (wave == 0 || bank == 0) {
        return;
    }
    sample_address = wave->body_offset;
    voice = x1_SsdGetKeyonVoice(channel, &channel->voice_range);

    if (voice != 0) {
        if ((channel->flags & SSD_CHANNEL_SLUR) == 0) {
            voice->sample_start = sample_address + bank->spu_address;
            voice->loop_start = sample_address + wave->loop_offset;
        }
        voice->key = event->key;
        voice->effects = channel->effects;
        voice->adsr1 = channel->adsr1;
        voice->adsr2 = channel->adsr2;
        voice->release_rate = channel->adsr2 & SSD_ADSR2_RELEASE_RATE_MASK;
        voice->wave_index = channel->wave_index;
        voice->base_velocity = wave->volume;
        voice->base_panpot = wave->pan;
        voice->base_note = wave->base_pitch;
        voice->transpose = 0;
        voice->duration = event->duration;
        voice->note = voice->base_note + (event->key << 8);
        voice->velocity = event->velocity * wave->volume;
        voice->events |= SSD_VOICE_EVENT_PARAMETERS;
        x1_SsdResetLfoProc(&voice->lfo, &channel->lfo);
        x1_SsdKeyonChannelVoice(channel, voice);
    }
}

/* Starts a voice for each program split whose key range contains the key. */
void x1_SsdKeyonChannelProgram(SsdChannel *channel, SsdMidiEvent *event) {
    if ((channel->flags & SSD_CHANNEL_SLUR) == 0) {
        SsdProgram *program = channel->program_data;
        SsdProgramSplit *split = program->splits;
        unsigned short key;
        SsdWaveBank *bank;
        int splits_remaining;

        if ((channel->flags & SSD_CHANNEL_RANDOM_KEY) != 0) {
            key =
                x1_SsdGetRSRandom() % (channel->random_note_high - channel->random_note_low) + channel->random_note_low;
        } else {
            key = event->key;
        }
        bank = channel->bank_data;
        splits_remaining = program->split_count;

        {
            short range_key = key;
            while (splits_remaining != 0) {
                --splits_remaining;
                if (range_key >= split->lower_key && range_key <= split->upper_key) {
                    SsdWaveSample *wave = &bank->samples[split->wave_index];
                    unsigned int sample_address = wave->body_offset;
                    SsdVoiceRange range;
                    SsdVoice *voice;

                    range.first = program->voice_range.first;
                    if (range.first < channel->voice_range.first)
                        range.first = channel->voice_range.first;
                    range.last = program->voice_range.last;
                    if (range.last > channel->voice_range.last)
                        range.last = channel->voice_range.last;
                    voice = x1_SsdGetKeyonVoice(channel, &range);
                    if (voice != 0) {
                        unsigned short adsr2;
                        unsigned short adsr1;
                        int base_velocity;
                        signed char transpose;
                        unsigned short note;

                        voice->sample_start = sample_address + bank->spu_address;
                        voice->loop_start = sample_address + wave->loop_offset;
                        voice->key = key;
                        voice->effects = channel->effects & split->effects;
                        adsr2 = split->adsr2;
                        adsr1 = split->adsr1;
                        voice->adsr2 = adsr2;
                        voice->adsr1 = adsr1;
                        voice->release_rate = adsr2 & SSD_ADSR2_RELEASE_RATE_MASK;
                        voice->wave_index = split->wave_index;
                        base_velocity = wave->volume * split->volume / SSD_MIDI_VALUE_MAX;
                        voice->base_velocity = base_velocity;
                        voice->base_panpot = split->panpot;
                        voice->base_note = wave->base_pitch;
                        transpose = SSD_NOTE_MIDDLE_C - split->root_key;
                        if ((channel->flags & SSD_CHANNEL_FIXED_PITCH) != 0) {
                            voice->transpose = 0;
                            note = voice->base_note + (SSD_NOTE_MIDDLE_C + transpose) * 256;
                        } else {
                            voice->transpose = transpose;
                            note = voice->base_note + ((key + transpose) << 8);
                        }
                        voice->note = note;
                        voice->duration = event->duration;
                        voice->velocity = event->velocity * base_velocity;
                        voice->events |= SSD_VOICE_EVENT_PARAMETERS;
                        x1_SsdResetLfoProc(&voice->lfo, &channel->lfo);
                        x1_SsdKeyonChannelVoice(channel, voice);
                    }
                }
                ++split;
            }
        }
    }
}

/* Returns the first split of the program whose upper key is not below key. */
SsdProgramSplit *x1_SsdGetProgramSplitPtr(SsdProgram *program, int key) {
    SsdProgramSplit *split = program->splits;

    while (split->upper_key < key)
        ++split;
    return split;
}

/* Marks the voice for key-on, unless the channel slurs, and links it to the channel if it is not linked yet. */
void x1_SsdKeyonChannelVoice(SsdChannel *channel, SsdVoice *voice) {
    unsigned short events = voice->events;

    if ((channel->flags & SSD_CHANNEL_SLUR) == 0)
        events |= SSD_VOICE_EVENT_KEYON;
    voice->events = events & ~SSD_VOICE_EVENT_KEYOFF;
    voice->allocation.priority |= (channel->priority << 16) + SSD_VOICE_PRIORITY_ACTIVE;
    if (voice->channel != channel) {
        voice->next = channel->voices;
        channel->voices = voice;
        voice->channel = channel;
    }
}

void x1_SsdSendChannelKeyoffEvent(SsdChannel *channel) {
    if ((channel->flags & (SSD_CHANNEL_SLUR | SSD_CHANNEL_SUSTAIN)) == 0) {
        SsdVoice *voice = channel->voices;

        while (voice != 0) {
            if ((voice->key_state & SSD_VOICE_KEY_RELEASED) != 0)
                x1_SsdKeyoffChannelVoice(channel, voice);
            voice = voice->next;
        }
    }
}

/* Releases every voice on the channel whose key matches the event key. */
void x1_SsdKeyoffChannel(SsdChannel *channel, const SsdMidiEvent *event) {
    SsdVoice *voice = channel->voices;

    while (voice != 0) {
        if (voice->key == event->key)
            x1_SsdKeyoffChannelVoice(channel, voice);
        voice = voice->next;
    }
}

/* Marks the voice key as released and, unless the channel slurs or sustains, starts its release. */
void x1_SsdKeyoffChannelVoice(SsdChannel *channel, SsdVoice *voice) {
    voice->key_state |= SSD_VOICE_KEY_RELEASED;
    if ((channel->flags & (SSD_CHANNEL_SLUR | SSD_CHANNEL_SUSTAIN)) == 0) {
        if (channel->allocation_mode == SSD_ALLOCATION_FIXED)
            voice->allocation.priority &= SSD_VOICE_PRIORITY_KEYOFF_MASK;
        else
            voice->allocation.priority &= SSD_VOICE_PRIORITY_RELEASE;
        voice->adsr2 = (voice->adsr2 & ~SSD_ADSR2_RELEASE_RATE_MASK) | voice->release_rate;
        voice->flags |= SSD_VOICE_FLAG_ADSR2;
        voice->events = (voice->events & SSD_VOICE_EVENT_KEYON) | SSD_VOICE_EVENT_KEYOFF;
    }
}

/* Force-releases every voice on the channel whose key matches the event key. */
void x1_SsdForceKeyoffChannel(SsdChannel *channel, const SsdMidiEvent *event) {
    SsdVoice *voice = channel->voices;

    while (voice != 0) {
        if (voice->key == event->key)
            x1_SsdForceKeyoffChannelVoice(channel, voice);
        voice = voice->next;
    }
}

/* Marks the voice key as released and starts its release at the forced release rate. */
void x1_SsdForceKeyoffChannelVoice(SsdChannel *channel, SsdVoice *voice) {
    voice->key_state |= SSD_VOICE_KEY_RELEASED;
    if (channel->allocation_mode == SSD_ALLOCATION_FIXED)
        voice->allocation.priority &= SSD_VOICE_PRIORITY_KEYOFF_MASK;
    else
        voice->allocation.priority &= SSD_VOICE_PRIORITY_RELEASE;
    voice->adsr2 = (voice->adsr2 & ~SSD_ADSR2_RELEASE_RATE_MASK) | SSD_FORCED_RELEASE_RATE;
    voice->events = (voice->events & SSD_VOICE_EVENT_KEYON) | SSD_VOICE_EVENT_KEYOFF;
    voice->flags |= SSD_VOICE_FLAG_ADSR2;
}

/* Selects a wave sample of the channel bank and clears the program selection. */
void x1_SsdSetChannelWave(SsdChannel *channel, unsigned char wave_index) {
    SsdWaveBank *bank = x1_SsdGetWSPtrBank(channel->bank);
    SsdWaveSample *wave = 0;
    int program_type = 0;
    unsigned char index = wave_index;

    if (bank != 0) {
        channel->wave_index = wave_index;
        if (index < bank->sample_count) {
            wave = &bank->samples[index];
            if (wave->volume != 0) {
                unsigned short adsr1 = wave->adsr1;
                unsigned short adsr2 = wave->adsr2;
                channel->adsr1 = adsr1;
                channel->adsr2 = adsr2;
                program_type = SSD_PROGRAM_TYPE_WAVE;
            }
        }
    }
    channel->program_type = program_type;
    channel->bank_data = bank;
    channel->wave_data = wave;
    channel->program_index = -1;
    channel->program_data = 0;
}

/* Selects a program of the channel bank and returns it, or 0 when the index has no program. */
SsdProgram *x1_SsdSetChannelProgram(SsdChannel *channel, unsigned char program_index) {
    SsdProgram *program = 0;
    int selected_index = -1;
    SsdWaveBank *bank = x1_SsdGetWSPtrBank(channel->bank);
    int program_type = 0;

    if (bank != 0 && program_index < bank->program_count) {
        unsigned short *offsets = bank->programs;

        if (offsets != 0) {
            unsigned short offset = offsets[program_index];

            if (offset != 0) {
                unsigned short adsr1;
                unsigned short adsr2;

                selected_index = program_index;
                /* Program-table entries are byte offsets from the table base. */
                program = (SsdProgram *)((unsigned char *)offsets + offset);
                adsr1 = program->adsr1;
                adsr2 = program->adsr2;
                channel->adsr1 = adsr1;
                channel->adsr2 = adsr2;
                x1_SsdInitLfoParam(&channel->lfo, program->lfo);
                program_type = SSD_PROGRAM_TYPE_PROGRAM;
            }
        }
    }
    channel->program_index = selected_index;
    channel->program_type = program_type;
    channel->bank_data = bank;
    channel->program_data = program;
    return program;
}

void x1_SsdSetChannelAdsr(SsdChannel *channel, int adsr1, int adsr2) {
    channel->adsr1 = adsr1;
    channel->adsr2 = adsr2;
}
