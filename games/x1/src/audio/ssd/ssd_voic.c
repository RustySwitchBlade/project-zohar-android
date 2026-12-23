#include "ssd/ssd_voic.h"
#include "ssd/ssd_chan.h"
#include "ssd/ssd_data.h"
#include "ssd/ssd_dev.h"
#include "ssd/ssd_init.h"
#include "x1_detectors.h"

void x1_SsdKeyoffUnlinkVoice(SsdVoice *voice);
void x1_SsdCutoffVoice(SsdVoice *voice);

/* Clears the per-core switch words and gives every voice its index, core and number. */
void x1_SsdInitVoiceManager(void) {
    int i;
    int core;
    int index;
    for (i = 0; i < SSD_CORE_COUNT; ++i) {
        x1_sound_hw_key_off(i, SSD_CORE_VOICE_MASK);
        x1_SsdWork.cores.switches.key_on[i] = 0;
        x1_SsdWork.cores.switches.key_off[i] = 0;
        x1_SsdWork.cores.switches.cutoff[i] = 0;
        x1_SsdWork.cores.switches.pitch_modulation[i] = 0;
        x1_SsdWork.cores.switches.noise[i] = 0;
        x1_SsdWork.cores.switches.reverb_mix[i] = 0;
        x1_SsdWork.cores.switches.dry_mix[i] = 0;
    }
    x1_SsdWork.cores.switches.active_voices = 0;
    index = 0;
    for (core = 0; core < SSD_CORE_COUNT; ++core) {
        for (i = 0; i < SSD_CORE_VOICE_COUNT; ++i) {
            x1_SsdWork.voices[index].index = index;
            x1_SsdWork.voices[index].number = i;
            x1_SsdWork.voices[index].core = core;
            x1_SsdWork.voices[index].state = 0;
            x1_SsdWork.voices[index].allocation.priority = 0;
            ++index;
        }
    }
}

/*
 * Chooses and unlinks the voice for a key-on within range. Allocation mode 2 takes
 * range->first only when its priority is below the channel's, else returns null.
 * Other modes take the lowest-priority voice in the range.
 */
SsdVoice *x1_SsdGetKeyonVoice(SsdChannel *channel, SsdVoiceRange *range) {
    SsdVoice *voice;
    int i;
    unsigned int priority;
    int selected;
    switch (channel->allocation_mode) {
    case 2:
        voice = channel->voices;
        if (voice != 0)
            return voice;
        voice = &x1_SsdWork.voices[range->first];
        priority = (channel->priority << 16) + SSD_VOICE_PRIORITY_ACTIVE;
        if (voice->allocation.priority < priority) {
            if (voice->allocation.priority >= SSD_VOICE_PRIORITY_ACTIVE)
                x1_detect_voice_taken(0);
            x1_SsdUnlinkChannelVoice(voice);
        } else {
            x1_detect_voice_taken(1);
            voice = 0;
        }
        return voice;
    case 1:
        voice = channel->voices;
        if (voice != 0)
            return voice;
        break;
    case 0:
    default: break;
    }
    i = range->first;
    priority = (channel->priority << 16) + SSD_VOICE_PRIORITY_ACTIVE;
    selected = SSD_VOICE_COUNT;
    for (; i <= range->last; ++i) {
        unsigned int candidate = x1_SsdWork.voices[i].allocation.priority;
        if (candidate < priority) {
            selected = i;
            if (candidate == 0)
                break;
            priority = candidate;
        }
    }
    i = selected;
    if (selected >= SSD_VOICE_COUNT) {
        x1_detect_voice_taken(1);
        voice = 0;
    } else {
        voice = &x1_SsdWork.voices[i];
        /* The detectors count a note that takes a voice still sounding (x1_detectors.h). */
        if (voice->allocation.priority >= SSD_VOICE_PRIORITY_ACTIVE)
            x1_detect_voice_taken(0);
        x1_SsdUnlinkChannelVoice(voice);
    }
    return voice;
}

/* Marks a voice active with its flags fully set, and queues key-on for its hardware voice. */
void x1_SsdKeyonVoice(SsdVoice *voice) {
    int core;
    unsigned int mask;
    /* The voice's mix group: its sequence's (music or effects), or for a voice that no sequence
     * owns (a stream or a sampling voice) the group the stream in play was opened for. */
    x1_sound_hw_voice_group(voice->core * SSD_CORE_VOICE_COUNT + voice->number,
                            voice->channel != 0 && voice->channel->device != 0 ? voice->channel->device->group
                                                                               : x1_sound_hw_stream_group_get());
    voice->allocation.priority |= SSD_VOICE_PRIORITY_ACTIVE;
    voice->flags = SSD_VOICE_FLAG_ALL;
    core = voice->core;
    mask = 1 << voice->number;
    x1_SsdWork.cores.switches.key_off[core] &= ~mask;
    x1_SsdWork.cores.switches.cutoff[core] &= ~mask;
    x1_SsdWork.cores.switches.key_on[core] |= mask;
}

/* Moves a voice's key bit from the key-on word to the key-off word. */
void x1_SsdKeyoffUnlinkVoice(SsdVoice *voice) {
    unsigned int mask;
    int core;
    voice->allocation.priority = (unsigned char)voice->allocation.priority;
    mask = 1 << voice->number;
    core = voice->core;
    x1_SsdWork.cores.switches.key_on[core] &= ~mask;
    x1_SsdWork.cores.switches.key_off[core] |= mask;
}

/* Moves a voice's key bit from the key-on word to the cutoff word. */
void x1_SsdCutoffUnlinkVoice(SsdVoice *voice) {
    unsigned int mask;
    int core;
    voice->allocation.priority = (unsigned char)voice->allocation.priority;
    mask = 1 << voice->number;
    core = voice->core;
    x1_SsdWork.cores.switches.key_on[core] &= ~mask;
    x1_SsdWork.cores.switches.cutoff[core] |= mask;
}

/* Clears the voice's key-on bit and sets its cutoff bit. */
void x1_SsdCutoffVoice(SsdVoice *voice) {
    unsigned int mask;
    int core;
    voice->allocation.priority &= SSD_VOICE_PRIORITY_KEYOFF_MASK;
    mask = 1 << voice->number;
    core = voice->core;
    x1_SsdWork.cores.switches.key_on[core] &= ~mask;
    x1_SsdWork.cores.switches.cutoff[core] |= mask;
}

/* Clears the voice's key-on bit and sets its key-off bit. */
void x1_SsdKeyoffVoice(SsdVoice *voice) {
    unsigned int mask;
    int core;
    voice->allocation.priority &= SSD_VOICE_PRIORITY_KEYOFF_MASK;
    mask = 1 << voice->number;
    core = voice->core;
    x1_SsdWork.cores.switches.key_on[core] &= ~mask;
    x1_SsdWork.cores.switches.key_off[core] |= mask;
}

/* Writes the dirty parameters of every active voice to the hardware, then applies the switches. */
void x1_SsdSetVoiceKeyon(void) {
    unsigned short changes[2];
    SsdVoice *voice = x1_SsdWork.voices;
    int i;
    int core;
    int hardware_voice;
    unsigned short dirty;
    unsigned int mask;
    changes[1] = 0;
    changes[0] = 0;
    /* Push each dirty active voice's parameters to its hardware voice. */
    for (i = 0; i < SSD_VOICE_COUNT; ++i) {
        if (voice->allocation.priority & SSD_VOICE_PRIORITY_ACTIVE) {
            dirty = voice->flags;
            if (dirty != 0) {
                core = voice->core;
                hardware_voice = core * SSD_CORE_VOICE_COUNT + voice->number;
                if (dirty & SSD_VOICE_FLAG_VOLUME)
                    x1_sound_hw_voice_volume(hardware_voice, voice->left_volume, voice->right_volume);
                if (dirty & SSD_VOICE_FLAG_PITCH)
                    x1_sound_hw_voice_pitch(hardware_voice, voice->pitch);
                if (dirty & SSD_VOICE_FLAG_SAMPLE_ADDRESS)
                    x1_sound_hw_voice_start_address(hardware_voice, voice->sample_start);
                if (dirty & SSD_VOICE_FLAG_ADSR1)
                    x1_sound_hw_voice_envelope1(hardware_voice, voice->adsr1);
                if (dirty & SSD_VOICE_FLAG_ADSR2)
                    x1_sound_hw_voice_envelope2(hardware_voice, voice->adsr2);
                if (dirty & SSD_VOICE_FLAG_EFFECTS) {
                    mask = 1 << voice->number;
                    if (dirty & SSD_VOICE_FLAG_PITCH_MOD) {
                        changes[core] |= SSD_VOICE_FLAG_PITCH_MOD;
                        if (voice->effects & SSD_VOICE_EFFECT_PITCH_MOD)
                            x1_SsdWork.cores.switches.pitch_modulation[core] |= mask;
                        else
                            x1_SsdWork.cores.switches.pitch_modulation[core] &= ~mask;
                    }
                    if (dirty & SSD_VOICE_FLAG_NOISE) {
                        changes[core] |= SSD_VOICE_FLAG_NOISE;
                        if (voice->effects & SSD_VOICE_EFFECT_NOISE)
                            x1_SsdWork.cores.switches.noise[core] |= mask;
                        else
                            x1_SsdWork.cores.switches.noise[core] &= ~mask;
                    }
                    if (dirty & SSD_VOICE_FLAG_REVERB) {
                        changes[core] |= SSD_VOICE_FLAG_REVERB;
                        if (voice->effects & SSD_VOICE_EFFECT_REVERB)
                            x1_SsdWork.cores.switches.reverb_mix[core] |= mask;
                        else
                            x1_SsdWork.cores.switches.reverb_mix[core] &= ~mask;
                    }
                    if (dirty & SSD_VOICE_FLAG_DRY) {
                        changes[core] |= SSD_VOICE_FLAG_DRY;
                        if (voice->effects & SSD_VOICE_EFFECT_DRY)
                            x1_SsdWork.cores.switches.dry_mix[core] |= mask;
                        else
                            x1_SsdWork.cores.switches.dry_mix[core] &= ~mask;
                    }
                }
                voice->flags = 0;
            }
        }
        ++voice;
    }
    /* Apply the changed effect switches, then send each core's pending key-on bits. */
    for (core = 0; core < SSD_CORE_COUNT; ++core) {
        if (changes[core] & SSD_VOICE_FLAG_EFFECTS) {
            if (changes[core] & SSD_VOICE_FLAG_PITCH_MOD)
                x1_sound_hw_pitch_modulation(core, x1_SsdWork.cores.switches.pitch_modulation[core]);
            if (changes[core] & SSD_VOICE_FLAG_NOISE)
                x1_sound_hw_noise(core, x1_SsdWork.cores.switches.noise[core]);
            /* The original wrote each of these masks to a left and a right register. */
            if (changes[core] & SSD_VOICE_FLAG_REVERB)
                x1_sound_hw_reverb_send(core, x1_SsdWork.cores.switches.reverb_mix[core]);
            if (changes[core] & SSD_VOICE_FLAG_DRY)
                x1_sound_hw_dry(core, x1_SsdWork.cores.switches.dry_mix[core]);
        }
        if (x1_SsdWork.cores.switches.key_on[core] != 0) {
            x1_sound_hw_key_on(core, x1_SsdWork.cores.switches.key_on[core]);
            x1_SsdWork.cores.switches.key_on[core] = 0;
        }
    }
}

/*
 * Applies pending key-offs per core. Cut-off voices first get their ADSR2 low bits
 * set to 0x66. The key-off switch write then clears both pending masks.
 */
void x1_SsdSetVoiceKeyoff(void) {
    int core;
    int voice;
    unsigned int bits;
    for (core = 0; core < SSD_CORE_COUNT; ++core) {
        bits = x1_SsdWork.cores.switches.cutoff[core];
        if (bits != 0) {
            for (voice = 0; voice < SSD_CORE_VOICE_COUNT; ++voice) {
                if (bits & (1 << voice)) {
                    int hardware_voice = core * SSD_CORE_VOICE_COUNT + voice;
                    unsigned short adsr = x1_sound_hw_voice_envelope2_read(hardware_voice);
                    x1_sound_hw_voice_envelope2(hardware_voice, (adsr & 0xffc0) | 0x66);
                }
            }
        }
        bits |= x1_SsdWork.cores.switches.key_off[core];
        if (bits != 0) {
            x1_sound_hw_key_off(core, bits);
            x1_SsdWork.cores.switches.key_off[core] = x1_SsdWork.cores.switches.cutoff[core] = 0;
        }
    }
}

/* Converts a note to a pitch: looks up the pitch table, then shifts the value by a key-table term. */
int x1_SsdNoteToPitch(int note) {
    int key_index;
    int key;
    int pitch_index;
    int pitch;
    int distance;
    unsigned normalized;
    if (note < 0)
        note = 0;
    key_index = (unsigned)note >> 8;
    if (key_index > 116) {
        key_index = 116;
        note = 0xff;
    }
    key = x1_SsdAllKeyTable[key_index];
    pitch_index = (note & 0xff) + ((key & 0xf) << 8);
    if (pitch_index < 0)
        pitch_index = 0;
    else if (pitch_index > 3071)
        pitch_index = 3071;
    pitch = x1_SsdAllPitchTable[pitch_index];
    distance = 6 - (key >> 4);
    normalized = (unsigned)distance;
    distance >>= 31;
    normalized = (normalized ^ ((unsigned)distance & 224U)) & 255U;
    do {
        return (pitch) >> (normalized);
    } while (0);
}

/* Applies the release attribute to every voice, sends key-off to both cores and unlinks all voices. */
void x1_SsdCompellingKeyoff(void) {
    int i;
    SsdVoice *voice;
    for (i = 0; i < SSD_VOICE_COUNT; ++i) {
        x1_SsdSetVoiceRRAttr(i, 6, 3);
    }
    x1_sound_hw_key_off(0, SSD_CORE_VOICE_MASK);
    x1_sound_hw_key_off(1, SSD_CORE_VOICE_MASK);
    voice = x1_SsdWork.voices;
    for (i = 0; i < SSD_VOICE_COUNT; ++i) {
        x1_SsdUnlinkChannelVoice(voice);
        ++voice;
    }
}

/*
 * Computes the left and right output volumes from a volume and a pan value.
 * The volume is squared first. Mono output uses one level for both sides.
 */
void x1_SsdCalcDirectVoiceVolume(short output[2], int volume, int pan) {
    int left;
    int right;
    volume *= volume;
    pan = (pan - 1) << 8;
    if (pan > SSD_PAN_RANGE)
        pan = SSD_PAN_RANGE;
    if (pan < 0)
        pan = 0;
    if (x1_SsdWork.output_mode) {
        if (pan < SSD_PAN_CENTER) {
            right = pan * SSD_PAN_CENTER_GAIN / SSD_PAN_CENTER;
            left = SSD_PAN_UNITY_GAIN - pan * SSD_PAN_ATTENUATION / SSD_PAN_CENTER;
        } else {
            pan = SSD_PAN_RANGE - pan;
            left = pan * SSD_PAN_CENTER_GAIN / SSD_PAN_CENTER;
            right = SSD_PAN_UNITY_GAIN - pan * SSD_PAN_ATTENUATION / SSD_PAN_CENTER;
        }
        left = left * volume >> 15;
        right = right * volume >> 15;
    } else {
        right = volume * SSD_PAN_CENTER_GAIN >> 15;
        left = right;
    }
    output[0] = left & 0x7fff;
    output[1] = right & 0x7fff;
}
