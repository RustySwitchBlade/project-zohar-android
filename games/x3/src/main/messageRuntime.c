#include "common.h"
#include "main/gameLoop.h"
#include "main/optionsSceneReturn.h"
#include "main/messageControl.h"
#include "main/messageRuntime.h"
#include "main/rg_dispmodel.h"
#include "main/sb_vm.h"
#include "main/selectBox.h"
#include "main/stageState.h"
#include "main/systemMessageTable.h"
#include "main/textStep.h"
#include "main/xc_decode.h"
#include "main/xenoActor.h"
#include "main/xglCdReadQueue.h"
#include "main/xgl_pad.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "main/mcSaveImage.h"
#include "x3_draw.h"
#include "x3_frame.h"
#include "x3_original_defect.h"
#include "main/sound_driver.h"

#include <stdlib.h>

/* The message block of the port: the 24 balloon slots, the talk window, the selection box, the debug text selector, the
 * event windows with their face pictures and picture fade, and the notice window. */
MessageBlock x3_gMessageBlock;
#define gMessageBlock x3_gMessageBlock

/* Script owner and native names. The string tables of the original sat in read-only data, the tables below use them
 * directly. */
extern PadRecord x3_PadData[];

/* A debug value editor is drawn with these two texts and the format of its number. */
static const char sDebugValueEditorFormat[] = "$colc0c0c0;$bg1;%04d";
static const char sDebugCursorDownText[] = "$col2000c0;\xa2\xa6";
static const char sDebugCursorUpText[] = "$col2000c0;\xa2\xa4";

/* The item and money notice formats: a subtitle header, a literal backslash and n for the line break, the font symbol
 * command 0x0c with its three argument bytes, and the coloured names. */
static const char sNoticeFormatFull[] = "<s0>%s%s:\\n\014\300\300\300%s%s%s\014\300\300\300%s";
static const char sNoticeColorHeader[] = "$col509030;";
static const char sNoticeColorBody[] = "$col404080;";
static const char sNoticeFormatShort[] = "<s0>%s%s:\\n\014\300\300\300%s";
static const char sNoticeItemNameFormat[] = "%s%s\014\300\300\300";
static const char sNoticeAmountFormat[] = "%d";
static const char sMoneyNoticeFormat[] = "<s0>%s%s:\\n\014\300\300\300%s%s%dG\014\300\300\300%s";

/* The label of the message mode: a text with commands (position, size, colour). The byte at index 12 is the alpha that
 * messageModeLabelDraw writes before the label is printed. */
static char sMessageModeLabel[] = "\x0b\x19\x02\x0d\x02\x0c"
                                  "88p"
                                  "\x0f"
                                  "D"
                                  "\x01\xff"
                                  "$shadow+0,+2,000000;$prop1;";

/* Defined in rgDispModelRecord.c, returns the actor of a model key. */
XenoActor *x3_rgDispModelGetActorId(s32 key);
s32 x3_vmArgGet(SbThread *thread, s32 argIndex);
char *x3_vmStringGet(SbThread *thread, s32 key);
s32 x3_VM_PLUGIN_CNT_GET(SbThread *thread);
s32 x3_sbNativeOwnerAdd(const char *name, SbNativeMethod *methods);

void x3_balloonsCloseForOwner(s32 owner, s32 blendResetMode);
s32 x3_balloonOwnerState(s32 ownerId);
void x3_balloonStart(s32 speaker, char *text, s32 slotParamValue, s32 blendMode);


/* Script native "Msg" of module extalk (gExtalkNativeTable[0]): argument 1 is the owner key (a person). It opens a
 * balloon with the text of argument 2 over that owner, when the owner already has a balloon, its slots are closed first
 * (balloonsCloseForOwner). */
s32 x3_sbNativeBalloonOpen(SbThread *thread, s32 *unusedWait) {
    s32 ownerKey;
    s32 slotParam;
    s32 argCount;

    if (x3_VM_PLUGIN_CNT_GET(thread) < 2 || x3_VM_PLUGIN_CNT_GET(thread) >= 4) {
        return 0;
    }
    ownerKey = x3_vmArgGet(thread, 1);
    argCount = x3_VM_PLUGIN_CNT_GET(thread);
    if (argCount >= 3) {
        slotParam = x3_vmArgGet(thread, 3);
    } else {
        slotParam = 0;
    }
    if (x3_balloonOwnerState(ownerKey) == 0) {
        x3_balloonStart(ownerKey, x3_vmStringGet(thread, x3_vmArgGet(thread, 2)), slotParam, 0);
    } else {
        x3_balloonsCloseForOwner(ownerKey, 1);
        x3_balloonStart(ownerKey, x3_vmStringGet(thread, x3_vmArgGet(thread, 2)), slotParam, 1);
    }
    return 1;
}

/* Script native "Exit" (gExtalkNativeTable[0] tag): clears the owner slots with balloonsCloseForOwner and blend mode 0.
 */
s32 x3_sbNativeStopOwnedEntries(SbThread *thread, s32 *unusedWait) {
    s32 ownerId;

    ownerId = x3_vmArgGet(thread, 1);
    x3_balloonsCloseForOwner(ownerId, 0);
    return 1;
}

/* Script native "MsgWait" (gExtalkNativeTable[1]): stores 1 in *waitStatus when the owner slot state is 1. */
s32 x3_sbNativeQueryOwnedEntry(SbThread *thread, s32 *waitStatus) {
    s32 ownedEntryFound;
    s32 ownerId;

    ownerId = x3_vmArgGet(thread, 1);
    ownedEntryFound = x3_balloonOwnerState(ownerId);
    if (ownedEntryFound == 1) {
        *waitStatus = ownedEntryFound;
    }
    return 1;
}

s32 x3_keywordLabelAnyActive(const char *entry);
s32 x3_fieldAiTalkRunning(void);
s32 x3_talkPartnerAcceptByName(const char *ownerArg);

/* Script native "KeyWait" (gExtalkNativeTable[1] tag): sets *waitStatus when the keyed entry is active and neither
 * scene bit 1 nor talkPartnerAcceptByName holds. */
s32 x3_sbNativeKeyWait(SbThread *thread, s32 *waitStatus) {
    char *keyedEntry;

    keyedEntry = x3_vmStringGet(thread, x3_vmArgGet(thread, 1));
    if (keyedEntry == 0) {
        return 0;
    }
    if (x3_keywordLabelAnyActive(keyedEntry) == 0) {
        return 0;
    }
    if (x3_fieldAiTalkRunning() != 0) {
        *waitStatus = 1;
    } else if (x3_talkPartnerAcceptByName(keyedEntry) == 0) {
        *waitStatus = 1;
    }
    return 1;
}

double dpmul(double a, double b);
float dptofp(double a);
double fptodp(float value);
double dpsub(double a, double b);
f32 x3_xglPointLength(const Vector4 *a, const Vector4 *b);

/* Script native "NpclenGet" (gExtalkNativeTable[2]): the distance between actor 0 and the actor named by argument 1,
 * times 100. Returns 0 when that actor is missing. */
s32 x3_sbNativeNpcDistance(SbThread *thread, s32 *unusedWait) {
    XenoActor *actors[2];
    f32 dx;
    f32 dy;
    f32 dz;
    f32 distance;

    /* actors[0] is the actor of id 0, actors[1] the actor named by the script argument. */
    actors[0] = x3_rgDispModelGetActorId(0);
    actors[1] = x3_rgDispModelGetActorId(x3_vmArgGet(thread, 1));
    if (actors[1] == 0) {
        return 0;
    }
    /* B20: NpclenGet read the position of actor 0 without a test that it exists */
    if (actors[0] == 0) {
        X3_ORIGINAL_DEFECT(B20, "NpclenGet: no actor 0");
        return 0;
    }
    dx = actors[1]->position.x - actors[0]->position.x;
    dy = actors[1]->position.y - actors[0]->position.y;
    dz = actors[1]->position.z - actors[0]->position.z;
    distance = __builtin_sqrtf(dx * dx + dy * dy + dz * dz);
    return (s32)(distance * 100.0f);
}

void x3_nextWindowHearSet(f32 auxLevel);

/* Script native "HearReserve" (gExtalkNativeTable[2] tag): argument 1, through dpmul and dptofp, becomes aux value A.
 */
s32 x3_sbNativeHearReserve(SbThread *thread, s32 *unusedWait) {
    float reserveValue;

    reserveValue = x3_vmArgGet(thread, 1);
    x3_nextWindowHearSet(dptofp(dpmul(reserveValue, 0.01)));
    return 1;
}

void x3_nextWindowScaleSet(f32 auxAlpha);

/* Script native "ScaleReserve" (gExtalkNativeTable[3]): argument 1, through dpmul and dptofp, becomes aux value B. */
s32 x3_sbNativeScaleReserve(SbThread *thread, s32 *unusedWait) {
    float reserveValue;

    reserveValue = x3_vmArgGet(thread, 1);
    x3_nextWindowScaleSet(dptofp(dpmul(reserveValue, 0.01)));
    return 1;
}

/* Script native "Msg" of module talk (gTalkNativeTable[0]): opens the talk window (talkWindowStart) with the text of
 * argument 1, the play mode of argument 2, and bits 0 and 1 of argument 3 as the channel and the play parameter. Waits
 * while the window is open. */
s32 x3_sbNativeTalkWindowOpen(SbThread *thread, s32 *waitStatus) {
    s32 playMode;
    s32 channel;
    s32 playParam;

    playMode = 0;
    channel = 0;
    playParam = 0;
    if (x3_VM_PLUGIN_CNT_GET(thread) <= 0 || x3_VM_PLUGIN_CNT_GET(thread) >= 4) {
        return 0;
    }
    if (x3_VM_PLUGIN_CNT_GET(thread) >= 2) {
        playMode = x3_vmArgGet(thread, 2);
    }
    if (x3_VM_PLUGIN_CNT_GET(thread) >= 3) {
        channel = x3_vmArgGet(thread, 3) & 1;
        playParam = x3_vmArgGet(thread, 3) & 2;
    }
    if (x3_talkWindowStart(x3_vmStringGet(thread, x3_vmArgGet(thread, 1)), playMode, channel, playParam) != 0) {
        *waitStatus = 1;
    }
    return 1;
}

s32 x3_thoughtWindowStart(char *path, s32 playMode);

/* Script native "Think" (gTalkNativeTable[0] tag): opens the thought window (thoughtWindowStart) with the text of
 * argument 1 and sets *waitStatus when that returns nonzero. */
s32 x3_sbNativeThoughtWindowOpen(SbThread *thread, s32 *waitStatus) {
    s32 testOperand;

    testOperand = 0;
    if ((x3_VM_PLUGIN_CNT_GET(thread) <= 0) || (x3_VM_PLUGIN_CNT_GET(thread) >= 3)) {
        return 0;
    }
    if (x3_VM_PLUGIN_CNT_GET(thread) >= 2) {
        testOperand = x3_vmArgGet(thread, 2);
    }
    if (x3_thoughtWindowStart(x3_vmStringGet(thread, x3_vmArgGet(thread, 1)), testOperand) != 0) {
        *waitStatus = 1;
    }
    return 1;
}

s32 x3_systemWindowStart(char *path, s32 playMode);

/* Script native "Sys" (gTalkNativeTable[1]): as the "Think" native, but opens the system window (systemWindowStart,
 * playFlag 2). */
s32 x3_sbNativeSystemWindowOpen(SbThread *thread, s32 *waitStatus) {
    s32 testOperand;

    testOperand = 0;
    if ((x3_VM_PLUGIN_CNT_GET(thread) <= 0) || (x3_VM_PLUGIN_CNT_GET(thread) >= 3)) {
        return 0;
    }
    if (x3_VM_PLUGIN_CNT_GET(thread) >= 2) {
        testOperand = x3_vmArgGet(thread, 2);
    }
    if (x3_systemWindowStart(x3_vmStringGet(thread, x3_vmArgGet(thread, 1)), testOperand) != 0) {
        *waitStatus = 1;
    }
    return 1;
}

void x3_selectBoxOpen(char *keyedEntry);

/* Script native "Sel" (gTalkNativeTable[1] tag): opens the selection box with the choice text of argument 1
 * (selectBoxOpen sets it up). */
s32 x3_sbNativeSelectBoxOpen(SbThread *thread, s32 *unusedWait) {
    x3_selectBoxOpen(x3_vmStringGet(thread, x3_vmArgGet(thread, 1)));
    return 1;
}

s32 x3_selectBoxChoicePoll(void);

/* Script native "SelResult" (gTalkNativeTable[2]): sets *waitStatus while the choice poll (selectBoxChoicePoll) returns
 * 0, and returns the chosen row plus one. */
s32 x3_sbNativeSelectResult(SbThread *unusedThread, s32 *waitStatus) {
    s32 nativeCheckResult;

    nativeCheckResult = x3_selectBoxChoicePoll();
    if (nativeCheckResult == 0) {
        *waitStatus = 1;
    }
    return nativeCheckResult;
}

void x3_nextWindowPositionSet(f32 originX, f32 originY);

/* Script native "PosReserve" (gTalkNativeTable[2] tag): arguments 1 and 2 become aux values C and D through
 * nextWindowPositionSet. */
s32 x3_vmArgSetFloatPair(SbThread *thread, s32 *unusedWait) {
    f32 nextWindowX;
    f32 nextWindowY;

    nextWindowX = x3_vmArgGet(thread, 1);
    nextWindowY = x3_vmArgGet(thread, 2);
    x3_nextWindowPositionSet(nextWindowX, nextWindowY);
    return 1;
}

s32 x3_eventMessageStart(s32 channel, s32 faceKey, char *voiceName, char *textSource, s32 textFlagSwitch,
                         s32 holdFrames);

/* Script native "EvtMsg" (gTalkNativeTable[3]): shows an event message with eventMessageStart: the channel (argument
 * 1), face key (argument 2), voice name (argument 3), text (argument 4), auto-advance switch (argument 5) and hold
 * frames (argument 6). */
s32 x3_sbNativeEvtMsgPlay(SbThread *thread, s32 *channelStarted) {
    char *voiceName;
    s32 textFlagSwitch;
    s32 holdFrames;
    s32 channel;
    s32 faceKey;
    char *textSource;
    s32 voiceNameArg;
    s32 argCount;

    if (x3_VM_PLUGIN_CNT_GET(thread) < 4 || x3_VM_PLUGIN_CNT_GET(thread) >= 7) {
        return 0;
    }
    voiceNameArg = x3_vmArgGet(thread, 3);
    voiceName = 0;
    if (voiceNameArg != 0) {
        voiceName = x3_vmStringGet(thread, x3_vmArgGet(thread, 3));
    }
    argCount = x3_VM_PLUGIN_CNT_GET(thread);
    if (argCount >= 5) {
        textFlagSwitch = x3_vmArgGet(thread, 5);
    } else {
        textFlagSwitch = 0;
    }
    argCount = x3_VM_PLUGIN_CNT_GET(thread);
    if (argCount >= 6) {
        holdFrames = x3_vmArgGet(thread, 6);
    } else {
        holdFrames = 0;
    }
    channel = x3_vmArgGet(thread, 1);
    faceKey = x3_vmArgGet(thread, 2);
    textSource = x3_vmStringGet(thread, x3_vmArgGet(thread, 4));
    if (x3_eventMessageStart(channel, faceKey, voiceName, textSource, textFlagSwitch, holdFrames) != 0) {
        *channelStarted = 1;
    }
    return 1;
}

void x3_eventPictureSet(const char *path);

/* Script native "EvtScr" (gTalkNativeTable[3] tag): fades in the full-screen event picture named by argument 1
 * (eventPictureSet). */
s32 x3_sbNativeEventPictureShow(SbThread *thread, s32 *unusedWait) {
    x3_eventPictureSet(x3_vmStringGet(thread, x3_vmArgGet(thread, 1)));
    return 1;
}

/* Script native "EvtEnd" (gTalkNativeTable[4]): ends an event conversation, sets *waitStatus while eventMessagesEnd
 * (which closes the event windows and the picture) returns 0. */
s32 x3_sbNativeEventEnd(SbThread *unusedThread, s32 *waitStatus) {
    if (x3_eventMessagesEnd() == 0) {
        *waitStatus = 1;
    }
    return 1;
}

static u8 sDebugValueEditorActive = 0;
static signed char sDebugValueDigit = 0;
static s16 sDebugValue = 0;

void x3_xglFontDebugPrintAt(s32 x, s32 y, const char *fmt, ...);

/* Script native "DebSlot" (gTalkNativeTable[4] tag): a debug value editor on pad 0. The up and down buttons move the
 * digit cursor, left and right add or subtract the digit step, and button 0x20 ends the editor with the value. */
s32 x3_sbNativeDebugValueEdit(SbThread *thread, s32 *runningFlag) {
    s16 digitStep;
    s32 i;

    digitStep = 1;
    if (!sDebugValueEditorActive) {
        if (x3_VM_PLUGIN_CNT_GET(thread) != 0) {
            sDebugValue = x3_vmArgGet(thread, 1);
        } else {
            sDebugValue = 0;
        }
        sDebugValueDigit = 0;
        sDebugValueEditorActive = 1;
    }
    if (x3_PadData[0].repeated & 0x8000) {
        if (++sDebugValueDigit >= 4) {
            sDebugValueDigit = 0;
        }
    }
    if (x3_PadData[0].repeated & 0x2000) {
        if (--sDebugValueDigit < 0) {
            sDebugValueDigit = 3;
        }
    }
    for (i = sDebugValueDigit; i != 0; i--) {
        digitStep *= 10;
    }
    if (x3_PadData[0].repeated & 0x1000) {
        sDebugValue += digitStep;
    }
    if (x3_PadData[0].repeated & 0x4000) {
        sDebugValue -= digitStep;
    }
    if (sDebugValue >= 10000) {
        sDebugValue = 0;
    }
    if (sDebugValue < 0) {
        sDebugValue = 9999;
    }
    x3_xglFontDebugPrintAt(230, 200, sDebugValueEditorFormat, sDebugValue);
    x3_xglFontDebugPrintAt(((3 - sDebugValueDigit) << 4) + 228, 178, sDebugCursorDownText);
    x3_xglFontDebugPrintAt(((3 - sDebugValueDigit) << 4) + 228, 214, sDebugCursorUpText);
    if (x3_PadData[0].pressed & 0x20) {
        sDebugValueEditorActive = 0;
        return sDebugValue;
    }
    *runningFlag = 1;
    return 1;
}

s32 x3_debugTextSelect(char *text);

/* Script native "Slot" (gTalkNativeTable[5]): runs the test text selector debugTextSelect on the text of argument 1,
 * sets *waitStatus and returns 0 when the selector reports -1, otherwise returns its result. */
s32 x3_sbNativeSlotSelect(SbThread *thread, s32 *waitStatus) {
    char *keyedEntry;
    s32 nativeResult;

    keyedEntry = x3_vmStringGet(thread, x3_vmArgGet(thread, 1));
    nativeResult = x3_debugTextSelect(keyedEntry);
    if (nativeResult == -1) {
        *waitStatus = 1;
        return 0;
    }
    return nativeResult;
}

/* The native tables of the two owners: script name, function, minimum argument count. A null name ends a table. The
 * natives of the original table sat two to a row. */
static SbNativeMethod sExtalkNativeTable[8] = {
    {"Msg", x3_sbNativeBalloonOpen, 0},
    {"Exit", x3_sbNativeStopOwnedEntries, 1},
    {"MsgWait", x3_sbNativeQueryOwnedEntry, 1},
    {"KeyWait", x3_sbNativeKeyWait, 1},
    {"NpclenGet", x3_sbNativeNpcDistance, 1},
    {"HearReserve", x3_sbNativeHearReserve, 1},
    {"ScaleReserve", x3_sbNativeScaleReserve, 1},
    {0, 0, 0},
};

static SbNativeMethod sTalkNativeTable[12] = {
    {"Msg", x3_sbNativeTalkWindowOpen, 0},
    {"Think", x3_sbNativeThoughtWindowOpen, 0},
    {"Sys", x3_sbNativeSystemWindowOpen, 0},
    {"Sel", x3_sbNativeSelectBoxOpen, 1},
    {"SelResult", x3_sbNativeSelectResult, 0},
    {"PosReserve", x3_vmArgSetFloatPair, 2},
    {"EvtMsg", x3_sbNativeEvtMsgPlay, 0},
    {"EvtScr", x3_sbNativeEventPictureShow, 1},
    {"EvtEnd", x3_sbNativeEventEnd, 0},
    {"DebSlot", x3_sbNativeDebugValueEdit, 0},
    {"Slot", x3_sbNativeSlotSelect, 1},
    {0, 0, 0},
};

/* Registers the two script native tables: the extalk table under the owner name "extalk" and the talk table under
 * "talk". */
void x3_messageNativesRegister(void) {
    x3_sbNativeOwnerAdd("extalk", sExtalkNativeTable);
    x3_sbNativeOwnerAdd("talk", sTalkNativeTable);
}

/* The settings of the next window: three enable bytes and four values, set by the reserve natives and cleared when a
 * window starts. */
typedef struct NextWindowSettings {
    u8 enabledA; /* hearing range of the next balloon */
    u8 enabledB; /* size of the next balloon */
    u8 enabledC; /* origin of the next window */
    u8 unk_03;
    f32 valueA;
    f32 valueB;
    f32 valueC;
    f32 valueD;
} NextWindowSettings;

static NextWindowSettings sNextWindow;

/* Clears the next-window settings. */
void x3_nextWindowClear(void) {
    memset(&sNextWindow, 0, sizeof(sNextWindow));
}

/* Clears the whole message block and the next-window settings. */
static void messageBlockClear(void) {
    memset(&gMessageBlock, 0, sizeof(gMessageBlock));
    x3_nextWindowClear();
}

/* Clears the balloon slots and the next-window settings. */
void x3_messageBlockReset(void) {
    messageBlockClear();
}

/* Shuts the message windows down: clears the message block and the next-window settings. */
void x3_messageBlockShutdown(void) {
    messageBlockClear();
}

void x3_messageModeToggle(void);
void x3_eventWindowsUpdate(void);
void x3_balloonNearestSelect(void);
void x3_messageWindowsUpdate(void);
void x3_messageFrameDimUpdate(void);

/* Per-frame update of the message system: mode toggle, event windows, nearest balloon, frame fade and balloons, in that
 * order. */
void x3_messageUpdateAll(void) {
    x3_messageModeToggle();
    x3_eventWindowsUpdate();
    x3_balloonNearestSelect();
    x3_messageFrameDimUpdate();
    x3_messageWindowsUpdate();
}

void x3_eventPictureFadeDraw(EventPictureFade *fade);

/* Draws the event picture fade. */
void x3_eventPictureDraw(void) {
    x3_eventPictureFadeDraw(&gMessageBlock.pictureFade);
}

s32 x3_gameStateIsPlace(void);
u8 x3_messageModeGet(void);
void x3_xglFontPrint(s32 x, s32 y, u32 colour, const char *text);
void x3_xglFontPrintDirect(const char *text);

/* Draws the face pictures of the two event windows while their window is enabled, and, in game state phase 3 while the
 * mode label timer runs, the message mode label (text 25 + mode at (375, 405)). */
void x3_messageModeLabelDraw(void) {
    if (gMessageBlock.eventWindow[0].statusBits & 1) {
        x3_facePictureDraw(&gMessageBlock.face[0]);
    }
    if (gMessageBlock.eventWindow[1].statusBits & 1) {
        x3_facePictureDraw(&gMessageBlock.face[1]);
    }
    if ((!x3_StepDrawRun || x3_xglRenderFontAgain) && x3_gameStateIsPlace()) {
        if (gMessageBlock.modeFadeTimer != 0) {
            int savedAnchor = x3_frame_anchor();

            sMessageModeLabel[12] = (char)(gMessageBlock.modeFadeTimer & 0xFF);
            x3_frame_anchor_set(ZR_ANCHOR_RIGHT);
            x3_xglFontPrint(375, 405, 0x00FFFFFF, sMessageModeLabel);
            x3_xglFontPrintDirect(x3_messageTextGet(x3_messageModeGet() + 25));
            x3_frame_anchor_set(savedAnchor);
        }
    }
}

s32 x3_balloonSlotFindFree(void);
void x3_npcBalloonStart(TalkBalloon *slot, s32 speaker);
void x3_npcBalloonSetHearRange(TalkBalloon *slot, f32 level);
void x3_npcBalloonSetScale(TalkBalloon *slot, f32 alpha);

/* Starts a balloon: takes the first free slot (balloonSlotFindFree), starts its effect, sets the level and alpha from
 * the aux block when enabled, applies the blend mode and clears the aux block. */
void x3_balloonStart(s32 speaker, char *text, s32 slotParamValue, s32 blendMode) {
    s32 freeSlotIndex;
    TalkBalloon *slot;

    freeSlotIndex = x3_balloonSlotFindFree();
    if (freeSlotIndex == -1) {
        return;
    }
    slot = &gMessageBlock.slots[freeSlotIndex];
    x3_npcBalloonStart(slot, speaker);
    x3_textStepInitDefaults(&slot->step);
    slot->step.textFlags |= 5;
    x3_stepStateSetAuxValue(&slot->step, speaker);
    gMessageBlock.slotParam[freeSlotIndex] = slotParamValue;
    if (sNextWindow.enabledA != 0) {
        x3_npcBalloonSetHearRange(slot, sNextWindow.valueA);
    }
    x3_stepStateSetup(&slot->step, text, 0);
    if (sNextWindow.enabledB != 0) {
        x3_npcBalloonSetScale(slot, sNextWindow.valueB);
    }
    x3_blendStateSetModeFlag(&slot->step, blendMode);
    memset(&sNextWindow, 0, sizeof(sNextWindow));
}

/* Closes the balloons of owner. A slot with the closing flag 4 in its text flags is closed only when its open timer is
 * 1.0 or more. */
void x3_balloonsCloseForOwner(s32 owner, s32 blendResetMode) {
    s32 slotTagFlags;
    s32 slotIndex;
    TalkBalloon *slot;

    for (slotIndex = 0; slotIndex < TALK_BALLOON_COUNT; slotIndex++) {
        slot = &gMessageBlock.slots[slotIndex];
        if (slot->active != 0) {
            slotTagFlags = slot->step.statusBits;
            if ((slotTagFlags & 1) && (owner == slot->speaker)) {
                if (!(slotTagFlags & 4) || !(slot->step.openTimer < 1.0f)) {
                    x3_textStepBeginClose(&slot->step, blendResetMode);
                }
            }
        }
    }
}

/* Owner lookup: returns 1 when a tagged slot of ownerId is active without flag 4, -1 when only flagged ones match, and
 * 0 when none does. */
s32 x3_balloonOwnerState(s32 ownerId) {
    s32 ownerState;
    s32 slotIndex;

    ownerState = 0;
    for (slotIndex = 0; slotIndex < TALK_BALLOON_COUNT; slotIndex++) {
        if (gMessageBlock.slots[slotIndex].active != 0) {
            if (gMessageBlock.slots[slotIndex].step.statusBits & 1) {
                if (ownerId == gMessageBlock.slots[slotIndex].speaker) {
                    if (!(gMessageBlock.slots[slotIndex].step.statusBits & 4)) {
                        return 1;
                    }
                    ownerState = -1;
                }
            }
        }
    }
    return ownerState;
}

s32 x3_talkPartnerTakeByName(s32 *ownerKey, const char *ownerArg);
void x3_seVoiceStartDefault(unsigned int voice);
void x3_Vibration_Set_Strong(u8 startValue, u8 endValue, s32 framesTotal);

/* Releases the tagged slots of the owner key found for ownerArg (talkPartnerTakeByName), unless game loop flag 0x8 or
 * the model flag 0x2 blocks it, then it plays SE 0x17 with a strong vibration. Returns 0 when blocked, else 1. */
s32 x3_talkPartnerAcceptByName(const char *ownerArg) {
    RgDispModel *model;
    s32 ownerKey;
    s32 slotIndex;
    s32 releaseResult;
    TalkBalloon *slot;

    model = x3_RgDispModelFindByKey(0);
    releaseResult = 0;
    if (x3_gGameLoopRuntimeStorage.loopFlags & 8) {
        return releaseResult;
    }
    if (model != 0 && (model->modelFlags & 2)) {
        return releaseResult;
    }
    releaseResult = x3_talkPartnerTakeByName(&ownerKey, ownerArg);
    if (releaseResult == 0) {
        return 0;
    }
    for (slotIndex = 0; slotIndex < TALK_BALLOON_COUNT; slotIndex++) {
        slot = &gMessageBlock.slots[slotIndex];
        if (slot->active != 0) {
            if ((slot->step.statusBits & 1) && ownerKey == slot->speaker && !(slot->step.statusBits & 4)) {
                x3_textStepBeginClose(&slot->step, 2);
            }
        }
    }
    x3_seVoiceStartDefault(0x17U);
    x3_Vibration_Set_Strong(0x90, 0, 8);
    return 1;
}

s32 x3_messageWindowStart(char *path, s32 blendMode, s32 playParam);

/* Opens the talk window (playFlag 0) on the text path: stores the channel, then starts the window with blend mode 0x10
 * when playMode is set, else 0. Returns nonzero while the window is open. */
s32 x3_talkWindowStart(char *path, s32 playMode, s32 channel, s32 playParam) {
    gMessageBlock.playFlag = 0;
    gMessageBlock.playChannel = channel;
    return x3_messageWindowStart(path, (playMode == 0) ? 0 : 0x10, playParam);
}

void x3_messageWindowTextSetup(TextStep *textStep, char *textSource, s32 textMode);

/* Opens a message window in the talk window: its text step is set up unless bit 0 of stateFlags is set, the colour words
 * change when playParam is set, and the 0x800 exit clears the bit again. */
s32 x3_messageWindowStart(char *path, s32 blendMode, s32 playParam) {
    TextStep *textStep;

    if (!(gMessageBlock.stateFlags & 1)) {
        textStep = &gMessageBlock.talkWindow;
        if (!(textStep->statusBits & 1)) {
            x3_messageWindowTextSetup(textStep, path, blendMode);
            x3_blendStateSetModeFlag(textStep, 0);
        } else {
            x3_stepStateResetToPending(textStep);
            x3_messageWindowTextSetup(textStep, path, blendMode);
            x3_textStepStartPageChange(textStep, 0);
        }
        if (playParam != 0) {
            x3_textStepSetColourText(textStep, 0x6E2F2F2F);
            x3_textStepSetColourBox(textStep, 0x78744D4F);
        }
        gMessageBlock.stateFlags |= 1;
    }
    if (!(gMessageBlock.talkWindow.statusBits & 0x800)) {
        return 1;
    }
    gMessageBlock.stateFlags &= 0xFE;
    return 0;
}

void x3_messageWindowOriginCentre(f32 *originOut, f32 *originIn);

/* Sets up one text step for the message text textSource: text flags 0x108 | textMode, the step setup, the origin from
 * the aux block (or from messageWindowOriginCentre when the layout mode is set), then the aux block is cleared. */
void x3_messageWindowTextSetup(TextStep *textStep, char *textSource, s32 textMode) {
    f32 offset[2];
    f32 origin[2];

    x3_textStepInitDefaults(textStep);
    textMode |= 0x108;
    textStep->textFlags |= textMode;
    x3_stepStateSetup(textStep, textSource, 0);
    x3_stepStateFetchOffset(&offset[0], &offset[1], textStep);
    if (sNextWindow.enabledC != 0) {
        x3_stepStateSetOrigin(textStep, sNextWindow.valueC, sNextWindow.valueD);
    } else if (gMessageBlock.playFlag != 0) {
        x3_messageWindowOriginCentre(origin, offset);
        x3_stepStateSetOrigin(textStep, origin[0], origin[1]);
    }
    memset(&sNextWindow, 0, sizeof(sNextWindow));
}

/* Shows the notice text textSource (item or money notice) in the fixed notice window at origin (20, 20) for 90
 * frames. */
void x3_noticeWindowShow(char *textSource) {
    TextStep *textStep;

    textStep = &gMessageBlock.noticeWindow;
    x3_textStepInitDefaults(textStep);
    textStep->textFlags |= 0x84;
    x3_stepStateSetup(textStep, textSource, 0);
    x3_stepStateSetOrigin(textStep, 20.0f, 20.0f);
    x3_textStepSetHoldFrames(textStep, 90);
    x3_blendStateSetModeFlag(textStep, 0);
}

/* Stores the HearReserve value as aux level A and enables it, balloonStart applies it as the slot level. */
void x3_nextWindowHearSet(f32 auxLevel) {
    sNextWindow.enabledA = 1;
    sNextWindow.valueA = auxLevel;
}

/* Stores the ScaleReserve value as aux alpha B and enables it, balloonStart applies it as the slot alpha. */
void x3_nextWindowScaleSet(f32 auxAlpha) {
    sNextWindow.enabledB = 1;
    sNextWindow.valueB = auxAlpha;
}

/* Stores the pair as aux origin X and Y and enables C, messageWindowTextSetup uses it as the step origin. */
void x3_nextWindowPositionSet(f32 auxOriginX, f32 auxOriginY) {
    sNextWindow.enabledC = 1;
    sNextWindow.valueC = auxOriginX;
    sNextWindow.valueD = auxOriginY;
}

/* Shows the text path as a thought window with playFlag 1 (channel 1), mode 64, or 80 when playMode is set. */
s32 x3_thoughtWindowStart(char *path, s32 playMode) {
    s32 mode;

    mode = 64;
    if (playMode != 0) {
        mode = 80;
    }
    gMessageBlock.playFlag = 1;
    gMessageBlock.playChannel = 1;
    return x3_messageWindowStart(path, mode, 0);
}

/* Shows the text path as a system window with playFlag 2 (channel 1), mode 128, or 144 when playMode is set. */
s32 x3_systemWindowStart(char *path, s32 playMode) {
    s32 mode;

    mode = 128;
    if (playMode != 0) {
        mode = 144;
    }
    gMessageBlock.playFlag = 2;
    gMessageBlock.playChannel = 1;
    return x3_messageWindowStart(path, mode, 0);
}

/* The text of the notice windows. The original buffer held 264 bytes and sprintf could run past it. */
static char sNoticeTextBuffer[264];

/* Builds the item notice text from the label, the message texts (ids 20 to 22) and the item name, then shows it in the
 * notice window (noticeWindowShow). For an amount of 2 and up the staged template is copied while its %D (amount) and
 * %S (coloured item name) escapes are expanded. */
void x3_itemNoticeBuild(const char *label, const char *itemName, u8 amount) {
    char staged[256];
    char *stagedRead;
    char *pathWrite;
    char *pathEnd;
    char currentChar;
    const char *firstText;
    const char *secondText;

    if (amount < 2) {
        firstText = x3_messageTextGet(20);
        secondText = x3_messageTextGet(21);
        snprintf(sNoticeTextBuffer, sizeof(sNoticeTextBuffer), sNoticeFormatFull, sNoticeColorHeader, label, firstText,
                 sNoticeColorBody, itemName, secondText);
    } else {
        secondText = x3_messageTextGet(22);
        snprintf(staged, sizeof(staged), sNoticeFormatShort, sNoticeColorHeader, label, secondText);
        stagedRead = staged;
        pathWrite = sNoticeTextBuffer;
        pathEnd = sNoticeTextBuffer + sizeof(sNoticeTextBuffer) - 1;
        currentChar = *stagedRead;
        while (currentChar != 0 && pathWrite < pathEnd) {
            if (*stagedRead == '%') {
                switch (stagedRead[1] & 0x5f) {
                case 'D': snprintf(pathWrite, pathEnd - pathWrite + 1, sNoticeAmountFormat, amount); break;
                case 'S':
                    snprintf(pathWrite, pathEnd - pathWrite + 1, sNoticeItemNameFormat, sNoticeColorBody, itemName);
                    break;
                }
                while (*pathWrite != 0) {
                    pathWrite++;
                }
                stagedRead += 2;
            } else {
                *pathWrite = *stagedRead;
                pathWrite++;
                stagedRead++;
            }
            currentChar = *stagedRead;
        }
        *pathWrite = 0;
    }
    x3_noticeWindowShow(sNoticeTextBuffer);
}

/* Builds the money notice text from the label, the message texts 0x17 and 0x18 and the amount (with the G sign), and
 * shows it in the notice window (noticeWindowShow). */
void x3_moneyNoticeBuild(const char *label, s32 amount) {
    const char *firstText;
    const char *secondText;

    firstText = x3_messageTextGet(0x17);
    secondText = x3_messageTextGet(0x18);
    snprintf(sNoticeTextBuffer, sizeof(sNoticeTextBuffer), sMoneyNoticeFormat, sNoticeColorHeader, label, firstText,
             sNoticeColorBody, amount, secondText);
    x3_noticeWindowShow(sNoticeTextBuffer);
}

void x3_selectBoxSetup(struct SelectBox *box, char *keyedEntry);
void x3_objectPositionSetLocal(struct ObjectPosition *position, f32 originX, f32 originY);
void x3_textStepBeginOpening(TextStep *textStep);

_Static_assert(offsetof(struct SelectBox, originX) == offsetof(struct ObjectPosition, originX), "SelectBox origin");
_Static_assert(offsetof(struct SelectBox, posX) == offsetof(struct ObjectPosition, localX), "SelectBox position");

/* Opens the selection box with the choice text keyedEntry: its X comes from originX through dpmul and dpsub, and its Y
 * is 224, reduced by the span of the range fields when the talk window before it is enabled. */
void x3_selectBoxOpen(char *keyedEntry) {
    f32 originX;
    struct SelectBox *box;
    f32 rangeSpan;

    box = &gMessageBlock.selectBox;
    x3_selectBoxSetup(box, keyedEntry);
    originX = box->originX;
    x3_objectPositionSetLocal((struct ObjectPosition *)box, dptofp(dpsub(256.0, dpmul(fptodp(originX), 0.5))), 224.0f);
    if (gMessageBlock.talkWindow.statusBits & 1) {
        rangeSpan = (box->posW - gMessageBlock.talkWindow.rectTop) + 20.0f;
        if (0.0f < rangeSpan) {
            x3_objectPositionSetLocal((struct ObjectPosition *)box,
                                      dptofp(dpsub(256.0, dpmul(fptodp(originX), 0.5))), 224.0f - rangeSpan);
        }
    }
    x3_textStepBeginOpening((TextStep *)box);
}


/* Reads the choice of the selection box: when both the box and the talk window are closed it returns the chosen row
 * plus one, otherwise it returns 0. When CIRCLE (0x20) is pressed and the cursor bar has settled, it closes the talk
 * window, plays sound effect 2 and starts the fade out of the box. */
s32 x3_selectBoxChoicePoll(void) {
    struct SelectBox *box;
    TextStep *talkWindow;
    f32 diff;

    box = &gMessageBlock.selectBox;
    talkWindow = &gMessageBlock.talkWindow;
    if (((box->boxFlags & 1) == 0) && ((talkWindow->statusBits & 1) == 0)) {
        return box->cursorRow + 1;
    }
    if (box->boxFlags & 2) {
        return 0;
    }
    if ((x3_PadData[0].pressed & 0x20) == 0) {
        return 0;
    }
    diff = __builtin_fabsf(box->scrollTarget - box->scroll);
    if (1.0f < diff) {
        return 0;
    }
    if ((talkWindow->statusBits & 5) == 1) {
        x3_textStepBeginClose(talkWindow, 0);
    }
    if ((box->boxFlags & 4) == 0) {
        x3_seVoiceStartDefault(2);
        /* The original called textStepBeginClosing on the box: both records start alike. */
        box->fadeLevel = 1.0f;
        box->boxFlags |= 4;
    }
    return 0;
}

void x3_stepStateResetToPending(TextStep *textStep);
void x3_faceEntrySetType(EventFace *face, s8 type);
void x3_faceEntryResetScale(EventFace *face);
void x3_faceEntrySetEnabled(EventFace *face, s32 enabled);
void x3_faceCacheTick(void);
void x3_soundSlotStop(s32 soundSlotNumber);
void x3_soundSlotSetPause(s32 soundSlotNumber, s32 level);
s32 x3_soundSlotStatus(s32 soundSlotNumber);
void x3_soundSlotStartNumbered(s32 soundSlotNumber, const char *voiceName);
void **x3_faceCacheGet(s32 faceKey);
void x3_eventWindowOriginGet(f32 *origin, s32 originIndex);
void x3_eventVoicePathBuild(char *pathBuffer, const char *pathSuffix);
void x3_faceCacheRelease(void **slotKey);

static char sEventVoicePath[32];

/* Event message start (channel 0 to 3): the event window is channel >> 1, its voice bit starts the voice (voiceName is
 * the voice name) when free, and the other window is dimmed when it is busy. Returns 0 for a bad channel or when the
 * window has flag 0x800, else 1. */
s32 x3_eventMessageStart(s32 channel, s32 faceKey, char *voiceName, char *textSource, s32 textFlagSwitch,
                         s32 holdFrames) {
    s32 soundMask;
    TextStep *layer;
    TextStep *otherLayer;
    EventFace *layerEntry;
    EventFace *otherLayerEntry;
    f32 origin[2];
    s32 layerIndex;
    s32 wasEnabled;
    void **blendLevel;
    s32 textMode;

    /* B49: a channel outside 0 to 3 indexed the window table before the range test */
    if ((unsigned int)channel >= 4) {
        return 0;
    }
    layerIndex = channel >> 1;
    layer = &gMessageBlock.eventWindow[layerIndex];
    layerEntry = &gMessageBlock.face[layerIndex];
    soundMask = (layerIndex != 0) ? 2 : 4;
    if (!(gMessageBlock.stateFlags & soundMask)) {
        wasEnabled = layer->statusBits & 1;
        otherLayer = (layerIndex == 0) ? &gMessageBlock.eventWindow[1] : &gMessageBlock.eventWindow[0];
        otherLayerEntry = (layerIndex == 0) ? &gMessageBlock.face[1] : &gMessageBlock.face[0];
        blendLevel = 0;
        textMode = 16;
        if (textFlagSwitch == 0) {
            textMode = 0;
        }
        if (faceKey > 0) {
            blendLevel = x3_faceCacheGet(faceKey);
        }
        if (wasEnabled) {
            x3_stepStateResetToPending(layer);
        }
        x3_messageWindowTextSetup(layer, textSource, textMode);
        if (holdFrames != 0) {
            x3_textStepSetHoldFrames(layer, holdFrames);
        }
        x3_eventWindowOriginGet(origin, channel);
        x3_stepStateSetOrigin(layer, origin[0], origin[1]);
        x3_facePictureSet(layerEntry, channel, blendLevel);
        x3_faceCacheTick();
        x3_faceCacheRelease(gMessageBlock.face[0].textureRefA);
        x3_faceCacheRelease(gMessageBlock.face[0].textureRefB);
        x3_faceCacheRelease(gMessageBlock.face[1].textureRefA);
        x3_faceCacheRelease(gMessageBlock.face[1].textureRefB);
        if (!wasEnabled) {
            x3_blendStateSetModeFlag(layer, 0);
            x3_faceEntrySetEnabled(layerEntry, 1);
        } else {
            x3_textStepStartPageChange(layer, 0);
            if (layerEntry->textureRefA != layerEntry->textureRefB) {
                x3_faceEntryResetScale(layerEntry);
            }
        }
        x3_textStepSetColourText(layer, 0x735F5A5A);
        x3_textStepSetColourBox(layer, 0x73463232);
        layer->textFlags &= ~0x800;
        x3_faceEntrySetType(layerEntry, 0);
        if (otherLayer->statusBits & 1) {
            if (!(otherLayer->statusBits & 0x12)) {
                x3_textStepSetColourText(otherLayer, 0x73231E1E);
                x3_textStepSetColourBox(otherLayer, 0x73463232);
                otherLayer->textFlags |= 0x800;
                x3_faceEntrySetType(otherLayerEntry, 1);
            } else {
                x3_xglCdWaitQueueDrain(2, 0, 0);
            }
        }
        gMessageBlock.soundState = 0;
        gMessageBlock.stateFlags |= soundMask;
        x3_soundSlotStop(1);
        x3_soundSlotSetVolume(1, 127, 0);
    }
    if (voiceName != 0 && (faceKey == 0 || (layerEntry->textureRefA != 0 && *layerEntry->textureRefA != 0))) {
        if (gMessageBlock.soundState == 0) {
            x3_eventVoicePathBuild(sEventVoicePath, voiceName);
            x3_soundSlotSetPause(1, 0);
            x3_soundSlotStartNumbered(1, sEventVoicePath);
            gMessageBlock.soundState = 1;
        }
        if (gMessageBlock.soundState == 1) {
            if (!(layer->statusBits & 2)) {
                if (x3_soundSlotStatus(1) == 0) {
                    x3_soundSlotSetPause(1, 1);
                    gMessageBlock.soundState = 2;
                }
            }
        }
    }
    if (x3_messageModeGet() != 0) {
        if (voiceName == 0) {
            layer->textFlags |= 4;
        } else if (gMessageBlock.soundState != 0) {
            /* PORT: also advance on stream ERROR (6), STOP (0), or unopened slot (< 0) so a
             * failed ADX open/decode cannot stall field voiced cutscene auto-advance forever. */
            s32 voiceStatus = x3_soundSlotStatus(1);
            if (voiceStatus == 5 || voiceStatus == 6 || voiceStatus <= 0) {
                layer->textFlags |= 4;
            }
        }
    }
    if ((layer->statusBits & 4) && layerEntry->shown != 0) {
        x3_faceEntrySetEnabled(layerEntry, 0);
    }
    if (!(layer->statusBits & 0x800)) {
        return 1;
    }
    gMessageBlock.stateFlags &= ~soundMask;
    layer->textFlags &= ~0x100;
    if (voiceName != 0) {
        x3_soundSlotSetVolume(1, 0, 16);
    }
    return 0;
}

/* The picture file of the event picture is read into this buffer (the original read it to 0x9FF800). */
#define EVENT_PICTURE_BUFFER_SIZE 0x200000
static u8 sEventPictureBuffer[EVENT_PICTURE_BUFFER_SIZE];
/* The cell that holds the loaded picture, 0 until its file has arrived. */
static void *sEventPictureTextureSet;

s32 x3_eventPictureReset_unused(void);
void **x3_eventPictureRequest(const char *path);
void x3_eventPictureFadeEnable(EventPictureFade *pictureFade, void **cell);

/* Shows the event picture file path: requests the file (eventPictureRequest) and enables the picture fade for it, no
 * path disables the fade. */
void x3_eventPictureSet(const char *path) {
    void **cell;

    if (path != 0) {
        cell = x3_eventPictureRequest(path);
        x3_eventPictureFadeEnable(&gMessageBlock.pictureFade, cell);
        return;
    }
    x3_eventPictureFadeEnable(&gMessageBlock.pictureFade, 0);
}

void x3_faceCacheClear(void);
void x3_eventPictureReset(void);

/* Closes the event windows: closes both when they are open and not closing, disables their faces and the picture, and
 * returns 1 when both are gone. Returns 0 while a window is still open. */
s32 x3_eventMessagesEnd(void) {
    s32 index;

    for (index = 0; index < 2; index++) {
        if ((gMessageBlock.eventWindow[index].statusBits & 5) == 1) {
            x3_textStepBeginClose(&gMessageBlock.eventWindow[index], 0);
            if (gMessageBlock.face[index].shown != 0) {
                x3_faceEntrySetEnabled(&gMessageBlock.face[index], 0);
            }
        }
    }
    x3_eventPictureFadeEnable(&gMessageBlock.pictureFade, 0);
    if (gMessageBlock.eventWindow[0].statusBits & 1) {
        return 0;
    }
    if (gMessageBlock.eventWindow[1].statusBits & 1) {
        return 0;
    }
    x3_faceCacheClear();
    x3_eventPictureReset();
    return 1;
}

/* The text of the debug text selector: a header, the list text and a line with the same text (the cursor line). The
 * buffer is the one object the original split into a list buffer and a draw buffer 11 bytes after its start. */
#define DEBUG_TEXT_HEADER 11
static char sDebugTextBuffer[256];
/* Start of the chosen entry in the buffer. */
static char *sDebugTextStart;
/* Cursor of the debug text selector inside the buffer. */
static char *sDebugTextCursor;

static const char sDebugTextListFormat[] = "$prop0;<s0>%s                       \\n$prop0;%s";
static const char sDebugCursorMarkerText[] = "$colc0c020;\xa2\xa6$colc0c0c0;";


/* Debug text selector over the ';'-separated list written into the buffer (format sDebugTextListFormat, from text):
 * the pad moves between entries (up and down) and changes the digit under the cursor (left and right). It draws the
 * list as the debug text step and returns -1 while it runs, when the step is done it returns atoi of the
 * chosen entry start. */
s32 x3_debugTextSelect(char *text) {
    f32 offsetX;
    f32 offsetY;
    s32 result;
    TextStep *textState;

    if (!(gMessageBlock.stateFlags & 8)) {
        snprintf(sDebugTextBuffer, sizeof(sDebugTextBuffer), sDebugTextListFormat, text, text);
        sDebugTextStart = strrchr(sDebugTextBuffer, ';') + 1;
        sDebugTextCursor = strchr(sDebugTextBuffer, 0) - 1;
    }
    textState = &gMessageBlock.debugSelector;
    if ((textState->statusBits & 6) == 0) {
        if (x3_PadData[0].pressed & 0x2000) {
            sDebugTextCursor += 1;
            if (*sDebugTextCursor == 0) {
                sDebugTextCursor = strrchr(sDebugTextBuffer, ';') + 1;
            }
        }
        if (x3_PadData[0].pressed & 0x8000) {
            sDebugTextCursor -= 1;
            if (*sDebugTextCursor == ';') {
                sDebugTextCursor = strchr(sDebugTextBuffer, 0) - 1;
            }
        }
        if (x3_PadData[0].pressed & 0x1000) {
            *sDebugTextCursor += 1;
            if (*sDebugTextCursor >= 58) {
                *sDebugTextCursor = '0';
            }
        }
        if (x3_PadData[0].pressed & 0x4000) {
            *sDebugTextCursor -= 1;
            if (*sDebugTextCursor < 48) {
                *sDebugTextCursor = '9';
            }
        }
    }
    result = strlen(text);
    /* The blank first line and the marker lie inside the buffer. */
    if (DEBUG_TEXT_HEADER + result + 23 > (s32)sizeof(sDebugTextBuffer) ||
        (sDebugTextCursor - sDebugTextStart) + 24 + DEBUG_TEXT_HEADER > (s32)sizeof(sDebugTextBuffer)) {
        return -1;
    }
    memset(sDebugTextBuffer + DEBUG_TEXT_HEADER, 32, result + 23);
    memcpy(sDebugTextBuffer + DEBUG_TEXT_HEADER + (sDebugTextCursor - sDebugTextStart), sDebugCursorMarkerText, 24);
    if (!(gMessageBlock.stateFlags & 8)) {
        x3_textStepInitDefaults(textState);
        textState->textFlags |= 0x88;
        x3_stepStateSetup(textState, sDebugTextBuffer, 0);
        x3_stepStateFetchOffset(&offsetX, &offsetY, textState);
        x3_stepStateSetOrigin(textState, 256.0f - offsetX * 0.5f, 224.0f - offsetY * 0.5f);
        x3_blendStateSetModeFlag(textState, 0);
        gMessageBlock.stateFlags |= 8;
    }
    if (!(textState->statusBits & 1)) {
        gMessageBlock.stateFlags &= 0xF7;
        return sDebugTextStart != 0 ? atoi(sDebugTextStart) : 0;
    }
    if (textState->statusBits & 2) {
        return -1;
    }
    if (!(x3_PadData[0].pressed & 0x20)) {
        return -1;
    }
    if ((gMessageBlock.talkWindow.statusBits & 5) == 1) {
        x3_textStepBeginClose(&gMessageBlock.talkWindow, 0);
    }
    if (!(textState->statusBits & 4)) {
        x3_textStepBeginClose(textState, 0);
    }
    return -1;
}

void x3_messageModeSet(s32 newMode);

/* Message mode toggle during game state phase 3: pad button 0x100 flips the message mode and arms the fade timer at
 * 255, which counts down by 7 per frame. */
void x3_messageModeToggle(void) {
    if (x3_gameStateIsPlace()) {
        if (x3_PadData[0].pressed & 0x100) {
            if (x3_messageModeGet()) {
                x3_messageModeSet(0);
            } else {
                x3_messageModeSet(1);
            }
            gMessageBlock.modeFadeTimer = 255;
        }
        if (gMessageBlock.modeFadeTimer != 0) {
            gMessageBlock.modeFadeTimer -= 7;
            if (gMessageBlock.modeFadeTimer < 0) {
                gMessageBlock.modeFadeTimer = 0;
            }
        }
    }
}

void x3_eventPictureFadeStep(EventPictureFade *fade);

/* Per-frame update of the overlay layers and their fade, unless game loop flag 0x4000 is set. */
void x3_eventWindowsUpdate(void) {
    if (!(x3_gGameLoopRuntimeStorage.loopFlags & LOOP_FLAG_START_MENU_OPEN)) {
        if (gMessageBlock.eventWindow[0].statusBits & 1) {
            x3_facePictureStep(&gMessageBlock.face[0]);
        }
        if (gMessageBlock.eventWindow[1].statusBits & 1) {
            x3_facePictureStep(&gMessageBlock.face[1]);
        }
        x3_eventPictureFadeStep(&gMessageBlock.pictureFade);
    }
}

s32 x3_balloonLoopFlagTest(void);

/* Chooses the balloon slot nearest to actor 0 among the active slots that do not have flag 4, marks it with render flag
 * 0x10 and 0x8 (and 0x4 cleared when within 2.5 units), and sets the render flags of every active slot. */
void x3_balloonNearestSelect(void) {
    TalkBalloon *slot;
    XenoActor *playerActor;
    XenoActor *modelActor;
    s32 loopFlag800;
    s32 renderFlags;
    s32 i;
    s32 bestIndex;
    f32 bestDistance;
    f32 distance;

    bestIndex = 0;
    playerActor = x3_rgDispModelGetActorId(0);
    loopFlag800 = x3_balloonLoopFlagTest();
    bestDistance = 9999.0f;
    for (i = 0; i < TALK_BALLOON_COUNT; i++) {
        slot = &gMessageBlock.slots[i];
        if (slot->active == 0) {
            continue;
        }
        renderFlags = slot->step.textFlags & ~0x10;
        slot->step.textFlags = renderFlags;
        if (loopFlag800 == 0) {
            slot->step.textFlags = (renderFlags | 4) & ~8;
        } else {
            slot->step.textFlags = (renderFlags & ~4) | 8;
            if (gMessageBlock.slotParam[i] != 0) {
                slot->step.textFlags = (renderFlags & ~4) | 0x18;
            }
        }
        modelActor = x3_rgDispModelGetActorId(slot->step.auxValue);
        /* B20: the distance read the position of a speaker or of actor 0 that does not exist */
        if (playerActor == 0 || modelActor == 0) {
            X3_ORIGINAL_DEFECT(B20, "balloonNearestSelect: actor missing");
            continue;
        }
        distance = x3_xglPointLength(&playerActor->position, &modelActor->position);
        if (bestDistance < distance) {
            continue;
        }
        if (slot->step.statusBits & 4) {
            continue;
        }
        bestDistance = distance;
        bestIndex = i;
    }
    if (bestDistance != 9999.0f) {
        slot = &gMessageBlock.slots[bestIndex];
        if (gMessageBlock.slotParam[bestIndex] != 0) {
            slot->step.textFlags |= 0x10;
        }
        slot->step.textFlags |= 8;
        if (bestDistance < 2.5f) {
            slot->step.textFlags &= ~4;
        }
    }
}

void x3_npcBalloonUpdate(TalkBalloon *slot);
void x3_npcBalloonRelease(TalkBalloon *slot);
void x3_selectBoxUpdate(struct SelectBox *box);

/* Per-frame update of the active balloon slots (released when status bit 1 is clear) and of the enabled windows of the
 * message block. */
void x3_messageWindowsUpdate(void) {
    s32 slotIndex;
    TalkBalloon *slot;

    for (slotIndex = 0; slotIndex < TALK_BALLOON_COUNT; slotIndex++) {
        slot = &gMessageBlock.slots[slotIndex];
        if (slot->active != 0) {
            x3_npcBalloonUpdate(slot);
            if (!(slot->step.statusBits & 1)) {
                x3_npcBalloonRelease(slot);
            }
        }
    }
    if (gMessageBlock.talkWindow.statusBits & 1) {
        x3_textStepUpdateFrame(&gMessageBlock.talkWindow);
    }
    if (gMessageBlock.selectBox.boxFlags & 1) {
        x3_selectBoxUpdate(&gMessageBlock.selectBox);
    }
    if (gMessageBlock.debugSelector.statusBits & 1) {
        x3_textStepUpdateFrame(&gMessageBlock.debugSelector);
    }
    if (gMessageBlock.eventWindow[0].statusBits & 1) {
        x3_textStepUpdateFrame(&gMessageBlock.eventWindow[0]);
    }
    if (gMessageBlock.eventWindow[1].statusBits & 1) {
        x3_textStepUpdateFrame(&gMessageBlock.eventWindow[1]);
    }
    if (gMessageBlock.noticeWindow.statusBits & 1) {
        x3_textStepUpdateFrame(&gMessageBlock.noticeWindow);
    }
}

/* Frame fade: fadeStep moves one step per frame up to 10 while the play channel is 0 and the talk window is active,
 * else down to 0, the frame alpha is fadeStep / 10 when it is not zero. */
void x3_messageFrameDimUpdate(void) {
    f32 frameAlpha;
    s32 fadeIn;

    if (gMessageBlock.playChannel == 0 && (gMessageBlock.talkWindow.statusBits & 1)) {
        fadeIn = 1;
    } else {
        fadeIn = 0;
    }
    if (fadeIn != 0) {
        if (gMessageBlock.fadeStep < 10) {
            gMessageBlock.fadeStep++;
        }
    } else {
        if (gMessageBlock.fadeStep > 0) {
            gMessageBlock.fadeStep--;
        }
    }
    frameAlpha = gMessageBlock.fadeStep / 10.0f;
    if (frameAlpha != 0.0f) {
        x3_messageFrameDimSet(frameAlpha);
    }
}

/* Returns the index of the first free balloon slot (active == 0), or -1 when all 24 are in use. */
s32 x3_balloonSlotFindFree(void) {
    s32 index;

    for (index = 0; index < TALK_BALLOON_COUNT; index++) {
        if (gMessageBlock.slots[index].active == 0) {
            return index;
        }
    }
    return -1;
}

/* Returns 1 when game loop runtime flag 0x800 is set, else 0. */
s32 x3_balloonLoopFlagTest(void) {
    if ((x3_gGameLoopRuntimeStorage.loopFlags & 0x800) != 0) {
        return 1;
    }
    return 0;
}

/* Returns 1 while the scene of the committed place is a field place (kind 3). */
s32 x3_gameStateIsPlace(void) {
    return x3_stateBlockGet()->committedRecord.sceneKind == 3;
}

/* Maps the source origin to the screen origin for the layout mode in gMessageBlock.playFlag: mode 1 (thought window)
 * maps X only and sets Y to 50, mode 2 (system window) maps both axes. */
void x3_messageWindowOriginCentre(f32 *originOut, f32 *originIn) {
    switch (gMessageBlock.playFlag) {
    case 1:
        originOut[0] = dptofp(dpsub(256.0, dpmul(fptodp(originIn[0]), 0.5)));
        originOut[1] = 50.0f;
        break;
    case 2:
        originOut[0] = dptofp(dpsub(256.0, dpmul(fptodp(originIn[0]), 0.5)));
        originOut[1] = dptofp(dpsub(224.0, dpmul(fptodp(originIn[1]), 0.5)));
        break;
    }
}

/* The origins of the four channels of the event windows: channel 0 at (180, 32), 1 at (20, 32), 2 at (180, 345) and
 * 3 at (20, 345). */
static const f32 sEventWindowOrigins[4][2] = {{180.0f, 32.0f}, {20.0f, 32.0f}, {180.0f, 345.0f}, {20.0f, 345.0f}};

/* Copies the origin pair of the channel originIndex into origin. */
void x3_eventWindowOriginGet(f32 *origin, s32 originIndex) {
    origin[0] = sEventWindowOrigins[originIndex][0];
    origin[1] = sEventWindowOrigins[originIndex][1];
}

/* Writes the voice folder prefix, then appends pathSuffix. The buffer holds 32 bytes. */
void x3_eventVoicePathBuild(char *pathBuffer, const char *pathSuffix) {
    snprintf(pathBuffer, sizeof(sEventVoicePath), "mev\\%s", pathSuffix);
}

/* Returns the message mode byte (SaveImage.messageSkip, main/mcSaveImage.h). */
u8 x3_messageModeGet(void) {
    return x3_gSaveImage.messageSkip;
}

/* Sets the message mode byte. */
void x3_messageModeSet(s32 newMode) {
    x3_gSaveImage.messageSkip = newMode;
    /* PORT: the option is one of the program's settings. */
    x3_xglMcOptionsStore();
}

/* One row of the face cache table (nine rows): the face key, the picture cell and a use count. The picture cell is the
 * word that a face picture entry points at. */
typedef struct FaceCacheSlot {
    s32 faceKey;
    void *picture; /* the loaded picture, 0 until its file has arrived */
    s8 useCount;
} FaceCacheSlot;

#define FACE_CACHE_ROWS 9
/* One picture file of a face is at most this large (the original spaced its rows 0x19800 bytes apart). */
#define FACE_BUFFER_SIZE 0x19800

static FaceCacheSlot sFaceCacheSlots[FACE_CACHE_ROWS];
static u8 sFaceBuffers[FACE_CACHE_ROWS][FACE_BUFFER_SIZE];

/* Empties the nine rows of the face cache. */
void x3_faceCacheClear(void) {
    memset(sFaceCacheSlots, 0, sizeof(sFaceCacheSlots));
}

s32 x3_faceCacheRowFind(s32 faceKey);
s32 x3_faceCacheFindMostUsed(void);
void x3_faceCacheSetPicture(void *request);

/* Returns the picture cell of the face with faceKey. When the face has no row yet, it takes a free row (key 0) or the
 * most used row and starts loading the picture with xcLoadFile into the buffer of that row. */
void **x3_faceCacheGet(s32 faceKey) {
    XcLoadCommand command;
    s32 row;

    row = x3_faceCacheRowFind(faceKey);
    if (row >= 0) {
        return &sFaceCacheSlots[row].picture;
    }
    row = x3_faceCacheRowFind(0);
    if (row < 0) {
        row = x3_faceCacheFindMostUsed();
    }
    x3_xcBlockClear(&command);
    command.channel = 2;
    command.key = faceKey;
    command.buffer = sFaceBuffers[row];
    command.completionCallback = x3_faceCacheSetPicture;
    x3_xcLoadFile(&command);
    sFaceCacheSlots[row].faceKey = faceKey;
    sFaceCacheSlots[row].picture = 0;
    sFaceCacheSlots[row].useCount = 1;
    return &sFaceCacheSlots[row].picture;
}

/* Load callback: stores the loaded face picture in the picture cell of its row. The request is the CD request of the
 * read, its key is the face key and its buffer the picture. */
void x3_faceCacheSetPicture(void *request) {
    CdFileRequest *fileRequest = request;
    s32 row;

    row = x3_faceCacheRowFind(fileRequest->requestKey);
    /* B21: a face read that finished after its row was cleared wrote outside the table */
    if (row < 0) {
        X3_ORIGINAL_DEFECT(B21, "face picture arrived for a cleared row");
        return;
    }
    sFaceCacheSlots[row].picture = fileRequest->fileBuffer;
}

/* Returns the row of faceKey among the nine face cache rows, or -1 when it has none. */
s32 x3_faceCacheRowFind(s32 faceKey) {
    s32 index;

    for (index = 0; index < FACE_CACHE_ROWS; index++) {
        if (sFaceCacheSlots[index].faceKey == faceKey) {
            return index;
        }
    }
    return -1;
}

/* Adds one to the use count of every row that holds a face. */
void x3_faceCacheTick(void) {
    s32 rowIndex;
    FaceCacheSlot *cacheRow;

    cacheRow = sFaceCacheSlots;
    for (rowIndex = 0; rowIndex < FACE_CACHE_ROWS; rowIndex++) {
        if (cacheRow->faceKey != 0) {
            cacheRow->useCount += 1;
        }
        cacheRow++;
    }
}

/* Clears the use count of the row whose picture cell is slotKey, so that row is the last to be replaced. */
void x3_faceCacheRelease(void **slotKey) {
    s32 index;

    for (index = 0; index < FACE_CACHE_ROWS; index++) {
        if (&sFaceCacheSlots[index].picture == slotKey) {
            sFaceCacheSlots[index].useCount = 0;
            return;
        }
    }
}

/* Returns the face cache row with the highest use count (the first one on a tie), the next to be replaced. */
s32 x3_faceCacheFindMostUsed(void) {
    s32 rowIndex;
    s32 bestIndex;
    s32 slotUseCount;
    s32 bestCount;
    FaceCacheSlot *cacheRow;

    bestIndex = 0;
    rowIndex = 1;
    bestCount = sFaceCacheSlots[0].useCount;
    cacheRow = &sFaceCacheSlots[1];
    do {
        slotUseCount = cacheRow->useCount;
        cacheRow++;
        if (bestCount < slotUseCount) {
            bestCount = slotUseCount;
            bestIndex = rowIndex;
        }
        rowIndex += 1;
    } while (rowIndex < FACE_CACHE_ROWS);
    return bestIndex;
}

short x3_gGameBootMode = 0;

/* Clears the cell of the current event picture. */
void x3_eventPictureReset(void) {
    sEventPictureTextureSet = 0;
}

void x3_eventPictureLoaded(void *request);

/* Queues a read of the picture file path into the picture buffer on channel 1. eventPictureLoaded is the read
 * callback. Returns the cell that will hold the picture. */
void **x3_eventPictureRequest(const char *path) {
    CdFileRequest pictureReadRequest;

    if (x3_xglCdGetAlignedFileSize(path) > EVENT_PICTURE_BUFFER_SIZE) {
        /* B22: no limit of the picture buffer in the original (it read into a fixed address) */
        X3_ORIGINAL_DEFECT(B22, "event picture larger than its buffer");
        sEventPictureTextureSet = 0;
        return &sEventPictureTextureSet;
    }
    x3_xglCdFileRequestClear(&pictureReadRequest);
    pictureReadRequest.channel = 1;
    pictureReadRequest.path = path;
    pictureReadRequest.callback = x3_eventPictureLoaded;
    pictureReadRequest.fileBuffer = sEventPictureBuffer;
    x3_xglCdReadRecordPrepare(&pictureReadRequest);
    sEventPictureTextureSet = 0;
    return &sEventPictureTextureSet;
}

/* CD read callback of eventPictureRequest: the cell gets the buffer that the picture file was read into. */
void x3_eventPictureLoaded(void *request) {
    sEventPictureTextureSet = ((CdFileRequest *)request)->fileBuffer;
}

/* Enables or disables the event picture fade: a cell enables it and records the picture cell, no cell disables it. The
 * original wrote the level word of the fade through the other switch word: enabling sets the level to 0 and
 * disabling sets it to 1. */
void x3_eventPictureFadeEnable(EventPictureFade *pictureFade, void **cell) {
    if (cell != 0) {
        pictureFade->fadeObject = cell;
        pictureFade->enabled = 1;
        pictureFade->level = 0;
        return;
    }
    pictureFade->enabled = 0;
    pictureFade->level = 1;
}

/* One step of the event picture fade: while enabled the level rises by 8 up to 128, otherwise it falls by 8 down to 0.
 * Nothing changes until the picture file has arrived. */
void x3_eventPictureFadeStep(EventPictureFade *fade) {
    if (fade->fadeObject == 0) {
        return;
    }
    if (*fade->fadeObject == 0) {
        return;
    }
    if (fade->enabled != 0) {
        if (fade->level < 128) {
            fade->level += 8;
            if (fade->level > 128) {
                fade->level = 128;
            }
        }
        return;
    }
    if (fade->level > 0) {
        fade->level -= 8;
        if (fade->level < 0) {
            fade->level = 0;
        }
    }
}

void x3_xglPacketTextureTrans(void *textureSet);

/* Draws one fade sprite over the whole 512 by 448 picture: uploads the picture's texture set, then draws the picture
 * in grey 0x808080 with the fade level as alpha over what lies under it. The texture is the 512 by 448 picture at the
 * place the upload put it (a texture word of the original: width 512, 16-bit pixels, the base of the font clut). */
void x3_eventPictureFadeDraw(EventPictureFade *fade) {
    ZrState state;
    X2DrawVertex vertices[2];
    int width = 0;
    int height = 0;
    u64 textureWord;

    if (fade->fadeObject == 0) {
        return;
    }
    if (*fade->fadeObject == 0) {
        return;
    }
    x3_xglPacketTextureTrans(*fade->fadeObject);
    textureWord = 0x24220000 | ((u64)x3_gRenderStateBlock.texture_base << 5) | ((u64)0xC800 << 19);
    x3_draw_state(&state);
    x3_draw_blend(&state, 0, 1, 0, 1, 0);
    x3_draw_test(&state, 0, 0, 0, 0, 0, 0, 0, 0);
    x3_draw_texture_word(&state, textureWord, &width, &height);
    memset(vertices, 0, sizeof(vertices));
    vertices[0].x = 0;
    vertices[0].y = 0;
    vertices[0].u = 0;
    vertices[0].v = 0;
    vertices[1].x = 512 << 4;
    vertices[1].y = 448 << 4;
    vertices[1].u = 512 << 4;
    vertices[1].v = 448 << 4;
    vertices[1].rgba = ((u32)fade->level << 24) | 0x808080;
    x3_draw_primitives(&state, X3_DRAW_SPRITES, vertices, 2, width, height);
}
