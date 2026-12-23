/*
 * OV04 original TU 5: 0x00a8deb0..0x00a90940 (14 functions)
 */
#include "common.h"
#include "main/sound_driver.h"
#include "ov04/board.h"
#include "ov04/option_state.h"
#include "ov04/placed_record.h"
#include "ov04/get.h"
#include "ov04/actor.h"
#include "ov04/board_play.h"
#include "ov04/screen_modes.h"
#include "ov04/options.h"
#include "ov04/main_calls.h"
#include "ov04/menus.h"
#include "ov04/hud.h"
#include "ov04/text_util.h"
#include "ov04/voice.h"
#include "ov04/minigame_main.h"
#include "ov04/pad.h"
#include "ov04/backgroundModel.h"
#include "ov04/helpers.h"
#include "ov04/cd_read.h"
#include "x3_release.h"
#include "x3_text.h"

/* Frames and counts. Timers count frames unless the comment says otherwise. */
#define COUNTDOWN_ENDED -1              /* countdownTicks once the countdown has ended */
#define COUNTDOWN_FRAMES 60             /* the title opens after this many countdown ticks */
#define EXIT_BOARD_TICK 90              /* the exit screen loads board 99 */
#define EXIT_FADE_TICK 135              /* the exit screen fades out placed records 0..125 */
#define EXIT_SCREEN_TICK 180            /* the exit screen (SCREEN_END) starts after this many ticks */
#define TICK_COUNT_BITS 16              /* the countdown is a 16-bit count */
#define WAVE_STEP_COUNT 32              /* the title wave steps 0..31 */
#define UNLOCK_ANNOUNCE_FRAMES 120      /* unlock announcements are checked every this many frames */
#define UNLOCK_STEP_COUNT 26            /* unlock announcements; unlockStep is 26 when all are done */
#define PAD_RECORD_COUNT 15             /* the button records 0..14 of the title screen */
#define TITLE_RECORD_COUNT 15           /* the fifteen title records */
#define STAGE_UNLOCK_COUNT 6            /* the most stages a player can unlock */
#define CHARACTER_COUNT 21              /* characters in the character select, wrapping */
#define CHARACTER_SLOT_COUNT 4          /* the four character slots of the character select */
#define CHARACTER_PICK_TEXT_FIRST 5     /* menuTexts entries 5..8 show the picked characters */
#define CHARACTER_NAME_TEXT_FIRST 0x340 /* text id of the first character name */
#define HELP_MENU_ENTRY_COUNT 9         /* entries of the help menu */

/* Menu choices returned by menuCursorUpdate. */
#define MENU_CHOICE_POPUP -3 /* the cursor entry opens its popup text */
#define MAIN_MENU_CHOICE_STAGE_GROUPS 0
#define MAIN_MENU_CHOICE_CHARACTER_SELECT 1
#define MAIN_MENU_CHOICE_BOARD_EDITOR 2
#define MAIN_MENU_CHOICE_OPTIONS 3
#define MAIN_MENU_CHOICE_HELP 4
#define MAIN_MENU_CHOICE_TITLE 5
#define MAIN_MENU_CHOICE_SCREEN_SETUP 6

/* Message kinds: messageShowEntry and messageCloseKind group the texts of one screen. */
#define MESSAGE_KIND_MAIN_MENU 1
#define MESSAGE_KIND_MAIN_MENU_POPUP 12
#define MESSAGE_KIND_CHARACTER_SELECT_LABEL 13
#define MESSAGE_KIND_HELP_ENTRY 14
#define MESSAGE_KIND_HELP_TITLE 15
#define MESSAGE_KIND_HELP_POPUP 16
#define MESSAGE_KIND_CHARACTER_SELECT 19
#define MESSAGE_KIND_HELP_RESULT 26

#define FIRST_UNLOCK_STEP_ENTRY 0x1BF
#define SOUND_TEST_ENTRY 0x30B
#define SOUND_TEST_TRACKS 53
#define SOUND_TEST_MUSIC_TRACKS 43
#define SOUND_TEST_PRIMARY_TRACKS 22

/* Clears the screen mode and the countdown, and resets the background grid. */
void x3_screenModeClear(void) {
    x3_gScreenModeControlStorage.screenMode = 0;
    x3_gScreenModeControlStorage.countdownTicks = 0;
    x3_backgroundNetReset();
}

/* Counts the title delay up one tick; after COUNTDOWN_FRAMES ticks it opens the title screen. */
void x3_screenTitleDelayTick(void) {
    if (x3_gScreenModeControlStorage.countdownTicks++ >= COUNTDOWN_FRAMES) {
        x3_titleScreenOpen();
    }
}

/* Starts the exit sequence (screen 1): clears the message slots, shows record text 0x380 and sets modeBits 0x800000. */
void x3_exitSequenceStart(void) {
    x3_messageSlotsReset(-1);
    x3_gScreenModeControlStorage.messageLogTargetScale = 0;
    x3_recordTextShowEntry(0x380, 0x2A, 0x20, 0x140, 0x20, 1.0f, 0, -1);
    x3_gScreenModeControlStorage.screenMode = SCREEN_EXITING;
    x3_gScreenModeControlStorage.modeBits |= 0x800000;
    x3_gScreenModeControlStorage.countdownTicks = 0;
}

/*
 * One frame of the exit screen: a random placed record is rescaled every frame. At tick 90 it loads board 99, removes
 * the actors, clears the background model and the global vector; at tick 135 it fades out placed records 0..125.
 * Screen 38 starts after 180 ticks.
 */
void x3_screenExitUpdate(void) {
    s16 recordNumber;

    recordNumber = x3_Get_Rnd(0, 12) + 42;
    x3_placedRecordSetScale(recordNumber, x3_Get_Rnd(50, 200) / 100.0f, 4.0f);
    if (x3_gScreenModeControlStorage.countdownTicks == EXIT_BOARD_TICK) {
        x3_boardLoadStart(99, 0);
        x3_actorTableRemoveRange(-1, -1);
        x3_backgroundModelSet(-1);
        x3_backgroundNetColorTargetSet(0.0f, 0.0f, 0.0f);
    }
    if (x3_gScreenModeControlStorage.countdownTicks == EXIT_FADE_TICK) {
        x3_screenFadeToBlack(22);
        x3_placedRecordFadeOutRange(0, 125);
    }
    if (x3_gScreenModeControlStorage.countdownTicks++ >= EXIT_SCREEN_TICK) {
        x3_gScreenModeControlStorage.screenMode = SCREEN_END;
    }
}

/* Starts screen 2, a countdown of countdownTicks frames. */
void x3_screenCountdownStart(s16 countdownTicks) {
    x3_gScreenModeControlStorage.screenMode = SCREEN_COUNTDOWN;
    x3_gScreenModeControlStorage.countdownTicks = countdownTicks;
}

/*
 * One tick of the countdown. Once it reaches zero (read as signed) it opens the title screen and calls
 * screenFadeFromBlack(0x14).
 */
void x3_screenCountdownTick(void) {
    u16 remainingTicks;
    s32 remainingTicksSigned;

    remainingTicks = x3_gScreenModeControlStorage.countdownTicks;
    x3_gScreenModeControlStorage.countdownTicks -= 1;
    /* The count is 16-bit; shifting it up makes a wrapped value compare as signed. */
    remainingTicksSigned = remainingTicks << TICK_COUNT_BITS;
    if (remainingTicksSigned <= 0) {
        x3_titleScreenOpen();
        x3_screenFadeFromBlack(0x14);
    }
}

/* Opens the title screen (screen 3): closes the old texts and scatters the fifteen title records. */
void x3_titleScreenOpen(void) {
    s32 titleRecord = 0;

    x3_messageCloseKind(18);
    x3_messageCloseKind(21);
    x3_messageCloseKind(29);
    x3_placedRecordFadeOutRange(74, 83);
    x3_placedRecordFadeOutRange(42, 73);
    x3_placedRecordFadeOutRange(107, 125);
    x3_buttonHistoryClear();
    x3_gsLetterboxFadeSet(0);
    x3_soundDefaultSlotReset();
    for (; titleRecord < 7; titleRecord++) {
        {
            s16 x = x3_Get_Rnd(-256, 768);
            s16 y = x3_Get_Rnd(-128, 640);
            x3_placedRecordSetup(titleRecord, 9, x, y, 4.0f, 0, -1);
        }
    }
    {
        s16 x = x3_Get_Rnd(-256, 768);
        s16 y = x3_Get_Rnd(-128, 640);
        x3_placedRecordSetup(7, 0, x, y, 4.0f, 0, -1);
    }
    {
        s16 x = x3_Get_Rnd(-256, 768);
        s16 y = x3_Get_Rnd(-128, 640);
        x3_placedRecordSetup(8, 1, x, y, 4.0f, 0, -1);
    }
    {
        s16 x = x3_Get_Rnd(-256, 768);
        s16 y = x3_Get_Rnd(-128, 640);
        x3_placedRecordSetup(9, 2, x, y, 4.0f, 0, -1);
    }
    {
        s16 x = x3_Get_Rnd(-256, 768);
        s16 y = x3_Get_Rnd(-128, 640);
        x3_placedRecordSetup(10, 3, x, y, 4.0f, 0, -1);
    }
    {
        s16 x = x3_Get_Rnd(-256, 768);
        s16 y = x3_Get_Rnd(-128, 640);
        x3_placedRecordSetup(11, 5, x, y, 4.0f, 0, -1);
    }
    {
        s16 x = x3_Get_Rnd(-256, 768);
        s16 y = x3_Get_Rnd(-128, 640);
        x3_placedRecordSetup(12, 6, x, y, 4.0f, 0, -1);
    }
    {
        s16 x = x3_Get_Rnd(-256, 768);
        s16 y = x3_Get_Rnd(-128, 640);
        x3_placedRecordSetup(13, 7, x, y, 4.0f, 0, -1);
    }
    {
        s16 x = x3_Get_Rnd(-256, 768);
        s16 y = x3_Get_Rnd(-128, 640);
        x3_placedRecordSetup(14, 8, x, y, 4.0f, 0, -1);
    }
    for (titleRecord = 0; titleRecord < TITLE_RECORD_COUNT; titleRecord++) {
        x3_placedRecordSetScale(titleRecord, 1.0f, 8.0f);
        x3_placedRecordSetAlpha(titleRecord, 128.0f, x3_Get_Rnd(4, 32));
    }
    x3_placedRecordSetTarget(0, 165, 150, 4.0f, 4.0f);
    x3_placedRecordSetTarget(1, 120, 171, 4.0f, 4.0f);
    x3_placedRecordSetTarget(2, 210, 171, 4.0f, 4.0f);
    x3_placedRecordSetTarget(3, 255, 192, 4.0f, 4.0f);
    x3_placedRecordSetTarget(4, 300, 213, 4.0f, 4.0f);
    x3_placedRecordSetTarget(5, 390, 213, 4.0f, 4.0f);
    x3_placedRecordSetTarget(6, 345, 234, 4.0f, 4.0f);
    if (x3_release_is_japanese()) {
        /* Japanese OV04.OVL (0x00a8e37c..0x00a8e438): positions of the "GeMix!?" letters and banner. */
        x3_placedRecordSetTarget(7, 51, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(8, 138, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(9, 229, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(10, 300, 174, 4.0f, 4.0f);
        x3_placedRecordSetTarget(11, 359, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(12, 419, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(13, 466, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(14, 364, 117, 4.0f, 4.0f);
    } else {
        x3_placedRecordSetTarget(7, 54, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(8, 139, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(9, 219, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(10, 298, 174, 4.0f, 4.0f);
        x3_placedRecordSetTarget(11, 375, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(12, 422, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(13, 472, 172, 4.0f, 4.0f);
        x3_placedRecordSetTarget(14, 370, 203, 4.0f, 4.0f);
    }
    x3_recordTextShowEntry(0x37A, 42, 40, 320, 24, 0.75f, 0, -1);
    x3_messageLogInit();
    x3_soundPlay(-1, 2, 3);
    x3_gScreenModeControlStorage.screenMode = SCREEN_TITLE;
    x3_gScreenModeControlStorage.modeBits &= ~SCREEN_MODE_SOUND_TEST;
    x3_gScreenModeControlStorage.countdownTicks = x3_gScreenModeControlStorage.unlockStep =
        x3_gScreenModeControlStorage.waveStep = 0;
}

extern s16 x3_gWaveColorPatterns[][3];
extern s16 x3_gSoundTestTracks[22][2];
extern s16 x3_gVoiceTrackPairs[64];

/* One frame of the title screen (screen 3): runs the countdown, colours and waves the button records, steps the lifts
 * (boardLiftsUpdate), announces unlocks, pulses the record of each pressed button, runs the sound test and checks the
 * cheat codes typed with the pad (FREE ALL STAGE, NOW SOUND TEST, EDIT LIMITED/UNLIMITED, SECRET STAGE,
 * STAGE RAPIDLOAD/ONMEMORY, MASTER CODE). START leaves the screen. */
void x3_titleScreenUpdate(void) {
    s16 colorPattern;
    PlacedRecord *colorRecord;
    double waveDistance;
    s32 buttonRecordIndex;
    s32 announcementReady = 0;
    s32 codeButtonPressed = 0;

    x3_gTransformPool->slots[4].kind = -1;
    if (x3_gScreenModeControlStorage.countdownTicks == 10) {
        x3_characterVoicePlay(x3_Get_Rnd(0, 3), 1);
    }
    if (x3_gScreenModeControlStorage.countdownTicks != COUNTDOWN_ENDED) {
        if (x3_gScreenModeControlStorage.countdownTicks++ >= COUNTDOWN_FRAMES) {
            x3_boardLoadStart(
                x3_intMaxCapped(x3_gScreenModeControlStorage.unlockedStages, 1, STAGE_UNLOCK_COUNT) + 0x5C, 1);
            x3_gScreenModeControlStorage.modeBits |= 0x300;
            x3_gScreenModeControlStorage.countdownTicks = COUNTDOWN_ENDED;
            x3_gScreenModeControlStorage.screenMode = SCREEN_TITLE;
            colorPattern = x3_Get_Rnd(0, 7);
            colorRecord = x3_gPlacedRecordTable;
            for (buttonRecordIndex = 0; buttonRecordIndex < PAD_RECORD_COUNT; buttonRecordIndex++, colorRecord++) {
                colorRecord->targetColor.vector.x =
                    160 - (160 - x3_gWaveColorPatterns[colorPattern][0]) * buttonRecordIndex / PAD_RECORD_COUNT;
                colorRecord->targetColor.vector.y =
                    160 - (160 - x3_gWaveColorPatterns[colorPattern][1]) * buttonRecordIndex / PAD_RECORD_COUNT;
                colorRecord->targetColor.vector.z =
                    160 - (160 - x3_gWaveColorPatterns[colorPattern][2]) * buttonRecordIndex / PAD_RECORD_COUNT;
                colorRecord->colorSpeed.vector.x = 8.0f;
                colorRecord->colorSpeed.vector.y = 8.0f;
                colorRecord->colorSpeed.vector.z = 8.0f;
            }
        }
    } else {
        x3_gPlacedRecordTable[10].currentY = x3_Get_ParaboraValue(
            174.0f, 174.0f, x3_gScreenModeControlStorage.waveStep % WAVE_STEP_COUNT, WAVE_STEP_COUNT, -64.0f);
        waveDistance = 16 - x3_gScreenModeControlStorage.waveStep;
        if (waveDistance < 0.0) {
            waveDistance = -waveDistance;
        }
        x3_gPlacedRecordTable[10].pulseScale = ZGS_DOUBLE_TO_FLOAT(waveDistance * 0.1f / 16 + 0.9f);
        x3_gScreenModeControlStorage.waveStep = (x3_gScreenModeControlStorage.waveStep + 1) % WAVE_STEP_COUNT;
        x3_placedRecordSetScale(x3_Get_Rnd(0, 16) + 42, x3_Get_Rnd(50, 150) / 125.0f, 4.0f);
        x3_placedRecordSetScale(x3_Get_Rnd(0, 16) + 42, x3_Get_Rnd(50, 150) / 125.0f, 4.0f);
    }
    x3_boardLiftsUpdate();
    x3_gScreenModeControlStorage.elapsedFrames++;
    if ((x3_gScreenModeControlStorage.modeBits & SCREEN_MODE_SOUND_TEST) &&
        x3_gScreenModeControlStorage.elapsedFrames % UNLOCK_ANNOUNCE_FRAMES == 0) {
        for (; x3_gScreenModeControlStorage.unlockStep < UNLOCK_STEP_COUNT; x3_gScreenModeControlStorage.unlockStep++) {
            switch (x3_gScreenModeControlStorage.unlockStep) {
            case 0:
                if (!(x3_gOptionWords.flags & 0x80)) {
                    announcementReady = 1;
                }
                break;
            case 1:
            case 2:
                if (x3_gOptionWords.flags & 0x80) {
                    announcementReady = 1;
                }
                break;
            case 3:
            case 4:
                if (x3_gScreenModeControlStorage.unlockedStages == 1) {
                    announcementReady = 1;
                }
                break;
            case 5:
                if (x3_gScreenModeControlStorage.unlockedStages == 2) {
                    announcementReady = 1;
                }
                break;
            case 6:
                if (x3_gScreenModeControlStorage.unlockedStages == 3) {
                    announcementReady = 1;
                }
                break;
            case 7:
                if (x3_gScreenModeControlStorage.unlockedStages == 4) {
                    announcementReady = 1;
                }
                break;
            case 8:
                if (x3_gScreenModeControlStorage.unlockedStages == 5) {
                    announcementReady = 1;
                }
                break;
            case 9:
                if (x3_gScreenModeControlStorage.unlockedStages == 6) {
                    announcementReady = 1;
                }
                break;
            default: announcementReady = 1; break;
            }
            if (announcementReady == 1) {
                x3_messageLogAddEntry(FIRST_UNLOCK_STEP_ENTRY + x3_gScreenModeControlStorage.unlockStep++);
                break;
            }
        }
    }
    if (x3_PadData[0].pressed & PAD_SELECT) {
        x3_messageLogAddEntry(x3_Get_Rnd(0, 28) + 0x1D9);
        x3_gScreenModeControlStorage.unlockStep = UNLOCK_STEP_COUNT;
    }
#define PRESS_RECORD(port, button, index)                                                                              \
    if (x3_PadData[port].pressed & (button)) {                                                                         \
        x3_gPlacedRecordTable[index].pulseScale = 2.0f;                                                                \
        x3_placedRecordSetScale(index, 1.0f, 4.0f);                                                                    \
    }
#define PRESS_CODE_RECORD(button, index)                                                                               \
    if (x3_PadData[0].pressed & (button)) {                                                                            \
        x3_gPlacedRecordTable[index].pulseScale = 2.0f;                                                                \
        x3_placedRecordSetScale(index, 1.0f, 4.0f);                                                                    \
        x3_buttonHistoryPush(button);                                                                                  \
        codeButtonPressed = 1;                                                                                         \
    }
    PRESS_CODE_RECORD(PAD_TRIANGLE, 0);
    PRESS_CODE_RECORD(PAD_CROSS, 1);
    PRESS_CODE_RECORD(PAD_SQUARE, 2);
    PRESS_CODE_RECORD(PAD_CIRCLE, 3);
    PRESS_CODE_RECORD(PAD_UP, 4);
    PRESS_CODE_RECORD(PAD_DOWN, 5);
    PRESS_RECORD(0, PAD_LEFT, 6);
    PRESS_RECORD(0, PAD_RIGHT, 7);
    PRESS_CODE_RECORD(PAD_L1, 8);
    PRESS_RECORD(0, PAD_L2, 9);
    PRESS_CODE_RECORD(PAD_R1, 10);
    PRESS_CODE_RECORD(PAD_R2, 11);
    PRESS_CODE_RECORD(PAD_SELECT, 12);
    PRESS_RECORD(1, PAD_TRIANGLE, 2);
    PRESS_RECORD(1, PAD_CROSS, 3);
    PRESS_RECORD(1, PAD_SQUARE, 4);
    PRESS_RECORD(1, PAD_CIRCLE, 5);
    PRESS_RECORD(1, PAD_UP, 6);
    PRESS_RECORD(1, PAD_DOWN, 7);
    PRESS_RECORD(1, PAD_LEFT, 8);
    PRESS_RECORD(1, PAD_RIGHT, 9);
    PRESS_RECORD(1, PAD_L1, 10);
    PRESS_RECORD(1, PAD_L2, 11);
    PRESS_RECORD(1, PAD_R1, 12);
    PRESS_RECORD(1, PAD_R2, 13);
    PRESS_RECORD(1, PAD_SELECT, 14);
#undef PRESS_RECORD
#undef PRESS_CODE_RECORD
    if (x3_gScreenModeControlStorage.modeBits & SCREEN_MODE_SOUND_TEST) {
        if (x3_PadData[0].pressed & PAD_UP) {
            x3_gScreenModeControlStorage.menuCursor =
                (x3_gScreenModeControlStorage.menuCursor + SOUND_TEST_TRACKS - 1) % SOUND_TEST_TRACKS;
            x3_messageLogAddEntry(x3_gScreenModeControlStorage.menuCursor + SOUND_TEST_ENTRY);
        }
        if (x3_PadData[0].pressed & PAD_DOWN) {
            x3_gScreenModeControlStorage.menuCursor = (x3_gScreenModeControlStorage.menuCursor + 1) % SOUND_TEST_TRACKS;
            x3_messageLogAddEntry(x3_gScreenModeControlStorage.menuCursor + SOUND_TEST_ENTRY);
        }
        if (x3_gScreenModeControlStorage.menuCursor < SOUND_TEST_MUSIC_TRACKS) {
            if (x3_PadData[0].heldAndPressed & PAD_PRESSED(PAD_CIRCLE | PAD_CROSS)) {
                s32 cursor = x3_gScreenModeControlStorage.menuCursor;

                /* PORT: read x3_gSoundTestTracks (0..21) and x3_gVoiceTrackPairs (22..42) directly
                 * instead of indexing past x3_gSoundTestTracks across compiler padding. */
                if (cursor >= 0) {
                    s16 bank;
                    s16 track;

                    if (cursor < SOUND_TEST_PRIMARY_TRACKS) {
                        bank = x3_gSoundTestTracks[cursor][0];
                        track = x3_gSoundTestTracks[cursor][1];
                    } else {
                        s32 pairIndex = cursor - SOUND_TEST_PRIMARY_TRACKS;
                        bank = x3_gVoiceTrackPairs[pairIndex * 2];
                        track = x3_gVoiceTrackPairs[pairIndex * 2 + 1];
                    }
                    x3_soundIdVoicesReset(x3_gScreenModeControlStorage.soundTestHandle);
                    x3_gScreenModeControlStorage.soundTestHandle = x3_voicePlay(-1, bank, track);
                }
            }
            if (x3_PadData[0].heldAndPressed & PAD_PRESSED(PAD_TRIANGLE | PAD_SQUARE)) {
                x3_soundIdVoicesReset(x3_gScreenModeControlStorage.soundTestHandle);
            }
        } else {
            if (x3_PadData[0].pressed & PAD_CIRCLE) {
                x3_characterVoicePlay(0, x3_gScreenModeControlStorage.menuCursor - SOUND_TEST_MUSIC_TRACKS + 1);
            }
            if (x3_PadData[0].pressed & PAD_CROSS) {
                x3_characterVoicePlay(1, x3_gScreenModeControlStorage.menuCursor - SOUND_TEST_MUSIC_TRACKS + 1);
            }
            if (x3_PadData[0].pressed & PAD_TRIANGLE) {
                x3_characterVoicePlay(2, x3_gScreenModeControlStorage.menuCursor - SOUND_TEST_MUSIC_TRACKS + 1);
            }
            if (x3_PadData[0].pressed & PAD_SQUARE) {
                x3_characterVoicePlay(3, x3_gScreenModeControlStorage.menuCursor - SOUND_TEST_MUSIC_TRACKS + 1);
            }
        }
    }
    if (codeButtonPressed == 1 && x3_gCheatCodesEnabled == 1) {
        if (x3_buttonHistoryMatches("LRLRLR88224466Z") == 1) {
            x3_characterVoicePlay(0, 3);
            x3_buttonHistoryClear();
            x3_gScreenModeControlStorage.unlockedStages = STAGE_UNLOCK_COUNT;
            x3_recordTextShow(x3_text(X3_TEXT_OV04_SCREEN_MODES_FREE_ALL_STAGE), 0x54, 0x4C, 0x40, 0x18, 0.75f, 0,
                              0x78);
            x3_messageLogAddEntry(0x236);
        }
        if (x3_buttonHistoryMatches("UDLR8246Z") == 1) {
            x3_characterVoicePlay(0, 4);
            x3_gScreenModeControlStorage.modeBits |= SCREEN_MODE_SOUND_TEST;
            x3_recordTextShow(x3_text(X3_TEXT_OV04_SCREEN_MODES_NOW_SOUND_TEST), 0x54, 0x4C, 0x40, 0x18, 0.75f, 0,
                              0x78);
            x3_gScreenModeControlStorage.menuCursor = 0;
            x3_gScreenModeControlStorage.unlockStep = UNLOCK_STEP_COUNT;
            x3_messageLogAddEntry(0x233);
            x3_messageLogAddEntry(SOUND_TEST_ENTRY);
        }
        if (x3_buttonHistoryMatches("4646LRLR4646LRLRZ") == 1) {
            if (x3_gOptionWords.flags & OPTION_EDIT_UNLIMITED) {
                x3_characterVoicePlay(1, 2);
                x3_gOptionWords.flags &= ~OPTION_EDIT_UNLIMITED;
                x3_recordTextShow(x3_text(X3_TEXT_OV04_SCREEN_MODES_EDIT_LIMITED), 0x54, 0x64, 0x40, 0x18, 0.75f, 0,
                                  0x78);
                x3_messageLogAddEntry(0x238);
            } else {
                x3_characterVoicePlay(1, 1);
                x3_gOptionWords.flags |= OPTION_EDIT_UNLIMITED;
                x3_recordTextShow(x3_text(X3_TEXT_OV04_SCREEN_MODES_EDIT_UNLIMITED), 0x54, 0x4C, 0x40, 0x18, 0.75f, 0,
                                  0x78);
                x3_messageLogAddEntry(0x237);
            }
        }
        if (x3_buttonHistoryMatches("UUDDLRLR62") == 1) {
            x3_characterVoicePlay(1, 7);
            x3_gScreenModeControlStorage.unlockedStages =
                x3_intMaxCapped(x3_gScreenModeControlStorage.unlockedStages, 0, 8);
            x3_recordTextShow(x3_text(X3_TEXT_OV04_SCREEN_MODES_SECRET_STAGE), 0x54, 0x64, 0x40, 0x18, 0.75f, 0, 0x78);
        }
        if (x3_buttonHistoryMatches("2648LLLLRRRRZ") == 1) {
            if (x3_gOptionWords.flags & OPTION_STAGE_ONMEMORY) {
                x3_characterVoicePlay(1, 6);
                x3_gOptionWords.flags &= ~OPTION_STAGE_ONMEMORY;
                x3_recordTextShow(x3_text(X3_TEXT_OV04_SCREEN_MODES_STAGE_RAPIDLOAD), 0x54, 0x40, 0x40, 0x18, 0.75f, 0,
                                  0x78);
                x3_messageLogAddEntry(0x234);
            } else {
                x3_characterVoicePlay(0, 5);
                x3_gOptionWords.flags |= OPTION_STAGE_ONMEMORY;
                x3_recordTextShow(x3_text(X3_TEXT_OV04_SCREEN_MODES_STAGE_ONMEMORY), 0x54, 0x4C, 0x40, 0x18, 0.75f, 0,
                                  0x78);
                x3_messageLogAddEntry(0x235);
            }
        }
        if (x3_buttonHistoryMatches("882264U8U4U2U6D8D4D2D6LRZLRZ") == 1) {
            x3_characterVoicePlay(0, 5);
            x3_gCheatCodesEnabled = 1;
            x3_gMasterCodeActive = 1;
            x3_gOptionWords.flags |= OPTION_MASTER_CODE;
            x3_optionUnlocksUpdate(1);
            x3_recordTextShow(x3_text(X3_TEXT_OV04_SCREEN_MODES_MASTER_CODE_ON), 0x54, 0x4C, 0x40, 0x18, 0.75f, 0,
                              0x78);
        }
    }
    if (x3_PadData[0].pressed & PAD_START) {
        x3_mainMenuOpen();
        x3_menuCursorInit(0);
        x3_placedRecordFadeOutRange(0, 14);
        x3_placedRecordFadeOutRange(42, 73);
    }
}

/* Opens the main menu (screen 4): its title record, six entries (the first and the last in their own colours). */
void x3_mainMenuOpen(void) {
    s32 menuEntry;

    x3_messageCloseKind(MESSAGE_KIND_CHARACTER_SELECT);
    x3_messageCloseKind(MESSAGE_KIND_CHARACTER_SELECT_LABEL);
    x3_placedRecordFadeOutRange(0x6B, 0x7D);
    x3_recordTextShowEntry(0x37C, 0x10, 0x20, 0x40, 0x1F, 1.0f, 0, -1);
    x3_gScreenModeControlStorage.menuTexts[0] =
        x3_messageShowEntry(0x25A, MESSAGE_KIND_MAIN_MENU, 0x30, 0x64, -1, -1, 0, 0, 2.0f, 0, 0x80272F5F);
    x3_gScreenModeControlStorage.menuTextColors[0] = 0x80272F5F;
    for (menuEntry = 1; menuEntry < 6; menuEntry++) {
        x3_gScreenModeControlStorage.menuTexts[menuEntry] =
            x3_messageShowEntry(0x25A + menuEntry, MESSAGE_KIND_MAIN_MENU, 0x30, 0x64 + menuEntry * 0x28, -1, -1, 0, 0,
                                2.0f, 0, 0x802F4F5F);
        x3_gScreenModeControlStorage.menuTextColors[menuEntry] = 0x802F4F5F;
    }
    x3_gScreenModeControlStorage.menuTexts[6] =
        x3_messageShowEntry(0x260, MESSAGE_KIND_MAIN_MENU, 0x30, 0x154, -1, -1, 0, 0, 2.0f, 0, 0x808F5F00);
    x3_gScreenModeControlStorage.menuTextColors[6] = 0x808F5F00;
    x3_gScreenModeControlStorage.menuTexts[7] = -1;
    x3_gScreenModeControlStorage.screenMode = SCREEN_MAIN_MENU;
    x3_gsMenuDimFadeSet(1);
}

void x3_helpMenuOpen(void);

/*
 * One frame of the main menu (screen 4): menu input, a popup for choice -3, and the screen the player chose:
 * 0 stage groups, 1 character select, 2 board editor, 3 options, 4 help, 5 and -1 the title, 6 the exit sequence
 * (exitSequenceStart).
 */
void x3_mainMenuUpdate(void) {
    s32 menuChoice;
    s16 menuRecord;
    Vector4 popupPosition;

    x3_gTransformPool->slots[0].kind = -1;
    x3_gTransformPool->slots[1].kind = -1;
    x3_gTransformPool->slots[3].kind = -1;
    x3_gScreenModeControlStorage.modeBits &= ~0x20;
    if (x3_Get_Rnd(0, 0) == 0) {
        menuRecord = x3_Get_Rnd(0, 9) + 16;
        x3_placedRecordSetScale(menuRecord, x3_Get_Rnd(50, 150) / 100.0f, 4.0f);
    }
    menuChoice = x3_menuCursorUpdate(16, 56, 1, 7, 1);
    switch (menuChoice) {
    case MENU_CHOICE_POPUP: {
        s32 textHandle;
        x3_messageCloseKind(MESSAGE_KIND_MAIN_MENU_POPUP);
        textHandle = x3_gScreenModeControlStorage.menuTexts[x3_gScreenModeControlStorage.menuCursor];
        popupPosition.y = x3_gScreenModeControlStorage.menuCursor * 40.0f + 20.0f + 100.0f;
        popupPosition.x =
            x3_gScreenModeControlStorage.textX[textHandle] + x3_gScreenModeControlStorage.textWidth[textHandle] - 20.0f;
        popupPosition.z = 0.0f;
        popupPosition.w = 1.0f;
        x3_messageShowEntry(x3_gScreenModeControlStorage.menuCursor + 0x261, MESSAGE_KIND_MAIN_MENU_POPUP, 224, 192, -1,
                            -1, 0, &popupPosition, 1.0f, 0, -1);
        break;
    }
    case MAIN_MENU_CHOICE_STAGE_GROUPS:
        x3_stageGroupMenuOpen(6);
        x3_gScreenModeControlStorage.modeBits |= 2;
        x3_menuCursorInit(1);
        break;
    case MAIN_MENU_CHOICE_CHARACTER_SELECT:
        x3_characterSelectOpen();
        x3_menuCursorInit(1);
        x3_gsMenuDimFadeSet(0);
        break;
    case MAIN_MENU_CHOICE_BOARD_EDITOR:
        x3_boardEditorOpen(1);
        x3_gsMenuDimFadeSet(0);
        break;
    case MAIN_MENU_CHOICE_OPTIONS:
        x3_optionMenuOpen(x3_gScreenModeControlStorage.screenMode);
        x3_menuCursorInit(1);
        break;
    case MAIN_MENU_CHOICE_HELP:
        x3_helpMenuOpen();
        x3_menuCursorInit(1);
        break;
    case -1:
    case MAIN_MENU_CHOICE_TITLE:
        x3_titleScreenOpen();
        x3_gsMenuDimFadeSet(0);
        break;
    case MAIN_MENU_CHOICE_SCREEN_SETUP:
        x3_exitSequenceStart();
        x3_gsMenuDimFadeSet(0);
        break;
    }
    if (menuChoice >= -1) {
        x3_placedRecordFadeOutRange(16, 25);
        x3_messageCloseKind(0);
        x3_messageCloseKind(MESSAGE_KIND_MAIN_MENU);
        x3_messageCloseKind(MESSAGE_KIND_MAIN_MENU_POPUP);
    }
}

extern int x3_gCharacterSelectColors[];

/* Opens the character select (screen 22): four cursor entries, the four selected characters and a board. */
void x3_characterSelectOpen(void) {
    s32 cursorText;
    s32 characterSlot;

    x3_messageShowEntry(0x268, MESSAGE_KIND_CHARACTER_SELECT, 16, 16, -1, -1, 0, 0, 2.0f, 4, 0x80005F2F);
    for (cursorText = 0; cursorText < CHARACTER_SLOT_COUNT; cursorText++) {
        x3_gScreenModeControlStorage.menuTexts[cursorText] =
            x3_messageShowEntry(0x269 + cursorText, MESSAGE_KIND_CHARACTER_SELECT, 48, 60 + cursorText * 80, -1, -1, 0,
                                0, 2.0f, 0, 0x802F4F5F);
        x3_gScreenModeControlStorage.menuTextColors[cursorText] = 0x802F4F5F;
    }
    for (characterSlot = 0; characterSlot < CHARACTER_SLOT_COUNT; characterSlot++) {
        x3_gScreenModeControlStorage.menuTexts[characterSlot + CHARACTER_PICK_TEXT_FIRST] = x3_messageShowEntry(
            x3_gOptionWords.characterIndex[characterSlot] + CHARACTER_NAME_TEXT_FIRST, MESSAGE_KIND_CHARACTER_SELECT,
            64, 100 + characterSlot * 80, -1, -1, 0, 0, 2.0f, 0, x3_gCharacterSelectColors[characterSlot]);
        x3_gScreenModeControlStorage.menuTextColors[characterSlot + CHARACTER_PICK_TEXT_FIRST] =
            x3_gCharacterSelectColors[characterSlot];
    }
    x3_messageShowEntry(0x26D, MESSAGE_KIND_CHARACTER_SELECT_LABEL, 200, 368, -1, -1, 0, 0, 2.0f, 0, 0x6C3F3F5F);
    x3_actorTableRemoveRange(-1, -1);
    x3_boardLoadStart(x3_Get_Rnd(0, 2) + 90, 1);
    x3_gScreenModeControlStorage.modeBits |= 0x100;
    x3_gScreenModeControlStorage.modeBits &= ~0x200;
    x3_gScreenModeControlStorage.modeBits &= ~0x40;
    x3_gScreenModeControlStorage.modeBits |= 0x20;
    x3_gScreenModeControlStorage.screenMode = SCREEN_CHARACTER_SELECT;
    x3_gScreenModeControlStorage.menuColumn = 1;
    x3_gScreenModeControlStorage.menuCursor = 0;
}

/*
 * One frame of the character select. The menu cursor picks a character for the selected slot (menuCursor); a
 * character already picked in another slot is skipped. Then the model and motion files of that character are read
 * (cdReadSlotStart 0 and 1). Menu choices -3 and -2 keep the screen; any other choice reopens the main menu.
 */
void x3_characterSelectUpdate(void) {
    s32 menuChoice;
    s32 keepOpen;
    s16 direction;
    s32 candidateBuffer;
    s32 actorIndex;
    s32 selectedSlot;
    s32 actorFileIndex;
    void *modelFile;
    void *motionFile;

    modelFile = 0;
    motionFile = 0;
    if (x3_actorTableCountActive() < 4) {
        return;
    }
    if (++x3_gScreenModeControlStorage.elapsedFrames % 10 == 0) {
        x3_actorTableHurryLongestSpawn();
    }
    x3_gScreenModeControlStorage.menuColumn = 1;
    if (x3_xglCdReadFileTable[1].state == 0) {
        menuChoice = x3_menuCursorUpdate(16, 56, 3, 4, 1);
        /* kept: keepOpen is set both before and after the switch; one assignment decides the register and merge layout.
         */
        keepOpen = menuChoice < -1;
        switch (menuChoice) {
        case -3:
        case -2: break;
        case -1:
            x3_mainMenuOpen();
            x3_menuCursorInit(1);
            break;
        default:
            x3_mainMenuOpen();
            x3_menuCursorInit(1);
            break;
        }
        keepOpen = menuChoice < -1;
    } else {
        keepOpen = 1;
    }
    if (x3_gScreenModeControlStorage.menuCursor < CHARACTER_SLOT_COUNT &&
        (x3_gScreenModeControlStorage.menuColumn == 0 || x3_gScreenModeControlStorage.menuColumn == 2)) {
        direction = x3_gScreenModeControlStorage.menuColumn - 1;
        for (;;) {
            x3_gOptionWords.characterIndex[x3_gScreenModeControlStorage.menuCursor] =
                (x3_gOptionWords.characterIndex[x3_gScreenModeControlStorage.menuCursor] + direction +
                 CHARACTER_COUNT) %
                CHARACTER_COUNT;
            if (x3_optionCharacterBitTest(x3_gOptionWords.characterIndex[x3_gScreenModeControlStorage.menuCursor]) !=
                1) {
                continue;
            }
            for (selectedSlot = 0; selectedSlot < CHARACTER_SLOT_COUNT; selectedSlot++) {
                if (x3_gScreenModeControlStorage.menuCursor != selectedSlot &&
                    x3_gOptionWords.characterIndex[x3_gScreenModeControlStorage.menuCursor] ==
                        x3_gOptionWords.characterIndex[selectedSlot]) {
                    break;
                }
            }
            if (selectedSlot == CHARACTER_SLOT_COUNT) {
                break;
            }
        }
        x3_messageSlotsReset(x3_gScreenModeControlStorage
                                 .menuTexts[x3_gScreenModeControlStorage.menuCursor + CHARACTER_PICK_TEXT_FIRST]);
        x3_gScreenModeControlStorage.menuTexts[x3_gScreenModeControlStorage.menuCursor + CHARACTER_PICK_TEXT_FIRST] =
            x3_messageShowEntry(
                x3_gOptionWords.characterIndex[x3_gScreenModeControlStorage.menuCursor] + CHARACTER_NAME_TEXT_FIRST,
                MESSAGE_KIND_CHARACTER_SELECT, 64, x3_gScreenModeControlStorage.menuCursor * 80 + 100, -1, -1, 0, 0,
                2.0f, 0,
                x3_gScreenModeControlStorage
                    .menuTextColors[x3_gScreenModeControlStorage.menuCursor + CHARACTER_PICK_TEXT_FIRST]);
        for (actorIndex = 0; actorIndex < 4; actorIndex++) {
            if (x3_gMovingActorSlots.slots[actorIndex].id == x3_gScreenModeControlStorage.menuCursor) {
                x3_actorTableStartCharacterSwap(actorIndex);
                break;
            }
        }
        for (candidateBuffer = 0; candidateBuffer < CHARACTER_BUFFER_COUNT; candidateBuffer++) {
            for (actorFileIndex = 0; actorFileIndex < 4; actorFileIndex++) {
                if (x3_gScreenModeControlStorage.modelBuffers[candidateBuffer] ==
                    x3_gActorFiles[actorFileIndex].dataA) {
                    break;
                }
            }
            if (actorFileIndex == 4) {
                modelFile = x3_gScreenModeControlStorage.modelBuffers[candidateBuffer];
                break;
            }
        }
        for (candidateBuffer = 0; candidateBuffer < CHARACTER_BUFFER_COUNT; candidateBuffer++) {
            for (actorFileIndex = 0; actorFileIndex < 4; actorFileIndex++) {
                if (x3_gScreenModeControlStorage.motionBuffers[candidateBuffer] ==
                    x3_gActorFiles[actorFileIndex].dataB) {
                    break;
                }
            }
            if (actorFileIndex == 4) {
                motionFile = x3_gScreenModeControlStorage.motionBuffers[candidateBuffer];
                break;
            }
        }
        x3_cdReadSlotStart(
            0, CHARACTER_FILES(x3_gOptionWords.characterIndex[x3_gScreenModeControlStorage.menuCursor]).modelFile,
            modelFile);
        x3_cdReadSlotStart(
            1, CHARACTER_FILES(x3_gOptionWords.characterIndex[x3_gScreenModeControlStorage.menuCursor]).motionFile,
            motionFile);
        x3_cdReadSlotStart(2, x3_gOptionWords.characterIndex[x3_gScreenModeControlStorage.menuCursor] + 1, 0);
    }
    if (!keepOpen) {
        x3_messageCloseKind(MESSAGE_KIND_CHARACTER_SELECT);
        x3_messageCloseKind(MESSAGE_KIND_CHARACTER_SELECT_LABEL);
        x3_gScreenModeControlStorage.modeBits &= ~0x20;
    }
}

/* Opens the help menu (screen 5): a title and nine topics, each with a popup text. */
void x3_helpMenuOpen(void) {
    s32 i;

    x3_messageCloseKind(MESSAGE_KIND_CHARACTER_SELECT);
    x3_messageCloseKind(MESSAGE_KIND_CHARACTER_SELECT_LABEL);
    x3_messageShowEntry(0x270, MESSAGE_KIND_HELP_TITLE, 0x50, 0x18, -1, -1, 0, 0, 2.0f, 4, 0x80005F2F);
    for (i = 0; i < HELP_MENU_ENTRY_COUNT; i++) {
        x3_gScreenModeControlStorage.menuTexts[i] = x3_messageShowEntry(
            0x271 + i, MESSAGE_KIND_HELP_ENTRY, 0x20, 0x58 + i * 0x24, -1, -1, 0, 0, 2.0f, 0, 0x802F4F5F);
        x3_gScreenModeControlStorage.menuTextColors[i] = 0x802F4F5F;
    }
    x3_gScreenModeControlStorage.menuTexts[HELP_MENU_ENTRY_COUNT] = -1;
    x3_gScreenModeControlStorage.screenMode = SCREEN_HELP_MENU;
    x3_gScreenModeControlStorage.countdownTicks = COUNTDOWN_ENDED;
    x3_gsMenuDimFadeSet(1);
}

/* One frame of the help menu (screen 5): the countdown must end before the menu takes input; choices 0..8 set
 * countdownTicks. */
void x3_helpMenuUpdate(void) {
    s32 menuChoice;
    s32 textHandle;
    Vector4 popupPosition;

    x3_gScreenModeControlStorage.modeBits &= ~0x20;
    if (x3_gScreenModeControlStorage.countdownTicks != COUNTDOWN_ENDED) {
        if (x3_PadData[0].heldAndPressed & PAD_PRESSED(PAD_CIRCLE | PAD_CROSS)) {
            x3_messageCloseKind(MESSAGE_KIND_HELP_TITLE);
            x3_messageCloseKind(MESSAGE_KIND_HELP_RESULT);
            x3_helpMenuOpen();
            x3_menuCursorInit(1);
        }
        return;
    }
    menuChoice = x3_menuCursorUpdate(16, 56, 1, 9, 1);
    switch (menuChoice) {
    case -1:
        x3_mainMenuOpen();
        x3_gsMenuDimFadeSet(0);
        x3_menuCursorInit(1);
        break;
    case MENU_CHOICE_POPUP:
        x3_messageCloseKind(MESSAGE_KIND_HELP_POPUP);
        textHandle = x3_gScreenModeControlStorage.menuTexts[x3_gScreenModeControlStorage.menuCursor];
        popupPosition.x =
            x3_gScreenModeControlStorage.textX[textHandle] + x3_gScreenModeControlStorage.textWidth[textHandle] - 20.0f;
        popupPosition.y = x3_gScreenModeControlStorage.menuCursor * 36.0f + 20.0f + 88.0f;
        popupPosition.z = 0.0f;
        popupPosition.w = 1.0f;
        x3_messageShowEntry(x3_gScreenModeControlStorage.menuCursor + 0x27A, MESSAGE_KIND_HELP_POPUP, 288, 320, -1, -1,
                            0, &popupPosition, 1.0f, 0, -1);
        break;
    case 0:
        x3_messageShowEntry(0x1A3, MESSAGE_KIND_HELP_RESULT, 16, 64, -1, -1, 0, 0, 1.0f, 5, 0x802F4F5F);
        x3_gScreenModeControlStorage.countdownTicks = 0;
        break;
    case 1:
        x3_messageShowEntry(0x1A4, MESSAGE_KIND_HELP_RESULT, 16, 64, -1, -1, 0, 0, 1.0f, 5, 0x802F4F5F);
        x3_gScreenModeControlStorage.countdownTicks = 1;
        break;
    case 2:
        x3_messageShowEntry(0x1A5, MESSAGE_KIND_HELP_RESULT, 16, 64, -1, -1, 0, 0, 1.0f, 5, 0x802F4F5F);
        x3_gScreenModeControlStorage.countdownTicks = 2;
        break;
    case 3:
        x3_messageShowEntry(0x1A6, MESSAGE_KIND_HELP_RESULT, 16, 64, -1, -1, 0, 0, 1.0f, 5, 0x802F4F5F);
        x3_gScreenModeControlStorage.countdownTicks = 3;
        break;
    case 4:
        x3_messageShowEntry(0x1AC, MESSAGE_KIND_HELP_RESULT, 16, 64, -1, -1, 0, 0, 1.0f, 5, 0x802F4F5F);
        x3_gScreenModeControlStorage.countdownTicks = 4;
        break;
    case 5:
        x3_messageShowEntry(0x1AD, MESSAGE_KIND_HELP_RESULT, 16, 64, -1, -1, 0, 0, 1.0f, 5, 0x802F4F5F);
        x3_gScreenModeControlStorage.countdownTicks = 5;
        break;
    case 6:
        x3_messageShowEntry(0x1AE, MESSAGE_KIND_HELP_RESULT, 16, 64, -1, -1, 0, 0, 1.0f, 5, 0x802F4F5F);
        x3_gScreenModeControlStorage.countdownTicks = 6;
        break;
    case 7:
        x3_messageShowEntry(0x1AF, MESSAGE_KIND_HELP_RESULT, 16, 64, -1, -1, 0, 0, 1.0f, 5, 0x802F4F5F);
        x3_gScreenModeControlStorage.countdownTicks = 7;
        break;
    case 8:
        x3_messageShowEntry(0x1B0, MESSAGE_KIND_HELP_RESULT, 16, 64, -1, -1, 0, 0, 1.0f, 5, 0x802F4F5F);
        x3_gScreenModeControlStorage.countdownTicks = 8;
        break;
    }
    if (menuChoice >= -1) {
        if (menuChoice == -1) {
            x3_messageCloseKind(MESSAGE_KIND_HELP_TITLE);
        }
        x3_messageCloseKind(MESSAGE_KIND_HELP_ENTRY);
        x3_messageCloseKind(MESSAGE_KIND_HELP_POPUP);
    }
}

/* .data: the wave colour patterns (one s16 red, green, blue triple each) and the character select colours. */
s16 x3_gWaveColorPatterns[8][3] = {{128, 64, 64},  {64, 128, 64},  {64, 64, 128}, {128, 128, 64},
                                   {128, 64, 128}, {64, 128, 128}, {128, 96, 64}, {96, 128, 64}};
int x3_gCharacterSelectColors[4] = {0x803F3F7F, 0x807F3F3F, 0x803F7F3F, 0x807F3F7F};
