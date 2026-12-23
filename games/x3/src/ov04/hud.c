/*
 * OV04 original TU 8: 0x00a98450..0x00a9a2a0 (26 functions)
 */
#include "common.h"
#include <string.h>
#include "x3_draw.h"
#include "main/xgl_2.h"
#include "main/cur_matrix_asm.h"
#include "ov04/board.h"
#include "ov04/placed_record.h"
#include "ov04/get.h"
#include "ov04/libc.h"
#include "ov04/hud.h"
#include "ov04/transform_pool.h"
#include "ov04/minigame_main.h"
#include "ov04/actor.h"
#include "main/pxy_packet_state.h"
#include "main/xgl_thread.h"
#include "ov04/main_calls.h"
#include "zohar/zlog.h"
#include "zohar/zstep.h"

/* Text placement: the width of the record coordinate space (text centres on it), and the default-position sentinels
   of the text table (below TEXT_DEFAULT_POSITION_MIN there is no default position). */
#define RECORD_SPACE_WIDTH 512
#define TEXT_DEFAULT_POSITION_MIN -1022
#define TEXT_DEFAULT_POSITION_CENTRED -2048

/* Glyph kinds of the text records. Set 0 holds digits 0..9 from GLYPH_KIND_DIGIT_ZERO_SET0; set 1 holds digits from
   GLYPH_KIND_DIGIT_ZERO_SET1. A letter is its ASCII code minus GLYPH_LETTER_ASCII_OFFSET. */
#define GLYPH_KIND_DIGIT_ZERO_SET0 36
#define GLYPH_KIND_DIGIT_ZERO_SET1 55
#define GLYPH_LETTER_ASCII_OFFSET 55
#define GLYPH_KIND_COLON_SET0 48
#define GLYPH_KIND_COLON_SET1 65
#define GLYPH_KIND_MINUS 46
#define GLYPH_KIND_SLASH 47
#define GLYPH_KIND_PERIOD 49
#define GLYPH_KIND_EXCLAMATION 50
#define GLYPH_KIND_QUESTION 51
#define GLYPH_KIND_LEFT_PAREN 52
#define GLYPH_KIND_RIGHT_PAREN 53
#define GLYPH_KIND_GREATER 54
#define GLYPH_KIND_PLUS 66
#define GLYPH_KIND_ASTERISK 72

/* Placed records of the HUD: the counter line "stock>progress/quota" (107 and up), the progress digits in it
   (110..113), and the timer line "* MM:SS:HH" from record 117. */
#define RECORD_STOCK_TENS 107
#define RECORD_STOCK_ONES 108
#define RECORD_PROGRESS_THOUSANDS 110
#define RECORD_PROGRESS_HUNDREDS 111
#define RECORD_PROGRESS_TENS 112
#define RECORD_PROGRESS_ONES 113
#define PROGRESS_DIGIT_COUNT 4
#define RECORD_TIMER_TEXT 117
#define RECORD_TIMER_MINUTES_TENS 118
#define RECORD_TIMER_MINUTES_ONES 119
#define RECORD_TIMER_SECONDS_TENS 121
#define RECORD_TIMER_SECONDS_ONES 122
#define RECORD_TIMER_HUNDREDTHS_TENS 124
#define RECORD_TIMER_HUNDREDTHS_ONES 125

/* Combo texts: the count record of combo slot 0 (slot = count, up to COMBO_SLOT_LAST), the message record, and the
   bonus "+NN" record. */
#define RECORD_COMBO_COUNT_BASE 84
#define RECORD_COMBO_MESSAGE 91
#define RECORD_COMBO_BONUS_TEXT 102
#define COMBO_MIN_COUNT 2
#define COMBO_SLOT_COUNT 10
#define COMBO_SLOT_LAST 9
#define COMBO_BONUS_TEXT_SIZE 4
#define COMBO_LINE_SPACING 38

/* Text entries of the combo messages (combo count N -> TEXT_COMBO_MESSAGE_N) and of the progress milestones. */
#define TEXT_COMBO_MESSAGE_2 0x382
#define TEXT_COMBO_MESSAGE_3 0x383
#define TEXT_COMBO_MESSAGE_4 0x384
#define TEXT_COMBO_MESSAGE_5 0x385
#define TEXT_COMBO_MESSAGE_6 0x386
#define TEXT_COMBO_MESSAGE_7 0x387
#define TEXT_COMBO_MESSAGE_8 0x388
#define TEXT_PROGRESS_MILESTONE_100 0x23E
#define TEXT_PROGRESS_MILESTONE_200 0x23F
#define TEXT_PROGRESS_MILESTONE_300 0x240
#define TEXT_PROGRESS_MILESTONE_400 0x241
#define TEXT_PROGRESS_MILESTONE_500 0x242
#define TEXT_PROGRESS_MILESTONE_600 0x243
#define TEXT_PROGRESS_MILESTONE_700 0x244
#define TEXT_PROGRESS_MILESTONE_800 0x245
#define TEXT_PROGRESS_MILESTONE_900 0x246
#define TEXT_PROGRESS_MILESTONE_1000 0x247
#define TEXT_PROGRESS_MILESTONE_3000 0x248
#define TEXT_PROGRESS_MILESTONE_5000 0x249
#define TEXT_PROGRESS_MILESTONE_9999 0x24A

/* Play timer: 30 frames per second, 60 seconds per minute. */
#define TIMER_FRAMES_PER_SECOND 30
#define TIMER_FRAMES_PER_MINUTE 1800

/* Background grid: 22x22 cells (rows and columns 0..21), the interior loops stop at BACKGROUND_GRID_LAST. */
#define BACKGROUND_GRID_SIZE 22
#define BACKGROUND_GRID_LAST 21
#define BACKGROUND_DELAY_MAX 59
#define BACKGROUND_IMPULSE_KERNEL_SIZE 5
#define BACKGROUND_IMPULSE_RADIUS 2

/* Clears the 126 placed records of gPlacedRecordTable: kind -1 (no sprite), position 0, depth 0, fadeFrames -1. */
void x3_initPlacedRecordTable(void) {
    s32 recordNumber;

    for (recordNumber = 0; recordNumber < PLACED_RECORD_COUNT; recordNumber++) {
        x3_gPlacedRecordTable[recordNumber].kind = -1;
        x3_gPlacedRecordTable[recordNumber].currentX = x3_gPlacedRecordTable[recordNumber].currentY = 0.0f;
        x3_gPlacedRecordTable[recordNumber].depth = 0;
        x3_gPlacedRecordTable[recordNumber].fadeFrames = -1;
    }
    x3_placedRecordSnapResetAll();
}

/* Sets up placed record `recordNumber` as a sprite of `kind` at (x, y): uniform scale, colour 128 fading at speed 1,
   no fade-out, alive for `lifetime` frames. */
void x3_placedRecordSetup(s16 recordNumber, s16 spriteKind, s16 x, s16 y, f32 scale, u8 alpha, s16 lifetime) {
    PlacedRecord *placedRecord = &x3_gPlacedRecordTable[recordNumber];

    x3_placedRecordSnapInvalidate(recordNumber);
    placedRecord->kind = spriteKind;
    placedRecord->targetX = x;
    placedRecord->targetY = y;
    placedRecord->currentX = x;
    placedRecord->currentY = y;
    placedRecord->speedX = 2.0f;
    placedRecord->speedY = 2.0f;
    placedRecord->alpha = (int)(placedRecord->targetAlpha = alpha);
    placedRecord->alphaSpeed = 2.0f;
    placedRecord->targetPulseScale = scale;
    placedRecord->pulseScale = scale;
    placedRecord->pulseScaleSpeed = 2.0f;
    placedRecord->color.vector.x = placedRecord->color.vector.y = placedRecord->color.vector.z =
        placedRecord->color.vector.w = 128.0f;
    placedRecord->targetColor.vector.x = placedRecord->targetColor.vector.y = placedRecord->targetColor.vector.z =
        placedRecord->targetColor.vector.w = 128.0f;
    placedRecord->colorSpeed.vector.x = placedRecord->colorSpeed.vector.y = placedRecord->colorSpeed.vector.z =
        placedRecord->colorSpeed.vector.w = 1.0f;
    placedRecord->fadeFrames = -1;
    placedRecord->lifetime = lifetime;
    placedRecord->depth = 0;
}

/* Sets the target position of placed record `recordNumber` and the speeds at which it approaches it. */
void x3_placedRecordSetTarget(s16 recordNumber, s16 targetX, s16 targetY, f32 speedX, f32 speedY) {
    PlacedRecord *placedRecord;

    placedRecord = &x3_gPlacedRecordTable[recordNumber];
    placedRecord->targetX = targetX;
    placedRecord->targetY = targetY;
    placedRecord->speedX = speedX;
    placedRecord->speedY = speedY;
}

/* Sets the target pulse scale of placed record `recordNumber` and its approach speed. */
void x3_placedRecordSetScale(s16 recordNumber, f32 targetScale, f32 speed) {
    PlacedRecord *placedRecord;

    placedRecord = &x3_gPlacedRecordTable[recordNumber];
    placedRecord->targetPulseScale = targetScale;
    placedRecord->pulseScaleSpeed = speed;
}

/* Sets the target alpha of placed record `recordNumber` and its approach speed. */
void x3_placedRecordSetAlpha(s16 recordNumber, f32 targetAlpha, f32 speed) {
    PlacedRecord *placedRecord;

    placedRecord = &x3_gPlacedRecordTable[recordNumber];
    placedRecord->targetAlpha = targetAlpha;
    placedRecord->alphaSpeed = speed;
}

/* Sets the target colour of placed record `recordNumber`. Speed 0 sets the current colour at once; any other speed
   lets it approach the target. */
void x3_placedRecordSetColor(s16 recordNumber, f32 red, f32 green, f32 blue, f32 alpha, f32 speed) {
    PlacedRecord *placedRecord = &x3_gPlacedRecordTable[recordNumber];

    if (speed == 0.0f) {
        placedRecord->targetColor.vector.x = red;
        placedRecord->targetColor.vector.y = green;
        placedRecord->targetColor.vector.z = blue;
        placedRecord->targetColor.vector.w = alpha;
        placedRecord->color.vector.x = red;
        placedRecord->color.vector.y = green;
        placedRecord->color.vector.z = blue;
        placedRecord->color.vector.w = alpha;
    } else {
        placedRecord->targetColor.vector.x = red;
        placedRecord->targetColor.vector.y = green;
        placedRecord->targetColor.vector.z = blue;
        placedRecord->targetColor.vector.w = alpha;
        placedRecord->colorSpeed.vector.w = speed;
        placedRecord->colorSpeed.vector.z = speed;
        placedRecord->colorSpeed.vector.y = speed;
        placedRecord->colorSpeed.vector.x = speed;
    }
}

/* Empties the records first..last (inclusive): kind -1, no sprite. */
void x3_placedRecordClearRange(s16 firstSprite, s16 lastSprite) {
    s32 i;

    for (i = firstSprite; i <= lastSprite; i++) {
        x3_gPlacedRecordTable[i].kind = -1;
    }
    x3_placedRecordSnapInvalidateRange(firstSprite, lastSprite);
}

/* Starts an 8-frame fade-out on each record first..last (inclusive) that has a sprite. */
void x3_placedRecordFadeOutRange(s16 firstSprite, s16 lastSprite) {
    s32 i;

    for (i = firstSprite; i <= lastSprite; i++) {
        if (x3_gPlacedRecordTable[i].kind != -1) {
            x3_gPlacedRecordTable[i].fadeFrames = PLACED_RECORD_FADE_FRAMES;
        }
    }
}

/* PORT: logs once for each character that a text of the sprites holds and x3_gRecordImages has no sprite for. */
static void missing_sprite_report(const char *text, unsigned char character) {
    static u8 reported[256];

    if (!reported[character]) {
        reported[character] = 1;
        zlog_write(zlog_channel("x3.puzzle"), ZLOG_WARN,
                   "no sprite for the character 0x%02x in \"%s\": its place stays empty", character, text);
    }
}

/* Shows text as one record per glyph (A-Z, digits and a few signs; a space only advances x), each flying in from a
   random position. glyphSet 0 and any other value pick the two digit and colon glyph sets.
   PORT: a mod can write any text here, so a small ASCII letter takes the sprite of its capital, a character without a
   sprite is logged and only advances x (the original exits), and the text ends with the last record of the table. */
void x3_recordTextShow(char *text, s16 glyphRecord, s16 x, s16 y, s16 glyphWidth, f32 glyphScale, signed char glyphSet,
                       s16 lifetimeFrames) {
    s16 digitBase;
    s32 colonKind;
    s32 i;
    s16 glyphKind;
    s16 randomX;
    s16 randomY;

    if (glyphSet == 0) {
        digitBase = GLYPH_KIND_DIGIT_ZERO_SET0;
        colonKind = GLYPH_KIND_COLON_SET0;
    } else {
        digitBase = GLYPH_KIND_DIGIT_ZERO_SET1;
        colonKind = GLYPH_KIND_COLON_SET1;
    }
    for (i = 0; i < strlen(text); i++) {
        /* kept: an if/else-if chain of the same tests emits other code. */
        do {
            if (text[i] >= 'A' && text[i] <= 'Z') {
                glyphKind = text[i] - GLYPH_LETTER_ASCII_OFFSET;
                break;
            }
            if (text[i] >= 'a' && text[i] <= 'z') {
                glyphKind = text[i] - 'a' + 'A' - GLYPH_LETTER_ASCII_OFFSET;
                break;
            }
            if (text[i] >= '0' && text[i] <= '9') {
                glyphKind = digitBase + text[i] - '0';
                break;
            }
            if (text[i] == '/') {
                glyphKind = GLYPH_KIND_SLASH;
                break;
            }
            if (text[i] == ':') {
                glyphKind = colonKind;
                break;
            }
            if (text[i] == '.') {
                glyphKind = GLYPH_KIND_PERIOD;
                break;
            }
            if (text[i] == '!') {
                glyphKind = GLYPH_KIND_EXCLAMATION;
                break;
            }
            if (text[i] == '?') {
                glyphKind = GLYPH_KIND_QUESTION;
                break;
            }
            if (text[i] == '(') {
                glyphKind = GLYPH_KIND_LEFT_PAREN;
                break;
            }
            if (text[i] == ')') {
                glyphKind = GLYPH_KIND_RIGHT_PAREN;
                break;
            }
            if (text[i] == '>') {
                glyphKind = GLYPH_KIND_GREATER;
                break;
            }
            if (text[i] == '-') {
                glyphKind = GLYPH_KIND_MINUS;
                break;
            }
            if (text[i] == '+') {
                glyphKind = GLYPH_KIND_PLUS;
                break;
            }
            if (text[i] == '*') {
                glyphKind = GLYPH_KIND_ASTERISK;
                break;
            }
            if (text[i] == ' ') {
                glyphKind = -1;
                break;
            }
            missing_sprite_report(text, (unsigned char)text[i]);
            glyphKind = -1;
        } while (0);
        if (glyphKind != -1) {
            if (glyphRecord >= PLACED_RECORD_COUNT) {
                zlog_write(zlog_channel("x3.puzzle"), ZLOG_WARN, "no record left for the end of \"%s\"", text);
                return;
            }
            randomX = x3_Get_Rnd(0, RECORD_SPACE_WIDTH);
            randomY = x3_Get_Rnd(0, 488);
            x3_placedRecordSetup(glyphRecord, glyphKind, randomX, randomY, 4.0f, 0, lifetimeFrames);
            x3_placedRecordSetTarget(glyphRecord, x, y, 8.0f, 8.0f);
            x3_placedRecordSetAlpha(glyphRecord, 128.0f, 8.0f);
            x3_placedRecordSetScale(glyphRecord++, glyphScale, 8.0f);
        }
        x += glyphWidth;
    }
}

/* recordTextShow for entry `entryId` of the text table, at the table's own position when it has one (-2048: centred).
 */
void x3_recordTextShowEntry(s16 entryId, s16 glyphRecord, s16 x, s16 y, s16 glyphWidth, f32 glyphScale,
                            signed char glyphSet, s16 lifetimeFrames) {
    s16 defaultX = x3_gTextDefaultX[entryId];
    s16 defaultY = x3_gTextDefaultY[entryId];
    char *entryText = TEXT_ENTRY(entryId);

    if (defaultX >= TEXT_DEFAULT_POSITION_MIN) {
        x = defaultX;
    }
    if (defaultY >= TEXT_DEFAULT_POSITION_MIN) {
        y = defaultY;
    }
    if (defaultX == TEXT_DEFAULT_POSITION_CENTRED) {
        x = (RECORD_SPACE_WIDTH - glyphWidth * (strlen(entryText) - 1)) / 2;
    }
    x3_recordTextShow(entryText, glyphRecord, x, y, glyphWidth, glyphScale, glyphSet, lifetimeFrames);
}

/* Shows the combo count (2 or more, capped at 9) at the projected position and, with showScore, the "+NN" text: the
   characters the combo has added to the stock so far. */
void x3_hudShowComboCount(s16 comboCount, Vector4 *position, signed char showScore) {
    extern const char x3_gComboBonusTemplate[8];
    extern const s16 x3_gComboLifeBonus[12];

    ScreenVector4 screen;
    char bonusText[COMBO_BONUS_TEXT_SIZE];
    s16 stockBonuses[COMBO_SLOT_COUNT];
    s16 comboRecord;
    s32 comboSlot;

    __builtin_memcpy(bonusText, x3_gComboBonusTemplate, sizeof(bonusText));
    __builtin_memcpy(stockBonuses, x3_gComboLifeBonus, sizeof(stockBonuses));
    if (comboCount < COMBO_MIN_COUNT) {
        return;
    }
    comboSlot = comboCount < COMBO_SLOT_COUNT ? comboCount : COMBO_SLOT_LAST;
    x3_boardProjectToScreen(position, &screen);
    comboRecord = comboSlot + RECORD_COMBO_COUNT_BASE;
    x3_placedRecordSetup(comboRecord, comboSlot + GLYPH_KIND_DIGIT_ZERO_SET0, screen.x, screen.y, 4.0f, 0,
                         comboSlot * 15 + 60);
    x3_placedRecordSetTarget(comboRecord, 480, comboSlot * COMBO_LINE_SPACING, 8.0f, 8.0f);
    x3_placedRecordSetAlpha(comboRecord, 128.0f, 8.0f);
    x3_placedRecordSetScale(comboRecord, 1.0f, 8.0f);
    if (showScore != 0) {
        bonusText[1] = stockBonuses[comboSlot] / 10 + '0';
        bonusText[2] = stockBonuses[comboSlot] % 10 + '0';
        x3_recordTextShow(bonusText, RECORD_COMBO_BONUS_TEXT, 32, 56, 12, 1.0f, 1, 90);
    }
}

const char x3_gComboBonusTemplate[8] = "+00";

const s16 x3_gComboLifeBonus[12] = {
    0, 0, 1, 3, 6, 10, 15, 21, 28, 36, 0, 0,
};

/* Shows the message of the combo that just ended (combo count 2..8, texts 0x382..0x388), then clears the combo timer
   and the combo count. */
void x3_hudShowComboMessage(void) {
    s16 messageY = x3_gScreenModeControlStorage.comboCount * COMBO_LINE_SPACING + COMBO_LINE_SPACING;

    switch (x3_gScreenModeControlStorage.comboCount) {
    case 2: x3_recordTextShowEntry(TEXT_COMBO_MESSAGE_2, RECORD_COMBO_MESSAGE, 384, messageY, 31, 1.0f, 0, 120); break;
    case 3: x3_recordTextShowEntry(TEXT_COMBO_MESSAGE_3, RECORD_COMBO_MESSAGE, 352, messageY, 31, 1.0f, 0, 120); break;
    case 4: x3_recordTextShowEntry(TEXT_COMBO_MESSAGE_4, RECORD_COMBO_MESSAGE, 352, messageY, 31, 1.0f, 0, 120); break;
    case 5: x3_recordTextShowEntry(TEXT_COMBO_MESSAGE_5, RECORD_COMBO_MESSAGE, 320, messageY, 31, 1.0f, 0, 120); break;
    case 6: x3_recordTextShowEntry(TEXT_COMBO_MESSAGE_6, RECORD_COMBO_MESSAGE, 256, messageY, 31, 1.0f, 0, 120); break;
    case 7: x3_recordTextShowEntry(TEXT_COMBO_MESSAGE_7, RECORD_COMBO_MESSAGE, 192, messageY, 31, 1.0f, 0, 120); break;
    case 8: x3_recordTextShowEntry(TEXT_COMBO_MESSAGE_8, RECORD_COMBO_MESSAGE, 160, messageY, 31, 1.0f, 0, 120); break;
    }
    x3_gScreenModeControlStorage.comboTimer = -1;
    x3_gScreenModeControlStorage.comboCount = 0;
}

/* Shows the counter line "characterStock>progressCount/quota" as text from record 107 and the timer line from
   record 117, then moves the records 110, 111 and 112..116 to their places. The progress digits of the initial string
   are written twice, the second pair over the tens and ones positions of the first (invisible: the progress is 0). */
void x3_hudDrawCounters(void) {
    char counterText[] = "00>0000/00";
    char timerText[] = "* 00:00:00";
    s32 i;
    s32 x = 152;

    counterText[0] = x3_gScreenModeControlStorage.characterStock / 10 + '0';
    counterText[1] = x3_gScreenModeControlStorage.characterStock % 10 + '0';
    counterText[3] = x3_gScreenModeControlStorage.progressCount / 10 + '0';
    counterText[4] = x3_gScreenModeControlStorage.progressCount % 10 + '0';
    counterText[5] = x3_gScreenModeControlStorage.progressCount / 10 + '0';
    counterText[6] = x3_gScreenModeControlStorage.progressCount % 10 + '0';
    counterText[8] = x3_gScreenModeControlStorage.quota / 10 + '0';
    counterText[9] = x3_gScreenModeControlStorage.quota % 10 + '0';
    timerText[2] = '0';
    timerText[3] = '0';
    timerText[5] = '0';
    timerText[6] = '0';
    timerText[8] = '0';
    timerText[9] = '0';
    x3_recordTextShow(counterText, RECORD_STOCK_TENS, 28, 28, 31, 1.0f, 0, -1);
    x3_recordTextShow(timerText, RECORD_TIMER_TEXT, 316, 30, 13, 1.0f, 1, -1);
    x3_gPlacedRecordTable[RECORD_TIMER_TEXT].targetX += 4.0f;
    x3_placedRecordSetScale(RECORD_PROGRESS_THOUSANDS, 0.5f, 4.0f);
    x3_placedRecordSetScale(RECORD_PROGRESS_HUNDREDS, 0.5f, 4.0f);
    x3_placedRecordSetTarget(RECORD_PROGRESS_THOUSANDS, 112, 20, 4.0f, 4.0f);
    x3_placedRecordSetTarget(RECORD_PROGRESS_HUNDREDS, 128, 20, 4.0f, 4.0f);
    for (i = 0; i < 5; i++, x += 31) {
        x3_placedRecordSetTarget(i + RECORD_PROGRESS_TENS, x, 28, 4.0f, 4.0f);
    }
}

/* Adds change to the character stock shown at the left of the counter line (0..99, records 107 and 108): the digits
   flash red when it falls and green when it rises, then approach grey (128). */
void x3_hudChangeCharacterStock(s16 change) {
    if (change == 0) {
        return;
    }
    x3_gScreenModeControlStorage.characterStock =
        x3_intMaxCapped(x3_gScreenModeControlStorage.characterStock + change, 0, CHARACTER_STOCK_MAX);
    if (change < 0) {
        x3_placedRecordSetColor(RECORD_STOCK_TENS, 192.0f, 32.0f, 32.0f, 128.0f, 0.0f);
        x3_placedRecordSetColor(RECORD_STOCK_ONES, 192.0f, 32.0f, 32.0f, 128.0f, 0.0f);
        x3_placedRecordSetColor(RECORD_STOCK_TENS, 128.0f, 128.0f, 128.0f, 128.0f, 4.0f);
        x3_placedRecordSetColor(RECORD_STOCK_ONES, 128.0f, 128.0f, 128.0f, 128.0f, 4.0f);
    } else {
        x3_placedRecordSetColor(RECORD_STOCK_TENS, 32.0f, 192.0f, 32.0f, 128.0f, 0.0f);
        x3_placedRecordSetColor(RECORD_STOCK_ONES, 32.0f, 192.0f, 32.0f, 128.0f, 0.0f);
        x3_placedRecordSetColor(RECORD_STOCK_TENS, 128.0f, 128.0f, 128.0f, 128.0f, 4.0f);
        x3_placedRecordSetColor(RECORD_STOCK_ONES, 128.0f, 128.0f, 128.0f, 128.0f, 4.0f);
    }
    x3_gPlacedRecordTable[RECORD_STOCK_TENS].kind =
        x3_gScreenModeControlStorage.characterStock / 10 + GLYPH_KIND_DIGIT_ZERO_SET0;
    x3_gPlacedRecordTable[RECORD_STOCK_ONES].kind =
        x3_gScreenModeControlStorage.characterStock % 10 + GLYPH_KIND_DIGIT_ZERO_SET0;
}

/* Adds change to progressCount (capped at 9999) on screen modes 9 and 21 only. The four digit records 110..113
   flash blue, then approach grey, and each milestone (100, 200 .. 1000, 3000, 5000, 9999) adds its text entry to the
   message log. */
void x3_hudAddProgress(s16 change) {
    s16 previousProgress = x3_gScreenModeControlStorage.progressCount;
    s32 i;
    s16 digitRecord;

    if (x3_gScreenModeControlStorage.screenMode != 9 && x3_gScreenModeControlStorage.screenMode != 21) {
        return;
    }
    if (change <= 0) {
        return;
    }
    x3_gScreenModeControlStorage.progressCount = x3_intMaxCapped(previousProgress + change, 0, PROGRESS_MAX);
    if (previousProgress == x3_gScreenModeControlStorage.progressCount) {
        return;
    }
    for (i = 0; i < PROGRESS_DIGIT_COUNT; i++) {
        digitRecord = i + RECORD_PROGRESS_THOUSANDS;
        x3_placedRecordSetColor(digitRecord, 32.0f, 32.0f, 192.0f, 128.0f, 0.0f);
        x3_placedRecordSetColor(digitRecord, 128.0f, 128.0f, 128.0f, 128.0f, 4.0f);
    }
    x3_gPlacedRecordTable[RECORD_PROGRESS_THOUSANDS].kind =
        (x3_gScreenModeControlStorage.progressCount / 1000) % 10 + GLYPH_KIND_DIGIT_ZERO_SET0;
    x3_gPlacedRecordTable[RECORD_PROGRESS_HUNDREDS].kind =
        (x3_gScreenModeControlStorage.progressCount / 100) % 10 + GLYPH_KIND_DIGIT_ZERO_SET0;
    x3_gPlacedRecordTable[RECORD_PROGRESS_TENS].kind =
        (x3_gScreenModeControlStorage.progressCount / 10) % 10 + GLYPH_KIND_DIGIT_ZERO_SET0;
    x3_gPlacedRecordTable[RECORD_PROGRESS_ONES].kind =
        x3_gScreenModeControlStorage.progressCount % 10 + GLYPH_KIND_DIGIT_ZERO_SET0;
    switch (x3_gScreenModeControlStorage.progressCount) {
    case 100: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_100); break;
    case 200: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_200); break;
    case 300: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_300); break;
    case 400: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_400); break;
    case 500: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_500); break;
    case 600: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_600); break;
    case 700: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_700); break;
    case 800: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_800); break;
    case 900: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_900); break;
    case 1000: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_1000); break;
    case 3000: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_3000); break;
    case 5000: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_5000); break;
    case 9999: x3_messageLogAddEntry(TEXT_PROGRESS_MILESTONE_9999); break;
    }
}

/* Shows the play timer (elapsedFrames, capped at 27000 frames, 30 per second) as minutes, seconds and hundredths in
   records 118..125. */
void x3_hudUpdateTimer(void) {
    s16 minutes;
    s16 remainder[2]; /* kept: separate seconds and hundredths variables emit other code. */

    x3_gScreenModeControlStorage.elapsedFrames =
        x3_intMaxCapped(x3_gScreenModeControlStorage.elapsedFrames, 0, TIMER_FRAMES_MAX);
    minutes = x3_gScreenModeControlStorage.elapsedFrames / TIMER_FRAMES_PER_MINUTE;
    remainder[0] = (x3_gScreenModeControlStorage.elapsedFrames / TIMER_FRAMES_PER_SECOND) % SECONDS_PER_MINUTE;
    remainder[1] = (int)((x3_gScreenModeControlStorage.elapsedFrames % TIMER_FRAMES_PER_SECOND) / 30.0f * 100.0f);
    x3_gPlacedRecordTable[RECORD_TIMER_MINUTES_TENS].kind = minutes / 10 + GLYPH_KIND_DIGIT_ZERO_SET1;
    x3_gPlacedRecordTable[RECORD_TIMER_MINUTES_ONES].kind = minutes % 10 + GLYPH_KIND_DIGIT_ZERO_SET1;
    x3_gPlacedRecordTable[RECORD_TIMER_SECONDS_TENS].kind = remainder[0] / 10 + GLYPH_KIND_DIGIT_ZERO_SET1;
    x3_gPlacedRecordTable[RECORD_TIMER_SECONDS_ONES].kind = remainder[0] % 10 + GLYPH_KIND_DIGIT_ZERO_SET1;
    x3_gPlacedRecordTable[RECORD_TIMER_HUNDREDTHS_TENS].kind = remainder[1] / 10 + GLYPH_KIND_DIGIT_ZERO_SET1;
    x3_gPlacedRecordTable[RECORD_TIMER_HUNDREDTHS_ONES].kind = remainder[1] % 10 + GLYPH_KIND_DIGIT_ZERO_SET1;
}

/* Adds points to score[player], capped at 10000, while mode bit 0x200000 is set. */
void x3_scoreAdd(s16 player, s16 points) {
    if (x3_gScreenModeControlStorage.modeBits & 0x200000) {
        x3_gScreenModeControlStorage.score[player] += points;
        if (x3_gScreenModeControlStorage.score[player] > SCORE_MAX) {
            x3_gScreenModeControlStorage.score[player] = SCORE_MAX;
        }
    }
}

extern f32 x3_gBackgroundNetVelocities[BACKGROUND_GRID_SIZE][BACKGROUND_GRID_SIZE];
extern s16 x3_gBackgroundNetCurrent;
extern f32 x3_gBackgroundNetHeights[2][BACKGROUND_GRID_SIZE][BACKGROUND_GRID_SIZE];
extern s16 x3_gBackgroundNetDelays[BACKGROUND_GRID_SIZE][BACKGROUND_GRID_SIZE];

/* PORT: previous and current logic-frame grid wave heights and colour for smooth 120+ fps grid rendering. */
static f32 sNetShownPrev[BACKGROUND_GRID_SIZE][BACKGROUND_GRID_SIZE];
static f32 sNetShownCur[BACKGROUND_GRID_SIZE][BACKGROUND_GRID_SIZE];
static uint64_t sNetDrawLogic = ~(uint64_t)0;
static f32 sNetColorPrev[4];
static uint64_t sNetColorLogic = ~(uint64_t)0;

/* Resets the background grid: both height planes 1.5, zero velocities, and a random start delay of 1..59 frames per
   cell (backgroundNetDraw skips a line until backgroundFrame reaches the delay of its cell). */
void x3_backgroundNetReset(void) {
    s32 row;
    s32 column;

    x3_gScreenModeControlStorage.backgroundEnabled = 1;
    x3_gScreenModeControlStorage.backgroundFrame = 0;
    x3_gBackgroundNetCurrent = 0;
    sNetDrawLogic = ~(uint64_t)0;
    for (row = 0; row < BACKGROUND_GRID_SIZE; row++) {
        for (column = 0; column < BACKGROUND_GRID_SIZE; column++) {
            x3_gBackgroundNetHeights[0][row][column] = 1.5f;
            x3_gBackgroundNetHeights[1][row][column] = 1.5f;
            sNetShownPrev[row][column] = 1.5f;
            sNetShownCur[row][column] = 1.5f;
            x3_gBackgroundNetVelocities[row][column] = 0;
            x3_gBackgroundNetDelays[row][column] = x3_Get_Rnd(1, BACKGROUND_DELAY_MAX);
        }
    }
}

extern f32 x3_gBackgroundWaveDamping;
extern f32 x3_gBackgroundWaveInertia;

/* One step of the wave on the 20x20 interior cells: each velocity is pulled by the height differences to its
   neighbours (diagonals at 1/sqrt 2) and damped, and the height moves by it into the other plane. */
void x3_backgroundNetUpdate(void) {
    s16 row;
    s16 column;
    s16 nextPlane = 1 - x3_gBackgroundNetCurrent;
    s16 currentPlane = x3_gBackgroundNetCurrent;

    for (row = 1; row < BACKGROUND_GRID_LAST; row++) {
        for (column = 1; column < BACKGROUND_GRID_LAST; column++) {
            f32 neighbourPull = 0.0f;
            f32 diagonalPull = 0.0f;
            f32 neighbourWeight = 6.8284273f;

            diagonalPull += x3_gBackgroundNetHeights[currentPlane][row + 1][column + 1] -
                            x3_gBackgroundNetHeights[currentPlane][row][column];
            diagonalPull += x3_gBackgroundNetHeights[currentPlane][row - 1][column + 1] -
                            x3_gBackgroundNetHeights[currentPlane][row][column];
            diagonalPull += x3_gBackgroundNetHeights[currentPlane][row + 1][column - 1] -
                            x3_gBackgroundNetHeights[currentPlane][row][column];
            diagonalPull += x3_gBackgroundNetHeights[currentPlane][row - 1][column - 1] -
                            x3_gBackgroundNetHeights[currentPlane][row][column];
            neighbourPull += diagonalPull * 0.70710677f;
            neighbourPull += x3_gBackgroundNetHeights[currentPlane][row + 1][column] -
                             x3_gBackgroundNetHeights[currentPlane][row][column];
            neighbourPull += x3_gBackgroundNetHeights[currentPlane][row - 1][column] -
                             x3_gBackgroundNetHeights[currentPlane][row][column];
            neighbourPull += x3_gBackgroundNetHeights[currentPlane][row][column + 1] -
                             x3_gBackgroundNetHeights[currentPlane][row][column];
            neighbourPull += x3_gBackgroundNetHeights[currentPlane][row][column - 1] -
                             x3_gBackgroundNetHeights[currentPlane][row][column];
            neighbourWeight *= x3_gBackgroundWaveInertia;
            x3_gBackgroundNetVelocities[row][column] += zgs_console_div(neighbourPull, neighbourWeight);
            x3_gBackgroundNetVelocities[row][column] *= x3_gBackgroundWaveDamping;
            x3_gBackgroundNetHeights[nextPlane][row][column] =
                x3_gBackgroundNetHeights[currentPlane][row][column] + x3_gBackgroundNetVelocities[row][column];
        }
    }
    x3_gBackgroundNetCurrent = 1 - x3_gBackgroundNetCurrent;
}

extern f32 x3_gBackgroundNetImpulseKernel[BACKGROUND_IMPULSE_KERNEL_SIZE][BACKGROUND_IMPULSE_KERNEL_SIZE];

/* Pushes the 5x5 cells around (row, column) by strength times the kernel gBackgroundNetImpulseKernel, inside the 22x22
 * grid. */
void x3_backgroundNetImpulse(s16 row, s16 column, f32 strength) {
    s16 i;
    s16 j;

    for (i = row - BACKGROUND_IMPULSE_RADIUS; i <= row + BACKGROUND_IMPULSE_RADIUS; i++) {
        for (j = column - BACKGROUND_IMPULSE_RADIUS; j <= column + BACKGROUND_IMPULSE_RADIUS; j++) {
            if (i >= 0 && i < BACKGROUND_GRID_SIZE && j >= 0 && j < BACKGROUND_GRID_SIZE) {
                x3_gBackgroundNetVelocities[i][j] +=
                    strength * x3_gBackgroundNetImpulseKernel[i - row + BACKGROUND_IMPULSE_RADIUS]
                                                             [j - column + BACKGROUND_IMPULSE_RADIUS];
            }
        }
    }
}

/* Draws the lines of the background grid: from each cell to the next row and to the next column, each once the delay
   of that neighbour has passed backgroundFrame. */
void x3_backgroundNetDraw(void) {
    const int stepping = zstep_active();
    const uint64_t logic = x3_xglStepLogicFrame();
    const int interp = stepping && x3_StepShown < 1.0f;
    const f32 r = x3_StepShown;
    Vector4 lineStart;
    Vector4 lineEnd;
    LineColor color;
    s32 row;
    s32 column;

    if (!x3_StepDrawRun && stepping && sNetDrawLogic != logic) {
        if (sNetDrawLogic == ~(uint64_t)0 || sNetDrawLogic + 1 != logic) {
            memcpy(sNetShownPrev, x3_gBackgroundNetHeights[x3_gBackgroundNetCurrent], sizeof(sNetShownPrev));
        } else {
            memcpy(sNetShownPrev, sNetShownCur, sizeof(sNetShownPrev));
        }
        memcpy(sNetShownCur, x3_gBackgroundNetHeights[x3_gBackgroundNetCurrent], sizeof(sNetShownCur));
        sNetDrawLogic = logic;
    }
    if (interp && sNetColorLogic == logic) {
        color.red = (int)(sNetColorPrev[0] + (x3_gBackgroundNetColor[0] - sNetColorPrev[0]) * r);
        color.green = (int)(sNetColorPrev[1] + (x3_gBackgroundNetColor[1] - sNetColorPrev[1]) * r);
        color.blue = (int)(sNetColorPrev[2] + (x3_gBackgroundNetColor[2] - sNetColorPrev[2]) * r);
        color.alpha = (int)(sNetColorPrev[3] + (x3_gBackgroundNetColor[3] - sNetColorPrev[3]) * r);
    } else {
        color.red = (int)x3_gBackgroundNetColor[0];
        color.green = (int)x3_gBackgroundNetColor[1];
        color.blue = (int)x3_gBackgroundNetColor[2];
        color.alpha = (int)x3_gBackgroundNetColor[3];
    }
    for (row = 0; row < BACKGROUND_GRID_SIZE; row++) {
        for (column = 0; column < BACKGROUND_GRID_SIZE; column++) {
            const f32 startY =
                (interp && sNetDrawLogic == logic)
                    ? sNetShownPrev[row][column] + (sNetShownCur[row][column] - sNetShownPrev[row][column]) * r
                    : (stepping && sNetDrawLogic == logic ? sNetShownCur[row][column]
                                                          : x3_gBackgroundNetHeights[x3_gBackgroundNetCurrent][row][column]);

            if (row != BACKGROUND_GRID_LAST &&
                x3_gScreenModeControlStorage.backgroundFrame >= x3_gBackgroundNetDelays[row + 1][column]) {
                const f32 endY =
                    (interp && sNetDrawLogic == logic)
                        ? sNetShownPrev[row + 1][column] +
                              (sNetShownCur[row + 1][column] - sNetShownPrev[row + 1][column]) * r
                        : (stepping && sNetDrawLogic == logic
                               ? sNetShownCur[row + 1][column]
                               : x3_gBackgroundNetHeights[x3_gBackgroundNetCurrent][row + 1][column]);

                lineStart.x = x3_gScreenModeControlStorage.boardOrigin.vector.x + row - 1.0f;
                lineEnd.z = x3_gScreenModeControlStorage.boardOrigin.vector.z + column - 1.0f;
                lineStart.z = x3_gScreenModeControlStorage.boardOrigin.vector.z + column - 1.0f;
                lineEnd.x = x3_gScreenModeControlStorage.boardOrigin.vector.x + row - 1.0f + 1.0f;
                lineStart.y = startY;
                lineEnd.y = endY;
                x3_worldLineDraw(&lineStart, &lineEnd, &color);
            }
            if (column != BACKGROUND_GRID_LAST &&
                x3_gScreenModeControlStorage.backgroundFrame >= x3_gBackgroundNetDelays[row][column + 1]) {
                const f32 endY =
                    (interp && sNetDrawLogic == logic)
                        ? sNetShownPrev[row][column + 1] +
                              (sNetShownCur[row][column + 1] - sNetShownPrev[row][column + 1]) * r
                        : (stepping && sNetDrawLogic == logic
                               ? sNetShownCur[row][column + 1]
                               : x3_gBackgroundNetHeights[x3_gBackgroundNetCurrent][row][column + 1]);

                lineEnd.x = x3_gScreenModeControlStorage.boardOrigin.vector.x + row - 1.0f;
                lineStart.x = x3_gScreenModeControlStorage.boardOrigin.vector.x + row - 1.0f;
                lineStart.z = x3_gScreenModeControlStorage.boardOrigin.vector.z + column - 1.0f;
                lineEnd.z = lineStart.z + 1.0f;
                lineStart.y = startY;
                lineEnd.y = endY;
                x3_worldLineDraw(&lineStart, &lineEnd, &color);
            }
        }
    }
}

/* The colour of a line end as a vertex colour (red in the low byte), as the RGBAQ word of the original held it. */
static u32 worldLineColor(const LineColor *lineColor) {
    return ((u32)lineColor->red & 0xFF) | (((u32)lineColor->green & 0xFF) << 8) |
           (((u32)lineColor->blue & 0xFF) << 16) | (((u32)lineColor->alpha & 0xFF) << 24);
}

/* Projects both ends with the camera of studio 0 and queues the line for the direct queue group 4, played at the end
   of the frame. Returns without drawing when an end is clipped. The test is depth GEQUAL, depth is written and there is
   no blending (the alpha of the colour is not used). The original refused ends that were not 16-byte aligned and a
   start outside main memory (0x100000 to 0x1FB0000), a check that the vectors lie in the console's memory. Vectors on
   the host always do, so the check is gone. */
static void worldLineQueue(const Vector4 *lineStart, const Vector4 *lineEnd, u32 startColor, u32 endColor) {
    ScreenVector4 startScreen;
    ScreenVector4 endScreen;
    XglCamera *camera;
    ZrState state;
    X2DrawVertex ends[2];

    camera = x3_xglStudioSelectGetActiveCamera(0);
    x3__CurMatrixSet(&camera->volume[0].viewMatrix);
    x3__CurSetViewScaleTrans(&camera->screen.screenScale, &camera->screen.screenOffset);
    if (x3__CurRotTransPersClipScreen(&startScreen, lineStart) != 0 ||
        x3__CurRotTransPersClipScreen(&endScreen, lineEnd) != 0) {
        return;
    }
    x3_draw_state(&state);
    x3_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 2);
    x3_draw_depth_write(&state, 1);
    memset(ends, 0, sizeof(ends));
    ends[0].x = X3_DRAW_X(startScreen.x);
    ends[0].y = X3_DRAW_Y(startScreen.y);
    ends[0].z = (u32)startScreen.z & 0xFFFFFF;
    ends[0].rgba = startColor;
    ends[1].x = X3_DRAW_X(endScreen.x);
    ends[1].y = X3_DRAW_Y(endScreen.y);
    ends[1].z = (u32)endScreen.z & 0xFFFFFF;
    ends[1].rgba = endColor;
    x3_nmlModelDirectPrimitives(4, &state, X3_DRAW_LINE_STRIP, ends, 2, 0, 0);
}

/* Draws a line between two world positions in one colour. */
void x3_worldLineDraw(Vector4 *lineStart, Vector4 *lineEnd, LineColor *lineColor) {
    u32 color = worldLineColor(lineColor);

    worldLineQueue(lineStart, lineEnd, color, color);
}

/* As worldLineDraw, but the line is Gouraud-shaded from startColor to endColor. */
void x3_worldLineDrawGradient(Vector4 *lineStart, Vector4 *lineEnd, LineColor *startColor, LineColor *endColor) {
    worldLineQueue(lineStart, lineEnd, worldLineColor(startColor), worldLineColor(endColor));
}

/* Zeroes the two vectors at gBackgroundNetColor and gBackgroundNetColorTarget (backgroundNetColorTargetSet sets the
 * second), with w = 128. */
void x3_backgroundNetColorReset(void) {
    x3_gBackgroundNetColor[0] = 0.0f;
    x3_gBackgroundNetColor[1] = 0.0f;
    x3_gBackgroundNetColor[2] = 0.0f;
    x3_gBackgroundNetColorTarget[0] = 0.0f;
    x3_gBackgroundNetColorTarget[1] = 0.0f;
    x3_gBackgroundNetColorTarget[2] = 0.0f;
    x3_gBackgroundNetColor[3] = 128.0f;
    x3_gBackgroundNetColorTarget[3] = 128.0f;
    sNetColorPrev[0] = 0.0f;
    sNetColorPrev[1] = 0.0f;
    sNetColorPrev[2] = 0.0f;
    sNetColorPrev[3] = 128.0f;
    sNetColorLogic = ~(uint64_t)0;
}

/* PORT: latches the background grid colour before minigame_main approaches it on a logic frame. */
void x3_backgroundNetColorLatch(void) {
    sNetColorPrev[0] = x3_gBackgroundNetColor[0];
    sNetColorPrev[1] = x3_gBackgroundNetColor[1];
    sNetColorPrev[2] = x3_gBackgroundNetColor[2];
    sNetColorPrev[3] = x3_gBackgroundNetColor[3];
    sNetColorLogic = x3_xglStepLogicFrame();
}

/* Sets the target red, green and blue of the background grid colour (gBackgroundNetColorTarget). */
void x3_backgroundNetColorTargetSet(f32 x, f32 y, f32 z) {
    x3_gBackgroundNetColorTarget[0] = x;
    x3_gBackgroundNetColorTarget[1] = y;
    x3_gBackgroundNetColorTarget[2] = z;
}

extern s16 x3_gBackgroundColorPresets[][3];

/* Sets the target colour (gBackgroundNetColorTarget, see backgroundNetColorTargetSet) from entry `presetIndex` of the
 * preset table gBackgroundColorPresets. */
void x3_backgroundNetColorPresetSet(s16 presetIndex) {
    x3_gBackgroundNetColorTarget[0] = x3_gBackgroundColorPresets[presetIndex][0];
    x3_gBackgroundNetColorTarget[1] = x3_gBackgroundColorPresets[presetIndex][1];
    x3_gBackgroundNetColorTarget[2] = x3_gBackgroundColorPresets[presetIndex][2];
}

/* .data: the background grid and its wave constants, in address order. */
f32 x3_gBackgroundWaveDamping = 0.959999979f;
f32 x3_gBackgroundWaveInertia = 4.0f;
f32 x3_gBackgroundNetImpulseKernel[5][5] = {
    {0.0799999982f, 0.109999999f, 0.25f, 0.109999999f, 0.0799999982f},
    {0.109999999f, 0.349999994f, 0.5f, 0.349999994f, 0.109999999f},
    {0.25f, 0.5f, 1.0f, 0.5f, 0.25f},
    {0.109999999f, 0.349999994f, 0.5f, 0.349999994f, 0.109999999f},
    {0.0799999982f, 0.109999999f, 0.25f, 0.109999999f, 0.0799999982f},
};
s32 x3_gScratchpadSendValue[6] = {0, 0, 0, 0, 128, 0};
f32 x3_gBackgroundNetColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
f32 x3_gBackgroundNetColorTarget[4] = {0.0f, 0.0f, 0.0f, 0.0f};
f32 x3_gBackgroundNetHeights[2][BACKGROUND_GRID_SIZE][BACKGROUND_GRID_SIZE] = {0};
f32 x3_gBackgroundNetVelocities[BACKGROUND_GRID_SIZE][BACKGROUND_GRID_SIZE] = {0};
s16 x3_gBackgroundNetDelays[BACKGROUND_GRID_SIZE][BACKGROUND_GRID_SIZE] = {0};
s16 x3_gBackgroundNetCurrent = 0;
