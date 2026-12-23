#include "ssd/ssd_out.h"
#include "ssd/ssd_chan.h"
#include "ssd/ssd_dev.h"
#include "ssd/ssd_init.h"
#include "ssd/ssd_seq.h"

void x1_SsdSetAudioAttenuator(int value);
void x1_SsdSetCDMixingReverb(int left, int right);
void x1_SsdCheckWideMode(void);
void x1_SsdSetGroupOutputVolume(int volume, int unused, int group);
void x1_SsdReverbClear(void);
void x1_SsdReverbClearCallback(void);

/* Sets the default output state: stereo, default master and CD volume and CD reverb. */
void x1_SsdInitOutputControl(void) {
    x1_SsdWork.master_depth_right = x1_SsdWork.master_depth_left = 0;
    x1_SsdWork.output_flags = 12;
    x1_SsdWork.sequence_volume = SSD_MIDI_VALUE_MAX;
    x1_SsdWork.effect_volume = SSD_MIDI_VALUE_MAX;
    x1_ssd_SsdSetOutputMode(SSD_OUTPUT_STEREO);
    x1_ssd_SsdSetSpuVolume(SSD_MASTER_VOLUME_DEFAULT, 0);
    x1_ssd_SsdSetCDVolume(0, 0);
    x1_SsdSetAudioAttenuator(128);
    x1_SsdSetCDMixingReverb(0, 1);
    /* The original also set the digital output mode and cleared two routing bits of each core's
     * mixer here (bits 4 and 5 of MMIX: after them neither core 1's external input, the output
     * of core 0, nor the block input reaches a reverb). The voice bank has no output mode and
     * its routing is fixed to the state these writes leave. */
}

/* Switches to the output mode (stereo or surround), then refreshes the reverb depths, voice volumes and core 1 output
 * levels. */
void x1_ssd_SsdSetOutputMode(int mode) {
    SsdSequence *sequence;
    int left;
    int right;
    x1_SsdWork.output_mode = mode;
    x1_SsdCheckWideMode();
    x1_SsdSetReverbModeDepth(0, x1_SsdWork.cores.reverb[0].volume.left, x1_SsdWork.cores.reverb[0].volume.right);
    x1_SsdSetReverbModeDepth(1, x1_SsdWork.cores.reverb[1].volume.left, x1_SsdWork.cores.reverb[1].volume.right);
    for (sequence = x1_SsdWork.sequences; sequence; sequence = sequence->next)
        x1_SsdSetChannelAllVoiceEvent(sequence->device, SSD_VOICE_EVENT_VOLUME);
    if (mode < SSD_OUTPUT_SURROUND) {
        left = right = SSD_SPU_VOLUME_MAX;
    } else {
        left = SSD_SPU_VOLUME_MAX;
        right = -SSD_SPU_VOLUME_MAX;
    }
    /* The volume of core 0's output inside core 1, which inverts one side of it in surround mode. */
    x1_sound_hw_input_volume(1, left, right);
}

/* Sets the master volume: applied at once when frames is 0, otherwise faded over frames. */
void x1_ssd_SsdSetSpuVolume(int volume, int frames) {
    int difference;
    x1_SsdWork.master_fade.target = volume << 16;
    if (frames == 0) {
        x1_SsdWork.master_fade.current.value = volume << 16;
        x1_SsdWork.master_fade.remaining = 0;
        x1_SsdWork.master_depth = volume;
        x1_SsdSetVolumeRec((short)volume, &x1_SsdWork.master_volume, 0);
        x1_SsdWork.output_flags |= SSD_OUTPUT_MASTER_VOLUME;
    } else {
        difference = (volume << 8) - (x1_SsdWork.master_fade.current.value >> 8);
        if (difference) {
            x1_SsdWork.master_fade.remaining = frames;
            x1_SsdWork.master_fade.step = (difference / frames) << 8;
        } else {
            x1_SsdWork.master_fade.remaining = 0;
            x1_SsdWork.master_fade.step = 0;
        }
    }
}

/* Sets the CD volume: applied at once when frames is 0, otherwise faded over frames. */
void x1_ssd_SsdSetCDVolume(int volume, int frames) {
    int difference;
    x1_SsdWork.cd_fade.target = volume << 16;
    if (frames == 0) {
        x1_SsdWork.cd_fade.current.value = volume << 16;
        x1_SsdWork.cd_fade.remaining = 0;
        x1_SsdWork.cd_depth = volume;
        x1_SsdWork.cd_volume.right = volume;
        x1_SsdWork.cd_volume.left = volume;
        x1_SsdWork.output_flags |= SSD_OUTPUT_CD_VOLUME;
    } else {
        difference = (volume << 8) - (x1_SsdWork.cd_fade.current.value >> 8);
        if (difference) {
            x1_SsdWork.cd_fade.remaining = frames;
            x1_SsdWork.cd_fade.step = (difference / frames) << 8;
        } else {
            x1_SsdWork.cd_fade.remaining = 0;
            x1_SsdWork.cd_fade.step = 0;
        }
    }
}

/* Sets the output volume of sequences (not effects) and applies it to them. */
void x1_ssd_SsdSetSequenceOutputVolume(int volume, int unused) {
    x1_SsdWork.sequence_volume = volume;
    x1_SsdSetGroupOutputVolume(volume, unused, 0);
}

/* Sets the output volume of effect sequences and applies it to them. */
void x1_SsdSetEffectOutputVolume(int volume, int unused) {
    x1_SsdWork.effect_volume = volume;
    x1_SsdSetGroupOutputVolume(volume, unused, 1);
}

/* Applies volume to every sequence whose effect flag equals group. */
void x1_SsdSetGroupOutputVolume(int volume, int unused, int group) {
    SsdSequence *sequence;
    for (sequence = x1_SsdWork.sequences; sequence; sequence = sequence->next) {
        if (sequence->is_effect == group) {
            sequence->output_volume = volume;
            x1_SsdSetMidiDeviceOutputVolume(sequence->device, volume);
        }
    }
}

/* Sets the left and right CD reverb levels. */
void x1_SsdSetCDMixingReverb(int left, int right) {
    x1_SsdWork.cd_reverb_left = left;
    x1_SsdWork.cd_reverb_right = right;
    x1_SsdWork.output_flags |= SSD_OUTPUT_CD_REVERB;
}

/* Does nothing. */
void x1_SsdSetAudioAttenuator(int value) {}

/*
 * Sets the mode, delay, feedback and depth of a reverb core. The high byte of mode
 * selects the core. Reprograms the core's reverb when the mode changes and
 * returns 1 in that case.
 */
int x1_ssd_SsdSetReverbParameter(int mode, int depth, int delay, int feedback) {
    X1SoundReverb attributes;
    int core;
    int changed;
    SsdReverbState *reverb;
    if (mode == SSD_REVERB_MODE_SKIP)
        return 0;
    changed = 0;
    if (mode == SSD_REVERB_MODE_NONE) {
        core = 0;
    } else {
        core = mode >> 8;
        mode = (signed char)(mode & 0xff);
        if (mode == SSD_REVERB_MODE_SKIP)
            return 0;
    }
    if (core < 0 || core >= SSD_CORE_COUNT)
        return 0;
    reverb = &x1_SsdWork.cores.reverb[core];
    if (mode == SSD_REVERB_MODE_OFF) {
        feedback = 0;
        delay = 0;
        depth = 0;
    } else if (mode == SSD_REVERB_MODE_NONE) {
        mode = reverb->mode;
    }
    x1_sound_hw_reverb_read(core, &attributes);
    if (attributes.mode != mode || mode == SSD_REVERB_MODE_OFF) {
        /* The original pointed the core at the end of its work area here. */
        changed = 1;
    }
    reverb->mode = mode;
    reverb->delay = delay;
    reverb->feedback = feedback;
    reverb->depth = depth;
    x1_SsdCheckWideMode();
    attributes.mode = mode;
    attributes.delay = delay;
    attributes.feedback = feedback;
    if (changed) {
        attributes.depth_right = 0;
        attributes.depth_left = 0;
    } else {
        attributes.depth_left = reverb->volume.left;
        attributes.depth_right = reverb->volume.right;
    }
    /* The original cleared the work area after a change of mode. The voice bank clears its
     * work buffer itself when the room type changes. */
    x1_sound_hw_reverb_write(core, &attributes);
    return changed;
}

/* Writes the stored reverb settings of core to the hardware. */
void x1_SsdEnableReverbParam(int core) {
    X1SoundReverb attributes;
    if (core < 0 || core >= SSD_CORE_COUNT)
        return;
    attributes.mode = x1_SsdWork.cores.reverb[core].mode;
    attributes.depth_left = x1_SsdWork.cores.reverb[core].volume.left;
    attributes.depth_right = x1_SsdWork.cores.reverb[core].volume.right;
    attributes.delay = x1_SsdWork.cores.reverb[core].delay;
    attributes.feedback = x1_SsdWork.cores.reverb[core].feedback;
    x1_sound_hw_reverb_write(core, &attributes);
}

/* Recomputes the volume records of the master, CD and both reverb cores for the current output mode. */
void x1_SsdCheckWideMode(void) {
    x1_SsdSetVolumeRec(x1_SsdWork.master_depth, &x1_SsdWork.master_volume, 0);
    x1_SsdWork.cd_volume.right = x1_SsdWork.cd_depth;
    x1_SsdWork.cd_volume.left = x1_SsdWork.cd_depth;
    x1_SsdSetVolumeRec(x1_SsdWork.cores.reverb[0].depth, &x1_SsdWork.cores.reverb[0].volume, 1);
    x1_SsdSetVolumeRec(x1_SsdWork.cores.reverb[1].depth, &x1_SsdWork.cores.reverb[1].volume, 1);
    x1_SsdWork.output_flags |= SSD_OUTPUT_MASTER_VOLUME;
}

/* Writes volume to the left and right fields of output, negating one side in surround modes.
 * Core master volumes (reverb == 0) are masked to 15 bits so negative values encode fixed
 * inverted phase rather than triggering SPU2 volume sweep mode. */
void x1_SsdSetVolumeRec(int volume, SsdStereoVolume *output, int reverb) {
    unsigned int mode;
    int left = volume;
    int right = volume;
    mode = x1_SsdWork.output_mode;
    if (mode >= SSD_OUTPUT_SURROUND) {
        if (mode == SSD_OUTPUT_SURROUND && reverb == 1) {
            right = -volume;
        } else if (mode == SSD_OUTPUT_SURROUND || reverb != 0) {
            left = -volume;
        } else {
            right = -volume;
        }
    }
    if (reverb == 0) {
        left &= 0x7fff;
        right &= 0x7fff;
    }
    output->left = (short)left;
    output->right = (short)right;
}

/* Does nothing. */
void x1_SsdReverbClear(void) {}

/* Does nothing. */
void x1_SsdReverbClearCallback(void) {}

/* Returns the stored reverb clear result. The original first waited for the transfer that cleared the work area. */
int x1_SsdReverbClearCompleted(int core, int wait) {
    return x1_SsdWork.reverb_clear_result;
}
