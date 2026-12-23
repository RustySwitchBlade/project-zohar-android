#include "ssd/ssd_dev.h"
#include "ssd/ssd_voic.h"

/*
 * Register helpers of the driver. A voice is numbered 0 to 47 here: the first 24 belong
 * to the first core and the rest to the second. The values are the ones the driver
 * computed for the sound processor's registers, handed to the hardware layer unchanged.
 */

void x1_SsdSetVoiceVolume(int voice, int left, int right) {
    x1_sound_hw_voice_volume(voice, left, right);
}

void x1_SsdSetVoicePitch(int voice, int pitch) {
    x1_sound_hw_voice_pitch(voice, pitch);
}

void x1_SsdSetVoiceAdsr1(int voice, int adsr) {
    x1_sound_hw_voice_envelope1(voice, adsr);
}

void x1_SsdSetVoiceAdsr2(int voice, int adsr) {
    x1_sound_hw_voice_envelope2(voice, adsr);
}

/* Sets the attack rate and mode in the voice's ADSR1 word, keeping its low byte. */
void x1_SsdSetVoiceARAttr(int voice, int rate, int mode) {
    unsigned short adsr = x1_sound_hw_voice_envelope1_read(voice);
    adsr = (adsr & 0xff) | (rate << 8) | (mode << 15);
    x1_sound_hw_voice_envelope1(voice, adsr);
}

/* Sets the decay rate in the voice's ADSR1 word, keeping its other bits. */
void x1_SsdSetVoiceDR(int voice, int rate) {
    unsigned short adsr = x1_sound_hw_voice_envelope1_read(voice);
    adsr = (adsr & 0xff0f) | (rate << 4);
    x1_sound_hw_voice_envelope1(voice, adsr);
}

/* Sets the sustain level in the voice's ADSR1 word. */
void x1_SsdSetVoiceSL(int voice, int level) {
    unsigned short adsr = x1_sound_hw_voice_envelope1_read(voice);
    adsr = level | (adsr & 0xfff0);
    x1_sound_hw_voice_envelope1(voice, adsr);
}

/* Sets the sustain rate and mode in the voice's ADSR2 word. */
void x1_SsdSetVoiceSRAttr(int voice, int rate, int mode) {
    unsigned short adsr = x1_sound_hw_voice_envelope2_read(voice);
    adsr = (adsr & 0x203f) | (rate << 6) | (mode << 13);
    x1_sound_hw_voice_envelope2(voice, adsr);
}

/* Sets the release rate and mode in the voice's ADSR2 word. */
void x1_SsdSetVoiceRRAttr(int voice, int rate, int mode) {
    unsigned short adsr = x1_sound_hw_voice_envelope2_read(voice);
    adsr = (adsr & 0xffc0) | rate | (mode << 5);
    x1_sound_hw_voice_envelope2(voice, adsr);
}

void x1_SsdSetVoiceStartAddress(int voice, unsigned int address) {
    x1_sound_hw_voice_start_address(voice, address);
}

void x1_SsdSetVoiceLoopStartAddress(int voice, unsigned int address) {
    x1_sound_hw_voice_loop_address(voice, address);
}

void x1_SsdGetVoiceEnvelope(int voice, unsigned short *envelope) {
    *envelope = x1_sound_hw_voice_level(voice);
}

/* Sets the left and right master volume on both cores. The core argument is not used. */
void x1_SsdSetMasterVolume(int core, int left, int right) {
    x1_sound_hw_master_volume(0, left, right);
    x1_sound_hw_master_volume(1, left, right);
}

/* Does nothing. */
void x1_SsdSetStreamVolume(int core, int left, int right) {}

void x1_SsdSetReverb(int core, int enabled) {
    x1_sound_hw_reverb_enable(core, enabled);
}

/* Does nothing. */
void x1_SsdSetReverbModeType(int core, int type) {}

void x1_SsdSetReverbModeDepth(int core, int left, int right) {
    X1SoundReverb reverb;
    x1_sound_hw_reverb_read(core, &reverb);
    reverb.depth_left = left;
    reverb.depth_right = right;
    x1_sound_hw_reverb_write(core, &reverb);
}

/* Does nothing. */
void x1_SsdSetReverbModeDelayTime(int core, int delay) {}

/* Does nothing. */
void x1_SsdSetReverbModeFeedback(int core, int feedback) {}
