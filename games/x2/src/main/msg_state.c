#include "common.h"
#include "shared.h"
#include "main/pad.h"
#include "main/talk_natives.h"
#include "main/msg_balance.h"
#include "main/msg_state.h"
#include "main/effect_request.h"
#include "main/msg_window_text.h"
#include "main/msg_window_slot.h"
#include "main/msg_window_close.h"
#include "main/timecode_choice.h"
#include "main/msg_slot_start.h"
#include "main/msg_window_open.h"
#include "main/msg_window_scroll.h"
#include "main/msg_window_advance.h"
#include "main/timecode_hms.h"
#include "x2_frame.h"
#include "x2_quick_heal.h"

static int x2_msgFastTextOn(void) {
    const ZGameRunArgs *session = x2_frame_session();
    return session != 0 && session->fast_text_on != 0 && session->fast_text_on(session->service_user);
}

/* Message-system state. msgWindow is the window object, msgChoice the choice
 * object and msgPanel the panel object; the init, close and show functions
 * below call the same object methods on each of them. */
extern int x2_msgSlotIndex;   /* current slot index into msgSlotFlags; -1 when none */
extern int x2_msgChoiceTimer; /* choice timer: set to 0x5A, ticked, cleared at zero */
static MsgSlot msgChoice;
MsgSlot x2_msgPanel; /* lies right before the window in the original (see x2_msgWindowCloseAll) */
/* Global (msg_window_bind.c's purchase window uses it), allocated in this file's .bss after the statics. */
MsgWindow x2_msgWindow;
/* Slot index -1 (no slot open) reached the word before the flag words in the original, the last word of the
 * message window object, which msgWindowReset clears with the flags; it has a word of its own here. */
static int msgSlotFlagWords[6]; /* [0]: slot -1; [1..5]: the five per-slot flag words */

/* Reset the slot flags, the window, the choice and the slot index. */
void x2_msgStateReset(void) {
    memset(msgSlotFlagWords, 0, sizeof(msgSlotFlagWords));
    x2_msgWindowReset(&x2_msgWindow);
    x2_msgWindowCloseAll(&x2_msgWindow);
    x2_msgWindowSetStartValue(1);
    x2_msgEntryClear(&msgChoice);
    x2_msgSlotIndex = -1;
    x2_msgChoiceTimer = 0;
    x2_talkStateReset();
    x2_quick_heal_dialog_reset();
}

/* Same reset as msgStateReset, and the panel object is initialised too. */
void x2_msgResetAll(void) {
    memset(msgSlotFlagWords, 0, sizeof(msgSlotFlagWords));
    x2_msgWindowReset(&x2_msgWindow);
    x2_msgWindowCloseAll(&x2_msgWindow);
    x2_msgWindowSetStartValue(1);
    x2_msgEntryClear(&msgChoice);
    x2_msgEntryClear(&x2_msgPanel);
    x2_msgSlotIndex = -1;
    x2_msgChoiceTimer = 0;
    x2_talkStateReset();
    x2_quick_heal_dialog_reset();
}

void x2_msgGameFlagClearUnlessKept(void) {
    if (x2_msgSlotTestCurrent(MSG_SLOT_KEEP_GAME_FLAG) == 0) {
        x2_msgGameFlagClear();
    }
}

int x2_msgSlotTest(int index, int mask);

/* Test the flag bits of the current slot. */
int x2_msgSlotTestCurrent(int mask) {
    return x2_msgSlotTest(x2_msgSlotCurrent(), mask);
}

/* Clear every slot flag word. */
void x2_msgSlotClearAll(void) {
    int count;

    for (count = 4; count >= 0; count--) {
        msgSlotFlagWords[count + 1] = 0;
    }
}

/* Store a flag word for one slot. */
void x2_msgSlotSet(int index, int value) {
    msgSlotFlagWords[index + 1] = value;
}

/* Return the bits of slot `index` that are set in `mask`. */
int x2_msgSlotTest(int index, int mask) {
    return msgSlotFlagWords[index + 1] & mask;
}

/* Nonzero while the window reports busy (MSG_WINDOW_BUSY). */
int x2_msgWindowBusy(void) {
    return x2_msgWindowTestCurrentFlags(&x2_msgWindow, MSG_WINDOW_BUSY);
}

int x2_msgWindowHasMore(void) {
    return x2_msgWindowPollMoreText(&x2_msgWindow);
}

/* The current slot index (-1 when no slot is open). */
int x2_msgSlotCurrent(void) {
    return x2_msgSlotIndex;
}

/* One step of the open message (nothing while the window status is 2): CIRCLE finishes the window's text,
 * shows the next page or closes the slot; CROSS closes a slot that allows it while the window is not
 * locked. */
void x2_msgUpdate(void) {
    if (x2_msgSlotCurrent() < 0) {
        return;
    }
    if (x2_msgWindowCurrentStatus(&x2_msgWindow) == 2) {
        return;
    }
    if (x2_PadData[0].pressed & PAD_CIRCLE) {
        if (x2_msgSlotTestCurrent(MSG_SLOT_NO_CIRCLE) == 0) {
            if (x2_msgWindowTestCurrentFlags(&x2_msgWindow, MSG_WINDOW_SCANNING) == 1) {
                x2_msgWindowSeekToWindowEnd(&x2_msgWindow);
            } else if (x2_msgWindowHasMore()) {
                if (x2_msgWindowBusy() == 0) {
                    x2_msgWindowAdvanceCurrent(&x2_msgWindow, 1);
                    x2_msgWindowStartScan(&x2_msgWindow);
                }
            } else if (x2_msgWindowInUse() == 1 && x2_msgWindowBusy() == 0) {
                x2_msgGameFlagClearUnlessKept();
                x2_msgWindowCloseCurrent(&x2_msgWindow);
                x2_msgSlotIndex--;
            }
        } else if (x2_msgFastTextOn() && x2_msgWindowTestCurrentFlags(&x2_msgWindow, MSG_WINDOW_SCANNING) == 1) {
            x2_msgWindowSeekToWindowEnd(&x2_msgWindow);
        }
    }
    if (x2_msgSlotTestCurrent(MSG_SLOT_CROSS_CLOSES) && x2_msgWindowTestCurrentFlags(&x2_msgWindow, MSG_WINDOW_OPENING) == 0 &&
        (x2_PadData[0].pressed & PAD_CROSS)) {
        x2_msgGameFlagClearUnlessKept();
        x2_msgWindowCloseCurrent(&x2_msgWindow);
        x2_msgSlotIndex--;
    }
}

/* Runs msgUpdate unless the choice is in state 3, then counts the choice timer down and closes the choice
 * when it runs out. */
void x2_msgUpdateTimed(void) {
    if (x2_msgSlotStatus(&msgChoice) != 3) {
        x2_msgUpdate();
    }
    if (x2_msgChoiceTimer > 0) {
        if (--x2_msgChoiceTimer == 0) {
            x2_msgChoiceCloseByState(&msgChoice);
        }
    }
}

/* Activates the talk when the window is not in status 2 and the current slot has option bit 0x2 (the bit that
 * suppresses the page cursor), requests the window flush, and queues the choice and the panel objects for this
 * frame's update and draw. Nothing is closed here. */
void x2_msgQueueClose(void) {
    if ((x2_msgWindowCurrentStatus(&x2_msgWindow) != 2) && (x2_msgSlotTestCurrent(2) != 0)) {
        x2_msgWindowActivateTalk();
    }
    x2_msgWindowRequestFlush(&x2_msgWindow);
    x2_msgQueueEntry(&msgChoice);
    x2_msgQueueEntry(&x2_msgPanel);
}

/* Begin a message: reset the window and the choice, open slot 0. */
void x2_msgBegin(void) {
    x2_msgWindowCloseAll(&x2_msgWindow);
    x2_msgChoiceCloseByState(&msgChoice);
    x2_msgSlotIndex = -1;
    x2_msgWindowOpenNextTextSlot(&x2_msgWindow);
    x2_msgSlotIndex += 1;
    x2_msgGameFlagSet();
}

void x2_msgWindowCloseForTalk(void) {
    x2_msgWindowCloseAll(&x2_msgWindow);
    x2_msgSlotIndex = -1;
}

/* Clear the choice and stop its timer. */
void x2_msgChoiceClear(void) {
    x2_msgChoiceCloseByState(&msgChoice);
    x2_msgChoiceTimer = 0;
}

/* Sets text argument `slot` (1 to 10) of the current message record to `value`. */
void x2_msgWindowSetSlot(int slot, int value) {
    x2_msgWindowSetCurrentSlot(&x2_msgWindow, slot, value);
}

/* Set the text of the current message record. */
void x2_msgWindowSetScriptText(const char *text) {
    x2_msgWindowFeedCurrentText(&x2_msgWindow, text);
}

/* Open the next window record with the text pointer `text` and raise the game flag. */
void x2_msgWindowOpenText(char *text) {
    x2_msgWindowOpenNextSlot(&x2_msgWindow);
    x2_msgWindowSetCurrentText(&x2_msgWindow, text);
    x2_msgGameFlagSet();
}

u32 x2_msgWindowInUse(void) {
    if (x2_msgWindowBusy() != 0) {
        return 1U;
    }
    return (u32)~x2_msgWindowGetFirstWord(&x2_msgWindow) >> 0x1F;
}

void x2_msgWindowOpenNext(void) {
    x2_msgWindowOpenNextSlot(&x2_msgWindow);
}

/* Set the window's value. */
void x2_msgSetCurrentText(char *text) {
    x2_msgWindowSetCurrentText(&x2_msgWindow, text);
}

/* Poll the window: when it has finished and is ready, return the selected
 * index; CIRCLE (0x20) resets the window, UP and DOWN move the
 * selection by -1 and +1. Returns -1 otherwise. */
int x2_msgPollSelect(void) {
    int selected;
    PadRecord *pad;

    if (x2_msgWindowTestCurrentFlags(&x2_msgWindow, 0x14) == 0) {
        if ((x2_msgWindowTestCurrentFlags(&x2_msgWindow, 8) == 0) && (x2_msgWindowTestCurrentFlags(&x2_msgWindow, 2) != 0)) {
            selected = x2_msgWindowGetCurrentItemIndex(&x2_msgWindow);
            x2_msgGameFlagClearUnlessKept();
            return selected;
        }
        pad = x2_PadData;
        if (pad->pressed & PAD_CIRCLE) {
            x2_msgWindowCloseAll(&x2_msgWindow);
        }
        if (pad->directionRepeated & PAD_UP) {
            x2_msgWindowMoveSelection(&x2_msgWindow, -1);
        }
        if (pad->directionRepeated & PAD_DOWN) {
            x2_msgWindowMoveSelection(&x2_msgWindow, 1);
        }
    }
    return -1;
}

/* Show the item notice ("Acquired") for the item name; its timer runs from 0x5A. */
void x2_msgChoiceShow(char *name) {
    x2_msgChoiceTimer = 0x5A;
    x2_msgChoiceShowSingle(&msgChoice, name);
    x2_msgSlotPlaceByState(&msgChoice, 0xA, 0x20);
}

/* Show the item notice for the item name and count; its timer runs from 0x5A. */
void x2_msgChoiceShowPair(char *name, int count) {
    x2_msgChoiceTimer = 0x5A;
    x2_msgItemSlotStart(&msgChoice, name, count);
    x2_msgSlotPlaceByState(&msgChoice, 0xA, 0x20);
}

/* Opens the number entry: its timeline starts at startFrame, then its digit count is set to digitCount. */
void x2_msgChoiceOpen(int startFrame, int digitCount) {
    x2_timecodeStartAtFrame(&msgChoice, startFrame);
    x2_msgChoiceSetIndex(&msgChoice, digitCount);
}

/* Polls the open choice: CIRCLE closes it and returns its frame count; left/right and up/down move the
 * selection. -1 while no choice is open or while a cursor move or digit roll (TIMECODE_FLAG_CURSOR_MOVE,
 * TIMECODE_FLAG_DIGIT_ROLL, mask 0x300) is running. */
int x2_msgChoicePoll(void) {
    int frames;

    if (x2_msgChoiceTestFlags(&msgChoice.flags, MSG_CHOICE_OPEN) == 0) {
        return -1;
    }
    if (x2_msgChoiceTestFlags(&msgChoice.flags, 0x300) != 0) {
        return -1;
    }
    if (x2_PadData[0].pressed & PAD_CIRCLE) {
        frames = x2_msgChoiceGetFrames(&msgChoice);
        x2_msgChoiceCloseByState(&msgChoice);
        x2_msgWindowCloseAll(&x2_msgWindow);
        x2_msgGameFlagClear();
        return frames;
    }
    if (x2_PadData[0].directionRepeated & PAD_LEFT) {
        x2_msgChoiceStepSelection(&msgChoice, 1);
    }
    if (x2_PadData[0].directionRepeated & PAD_RIGHT) {
        x2_msgChoiceStepSelection(&msgChoice, -1);
    }
    if (x2_PadData[0].directionRepeated & PAD_UP) {
        x2_msgChoiceStepValue(&msgChoice, 1);
    }
    if (x2_PadData[0].directionRepeated & PAD_DOWN) {
        x2_msgChoiceStepValue(&msgChoice, -1);
    }
    return -1;
}

/* Open the panel, then show its default entry. */
void x2_msgPanelOpen(void) {
    x2_timecodeStartAtHms(&x2_msgPanel, 0, 0, 0);
    x2_msgPanelShowDefault();
}

/* Set the panel's timecode: hours, minutes, seconds and frames. */
void x2_msgPanelSetTimecode(int hours, int minutes, int seconds, int frames) {
    x2_timecodeSetHmsf(&x2_msgPanel, hours, minutes, seconds, frames);
}

/* Show the default panel entry: x 0x151, y 8. */
void x2_msgPanelShowDefault(void) {
    x2_msgPanelShow(0x151, 8);
}

/* Places the panel at x and y. */
void x2_msgPanelShow(int x, int y) {
    x2_msgSlotPlaceByState(&x2_msgPanel, x, y);
}

/* Clear the panel. */
void x2_msgPanelClear(void) {
    x2_msgChoiceCloseByState(&x2_msgPanel);
}

int x2_msgSlotIndex = 0;
int x2_msgChoiceTimer = 0;
