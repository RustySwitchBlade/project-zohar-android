#include "common.h"
#include "main/textStep.h"
#include "main/textStepState.h"
#include "main/xgl_pad.h"
#include "x3_frame.h"

extern PadRecord x3_PadData[];
void x3_textAgeWindow(TextReveal *reveal);

static int x3_fastTextOn(void) {
    const ZGameRunArgs *session = x3_frame_session();
    return session != 0 && session->fast_text_on != 0 && session->fast_text_on(session->service_user);
}

/* Per-frame state update of one text step: runs the steps its status word selects (countdown, frame advance, timer,
 * progress), then the wait state, pad input and completion checks. */
void x3_textStepStateUpdate(TextStep *tag) {
    tag->statusBits &= ~0x100;
    x3_textAgeWindow(&tag->reveal);
    if (tag->statusBits & 0x80) {
        x3_textStepHoldCountdown(tag);
    }
    if (tag->statusBits & 0x200) {
        x3_textStepFlashFrameAdvance(tag);
    }
    if (tag->statusBits & 0x2) {
        x3_textStepOpenTimerAdvance(tag);
    }
    if (tag->statusBits & 0x4) {
        x3_textStepCloseTimerTick(tag);
    }
    if (tag->statusBits & 0x10) {
        x3_textStepChangeProgressAdvance(tag);
    }
    if (tag->statusBits & 0x16) {
        return;
    }
    x3_textStepUpdateWaitState(tag);
    if (tag->statusBits & 0x10) {
        return;
    }
    {
        int fastTextConsumed = x3_fastTextOn() && (tag->textFlags & 8) && (x3_PadData[0].pressed & 0x20) &&
                               tag->reveal.stopped == 0 && (tag->cursor < tag->windowEnd || tag->reveal.budget > 0);
        x3_textStepPollPadInput(tag);
        if (tag->textFlags & 0x10) {
            x3_textStepSkipAll(tag);
        }
        if (fastTextConsumed) {
            if (tag->cursor == tag->windowEnd && tag->reveal.budget == 0) {
                tag->statusBits |= 0x100;
                if (*tag->cursor == 0) {
                    if (tag->textFlags & 0x4) {
                        tag->statusBits |= 0x400;
                    }
                    if ((tag->textFlags & 0x10) && (x3_PadData[0].pressed & 0x40)) {
                        tag->statusBits |= 0x400;
                    }
                }
            }
        } else {
            x3_textStepCompletionCheck(tag);
        }
    }
    if (tag->statusBits & 0x96) {
        return;
    }
    if (tag->statusBits & 0x400) {
        x3_textStepTryResolveWait(tag);
    }
}

/* Counts holdFrames down by one per frame, once it is already zero, flag 0x80 clears. */
void x3_textStepHoldCountdown(TextStep *tag) {
    unsigned int ticks;
    ticks = tag->holdFrames;
    if (ticks != 0) {
        tag->holdFrames = ticks + 0xFF;
        return;
    }
    tag->statusBits &= ~0x80;
}

/* Counts the frames of the flash after the balloon opened, at 12 frames flag 0x200 clears. */
void x3_textStepFlashFrameAdvance(TextStep *tag) {
    tag->frameCount = tag->frameCount + 1;
    if (tag->frameCount >= 0xC) {
        tag->statusBits &= ~0x200;
    }
}

/* Advances the timer by one frame step. At 1.0 the timer stops, a balloon that opened without the flags 0x60 starts
 * the flash (flag 0x200, frame counter from zero). */
void x3_textStepOpenTimerAdvance(TextStep *tag) {
    f32 updatedTimer;

    updatedTimer = tag->openTimer + x3_textStepAdvanceRate(tag);
    tag->openTimer = updatedTimer;
    if (updatedTimer < 1.0f) {
        return;
    }
    if (tag->textFlags & 0x1) {
        if (!(tag->statusBits & 0x60)) {
            tag->statusBits |= 0x200;
            tag->frameCount = 0;
        }
    }
    tag->openTimer = 1.0f;
    tag->statusBits &= ~0x62;
}

/* Counts the timer down by one step of textStepAdvanceRate(), once it is no longer above zero, the timer
 * stops at 0, flags 0x64 clear and the step state goes back to pending. */
void x3_textStepCloseTimerTick(TextStep *tag) {
    f32 remaining;

    remaining = tag->openTimer - x3_textStepAdvanceRate(tag);
    tag->openTimer = remaining;
    if (!(remaining > 0.0f)) {
        tag->openTimer = 0.0f;
        tag->statusBits &= ~0x64;
        x3_stepStateResetToPending(tag);
    }
}

/* Adds one step of textStepAdvanceRate() to the change progress, clamped at 1.0, reaching 1.0 clears flag 0x10. */
void x3_textStepChangeProgressAdvance(TextStep *tag) {
    f32 progress;

    progress = tag->changeProgress + x3_textStepAdvanceRate(tag);
    tag->changeProgress = progress;
    if (!(progress < 1.0f)) {
        tag->changeProgress = 1.0f;
        tag->statusBits &= ~0x10;
    }
}

/* At the end of the text (read and write cursors equal, no buffered head, the byte at the cursor not NUL): input bit
 * 0x4 syncs the window and marks the step started, bit 0x8 does the same while pad button 0x20 is pressed, otherwise it
 * sets flag 0x100. */
void x3_textStepUpdateWaitState(TextStep *tag) {
    if (tag->cursor == tag->windowEnd && tag->reveal.budget == 0 && *tag->cursor != 0) {
        if (tag->textFlags & 4) {
            x3_stepStateSyncWindow(tag);
            x3_textStepStartPageChange(tag, 0);
        }
        if (tag->textFlags & 8) {
            if (x3_PadData[0].pressed & 0x20) {
                x3_stepStateSyncWindow(tag);
                x3_textStepStartPageChange(tag, 0);
            } else {
                tag->statusBits = tag->statusBits | 0x100;
            }
        }
    }
}

/* Picks the step mode from the pad: with input bit 0x8, pressed button 0x20 gives mode 2, held 0x20 gives
 * mode 1, otherwise mode 0, without bit 0x8 the mode is 0. */
void x3_textStepPollPadInput(TextStep *tag) {
    if (tag->textFlags & 8) {
        if (x3_PadData[0].pressed & 0x20) {
            x3_stepStateAdvanceText(tag, x3_fastTextOn() ? 3 : 2);
            return;
        }
        if (x3_PadData[0].held & 0x20) {
            x3_stepStateAdvanceText(tag, 1);
            return;
        }
        x3_stepStateAdvanceText(tag, 0);
        return;
    }
    x3_stepStateAdvanceText(tag, 0);
}

/* While pad button 0x40 (CROSS) is pressed, skips to the end of the message: clears the reveal speed and advances the
 * text (mode 0) until the write cursor stops moving, syncing the window after each non-NUL byte. */
void x3_textStepSkipAll(TextStep *tag) {
    char *previousEnd;

    if (x3_PadData[0].pressed & 0x40) {
        tag->reveal.speed = 0;
        do {
            previousEnd = tag->windowEnd;
            x3_stepStateAdvanceText(tag, 0);
            if (*tag->windowEnd != 0) {
                x3_stepStateSyncWindow(tag);
            }
        } while (previousEnd != tag->windowEnd);
    }
}

/* Completion check: when the read and write cursors are at the end of the text, flags 0x400
 * are set for the input handling the text step selects and flag 0x100 is always set. */
void x3_textStepCompletionCheck(TextStep *tag) {
    if (tag->cursor != tag->windowEnd || tag->reveal.budget != 0 || *tag->cursor != 0) {
        return;
    }
    if (tag->textFlags & 0x4) {
        tag->statusBits |= 0x400;
    }
    if (tag->textFlags & 0x8) {
        if (x3_PadData[0].pressed & 0x20) {
            tag->statusBits |= 0x400;
        }
    }
    if (tag->textFlags & 0x10) {
        if (x3_PadData[0].pressed & 0x40) {
            tag->statusBits |= 0x400;
        }
    }
    tag->statusBits |= 0x100;
}

void x3_textStepCloseWhenHeld(TextStep *textStep);

/* If strstr finds no "<f" in the text, updates the hold state, otherwise sets flag 0x800. */
void x3_textStepTryResolveWait(TextStep *tag) {
    if (strstr(tag->textStart, "<f") == 0) {
        x3_textStepCloseWhenHeld(tag);
        return;
    }
    tag->statusBits |= 0x800;
}
