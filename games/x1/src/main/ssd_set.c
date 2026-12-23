#include "common.h"

#include "main/ssd_init.h"
#include "main/ssd_set.h"
#include "ssd/ssd_out.h"
#include "ssd/ssd_voic.h"

void x1_SsdSetOutputMode(int mode) {
    RSSD_CALL(x1_ssd_SsdSetOutputMode(mode));
}

/*
 * Selected the mode of the digital output. The driver had no function for this request and
 * answered it as an unknown one, so the call changed nothing. It still counts as a call
 * without a result.
 */
void x1_SsdSetSPDIFMode(int mode) {
    RSSD_CALL((void)mode);
}

/*
 * The first argument is unused. The original sent the volume alone, and the driver read its
 * second argument, the length of the fade, from a word of the request that nothing had set.
 * The volume is set at once here.
 */
void x1_SsdSetSpuVolume(int unused, int volume) {
    RSSD_CALL(x1_ssd_SsdSetSpuVolume(volume, 0));
}

/* The first argument is unused. As with SsdSetSpuVolume, the volume is set at once. */
void x1_SsdSetCDVolume(int unused, int volume) {
    RSSD_CALL(x1_ssd_SsdSetCDVolume(volume, 0));
}

/*
 * Passes the four words unchanged to the driver's SsdSetReverbParameter, which reads the low
 * byte of the first word as the room type and its high bits as the core. The second word is
 * the depth, the third the delay and the fourth the feedback. The reverb of that core is
 * then switched on with the new attributes, as the receiving side of the original did.
 */
void x1_SsdSetReverbParameter(int effectSelector, int effectAttr1, int effectAttr2, int effectAttr3) {
    if (x1_RssdCallBegin(0) != 0) {
        int core = effectSelector == SSD_REVERB_MODE_NONE ? 0 : (effectSelector >> 8);
        x1_ssd_SsdSetReverbParameter(effectSelector, effectAttr1, effectAttr2, effectAttr3);
        if (core >= 0 && core < SSD_CORE_COUNT) {
            x1_SsdReverbClearCompleted(core, 1);
            x1_SsdEnableReverbParam(core);
        }
        x1_RssdCallEnd();
    }
}
