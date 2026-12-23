#include "common.h"
#include "main/selectPanel.h"
#include "main/sceneEntryLayout.h"
#include "main/xgl_render.h"
#include "main/pad_data.h"
#include "main/battleHudWidgets.h"
#include "main/hudSequence.h"
#include "main/esEnGauge.h"
#include "main/gs_packet_setup.h"

typedef unsigned char u8;

typedef int s32;

typedef struct RenderStepRecord {
    /* 0x00 */ s32 (*renderHandler)(void);
    /* 0x04 */ char name[0x20];
} RenderStepRecord;

extern RenderStepRecord x3_gBattleHudBenchStepTable[];

s32 x3_gBattleHudBenchStepIndex = 0;

s32 x3_gBattleHudBenchStepStatus = 0;

typedef s32 (*BenchStepFn)(void);
extern BenchStepFn x3_gRenderCallback;
extern s32 x3_dataModeRunFromDebugMenu(void);
extern s32 x3_battleHudBenchSetup(void);
void x3_xglRenderIoBegin(void);
s32 x3_battleHudBenchStepMenu(void);
void x3_battleHudBenchDrawMenu(void);
void x3_xglFontPrint(int x, int y, unsigned int color, const char *text);
void x3_xglRenderClearFrame(void);
extern const unsigned int x3_gBattleHudBenchTitleBlock[4];
extern const char x3_gBattleHudBenchBanner[24];
extern const unsigned int x3_gBattleHudBenchBannerBlock[4];
extern const char x3_gBattleHudBenchExitHint[24];
extern const unsigned int x3_gBattleHudBenchFooterBlock[4];
extern const unsigned int x3_gBattleHudBenchCursorOnBlock[2];
extern const unsigned int x3_gBattleHudBenchCursorOffBlock[4];

/* Opens the NAKAJIMA_TEST battle HUD bench (named EventViewer after its first menu row): clears the frame, sets a dark
 * grey background, points the render callback at battleHudBenchStepMenu and resets the menu cursor and the step status.
 */
s32 x3_battleHudBenchOpen(void) {
    x3_xglRenderClearFrame();
    x3_xglRenderClearColor(0x404040);
    x3_gRenderCallback = x3_battleHudBenchStepMenu;
    x3_gBattleHudBenchStepIndex = 0;
    x3_gBattleHudBenchStepStatus = 0;
    return 0;
}

extern s32 x3_gBattleHudBenchStepIndex;
extern s32 x3_gBattleHudBenchStepStatus;

/* Runs the step selected in the menu: installs its handler as the render callback, or finishes at once
 * when the entry has none. Returns 1 when there is no handler or when the cross button confirmed it. */
s32 x3_battleHudBenchStepSelect(void) {
    s32 (*renderHandler)(void);
    s32 isStepFinished;

    renderHandler = x3_gBattleHudBenchStepTable[x3_gBattleHudBenchStepIndex].renderHandler;
    isStepFinished = x3_gBattleHudBenchStepStatus == 2;
    if (renderHandler != 0) {
        x3_gRenderCallback = renderHandler;
    } else {
        isStepFinished = 1;
    }
    x3_xglRenderIoBegin();
    return isStepFinished;
}

/* Step menu callback: D-pad up and down move the cursor over the three steps, circle sets status 1 and
 * cross sets status 2. Once a status is set the callback switches to battleHudBenchStepSelect. */
s32 x3_battleHudBenchStepMenu(void) {
    if (x3_PadData[0].repeated & PAD_DOWN) {
        x3_gBattleHudBenchStepIndex++;
        if (x3_gBattleHudBenchStepIndex >= 3) {
            x3_gBattleHudBenchStepIndex = 0;
        }
    }
    if (x3_PadData[0].repeated & PAD_UP) {
        x3_gBattleHudBenchStepIndex--;
        if (x3_gBattleHudBenchStepIndex < 0) {
            x3_gBattleHudBenchStepIndex = 2;
        }
    }
    if (x3_PadData[0].pressed & PAD_CIRCLE) {
        x3_gBattleHudBenchStepStatus = 1;
    }
    if (x3_PadData[0].pressed & PAD_CROSS) {
        x3_gBattleHudBenchStepStatus = 2;
    }
    x3_battleHudBenchDrawMenu();
    if (x3_gBattleHudBenchStepStatus != 0) {
        x3_gRenderCallback = x3_battleHudBenchStepSelect;
    }
    return 0;
}

/* Draws the step menu of the HUD bench: the title and footer lines, then the three step names with the cursor
 * marker on gBattleHudBenchStepIndex. */
void x3_battleHudBenchDrawMenu(void) {
    s32 i;

    x3_xglFontPrint(0, 0, 0xFFFFF0, (const char *)x3_gBattleHudBenchTitleBlock);
    x3_xglFontPrint(0, 0, 0xFFFFF0, x3_gBattleHudBenchBanner);
    x3_xglFontPrint(0, 0, 0xFFFFF0, (const char *)x3_gBattleHudBenchBannerBlock);
    x3_xglFontPrint(400, 420, 0xFFFFF0, x3_gBattleHudBenchExitHint);
    x3_xglFontPrint(0, 0, 0xFFFFF0, "\022\020\020");
    x3_xglFontPrint(0, 0, 0xFFFFF0, (const char *)x3_gBattleHudBenchFooterBlock);

    for (i = 0; i < 3; i++) {
        if (i == x3_gBattleHudBenchStepIndex) {
            x3_xglFontPrint(0, 0, 0xFFFFF0, (const char *)x3_gBattleHudBenchCursorOnBlock);
            x3_xglFontPrint(20, i * 20 + 30, 0xFFFFF0, x3_gBattleHudBenchStepTable[i].name);
        } else {
            x3_xglFontPrint(0, 0, 0xFFFFF0, (const char *)x3_gBattleHudBenchCursorOffBlock);
            x3_xglFontPrint(30, i * 20 + 30, 0xFFFFF0, x3_gBattleHudBenchStepTable[i].name);
        }
    }
}

const unsigned int x3_gBattleHudBenchTitleBlock[4] = {0x10E030Du, 0x80000001u, 793, 0};

const char x3_gBattleHudBenchBanner[24] = "*** NAKAJIMA_TEST ***";

const unsigned int x3_gBattleHudBenchBannerBlock[4] = {0x10E030Du, 1, 0x190C0C12u, 3};

/* JP: ×ボタンでもExit
 * EN: Exit also works with the cross button */
const char x3_gBattleHudBenchExitHint[24] = "\xa1"
                                         "\xdf"
                                         "\xa5"
                                         "\xdc"
                                         "\xa5"
                                         "\xbf"
                                         "\xa5"
                                         "\xf3"
                                         "\xa4"
                                         "\xc7"
                                         "\xa4"
                                         "\xe2"
                                         "Exit";

const unsigned int x3_gBattleHudBenchFooterBlock[4] = {0x10E030Du, 0x40000001u, 793, 0};

const unsigned int x3_gBattleHudBenchCursorOnBlock[2] = {0x7880480Cu, 0};

const unsigned int x3_gBattleHudBenchCursorOffBlock[4] = {0x8080800Cu, 0, 0, 0};

/* JP: クレスケンスススス
 * EN: Crescens (name label) */
const char x3_gCrescensNameText[24] = "\xa5"
                                   "\xaf"
                                   "\xa5"
                                   "\xec"
                                   "\xa5"
                                   "\xb9"
                                   "\xa5"
                                   "\xb1"
                                   "\xa5"
                                   "\xf3"
                                   "\xa5"
                                   "\xb9"
                                   "\xa5"
                                   "\xb9"
                                   "\xa5"
                                   "\xb9"
                                   "\xa5"
                                   "\xb9";

const char x3_gEsZebulunNameText[16] = "E.S.Zebulun";

const char x3_gEsAsherNameText[16] = "E.S.Asher";

const char x3_gEsReubenNameText[16] = "E.S.Reuben";

/* JP: 戦闘から離脱します。
 * EN: Leaves the battle. */
const char x3_gBattleLeaveDescText[24] = "\xc0"
                                      "\xef"
                                      "\xc6"
                                      "\xae"
                                      "\xa4"
                                      "\xab"
                                      "\xa4"
                                      "\xe9"
                                      "\xce"
                                      "\xa5"
                                      "\xc3"
                                      "\xa6"
                                      "\xa4"
                                      "\xb7"
                                      "\xa4"
                                      "\xde"
                                      "\xa4"
                                      "\xb9"
                                      "\xa1"
                                      "\xa3";

/* JP: 離脱
 * EN: Leave */
const char x3_gBattleLeaveLabelText[8] = "\xce"
                                      "\xa5"
                                      "\xc3"
                                      "\xa6";

/* JP: 作戦を変更します。
 * EN: Changes the tactics. */
const char x3_gTacticsDescText[24] = "\xba"
                                  "\xee"
                                  "\xc0"
                                  "\xef"
                                  "\xa4"
                                  "\xf2"
                                  "\xca"
                                  "\xd1"
                                  "\xb9"
                                  "\xb9"
                                  "\xa4"
                                  "\xb7"
                                  "\xa4"
                                  "\xde"
                                  "\xa4"
                                  "\xb9"
                                  "\xa1"
                                  "\xa3";

/* JP: 作戦
 * EN: Tactics */
const char x3_gTacticsLabelText[8] = "\xba"
                                  "\xee"
                                  "\xc0"
                                  "\xef";

/* JP: 武器を変更します。
 * EN: Changes the weapon. */
const char x3_gWeaponChangeDescText[24] = "\xc9"
                                       "\xf0"
                                       "\xb4"
                                       "\xef"
                                       "\xa4"
                                       "\xf2"
                                       "\xca"
                                       "\xd1"
                                       "\xb9"
                                       "\xb9"
                                       "\xa4"
                                       "\xb7"
                                       "\xa4"
                                       "\xde"
                                       "\xa4"
                                       "\xb9"
                                       "\xa1"
                                       "\xa3";

/* JP: 武器変更
 * EN: Change weapon */
const char x3_gWeaponChangeLabelText[16] = "\xc9"
                                        "\xf0"
                                        "\xb4"
                                        "\xef"
                                        "\xca"
                                        "\xd1"
                                        "\xb9"
                                        "\xb9";

/* JP: 消費エネルギー選択ウィンドウを開きます。
 * EN: Opens the energy-cost selection window. */
const char x3_gChargeDescText[48] = "\xbe"
                                 "\xc3"
                                 "\xc8"
                                 "\xf1"
                                 "\xa5"
                                 "\xa8"
                                 "\xa5"
                                 "\xcd"
                                 "\xa5"
                                 "\xeb"
                                 "\xa5"
                                 "\xae"
                                 "\xa1"
                                 "\xbc"
                                 "\xc1"
                                 "\xaa"
                                 "\xc2"
                                 "\xf2"
                                 "\xa5"
                                 "\xa6"
                                 "\xa5"
                                 "\xa3"
                                 "\xa5"
                                 "\xf3"
                                 "\xa5"
                                 "\xc9"
                                 "\xa5"
                                 "\xa6"
                                 "\xa4"
                                 "\xf2"
                                 "\xb3"
                                 "\xab"
                                 "\xa4"
                                 "\xad"
                                 "\xa4"
                                 "\xde"
                                 "\xa4"
                                 "\xb9"
                                 "\xa1"
                                 "\xa3";

/* JP: チャージ
 * EN: Charge */
const char x3_gChargeLabelText[16] = "\xa5"
                                  "\xc1"
                                  "\xa5"
                                  "\xe3"
                                  "\xa1"
                                  "\xbc"
                                  "\xa5"
                                  "\xb8";

/* JP: アイテム選択ウィンドウを開きます。
 * EN: Opens the item selection window. */
const char x3_gItemDescText[40] = "\xa5"
                               "\xa2"
                               "\xa5"
                               "\xa4"
                               "\xa5"
                               "\xc6"
                               "\xa5"
                               "\xe0"
                               "\xc1"
                               "\xaa"
                               "\xc2"
                               "\xf2"
                               "\xa5"
                               "\xa6"
                               "\xa5"
                               "\xa3"
                               "\xa5"
                               "\xf3"
                               "\xa5"
                               "\xc9"
                               "\xa5"
                               "\xa6"
                               "\xa4"
                               "\xf2"
                               "\xb3"
                               "\xab"
                               "\xa4"
                               "\xad"
                               "\xa4"
                               "\xde"
                               "\xa4"
                               "\xb9"
                               "\xa1"
                               "\xa3";

/* JP: アイテム
 * EN: Item */
const char x3_gItemLabelText[16] = "\xa5"
                                "\xa2"
                                "\xa5"
                                "\xa4"
                                "\xa5"
                                "\xc6"
                                "\xa5"
                                "\xe0";

/* JP: 必殺技選択ウィンドウが開きます。
 * EN: Opens the special-move selection window. */
const char x3_gSpecialMoveDescText[40] = "\xc9"
                                      "\xac"
                                      "\xbb"
                                      "\xa6"
                                      "\xb5"
                                      "\xbb"
                                      "\xc1"
                                      "\xaa"
                                      "\xc2"
                                      "\xf2"
                                      "\xa5"
                                      "\xa6"
                                      "\xa5"
                                      "\xa3"
                                      "\xa5"
                                      "\xf3"
                                      "\xa5"
                                      "\xc9"
                                      "\xa5"
                                      "\xa6"
                                      "\xa4"
                                      "\xac"
                                      "\xb3"
                                      "\xab"
                                      "\xa4"
                                      "\xad"
                                      "\xa4"
                                      "\xde"
                                      "\xa4"
                                      "\xb9"
                                      "\xa1"
                                      "\xa3";

/* JP: アニマ覚醒
 * EN: Anima awakening */
const char x3_gAnimaAwakenLabelText[16] = "\xa5"
                                       "\xa2"
                                       "\xa5"
                                       "\xcb"
                                       "\xa5"
                                       "\xde"
                                       "\xb3"
                                       "\xd0"
                                       "\xc0"
                                       "\xc3";

/* JP: 通常攻撃を行います。
 * EN: Performs a normal attack. */
const char x3_gNormalAttackDescText[24] = "\xc4"
                                       "\xcc"
                                       "\xbe"
                                       "\xef"
                                       "\xb9"
                                       "\xb6"
                                       "\xb7"
                                       "\xe2"
                                       "\xa4"
                                       "\xf2"
                                       "\xb9"
                                       "\xd4"
                                       "\xa4"
                                       "\xa4"
                                       "\xa4"
                                       "\xde"
                                       "\xa4"
                                       "\xb9"
                                       "\xa1"
                                       "\xa3";

/* JP: 攻撃
 * EN: Attack */
const char x3_gAttackLabelText[8] = "\xb9"
                                 "\xb6"
                                 "\xb7"
                                 "\xe2";

/* JP: 戻ります。
 * EN: Goes back. */
const char x3_gBackDescText[16] = "\xcc"
                               "\xe1"
                               "\xa4"
                               "\xea"
                               "\xa4"
                               "\xde"
                               "\xa4"
                               "\xb9"
                               "\xa1"
                               "\xa3";

/* JP: 戻る
 * EN: Back */
const char x3_gBackLabelText[8] = "\xcc"
                               "\xe1"
                               "\xa4"
                               "\xeb";

/* JP: 特殊攻撃です。
 * EN: Special attack. */
const char x3_gSpecialAttackDescText[16] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "\xb9"
                                        "\xb6"
                                        "\xb7"
                                        "\xe2"
                                        "\xa4"
                                        "\xc7"
                                        "\xa4"
                                        "\xb9"
                                        "\xa1"
                                        "\xa3";

/* JP: 特殊
 * EN: Special */
const char x3_gSpecialLabelText[8] = "\xc6"
                                  "\xc3"
                                  "\xbc"
                                  "\xec";

/* JP: 射撃攻撃です。
 * EN: Shooting attack. */
const char x3_gShootAttackDescText[16] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "\xb9"
                                      "\xb6"
                                      "\xb7"
                                      "\xe2"
                                      "\xa4"
                                      "\xc7"
                                      "\xa4"
                                      "\xb9"
                                      "\xa1"
                                      "\xa3";

/* JP: 射撃
 * EN: Shoot */
const char x3_gShootLabelText[8] = "\xbc"
                                "\xcd"
                                "\xb7"
                                "\xe2";

/* JP: 格闘攻撃です。
 * EN: Melee attack. */
const char x3_gMeleeAttackDescText[16] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "\xb9"
                                      "\xb6"
                                      "\xb7"
                                      "\xe2"
                                      "\xa4"
                                      "\xc7"
                                      "\xa4"
                                      "\xb9"
                                      "\xa1"
                                      "\xa3";

/* JP: 格闘
 * EN: Melee */
const char x3_gMeleeLabelText[8] = "\xb3"
                                "\xca"
                                "\xc6"
                                "\xae";

/* JP: 戻る30
 * EN: Back 30 */
const char x3_gSlotLabelBackText30[8] = "\xcc"
                                     "\xe1"
                                     "\xa4"
                                     "\xeb"
                                     "30";

/* JP: 特殊29
 * EN: Special 29 */
const char x3_gSlotLabelSpecialText29[8] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "29";

/* JP: 射撃28
 * EN: Shoot 28 */
const char x3_gSlotLabelShootText28[8] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "28";

/* JP: 格闘27
 * EN: Melee 27 */
const char x3_gSlotLabelMeleeText27[8] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "27";

/* JP: 特殊26
 * EN: Special 26 */
const char x3_gSlotLabelSpecialText26[8] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "26";

/* JP: 射撃25
 * EN: Shoot 25 */
const char x3_gSlotLabelShootText25[8] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "25";

/* JP: 格闘24
 * EN: Melee 24 */
const char x3_gSlotLabelMeleeText24[8] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "24";

/* JP: 特殊23
 * EN: Special 23 */
const char x3_gSlotLabelSpecialText23[8] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "23";

/* JP: 射撃22
 * EN: Shoot 22 */
const char x3_gSlotLabelShootText22[8] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "22";

/* JP: 格闘21
 * EN: Melee 21 */
const char x3_gSlotLabelMeleeText21[8] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "21";

/* JP: 特殊20
 * EN: Special 20 */
const char x3_gSlotLabelSpecialText20[8] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "20";

/* JP: 射撃19
 * EN: Shoot 19 */
const char x3_gSlotLabelShootText19[8] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "19";

/* JP: 格闘18
 * EN: Melee 18 */
const char x3_gSlotLabelMeleeText18[8] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "18";

/* JP: 特殊17
 * EN: Special 17 */
const char x3_gSlotLabelSpecialText17[8] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "17";

/* JP: 射撃16
 * EN: Shoot 16 */
const char x3_gSlotLabelShootText16[8] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "16";

/* JP: 格闘15
 * EN: Melee 15 */
const char x3_gSlotLabelMeleeText15[8] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "15";

/* JP: 特殊14
 * EN: Special 14 */
const char x3_gSlotLabelSpecialText14[8] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "14";

/* JP: 射撃13
 * EN: Shoot 13 */
const char x3_gSlotLabelShootText13[8] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "13";

/* JP: 格闘12
 * EN: Melee 12 */
const char x3_gSlotLabelMeleeText12[8] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "12";

/* JP: 特殊11
 * EN: Special 11 */
const char x3_gSlotLabelSpecialText11[8] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "11";

/* JP: 射撃10
 * EN: Shoot 10 */
const char x3_gSlotLabelShootText10[8] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "10";

/* JP: 格闘9
 * EN: Melee 9 */
const char x3_gSlotLabelMeleeText09[8] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "9";

/* JP: 特殊8
 * EN: Special 8 */
const char x3_gSlotLabelSpecialText08[8] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "8";

/* JP: 射撃7
 * EN: Shoot 7 */
const char x3_gSlotLabelShootText07[8] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "7";

/* JP: 格闘6
 * EN: Melee 6 */
const char x3_gSlotLabelMeleeText06[8] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "6";

/* JP: 特殊5
 * EN: Special 5 */
const char x3_gSlotLabelSpecialText05[8] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "5";

/* JP: 射撃4
 * EN: Shoot 4 */
const char x3_gSlotLabelShootText04[8] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "4";

/* JP: 格闘3
 * EN: Melee 3 */
const char x3_gSlotLabelMeleeText03[8] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "3";

/* JP: 特殊2
 * EN: Special 2 */
const char x3_gSlotLabelSpecialText02[8] = "\xc6"
                                        "\xc3"
                                        "\xbc"
                                        "\xec"
                                        "2";

/* JP: 射撃1
 * EN: Shoot 1 */
const char x3_gSlotLabelShootText01[8] = "\xbc"
                                      "\xcd"
                                      "\xb7"
                                      "\xe2"
                                      "1";

/* JP: 格闘0
 * EN: Melee 0 */
const char x3_gSlotLabelMeleeText00[8] = "\xb3"
                                      "\xca"
                                      "\xc6"
                                      "\xae"
                                      "0";

/* JP: 命令します。
 * EN: Gives the order. */
const char x3_gCommandOrderDescText[16] = "\xcc"
                                       "\xbf"
                                       "\xce"
                                       "\xe1"
                                       "\xa4"
                                       "\xb7"
                                       "\xa4"
                                       "\xde"
                                       "\xa4"
                                       "\xb9"
                                       "\xa1"
                                       "\xa3";

/* JP: 防衛します。
 * EN: Defends. */
const char x3_gCommandDefendDescText[16] = "\xcb"
                                        "\xc9"
                                        "\xb1"
                                        "\xd2"
                                        "\xa4"
                                        "\xb7"
                                        "\xa4"
                                        "\xde"
                                        "\xa4"
                                        "\xb9"
                                        "\xa1"
                                        "\xa3";

/* JP: 殲滅します。
 * EN: Annihilates. */
const char x3_gCommandAnnihilateDescText[16] = "\xdd"
                                            "\xd3"
                                            "\xcc"
                                            "\xc7"
                                            "\xa4"
                                            "\xb7"
                                            "\xa4"
                                            "\xde"
                                            "\xa4"
                                            "\xb9"
                                            "\xa1"
                                            "\xa3";

/* JP: 警戒します。
 * EN: Stays on alert. */
const char x3_gCommandAlertDescText[16] = "\xb7"
                                       "\xd9"
                                       "\xb2"
                                       "\xfc"
                                       "\xa4"
                                       "\xb7"
                                       "\xa4"
                                       "\xde"
                                       "\xa4"
                                       "\xb9"
                                       "\xa1"
                                       "\xa3";

/* JP: 命令
 * EN: Order */
const char x3_gCommandOrderLabelText[8] = "\xcc"
                                       "\xbf"
                                       "\xce"
                                       "\xe1";

/* JP: 防衛
 * EN: Defend */
const char x3_gCommandDefendLabelText[8] = "\xcb"
                                        "\xc9"
                                        "\xb1"
                                        "\xd2";

/* JP: 殲滅
 * EN: Annihilate */
const char x3_gCommandAnnihilateLabelText[8] = "\xdd"
                                            "\xd3"
                                            "\xcc"
                                            "\xc7";

/* JP: 警戒
 * EN: Alert */
const char x3_gCommandAlertLabelText[8] = "\xb7"
                                       "\xd9"
                                       "\xb2"
                                       "\xfc";

const char x3_gReubenNameText[8] = "REUBEN";

/* JP: メッセージ\nてすとてすとてすと\nてすとてすとてすとてす\nです。\n\000\000\000\000\000技名の\n改行テスト
 * EN: Message record: name ASHER, a float, then the message text */
const char x3_gAsherMessageRecord[112] = "ASHER\x00"
                                      "\x00"
                                      "\x00"
                                      "<\xa1"
                                      "\xfb"
                                      ">\xa5"
                                      "\xe1"
                                      "\xa5"
                                      "\xc3"
                                      "\xa5"
                                      "\xbb"
                                      "\xa1"
                                      "\xbc"
                                      "\xa5"
                                      "\xb8"
                                      "\\n\xa4"
                                      "\xc6"
                                      "\xa4"
                                      "\xb9"
                                      "\xa4"
                                      "\xc8"
                                      "\xa4"
                                      "\xc6"
                                      "\xa4"
                                      "\xb9"
                                      "\xa4"
                                      "\xc8"
                                      "\xa4"
                                      "\xc6"
                                      "\xa4"
                                      "\xb9"
                                      "\xa4"
                                      "\xc8"
                                      "\\n\xa4"
                                      "\xc6"
                                      "\xa4"
                                      "\xb9"
                                      "\xa4"
                                      "\xc8"
                                      "\xa4"
                                      "\xc6"
                                      "\xa4"
                                      "\xb9"
                                      "\xa4"
                                      "\xc8"
                                      "\xa4"
                                      "\xc6"
                                      "\xa4"
                                      "\xb9"
                                      "\xa4"
                                      "\xc8"
                                      "\xa4"
                                      "\xc6"
                                      "\xa4"
                                      "\xb9"
                                      "\\n\xa4"
                                      "\xc7"
                                      "\xa4"
                                      "\xb9"
                                      "\xa1"
                                      "\xa3"
                                      "\x0a"
                                      "\x00"
                                      "\x00"
                                      "\x00"
                                      "\x00"
                                      "\x00"
                                      "\xb5"
                                      "\xbb"
                                      "\xcc"
                                      "\xbe"
                                      "\xa4"
                                      "\xce"
                                      "\\n\xb2"
                                      "\xfe"
                                      "\xb9"
                                      "\xd4"
                                      "\xa5"
                                      "\xc6"
                                      "\xa5"
                                      "\xb9"
                                      "\xa5"
                                      "\xc8";

/* Render step table: three records pairing each menu row's handler and label. */
RenderStepRecord x3_gBattleHudBenchStepTable[3] = {
    {x3_dataModeRunFromDebugMenu, "EventViewer Test"},
    {x3_battleHudBenchSetup, "Battle test Robo"},
    {0, "Exit"},
};

BenchStepFn x3_gRenderCallback = 0;


typedef struct Ring440 {
    s32 headerWord;
    s32 *table;
    s32 reserved08;
    u8 mode;
    u8 count;
    s16 pad_0E;
    s16 x;
    s16 y;
    s16 w;
    s16 h;
    s16 pad_18;
    s16 z;
    s16 last;
    s16 pad_1E;
} Ring440;

typedef struct EsSlotRecord {
    const char *name;
    s32 maxHp;
    s32 hp;
    s32 maxEp;
    s32 ep;
    s32 atk;
    s32 def;
    s32 pad_1C;
    s32 pad_20;
    s32 pad_24;
    s32 flag;
    s32 pad_2C;
    s32 pad_30;
    s32 pad_34;
    s32 pad_38;
    s32 pad_3C;
} EsSlotRecord;

extern s32 x3_gBattleHudBenchState;
extern void x3_xglRenderClearFrame(void);
static EsSlotRecord gBattleHudBenchEsSlots[4];
static Ring440 gBattleHudBenchRing;
static s16 sBattleHudBenchRingBounds[4];
static EsChoiceEntry gBattleHudBenchEntry;
static EsGaugeRequest sBattleHudBenchPlaneRingParams;
extern const char *x3_gBattleHudBenchEsNames[];
extern s32 *x3_gBattleHudBenchValuePrefixDesc[];
extern PackCall x3_gBattleHudBenchModeACalls[];
extern EsChoiceEntry x3_gBattleHudBenchEntryTemplate;
extern s32 x3_gBattleHudBenchRingTable[];
extern s32 x3_gBattleHudBenchMenuRow;
extern s32 x3_gBattleHudBenchTestArmed;
static s32 sBattleHudBenchSetupComplete;
static s32 sBattleHudBenchResetWordA;
static s32 sBattleHudBenchResetWordB;
static s32 gBattleHudBenchSlotIndex;
extern s32 x3_battleHudBenchFrame(void);
extern void x3_sceneEnter(void);
void x3_valueTableStorePrefix(s32 *slotLevels);
extern void x3_esHudSetCommandListLayer(s32 n);
extern void x3_esHudSetUnitPanelLayer(s32 a, s32 b);
extern void x3_esHudSetGaugeLayer(s32 n);
extern void x3_esHudSetCounterBoxLayer(s32 n);
extern void x3_esHudSetSceneGroupsLayer(s32 n);
extern void x3_esHudSetKeyGuideLayer(s32 n);
extern void x3_esHudSetSheetFrameLayer(s32 n);
extern void x3_counterBoxReset(void);
extern void x3_mainSequenceStart(void);
extern void x3_publishedCountSet(s32 count);
extern void x3_hudResetSceneGroupsAndDamageNumbers(void);

#define gEsSlots gBattleHudBenchEsSlots

/* Setup of the HUD bench ("Battle test Robo" row): clears the frame, sets the test stats of the four E.S. slots (names
 * from gBattleHudBenchEsNames), sets up the party tables and the planes, then installs battleHudBenchFrame as the
 * render callback. */
s32 x3_battleHudBenchSetup(void) {
        x3_xglRenderClearFrame();
    x3_xglRenderClearColor(0x505050);
    x3_gBattleHudBenchTestArmed = 1;
    x3_gBattleHudBenchState = 0;
    sBattleHudBenchResetWordA = 0;
    sBattleHudBenchResetWordB = 0;
    sBattleHudBenchSetupComplete = 1;
    gEsSlots[0].name = x3_gBattleHudBenchEsNames[0];
    gEsSlots[0].maxHp = 99999;
    gEsSlots[0].hp = 99999;
    gEsSlots[0].maxEp = 999;
    gEsSlots[0].ep = 999;
    gEsSlots[0].atk = 50;
    gEsSlots[0].def = 100;
    gEsSlots[1].name = x3_gBattleHudBenchEsNames[1];
    gEsSlots[1].maxHp = 9999;
    gEsSlots[1].hp = 99999;
    gEsSlots[1].maxEp = 99;
    gEsSlots[1].ep = 999;
    gEsSlots[1].atk = 170;
    gEsSlots[1].def = 200;
    gEsSlots[2].name = x3_gBattleHudBenchEsNames[2];
    gEsSlots[2].maxHp = 999;
    gEsSlots[2].hp = 99999;
    gEsSlots[2].maxEp = 9;
    gEsSlots[2].ep = 999;
    gEsSlots[2].atk = 270;
    gEsSlots[2].def = 300;
    gEsSlots[2].flag = 1;
    gEsSlots[3].name = x3_gBattleHudBenchEsNames[3];
    gEsSlots[3].maxHp = 99999;
    gEsSlots[3].hp = 99999;
    gEsSlots[3].maxEp = 999;
    gEsSlots[3].ep = 999;
    gEsSlots[3].atk = 30;
    gEsSlots[3].def = 100;
    x3_sceneEnter();
    x3_packAppendCallsModeA(x3_gBattleHudBenchModeACalls, 7);
    x3_valueTableStorePrefix(x3_gBattleHudBenchValuePrefixDesc[0]);
    x3_sceneSlotRecordApply(1, (SlotSetRecord *)&gBattleHudBenchEsSlots[0]);
    x3_sceneSlotRecordApply(2, (SlotSetRecord *)&gBattleHudBenchEsSlots[1]);
    x3_sceneSlotRecordApply(3, (SlotSetRecord *)&gBattleHudBenchEsSlots[2]);
    x3_sceneSlotRecordApply(5, (SlotSetRecord *)&gBattleHudBenchEsSlots[3]);
    x3_esHudSetCommandListLayer(1);
    x3_esHudSetUnitPanelLayer(4, 1);
    x3_esHudSetUnitPanelLayer(5, 1);
    x3_esHudSetGaugeLayer(1);
    x3_esHudSetCounterBoxLayer(1);
    x3_esHudSetSceneGroupsLayer(1);
    x3_esHudSetKeyGuideLayer(1);
    x3_esHudSetSheetFrameLayer(1);
    x3_publishedCountSet(13);
    gBattleHudBenchSlotIndex = 1;
    gBattleHudBenchRing.x = 29144;
    gBattleHudBenchRing.table = x3_gBattleHudBenchRingTable;
    gBattleHudBenchRing.y = 30776;
    gBattleHudBenchRing.w = 1600;
    gBattleHudBenchRing.h = 800;
    gBattleHudBenchRing.mode = 2;
    gBattleHudBenchRing.count = 10;
    gBattleHudBenchRing.z = 100;
    gBattleHudBenchRing.last = 0;
    sBattleHudBenchRingBounds[0] = 29144;
    sBattleHudBenchRingBounds[1] = 29656;
    sBattleHudBenchRingBounds[2] = 29400;
    sBattleHudBenchRingBounds[3] = -32680;
    sBattleHudBenchPlaneRingParams.currentEn = 500;
    sBattleHudBenchPlaneRingParams.maxEn = 999;
    x3_gBattleHudBenchMenuRow = 0;
    x3_esEnGaugeSetup(&sBattleHudBenchPlaneRingParams);
    {
        gBattleHudBenchEntry = x3_gBattleHudBenchEntryTemplate;
    }
    x3_hudResetSceneGroupsAndDamageNumbers();
    x3_counterBoxReset();
    x3_mainSequenceStart();
    x3_gRenderCallback = x3_battleHudBenchFrame;
    return 0;
}

#define gGameLoopCallback (x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_GAME_LOOP])
extern void x3_mainCallbackHookClear(void);
extern void x3_xglRenderIoBegin(void);

/* Exit step of the battle test: clears the game-loop hooks and the frame. The state gBattleHudBenchState selects
 * the next step: 1 reopens battleHudBenchOpen, 2 finishes the test (returns 1). */
s32 x3_battleHudBenchExit(void) {
    s32 isExitRequested;

    isExitRequested = 0;
    gGameLoopCallback = 0;
    x3_mainCallbackHookClear();
    x3_xglRenderClearFrame();
    x3_xglRenderClearColor(0x000000);
    x3_xglRenderIoBegin();
    switch (x3_gBattleHudBenchState) {
    case 0: break;
    case 1: x3_gRenderCallback = x3_battleHudBenchOpen; break;
    case 2: isExitRequested = 1; break;
    }
    return isExitRequested;
}

s32 x3_battleHudBenchFrame(void);

extern const char *x3_gBattleHudBenchVoiceText;
extern const char *x3_gBattleHudBenchLayoutText;
static s32 sBattleHudBenchCrossResetWords[2];
static s32 sBattleHudBenchModeBArmWords[44];
extern PackCall x3_gBattleHudBenchModeBCalls[];
extern PackCall x3_gBattleHudBenchModeBLongCalls[];
extern s32 x3_padCirclePressedAlone(s32 button);
extern s32 x3_battleMessageIsOpen(void);
extern void x3_battleMessageAdvance(void);
extern s32 x3_commandListGetCurrentField(void);
extern void x3_commandListStepCurrent(s32 step);
extern void x3_commandListFlushCurrent(void);
extern void x3_commandListFinishCurrent(void);
extern void x3_packDispatchUpdate(s32 n);
extern void x3_packSetModeAndArm(s32 n);
extern void x3_battleMessageStart(s32 a, s32 b, const char *textSource);
extern void x3_actionBannerInit(void);
extern void x3_actionBannerSetText(const char *text);
extern void x3_actionBannerSetIcon(s32 flag);
extern void x3_esBonusBannerEnd(void);
extern void x3_mainActorPrepare(void);
extern void x3_mainSelectEntry(EsChoiceEntry *entry);
extern void x3_slotEntryClear(s32 slot, s32 kind);
extern void x3_recordListFlush(s32 *records, s32 count);
extern s32 x3_mainReadPackCurrentField(void);
extern void x3_slotUsedFlagsClearAll(void);
extern void x3_slotMarkUsed(s32 usedSlotId);
extern void x3_mainFrameUpdate(void);
extern void x3_pointerRingSetOrigin(PointerRingOrigin origin);
extern void x3_categoryListNoop(void);
void x3_battleHudBenchInput(void);

/* Per-frame step of the battle test: runs the input step, reads the current pack field, refreshes the
 * ES slot tables and the voice origin, then switches to battleHudBenchExit when gBattleHudBenchState is set. */
s32 x3_battleHudBenchFrame(void) {
    PointerRingOrigin voiceOrigin;
    s32 packField;
    f32 originY;

    originY = 200.0f;
    x3_battleHudBenchInput();
    packField = x3_mainReadPackCurrentField();
    if (packField == 1) {
        sBattleHudBenchPlaneRingParams.queuePosition = packField;
        sBattleHudBenchPlaneRingParams.pairs[0].name = x3_gBattleHudBenchModeBCalls[0].text;
        sBattleHudBenchPlaneRingParams.pairs[0].cost = 100;
        sBattleHudBenchPlaneRingParams.pairs[20].name = x3_gBattleHudBenchModeBCalls[1].text;
        sBattleHudBenchPlaneRingParams.pairs[20].cost = x3_gBattleHudBenchModeBCalls[1].w8;
    }
    x3_esEnGaugeSetup(&sBattleHudBenchPlaneRingParams);
    x3_packAppendCallsModeA(x3_gBattleHudBenchModeACalls, 7);
    x3_sceneSlotRecordApply(1, (SlotSetRecord *)&gBattleHudBenchEsSlots[0]);
    x3_sceneSlotRecordApply(2, (SlotSetRecord *)&gBattleHudBenchEsSlots[1]);
    x3_sceneSlotRecordApply(3, (SlotSetRecord *)&gBattleHudBenchEsSlots[2]);
    x3_sceneSlotRecordApply(5, (SlotSetRecord *)&gBattleHudBenchEsSlots[3]);
    x3_slotUsedFlagsClearAll();
    x3_slotMarkUsed(gBattleHudBenchSlotIndex);
    x3_mainFrameUpdate();
    voiceOrigin.x = 100.0f;
    voiceOrigin.y = originY;
    x3_pointerRingSetOrigin(voiceOrigin);
    x3_categoryListNoop();
    if (x3_gBattleHudBenchState != 0) {
        x3_gRenderCallback = x3_battleHudBenchExit;
    }
    return 0;
}

/* Input step of the battle test: the D-pad moves the menu row (gBattleHudBenchMenuRow) and the slot
 * (gBattleHudBenchSlotIndex), circle runs the action of the current pack field, and the other buttons clear, reset or
 * flush. */
void x3_battleHudBenchInput(void) {
    s32 packetWords[4];
    s32 packetBytes;
    PadRecord *port0Pad;

    if ((x3_PadData[0].held & PAD_L1) != 0 && (x3_PadData[0].held & PAD_L2) != 0 &&
        (x3_PadData[0].heldAndPressed & 0x90A) == 0x90A) {
        x3_gBattleHudBenchState = 2;
    }
    if ((x3_PadData[0].repeated & PAD_UP) != 0) {
        x3_packDispatchUpdate(1);
        x3_gBattleHudBenchMenuRow = x3_gBattleHudBenchMenuRow - 1;
        if (x3_gBattleHudBenchMenuRow < 0) {
            x3_gBattleHudBenchMenuRow = 0;
        }
    } else if ((x3_PadData[0].repeated & PAD_DOWN) != 0) {
        x3_packDispatchUpdate(2);
        x3_gBattleHudBenchMenuRow = x3_gBattleHudBenchMenuRow + 1;
        if (x3_gBattleHudBenchMenuRow >= 4) {
            x3_gBattleHudBenchMenuRow = 3;
        }
    }
    if ((x3_PadData[0].repeated & PAD_LEFT) != 0) {
        gBattleHudBenchSlotIndex = gBattleHudBenchSlotIndex - 1;
        if (gBattleHudBenchSlotIndex < 0) {
            gBattleHudBenchSlotIndex = 0;
        }
        x3_packDispatchUpdate(4);
    } else if ((x3_PadData[0].repeated & PAD_RIGHT) != 0) {
        gBattleHudBenchSlotIndex = gBattleHudBenchSlotIndex + 1;
        if (gBattleHudBenchSlotIndex >= 11) {
            gBattleHudBenchSlotIndex = 10;
        }
        x3_packDispatchUpdate(3);
    }
    if (x3_padCirclePressedAlone(PAD_CIRCLE) != 0) {
        if (x3_battleMessageIsOpen() != 0) {
            x3_battleMessageAdvance();
        } else {
            switch (x3_commandListGetCurrentField()) {
            case 1:
                x3_packAppendCallsModeB(x3_gBattleHudBenchModeBCalls, 3);
                x3_packSetModeAndArm(1);
                x3_commandListStepCurrent(0);
                sBattleHudBenchModeBArmWords[0] = 1;
                break;
            case 2:
                x3_packAppendCallsModeB(x3_gBattleHudBenchModeBCalls, 3);
                x3_packSetModeAndArm(5);
                x3_commandListStepCurrent(1);
                break;
            case 3:
                x3_packAppendCallsModeB(x3_gBattleHudBenchModeBLongCalls, 31);
                x3_packSetModeAndArm(2);
                x3_commandListStepCurrent(2);
                break;
            case 4:
                x3_packAppendCallsModeB(x3_gBattleHudBenchModeBCalls, 3);
                x3_packSetModeAndArm(3);
                break;
            case 5:
                x3_mainSelectEntry(&gBattleHudBenchEntry);
                x3_packSetModeAndArm(7);
                break;
            case 6:
                x3_esChoicePanelBind(&gBattleHudBenchEntry);
                x3_packSetModeAndArm(7);
                break;
            case 7:
                x3_packAppendCallsModeB(x3_gBattleHudBenchModeBCalls, 3);
                x3_packSetModeAndArm(6);
                break;
            }
        }
    }
    if (x3_padCirclePressedAlone(PAD_CROSS) != 0) {
        x3_mainActorPrepare();
        sBattleHudBenchCrossResetWords[0] = 0;
    }
    if (x3_padCirclePressedAlone(PAD_TRIANGLE) != 0) {
        x3_battleMessageStart(-1, 150, x3_gBattleHudBenchVoiceText);
        x3_actionBannerInit();
        x3_actionBannerSetText(x3_gBattleHudBenchLayoutText);
        x3_actionBannerSetIcon(0);
        x3_esBonusBannerShow(2);
    }
    if (x3_padCirclePressedAlone(PAD_SQUARE) != 0) {
        x3_actionBannerInit();
        x3_esBonusBannerEnd();
    }
    if (x3_padCirclePressedAlone(PAD_START) != 0) {
        x3_gBattleHudBenchState = 1;
    }
    port0Pad = x3_PadData;
    if ((port0Pad->pressed & PAD_R2) != 0) {
        x3_slotEntryClear(gBattleHudBenchSlotIndex, 4);
    }
    if ((port0Pad->pressed & PAD_L2) != 0) {
        x3_valueTableStorePrefix(x3_gBattleHudBenchValuePrefixDesc[0]);
        x3_hudResetSceneGroupsAndDamageNumbers();
    }
    if ((port0Pad->pressed & PAD_L1) != 0) {
        packetBytes = 16;
        memset(packetWords, 0, packetBytes);
        packetWords[0] = 132;
        packetWords[1] = packetBytes;
        packetWords[2] = 13;
        x3_recordListFlush(packetWords, 3);
    }
    if ((port0Pad->groupRepeated & PAD_SQUARE) != 0) {
        x3_commandListFlushCurrent();
    }
    if ((port0Pad->groupRepeated & PAD_CIRCLE) != 0) {
        x3_commandListFinishCurrent();
    }
}

extern const char x3_gCrescensNameText[];
extern const char x3_gEsZebulunNameText[];
extern const char x3_gEsAsherNameText[];
extern const char x3_gEsReubenNameText[];
extern const char x3_gBattleLeaveDescText[];
extern const char x3_gBattleLeaveLabelText[];
extern const char x3_gTacticsDescText[];
extern const char x3_gTacticsLabelText[];
extern const char x3_gWeaponChangeDescText[];
extern const char x3_gWeaponChangeLabelText[];
extern const char x3_gChargeDescText[];
extern const char x3_gChargeLabelText[];
extern const char x3_gItemDescText[];
extern const char x3_gItemLabelText[];
extern const char x3_gSpecialMoveDescText[];
extern const char x3_gAnimaAwakenLabelText[];
extern const char x3_gNormalAttackDescText[];
extern const char x3_gAttackLabelText[];
extern const char x3_gBackDescText[];
extern const char x3_gBackLabelText[];
extern const char x3_gSpecialAttackDescText[];
extern const char x3_gSpecialLabelText[];
extern const char x3_gShootAttackDescText[];
extern const char x3_gShootLabelText[];
extern const char x3_gMeleeAttackDescText[];
extern const char x3_gMeleeLabelText[];
extern const char x3_gSlotLabelBackText30[];
extern const char x3_gSlotLabelSpecialText29[];
extern const char x3_gSlotLabelShootText28[];
extern const char x3_gSlotLabelMeleeText27[];
extern const char x3_gSlotLabelSpecialText26[];
extern const char x3_gSlotLabelShootText25[];
extern const char x3_gSlotLabelMeleeText24[];
extern const char x3_gSlotLabelSpecialText23[];
extern const char x3_gSlotLabelShootText22[];
extern const char x3_gSlotLabelMeleeText21[];
extern const char x3_gSlotLabelSpecialText20[];
extern const char x3_gSlotLabelShootText19[];
extern const char x3_gSlotLabelMeleeText18[];
extern const char x3_gSlotLabelSpecialText17[];
extern const char x3_gSlotLabelShootText16[];
extern const char x3_gSlotLabelMeleeText15[];
extern const char x3_gSlotLabelSpecialText14[];
extern const char x3_gSlotLabelShootText13[];
extern const char x3_gSlotLabelMeleeText12[];
extern const char x3_gSlotLabelSpecialText11[];
extern const char x3_gSlotLabelShootText10[];
extern const char x3_gSlotLabelMeleeText09[];
extern const char x3_gSlotLabelSpecialText08[];
extern const char x3_gSlotLabelShootText07[];
extern const char x3_gSlotLabelMeleeText06[];
extern const char x3_gSlotLabelSpecialText05[];
extern const char x3_gSlotLabelShootText04[];
extern const char x3_gSlotLabelMeleeText03[];
extern const char x3_gSlotLabelSpecialText02[];
extern const char x3_gSlotLabelShootText01[];
extern const char x3_gSlotLabelMeleeText00[];
extern const char x3_gCommandOrderDescText[];
extern const char x3_gCommandDefendDescText[];
extern const char x3_gCommandAnnihilateDescText[];
extern const char x3_gCommandAlertDescText[];
extern const char x3_gCommandOrderLabelText[];
extern const char x3_gCommandDefendLabelText[];
extern const char x3_gCommandAnnihilateLabelText[];
extern const char x3_gCommandAlertLabelText[];
extern const char x3_gReubenNameText[];
extern const char x3_gAsherMessageRecord[];

const char *x3_gBattleHudBenchEsNames[6] = {x3_gEsReubenNameText, x3_gEsAsherNameText,  x3_gEsZebulunNameText,
                                         x3_gEsReubenNameText, x3_gCrescensNameText, 0};

s32 x3_gBattleHudBenchValuePrefix[12] = {
    16, 16, 16, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

s32 *x3_gBattleHudBenchValuePrefixDesc[4] = {
    x3_gBattleHudBenchValuePrefix,
    0,
    0,
    0,
};

PackCall x3_gBattleHudBenchModeACalls[7] = {
    {x3_gAttackLabelText,       x3_gNormalAttackDescText, 0, 0, 1, 1},
    {x3_gAnimaAwakenLabelText,  x3_gSpecialMoveDescText,  0, 0, 1, 2},
    {x3_gItemLabelText,         x3_gItemDescText,         0, 0, 1, 3},
    {x3_gChargeLabelText,       x3_gChargeDescText,       0, 0, 1, 4},
    {x3_gWeaponChangeLabelText, x3_gWeaponChangeDescText, 0, 0, 1, 5},
    {x3_gTacticsLabelText,      x3_gTacticsDescText,      0, 0, 1, 6},
    {x3_gBattleLeaveLabelText,  x3_gBattleLeaveDescText,  0, 0, 1, 7},
};

PackCall x3_gBattleHudBenchModeBCalls[4] = {
    {x3_gMeleeLabelText,   x3_gMeleeAttackDescText,   100, 1, 10, 0},
    {x3_gShootLabelText,   x3_gShootAttackDescText,   200, 1, 11, 0},
    {x3_gSpecialLabelText, x3_gSpecialAttackDescText, 300, 0, 12, 0},
    {x3_gBackLabelText,    x3_gBackDescText,          0,   0, 13, 0},
};

PackCall x3_gBattleHudBenchModeBLongCalls[31] = {
    {x3_gSlotLabelMeleeText00,   x3_gMeleeAttackDescText,   10, 1, 100, 0},
    {x3_gSlotLabelShootText01,   x3_gShootAttackDescText,   20, 1, 101, 0},
    {x3_gSlotLabelSpecialText02, x3_gSpecialAttackDescText, 30, 0, 102, 0},
    {x3_gSlotLabelMeleeText03,   x3_gMeleeAttackDescText,   10, 1, 103, 0},
    {x3_gSlotLabelShootText04,   x3_gShootAttackDescText,   20, 1, 104, 0},
    {x3_gSlotLabelSpecialText05, x3_gSpecialAttackDescText, 30, 0, 105, 0},
    {x3_gSlotLabelMeleeText06,   x3_gMeleeAttackDescText,   10, 1, 106, 0},
    {x3_gSlotLabelShootText07,   x3_gShootAttackDescText,   20, 1, 107, 0},
    {x3_gSlotLabelSpecialText08, x3_gSpecialAttackDescText, 30, 0, 108, 0},
    {x3_gSlotLabelMeleeText09,   x3_gMeleeAttackDescText,   10, 1, 109, 0},
    {x3_gSlotLabelShootText10,   x3_gShootAttackDescText,   20, 1, 110, 0},
    {x3_gSlotLabelSpecialText11, x3_gSpecialAttackDescText, 30, 0, 111, 0},
    {x3_gSlotLabelMeleeText12,   x3_gMeleeAttackDescText,   10, 1, 112, 0},
    {x3_gSlotLabelShootText13,   x3_gShootAttackDescText,   20, 1, 113, 0},
    {x3_gSlotLabelSpecialText14, x3_gSpecialAttackDescText, 30, 0, 114, 0},
    {x3_gSlotLabelMeleeText15,   x3_gMeleeAttackDescText,   10, 1, 115, 0},
    {x3_gSlotLabelShootText16,   x3_gShootAttackDescText,   20, 1, 116, 0},
    {x3_gSlotLabelSpecialText17, x3_gSpecialAttackDescText, 30, 0, 117, 0},
    {x3_gSlotLabelMeleeText18,   x3_gMeleeAttackDescText,   10, 1, 118, 0},
    {x3_gSlotLabelShootText19,   x3_gShootAttackDescText,   20, 1, 119, 0},
    {x3_gSlotLabelSpecialText20, x3_gSpecialAttackDescText, 30, 0, 120, 0},
    {x3_gSlotLabelMeleeText21,   x3_gMeleeAttackDescText,   10, 1, 121, 0},
    {x3_gSlotLabelShootText22,   x3_gShootAttackDescText,   20, 1, 122, 0},
    {x3_gSlotLabelSpecialText23, x3_gSpecialAttackDescText, 30, 0, 123, 0},
    {x3_gSlotLabelMeleeText24,   x3_gMeleeAttackDescText,   10, 1, 124, 0},
    {x3_gSlotLabelShootText25,   x3_gShootAttackDescText,   20, 1, 125, 0},
    {x3_gSlotLabelSpecialText26, x3_gSpecialAttackDescText, 30, 0, 126, 0},
    {x3_gSlotLabelMeleeText27,   x3_gMeleeAttackDescText,   10, 1, 127, 0},
    {x3_gSlotLabelShootText28,   x3_gShootAttackDescText,   20, 1, 128, 0},
    {x3_gSlotLabelSpecialText29, x3_gSpecialAttackDescText, 30, 0, 129, 0},
    {x3_gSlotLabelBackText30,    x3_gBackDescText,          0,  0, 130, 0},
};

EsChoiceEntry x3_gBattleHudBenchEntryTemplate = {
    x3_gAsherMessageRecord,
    x3_gReubenNameText,
    {x3_gCommandAlertLabelText, x3_gCommandAnnihilateLabelText, x3_gCommandDefendLabelText, x3_gCommandOrderLabelText},
    {x3_gCommandAlertDescText, x3_gCommandAnnihilateDescText, x3_gCommandDefendDescText, x3_gCommandOrderDescText},
};

s32 x3_gBattleHudBenchState = 0;
const char *x3_gBattleHudBenchVoiceText = x3_gAsherMessageRecord + 8;
const char *x3_gBattleHudBenchLayoutText = x3_gAsherMessageRecord + 0x50;
s32 x3_gBattleHudBenchMenuRow = 0;
s32 x3_gBattleHudBenchRingTable[2] = {0x5045, 1};

/* .bss/.sbss, autobss: the uninitialized data of this file, in address order. */
s32 x3_gBattleHudBenchTestArmed;
static s32 sBattleHudBenchSetupComplete;
static s32 sBattleHudBenchResetWordA;
static s32 sBattleHudBenchResetWordB;
static s32 gBattleHudBenchSlotIndex;
static EsSlotRecord gBattleHudBenchEsSlots[4];
static Ring440 gBattleHudBenchRing;
static s16 sBattleHudBenchRingBounds[4];
static EsGaugeRequest sBattleHudBenchPlaneRingParams;
static s32 sBattleHudBenchCrossResetWords[2];
static s32 sBattleHudBenchModeBArmWords[44];
