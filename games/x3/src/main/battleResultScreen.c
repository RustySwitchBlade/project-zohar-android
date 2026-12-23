#include "common.h"
#include "main/menuStatusWindows.h"

#include "shared.h"
#include "main/battle_shared.h"
#include "main/partyRoster.h"
#include "main/padStatus.h"
#include "main/fontWidth.h"
#include "main/equipSkill.h"
#include "ov02/battle_unit_slots.h"
#include "main/gameLoopRuntime.h"
#include "main/keyGuide.h"
#include "main/mcSaveImage.h"
#include "main/systemMessageTable.h"
#include "main/fontQueue.h"
#include "main/memPool.h"
#include "x3_memory.h"
#include "ov02/battle_text.h"
#include "main/fontSprite.h"
#include "main/xglFontDraw.h"
#include "main/xglFontEscape.h"
#include "main/xglFontQueue.h"
#include "main/cameraShared.h"
#include "main/shardField.h"
#include "main/xgl_font.h"
#include "main/step_loop.h"
#include "main/xgl_thread.h"
#include "x3_cheats.h"
#include "x3_frame.h"


/* The scene state of the battle (the rewards of the fight, 0x6C bytes, sceneStateGet): experience, skill points, money,
 * the dropped items (1-based category plus item id) and the three bonus parts. Not a budget. */
typedef struct BattleSceneState {
    /* 0x00 */ s32 exp;
    /* 0x04 */ s32 skillPoints;
    /* 0x08 */ u32 money;
    /* 0x0C */ s32 recordCategory[10];
    /* 0x34 */ s32 recordItem[10];
    /* 0x5C */ s32 recordCount;
    /* 0x60 */ s32 bonusExp;
    /* 0x64 */ s32 bonusSkillPoints;
    /* 0x68 */ s32 bonusMoney;
} BattleSceneState;

/* State of the battle result screen (0x470 bytes at gBattleResultBlock): the pay-out of experience, skill points,
 * items and money to the rosters, one row per roster entry. */
typedef struct BattleResultBlock {
    /* 0x00 */ BattleSceneState *scene;
    /* 0x04 */ s32 reserveExp;
    /* 0x08 */ s32 reserveSkillPoints;
    /* 0x0C */ s32 reserveBonusExp;
    /* 0x10 */ s32 reserveBonusSkillPoints;
    /* 0x14 */ s32 pendingLevels[10];
    /* 0x3C */ s32 messageFade[10];
    /* 0x64 */ s32 levelTimer[10];
    /* 0x8C */ u8 *message[10];
    /* 0xB4 */ s32 drainStep;
    /* 0xB8 */ s32 pollCountdown;
    /* 0xBC */ u32 totalSeconds;
    /* 0xC0 */ s32 entryId[10];
    /* 0xE8 */ union {
        s32 activeEntryCount; /* kept in unions: their alias set decides the emitted order in battleResultRun */
    };
    /* 0xEC */ union {
        s32 entryCount;
    };
    /* 0xF0 */ u8 recordCount;
    /* 0xF1 */ u8 recordCategory[10];
    /* 0xFB */ u8 recordItem[10];
    /* 0x105 */ u8 recordAmount[10];
    /* 0x10F */ u8 mode;
    /* 0x110 */ u8 phase;
    /* 0x111 */ u8 unk_111;
    /* 0x112 */ u16 counter;
    /* 0x114 */ u8 fontAlpha[4];
    /* 0x118 */ u8 unk_118[8];
    /* 0x120 */ union {
        ShardFieldBlock init; /* as shardFieldInit and shardFieldRelease see it */
        ShardField update;    /* as shardFieldUpdate steps it */
    } flagBlock;
    /* 0x460 */ u16 gaugeValue;
    /* 0x462 */ u16 fadeValue;
    /* 0x464 */ u8 finishDelay;
    /* 0x465 */ u8 finished;
    /* 0x466 */ u8 unk_466[0xA];
} BattleResultBlock;

void x3_battleResultSetMode(s32 mode);

/* Allocates and zeroes the 0x470-byte state block gBattleResultBlock, sets its flag byte at 0x10F from bit 0 of
 * the argument and returns 1. Destroyed by battleResultBlockDestroy. */
s32 x3_battleResultBlockCreate(s32 blockFlagBits) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    void *stateBlockMemory;

    x3_inventoryMoneyAdd(0);
    x3_menuDrawListInit();
    x3_systemMessageTableEnable();
    /* The block holds pointers, so it is larger than the original 0x470 bytes. */
    stateBlockMemory = x3_memPoolAlloc(sizeof(BattleResultBlock));
    x3_gBattleResultBlock = stateBlockMemory;
    memset(stateBlockMemory, 0, sizeof(BattleResultBlock));
    x3_shardFieldInit(&x3_gBattleResultBlock->flagBlock.init);
    x3_keyGuideReset();
    if (blockFlagBits & 1) {
        x3_gBattleResultBlock->mode = 1U;
    } else {
        x3_gBattleResultBlock->mode = 0U;
    }
    x3_battleResultSetMode(x3_gBattleResultBlock->mode);
    return 1;
}


/* Releases the state block created by battleResultBlockCreate. */
void x3_battleResultBlockDestroy(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    x3_shardFieldRelease(&x3_gBattleResultBlock->flagBlock.init);
    x3_memPoolFree(x3_gBattleResultBlock);
    x3_gBattleResultBlock = 0;
}

void x3_xglFontPrintTitle(void);
void x3_xglFontPrintScaleEscape(s32 escapeArgument);
void x3_xglFontPrintShadowEffect(s32 red, s32 green, s32 blue);
void x3_xglFontSetColor(s32 red, s32 green, s32 blue);
void x3_xglFontPrintAlphaCommand(s32 alphaMode, s32 alphaIndex, s32 alpha);
s32 *x3_expRecordGet(s32 recordNumber);
extern char *x3_gFontEscapeBuffer;

/* Draws one row of the battle result list for entry `slot`: the message with its fade-in when the entry has
 * one, otherwise the record's counts, then the fade-out and the reserve or scene amounts (experience, skill points) for
 * the row. */
void x3_battleResultDrawRow(unsigned short baseX, s32 recordId, s32 rowIndex, s32 fade) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    extern char *x3_gFontEscapeBuffer;
    FontRect rect;
    s32 rectLeft;
    s32 rectMid;
    s32 rectRight;
    s32 rectEnd;
    s32 *record;
    s32 usesReserve;
    s32 glyph;
    s32 messageFade;
    s32 shade;
    const char *messageText;
    s32 amount;
    s32 gaugeRed;
    s32 gaugeGreen;
    s32 gaugeBlue;
    s32 gaugeHot;
    s32 fadeAlpha;

    record = x3_expRecordGet(recordId);
    usesReserve = rowIndex >= x3_gBattleResultBlock->activeEntryCount;

    rect.left = 0x8108;
    rect.right = 0x8F38;
    rect.bottom = baseX + 0x300;
    rect.top = baseX;
    x3_fontQueueColorState(0x73221E1D);
    x3_xglFontDrawBoxBlend(&rect, 2, 0, 0);
    rectLeft = -0x7EB8;
    rectMid = baseX + 0x40;
    rectRight = -0x70F8;
    rectEnd = 0x2C0 + baseX;
    rect.top = rectMid;
    rect.right = rectRight;
    rect.left = rectLeft;
    rect.bottom = rectEnd;
    x3_fontQueueRectTwoColors(&rect, 0x3A2827, 0x803A2827, 0x101);

    x3_xglFontPrintTitle();
    x3_xglFontPrintScaleEscape(13);
    x3_xglFontPrintShadowEffect(0, 0, 0);

    if (x3_gBattleResultBlock->message[rowIndex] != 0 && x3_gBattleResultBlock->message[rowIndex][0] != 0) {
        messageText =
            x3_battleCommandNameByKind(x3_gBattleResultBlock->message[rowIndex][0], x3_gBattleResultBlock->message[rowIndex][1]);
        glyph = 13;
        switch (x3_gBattleResultBlock->message[rowIndex][0]) {
        case 2: glyph = 12; break;
        case 3: glyph = 15; break;
        case 4: glyph = 14; break;
        case 1: break;
        }
        messageFade = x3_gBattleResultBlock->messageFade[rowIndex];
        if (messageFade >= 113) {
            shade = 128 - messageFade;
            x3_fontQueueColorState((((long long)(shade * 8)) << 24) | 0x808080);
            x3_fontDrawRectOfCell((((16 - shade) << 6) + 0x8188) & 0xFFF8, (baseX + 0x100) & 0xFFFF, glyph);
            return;
        }
        x3_fontQueueColorState(0x80808080);
        x3_fontDrawRectOfCell(0x8188, (baseX + 0x100) & 0xFFFF, glyph);
        if (x3_gBattleResultBlock->messageFade[rowIndex] > 64) {
            x3_xglFontPrintAlphaCommand(68, 0,
                                     0xFE & (-128 - ((((u8)x3_gBattleResultBlock->messageFade[rowIndex]) - 64) << 1)));
        }
        x3_xglFontSetColor(90, 91, 172);
        sprintf(x3_gFontEscapeBuffer, x3_messageTextGet(150), messageText);
        x3_xglFontPrintIndexed(315, ((baseX - 0x71F8) >> 4) + 15, x3_gFontEscapeBuffer);
        x3_xglFontPrintAlphaCommand(68, 0, 128);
        return;
    }

    if (x3_gBattleResultBlock->mode == 3) {
        x3_fontQueueColorState(0x73284680);
        x3_xglFontDrawStringScaled(0x81C8, (baseX + 0x110) & 0xFFFF, x3_messageTextGet(161), 16);
    } else {
        x3_fontQueueColorState(0x80545934);
        x3_xglFontDrawRightAligned16(0x8348, (baseX + 0x90) & 0xFFFF, x3_messageTextGet(64), 13);
        x3_xglFontDrawRightAligned16(0x8348, (baseX + 0x1D0) & 0xFFFF, x3_messageTextGet(63), 13);
        x3_fontQueueColorState(0x80626262);
        x3_xglFontDrawUnsignedNumber(0x8398, (baseX + 0x60) & 0xFFFF, record[0], 16);
        x3_xglFontDrawUnsignedNumber(0x8398, (baseX + 0x1A0) & 0xFFFF, record[2], 16);
    }

    if (fade != 0) {
        if (fade >= 60) {
            fadeAlpha = ((80 - fade) * 4) + 46;
            x3_fontQueueColorState(((long long)fadeAlpha << 8) | ((long long)fadeAlpha << 16) | 0x80000080);
        } else if (fade >= 20) {
            fadeAlpha = (fade * 2) + 6;
            x3_fontQueueColorState(((long long)fadeAlpha << 8) | ((long long)fadeAlpha << 16) | 0x80000080);
        } else {
            x3_fontQueueColorState(0x802E2E80);
        }
        x3_xglFontDrawStringScaled(0x8968, (baseX + 0x120) & 0xFFFF, x3_messageTextGet(151), 14);
        return;
    }

    if (usesReserve) {
        amount = x3_gBattleResultBlock->reserveExp - x3_gBattleResultBlock->reserveBonusExp;
    } else {
        amount = x3_gBattleResultBlock->scene->exp - x3_gBattleResultBlock->scene->bonusExp;
    }
    x3_xglFontSetColor(93, 123, 118);
    x3_xglFontPrintOutlineEffect(0, 0, 0, 2);
    if (x3_gBattleResultBlock->gaugeValue < 256) {
        gaugeBlue = ((((15 * x3_gBattleResultBlock->gaugeValue) >> 8) & 0xFF)) + 113;
        gaugeRed = x3_gBattleResultBlock->gaugeValue << 2;
        gaugeRed = gaugeRed + x3_gBattleResultBlock->gaugeValue;
        gaugeRed = gaugeRed << 4;
        gaugeRed = gaugeRed + x3_gBattleResultBlock->gaugeValue;
        gaugeRed = gaugeRed >> 8;
        gaugeRed = gaugeRed & 0xFF;
        gaugeRed = gaugeRed + 47;
        x3_fontQueueColorState(gaugeRed | 0x8000 | ((long long)gaugeBlue << 16) | 0x80000000);
        x3_xglFontSetColor(gaugeRed & 0xFF, 128, gaugeBlue & 0xFF);
    } else {
        gaugeHot = 384 - x3_gBattleResultBlock->gaugeValue;
        gaugeGreen = 70 + (((gaugeHot * 29) >> 6) & 0xFF);
        gaugeBlue = 40 + (((gaugeHot * 11) >> 4) & 0xFF);

        x3_fontQueueColorState(0x80000080 | ((long long)gaugeGreen << 8) | ((long long)gaugeBlue << 16));
        x3_xglFontSetColor(128, 0xFF & gaugeGreen, gaugeBlue & 0xFF);
    }
    if (x3_gBattleResultBlock->mode == 0) {
        x3_xglFontPrintIndexed(406, (((baseX - 0x71F8) >> 4)) + 6, "+");
        x3_xglFontPrintIndexed(406, (((baseX - 0x71F8) >> 4)) + 26, "+");
    }
    x3_xglFontDrawUnsignedNumber(0x8A18, (baseX + 0x60) & 0xFFFF, amount, 16);

    if (usesReserve) {
        amount = x3_gBattleResultBlock->reserveSkillPoints - x3_gBattleResultBlock->reserveBonusSkillPoints;
    } else {
        amount = x3_gBattleResultBlock->scene->skillPoints - x3_gBattleResultBlock->scene->bonusSkillPoints;
    }
    x3_xglFontDrawUnsignedNumber(0x8A18, (baseX + 0x1A0) & 0xFFFF, amount, 16);
}

typedef long long s64;

void x3_fontQueueSpriteReset(void);
void x3_xglFontBindAtlas(void);
void x3_xglFontResetState(void);
void x3_keyGuideDrawAt(s32 id);

/* Draws the whole result page: the fonts, the entry rows (activeEntryCount rows highlighted), the record list,
 * the experience, skill point and money figures and the play-time line at the bottom. */
void x3_battleResultDrawPage(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    FontRect rect;
    BattleSceneState *scene;
    u32 totalSeconds;
    u32 minutesTotal;
    u32 hoursTotal;
    s32 textOffset;
    u8 savedCursor;
    u8 rowsNow;
    s32 i;
    s32 entryCount;
    s32 activeRows;
    s32 inactiveRows;
    s32 digits;
    s32 greenIn;
    s32 greenOut;
    s32 blue;
    s32 fadeIn;
    s32 fadeOut;
    s32 width;
    s32 yPos;
    void *text;

    totalSeconds = x3_gBattleResultBlock->totalSeconds;
    x3_xglFontFlush();
    x3_xglFontSetDigitStep(10);
    x3_xglFontSetAlphaScale(0x80);
    x3_fontQueueSpriteReset();
    x3_xglFontSetAlphaScale(x3_gBattleResultBlock->fontAlpha[3]);
    x3_shardFieldUpdate(&x3_gBattleResultBlock->flagBlock.update);
    x3_xglFontSetAlphaScale(0x80);
    x3_xglFontBindAtlas();

    if (x3_gBattleResultBlock->fontAlpha[1] != 0) {
        x3_xglFontSetAlphaScale(x3_gBattleResultBlock->fontAlpha[1]);
        x3_rosterCardsDraw(124, 1, 0, 0);
        x3_xglFontResetState();
    }

    if (x3_gBattleResultBlock->fontAlpha[0] != 0) {
        savedCursor = x3_gBattleRosterTable.rosterPair.rosters[0].cursor;
        if (x3_battleCurrentRosterIndexGet() != 0) {
            x3_gBattleRosterTable.rosterPair.rosters[0].cursor = -1;
        }
        entryCount = x3_gBattleResultBlock->entryCount;
        x3_xglFontSetAlphaScale(x3_gBattleResultBlock->fontAlpha[0]);
        rect.left = 29640;
        rect.top = 29928;
        for (i = 0; i < entryCount; i++) {
            s32 drawnTimer;

            if (i == x3_gBattleResultBlock->activeEntryCount) {
                rect.top += 80;
            }
            /* The left and top of rect are the card position. */
            x3_rosterEntryStatusCardDraw((ScreenPoint *)&rect, x3_gBattleResultBlock->entryId[i], 0, 0, 0);
            /* PORT: in a step loop, step levelTimer once per logic frame and interpolate between logic frames. */
            if (!x3_StepShownNoting()) {
                x3_battleResultDrawRow(rect.top, x3_gBattleResultBlock->entryId[i], i,
                                       x3_gBattleResultBlock->levelTimer[i]);
                if (x3_gBattleResultBlock->levelTimer[i] > 0) {
                    x3_gBattleResultBlock->levelTimer[i]--;
                }
            } else {
                if (!x3_StepDrawRun) {
                    s32 timerBefore;

                    x3_StepShownLogical(&x3_gBattleResultBlock->levelTimer[i]);
                    timerBefore = x3_gBattleResultBlock->levelTimer[i];
                    if (x3_gBattleResultBlock->levelTimer[i] > 0) {
                        x3_gBattleResultBlock->levelTimer[i]--;
                    }
                    x3_StepShownMoved(&x3_gBattleResultBlock->levelTimer[i], X3_STEP_SHOWN_INT, &timerBefore);
                } else {
                    x3_StepShownAgain(&x3_gBattleResultBlock->levelTimer[i]);
                }
                drawnTimer = x3_gBattleResultBlock->levelTimer[i];
                x3_battleResultDrawRow(rect.top, x3_gBattleResultBlock->entryId[i], i, drawnTimer);
            }
            rect.top += 768;
        }
        activeRows = x3_gBattleResultBlock->activeEntryCount;
        x3_xglFontQueueBarRed(28936, 29928, activeRows * 48);
        inactiveRows = x3_gBattleResultBlock->entryCount - x3_gBattleResultBlock->activeEntryCount;
        if (inactiveRows > 0) {
            x3_xglFontQueueBarBlue(28936, ((x3_gBattleResultBlock->activeEntryCount * 768) + 30008) & 0xfff8,
                                inactiveRows * 48);
        }
        x3_gBattleRosterTable.rosterPair.rosters[0].cursor = savedCursor;
        x3_xglFontResetState();
    }

    if (x3_gBattleResultBlock->fontAlpha[2] != 0) {
        x3_xglFontSetAlphaScale(x3_gBattleResultBlock->fontAlpha[2]);
        rowsNow = x3_gBattleResultBlock->recordCount;
        rect.left = 29272;
        rect.top = 30776;
        rect.bottom = 416 * rowsNow + 31512;
        rect.right = -29272;
        x3_fontQueueColorState(0x73221E1D);
        x3_xglFontDrawBoxBlend(&rect, 2, 0x73312A29, 1);
        rect.left = 30392;
        rect.top = -31176;
        rect.right = -30392;
        rect.bottom = -30424;
        x3_xglFontDrawBoxBlend(&rect, 2, 0x73312A29, 1);
        x3_xglFontPrintTitle();
        x3_xglFontSetColor(52, 89, 84);
        x3_xglFontPrintShadowEffect(0, 0, 0);
        x3_xglFontPrintScaleEscape(13);
        width = x3_xglFontGetFormattedWidth(x3_messageTextGet(152));
        textOffset = (width * 13) >> 5;
        text = x3_messageTextGet(152);
        x3_xglFontPrintIndexed(256 - textOffset, 328, text);
        x3_xglFontPrintScaleEscape(16);
        x3_xglFontPrintShadowEffect(0, 0, 0);

        if (x3_gBattleResultBlock->recordCount != 0) {
            width = x3_xglFontGetFormattedWidth(x3_messageTextGet(153));
            textOffset = width >> 1;
            text = x3_messageTextGet(153);
            x3_xglFontPrintIndexed(256 - textOffset, 108, text);
            x3_fontQueueColorState(0x80423732);
            x3_fontQueueLine(29304, 31336, 0x8D88, 31336);
            x3_xglFontSetColor(98, 98, 98);
            rect.top = 139;
            for (i = 0; i < x3_gBattleResultBlock->recordCount; i++) {
                text = x3_itemTextGet(x3_gBattleResultBlock->recordCategory[i], x3_gBattleResultBlock->recordItem[i], 0);
                if (text != 0) {
                    x3_xglFontPrintIndexed(74, rect.top, text);
                }
                sprintf(x3_gFontEscapeBuffer, "%d", x3_gBattleResultBlock->recordAmount[i]);
                x3_xglFontPrintIndexed(400, rect.top, x3_gFontEscapeBuffer);
                text = x3_messageTextGet(154);
                x3_xglFontPrintIndexed(417, rect.top, text);
                rect.top += 26;
            }
        } else {
            width = x3_xglFontGetFormattedWidth(x3_messageTextGet(155));
            textOffset = width >> 1;
            text = x3_messageTextGet(155);
            x3_xglFontPrintIndexed(256 - textOffset, 111, text);
        }

        if (x3_gBattleResultBlock->mode == 4) {
            x3_fontQueueColorState(0x73284680);
            text = x3_messageTextGet(161);
            x3_xglFontDrawStringScaled(30648, 0x87B8, text, 16);
        } else {
            x3_fontQueueColorState(0x80626262);
            digits = x3_xglFontDrawUnsignedNumber(30968, 0x87B8, x3_itemCountGet(10, 0), 16);
            x3_xglFontDrawCharScaled((((digits << 4) + 31032) & 0xfff8), 0x87D8, 71, 16);
        }

        if (x3_gBattleResultBlock->fadeValue < 256) {
            fadeIn = x3_gBattleResultBlock->fadeValue;
            greenIn = fadeIn * 81;
            greenIn >>= 8;
            greenIn &= 0xff;
            greenIn += 47;
            blue = ((((fadeIn * 15) >> 8) & 0xff) + 113);
            x3_fontQueueColorState(((s64)0x80000000) | ((s64)blue << 16) | (s64)(greenIn | 0x8000));
            x3_xglFontSetColor(greenIn & 0xff, 128, blue & 0xff);
        } else {
            fadeOut = 384 - x3_gBattleResultBlock->fadeValue;
            greenOut = (((fadeOut * 29) >> 6) & 0xff) + 70;
            blue = ((((fadeOut * 11) >> 4) & 0xff) + 40);
            x3_fontQueueColorState(((s64)0x80000080) | ((s64)greenOut << 8) | ((s64)blue << 16));
            x3_xglFontSetColor(128, greenOut & 0xff, blue & 0xff);
        }

        if (x3_gBattleResultBlock->mode == 2) {
            x3_xglFontPrintScaleEscape(13);
            x3_xglFontPrintOutlineEffect(0, 0, 0, 2);
            x3_xglFontPrintIndexed(250, 348, "+");
        }

        scene = x3_gBattleResultBlock->scene;
        digits = x3_xglFontDrawUnsignedNumber(0x8068, 0x87B8, scene->money - scene->bonusMoney, 16);
        text = x3_messageTextGet(92);
        x3_xglFontDrawStringScaled((((digits << 4) + 0x80A8) & 0xfff8), 0x87D8, text, 16);
    }

    x3_xglFontSetAlphaScale(x3_gBattleResultBlock->fontAlpha[3]);
    x3_fontQueueColorState(0x80808080);
    text = x3_messageTextGet(156);
    x3_helpBarDraw(0, 11, text, 0);
    x3_keyGuideDrawAt(418);
    {
        int savedAnchor = x3_frame_anchor();

        x3_frame_anchor_set(ZR_ANCHOR_RIGHT);
        text = x3_messageTextGet(157);
        yPos = x3_xglFontTextWidth(text, 15);
        rect.left = 16 * (373 - yPos) + 28664;
        rect.top = 29352;
        rect.right = -29128;
        rect.bottom = 29752;
        x3_fontQueueColorState(0x73221E1D);
        x3_xglFontDrawBoxBlend(&rect, 2, 0x73312A29, 1);
        x3_fontQueueColorState(0x80562E2D);
        text = x3_messageTextGet(157);
        x3_xglFontDrawStringScaled((u16)(rect.left - yPos + 192), (u16)(rect.top + 96), text, 15);
        rect.left = -32504;
        x3_fontQueueColorState(0x80626262);
        if (totalSeconds > 0x57E3F) {
            totalSeconds = 0x57E3F;
        }
        x3_xglFontDrawDigitsMinTwo((u16)(rect.left + 3216), (u16)(rect.top + 64), totalSeconds % 60, 16);
        minutesTotal = totalSeconds / 60;
        x3_xglFontDrawDigitsMinTwo((u16)(rect.left + 2704), (u16)(rect.top + 64), minutesTotal % 60, 16);
        hoursTotal = minutesTotal / 60;
        x3_xglFontDrawDigits((u16)(rect.left + 2176), (u16)(rect.top + 64), hoursTotal, 16);
        x3_xglFontDrawCharScaled((u16)(rect.left + 2224), (u16)(rect.top + 80), 58, 16);
        x3_xglFontDrawCharScaled((u16)(rect.left + 2752), (u16)(rect.top + 80), 58, 16);
        x3_frame_anchor_set(savedAnchor);
    }
    x3_xglFontSetAlphaScale(128);
}

s32 x3_expAdd(s32 handle, u32 amount);
void x3_skillPointsAdd(s32 handle, u32 amount);
void x3_seVoiceStartDefault(unsigned int handle);

/* Pays out amount of experience and skill points: from the scene state for the first active entries and from the
 * reserve for the later ones, each clamped at zero, then adds the levels gained to the pending level of every entry.
 * Sets the level timer to 80 for each entry whose level changed and plays the sound when any did. */
s32 x3_battleResultPayAmounts(s32 amount) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    u32 sceneTakeExp;
    u32 reserveTakeExp;
    s32 sceneTakeSkillPoints;
    s32 reserveTakeSkillPoints;
    s32 i;
    s32 entryCount;
    s32 anyLevelChanged;

    anyLevelChanged = 0;
    sceneTakeExp = amount;
    sceneTakeSkillPoints = amount;
    reserveTakeSkillPoints = amount;
    reserveTakeExp = amount;
    if (x3_gBattleResultBlock->scene->exp >= sceneTakeExp) {
        x3_gBattleResultBlock->scene->exp -= sceneTakeExp;
    } else {
        sceneTakeExp = x3_gBattleResultBlock->scene->exp;
        x3_gBattleResultBlock->scene->exp = 0;
    }
    if (x3_gBattleResultBlock->scene->skillPoints >= sceneTakeSkillPoints) {
        x3_gBattleResultBlock->scene->skillPoints -= sceneTakeSkillPoints;
    } else {
        sceneTakeSkillPoints = x3_gBattleResultBlock->scene->skillPoints;
        x3_gBattleResultBlock->scene->skillPoints = 0;
    }
    if (x3_gBattleResultBlock->reserveExp >= reserveTakeExp) {
        x3_gBattleResultBlock->reserveExp -= reserveTakeExp;
    } else {
        reserveTakeExp = x3_gBattleResultBlock->reserveExp;
        x3_gBattleResultBlock->reserveExp = 0;
    }
    if (x3_gBattleResultBlock->reserveSkillPoints >= reserveTakeSkillPoints) {
        x3_gBattleResultBlock->reserveSkillPoints -= reserveTakeSkillPoints;
    } else {
        reserveTakeSkillPoints = x3_gBattleResultBlock->reserveSkillPoints;
        x3_gBattleResultBlock->reserveSkillPoints = 0;
    }
    entryCount = x3_gBattleResultBlock->entryCount;
    for (i = 0; i < entryCount; i++) {
        s32 handle = x3_gBattleResultBlock->entryId[i];
        s32 levelBefore = x3_gBattleResultBlock->pendingLevels[i];

        if (i >= x3_gBattleResultBlock->activeEntryCount) {
            x3_gBattleResultBlock->pendingLevels[i] += x3_expAdd(handle, reserveTakeExp);
            x3_skillPointsAdd(handle, reserveTakeSkillPoints);
        } else {
            x3_gBattleResultBlock->pendingLevels[i] += x3_expAdd(handle, sceneTakeExp);
            x3_skillPointsAdd(handle, sceneTakeSkillPoints);
        }
        if (levelBefore != x3_gBattleResultBlock->pendingLevels[i]) {
            x3_gBattleResultBlock->levelTimer[i] = 80;
            anyLevelChanged = 1;
        }
    }
    if (anyLevelChanged) {
        x3_seVoiceStartDefault(9);
        return 1;
    }
    return 0;
}

/* Decays the two bonus amounts of the scene and the two reserve bonus amounts of the block by 0.85. */
void x3_battleResultBonusDecay(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    BattleResultBlock *block;
    BattleSceneState *scene;

    block = x3_gBattleResultBlock;
    scene = block->scene;
    scene->bonusExp = scene->bonusExp * 0.85f;
    block->reserveBonusExp = block->reserveBonusExp * 0.85f;
    scene->bonusSkillPoints = scene->bonusSkillPoints * 0.85f;
    block->reserveBonusSkillPoints = block->reserveBonusSkillPoints * 0.85f;
}

/* Takes amount from the money of the scene that gBattleResultBlock points to (clamped at zero) and passes the
 * amount taken to inventoryMoneyAdd. */
void x3_battleResultMoneyConsume(u32 consumeAmount) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    u32 remainingBefore;
    u32 remainingAfter;
    u32 takenAmount;
    BattleSceneState *scene;

    takenAmount = consumeAmount;
    scene = x3_gBattleResultBlock->scene;
    remainingBefore = scene->money;
    remainingAfter = remainingBefore - takenAmount;
    if (remainingBefore >= takenAmount) {
        scene->money = remainingAfter;
    } else {
        scene->money = 0U;
        takenAmount = remainingBefore;
    }
    x3_inventoryMoneyAdd(takenAmount);
}

void x3_keyGuideClearEntries(void);

/* Sets the block's mode and resets its phase and counter, then sets the two message slots for the mode. */
void x3_battleResultSetMode(s32 mode) {
    extern BattleResultBlock *x3_gBattleResultBlock;

    x3_gBattleResultBlock->mode = mode;
    x3_gBattleResultBlock->phase = 0;
    x3_gBattleResultBlock->counter = 0;
    switch (mode) {
    case 0:
        x3_keyGuideClearEntries();
        x3_keyGuideAddEntry(0x40, x3_messageTextGet(0x9E));
        x3_keyGuideAddEntry(0x20, x3_messageTextGet(0x9F));
        x3_keyGuideCommit();
        return;
    case 1:
        x3_keyGuideClearEntries();
        x3_keyGuideAddEntry(0x40, x3_messageTextGet(0x9F));
        x3_keyGuideAddEntry(0x20, 0);
        x3_keyGuideCommit();
        x3_gBattleResultBlock->phase = 2;
        break;
    case 2:
        x3_keyGuideClearEntries();
        x3_keyGuideAddEntry(0x40, x3_messageTextGet(0xA0));
        x3_keyGuideAddEntry(0x20, x3_messageTextGet(0x9F));
        x3_keyGuideCommit();
        break;
    }
}

/* Returns 1 when no entry has a pending level, a fading message or a level timer left, 0 otherwise. */
s32 x3_battleResultIsIdle(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    s32 slot;
    s32 entryCount;

    entryCount = x3_gBattleResultBlock->entryCount;
    for (slot = 0; slot < entryCount; slot++) {
        if (x3_gBattleResultBlock->pendingLevels[slot] > 0 || x3_gBattleResultBlock->messageFade[slot] >= 2 ||
            x3_gBattleResultBlock->levelTimer[slot] > 0) {
            return 0;
        }
    }
    return 1;
}

u8 *x3_groupEntryApply(s32 entryId, s32 step);

/* Steps the pending level of one slot down. In mode 0 it stops at the first step that has a message text: it shows
 * that text (fade 0x80) and returns 1. Returns 0 when the level reaches zero without a message. */
s32 x3_entryLevelStep(s32 slot, s32 mode) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    s32 entryId = x3_gBattleResultBlock->entryId[slot];
    BattleStats *entry = x3_unitGetValueById(entryId);
    u8 *stepText;

    while (x3_gBattleResultBlock->pendingLevels[slot] != 0) {
        x3_gBattleResultBlock->pendingLevels[slot]--;
        stepText = x3_groupEntryApply(entryId, entry->expLevel - x3_gBattleResultBlock->pendingLevels[slot]);
        if (mode == 0 && stepText != 0 && stepText[0] != 0) {
            x3_gBattleResultBlock->messageFade[slot] = 0x80;
            x3_gBattleResultBlock->message[slot] = stepText;
            x3_gBattleResultBlock->levelTimer[slot] = 0;
            x3_gBattleResultBlock->pollCountdown = 0x20;
            return 1;
        }
    }
    return 0;
}

/* Drains the pending levels of every entry without starting a message (entryLevelStep with mode 1). */
void x3_entryLevelStepAll(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    s32 messageSlot;
    s32 messageSlotTotal;

    messageSlotTotal = x3_gBattleResultBlock->entryCount;
    for (messageSlot = 0; messageSlot < messageSlotTotal; messageSlot++) {
        x3_entryLevelStep(messageSlot, 1);
    }
}

/* Starts the next pending message: the first entry with no fade and no level timer left that entryLevelStep accepts. */
void x3_entryMessageStartNext(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    s32 messageSlot;
    s32 messageSlotTotal;

    messageSlotTotal = x3_gBattleResultBlock->entryCount;
    for (messageSlot = 0; messageSlot < messageSlotTotal; messageSlot++) {
        if (x3_gBattleResultBlock->pendingLevels[messageSlot] && !x3_gBattleResultBlock->messageFade[messageSlot] &&
            !x3_gBattleResultBlock->levelTimer[messageSlot] && x3_entryLevelStep(messageSlot, 0)) {
            break;
        }
    }
}

/* Fades every shown message by fadeStep and closes the ones that reach zero. Starts the next pending message when
 * the poll countdown runs out; plays voice 0x1E when a message fades below 0x70. */
void x3_entryMessageFade(s32 fadeStep) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    s32 messageSlot;
    s32 previousFade;
    s32 thresholdCrossed;
    s32 messageSlotTotal;

    messageSlotTotal = x3_gBattleResultBlock->entryCount;
    if (x3_gBattleResultBlock->pollCountdown <= 0 || --x3_gBattleResultBlock->pollCountdown <= 0) {
        x3_entryMessageStartNext();
    }
    thresholdCrossed = 0;
    for (messageSlot = 0; messageSlot < messageSlotTotal; messageSlot++) {
        previousFade = x3_gBattleResultBlock->messageFade[messageSlot];
        if (previousFade != 0) {
            x3_gBattleResultBlock->messageFade[messageSlot] = previousFade - fadeStep;
            if (x3_gBattleResultBlock->messageFade[messageSlot] <= 0) {
                x3_gBattleResultBlock->messageFade[messageSlot] = 0;
                x3_entryLevelStep(messageSlot, 0);
            }
            if (previousFade >= 0x70 && x3_gBattleResultBlock->messageFade[messageSlot] < 0x70) {
                thresholdCrossed = 1;
            }
        }
    }
    if (thresholdCrossed) {
        x3_seVoiceStartDefault(0x1E);
    }
}

/* Clears the level timer and message fade of every entry, then calls entryLevelStep with mode 0 on each. */
void x3_entryMessageReset(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    s32 messageSlot;
    s32 messageSlotTotal;

    messageSlotTotal = x3_gBattleResultBlock->entryCount;
    for (messageSlot = 0; messageSlot < messageSlotTotal; messageSlot++) {
        x3_gBattleResultBlock->levelTimer[messageSlot] = 0;
        x3_gBattleResultBlock->messageFade[messageSlot] = 0;
        x3_entryLevelStep(messageSlot, 0);
    }
}

s32 x3_menuPulseCounterGet(void);
s32 x3_menuPadConfirmPressed(void);
s32 x3_menuPadCancelPressed(void);

extern s8 x3_gVsyncsPerFrame;

/* Modes of gBattleResultBlock.block->mode: the pay-out of experience and skill points (EXP_SKILL), of their bonus parts
 * (BONUS) and of the money (MONEY), the decay of the spent amount (SPENT_DECAY) and the closing hold (HOLD). Phases of
 * block->phase: wait for the status header, drain, finish. */
enum ResultPayoutMode {
    RESULT_PAYOUT_MODE_EXP_SKILL = 0,
    RESULT_PAYOUT_MODE_HOLD = 1,
    RESULT_PAYOUT_MODE_MONEY = 2,
    RESULT_PAYOUT_MODE_BONUS = 3,
    RESULT_PAYOUT_MODE_SPENT_DECAY = 4
};

enum ResultPayoutPhase { RESULT_PAYOUT_PHASE_WAIT = 0, RESULT_PAYOUT_PHASE_DRAIN = 1, RESULT_PAYOUT_PHASE_FINISH = 2 };

static void battleResultUpdateOnce(void);

/* PORT: wraps battleResultUpdateOnce to note animated fade/gauge values while a step loop is active. */
void x3_battleResultUpdate(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    u8 fontAlphaBefore[4];
    u16 gaugeBefore;
    u16 fadeBefore;
    s32 messageFadeBefore[10];
    s32 i;

    if (!x3_StepShownNoting()) {
        battleResultUpdateOnce();
        return;
    }
    for (i = 0; i < 4; i++) {
        fontAlphaBefore[i] = x3_gBattleResultBlock->fontAlpha[i];
    }
    gaugeBefore = x3_gBattleResultBlock->gaugeValue;
    fadeBefore = x3_gBattleResultBlock->fadeValue;
    for (i = 0; i < 10; i++) {
        messageFadeBefore[i] = x3_gBattleResultBlock->messageFade[i];
    }
    battleResultUpdateOnce();
    for (i = 0; i < 4; i++) {
        x3_StepShownMoved(&x3_gBattleResultBlock->fontAlpha[i], X3_STEP_SHOWN_BYTE, &fontAlphaBefore[i]);
    }
    x3_StepShownMoved(&x3_gBattleResultBlock->gaugeValue, X3_STEP_SHOWN_USHORT, &gaugeBefore);
    x3_StepShownMoved(&x3_gBattleResultBlock->fadeValue, X3_STEP_SHOWN_USHORT, &fadeBefore);
    for (i = 0; i < 10; i++) {
        x3_StepShownMoved(&x3_gBattleResultBlock->messageFade[i], X3_STEP_SHOWN_INT, &messageFadeBefore[i]);
    }
}

/* Per-frame update of the result block gBattleResultBlock.block: fades the font alphas, then runs the mode machine
 * (RESULT_PAYOUT_MODE_*) and its phases (RESULT_PAYOUT_PHASE_*). */
static void battleResultUpdateOnce(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    extern s8 x3_gVsyncsPerFrame;
    s32 fontAlphaStep;

    fontAlphaStep = x3_gVsyncsPerFrame << 4;
    x3_keyGuideUpdate();
    if ((s8)x3_gBattleResultBlock->fontAlpha[3] >= 0) {
        x3_gBattleResultBlock->fontAlpha[3] += fontAlphaStep;
    }
    if (x3_gBattleResultBlock->finishDelay != 0) {
        x3_gBattleResultBlock->finishDelay -= 1;
        return;
    }
    switch (x3_gBattleResultBlock->mode) {
    case RESULT_PAYOUT_MODE_EXP_SKILL:
        if ((s8)x3_gBattleResultBlock->fontAlpha[0] >= 0) {
            x3_gBattleResultBlock->fontAlpha[0] += fontAlphaStep;
        }
        if (x3_gBattleResultBlock->fontAlpha[1] != 0) {
            x3_gBattleResultBlock->fontAlpha[1] -= fontAlphaStep;
        }
        if (x3_gBattleResultBlock->fontAlpha[2] != 0) {
            x3_gBattleResultBlock->fontAlpha[2] -= fontAlphaStep;
        }
        if (x3_gBattleResultBlock->scene->bonusExp > 0 || x3_gBattleResultBlock->scene->bonusSkillPoints > 0) {
            x3_gBattleResultBlock->mode = RESULT_PAYOUT_MODE_BONUS;
            return;
        }
        switch (x3_gBattleResultBlock->phase) {
        case RESULT_PAYOUT_PHASE_DRAIN:
            x3_battleResultPayAmounts(1);
            if (x3_menuPadStatusGet()->held & 0x20) {
                x3_battleResultPayAmounts(x3_gBattleResultBlock->drainStep + 1);
                if ((x3_menuPulseCounterGet() & 1) == 0) {
                    x3_seVoiceStartDefault(10);
                }
            } else if ((x3_menuPulseCounterGet() & 3) == 0) {
                x3_seVoiceStartDefault(10);
            }
            if (x3_gBattleResultBlock->scene->exp == 0 && x3_gBattleResultBlock->scene->skillPoints == 0) {
                x3_gBattleResultBlock->counter = 0;
                x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_FINISH;
                x3_keyGuideClearEntries();
                x3_keyGuideAddEntry(64, x3_messageTextGet(159));
                x3_keyGuideAddEntry(32, 0);
                x3_keyGuideCommit();
            }
            break;
        case RESULT_PAYOUT_PHASE_WAIT:
            if (x3_gBattleResultBlock->scene->exp != 0 || x3_gBattleResultBlock->scene->skillPoints != 0) {
                s32 advancedCounter = x3_gBattleResultBlock->counter + 1;
                x3_gBattleResultBlock->counter = advancedCounter;
                if ((u16)advancedCounter >= 301 || x3_menuPadConfirmPressed()) {
                    x3_gBattleResultBlock->counter = 0;
                    x3_gBattleResultBlock->drainStep = x3_gBattleResultBlock->scene->exp >> 5;
                    x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_DRAIN;
                }
            } else {
                x3_gBattleResultBlock->counter = 0;
                x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_FINISH;
                x3_keyGuideClearEntries();
                x3_keyGuideAddEntry(64, x3_messageTextGet(159));
                x3_keyGuideAddEntry(32, 0);
                x3_keyGuideCommit();
            }
            break;
        case RESULT_PAYOUT_PHASE_FINISH:
            x3_entryMessageFade(1);
            if (x3_menuPadConfirmPressed() || x3_menuPadCancelPressed()) {
                if (x3_battleResultIsIdle()) {
                    x3_seVoiceStartDefault(2);
                    x3_battleResultSetMode(2);
                } else {
                    x3_entryMessageReset();
                }
            }
            break;
        }
        if (!x3_menuPadCancelPressed()) {
            return;
        }
        if (x3_gBattleResultBlock->phase != RESULT_PAYOUT_PHASE_FINISH) {
            x3_seVoiceStartDefault(7);
            if (x3_battleResultPayAmounts(0xFFFFFFF)) {
                x3_gBattleResultBlock->finishDelay = 20;
            }
            x3_entryLevelStepAll();
            x3_battleResultSetMode(2);
            break;
        }
        return;
    case RESULT_PAYOUT_MODE_BONUS:
        if ((s8)x3_gBattleResultBlock->fontAlpha[0] >= 0) {
            x3_gBattleResultBlock->fontAlpha[0] += fontAlphaStep;
        }
        if (x3_gBattleResultBlock->fontAlpha[1] != 0) {
            x3_gBattleResultBlock->fontAlpha[1] -= fontAlphaStep;
        }
        if (x3_gBattleResultBlock->fontAlpha[2] != 0) {
            x3_gBattleResultBlock->fontAlpha[2] -= fontAlphaStep;
        }
        switch (x3_gBattleResultBlock->phase) {
        case RESULT_PAYOUT_PHASE_DRAIN:
            x3_battleResultBonusDecay();
            if (x3_menuPadStatusGet()->held & 0x20) {
                x3_battleResultBonusDecay();
                if ((x3_menuPulseCounterGet() & 1) == 0) {
                    x3_seVoiceStartDefault(10);
                }
            } else if ((x3_menuPulseCounterGet() & 3) == 0) {
                x3_seVoiceStartDefault(10);
            }
            if (x3_gBattleResultBlock->scene->bonusExp == 0 &&
                x3_gBattleResultBlock->scene->bonusSkillPoints == 0) {
                x3_gBattleResultBlock->counter = 0;
                x3_gBattleResultBlock->gaugeValue = 0;
                x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_FINISH;
                x3_seVoiceStartDefault(30);
            }
            break;
        case RESULT_PAYOUT_PHASE_WAIT: {
            s32 advancedCounter = x3_gBattleResultBlock->counter + 1;
            x3_gBattleResultBlock->counter = advancedCounter;
            if ((u16)advancedCounter >= 301 || x3_menuPadConfirmPressed()) {
                x3_gBattleResultBlock->counter = 0;
                x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_DRAIN;
            }
            break;
        }
        case RESULT_PAYOUT_PHASE_FINISH: {
            if (x3_gBattleResultBlock->gaugeValue < 256) {
                x3_gBattleResultBlock->gaugeValue = x3_gBattleResultBlock->gaugeValue + 16;
            } else if (x3_gBattleResultBlock->gaugeValue < 384) {
                x3_gBattleResultBlock->gaugeValue = x3_gBattleResultBlock->gaugeValue + 4;
            }
            if (x3_gBattleResultBlock->gaugeValue >= 384) {
                x3_gBattleResultBlock->gaugeValue = 384;
                x3_battleResultSetMode(0);
            }
            if (x3_menuPadConfirmPressed()) {
                x3_gBattleResultBlock->gaugeValue = 384;
                x3_gBattleResultBlock->mode = RESULT_PAYOUT_MODE_EXP_SKILL;
                x3_gBattleResultBlock->counter = 0;
                x3_gBattleResultBlock->drainStep = x3_gBattleResultBlock->scene->exp >> 5;
                x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_DRAIN;
            }
            break;
        }
        }
        if (!x3_menuPadCancelPressed()) {
            return;
        }
        x3_seVoiceStartDefault(7);
        x3_gBattleResultBlock->scene->bonusExp = 0;
        x3_gBattleResultBlock->scene->bonusSkillPoints = 0;
        x3_gBattleResultBlock->reserveBonusExp = 0;
        x3_gBattleResultBlock->reserveBonusSkillPoints = 0;
        if (x3_battleResultPayAmounts(0xFFFFFFF)) {
            x3_gBattleResultBlock->finishDelay = 20;
        }
        x3_entryLevelStepAll();
        x3_battleResultSetMode(2);
        break;
    case RESULT_PAYOUT_MODE_HOLD:
        if ((s8)x3_gBattleResultBlock->fontAlpha[1] >= 0) {
            x3_gBattleResultBlock->fontAlpha[1] += fontAlphaStep;
        }
        if (x3_gBattleResultBlock->fontAlpha[0] != 0) {
            x3_gBattleResultBlock->fontAlpha[0] -= fontAlphaStep;
        }
        if (x3_gBattleResultBlock->fontAlpha[2] != 0) {
            x3_gBattleResultBlock->fontAlpha[2] -= fontAlphaStep;
        }
        if (x3_gBattleResultBlock->phase == RESULT_PAYOUT_PHASE_FINISH) {
            s32 advancedCounter = x3_gBattleResultBlock->counter + 1;
            x3_gBattleResultBlock->counter = advancedCounter;
            if ((u16)advancedCounter >= 301 || x3_menuPadConfirmPressed()) {
                x3_seVoiceStartDefault(2);
                x3_battleResultSetMode(0);
            }
        }
        if (!x3_menuPadCancelPressed()) {
            return;
        }
        x3_seVoiceStartDefault(7);
        x3_battleResultSetMode(0);
        break;
    case RESULT_PAYOUT_MODE_MONEY:
        if ((s8)x3_gBattleResultBlock->fontAlpha[2] >= 0) {
            x3_gBattleResultBlock->fontAlpha[2] += fontAlphaStep;
        }
        if (x3_gBattleResultBlock->fontAlpha[0] != 0) {
            x3_gBattleResultBlock->fontAlpha[0] -= fontAlphaStep;
        }
        if (x3_gBattleResultBlock->fontAlpha[1] != 0) {
            x3_gBattleResultBlock->fontAlpha[1] -= fontAlphaStep;
        }
        if (x3_gBattleResultBlock->scene->bonusMoney > 0) {
            x3_gBattleResultBlock->mode = RESULT_PAYOUT_MODE_SPENT_DECAY;
            return;
        }
        switch (x3_gBattleResultBlock->phase) {
        case RESULT_PAYOUT_PHASE_DRAIN:
            x3_battleResultMoneyConsume(1);
            if (x3_menuPadStatusGet()->held & 0x20) {
                x3_battleResultMoneyConsume(x3_gBattleResultBlock->drainStep + 1);
                if ((x3_menuPulseCounterGet() & 1) == 0) {
                    x3_seVoiceStartDefault(10);
                }
            } else if ((x3_menuPulseCounterGet() & 3) == 0) {
                x3_seVoiceStartDefault(10);
            }
            if (x3_gBattleResultBlock->scene->money == 0) {
                x3_gBattleResultBlock->counter = 0;
                x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_FINISH;
                x3_keyGuideClearEntries();
                x3_keyGuideAddEntry(64, x3_messageTextGet(160));
                x3_keyGuideAddEntry(32, 0);
                x3_keyGuideCommit();
            }
            break;
        case RESULT_PAYOUT_PHASE_WAIT:
            if (x3_gBattleResultBlock->scene->money == 0) {
                x3_gBattleResultBlock->counter = 0;
                x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_FINISH;
                x3_keyGuideClearEntries();
                x3_keyGuideAddEntry(64, x3_messageTextGet(160));
                x3_keyGuideAddEntry(32, 0);
                x3_keyGuideCommit();
            } else {
                s32 advancedCounter = x3_gBattleResultBlock->counter + 1;
                x3_gBattleResultBlock->counter = advancedCounter;
                if ((u16)advancedCounter >= 301 || x3_menuPadConfirmPressed()) {
                    x3_gBattleResultBlock->counter = 0;
                    x3_gBattleResultBlock->drainStep = (s32)x3_gBattleResultBlock->scene->money >> 5;
                    x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_DRAIN;
                }
            }
            break;
        case RESULT_PAYOUT_PHASE_FINISH:
            if (x3_menuPadConfirmPressed()) {
                x3_seVoiceStartDefault(2);
                x3_gBattleResultBlock->finished = 1;
            }
            break;
        }
        if (!x3_menuPadCancelPressed()) {
            return;
        }
        x3_seVoiceStartDefault(7);
        x3_battleResultMoneyConsume(0xFFFFFFF);
        x3_gBattleResultBlock->finished = 1;
        break;
    case RESULT_PAYOUT_MODE_SPENT_DECAY:
        if ((s8)x3_gBattleResultBlock->fontAlpha[2] >= 0) {
            x3_gBattleResultBlock->fontAlpha[2] += fontAlphaStep;
        }
        if (x3_gBattleResultBlock->fontAlpha[0] != 0) {
            x3_gBattleResultBlock->fontAlpha[0] -= fontAlphaStep;
        }
        if (x3_gBattleResultBlock->fontAlpha[1] != 0) {
            x3_gBattleResultBlock->fontAlpha[1] -= fontAlphaStep;
        }
        switch (x3_gBattleResultBlock->phase) {
        case RESULT_PAYOUT_PHASE_DRAIN:
            x3_gBattleResultBlock->scene->bonusMoney =
                (s32)((f32)x3_gBattleResultBlock->scene->bonusMoney * 0.85f);
            if (x3_menuPadStatusGet()->held & 0x20) {
                x3_gBattleResultBlock->scene->bonusMoney =
                    (s32)((f32)x3_gBattleResultBlock->scene->bonusMoney * 0.85f);
                if ((x3_menuPulseCounterGet() & 1) == 0) {
                    x3_seVoiceStartDefault(10);
                }
            } else if ((x3_menuPulseCounterGet() & 3) == 0) {
                x3_seVoiceStartDefault(10);
            }
            if (x3_gBattleResultBlock->scene->bonusMoney == 0) {
                x3_gBattleResultBlock->counter = 0;
                x3_gBattleResultBlock->fadeValue = 0;
                x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_FINISH;
                x3_seVoiceStartDefault(30);
            }
            break;
        case RESULT_PAYOUT_PHASE_WAIT: {
            s32 advancedCounter = x3_gBattleResultBlock->counter + 1;
            x3_gBattleResultBlock->counter = advancedCounter;
            if ((u16)advancedCounter >= 301 || x3_menuPadConfirmPressed()) {
                x3_gBattleResultBlock->counter = 0;
                x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_DRAIN;
            }
            break;
        }
        case RESULT_PAYOUT_PHASE_FINISH: {
            if (x3_gBattleResultBlock->fadeValue < 256) {
                x3_gBattleResultBlock->fadeValue = x3_gBattleResultBlock->fadeValue + 16;
            } else if (x3_gBattleResultBlock->fadeValue < 384) {
                x3_gBattleResultBlock->fadeValue = x3_gBattleResultBlock->fadeValue + 4;
            }
            if (x3_gBattleResultBlock->fadeValue >= 384) {
                x3_gBattleResultBlock->fadeValue = 384;
                x3_battleResultSetMode(2);
            }
            if (x3_menuPadConfirmPressed()) {
                x3_gBattleResultBlock->fadeValue = 384;
                x3_gBattleResultBlock->mode = RESULT_PAYOUT_MODE_MONEY;
                x3_gBattleResultBlock->counter = 0;
                x3_gBattleResultBlock->drainStep = (s32)x3_gBattleResultBlock->scene->money >> 5;
                x3_gBattleResultBlock->phase = RESULT_PAYOUT_PHASE_DRAIN;
            }
            break;
        }
        }
        if (!x3_menuPadCancelPressed()) {
            return;
        }
        x3_seVoiceStartDefault(7);
        x3_gBattleResultBlock->scene->bonusMoney = 0;
        x3_battleResultMoneyConsume(0xFFFFFFF);
        x3_gBattleResultBlock->finished = 1;
        break;
    default: return;
    }
}

s32 x3_battleResultRunAfterIdle(s32 value);

/* Runs battleResultRunAfterIdle once (guarded by gVsyncsPerFrame and the resume action of gBattleRequest != 2). */
s32 x3_battleResultRunOnce(s32 runArgument) {
    extern s32 x3_battleResultRunAfterIdle(s32 runArgument);
    s32 runOutcome;
    s32 blockRunOutcome;
    s8 savedRunGuard;

    runOutcome = 0;
    savedRunGuard = x3_gVsyncsPerFrame;
    if (x3_gBattleRequest.resumeAction != 2) {
        x3_gVsyncsPerFrame = 1;
        x3_memPoolInit(x3_memWindowAt(X3_WIN_MENU_POOL), 0x10000);
        blockRunOutcome = x3_battleResultRunAfterIdle(runArgument);
        x3_memPoolReset();
        x3_gVsyncsPerFrame = savedRunGuard;
        runOutcome = blockRunOutcome;
    }
    return runOutcome;
}

s32 x3_battleResultBlockCreate(s32 flags);
void x3_battleResultBlockDestroy(void);
s32 x3_battleResultRun(s32 flags);
s32 x3_completionFlagsAny();

/* Creates the state block, runs battleResultRun on it once the queue of completionFlagsAny is empty, then releases the
 * block. Returns 0 when the block could not be created. */
s32 x3_battleResultRunAfterIdle(s32 runArgument) {
    extern s32 x3_battleResultBlockCreate(s32 blockFlagBits);
    s32 runOutcome;
    s32 blockOutcome;

    blockOutcome = x3_battleResultBlockCreate(runArgument);
    if (blockOutcome != 0) {
        while (x3_completionFlagsAny() != 0) {
            x3_menuFrameStep();
        }
        runOutcome = x3_battleResultRun(runArgument);
        x3_battleResultBlockDestroy();
        blockOutcome = runOutcome;
    }
    return blockOutcome;
}

/* Counts each dropped item of the scene (category and item, both non-zero) into the block's record list, capped at 99
 * per record, then passes each record to itemCountSet with its amount (inventoryCountGet plus the count). */
void x3_battleResultItemsTally(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    s32 recordIndex;
    s32 recordNumber;
    s32 category;
    s32 recordItemId;
    s32 found;
    s32 amount;

    for (recordIndex = 0; recordIndex < x3_gBattleResultBlock->scene->recordCount; recordIndex++) {
        category = x3_gBattleResultBlock->scene->recordCategory[recordIndex];
        recordItemId = x3_gBattleResultBlock->scene->recordItem[recordIndex];
        if (category != 0 && recordItemId != 0) {
            category--;
            found = 0;
            for (recordNumber = 0; recordNumber < x3_gBattleResultBlock->recordCount; recordNumber++) {
                if (x3_gBattleResultBlock->recordCategory[recordNumber] == category &&
                    x3_gBattleResultBlock->recordItem[recordNumber] == recordItemId) {
                    x3_gBattleResultBlock->recordAmount[recordNumber]++;
                    found = 1;
                    break;
                }
            }
            if (found == 0) {
                x3_gBattleResultBlock->recordCategory[x3_gBattleResultBlock->recordCount] = category;
                x3_gBattleResultBlock->recordItem[x3_gBattleResultBlock->recordCount] = recordItemId;
                x3_gBattleResultBlock->recordAmount[x3_gBattleResultBlock->recordCount]++;
                x3_gBattleResultBlock->recordCount++;
            }
        }
    }

    for (recordIndex = 0; recordIndex < x3_gBattleResultBlock->recordCount; recordIndex++) {
        if (x3_gBattleResultBlock->recordItem[recordIndex] != 0) {
            amount = x3_inventoryCountGet(x3_gBattleResultBlock->recordCategory[recordIndex],
                                       x3_gBattleResultBlock->recordItem[recordIndex]) +
                     x3_gBattleResultBlock->recordAmount[recordIndex];
            amount = (amount < 100) ? amount : 99;
            x3_itemCountSet(x3_gBattleResultBlock->recordCategory[recordIndex], x3_gBattleResultBlock->recordItem[recordIndex],
                         amount);
        }
    }
}

/* For each entry: takes the scene amounts (active entries) or the reserve amounts (later entries) through
 * expAdd (experience) and skillPointsAdd (skill points), then shows one message step for each step taken, from the
 * entry's last step on. Returns inventoryMoneyAdd of the money of the scene. */
s32 x3_battleResultLevelsApplyAll(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    s32 entryIndex;
    s32 entryCount;
    s32 stepsTaken;
    s32 entryId;
    s32 nextStepNumber;

    entryCount = x3_gBattleResultBlock->entryCount;
    entryIndex = 0;
    if (entryCount > 0) {
        do {
            entryId = x3_gBattleResultBlock->entryId[entryIndex];
            nextStepNumber = x3_unitGetValueById(entryId)->expLevel;
            if (entryIndex < x3_gBattleResultBlock->activeEntryCount) {
                stepsTaken = x3_expAdd(entryId, x3_gBattleResultBlock->scene->exp);
                x3_skillPointsAdd(entryId, x3_gBattleResultBlock->scene->skillPoints);
            } else {
                stepsTaken = x3_expAdd(entryId, x3_gBattleResultBlock->reserveExp);
                x3_skillPointsAdd(entryId, x3_gBattleResultBlock->reserveSkillPoints);
            }
            if (stepsTaken > 0) {
                nextStepNumber++;
                do {
                    x3_groupEntryApply(entryId, nextStepNumber);
                    nextStepNumber++;
                    stepsTaken--;
                } while (stepsTaken != 0);
            }
            entryIndex++;
        } while (entryIndex < entryCount);
    }
    return x3_inventoryMoneyAdd(x3_gBattleResultBlock->scene->money);
}

u32 x3_roboBattleFrameCountGet(void);
s32 x3_battleSceneFrameCountGet(void);
BattleSceneState *x3_battleSpoilsGet(void);
s32 x3_menuPadSoftReset(void);
void x3_gameAbortRequest(void);
void x3_menuTransitionBegin(s32 frames);

void x3_menuTransitionEnd(void);

static s32 cheatScaleClamped(s32 value, int mult, s64 limit) {
    s64 scaled;

    if (value <= 0 || mult <= 1) {
        return value;
    }
    scaled = (s64)value * (s64)mult;
    if (scaled > limit) {
        scaled = limit;
    }
    return (s32)scaled;
}

void x3_battleResultScaleSpoils(void *spoilsPtr) {
    BattleSceneState *scene = (BattleSceneState *)spoilsPtr;
    int expMult = x3_cheat_exp_mult();
    int spMult = x3_cheat_sp_mult();
    int goldMult = x3_cheat_gold_mult();

    if (scene == 0) {
        return;
    }
    if (expMult > 1) {
        scene->exp = cheatScaleClamped(scene->exp, expMult, 26000000);
        scene->bonusExp = cheatScaleClamped(scene->bonusExp, expMult, 26000000);
        if (scene->bonusExp > scene->exp) {
            scene->bonusExp = scene->exp;
        }
    }
    if (spMult > 1) {
        scene->skillPoints = cheatScaleClamped(scene->skillPoints, spMult, 99999);
        scene->bonusSkillPoints = cheatScaleClamped(scene->bonusSkillPoints, spMult, 99999);
        if (scene->bonusSkillPoints > scene->skillPoints) {
            scene->bonusSkillPoints = scene->skillPoints;
        }
    }
    if (goldMult > 1) {
        scene->money = (u32)cheatScaleClamped((s32)scene->money, goldMult, 99999999);
        scene->bonusMoney = cheatScaleClamped(scene->bonusMoney, goldMult, 99999999);
        if (scene->bonusMoney > (s32)scene->money) {
            scene->bonusMoney = (s32)scene->money;
        }
    }
}

int x3_battleResultIsActive(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;

    return x3_gBattleResultBlock != 0;
}

/* True once the result block is marked finished (battleResultRun ends its frame loop on it). */
static inline s32 isFinished(void) {
    extern BattleResultBlock *x3_gBattleResultBlock;

    return x3_gBattleResultBlock->finished;
}

/* Fills the state block from the battle roster (roster 1 when flags bit 0 is set, roster 0 otherwise), sets the
 * time and the reserve amounts, then runs the frame loop until the block is finished. With flags bit 2 it runs
 * battleResultLevelsApplyAll instead and returns 0. */
s32 x3_battleResultRun(s32 flags) {
    extern BattleResultBlock *x3_gBattleResultBlock;
    s32 rosterIndex;
    s32 storedCount;
    s32 k;
    s32 resolvedEntryId;
    s32 sceneCmd[5];
    BattleSceneState *scene;

    x3_gBattleResultBlock->scene = x3_battleSpoilsGet();
    if (flags & 1) {
        x3_gBattleResultBlock->totalSeconds = x3_roboBattleFrameCountGet() / 30;
        x3_gBattleResultBlock->entryCount = x3_battleRosterEntryIdCountGet(1);
        x3_gBattleResultBlock->activeEntryCount = x3_battleRosterEntryIdCountGet(0);
        storedCount = 0;
        rosterIndex = 0;
        if (x3_gBattleResultBlock->entryCount > 0) {
            rosterIndex = 0;
            while (rosterIndex < x3_gBattleResultBlock->entryCount) {
                if (rosterIndex == 3) {
                    x3_gBattleResultBlock->activeEntryCount = storedCount;
                }
                for (k = 0; k < 2; k++) {
                    resolvedEntryId = x3_battleRosterLinkedEntryIdGet(x3_battleRosterEntryIdGet(rosterIndex, 1), k);
                    if (resolvedEntryId != 0) {
                        x3_gBattleResultBlock->entryId[storedCount] = resolvedEntryId;
                        storedCount++;
                    }
                }
                rosterIndex++;
            }
        }
        x3_gBattleResultBlock->entryCount = storedCount;
    } else {
        x3_gBattleResultBlock->totalSeconds = x3_battleSceneFrameCountGet() / 30;
        rosterIndex = 0;
        x3_gBattleResultBlock->entryCount = x3_battleRosterEntryIdCountGet(0);
        if (x3_gBattleResultBlock->entryCount > 0) {
            for (rosterIndex = 0; rosterIndex < x3_gBattleResultBlock->entryCount; rosterIndex++) {
                x3_gBattleResultBlock->entryId[rosterIndex] = x3_battleRosterEntryIdGet(rosterIndex, 0);
            }
        }
        x3_gBattleResultBlock->activeEntryCount = 3;
    }

    memset(sceneCmd, 0, 20);
    sceneCmd[4] = 128;
    x3_filterGlobalFadeAwayStart(sceneCmd);
    scene = x3_gBattleResultBlock->scene;
    x3_battleResultScaleSpoils(scene);
    x3_gBattleResultBlock->reserveExp = scene->exp * 80 / 100;
    x3_gBattleResultBlock->reserveSkillPoints = scene->skillPoints * 80 / 100;
    x3_gBattleResultBlock->reserveBonusExp = scene->bonusExp * 80 / 100;
    x3_gBattleResultBlock->reserveBonusSkillPoints = scene->bonusSkillPoints * 80 / 100;
    x3_battleResultItemsTally();

    if (flags & 4) {
        x3_battleResultLevelsApplyAll();
        return 0;
    }
    for (;;) {
        /* PORT: a frame without the start of a logic frame draws the battle result screen again (main/step_loop.h). */
        if (!x3_menuStepLoopFrameBegin()) {
            x3_menuStepLoopDrawRun(x3_battleResultDrawPage);
            continue;
        }
        x3_battleResultUpdate();
        if (x3_menuPadSoftReset()) {
            x3_gameAbortRequest();
            x3_gBattleResultBlock->finished = 1;
        }
        if (isFinished()) {
            x3_menuTransitionBegin(30);
        }
        x3_menuDrawListAdd(x3_battleResultDrawPage);
        if (isFinished()) {
            x3_menuStepLoopLeave();
            x3_menuFrameStep();
            break;
        }
        x3_menuStepLoopFrameEnd();
    }
    x3_menuTransitionEnd();
    return 0;
}

BattleResultBlock *x3_gBattleResultBlock = 0;
