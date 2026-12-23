#include "common.h"
#include "main/step_loop.h"
#include "main/menu_pages_draw.h"
#include "main/menu_top_command_check.h"
#include "main/e_battle_win_open.h"
#include "main/menu_1.h"
#include "main/window_tex_load.h"

#include "shared.h"
#include "main/e_number_main.h"
#include "main/end_print.h"
#include "main/menu_para_pt_rate_get.h"
#include "main/open_close_main.h"
#include "main/party.h"
#include "main/xgl_cd.h"
#include "main/xgl_font.h"
#include "main/xgl_sound.h"
#include "main/xgl_pad.h"
#include "main/chara_record.h"
#include "main/menu_ether.h"
#include "ov01/data_unit_org_get.h"
#include "ov01/data_eth_name_get.h"
#include "x1_frame.h"
#include "x1_text.h"
#include "x1_cheats.h"
#define ETHER_DATA_SIZE 0x800 /* etree.bin: four bytes per ether id 1..80, read into a 0x800-byte block */
#define ETHER_ALIGN 0x800 /* alignment of the etree data block */

/* MenuWork.state of the ether menu (E.Pts: spend ether points to evolve an
 * ether or transfer it to another character). */
enum {
    ETHER_STATE_CHARACTER = 0x10,
    ETHER_STATE_COMMAND = 0x20,
    ETHER_STATE_USE_LIST = 0x30,
    ETHER_STATE_USE_TARGET = 0x32,
    ETHER_STATE_EQUIP = 0x50,
    ETHER_STATE_EPTS_LIST = 0x70,
    ETHER_STATE_EPTS_ACTION = 0x72,
    ETHER_STATE_EVOLVE_SLOT = 0x74,
    ETHER_STATE_EVOLVE_CONFIRM = 0x76,
    ETHER_STATE_EVOLVE_DONE = 0x78,
    ETHER_STATE_TRANSFER_ENTRY = 0x80, /* named in the sub-screens' case lists; nothing here sets it */
    ETHER_STATE_TRANSFER_TARGET = 0x82,
    ETHER_STATE_TRANSFER_CONFIRM = 0x84,
    ETHER_STATE_TRANSFER_DONE = 0x86,
    ETHER_STATE_LEAVE = 0xF0,
    ETHER_STATE_EXIT = 0xFF
};

/* Command menu rows (commandCursor): "Use / Set / Use E.Pts / Cancel". */
enum { ETHER_COMMAND_USE, ETHER_COMMAND_SET, ETHER_COMMAND_EPTS, ETHER_COMMAND_CANCEL, ETHER_COMMAND_COUNT };

/* E.Pts menu rows (menuCursor): "Evolve / Transfer / Cancel". */
enum { ETHER_ACTION_EVOLVE, ETHER_ACTION_TRANSFER, ETHER_ACTION_CANCEL, ETHER_ACTION_COUNT };

/* MenuWork.useType, from MenuEtherUseCheck. */
enum {
    ETHER_USE_NONE,
    ETHER_USE_SINGLE, /* one living party member */
    ETHER_USE_PARTY,  /* the whole party */
    ETHER_USE_SELF    /* the user only */
};

/* Row status of the "Use" list (MenuEtherListMake00). */
enum { ETHER_USE_ROW_OK, ETHER_USE_ROW_EP_SHORT, ETHER_USE_ROW_BATTLE_ONLY };

#define ETHER_COUNT 80                /* ether ids are 1..80 */
#define ETHER_SLOT_COUNT 12           /* ethers a character can have set */
#define ETHER_CAP_MAX 12              /* total cap cost of the set ethers */
#define ETHER_FLAG_NO_TRANSFER 0x4000 /* EtherStatus.flags: cannot be transferred */
#define ETHER_ROW_HEIGHT 24
#define ETHER_CONFIRM_CHOICE_COUNT 2 /* yes, no */

/* MenuWork.wait frames. */
#define ETHER_WAIT_BACK 4 /* back to the E.Pts list */
#define ETHER_WAIT_CHOICE 8
#define ETHER_WAIT_OPEN 12 /* a screen opens or the menu steps back */
#define ETHER_WAIT_LEAVE 16
#define ETHER_WAIT_COMMAND 24       /* character picked: command window slides in */
#define ETHER_WAIT_SCROLL 32        /* target list scrolls one row */
#define ETHER_STATUS_FLAG_SLID 0x01 /* header.collapsed: the selected panel finished sliding */
#define ETHER_ARROW_KICK 6          /* slide offset set when L1 or R1 is pressed */
#define ETHER_SORT_KIND 0x80        /* MenuSortSet kind that lists ethers */
#define ETHER_KEEP_SLOT_SIZE 5      /* bytes of MenuKeepSelect per list */
#define ETHER_STYLE_WINDOW 0x00FFFFF0
#define ETHER_STYLE_LIST 0x00FFFFF8
#define ETHER_STYLE_STATUS 0x00F00000
#define ETHER_STYLE_STATUS_SELECTED 0x00F07F00
#define ETHER_STYLE_STATUS_IDLE 0x00F07E00
#define ETHER_STYLE_TARGET 0x00FFF000
#define ETHER_STYLE_SPRITE 0x00FFFFFF
#define ETHER_STYLE_NUMBER 0x00FFFFFA
/* Slide targets that hide a window outside the wide picture: the original places moved out by the extension. */
#define ETHER_OFFSCREEN_RIGHT (528 + x1_frame_picture_extend())
#define ETHER_OFFSCREEN_LEFT(x) ((x) - x1_frame_picture_extend())
#define ETHER_STATUS_HIDDEN_X(i) (((i) & 1) ? 544 + x1_frame_picture_extend() : -272 - x1_frame_picture_extend())
#define ETHER_OFFSCREEN_BOTTOM 512 /* slide target that hides the info window */
#define ETHER_TINT_DIM 64
#define ETHER_TINT_BRIGHT (-128)         /* 0x80 stored in a signed char */
#define MENU_TEXT_TYPE_CHARACTER 0x60000 /* text id: type in the high halfword */

/* Block states shared by every ether-menu part. */
#define ETHER_BLOCK_INIT 0
#define ETHER_BLOCK_RUN 2

typedef struct MenuEtherWork {
    unsigned char unmodeled_00[0x03];
    unsigned char state; /* +0x03 */
    unsigned char unmodeled_04[0x10 - 0x04];
    signed char charDenied; /* +0x10 */
    unsigned char unmodeled_11[0x20 - 0x11];
    unsigned char flags;     /* +0x20; bit 0 rebuilds ether windows */
    unsigned char nextState; /* +0x21 */
    unsigned char unmodeled_22[0x2A - 0x22];
    unsigned char wait; /* +0x2A */
    unsigned char unmodeled_2b[0x30 - 0x2B];
    signed char commandCursor; /* +0x30 */
    signed char menuCursor;    /* +0x31 */
    signed char slotCursor;    /* +0x32 */
    signed char slotCount;     /* +0x33 */
    signed char confirmCursor; /* +0x34 */
    unsigned char unmodeled_35[0x40 - 0x35];
    signed char chrNo;        /* +0x40 */
    signed char partyCount;   /* +0x41 */
    signed char partyCursor;  /* +0x42 */
    signed char targetCursor; /* +0x43 */
    signed char etherId;      /* +0x44 */
    signed char slotEther;    /* +0x45 */
    signed char targetChrNo;  /* +0x46 */
    signed char useType;      /* +0x47 */
    signed char targetCount;  /* +0x48 */
    unsigned char unmodeled_49[0x50 - 0x49];
    union {
        int listSelect; /* +0x50 */
        unsigned char listSelectBytes[4];
    };
    unsigned char unmodeled_54[0x60 - 0x54];
    unsigned char targetList[8]; /* +0x60 */
} MenuEtherWork;

/* The ether menu's view of the menu state block MenuWork (window_tex_load.c), which is 0x80 bytes. */
_Static_assert(sizeof(MenuEtherWork) <= 0x80, "the ether menu's view of MenuWork fits the block");

typedef struct EtherL1R1SpriteIdPair {
    short id[2];
} EtherL1R1SpriteIdPair;

typedef struct EtherL1R1SlideStep {
    signed char side[2];
} EtherL1R1SlideStep;

typedef struct EtherInfoCharacterHelp {
    const char *text[2];
} EtherInfoCharacterHelp;

typedef struct EtherPasBox {
    short x;          /* +0x00 */
    unsigned short y; /* +0x02 */
    int kind;         /* +0x04 */
    short width;      /* +0x08 */
    short height;     /* +0x0A */
} EtherPasBox;

typedef struct EtherPasWork {
    unsigned char state;
    unsigned char unmodeled_01[3];
    int kind;
    WindowDX window;
    EMessageParam messages[6];
    EtherPasBox box;
    unsigned char callbackWork[1];
} EtherPasWork;

/* The command and confirm lists are the select panels MenuSelectWindow draws. */
typedef MenuTopMenuPanel EtherMenuList;

typedef struct EtherMenuScreen {
    unsigned char state;
    unsigned char unmodeled_01[3];
    int color;
    WindowDX window[2];
    EtherMenuList list[2];
} EtherMenuScreen;

/* The L1 and R1 marks and the list icons are sprite widgets. */
typedef ESprite EtherL1R1Sprite;

typedef struct EtherL1R1Work {
    unsigned char state; /* +0x00 */
    unsigned char unmodeled_01;
    signed char slideOffset[2]; /* +0x02: added into sprite[i].x while non-zero */
    int spriteWork;             /* +0x04: initial work value of both sprites */
    EtherL1R1Sprite sprite[2];  /* +0x08: L1, then R1 */
} EtherL1R1Work;

typedef struct EtherInfoCommandHelp {
    const char *text[5];
} EtherInfoCommandHelp;

typedef struct EtherInfoActionHelp {
    const char *text[3];
} EtherInfoActionHelp;

typedef struct EtherInfoAcquireHelp {
    const char *text[9];
} EtherInfoAcquireHelp;

typedef struct EtherInfoTransferHelp {
    const char *text[7];
} EtherInfoTransferHelp;

typedef struct EtherInfoWork {
    unsigned char state;
    unsigned char active;
    signed char previous;
    unsigned char helpHeld;
    int work;
    WindowDX window;
    unsigned char unmodeled_19c[4];
    MenuTopInfoPanel message; /* the help text panel MenuInfoWindow draws */
    char text[256];
} EtherInfoWork;

typedef struct EtherStatusRecordHeader {
    unsigned char state;
    signed char active;
    unsigned char unmodeled_02[2];
    unsigned char verticalFirst;
    unsigned char collapsed;
    signed char resetByte;
    signed char previousParty;
    int color;
} EtherStatusRecordHeader;

/* The party status windows. Each window draws its panel through MenuStatusDisp. */
typedef struct EtherPartyStatusWork {
    EtherStatusRecordHeader header;
    WindowDX window[8];
    MenuStatusPanel panel[8];
    ECursolMainData x1_cursor[2];
} EtherPartyStatusWork;

/* The target windows of Use and Transfer, with their scroll frames. */
typedef struct EtherTargetStatusWork {
    unsigned char state;
    unsigned char active;
    unsigned char unmodeled_02;
    unsigned char targetInitialized;
    signed char visibleRow;
    signed char scrollOffset;
    signed char previousCursor;
    unsigned char drawFrame;
    signed char scrollLimit;
    signed char listMode;
    signed char multiCursor;
    signed char visibleCount;
    int color;
    WindowDX window[8];
    MenuStatusPanel panel[8];
    ECursolMainData x1_cursor[3];
    EtherPasBox frame[2][2];
    EtherPasBox scrollBar;
} EtherTargetStatusWork;

/* MenuEtherList: the two ether list windows. window[1] shows list 1, and the
 * marks and point numbers are drawn over window[0]. */
typedef struct EtherMenuListsWork {
    unsigned char state;
    unsigned char unmodeled_01;
    unsigned char configured;
    unsigned char acquireLayout;
    unsigned char showNumbers;
    unsigned char unmodeled_05[3];
    int work;
    WindowSPCursor window[2];
    EtherL1R1Sprite sprite[8];
    ENumberMainData number[8];
} EtherMenuListsWork;

typedef struct EtherResultWork {
    unsigned char state;
    unsigned char unmodeled_01;
    unsigned char rightPanel;
    unsigned char unmodeled_03;
    int work;
    WindowDX window;
    EMessageParam messages[3];
    ENumberMainData numbers[3];
    ECursolMainData x1_cursor;
} EtherResultWork;

typedef struct EtherDetailRow {
    ERibbonMainData ribbon;
    ETagFontMainData font;
    ENumberMainData number;
} EtherDetailRow;

typedef struct EtherDetailWork {
    unsigned char state;
    unsigned char unmodeled_01[3];
    int work;
    EtherDetailRow rows[2];
    EMessageParam message;
} EtherDetailWork;

extern char x1_etherYesNoText[8];
extern char x1_etherWtText[8];
extern char x1_etherPointsText[8];
extern MenuEtherWork x1_MenuWork;
extern XglPadRecord x1_PadData[2]; /* port/x1_data.c: pad 0 drives the menus */
extern unsigned char (*x1_MenuEtherDataBuf)[4];
extern const EtherL1R1SpriteIdPair x1_etherL1R1SpriteTable[];
extern const EtherL1R1SlideStep x1_etherL1R1SlideTable[];
extern const char x1_etherTreePath[32];
extern char x1_etherChooseCharacterText[48];
extern EtherInfoCharacterHelp x1_etherCharacterHelp[];
extern char x1_etherCancelText[8];
extern char x1_etherPeriodText[];
extern char x1_etherToText[8];
extern char x1_etherEmptyText[];
extern char x1_etherPeriodNewlineText[];
extern char x1_etherPeriodEndText[];
extern char x1_etherOfText[];
extern char x1_etherQuestionText[];
extern char x1_etherMenuTitleText[];
extern char x1_etherSelectTitleText[];
extern char x1_etherResultTitleText[];
extern EtherPasWork *x1_MenuEtherPas;
extern EtherMenuScreen *x1_MenuEtherMenu;
extern EtherL1R1Work *x1_MenuEtherL1R1;
extern EtherInfoWork *x1_MenuEtherInfo;
extern EtherDetailWork *x1_MenuEtherEx;
extern EtherPartyStatusWork *x1_MenuEtherStatus;
extern EtherTargetStatusWork *x1_MenuEtherStatus2;
extern EtherMenuListsWork *x1_MenuEtherList;
extern EtherResultWork *x1_MenuEtherList2;
extern unsigned char *x1_MainMenuWorkEnd;
extern unsigned char x1_MenuKeepSelect[0x64];
extern EtherInfoCommandHelp x1_etherCommandHelp;
extern EtherInfoActionHelp x1_etherActionHelp;
extern EtherInfoAcquireHelp x1_etherAcquireHelp;
extern EtherInfoTransferHelp x1_etherTransferHelp;

void x1_WindowSPSet(WindowSPCursor *x1_cursor);
void x1_WindowSPMain(WindowSPCursor *x1_cursor);
void x1_WindowSPSelectJump(WindowSPCursor *x1_cursor, int selection);
/* The battle data records and the character records, reached through the overlay's accessors. */
extern EthRecord *x1_dataEthGet(int id);
extern TecRecord *x1_dataTecGet(int tecId);
extern void *x1_dataUnitOrgGet(int unitOrgId);
extern struct PlCharacter *x1_dataPlChaGet(int cid);
MenuListEntry *x1_MenuListGet(int listIndex);
extern void x1_MenuListMake(int listIndex, int mode);
extern int *x1_MenuSortAddrGet(int listIndex);
int x1_MenuSortCheck(int listIndex);
int x1_MenuEtherUseCheck(short etherId);
int x1_calcTakeEpGetMenu(int chrNo, int etherId);

extern void x1_MoveSlide(short *current, short *target, float rate);

extern void x1_eSpriteSet(void *sprite, short spriteId);
extern void x1_eSpriteMain(void *sprite);
/* The third argument is the selector of dataEtherTecSet, which dataEtherLearnSet does not read. */
void x1_dataEtherLearnSet(int chrNo, int etherId, int selector);
int x1_dataEtherLearnGet(int chrNo, int etherId);
int x1_calcUseEtherMenu(int chrNo, int targetChrNo, int etherId);
unsigned char *x1_EtherTreeInit(unsigned char *arenaBase);
void x1_EtherTreeMain(void);
void x1_MenuEtherCapSet(void);
void x1_MenuEtherPasMain(void);
void x1_MenuEtherInfoMain(void);
void x1_MenuEtherMenuMain(void);
void x1_MenuEtherExMain(void);
void x1_MenuEtherL1R1Main(void);
void x1_MenuEtherStatusMain(void);
void x1_MenuEtherStatusMain2(void);
void x1_MenuEtherListMain(void);
void x1_MenuEtherListMain2(void);
void x1_MenuEtherListMake00(void);
void x1_MenuEtherListMake01(void);
void x1_MenuEtherListMake02(int listIndex);
void x1_MenuEtherListMake03(int listIndex);
int x1_MenuEtherEquip(void);
int x1_PartyAttackerCheck(int id);
int x1_MenuCharHpCheck(int chrNo);
void x1_MenuKeepSelectReset(void);
int x1_MenuSortGet(int listIndex, int index);
void x1_ChangeTopLevel(int level);
extern const char *x1_MenuCharNameGet(unsigned int charId);
extern const char *x1_MenuTagTextGet(int index);
static const char *msg_0_0036DC00[6] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_ETHER),
                                        X1_TEXT_CELL(X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_USE),
                                        X1_TEXT_CELL(X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_SET),
                                        X1_TEXT_CELL(X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_USE_E_PTS),
                                        X1_TEXT_CELL(X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_EVOLVE),
                                        X1_TEXT_CELL(X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_TRANSFER)};

static const char *msg00_1_0036DC18[] = {X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_USE_MENU_TEXT),
                                         X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_EVOLVE_MENU_TEXT)};

static const char *msg01_2_0036DC20[] = {x1_etherYesNoText, X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_CONFIRM_TEXT)};

static const char *msg00_3_0036DC28[] = {x1_etherPointsText, x1_etherWtText};

/* The colour bytes of this text are rewritten at run time (MenuEtherExMain),
 * so the element type is not const. */
static char *msg01_4_0036DC30[] = {X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_SET_SEARCH_TEXT)};

short x1_MenuEtherParty[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

static inline EtherInfoWork *EtherInfoWorkGet(EtherInfoWork **slot) {
    return *slot;
}

/*
 * The value a slide field has after the move of this pass. In a loop that draws between passes
 * (main/step_loop.h) the move leaves the field at the value shown, and the conditions of the logic
 * read the value the move reached. The field keeps the value shown. At the original rate this is
 * the field itself.
 */
static short EtherSlideLogical(short *field) {
    short logical = x1_StepShownLogical(field);

    x1_StepShownAgain(field);
    return logical;
}

/* Returns the four-byte record of an ether id, or 0 when the id is outside 1..80. */
unsigned char *x1_MenuEtherDataGet(int etherId) {
    unsigned char (*records)[4] = x1_MenuEtherDataBuf;

    etherId &= 0xFFFF;
    if (etherId - 1U >= ETHER_COUNT) {
        return 0;
    }
    return records[etherId - 1];
}

/* Returns 1 when the ether may be transferred (its no-transfer flag is clear),
 * or 0 for an id outside 1..80. */
int x1_MenuEtherJoutoCheck(int etherId) {
    etherId &= 0xFFFF;
    if ((unsigned int)(etherId - 1) >= ETHER_COUNT) {
        return 0;
    }
    return (X1_OVERLAY_CALL(1, x1_dataEthGet)(etherId)->flags & ETHER_FLAG_NO_TRANSFER) < 1;
}

/* Returns 1 when the character has at least the ether's point cost, else 0. */
int x1_MenuEtherCharPointCheck(unsigned short chrNo, unsigned short etherId) {
    int etherPoints = ((PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(chrNo))->ether_points;

    if (etherPoints < X1_OVERLAY_CALL(1, x1_dataEthGet)(etherId)->pointCost) {
        return 0;
    }
    return 1;
}

/* Maps an ether id to a number from 1 to 7 by its id range, or 0 when no
 * range matches. */
int x1_MenuEtherWhoCheck(int etherId) {
    int checkedEtherId = etherId & 0xFFFF;

    if ((unsigned int)(checkedEtherId - 1) < 0x10U) {
        return 3;
    }
    if ((unsigned int)(checkedEtherId - 0x11) < 0xAU) {
        return 2;
    }
    if ((unsigned int)(checkedEtherId - 0x1B) < 0xAU) {
        return 1;
    }
    if ((unsigned int)(checkedEtherId - 0x25) < 0xCU) {
        return 6;
    }
    if ((unsigned int)(checkedEtherId - 0x31) < 0xAU) {
        return 7;
    }
    if ((unsigned int)(checkedEtherId - 0x3B) < 0xDU) {
        return 4;
    }
    if ((unsigned int)(checkedEtherId - 0x48) < 8U) {
        return 5;
    }
    return 0;
}

/* Returns 1 when etherId is set in one of the character's ether slots. */
int x1_MenuEtherSetCheck(unsigned short chrNo, unsigned short etherId) {
    UnitOrgRecord *character = (UnitOrgRecord *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(chrNo);
    int i;

    for (i = 0; i < ETHER_SLOT_COUNT; i++) {
        if (character->etherId[i] == etherId) {
            return 1;
        }
    }
    return 0;
}

signed char x1_MenuEtherTypeGet(int etherId) {
    return X1_OVERLAY_CALL(1, x1_dataTecGet)(X1_OVERLAY_CALL(1, x1_dataEthGet)((unsigned short)etherId)->tecId)->jobType;
}

/* Returns how an ether can be used: ETHER_USE_SINGLE, ETHER_USE_PARTY,
 * ETHER_USE_SELF, or ETHER_USE_NONE. */
int x1_MenuEtherUseCheck(short etherId) {
    switch ((unsigned short)etherId) {
    case 1:
    case 8:
    case 0x25: return ETHER_USE_SINGLE;
    case 4:
    case 0x1C: return ETHER_USE_PARTY;
    case 0x4A: return ETHER_USE_SELF;
    default: return ETHER_USE_NONE;
    }
}

/* Recomputes capUsed for characters 1 to 7 from the cap cost of their set ethers. */
void x1_MenuEtherCapSet(void) {
    int chrNo;
    for (chrNo = 1; chrNo < 8; chrNo++) {
        UnitOrgRecord *unit = (UnitOrgRecord *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(chrNo);
        short *equippedEther = unit->etherId;
        int slot;
        unit->capUsed = 0;
        for (slot = 0; slot < ETHER_SLOT_COUNT; slot++) {
            int etherId = *equippedEther++;
            if (etherId != 0) {
                unit->capUsed = unit->capUsed + (unsigned char)X1_OVERLAY_CALL(1, x1_dataEthGet)(etherId)->capCost;
            } else {
                break;
            }
        }
    }
}

/* Runs the E.Pts header window and its six tab messages, sliding them to the
 * positions chosen by the current menu state. */
void x1_MenuEtherPasMain(void) {
    EtherPasWork *pas = x1_MenuEtherPas;
    int tabLength[6];
    short tabTarget[6];
    short slideTarget;
    int i;

    /* A draw run draws the header as the last pass left it and sets none up. */
    if (x1_StepDrawRun && pas->state != ETHER_BLOCK_RUN) {
        return;
    }
    for (i = 0; i < 6; i++) {
        tabLength[i] = x1_MenuPasLengthGet(msg_0_0036DC00[i]);
    }

    switch (pas->state) {
    case ETHER_BLOCK_INIT:
        pas->kind = ETHER_STYLE_WINDOW;
        x1_WindowDXSet(&pas->window);
        pas->window.x = ETHER_OFFSCREEN_LEFT(-288);
        pas->window.y = 8;
        pas->window.style = pas->kind;
        pas->window.width = 272;
        pas->window.height = 30;
        pas->window.close_callback = x1_MenuPasWindow;
        pas->window.close_callback_arg = pas->callbackWork;
        pas->window.state = WINDOWDX_STATE_OPEN;
        x1_WindowDXMain(&pas->window);
        pas->window.state = WINDOWDX_STATE_READY;
        for (i = 0; i < 6; i++) {
            x1_eMessageSet(&pas->messages[i], msg_0_0036DC00[i]);
            pas->messages[i].mode = E_MODE_SHOW_START;
            pas->messages[i].x = 288;
            pas->messages[i].y = 11;
            pas->messages[i].draw_parameter = pas->kind + 2;
        }
        pas->state = ETHER_BLOCK_RUN;
        break;
    case ETHER_BLOCK_RUN: break;
    default: return;
    }

    slideTarget = -16;
    for (i = 0; i < 6; i++) {
        tabTarget[i] = 288;
    }

    /* Slide targets for the header window and the tabs, by menu state. */
    switch (x1_MenuWork.state) {
    case ETHER_STATE_CHARACTER:
    case ETHER_STATE_COMMAND: tabTarget[0] = 16; break;
    case ETHER_STATE_USE_LIST:
    case ETHER_STATE_USE_TARGET:
    case ETHER_STATE_EQUIP:
    case ETHER_STATE_EPTS_LIST:
    case ETHER_STATE_EPTS_ACTION:
        tabTarget[0] = 16;
        tabTarget[x1_MenuWork.commandCursor + 1] = tabLength[0] + 16;
        break;
    case ETHER_STATE_EVOLVE_SLOT:
    case ETHER_STATE_EVOLVE_CONFIRM:
    case ETHER_STATE_EVOLVE_DONE:
    case ETHER_STATE_TRANSFER_ENTRY:
    case ETHER_STATE_TRANSFER_TARGET:
    case ETHER_STATE_TRANSFER_CONFIRM:
    case ETHER_STATE_TRANSFER_DONE:
        tabTarget[0] = -(tabLength[0] + 16);
        tabTarget[x1_MenuWork.commandCursor + 1] = 16;
        tabTarget[x1_MenuWork.menuCursor + 4] = tabLength[x1_MenuWork.commandCursor + 1] + 16;
        break;
    default: slideTarget = ETHER_OFFSCREEN_LEFT(-288); break;
    }

    x1_MoveSlide(&pas->window.x, &slideTarget, 3.0f);
    x1_WindowDXMain(&pas->window);
    if (pas->window.state == WINDOWDX_STATE_READY) {
        pas->box.x = pas->window.x + 3;
        pas->box.y = pas->window.y + 3;
        pas->box.kind = pas->kind;
        pas->box.width = pas->window.width - 6;
        pas->box.height = pas->window.height - 6;
        x1_endPrintExtFunc(pas->kind, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_SET, &pas->box);
        for (i = 0; i < 6; i++) {
            x1_MoveSlide(&pas->messages[i].x, &tabTarget[i], 5.0f);
            if (pas->messages[i].x < 256) {
                x1_eMessageMain(&pas->messages[i]);
            }
        }
        x1_endPrintExtFunc(pas->kind, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_RESET, 0);
    }
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
char x1_etherChooseCharacterText[48] =
    /* Text: Choose a character. |  cannot be chosen. */
    X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_CHOOSE_CHARACTER_TEXT);

EtherInfoCommandHelp x1_etherCommandHelp = {
    {X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_UTILIZE_LEAD_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_SET_HELP_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_USE_POINTS_HELP_TEXT), x1_etherCancelText, x1_etherPeriodText}};

EtherInfoActionHelp x1_etherActionHelp = {{X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_OBTAIN_HELP_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_TRANSFER_HELP_TEXT), x1_etherCancelText}};

EtherInfoAcquireHelp x1_etherAcquireHelp = {
    {X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_ACQUIRE_LEAD_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_ACQUIRED_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_NOT_ENOUGH_POINTS_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_MAX_LEVEL_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_ALREADY_ACQUIRED_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_NOT_ENOUGH_POINTS_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_TRANSFERRED_LOCKED_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_BATTLE_ONLY_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_NO_TRANSFER_TEXT)}};

EtherInfoTransferHelp x1_etherTransferHelp = {{X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_TRANSFER_LEAD_TEXT),
                                               X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_TRANSFER_LEAD_TEXT), x1_etherToText,
                                               x1_etherToText, X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_CANNOT_TRANSFER_TEXT),
                                               X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_CHAR_ALREADY_ACQUIRED_TEXT),
                                               X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_SELECT_RECIPIENT_TEXT)}};

EtherInfoCharacterHelp x1_etherCharacterHelp[1] = {{{x1_etherChooseCharacterText, x1_etherChooseCharacterText + 24}}};

char x1_etherCancelText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_CANCEL_TEXT);

char x1_etherPeriodText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_PERIOD_TEXT);

char x1_etherToText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_TO_TEXT);

char x1_etherEmptyText[8] = {0};

char x1_etherPeriodNewlineText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_PERIOD_NEWLINE_TEXT);

/* Text: . \x1F */
char x1_etherPeriodEndText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_PERIOD_END_TEXT);

char x1_etherOfText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_OF_TEXT);

char x1_etherQuestionText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_QUESTION_TEXT);

/* Runs the info window at the bottom of the ether menu. It shows the help line
 * for the current menu state (extra hints while the circle-button help is on)
 * and slides the window in or out. */
void x1_MenuEtherInfoMain(void) {
    EtherInfoWork *screen = EtherInfoWorkGet(&x1_MenuEtherInfo);
    const char *capHelp = x1_text(X1_TEXT_MAIN_ETHER_CAP_LIMIT_TEXT);
    EtherInfoCharacterHelp characterHelp = x1_etherCharacterHelp[0];
    EtherInfoCommandHelp commandHelp = x1_etherCommandHelp;
    EtherInfoActionHelp actionHelp = x1_etherActionHelp;
    EtherInfoAcquireHelp acquireHelp = x1_etherAcquireHelp;
    EtherInfoTransferHelp transferHelp = x1_etherTransferHelp;
    short targetY;
    WindowDX *window;
    char *text;

    /* A draw run draws the window with the help text of the last pass, the slide where the picture has
     * reached, and reads no button. */
    if (x1_StepDrawRun) {
        if (screen->state == ETHER_BLOCK_RUN) {
            targetY = ETHER_OFFSCREEN_BOTTOM;
            x1_MoveSlide(&screen->window.y, &targetY, 3.0f);
            x1_frame_anchor_set(ZR_ANCHOR_SPAN);
            x1_WindowDXMain(&screen->window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        }
        return;
    }
    switch (screen->state) {
    case ETHER_BLOCK_INIT:
        screen->work = ETHER_STYLE_WINDOW;
        window = &screen->window;
        text = screen->text;
        x1_WindowDXSet(window);
        screen->window.x = -16;
        screen->window.y = 480;
        screen->window.style = screen->work;
        screen->window.width = 544;
        screen->window.height = 54;
        screen->window.close_callback = (void (*)(struct WindowDX *, void *))x1_MenuInfoWindow;
        {
            MenuTopInfoPanel *message = &screen->message;
            message->x = 0;
            screen->window.close_callback_arg = message;
        }
        screen->message.y = 0;
        __builtin_memset(&screen->message.text, 0, sizeof(screen->message.text));
        screen->window.state = WINDOWDX_STATE_OPEN;
        x1_frame_anchor_set(ZR_ANCHOR_SPAN);
        x1_WindowDXMain(window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        screen->window.state = WINDOWDX_STATE_READY;
        screen->previous = -1;
        screen->active = 1;
        screen->helpHeld = 0;
        memset(text, 0, 256);
        screen->state = ETHER_BLOCK_RUN;
        break;
    case ETHER_BLOCK_RUN:
        window = &screen->window;
        text = screen->text;
        break;
    default: return;
    }

    targetY = 386;
    if ((unsigned char)(x1_MenuWork.flags & MENU_FLAG_ENTER)) {
        screen->helpHeld = 0;
    }
    if (screen->helpHeld == 0) {
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            screen->helpHeld = 1;
        }
    } else if (x1_PadData[0].direction_repeated != 0) {
        screen->helpHeld = 0;
    }

    /* Help line for the current menu state. */
    switch (x1_MenuWork.state) {
    case ETHER_STATE_CHARACTER:
        x1_eMessageCpy(text, characterHelp.text[0]);
        if (screen->helpHeld != 0 && x1_MenuWork.charDenied != 0) {
            x1_eMessageCpy(text, x1_MenuCharNameGet(x1_MenuWork.chrNo));
            x1_eMessageCat(characterHelp.text[1]);
        }
        break;
    case ETHER_STATE_COMMAND:
        if (x1_MenuWork.commandCursor == ETHER_COMMAND_USE) {
            x1_eMessageCpy(text, commandHelp.text[0]);
            x1_eMessageCat(x1_MenuTextGet((x1_MenuWork.chrNo & 0xFFFF) + MENU_TEXT_TYPE_CHARACTER)->name);
            x1_eMessageCat(commandHelp.text[4]);
        } else {
            x1_eMessageCpy(text, commandHelp.text[x1_MenuWork.commandCursor]);
        }
        break;
    case ETHER_STATE_USE_LIST:
        if (x1_MenuWork.listSelect < 0) {
            x1_eMessageCpy(text, x1_etherEmptyText);
        } else {
            x1_eMessageCpy(text, x1_MenuTextGet(x1_MenuSortGet(0, x1_MenuWork.listSelect))->auxiliary);
            if (screen->helpHeld == 1) {
                int status = x1_MenuListGet(0)[x1_MenuWork.listSelect].status;
                if (status == ETHER_USE_ROW_EP_SHORT) {
                    x1_eMessageCpy(text, acquireHelp.text[5]);
                } else if (status == ETHER_USE_ROW_BATTLE_ONLY) {
                    x1_eMessageCpy(text, acquireHelp.text[7]);
                }
            }
        }
        break;
    case ETHER_STATE_USE_TARGET:
        if (x1_MenuWork.listSelect < 0) {
            x1_eMessageCpy(text, x1_etherEmptyText);
        } else {
            x1_eMessageCpy(text, x1_MenuTextGet(x1_MenuSortGet(0, x1_MenuWork.listSelect))->auxiliary);
        }
        break;
    case ETHER_STATE_EQUIP:
        if (x1_MenuWork.listSelect < 0) {
            x1_eMessageCpy(text, x1_etherEmptyText);
        } else {
            x1_eMessageCpy(text, x1_MenuTextGet(x1_MenuSortGet(0, x1_MenuWork.listSelect))->auxiliary);
            if (screen->helpHeld == 1) {
                MenuListEntry *rows = x1_MenuListGet(0);
                if (rows[x1_MenuWork.listSelect].flag == 1 && rows[x1_MenuWork.listSelect].status == 0) {
                    x1_eMessageCpy(text, capHelp);
                }
            }
        }
        break;
    case ETHER_STATE_EPTS_LIST:
        if (x1_MenuWork.listSelect >= 0) {
            x1_eMessageCpy(text, x1_MenuTextGet(x1_MenuSortGet(0, x1_MenuWork.listSelect))->auxiliary);
            if (screen->helpHeld == 1 && x1_MenuWork.chrNo != x1_MenuEtherWhoCheck(x1_MenuWork.etherId) &&
                x1_MenuListGet(0)[x1_MenuWork.listSelect].flag == 1) {
                x1_eMessageCpy(text, acquireHelp.text[6]);
            }
        } else {
            x1_eMessageCpy(text, x1_etherEmptyText);
        }
        break;
    case ETHER_STATE_EPTS_ACTION:
        x1_eMessageCpy(text, actionHelp.text[x1_MenuWork.menuCursor]);
        if (screen->helpHeld == 1) {
            short cost = X1_OVERLAY_CALL(1, x1_dataEthGet)(x1_MenuWork.etherId)->pointCost;
            int points = ((PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(x1_MenuWork.chrNo))->ether_points;
            if (x1_MenuWork.menuCursor == ETHER_ACTION_TRANSFER) {
                cost /= 2;
            }
            if (cost < points) {
                if (x1_MenuEtherJoutoCheck(x1_MenuWork.etherId) == 0) {
                    if (x1_MenuWork.menuCursor == ETHER_ACTION_EVOLVE) {
                        x1_eMessageCpy(text, acquireHelp.text[3]);
                    } else {
                        x1_eMessageCpy(text, acquireHelp.text[8]);
                    }
                } else if (x1_MenuWork.slotCount == 0) {
                    if (x1_MenuWork.menuCursor == ETHER_ACTION_EVOLVE) {
                        x1_eMessageCpy(text, acquireHelp.text[3]);
                    } else {
                        x1_eMessageCpy(text, acquireHelp.text[8]);
                    }
                }
            } else {
                x1_eMessageCpy(text, acquireHelp.text[2]);
            }
        }
        break;
    case ETHER_STATE_EVOLVE_SLOT:
        x1_eMessageCpy(text, acquireHelp.text[0]);
        x1_eMessageCat(X1_OVERLAY_CALL(1, x1_dataEthNameGet)(x1_MenuWork.slotEther)[0]);
        x1_eMessageCat(x1_etherPeriodNewlineText);
        x1_eMessageCat(X1_OVERLAY_CALL(1, x1_dataEthNameGet)(x1_MenuWork.slotEther)[1]);
        if (screen->helpHeld == 1 && X1_OVERLAY_CALL(1, x1_dataEtherLearnGet)(x1_MenuWork.chrNo, x1_MenuWork.slotEther) != 0) {
            x1_eMessageCpy(text, acquireHelp.text[4]);
            x1_eMessageCat(X1_OVERLAY_CALL(1, x1_dataEthNameGet)(x1_MenuWork.slotEther)[0]);
            x1_eMessageCat(x1_etherPeriodText);
        }
        break;
    case ETHER_STATE_EVOLVE_CONFIRM:
    case ETHER_STATE_EVOLVE_DONE:
        if (x1_MenuWork.state == ETHER_STATE_EVOLVE_CONFIRM) {
            x1_eMessageCpy(text, acquireHelp.text[0]);
        } else {
            x1_eMessageCpy(text, acquireHelp.text[1]);
        }
        x1_eMessageCat(X1_OVERLAY_CALL(1, x1_dataEthNameGet)(x1_MenuWork.slotEther)[0]);
        if (x1_MenuWork.state == ETHER_STATE_EVOLVE_CONFIRM) {
            x1_eMessageCat(x1_etherPeriodText);
        } else {
            x1_eMessageCat(x1_etherPeriodEndText);
        }
        break;
    case ETHER_STATE_TRANSFER_TARGET:
        x1_eMessageCpy(text, transferHelp.text[0]);
        x1_eMessageCat(X1_OVERLAY_CALL(1, x1_dataEthNameGet)(x1_MenuWork.etherId)[0]);
        x1_eMessageCat(x1_etherPeriodText);
        if (screen->helpHeld == 1 && X1_OVERLAY_CALL(1, x1_dataEtherLearnGet)(x1_MenuWork.targetChrNo, x1_MenuWork.etherId) != 0) {
            x1_eMessageCpy(text, transferHelp.text[5]);
            x1_eMessageCat(X1_OVERLAY_CALL(1, x1_dataEthNameGet)(x1_MenuWork.etherId)[0]);
            x1_eMessageCat(x1_etherPeriodText);
        }
        break;
    case ETHER_STATE_TRANSFER_CONFIRM:
    case ETHER_STATE_TRANSFER_DONE: {
        short chrNo = x1_MenuEtherParty[x1_MenuWork.targetList[x1_MenuWork.targetCursor]];
        x1_eMessageCpy(text, transferHelp.text[1]);
        if (x1_MenuWork.state == ETHER_STATE_TRANSFER_CONFIRM) {
            x1_eMessageCat(x1_etherEmptyText);
        } else {
            x1_eMessageCat(x1_etherOfText);
        }
        x1_eMessageCat(X1_OVERLAY_CALL(1, x1_dataEthNameGet)(x1_MenuWork.etherId)[0]);
        if (x1_MenuWork.state == ETHER_STATE_TRANSFER_CONFIRM) {
            x1_eMessageCat(transferHelp.text[2]);
        } else {
            x1_eMessageCat(transferHelp.text[3]);
        }
        x1_eMessageCat(x1_MenuCharNameGet(chrNo));
        if (x1_MenuWork.state == ETHER_STATE_TRANSFER_CONFIRM) {
            x1_eMessageCat(x1_etherQuestionText);
        } else {
            x1_eMessageCat(x1_text(X1_TEXT_MAIN_ETHER_COMPLETE_TEXT));
        }
    } break;
    default: targetY = ETHER_OFFSCREEN_BOTTOM; break;
    }
    screen->message.text = text;
    x1_MoveSlide(&screen->window.y, &targetY, 3.0f);
    /* The help bar crosses the picture: its ends go to the picture's edges. */
    x1_frame_anchor_set(ZR_ANCHOR_SPAN);
    x1_WindowDXMain(window);
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

char x1_etherYesNoText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_YES_NO_TEXT);

char x1_etherMenuTitleText[5] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_MENU_TITLE_TEXT);

char x1_etherSelectTitleText[7] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_SELECT_TITLE_TEXT);

/* Runs the ether command menu (window[0]) and its confirm window (window[1]),
 * and slides both into place for the current menu state. */
void x1_MenuEtherMenuMain(void) {
    EtherMenuScreen *work = x1_MenuEtherMenu;
    short target[2];
    int i;

    /* A draw run draws both windows as the last pass left them, their slides where the picture has reached. */
    if (x1_StepDrawRun) {
        if (work->state == ETHER_BLOCK_RUN) {
            target[1] = ETHER_OFFSCREEN_RIGHT;
            target[0] = ETHER_OFFSCREEN_RIGHT;
            for (i = 0; i < 2; i++) {
                x1_MoveSlide(&work->window[i].x, &target[i], 3.0f);
                x1_WindowDXMain(&work->window[i]);
            }
        }
        return;
    }
    switch (work->state) {
    case ETHER_BLOCK_INIT:
        work->color = ETHER_STYLE_WINDOW;
        x1_WindowDXSet(&work->window[0]);
        work->window[0].x = ETHER_OFFSCREEN_RIGHT;
        work->window[0].tag_id = x1_etherMenuTitleText;
        work->window[0].style = work->color;
        work->window[0].width = 145;
        work->window[0].close_callback_arg = &work->list[0];
        work->list[0].text = msg00_1_0036DC18[0];
        work->window[0].state = WINDOWDX_STATE_OPEN;
        work->window[0].y = 192;
        work->window[0].height = 102;
        work->window[0].close_callback = x1_MenuSelectWindow;
        work->list[0].x1_cursor = 0;
        work->list[0].rows = 0;
        x1_WindowDXMain(&work->window[0]);
        work->window[0].state = WINDOWDX_STATE_READY;
        x1_WindowDXSet(&work->window[1]);
        work->window[1].x = ETHER_OFFSCREEN_RIGHT;
        work->window[1].tag_id = x1_etherSelectTitleText;
        work->window[1].y = 192;
        work->window[1].style = work->color;
        work->window[1].width = 169;
        work->list[1].text = msg01_2_0036DC20[0];
        work->list[1].heading = msg01_2_0036DC20[1];
        work->window[1].height = 102;
        work->window[1].close_callback = x1_MenuSelectWindow;
        work->window[1].close_callback_arg = &work->list[1];
        work->list[1].x1_cursor = 0;
        work->list[1].x1_cursor = 0;
        work->window[1].state = work->list[1].rows = 1;
        x1_WindowDXMain(&work->window[1]);
        work->window[1].state = WINDOWDX_STATE_READY;
        work->state = ETHER_BLOCK_RUN;
        /* fallthrough */
    case ETHER_BLOCK_RUN:
        target[1] = ETHER_OFFSCREEN_RIGHT;
        target[0] = ETHER_OFFSCREEN_RIGHT;
        /* Pick the slide target and the cursor for the current menu state. */
        switch (x1_MenuWork.state) {
        case ETHER_STATE_COMMAND:
            if ((unsigned char)(x1_MenuWork.flags & MENU_FLAG_ENTER)) {
                work->window[0].y = 192;
                work->window[0].x = ETHER_OFFSCREEN_RIGHT;
                work->window[0].width = 145;
                work->window[0].height = 102;
                work->list[0].text = msg00_1_0036DC18[0];
                work->list[0].x1_cursor = 0;
            }
            target[0] = 192;
            work->list[0].x1_cursor = x1_MenuWork.commandCursor;
            break;
        case ETHER_STATE_EPTS_ACTION:
            if ((unsigned char)(x1_MenuWork.flags & MENU_FLAG_ENTER)) {
                work->window[0].x = ETHER_OFFSCREEN_RIGHT;
                work->window[0].y = 288;
                work->window[0].width = 125;
                work->window[0].height = 78;
                work->list[0].text = msg00_1_0036DC18[1];
                work->list[0].x1_cursor = 0;
            }
            target[0] = 131;
            work->list[0].x1_cursor = x1_MenuWork.menuCursor;
            break;
        case ETHER_STATE_EVOLVE_CONFIRM:
        case ETHER_STATE_TRANSFER_CONFIRM:
            if ((unsigned char)(x1_MenuWork.flags & MENU_FLAG_ENTER)) {
                if (x1_MenuWork.state == ETHER_STATE_EVOLVE_CONFIRM) {
                    work->window[1].y = 128;
                } else {
                    work->window[1].y = 240;
                }
                work->list[1].x1_cursor = 0;
                work->window[1].x = ETHER_OFFSCREEN_RIGHT;
            }
            target[1] = 285;
            work->list[1].x1_cursor = x1_MenuWork.confirmCursor;
            break;
        }
        for (i = 0; i < 2; i++) {
            x1_MoveSlide(&work->window[i].x, &target[i], 3.0f);
            x1_WindowDXMain(&work->window[i]);
        }
        break;
    }
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */

/* Text: \x01Wt */
char x1_etherWtText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_WT_TEXT);

/* Text: \x01E.Pts */
char x1_etherPointsText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_POINTS_TEXT);

/* Runs the two detail rows (E.Pts, and cap used of cap max) and the message
 * line. The message is dimmed while no ether is set. */
void x1_MenuEtherExMain(void) {
    EtherDetailWork *screen = x1_MenuEtherEx;
    short rowTargets[2];
    short messageTarget;
    int i;
    int equippedSum;
    UnitOrgRecord *unit;
    char *messageColor;

    /* A draw run draws the rows as the last pass left them and sets none up. */
    if (x1_StepDrawRun && screen->state != ETHER_BLOCK_RUN) {
        return;
    }
    switch (screen->state) {
    case ETHER_BLOCK_INIT:
        screen->work = ETHER_STYLE_WINDOW;
        for (i = 0; i < 2; i++) {
            x1_eRibbonSet(&screen->rows[i].ribbon, 3);
            screen->rows[i].ribbon.x = ETHER_OFFSCREEN_LEFT(-256);
            screen->rows[i].ribbon.work = screen->work;
            screen->rows[i].ribbon.y = 48;
            screen->rows[i].ribbon.width = 256;
            screen->rows[i].ribbon.height = 24;
            x1_eTagFontSet(&screen->rows[i].font, msg00_3_0036DC28[i]);
            screen->rows[i].font.work = screen->work + 2;
            x1_eNumberSet(&screen->rows[i].number, 0);
            screen->rows[i].number.work = screen->work + 2;
        }

        x1_eMessageSet(&screen->message, msg01_4_0036DC30[0]);
        screen->message.mode = E_MODE_SHOW_START;
        screen->message.x = ETHER_OFFSCREEN_RIGHT;
        screen->message.y = 120;
        screen->message.draw_parameter = screen->work;
        screen->state = ETHER_BLOCK_RUN;

    case ETHER_BLOCK_RUN: break;

    default: return;
    }

    messageTarget = ETHER_OFFSCREEN_RIGHT;
    rowTargets[1] = ETHER_OFFSCREEN_LEFT(-256);
    rowTargets[0] = ETHER_OFFSCREEN_LEFT(-256);
    switch (x1_MenuWork.state) {
    case ETHER_STATE_EQUIP:
        rowTargets[1] = 0;
        messageTarget = 48;
        break;

    case ETHER_STATE_COMMAND:

    case ETHER_STATE_EPTS_LIST:

    case ETHER_STATE_EPTS_ACTION:

    case ETHER_STATE_EVOLVE_SLOT:

    case ETHER_STATE_EVOLVE_CONFIRM:

    case ETHER_STATE_EVOLVE_DONE:

    case ETHER_STATE_TRANSFER_ENTRY:

    case ETHER_STATE_TRANSFER_TARGET:

    case ETHER_STATE_TRANSFER_CONFIRM:

    case ETHER_STATE_TRANSFER_DONE: rowTargets[0] = 0; break;
    }

    /* Slide, draw and fill in the two rows: row 0 shows the points, row 1 the cap used out of ETHER_CAP_MAX. */
    for (i = 0; i < 2; i++) {
        /* The row's widget updates use the initialized screen work. */
        EtherDetailWork *renderWork = screen;
        x1_MoveSlide(&screen->rows[i].ribbon.x, &rowTargets[i], 3.0f);
        x1_eRibbonMain(&renderWork->rows[i].ribbon);
        if (i == 0) {
            renderWork->rows[i].font.x = (screen->rows[i].ribbon.x + renderWork->rows[i].ribbon.width) - 68;
        } else {
            screen->rows[i].font.x = (renderWork->rows[i].ribbon.x + screen->rows[i].ribbon.width) - 78;
        }
        renderWork->rows[i].font.y = renderWork->rows[i].ribbon.y + 4;
        x1_eTagFontMain(&screen->rows[i].font);
        screen->rows[i].number.y = screen->rows[i].ribbon.y + 4;
        if (i == 0) {
            PlayerRecord *character = (PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(x1_MenuWork.chrNo);
            renderWork->rows[i].number.x = (renderWork->rows[i].ribbon.x + renderWork->rows[i].ribbon.width) - 60;
            screen->rows[i].number.x1_digits = 4;
            renderWork->rows[i].number.format = 0;
            screen->rows[i].number.value = character->ether_points;
        } else {
            unit = (UnitOrgRecord *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(x1_MenuWork.chrNo);
            renderWork->rows[i].number.x = (screen->rows[i].ribbon.x + renderWork->rows[i].ribbon.width) - 48;
            screen->rows[i].number.x1_digits = 2;
            screen->rows[i].number.format = 3;
            screen->rows[i].number.value = (ETHER_CAP_MAX << 16) + unit->capUsed;
        }
        x1_eNumberMain(&renderWork->rows[i].number);
    }

    if (!x1_StepDrawRun) {
        equippedSum = 0;
        messageColor = &msg01_4_0036DC30[0][1];
        unit = (UnitOrgRecord *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(x1_MenuWork.chrNo);
        for (i = 0; i < ETHER_SLOT_COUNT; i++) {
            equippedSum += unit->etherId[i];
        }

        if (equippedSum == 0) {
            messageColor[2] = ETHER_TINT_DIM;
            messageColor[1] = ETHER_TINT_DIM;
            messageColor[0] = ETHER_TINT_DIM;
        } else {
            messageColor[2] = ETHER_TINT_BRIGHT;
            messageColor[1] = ETHER_TINT_BRIGHT;
            messageColor[0] = ETHER_TINT_BRIGHT;
        }
    }
    x1_MoveSlide(&screen->message.x, &messageTarget, 3.0f);
    x1_eMessageMain(&screen->message);
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const EtherL1R1SpriteIdPair x1_etherL1R1SpriteTable[1] = {{.id = {274, 272}}};

const EtherL1R1SlideStep x1_etherL1R1SlideTable[1] = {{.side = {1, -1}}};

/* Runs the L1 and R1 sprites of the command menu. L1 or R1 kicks the matching
 * sprite's slide offset, which then eases back to zero. */
void x1_MenuEtherL1R1Main(void) {
    EtherL1R1Work *self = x1_MenuEtherL1R1;
    EtherL1R1SpriteIdPair spriteIds;
    signed char *slideOffset;
    int i;

    /* A draw run draws the marks as the last pass left them and sets none up. */
    if (x1_StepDrawRun && self->state != ETHER_BLOCK_RUN) {
        return;
    }
    switch (self->state) {
    case ETHER_BLOCK_INIT:
        spriteIds = x1_etherL1R1SpriteTable[0];
        self->spriteWork = ETHER_STYLE_SPRITE;
        for (i = 0; i < 2; i++) {
            x1_eSpriteSet(&self->sprite[i], spriteIds.id[i]);
            self->sprite[i].work = self->spriteWork;
            self->sprite[i].y = 214;
        }
        self->sprite[0].x = ETHER_OFFSCREEN_LEFT(-45);
        self->sprite[1].x = ETHER_OFFSCREEN_RIGHT;
        slideOffset = self->slideOffset;
        self->slideOffset[1] = 0;
        self->slideOffset[0] = 0;
        i = ETHER_BLOCK_RUN;
        self->state = i;
        break;
    case ETHER_BLOCK_RUN: slideOffset = self->slideOffset; break;
    default: return;
    }

    {
        short target[2];
        int menuState = x1_MenuWork.state;

        target[0] = ETHER_OFFSCREEN_LEFT(-45);
        target[1] = ETHER_OFFSCREEN_RIGHT;
        if (menuState == ETHER_STATE_COMMAND) {
            target[0] = 8;
            target[1] = 475;
            if (!x1_StepDrawRun) {
                if (x1_PadData[0].pressed & PAD_L1) {
                    self->slideOffset[0] = -ETHER_ARROW_KICK;
                } else if (x1_PadData[0].pressed & PAD_R1) {
                    self->slideOffset[1] = ETHER_ARROW_KICK;
                }
            }
        }

        if (!x1_StepDrawRun) {
            EtherL1R1SlideStep step = x1_etherL1R1SlideTable[0];

            for (i = 0; i < 2; i++) {
                if (self->slideOffset[i] != 0) {
                    self->slideOffset[i] = self->slideOffset[i] + step.side[i];
                }
            }
        }

        for (i = 0; i < 2; i++) {
            if (x1_StepDrawRun) {
                x1_MoveSlide(&self->sprite[i].x, &target[i], 3.0f);
            } else {
                /* The offset belongs to the position that the mark moves to, so the picture
                 * moves from the position before the pass to the one with the offset. */
                short from = x1_StepShownLogical(&self->sprite[i].x);

                x1_MoveSlide(&self->sprite[i].x, &target[i], 3.0f);
                x1_StepShownMove(&self->sprite[i].x, from,
                                 (short)(x1_StepShownLogical(&self->sprite[i].x) + slideOffset[i]));
            }
            x1_eSpriteMain(&self->sprite[i]);
        }
    }
}

/* Runs the party status windows: lays out one window per party member, slides
 * them to their state's positions, and moves the selected member's window to
 * the fixed selected position. */
void x1_MenuEtherStatusMain(void) {
    EtherPartyStatusWork *screen = x1_MenuEtherStatus;
    short targetX[8];
    short targetY[8];
    short targetWidth[8];
    short targetHeight[8];
    short targetPanelX[8];
    int i;

    /* A draw run draws the windows as the last pass left them and sets none up. */
    if (x1_StepDrawRun && screen->header.state != ETHER_BLOCK_RUN) {
        return;
    }
    switch (screen->header.state) {
    case ETHER_BLOCK_INIT:
        screen->header.color = ETHER_STYLE_STATUS;
        {
            for (i = 0; i < x1_MenuWork.partyCount; i++) {
                short chrNo = x1_MenuEtherParty[i];
                int windowX;
                x1_WindowDXSet(&screen->window[i]);
                windowX = ETHER_STATUS_HIDDEN_X(i);
                screen->window[i].x = windowX;
                screen->window[i].y = (i / 2) * 104 + 64;
                screen->window[i].style = screen->header.color;
                screen->window[i].width = 240;
                screen->window[i].height = 82;
                screen->window[i].ribbon_initialized = 1;
                if (x1_PartyAttackerCheck(chrNo)) {
                    screen->window[i].tag_id = x1_MenuTagTextGet(MENU_TAG_COMBATANT);
                } else {
                    screen->window[i].tag_id = x1_MenuTagTextGet(MENU_TAG_RESERVE);
                }
                screen->window[i].close_callback = x1_MenuStatusDisp;
                screen->window[i].close_callback_arg = screen->panel + i;
                screen->panel[i].offsetX = 0;
                screen->panel[i].chrNo = chrNo;
                screen->panel[i].enabled = 0;
                screen->panel[i].offsetY = 0;
                screen->window[i].state = WINDOWDX_STATE_OPEN;
                x1_WindowDXMain(&screen->window[i]);
                screen->window[i].state = WINDOWDX_STATE_READY;
            }
        }
        for (i = 0; i < 1; i++) {
            x1_eCursolSet(&screen->x1_cursor[i], 0);
            screen->x1_cursor[i].state = 0;
            screen->x1_cursor[i].work = ETHER_STYLE_SPRITE;
        }
        screen->header.active = 0;
        screen->header.collapsed = 0;
        screen->header.resetByte = 0;
        screen->header.verticalFirst = 0;
        {
            unsigned char initialParty = x1_MenuWork.partyCursor;

            screen->header.state = ETHER_BLOCK_RUN;
            screen->header.previousParty = initialParty;
        }
        /* fall through */
    case ETHER_BLOCK_RUN:
        for (i = 0; i < x1_MenuWork.partyCount; i++) {
            targetX[i] = ETHER_STATUS_HIDDEN_X(i);
            targetY[i] = (i / 2) * 104 + 64;
            targetWidth[i] = 240;
            targetHeight[i] = 82;
            targetPanelX[i] = 0;
        }

        /* Slide targets for the windows, by menu state. A draw run changes none of them. */
        switch (x1_StepDrawRun ? -1 : x1_MenuWork.state) {
        case ETHER_STATE_CHARACTER:
            if ((unsigned char)(x1_MenuWork.flags & MENU_FLAG_ENTER)) {
                screen->header.active = 1;
                screen->x1_cursor[0].state = E_MODE_SHOW_START;
                screen->header.verticalFirst = 1;
                if ((unsigned char)(screen->header.collapsed & ETHER_STATUS_FLAG_SLID)) {
                    if (i != x1_MenuWork.partyCursor) {
                        screen->window[i].y = 24;
                        screen->window[i].x = ETHER_STATUS_HIDDEN_X(i);
                    }
                    screen->header.collapsed &= ~ETHER_STATUS_FLAG_SLID;
                }
            }
            for (i = 0; i < x1_MenuWork.partyCount; i++) {
                targetX[i] = (i & 1) * 240 + 16;
            }
            break;
        case ETHER_STATE_COMMAND:
        case ETHER_STATE_USE_LIST:
        case ETHER_STATE_USE_TARGET:
        case ETHER_STATE_EQUIP:
        case ETHER_STATE_EPTS_LIST:
        case ETHER_STATE_EPTS_ACTION:
        case ETHER_STATE_EVOLVE_SLOT:
        case ETHER_STATE_EVOLVE_CONFIRM:
        case ETHER_STATE_EVOLVE_DONE:
        case ETHER_STATE_TRANSFER_ENTRY:
        case ETHER_STATE_TRANSFER_TARGET:
        case ETHER_STATE_TRANSFER_CONFIRM:
        case ETHER_STATE_TRANSFER_DONE:
            if ((unsigned char)(x1_MenuWork.flags & MENU_FLAG_ENTER)) {
                switch (x1_MenuWork.state) {
                case ETHER_STATE_COMMAND:
                    screen->x1_cursor[0].state = 0;
                    screen->header.previousParty = x1_MenuWork.partyCursor;
                    /* The character selection also refreshes the attacker tags. */
                case ETHER_STATE_EPTS_LIST:
                case ETHER_STATE_EPTS_ACTION:
                    for (i = 0; i < x1_MenuWork.partyCount; i++) {
                        short chrNo = x1_MenuEtherParty[i];
                        x1_PartyAttackerCheck(chrNo);
                        if (x1_PartyAttackerCheck(chrNo) != 0) {
                            screen->window[i].title_font.render.text = x1_MenuTagTextGet(MENU_TAG_COMBATANT);
                        } else {
                            screen->window[i].title_font.render.text = x1_MenuTagTextGet(MENU_TAG_RESERVE);
                        }
                    }
                    break;
                case ETHER_STATE_USE_LIST:
                    for (i = 0; i < x1_MenuWork.partyCount; i++) {
                        screen->window[i].title_font.render.text = x1_MenuTagTextGet(MENU_TAG_USER);
                    }
                    break;
                case ETHER_STATE_TRANSFER_TARGET:
                    for (i = 0; i < x1_MenuWork.partyCount; i++) {
                        screen->window[i].title_font.render.text = x1_MenuTagTextGet(MENU_TAG_FROM);
                    }
                    break;
                }
            }
            if (screen->header.previousParty != x1_MenuWork.partyCursor) {
                screen->window[x1_MenuWork.partyCursor].x = 264;
                screen->window[x1_MenuWork.partyCursor].y = 32;
                screen->header.previousParty = x1_MenuWork.partyCursor;
            }
            if ((unsigned char)(screen->header.collapsed & ETHER_STATUS_FLAG_SLID)) {
                for (i = 0; i < x1_MenuWork.partyCount; i++) {
                    if (i == x1_MenuWork.partyCursor) {
                        targetX[i] = 264;
                        targetY[i] = 32;
                    } else {
                        targetX[i] = ETHER_STATUS_HIDDEN_X(i);
                        screen->window[i].x = targetX[i];
                    }
                }
            } else {
                for (i = 0; i < x1_MenuWork.partyCount; i++) {
                    if (i == x1_MenuWork.partyCursor) {
                        targetX[i] = 264;
                        targetY[i] = 32;
                    }
                }
                if (targetY[x1_MenuWork.partyCursor] == screen->window[x1_MenuWork.partyCursor].y) {
                    screen->header.collapsed |= ETHER_STATUS_FLAG_SLID;
                }
            }
            screen->header.active = 0;
            screen->header.verticalFirst = 0;
            break;
        }

        /* Move each window toward its target, then draw it. */
        for (i = 0; i < x1_MenuWork.partyCount; i++) {
            if (x1_StepDrawRun) {
                /* Every field the last pass moved, at the part reached. */
                x1_MoveSlide(&screen->window[i].width, &targetWidth[i], 3.0f);
                x1_MoveSlide(&screen->window[i].height, &targetHeight[i], 3.0f);
                x1_MoveSlide(&screen->panel[i].offsetX, &targetPanelX[i], 3.0f);
                x1_MoveSlide(&screen->window[i].x, &targetX[i], 3.0f);
                x1_MoveSlide(&screen->window[i].y, &targetY[i], 3.0f);
            } else if (screen->header.verticalFirst == 0) {
                x1_MoveSlide(&screen->window[i].width, &targetWidth[i], 3.0f);
                x1_MoveSlide(&screen->window[i].height, &targetHeight[i], 3.0f);
                x1_MoveSlide(&screen->panel[i].offsetX, &targetPanelX[i], 3.0f);
                x1_MoveSlide(&screen->window[i].x, &targetX[i], 3.0f);
                if (EtherSlideLogical(&screen->window[i].x) == targetX[i]) {
                    x1_MoveSlide(&screen->window[i].y, &targetY[i], 3.0f);
                }
            } else {
                x1_MoveSlide(&screen->window[i].y, &targetY[i], 3.0f);
                if (EtherSlideLogical(&screen->window[i].y) == targetY[i]) {
                    x1_MoveSlide(&screen->window[i].width, &targetWidth[i], 3.0f);
                    x1_MoveSlide(&screen->panel[i].offsetX, &targetPanelX[i], 3.0f);
                    x1_MoveSlide(&screen->window[i].x, &targetX[i], 3.0f);
                }
            }
            if (i == x1_MenuWork.partyCursor) {
                screen->window[i].style = ETHER_STYLE_STATUS_SELECTED;
            } else {
                screen->window[i].style = ETHER_STYLE_STATUS_IDLE;
            }
            x1_WindowDXMain(&screen->window[i]);
        }
        screen->x1_cursor[0].x = screen->window[x1_MenuWork.partyCursor].x + 3;
        {
            signed char yParty = x1_MenuWork.partyCursor;

            screen->x1_cursor[0].work = ETHER_STYLE_SPRITE;
            screen->x1_cursor[0].y = screen->window[yParty].y + screen->window[yParty].height / 2 - 4;
        }
        x1_eCursolMain(&screen->x1_cursor[0]);
        break;
    }
}

/* Runs the target status windows used by item use and transfer: lays out the
 * party windows, scrolls the target list, and draws the frames and cursors. */
void x1_MenuEtherStatusMain2(void) {
    EtherTargetStatusWork *screen = x1_MenuEtherStatus2;
    int i;

    if (x1_MenuWork.state == ETHER_STATE_EXIT) {
        return;
    }
    /* A draw run draws the windows as the last pass left them and sets none up. */
    if (x1_StepDrawRun && screen->state != ETHER_BLOCK_RUN) {
        return;
    }
    switch (screen->state) {
    case ETHER_BLOCK_INIT:
        screen->color = ETHER_STYLE_TARGET;
        for (i = 0; i < x1_MenuWork.partyCount; i++) {
            x1_WindowDXSet(&screen->window[i]);
            screen->window[i].x = ETHER_OFFSCREEN_LEFT(-272);
            screen->window[i].width = 240;
            screen->window[i].height = 82;
            screen->window[i].style = screen->color;
            screen->window[i].y = i * 104 + 64;
            screen->window[i].ribbon_initialized = 1;
            screen->window[i].tag_id = x1_MenuTagTextGet(MENU_TAG_TARGET);
            screen->window[i].close_callback = x1_MenuStatusDisp;
            screen->window[i].close_callback_arg = &screen->panel[i];
            screen->panel[i].chrNo = x1_MenuEtherParty[i];
            screen->panel[i].offsetX = 0;
            screen->panel[i].offsetY = 0;
            screen->window[i].state = WINDOWDX_STATE_OPEN;
            x1_WindowDXMain(&screen->window[i]);
            screen->window[i].state = WINDOWDX_STATE_READY;
        }
        for (i = 0; i < 3; i++) {
            x1_eCursolSet(&screen->x1_cursor[i], i);
            screen->x1_cursor[i].state = E_MODE_SHOW_START;
            screen->x1_cursor[i].work = screen->color + 16;
        }
        for (i = 0; i < 2; i++) {
            screen->frame[0][i].kind = ETHER_STYLE_SPRITE;
            screen->frame[1][i].kind = 0;
        }
        screen->scrollOffset = 0;
        screen->visibleRow = 0;
        {
            unsigned char initialTargetCursor = x1_MenuWork.targetCursor;

            screen->state = ETHER_BLOCK_RUN;
            screen->previousCursor = initialTargetCursor;
        }
        screen->targetInitialized = 0;
        screen->drawFrame = 0;
        screen->multiCursor = 0;
        screen->listMode = 0;
        screen->scrollLimit = 0;
        screen->visibleCount = 0;
        screen->active = 0;
        break;
    case ETHER_BLOCK_RUN: break;
    default: return;
    }

    {
        short targetX[8];
        short targetY[8];

        for (i = 0; i < 8; i++) {
            targetX[i] = ETHER_OFFSCREEN_LEFT(-272);
            targetY[i] = i * 104 + 64;
        }
        /* Target list layout for the menu state. A draw run changes none of it. */
        switch (x1_StepDrawRun ? -1 : x1_MenuWork.state) {
        case ETHER_STATE_USE_LIST:
            screen->active = 1;
            screen->drawFrame = 1;
            screen->visibleCount = x1_MenuWork.partyCount;
            /* fall through */
        case ETHER_STATE_USE_TARGET:
            if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
                for (i = 0; i < x1_MenuWork.partyCount; i++) {
                    screen->panel[i].chrNo = x1_MenuEtherParty[i];
                    screen->window[i].title_font.render.text = x1_MenuTagTextGet(MENU_TAG_TARGET);
                }
                if (x1_MenuWork.state == ETHER_STATE_USE_LIST) {
                    screen->x1_cursor[0].state = 0;
                } else {
                    screen->x1_cursor[0].state = E_MODE_SHOW_START;
                }
                {
                    int viewportWidth = 256;
                    MenuEtherWork *frameMenu;

                    screen->frame[0][0].height = 48;
                    frameMenu = &x1_MenuWork;
                    screen->frame[0][0].x = 0;
                    screen->frame[0][1].width = screen->frame[0][0].width = viewportWidth;
                    screen->frame[0][1].y = 354;
                    screen->frame[0][1].height = 158;
                    screen->frame[0][0].y = 0;
                    screen->frame[0][1].x = 0;
                    screen->previousCursor = frameMenu->targetCursor;
                    screen->scrollLimit = frameMenu->partyCount - 3;
                }
            }
            if (screen->previousCursor != x1_MenuWork.targetCursor) {
                if (x1_MenuWork.targetCursor < screen->previousCursor) {
                    if (screen->visibleRow == 0) {
                        screen->scrollOffset--;
                        x1_MenuWork.wait = ETHER_WAIT_SCROLL;
                    } else {
                        screen->visibleRow--;
                    }
                } else {
                    if (screen->visibleRow == 2) {
                        screen->scrollOffset++;
                        x1_MenuWork.wait = ETHER_WAIT_SCROLL;
                    } else {
                        screen->visibleRow++;
                    }
                }
                screen->previousCursor = x1_MenuWork.targetCursor;
            }
            for (i = 0; i < x1_MenuWork.partyCount; i++) {
                targetX[i] = 16;
                targetY[i] = (i - screen->scrollOffset) * 104 + 64;
            }
            if (screen->window[0].x == targetX[0]) {
                screen->listMode = 1;
            }
            if (screen->window[x1_MenuWork.targetCursor].y == targetY[x1_MenuWork.targetCursor]) {
                if (x1_MenuWork.state == ETHER_STATE_USE_TARGET && screen->x1_cursor[0].state == 0) {
                    screen->x1_cursor[0].state = E_MODE_SHOW_START;
                }
                x1_MenuWork.wait = 0;
            }
            break;
        case ETHER_STATE_TRANSFER_TARGET:
            if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
                unsigned char targetsInitialized = screen->targetInitialized;

                screen->drawFrame = 1;
                screen->active = 1;
                screen->visibleCount = x1_MenuWork.targetCount;
                if (targetsInitialized == 0) {
                    for (i = 0; i < x1_MenuWork.targetCount; i++) {
                        screen->panel[i].chrNo = x1_MenuEtherParty[x1_MenuWork.targetList[i]];
                        screen->window[i].title_font.render.text = x1_MenuTagTextGet(MENU_TAG_TO);
                        screen->window[i].x = ETHER_OFFSCREEN_LEFT(-272);
                        screen->window[i].y = i * 100 + 96;
                    }
                    screen->x1_cursor[0].state = E_MODE_SHOW_START;
                    {
                        unsigned char targetCursor = x1_MenuWork.targetCursor;

                        screen->targetInitialized = 1;
                        screen->previousCursor = targetCursor;
                    }
                }
                screen->frame[0][0].height = 80;
                screen->frame[0][0].x = 0;
                screen->frame[0][1].width = screen->frame[0][0].width = 256;
                screen->frame[0][1].y = 378;
                screen->frame[0][1].height = 134;
                screen->frame[0][0].y = 0;
                screen->frame[0][1].x = 0;
                screen->scrollLimit = x1_MenuWork.targetCount - 3;
            }
            if (screen->previousCursor != x1_MenuWork.targetCursor) {
                if (x1_MenuWork.targetCursor < screen->previousCursor) {
                    if (screen->visibleRow == 0) {
                        screen->scrollOffset--;
                        x1_MenuWork.wait = ETHER_WAIT_SCROLL;
                    } else {
                        screen->visibleRow--;
                    }
                } else {
                    if (screen->visibleRow == 2) {
                        screen->scrollOffset++;
                        x1_MenuWork.wait = ETHER_WAIT_SCROLL;
                    } else {
                        screen->visibleRow++;
                    }
                }
                screen->previousCursor = x1_MenuWork.targetCursor;
            }
            for (i = 0; i < x1_MenuWork.targetCount; i++) {
                targetX[i] = 16;
                targetY[i] = (i - screen->scrollOffset) * 100 + 96;
            }
            if (screen->window[0].x == targetX[0]) {
                screen->listMode = 2;
            }
            if (screen->window[x1_MenuWork.targetCursor].y == targetY[x1_MenuWork.targetCursor]) {
                x1_eCursolModeChange(&screen->x1_cursor[0], E_MODE_SHOW_START);
                x1_MenuWork.wait = 0;
            }
            break;
        case ETHER_STATE_TRANSFER_CONFIRM:
            screen->listMode = 0;
            screen->drawFrame = 1;
            /* fall through */
        case ETHER_STATE_TRANSFER_DONE:
            for (i = 0; i < x1_MenuWork.partyCount; i++) {
                targetY[i] = (i - screen->scrollOffset) * 100 + 96;
            }
            targetX[x1_MenuWork.targetCursor] = 16;
            targetY[x1_MenuWork.targetCursor] = 96;
            break;
        default:
            if (!x1_StepDrawRun) {
                screen->scrollOffset = 0;
                screen->visibleRow = 0;
                screen->targetInitialized = 0;
                if (screen->window[0].x == targetX[0]) {
                    screen->drawFrame = 0;
                }
                screen->listMode = 0;
            }
            break;
        }

        if (screen->active == 0) {
            return;
        }
        /* Draw the scroll frame, the target windows and the cursors. */
        if (screen->drawFrame != 0) {
            for (i = 0; i < 2; i++) {
                x1_endPrintExtFunc(screen->color, END_PRINT_CMD_Z_SCISSOR, &screen->frame[0][i]);
            }
            screen->scrollBar.width = 256;
            screen->scrollBar.y = 48;
            screen->scrollBar.x = 0;
            if (screen->listMode == 2) {
                screen->scrollBar.y = 80;
            }
            screen->scrollBar.height = 354 - screen->scrollBar.y;
            x1_endPrintExtFunc(screen->color, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_SET, &screen->scrollBar);
        }
        for (i = 0; i < screen->visibleCount; i++) {
            short *xTarget = &targetX[i];

            x1_MoveSlide(&screen->window[i].x, xTarget, 3.0f);
            if (x1_StepDrawRun || EtherSlideLogical(&screen->window[i].x) == *xTarget) {
                x1_MoveSlide(&screen->window[i].y, &targetY[i], 3.0f);
            }
            {
                unsigned short clipOffset = screen->window[i].y + 39;

                if (clipOffset < 415) {
                    x1_WindowDXMain(&screen->window[i]);
                }
            }
        }
        if (x1_MenuWork.useType == ETHER_USE_SINGLE || x1_MenuWork.useType == ETHER_USE_SELF ||
            x1_MenuWork.state == ETHER_STATE_TRANSFER_TARGET) {
            screen->x1_cursor[0].x = screen->window[x1_MenuWork.targetCursor].x + 3;
            screen->x1_cursor[0].y =
                screen->window[x1_MenuWork.targetCursor].y + screen->window[x1_MenuWork.targetCursor].height / 2 - 4;
            x1_eCursolMain(&screen->x1_cursor[0]);
            if (screen->scrollLimit > 0 && screen->x1_cursor[0].state != 0 && screen->listMode != 0) {
                if (screen->scrollOffset != 0) {
                    screen->x1_cursor[1].x = 240;
                    if (screen->listMode == 1) {
                        screen->x1_cursor[1].y = 50;
                    } else {
                        screen->x1_cursor[1].y = 82;
                    }
                    x1_eCursolMain(&screen->x1_cursor[1]);
                }
                if ((unsigned char)screen->scrollOffset != (unsigned char)screen->scrollLimit) {
                    screen->x1_cursor[2].x = 240;
                    if (screen->listMode == 1) {
                        screen->x1_cursor[2].y = 338;
                    } else {
                        screen->x1_cursor[2].y = 362;
                    }
                    x1_eCursolMain(&screen->x1_cursor[2]);
                }
            }
        } else if (x1_MenuWork.useType == ETHER_USE_PARTY) {
            int count = x1_MenuWork.partyCount;
            if (count >= 4) {
                count = 3;
            }

            if (x1_StepDrawRun) {
                /* The cursor stays on the window of the last pass. */
            } else if (screen->multiCursor == count - 1) {
                screen->multiCursor = 0;
            } else {
                screen->multiCursor++;
            }
            screen->x1_cursor[0].x = screen->window[screen->multiCursor].x + 3;
            screen->x1_cursor[0].y = screen->multiCursor * 104 + 101;
            x1_eCursolMain(&screen->x1_cursor[0]);
        }
        if (screen->drawFrame != 0) {
            EtherPasBox *nextFrame = screen->frame[1];

            for (i = 0; i < 2; i++) {
                EtherPasBox *callFrame = nextFrame;

                screen->frame[1][i].width = screen->frame[0][i].width;
                screen->frame[1][i].x = screen->frame[0][i].x;
                screen->frame[1][i].y = screen->frame[0][i].y;
                screen->frame[1][i].height = screen->frame[0][i].height;
                nextFrame++;
                x1_endPrintExtFunc(screen->color, END_PRINT_CMD_Z_SCISSOR, callFrame);
            }
            x1_endPrintExtFunc(screen->color, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_RESET, 0);
        }
    }
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */

/* Runs the two ether list windows: configures them on first entry and sets
 * their positions for the current menu state. */
void x1_MenuEtherListMain(void) {
    short targetX[2];
    EtherMenuListsWork *screen = x1_MenuEtherList;
    int i;

    /* A draw run draws the lists as the last pass left them and sets none up. */
    if (x1_StepDrawRun && screen->state != ETHER_BLOCK_RUN) {
        return;
    }
    switch (screen->state) {
    case ETHER_BLOCK_INIT:
        screen->work = ETHER_STYLE_LIST;
        for (i = 0; i < 2; i++) {
            screen->window[i].style = screen->work;
            screen->window[i].items = 0;
            screen->window[i].x = ETHER_OFFSCREEN_RIGHT;
            screen->window[i].y = 64;
            x1_WindowSPSet(&screen->window[i]);
        }
        for (i = 0; i < 8; i++) {
            x1_eSpriteSet(&screen->sprite[i], 1546);
            screen->sprite[i].work = ETHER_STYLE_SPRITE;
        }
        for (i = 0; i < 8; i++) {
            x1_eNumberSet(&screen->number[i], 0);
            screen->number[i].work = ETHER_STYLE_NUMBER;
        }
        screen->configured = 0;
        screen->state = ETHER_BLOCK_RUN;
        screen->acquireLayout = 0;
        screen->showNumbers = 0;
        break;
    case ETHER_BLOCK_RUN: break;
    default: return;
    }

    if (screen->acquireLayout == 0) {
        targetX[0] = ETHER_OFFSCREEN_RIGHT;
        targetX[1] = ETHER_OFFSCREEN_LEFT(-262);
    } else {
        targetX[1] = ETHER_OFFSCREEN_LEFT(-262);
        targetX[0] = ETHER_OFFSCREEN_LEFT(-262);
    }
    /* A draw run changes none of what the menu state sets up. */
    switch (x1_StepDrawRun ? -1 : x1_MenuWork.state) {
    case ETHER_STATE_USE_LIST:
        if ((x1_MenuWork.flags & MENU_FLAG_ENTER) && screen->configured == 0) {
            WindowSPCursor *window = &screen->window[0];

            screen->window[0].x = ETHER_OFFSCREEN_RIGHT;
            screen->window[0].y = 144;
            screen->window[0].height = 222;
            screen->window[0].rows = 9;
            screen->window[0].width = 232;
            screen->window[0].title = x1_text(X1_TEXT_MAIN_ETHER_LIST_EP_TITLE_TEXT);
            screen->window[0].columns = 1;
            screen->window[0].items = x1_MenuListGet(0);
            screen->window[0].draw_flags = 7;
            x1_WindowSPItemChange(window);
            x1_WindowSPSetSelect(window, x1_MenuKeepSelect);
            screen->window[0].state = 17;
            x1_WindowSPMain(window);
            screen->configured = 1;
            screen->acquireLayout = 0;
            screen->showNumbers = 0;
        }
        /* fall through */
    case ETHER_STATE_USE_TARGET: targetX[0] = 272; break;
    case ETHER_STATE_EQUIP:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            WindowSPCursor *window = &screen->window[0];

            screen->window[0].x = ETHER_OFFSCREEN_RIGHT;
            screen->window[0].y = 160;
            screen->window[0].height = 198;
            screen->window[0].rows = 8;
            screen->window[0].width = 256;
            screen->window[0].title = x1_text(X1_TEXT_MAIN_ETHER_LIST_WT_TITLE_TEXT);
            screen->window[0].columns = 1;
            screen->window[0].items = x1_MenuListGet(0);
            screen->window[0].draw_flags = 3;
            x1_WindowSPItemChange(window);
            x1_WindowSPSetSelect(window, &x1_MenuKeepSelect[ETHER_KEEP_SLOT_SIZE]);
            screen->window[0].state = 17;
            x1_WindowSPMain(window);
            screen->acquireLayout = 0;
            screen->showNumbers = 1;
        }
        targetX[0] = 16;
        break;
    case ETHER_STATE_EPTS_LIST:
        if ((x1_MenuWork.flags & MENU_FLAG_ENTER) && screen->configured == 0) {
            WindowSPCursor *window = &screen->window[0];

            screen->window[0].x = ETHER_OFFSCREEN_LEFT(-262);
            screen->window[0].y = 92;
            screen->window[0].height = 174;
            screen->window[0].width = 246;
            screen->window[0].title = x1_text(X1_TEXT_MAIN_ETHER_LIST_E_POINTS_TITLE_TEXT);
            screen->window[0].rows = 7;
            screen->window[0].columns = 1;
            screen->window[0].items = x1_MenuListGet(0);
            screen->window[0].draw_flags = 7;
            x1_WindowSPItemChange(window);
            x1_WindowSPSetSelect(window, &x1_MenuKeepSelect[2 * ETHER_KEEP_SLOT_SIZE]);
            screen->window[0].mode = 4;
            screen->window[0].state = 17;
            x1_WindowSPMain(window);
            screen->showNumbers = 0;
            screen->configured = 1;
            screen->acquireLayout = 1;
        }
        /* fall through */
    case ETHER_STATE_EPTS_ACTION:
    case ETHER_STATE_EVOLVE_SLOT:
    case ETHER_STATE_EVOLVE_CONFIRM:
    case ETHER_STATE_EVOLVE_DONE:
    case ETHER_STATE_TRANSFER_ENTRY: targetX[0] = 10; break;
    case ETHER_STATE_TRANSFER_CONFIRM: {
        unsigned char initializeList = x1_MenuWork.flags & MENU_FLAG_ENTER;

        if (initializeList) {
            WindowSPCursor *window = &screen->window[1];
            i = 0;

            screen->window[1].x = ETHER_OFFSCREEN_LEFT(-262);
            screen->window[1].y = 196;
            screen->window[1].width = 246;
            screen->window[1].height = 174;
            screen->window[1].draw_flags = 7;
            screen->window[1].columns = 1;
            screen->window[1].rows = 7;
            screen->window[1].title = x1_text(X1_TEXT_MAIN_ETHER_LIST_SUB_TITLE_TEXT);
            screen->window[1].items = x1_MenuListGet(1);
            x1_WindowSPItemChange(window);
            screen->window[1].mode = 4;
            screen->window[1].state = 17;
            x1_WindowSPMain(window);
            {
                int *sortRows = x1_MenuSortAddrGet(1);
                int count = x1_MenuSortCheck(1);

                while (i < count) {
                    short rowEther = sortRows[i];
                    signed char targetEther = x1_MenuWork.etherId;

                    if (rowEther == targetEther) {
                        break;
                    }
                    i++;
                }
                x1_WindowSPSelectJump(window, i);
            }
            screen->configured = 2;
        }
    }
        /* fall through */
    case ETHER_STATE_TRANSFER_DONE: targetX[1] = 10; break;
    default:
        if (!x1_StepDrawRun) {
            screen->configured = 0;
        }
        break;
    }
    for (i = 0; i < 2; i++) {
        x1_MoveSlide(&screen->window[i].x, &targetX[i], 3.0f);
        x1_WindowSPMain(&screen->window[i]);
    }
    /* Icon and number for each visible row, when numbers are shown. */
    if (screen->showNumbers != 0) {
        unsigned int iconIndex = 0;
        int displayRow;

        for (displayRow = 0; displayRow < 8; displayRow++) {
            int row = screen->window[0].current_row + displayRow;

            if (row < screen->window[0].item_count) {
                if (screen->window[0].items[row].status != 0) {
                    screen->sprite[iconIndex].x = (screen->window[0].x + screen->window[0].width) - 39;
                    screen->sprite[iconIndex].y = (screen->window[0].y + displayRow * ETHER_ROW_HEIGHT) + 3;
                    x1_eSpriteMain(&screen->sprite[iconIndex]);
                    iconIndex++;
                }
                screen->number[displayRow].x = (screen->window[0].x + screen->window[0].width) - 63;
                {
                    unsigned short numberWindowY = screen->window[0].y;

                    screen->number[displayRow].x1_digits = 2;
                    screen->number[displayRow].format = 0;
                    screen->number[displayRow].y = (numberWindowY + displayRow * ETHER_ROW_HEIGHT) + 7;
                }
                screen->number[displayRow].value = screen->window[0].items[row].amount;
                x1_eNumberMain(&screen->number[displayRow]);
            }
        }
    }
}

char x1_etherResultTitleText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_ETHER_RESULT_TITLE_TEXT);

/* Runs the result window of the ether menu: its messages, numbers and cursor
 * for the evolve slot and transfer views. */
void x1_MenuEtherListMain2(void) {
    EtherResultWork *screen = x1_MenuEtherList2;
    WindowDX *window;
    short targetX;
    short targetY;
    int i;

    /* A draw run draws the result window as the last pass left it and sets none up. */
    if (x1_StepDrawRun && screen->state != ETHER_BLOCK_RUN) {
        return;
    }
    switch (screen->state) {
    case ETHER_BLOCK_INIT:
        screen->work = ETHER_STYLE_LIST;
        window = &screen->window;
        x1_WindowDXSet(window);
        screen->window.x = ETHER_OFFSCREEN_LEFT(-240);
        screen->window.y = 280;
        screen->window.width = 185;
        screen->window.height = 78;
        screen->window.style = screen->work;
        screen->window.tag_id = x1_etherResultTitleText;
        screen->window.state = WINDOWDX_STATE_OPEN;
        x1_WindowDXMain(&screen->window);
        screen->window.state = WINDOWDX_STATE_READY;
        for (i = 0; i < 3; i++) {
            x1_eMessageSet(&screen->messages[i], 0);
            screen->messages[i].mode = E_MODE_SHOW_START;
            screen->messages[i].draw_parameter = screen->work + 2;
        }
        for (i = 0; i < 3; i++) {
            x1_eNumberSet(&screen->numbers[i], 0);
            screen->numbers[i].work = screen->work + 2;
            screen->numbers[i].format = 0;
            screen->numbers[i].x1_digits = 4;
            screen->numbers[i].value = 0;
        }
        x1_eCursolSet(&screen->x1_cursor, 0);
        screen->x1_cursor.state = 0;
        screen->rightPanel = 0;
        screen->state = ETHER_BLOCK_RUN;
        screen->x1_cursor.work = screen->work + 2;
        break;
    case ETHER_BLOCK_RUN: window = &screen->window; break;
    default: return;
    }

    if (screen->rightPanel == 0) {
        targetX = ETHER_OFFSCREEN_LEFT(-243);
        targetY = 288;
    } else {
        targetX = ETHER_OFFSCREEN_RIGHT;
        targetY = 144;
    }
    /* Slide target and text for the menu state. A draw run changes none of it. */
    switch (x1_StepDrawRun ? -1 : x1_MenuWork.state) {
    case ETHER_STATE_EVOLVE_SLOT:
        if ((unsigned char)(x1_MenuWork.flags & MENU_FLAG_ENTER)) {
            unsigned char *slotEthers;
            screen->x1_cursor.state = E_MODE_SHOW_START;
            screen->window.x = ETHER_OFFSCREEN_LEFT(-240);
            screen->window.y = 288;
            screen->window.height = 78;
            screen->window.title_font.render.text = x1_etherResultTitleText;
            screen->rightPanel = 0;
            slotEthers = x1_MenuEtherDataGet(x1_MenuSortGet(0, x1_MenuWork.listSelect));
            for (i = 0; i < 3; i++) {
                if (slotEthers[i] != 0) {
                    screen->messages[i].text = X1_OVERLAY_CALL(1, x1_dataEthNameGet)(slotEthers[i])[0];
                    screen->numbers[i].value = X1_OVERLAY_CALL(1, x1_dataEthGet)(slotEthers[i])->pointCost;
                    if (X1_OVERLAY_CALL(1, x1_dataEtherLearnGet)(x1_MenuWork.chrNo, slotEthers[i]) != 0) {
                        screen->messages[i].color_b = ETHER_TINT_DIM;
                        screen->messages[i].color_g = ETHER_TINT_DIM;
                        screen->messages[i].color_r = ETHER_TINT_DIM;
                    } else {
                        screen->messages[i].color_b = 0x80;
                        screen->messages[i].color_g = 0x80;
                        screen->messages[i].color_r = 0x80;
                    }
                } else {
                    screen->messages[i].text = 0;
                    screen->numbers[i].value = 0;
                }
            }
        }
    case ETHER_STATE_EVOLVE_CONFIRM: targetX = 71; break;
    case ETHER_STATE_TRANSFER_TARGET:
        if ((unsigned char)(x1_MenuWork.flags & MENU_FLAG_ENTER)) {
            screen->rightPanel = 1;
            screen->window.x = ETHER_OFFSCREEN_RIGHT;
            screen->window.y = 144;
            screen->window.height = 30;
            screen->window.title_font.render.text = x1_text(X1_TEXT_MAIN_ETHER_TRANSFER_RENDER_TITLE);
            {
                const char **entry;
                int next;
                signed char normalShade = ETHER_TINT_BRIGHT;
                int *firstValue = &screen->numbers[0].value;

                i = 0;
                entry = X1_OVERLAY_CALL(1, x1_dataEthNameGet)(x1_MenuWork.etherId);
                *firstValue = 0;
                screen->messages[i].text = entry[0];
                screen->messages[i].color_b = normalShade;
                screen->messages[i].color_g = normalShade;
                screen->messages[i].color_r = normalShade;
                for (i = 1; i < 3; i = next) {
                    next = i + 1;
                    screen->messages[i].text = 0;
                    screen->numbers[i].value = 0;
                }
            }
        }
    case ETHER_STATE_TRANSFER_CONFIRM:
    case ETHER_STATE_TRANSFER_DONE:
        targetX = 272;
        targetY = 144;
        break;
    default:
        if (!x1_StepDrawRun) {
            screen->x1_cursor.state = 0;
        }
        break;
    }

    x1_MoveSlide(&window->x, &targetX, 3.0f);
    if (x1_StepDrawRun || EtherSlideLogical(&window->x) == targetX) {
        x1_MoveSlide(&screen->window.y, &targetY, 3.0f);
    }
    x1_WindowDXMain(window);
    for (i = 0; i < 3; i++) {
        screen->messages[i].x = screen->window.x + 19;
        screen->messages[i].y = screen->window.y + ETHER_ROW_HEIGHT * i + 3;
        x1_eMessageMain(&screen->messages[i]);
    }
    screen->x1_cursor.x = screen->window.x + 3;
    screen->x1_cursor.y = screen->window.y + x1_MenuWork.slotCursor * ETHER_ROW_HEIGHT + 7;
    x1_eCursolMain(&screen->x1_cursor);
}

/* Rebuilds the Use list rows: name, amount, and a status (usable, short of
 * E.Pts, or battle only). */
void x1_MenuEtherListMake00(void) {
    MenuListEntry *rows = x1_MenuListGet(0);
    int *sortRow = x1_MenuSortAddrGet(0);
    int count = x1_MenuSortCheck(0);
    UnitOrgRecord *unit = (UnitOrgRecord *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(x1_MenuWork.chrNo);
    int i;

    x1_MenuListMake(0, 0);
    for (i = 0; i < count; i++) {
        X1_OVERLAY_CALL(1, x1_dataTecGet)(X1_OVERLAY_CALL(1, x1_dataEthGet)((short)sortRow[i])->tecId);
        rows[i].name = x1_MenuTextGet(sortRow[i])->name;
        rows[i].amount = X1_OVERLAY_CALL(1, x1_calcTakeEpGetMenu)(x1_MenuWork.chrNo, (short)sortRow[i]);
        if (unit->ep >= rows[i].amount || x1_cheat_infinite_ep()) {
            rows[i].flag = 0;
            rows[i].status = ETHER_USE_ROW_OK;
        } else {
            rows[i].flag = 1;
            rows[i].status = ETHER_USE_ROW_EP_SHORT;
        }
        if (x1_MenuEtherUseCheck((short)sortRow[i]) == ETHER_USE_NONE) {
            rows[i].flag = 1;
            rows[i].status = ETHER_USE_ROW_BATTLE_ONLY;
        }
    }
}

/* Rebuilds the Equip list rows: the cap cost of each ether, flagged when it
 * would exceed the cap, and marked when it is already set. */
void x1_MenuEtherListMake01(void) {
    int i;
    MenuListEntry *rows = x1_MenuListGet(0);
    int *sortRow = x1_MenuSortAddrGet(0);
    int count = x1_MenuSortCheck(0);
    UnitOrgRecord *unit = (UnitOrgRecord *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(x1_MenuWork.chrNo);

    x1_MenuListMake(0, 0);
    for (i = 0; i < count; i++) {
        EthRecord *ether = X1_OVERLAY_CALL(1, x1_dataEthGet)((short)sortRow[i]);
        int j;

        X1_OVERLAY_CALL(1, x1_dataTecGet)(ether->tecId);
        rows[i].name = x1_MenuTextGet(sortRow[i])->name;
        rows[i].amount = ether->capCost;
        if (unit->capUsed + rows[i].amount < ETHER_CAP_MAX + 1) {
            rows[i].flag = 0;
        } else {
            rows[i].flag = 1;
        }
        for (j = 0; j < ETHER_SLOT_COUNT; j++) {
            if (unit->etherId[j] == (short)sortRow[i]) {
                break;
            }
        }
        if (j != ETHER_SLOT_COUNT) {
            rows[i].status = 1;
        } else {
            rows[i].status = 0;
        }
    }
}

/* Rebuilds the E.Pts list rows: the point cost of each ether, flagged when this
 * character cannot use it. */
void x1_MenuEtherListMake02(int listIndex) {
    MenuListEntry *rows = x1_MenuListGet(listIndex);
    int *sortRow = x1_MenuSortAddrGet(listIndex);
    int count = x1_MenuSortCheck(listIndex);
    PlayerRecord *chr = (PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(x1_MenuWork.chrNo);
    int i;

    x1_MenuListMake(listIndex, 0);
    for (i = 0; i < count; i++) {
        int who;

        rows[i].amount = X1_OVERLAY_CALL(1, x1_dataEthGet)((short)sortRow[i])->pointCost;
        who = x1_MenuEtherWhoCheck((short)sortRow[i]);
        if (rows[i].amount == 0) {
            rows[i].flag = 1;
            rows[i].amount = -1;
        } else if (x1_MenuWork.chrNo != who) {
            rows[i].flag = 1;
        } else if (chr->ether_points >= rows[i].amount / 2) {
            rows[i].flag = 0;
        } else {
            rows[i].flag = 1;
        }
    }
}

/* Rebuilds the transfer list for the target character and flags the selected
 * ether. The ether's mask bit is set only while the list is sorted. */
void x1_MenuEtherListMake03(int listIndex) {
    MenuListEntry *rows = x1_MenuListGet(listIndex);
    int *sortRow = x1_MenuSortAddrGet(listIndex);
    PlayerRecord *character = (PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(x1_MenuWork.targetChrNo);
    int maskByte = (x1_MenuWork.etherId - 1) / 8;
    int count;
    int i;

    character->learnedEther[maskByte] |= 1 << ((x1_MenuWork.etherId - 1) % 8);
    x1_MenuSortSet(listIndex, ETHER_SORT_KIND, x1_MenuWork.targetChrNo);
    character->learnedEther[maskByte] &= ~(1 << ((x1_MenuWork.etherId - 1) % 8));
    x1_MenuListMake(listIndex, 0);
    count = x1_MenuSortCheck(listIndex);
    for (i = 0; i < count; i++) {
        rows[i].amount = X1_OVERLAY_CALL(1, x1_dataEthGet)((short)sortRow[i])->pointCost;
        if ((short)sortRow[i] == x1_MenuWork.etherId) {
            rows[i].flag = 1;
        } else {
            rows[i].flag = 0;
        }
    }
}

/* Sets or removes the ether in the selected Equip list row, then packs the set
 * ethers to the front of the slots. Returns 0 when the ether cannot be set. */
int x1_MenuEtherEquip(void) {
    MenuListEntry *rows = x1_MenuListGet(0);
    int *sortRow = x1_MenuSortAddrGet(0);
    UnitOrgRecord *unit = (UnitOrgRecord *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(x1_MenuWork.chrNo);
    int slot;

    if (x1_MenuWork.listSelect < 0) {
        return 0;
    }
    if (rows[x1_MenuWork.listSelect].status != 0) {
        for (slot = 0; slot < ETHER_SLOT_COUNT; slot++) {
            if (unit->etherId[slot] == (short)sortRow[x1_MenuWork.listSelect]) {
                unit->etherId[slot] = 0;
                unit->capUsed = unit->capUsed - (unsigned char)rows[x1_MenuWork.listSelect].amount;
                break;
            }
        }
    } else {
        if (rows[x1_MenuWork.listSelect].flag != 0) {
            return 0;
        }
        {
            short *slotId;
            slotId = unit->etherId;
            for (slot = 0; slot < ETHER_SLOT_COUNT; slot++, slotId++) {
                if (unit->etherId[slot] == 0) {
                    __builtin_memcpy(slotId, &sortRow[x1_MenuWork.listSelect], sizeof(unit->etherId[slot]));
                    unit->capUsed = unit->capUsed + (unsigned char)rows[x1_MenuWork.listSelect].amount;
                    break;
                }
            }
        }
    }
    for (slot = 0; slot < ETHER_SLOT_COUNT - 1; slot++) {
        if (unit->etherId[slot] == 0) {
            int nextSlot;
            for (nextSlot = slot + 1; nextSlot < ETHER_SLOT_COUNT; nextSlot++) {
                if (unit->etherId[nextSlot] != 0) {
                    unit->etherId[slot] = unit->etherId[nextSlot];
                    unit->etherId[nextSlot] = 0;
                    break;
                }
            }
            if (nextSlot == ETHER_SLOT_COUNT) {
                break;
            }
        }
    }
    return 1;
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const char x1_etherTreePath[32] = "data\\endou\\ether\\etree.bin";

/*
 * The ether menu. The first call loads etree.bin, lays out the sub-screen
 * work blocks after it and builds the party list; every later call advances
 * the MenuWork.state machine and runs the sub-screens.
 */
static void MenuEtherStep(void) {
    if (x1_MenuWork.state == 0) {
        unsigned char *heap;
        PartyAttackPosition *slot;
        int i;
        int id;

        /* The etree.bin block keeps the file's size and alignment. Each work block after it takes the size of its
         * host record, aligned for it, the original's carve sizes describe its 32-bit records. */
        x1_MenuEtherDataBuf = (unsigned char (*)[4])__builtin_align_up(x1_MainMenuWorkEnd, ETHER_ALIGN);
        x1_xglCdReadFile(x1_etherTreePath, x1_MenuEtherDataBuf, 0, 1);
        heap = (unsigned char *)x1_MenuEtherDataBuf + ETHER_DATA_SIZE;
        heap = __builtin_align_up(heap, _Alignof(EtherPasWork));
        x1_MenuEtherPas = (EtherPasWork *)heap;
        heap += sizeof(*x1_MenuEtherPas);
        x1_MenuEtherPas->state = ETHER_BLOCK_INIT;
        heap = __builtin_align_up(heap, _Alignof(EtherInfoWork));
        x1_MenuEtherInfo = (EtherInfoWork *)heap;
        heap += sizeof(*x1_MenuEtherInfo);
        x1_MenuEtherInfo->state = ETHER_BLOCK_INIT;
        heap = __builtin_align_up(heap, _Alignof(EtherPartyStatusWork));
        x1_MenuEtherStatus = (EtherPartyStatusWork *)heap;
        heap += sizeof(*x1_MenuEtherStatus);
        x1_MenuEtherStatus->header.state = ETHER_BLOCK_INIT;
        heap = __builtin_align_up(heap, _Alignof(EtherTargetStatusWork));
        x1_MenuEtherStatus2 = (EtherTargetStatusWork *)heap;
        heap += sizeof(*x1_MenuEtherStatus2);
        x1_MenuEtherStatus2->state = ETHER_BLOCK_INIT;
        heap = __builtin_align_up(heap, _Alignof(EtherMenuScreen));
        x1_MenuEtherMenu = (EtherMenuScreen *)heap;
        heap += sizeof(*x1_MenuEtherMenu);
        x1_MenuEtherMenu->state = ETHER_BLOCK_INIT;
        heap = __builtin_align_up(heap, _Alignof(EtherMenuListsWork));
        x1_MenuEtherList = (EtherMenuListsWork *)heap;
        heap += sizeof(*x1_MenuEtherList);
        x1_MenuEtherList->state = ETHER_BLOCK_INIT;
        heap = __builtin_align_up(heap, _Alignof(EtherResultWork));
        x1_MenuEtherList2 = (EtherResultWork *)heap;
        heap += sizeof(*x1_MenuEtherList2);
        x1_MenuEtherList2->state = ETHER_BLOCK_INIT;
        heap = __builtin_align_up(heap, _Alignof(EtherDetailWork));
        x1_MenuEtherEx = (EtherDetailWork *)heap;
        heap += sizeof(*x1_MenuEtherEx);
        x1_MenuEtherEx->state = ETHER_BLOCK_INIT;
        heap = __builtin_align_up(heap, _Alignof(EtherL1R1Work));
        x1_MenuEtherL1R1 = (EtherL1R1Work *)heap;
        heap += sizeof(*x1_MenuEtherL1R1);
        x1_MenuEtherL1R1->state = ETHER_BLOCK_INIT;
        /* The original also passes MenuEtherDataBuf, which EtherTreeInit does not take. */
        x1_EtherTreeInit(heap);
        x1_MenuWorkEndCheck();
        x1_MenuWork.nextState = ETHER_STATE_CHARACTER;
        x1_MenuWork.wait = ETHER_WAIT_OPEN;
        x1_MenuWork.flags = 0;
        x1_MenuWork.partyCursor = 0;
        x1_MenuWork.partyCount = 0;
        x1_MenuEtherCapSet();
        x1_MenuKeepSelectReset();
        slot = x1_PartyDataGet()->attack_slots;
        for (i = 0; i < 3; i++, slot++) {
            id = slot->party_id;
            if (id != 0) {
                x1_MenuEtherParty[x1_MenuWork.partyCount] = x1_MenuMaryIdChange(id);
                x1_MenuWork.partyCount++;
            }
        }
        for (id = 1; id < 8; id++) {
            if (x1_PartyFriendLockCheck(id, 1) != 0 && x1_PartyAttackerCheck(id) == 0) {
                x1_MenuEtherParty[x1_MenuWork.partyCount] = x1_MenuMaryIdChange(id);
                x1_MenuWork.partyCount++;
            }
        }
    }
    /* Enter a new state when nextState changed, and count the wait frames down. */
    if (x1_MenuWork.state != x1_MenuWork.nextState) {
        x1_MenuWork.state = x1_MenuWork.nextState;
        x1_MenuWork.flags |= MENU_FLAG_ENTER;
    } else {
        x1_MenuWork.flags &= ~MENU_FLAG_ENTER;
    }
    if (x1_MenuWork.wait != 0) {
        x1_MenuWork.wait--;
    }
    switch (x1_MenuWork.state) {
    /* Pick the character. */
    case ETHER_STATE_CHARACTER:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            x1_MenuWork.commandCursor = 0;
            x1_MenuWork.chrNo = x1_MenuEtherParty[x1_MenuWork.partyCursor];
        }
        if (x1_MenuWork.wait != 0) {
            break;
        }
        if (x1_PadData[0].direction_repeated & (PAD_UP | PAD_RIGHT | PAD_DOWN | PAD_LEFT)) {
            if (x1_MenuWork.partyCount == 1) {
                break;
            }
            switch (x1_PadData[0].direction_repeated) {
            case PAD_UP: x1_MenuWork.partyCursor -= 2; break;
            case PAD_DOWN: x1_MenuWork.partyCursor += 2; break;
            case PAD_LEFT: x1_MenuWork.partyCursor -= 1; break;
            case PAD_RIGHT: x1_MenuWork.partyCursor += 1; break;
            }
            if (x1_MenuWork.partyCursor < 0) {
                x1_MenuWork.partyCursor += x1_MenuWork.partyCount;
            }
            if (x1_MenuWork.partyCursor >= x1_MenuWork.partyCount) {
                x1_MenuWork.partyCursor -= x1_MenuWork.partyCount;
            }
            x1_MenuWork.chrNo = x1_MenuEtherParty[x1_MenuWork.partyCursor];
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
        } else if (x1_PadData[0].pressed & PAD_CIRCLE) {
            if (x1_MenuMainCharCheck(x1_MenuWork.chrNo) != 0) {
                x1_MenuWork.nextState = ETHER_STATE_COMMAND;
                x1_MenuWork.wait = ETHER_WAIT_COMMAND;
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                x1_MenuWork.charDenied = 0;
            } else {
                x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                x1_MenuWork.charDenied = 1;
            }
        } else if (x1_PadData[0].pressed & PAD_CROSS) {
            x1_MenuWork.nextState = ETHER_STATE_LEAVE;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;

    /* The command menu: use, equip, transfer or back. */
    case ETHER_STATE_COMMAND:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            x1_MenuWork.targetCursor = 0;
        }
        if (x1_MenuWork.wait != 0) {
            break;
        }
        if (x1_PadData[0].pressed & PAD_L1) {
            int tries;

            for (tries = 0; tries < x1_MenuWork.partyCount; tries++) {
                if (x1_MenuWork.partyCursor == 0) {
                    x1_MenuWork.partyCursor = x1_MenuWork.partyCount - 1;
                } else {
                    x1_MenuWork.partyCursor--;
                }
                x1_MenuWork.chrNo = x1_MenuEtherParty[x1_MenuWork.partyCursor];
                if (x1_MenuMainCharCheck(x1_MenuWork.chrNo) != 0) {
                    break;
                }
            }
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            x1_MenuKeepSelectReset();
        } else if (x1_PadData[0].pressed & PAD_R1) {
            int tries;

            for (tries = 0; tries < x1_MenuWork.partyCount; tries++) {
                if (x1_MenuWork.partyCursor == x1_MenuWork.partyCount - 1) {
                    x1_MenuWork.partyCursor = 0;
                } else {
                    x1_MenuWork.partyCursor++;
                }
                x1_MenuWork.chrNo = x1_MenuEtherParty[x1_MenuWork.partyCursor];
                if (x1_MenuMainCharCheck(x1_MenuWork.chrNo) != 0) {
                    break;
                }
            }
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            x1_MenuKeepSelectReset();
        }
        {
            int x1_cursor = x1_MenuWork.commandCursor;

            x1_MenuWork.commandCursor = x1_MenuSelectMove(x1_cursor, ETHER_COMMAND_COUNT, 0);
            if (x1_cursor != x1_MenuWork.commandCursor) {
                break;
            }
            if (x1_PadData[0].pressed & PAD_CIRCLE) {
                unsigned char commandState[ETHER_COMMAND_COUNT] = {ETHER_STATE_USE_LIST, ETHER_STATE_EQUIP,
                                                                   ETHER_STATE_EPTS_LIST, ETHER_STATE_CHARACTER};

                x1_MenuWork.nextState = commandState[x1_cursor];
                x1_MenuWork.targetChrNo = x1_MenuEtherParty[0];
                x1_MenuWork.wait = ETHER_WAIT_OPEN;
                if (x1_cursor == ETHER_COMMAND_CANCEL) {
                    x1_MenuKeepSelectReset();
                    x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                } else {
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                }
            }
            if (x1_PadData[0].pressed & PAD_CROSS) {
                x1_MenuWork.nextState = ETHER_STATE_CHARACTER;
                x1_MenuWork.wait = ETHER_WAIT_OPEN;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                x1_MenuKeepSelectReset();
            }
        }
        break;

    /* Use: pick the ether. */
    case ETHER_STATE_USE_LIST:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            x1_MenuSortSet(0, ETHER_SORT_KIND, x1_MenuWork.chrNo + 0x10000);
            x1_MenuEtherListMake00();
        }
        if (x1_MenuWork.wait != 0) {
            break;
        }
        x1_MenuWork.listSelect = x1_WindowSPSelect(&x1_MenuEtherList->window[0], x1_PadData[0].direction_repeated);
        x1_WindowSPKeepSelect(&x1_MenuEtherList->window[0], &x1_MenuKeepSelect[0]);
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            if (x1_MenuWork.listSelect >= 0) {
                short etherId = x1_MenuSortGet(0, x1_MenuWork.listSelect);

                x1_MenuWork.useType = x1_MenuEtherUseCheck(etherId);
                if (x1_MenuWork.useType != 0) {
                    UnitOrgRecord *unit;

                    etherId = x1_MenuSortGet(0, x1_MenuWork.listSelect);
                    unit = (UnitOrgRecord *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(x1_MenuWork.chrNo);
                    if (x1_cheat_infinite_ep() ||
                        X1_OVERLAY_CALL(1, x1_calcTakeEpGetMenu)(x1_MenuWork.chrNo, etherId) <= unit->ep) {
                        x1_MenuWork.nextState = ETHER_STATE_USE_TARGET;
                        x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    } else {
                        x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                    }
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
            }
        } else if (x1_PadData[0].pressed & PAD_CROSS) {
            if (x1_MenuCursorKeepCheck() == 0) {
                x1_MenuWork.commandCursor = 0;
            }
            x1_WindowSPKeepSelectCheck(&x1_MenuKeepSelect[0]);
            x1_MenuWork.nextState = ETHER_STATE_COMMAND;
            x1_MenuWork.wait = ETHER_WAIT_OPEN;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;

    /* Use: pick who the ether is used on. */
    case ETHER_STATE_USE_TARGET:
        if (x1_MenuWork.wait != 0) {
            break;
        }
        if (x1_MenuWork.useType == ETHER_USE_SINGLE || x1_MenuWork.useType == ETHER_USE_SELF) {
            if (x1_PadData[0].direction_repeated & PAD_UP) {
                if (x1_MenuWork.targetCursor != 0) {
                    x1_xglSoundEffectNormalID(SE_CURSOR, 0);
                    x1_MenuWork.targetCursor--;
                }
                x1_MenuWork.targetChrNo = x1_MenuEtherParty[x1_MenuWork.targetCursor];
            }
            if (x1_PadData[0].direction_repeated & PAD_DOWN) {
                if (x1_MenuWork.targetCursor != x1_MenuWork.partyCount - 1) {
                    x1_xglSoundEffectNormalID(SE_CURSOR, 0);
                    x1_MenuWork.targetCursor++;
                }
                x1_MenuWork.targetChrNo = x1_MenuEtherParty[x1_MenuWork.targetCursor];
            }
        }
        x1_MenuWork.targetChrNo = x1_MenuEtherParty[x1_MenuWork.targetCursor];
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            int user = x1_MenuWork.chrNo;
            short etherId = x1_MenuSortGet(0, x1_MenuWork.listSelect);
            UnitOrgRecord *unit;

            if (x1_MenuWork.useType == ETHER_USE_SINGLE) {
                if (x1_MenuCharHpCheck(x1_MenuWork.targetChrNo) == 0) {
                    X1_OVERLAY_CALL(1, x1_calcUseEtherMenu)(user, x1_MenuWork.targetChrNo, etherId);
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
            } else if (x1_MenuWork.useType == ETHER_USE_SELF) {
                if (x1_MenuWork.chrNo == x1_MenuWork.targetChrNo && x1_MenuCharHpCheck(x1_MenuWork.chrNo) == 0) {
                    X1_OVERLAY_CALL(1, x1_calcUseEtherMenu)(user, x1_MenuWork.targetChrNo, etherId);
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
            } else {
                PartyDataPrefix *party = x1_PartyDataGet();

                if (x1_MenuCharHpCheck(-1) == 0) {
                    if (party->attack_slots[0].party_id != 0) {
                        X1_OVERLAY_CALL(1, x1_calcUseEtherMenu)(user, party->attack_slots[0].party_id, etherId);
                    }
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
            }
            unit = (UnitOrgRecord *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(x1_MenuWork.chrNo);
            etherId = x1_MenuSortGet(0, x1_MenuWork.listSelect);
            if (!x1_cheat_infinite_ep() &&
                unit->ep < X1_OVERLAY_CALL(1, x1_dataTecGet)(X1_OVERLAY_CALL(1, x1_dataEthGet)(etherId)->tecId)->epCost) {
                x1_MenuWork.nextState = ETHER_STATE_USE_LIST;
            }
            x1_MenuEtherListMake00();
        }
        if (x1_PadData[0].pressed & PAD_CROSS) {
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            x1_MenuWork.nextState = ETHER_STATE_USE_LIST;
        }
        break;

    /* Equip: pick the ether to equip or remove. */
    case ETHER_STATE_EQUIP:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            x1_MenuSortSet(0, ETHER_SORT_KIND, x1_MenuWork.chrNo);
            x1_MenuEtherListMake01();
        }
        if (x1_MenuWork.wait == 0) {
            x1_MenuWork.listSelect = x1_WindowSPSelect(&x1_MenuEtherList->window[0], x1_PadData[0].direction_repeated);
            x1_WindowSPKeepSelect(&x1_MenuEtherList->window[0], &x1_MenuKeepSelect[ETHER_KEEP_SLOT_SIZE]);
            if ((x1_PadData[0].pressed & PAD_SQUARE) && x1_MenuWork.listSelect >= 0) {
                int x1_start = x1_MenuWork.listSelect + 1;
                int count = x1_MenuSortCheck(0);
                MenuListEntry *rows = x1_MenuListGet(0);
                int i;
                int row = 0;

                for (i = 0; i < count; i++) {
                    row = (x1_start + i) % count;
                    if (rows[row].status != 0) {
                        break;
                    }
                }
                x1_WindowSPSelectJump(&x1_MenuEtherList->window[0], row);
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
            }
            if ((x1_PadData[0].direction_repeated & PAD_CIRCLE) && x1_MenuWork.listSelect >= 0) {
                x1_MenuWork.etherId = x1_MenuSortGet(0, x1_MenuWork.listSelect);
                x1_MenuEtherEquip();
                x1_MenuEtherListMake01();
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
            }
            if (x1_PadData[0].pressed & PAD_CROSS) {
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                x1_MenuWork.nextState = ETHER_STATE_COMMAND;
                x1_MenuWork.wait = ETHER_WAIT_OPEN;
                if (x1_MenuCursorKeepCheck() == 0) {
                    x1_MenuWork.commandCursor = 0;
                }
                x1_WindowSPKeepSelectCheck(&x1_MenuKeepSelect[ETHER_KEEP_SLOT_SIZE]);
            }
        }
        x1_MenuWork.listSelect = x1_WindowSPSelect(&x1_MenuEtherList->window[0], 0);
        if (x1_MenuWork.listSelect >= 0) {
            x1_MenuWork.etherId = x1_MenuSortGet(0, x1_MenuWork.listSelect);
        }
        break;

    /* E.Pts: pick the ether to evolve or transfer. */
    case ETHER_STATE_EPTS_LIST:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            x1_MenuSortSet(0, ETHER_SORT_KIND, x1_MenuWork.chrNo);
            x1_MenuEtherListMake02(0);
            x1_MenuWork.menuCursor = 0;
            x1_MenuWork.slotCount = 0;
            x1_MenuWork.etherId = 0;
        }
        if (x1_MenuWork.wait == 0) {
            x1_MenuWork.listSelect = x1_WindowSPSelect(&x1_MenuEtherList->window[0], x1_PadData[0].direction_repeated);
            x1_WindowSPKeepSelect(&x1_MenuEtherList->window[0], &x1_MenuKeepSelect[2 * ETHER_KEEP_SLOT_SIZE]);
            if (x1_MenuWork.listSelect >= 0) {
                unsigned char *slots = x1_MenuEtherDataGet(x1_MenuSortGet(0, x1_MenuWork.listSelect));
                int i;

                x1_MenuWork.slotCount = 0;
                for (i = 0; i < 3; i++) {
                    if (slots[i] != 0) {
                        x1_MenuWork.slotCount++;
                    }
                }
                x1_MenuWork.etherId = x1_MenuSortGet(0, x1_MenuWork.listSelect);
            }
            if (x1_PadData[0].pressed & PAD_CIRCLE) {
                if (x1_MenuWork.listSelect >= 0) {
                    int owner = x1_MenuEtherWhoCheck(x1_MenuWork.etherId);

                    if (x1_MenuWork.chrNo == owner) {
                        x1_MenuWork.nextState = ETHER_STATE_EPTS_ACTION;
                        x1_MenuWork.wait = ETHER_WAIT_CHOICE;
                        x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    } else {
                        x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                    }
                }
            }
            if (x1_PadData[0].pressed & PAD_CROSS) {
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                x1_MenuWork.nextState = ETHER_STATE_COMMAND;
                x1_MenuWork.wait = ETHER_WAIT_OPEN;
                if (x1_MenuCursorKeepCheck() == 0) {
                    x1_MenuWork.commandCursor = 0;
                }
                x1_WindowSPKeepSelectCheck(&x1_MenuKeepSelect[2 * ETHER_KEEP_SLOT_SIZE]);
            }
        }
        x1_MenuWork.listSelect = x1_WindowSPSelect(&x1_MenuEtherList->window[0], 0);
        if (x1_MenuWork.listSelect >= 0) {
            x1_MenuWork.etherId = x1_MenuSortGet(0, x1_MenuWork.listSelect);
        }
        break;

    /* E.Pts: the action for the ether (evolve, transfer, back). */
    case ETHER_STATE_EPTS_ACTION:
        if (x1_MenuWork.wait != 0) {
            break;
        }
        x1_MenuWork.menuCursor = x1_MenuSelectMove(x1_MenuWork.menuCursor, ETHER_ACTION_COUNT, 0);
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            short cost = X1_OVERLAY_CALL(1, x1_dataEthGet)(x1_MenuWork.etherId)->pointCost;
            int points = ((PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(x1_MenuWork.chrNo))->ether_points;
            int owner = x1_MenuEtherWhoCheck(x1_MenuWork.etherId);

            switch (x1_MenuWork.menuCursor) {
            case ETHER_ACTION_EVOLVE:
            case ETHER_ACTION_TRANSFER:
                if (x1_MenuWork.chrNo != owner) {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                } else {
                    switch (x1_MenuWork.menuCursor) {
                    case ETHER_ACTION_EVOLVE:
                        if (points >= cost && x1_MenuWork.slotCount > 0) {
                            x1_MenuWork.nextState = ETHER_STATE_EVOLVE_SLOT;
                            x1_MenuWork.wait = ETHER_WAIT_CHOICE;
                            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                        } else {
                            x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                        }
                        break;
                    case ETHER_ACTION_TRANSFER:
                        if (points >= cost / 2 && x1_MenuEtherJoutoCheck(x1_MenuWork.etherId) != 0 &&
                            x1_MenuWork.partyCount >= 2) {
                            x1_MenuWork.nextState = ETHER_STATE_TRANSFER_TARGET;
                            x1_MenuWork.targetCursor = 0;
                            x1_MenuWork.wait = ETHER_WAIT_OPEN;
                            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                        } else {
                            x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                        }
                        break;
                    }
                }
                break;
            case ETHER_ACTION_CANCEL:
                x1_MenuWork.nextState = ETHER_STATE_EPTS_LIST;
                x1_MenuWork.wait = ETHER_WAIT_BACK;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                break;
            }
        }
        if (x1_PadData[0].pressed & PAD_CROSS) {
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            x1_MenuWork.nextState = ETHER_STATE_EPTS_LIST;
            x1_MenuWork.wait = ETHER_WAIT_BACK;
        }
        break;

    /* Evolve: pick one of the ether's slot ethers. */
    case ETHER_STATE_EVOLVE_SLOT:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            unsigned char *slots = x1_MenuEtherDataGet(x1_MenuWork.etherId);

            x1_MenuWork.slotEther = slots[0];
            x1_MenuWork.slotCursor = 0;
        }
        if (x1_MenuWork.wait != 0) {
            break;
        }
        {
            unsigned char *slots = x1_MenuEtherDataGet(x1_MenuWork.etherId);

            x1_MenuWork.slotCursor = x1_MenuSelectMove(x1_MenuWork.slotCursor, x1_MenuWork.slotCount, 0);
            x1_MenuWork.slotEther = slots[x1_MenuWork.slotCursor];
        }
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            if (X1_OVERLAY_CALL(1, x1_dataEtherLearnGet)(x1_MenuWork.chrNo, x1_MenuWork.slotEther) == 0) {
                short cost = X1_OVERLAY_CALL(1, x1_dataEthGet)(x1_MenuWork.etherId)->pointCost;

                if (((PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(x1_MenuWork.chrNo))->ether_points >= cost) {
                    x1_MenuWork.nextState = ETHER_STATE_EVOLVE_CONFIRM;
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                }
            } else {
                x1_xglSoundEffectNormalID(SE_BUZZER, 0);
            }
        }
        if (x1_PadData[0].pressed & PAD_CROSS) {
            if (x1_MenuCursorKeepCheck() == 0) {
                x1_MenuWork.menuCursor = 0;
            }
            x1_MenuWork.nextState = ETHER_STATE_EPTS_ACTION;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;

    /* Evolve: confirm the slot ether. */
    case ETHER_STATE_EVOLVE_CONFIRM:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            x1_MenuWork.confirmCursor = 0;
        }
        if (x1_MenuWork.wait != 0) {
            break;
        }
        x1_MenuWork.confirmCursor = x1_MenuSelectMove(x1_MenuWork.confirmCursor, ETHER_CONFIRM_CHOICE_COUNT, 0);
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            if (x1_MenuWork.confirmCursor == 0) {
                PlayerRecord *character;

                X1_OVERLAY_CALL(1, x1_dataEtherLearnSet)(x1_MenuWork.chrNo, x1_MenuEtherDataGet(x1_MenuWork.etherId)[x1_MenuWork.slotCursor], 0);
                character = (PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(x1_MenuWork.chrNo);
                character->ether_points -= X1_OVERLAY_CALL(1, x1_dataEthGet)(x1_MenuWork.etherId)->pointCost;
                x1_MenuSortSet(0, ETHER_SORT_KIND, x1_MenuWork.chrNo);
                x1_MenuEtherListMake02(0);
                x1_WindowSPItemChange(&x1_MenuEtherList->window[0]);
                x1_MenuEtherList->window[0].mode = 4;
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                x1_MenuWork.nextState = ETHER_STATE_EVOLVE_DONE;
            } else {
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                x1_MenuWork.nextState = ETHER_STATE_EVOLVE_SLOT;
            }
        }
        if (x1_PadData[0].pressed & PAD_CROSS) {
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            x1_MenuWork.nextState = ETHER_STATE_EVOLVE_SLOT;
        }
        break;

    case ETHER_STATE_EVOLVE_DONE:
        if (x1_MenuWork.wait == 0 && (x1_PadData[0].pressed & PAD_CIRCLE)) {
            x1_MenuWork.nextState = ETHER_STATE_EPTS_LIST;
        }
        break;

    /* Give to a party member: pick who. */
    case ETHER_STATE_TRANSFER_TARGET:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            unsigned char *target = x1_MenuWork.targetList;
            int i;

            x1_MenuWork.targetCount = 0;
            for (i = 0; i < x1_MenuWork.partyCount; i++) {
                if (x1_MenuEtherParty[i] != x1_MenuWork.chrNo && x1_MenuMainCharCheck(x1_MenuEtherParty[i]) != 0) {
                    *target++ = i;
                    x1_MenuWork.targetCount++;
                }
            }
        }
        if (x1_MenuWork.wait != 0) {
            break;
        }
        if ((x1_PadData[0].direction_repeated & PAD_UP) && x1_MenuWork.targetCursor != 0) {
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            x1_MenuWork.targetCursor--;
        }
        if ((x1_PadData[0].direction_repeated & PAD_DOWN) && x1_MenuWork.targetCursor != x1_MenuWork.targetCount - 1) {
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            x1_MenuWork.targetCursor++;
        }
        x1_MenuWork.targetChrNo = x1_MenuEtherParty[x1_MenuWork.targetList[x1_MenuWork.targetCursor]];
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            if (X1_OVERLAY_CALL(1, x1_dataEtherLearnGet)(x1_MenuWork.targetChrNo, x1_MenuWork.etherId) == 0) {
                x1_MenuWork.nextState = ETHER_STATE_TRANSFER_CONFIRM;
                x1_MenuWork.wait = ETHER_WAIT_CHOICE;
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
            } else {
                x1_xglSoundEffectNormalID(SE_BUZZER, 0);
            }
        }
        if (x1_PadData[0].pressed & PAD_CROSS) {
            if (x1_MenuCursorKeepCheck() == 0) {
                x1_MenuWork.menuCursor = 0;
            }
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            x1_MenuWork.nextState = ETHER_STATE_EPTS_ACTION;
        }
        break;

    /* Give to a party member: confirm. */
    case ETHER_STATE_TRANSFER_CONFIRM:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            x1_MenuEtherListMake03(1);
            x1_MenuWork.confirmCursor = 0;
        }
        if (x1_MenuWork.wait != 0) {
            break;
        }
        x1_MenuWork.confirmCursor = x1_MenuSelectMove(x1_MenuWork.confirmCursor, ETHER_CONFIRM_CHOICE_COUNT, 0);
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            if (x1_MenuWork.confirmCursor == 0) {
                PlayerRecord *character;
                MenuListEntry *rows;
                int count;
                int i;

                X1_OVERLAY_CALL(1, x1_dataEtherLearnSet)(x1_MenuWork.targetChrNo, x1_MenuWork.etherId, 0);
                character = (PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(x1_MenuWork.chrNo);
                character->ether_points -= X1_OVERLAY_CALL(1, x1_dataEthGet)(x1_MenuWork.etherId)->pointCost / 2;
                rows = x1_MenuListGet(1);
                count = x1_MenuSortCheck(1);
                for (i = 0; i < count; i++) {
                    rows[i].flag = 0;
                }
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                x1_MenuWork.nextState = ETHER_STATE_TRANSFER_DONE;
            } else {
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                x1_MenuWork.nextState = ETHER_STATE_TRANSFER_TARGET;
            }
        }
        if (x1_PadData[0].pressed & PAD_CROSS) {
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            x1_MenuWork.nextState = ETHER_STATE_TRANSFER_TARGET;
        }
        break;

    case ETHER_STATE_TRANSFER_DONE:
        if (x1_MenuWork.wait == 0 && (x1_PadData[0].pressed & PAD_CIRCLE)) {
            x1_MenuWork.nextState = ETHER_STATE_EPTS_LIST;
            x1_MenuWork.wait = ETHER_WAIT_OPEN;
        }
        break;

    /* Leave the menu. */
    case ETHER_STATE_LEAVE:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            x1_MenuWork.wait = ETHER_WAIT_LEAVE;
        }
        if (x1_MenuWork.wait == 0) {
            x1_MenuWork.nextState = ETHER_STATE_EXIT;
        }
        break;

    case ETHER_STATE_EXIT: x1_ChangeTopLevel(0); break;
    }
}

/*
 * 1 while the ether menu can run as a draw run (main/step_loop.h): in every state once its
 * sub-screens, the tree and the list windows are set up. The sub-screens, the ether tree and the list
 * windows change no state in a draw run, and the state machine does not run in one.
 */
int x1_MenuEtherDrawable(void) {
    if (x1_MenuWork.state == 0 || x1_MenuWork.state == ETHER_STATE_EXIT) {
        return 0;
    }
    if (x1_MenuEtherPas == 0 || x1_MenuEtherInfo == 0 || x1_MenuEtherStatus == 0 || x1_MenuEtherStatus2 == 0 ||
        x1_MenuEtherMenu == 0 || x1_MenuEtherList == 0 || x1_MenuEtherList2 == 0 || x1_MenuEtherEx == 0 ||
        x1_MenuEtherL1R1 == 0) {
        return 0;
    }
    if (x1_MenuEtherPas->state != ETHER_BLOCK_RUN || x1_MenuEtherInfo->state != ETHER_BLOCK_RUN ||
        x1_MenuEtherStatus->header.state != ETHER_BLOCK_RUN || x1_MenuEtherStatus2->state != ETHER_BLOCK_RUN ||
        x1_MenuEtherMenu->state != ETHER_BLOCK_RUN || x1_MenuEtherList->state != ETHER_BLOCK_RUN ||
        x1_MenuEtherList2->state != ETHER_BLOCK_RUN || x1_MenuEtherEx->state != ETHER_BLOCK_RUN ||
        x1_MenuEtherL1R1->state != ETHER_BLOCK_RUN) {
        return 0;
    }
    return 1;
}

void x1_MenuEther(void) {
    /* A draw run (main/step_loop.h) draws what the last pass left and steps nothing. */
    if (!x1_StepDrawRun) {
        MenuEtherStep();
    }
    /* Run the sub-screens for this frame. */
    x1_EtherTreeMain();
    /* The title panel hugs the left edge of the screen, which cuts its end: it stays at the edge. */
    x1_frame_anchor_set(ZR_ANCHOR_LEFT);
    x1_MenuEtherPasMain();
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
    x1_MenuEtherInfoMain();
    x1_MenuEtherStatusMain();
    x1_MenuEtherStatusMain2();
    x1_MenuEtherMenuMain();
    x1_MenuEtherListMain();
    x1_MenuEtherListMain2();
    x1_MenuEtherExMain();
    x1_MenuEtherL1R1Main();
    /* Text: {reset}ether */
    x1_xglFontDebugPrintf(0, 0x40, "\vether");
    /* Text: {reset}ms %2d */
    x1_xglFontDebugPrintf(0, 0x50, "\vms %2d", x1_MenuWork.commandCursor);
    /* Text: {reset}ms2%2d */
    x1_xglFontDebugPrintf(0, 0x58, "\vms2%2d", x1_MenuWork.menuCursor);
    /* Text: {reset}cs %2d/%2d */
    x1_xglFontDebugPrintf(0, 0x60, "\vcs %2d/%2d", x1_MenuWork.partyCursor, x1_MenuWork.partyCount);
    /* Text: {reset}cs2%2d */
    x1_xglFontDebugPrintf(0, 0x68, "\vcs2%2d", x1_MenuWork.targetCursor);
    /* Text: {reset}lst%2d */
    x1_xglFontDebugPrintf(0, 0x70, "\vlst%2d", x1_MenuWork.listSelect);
    /* Text: {reset}yn %2d */
    x1_xglFontDebugPrintf(0, 0x78, "\vyn %2d", x1_MenuWork.confirmCursor);
    /* Text: {reset}um %2d */
    x1_xglFontDebugPrintf(0, 0x80, "\vum %2d", x1_MenuWork.slotCursor);
    /* Text: {reset}umm%2d */
    x1_xglFontDebugPrintf(0, 0x88, "\vumm%2d", x1_MenuWork.slotCount);
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
unsigned char (*x1_MenuEtherDataBuf)[4] = 0;

EtherPasWork *x1_MenuEtherPas = 0;

EtherInfoWork *x1_MenuEtherInfo = 0;

EtherMenuScreen *x1_MenuEtherMenu = 0;

EtherDetailWork *x1_MenuEtherEx = 0;

EtherL1R1Work *x1_MenuEtherL1R1 = 0;

EtherPartyStatusWork *x1_MenuEtherStatus = 0;

EtherTargetStatusWork *x1_MenuEtherStatus2 = 0;

EtherMenuListsWork *x1_MenuEtherList = 0;

EtherResultWork *x1_MenuEtherList2 = 0;

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(msg_0_0036DC00[0], X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_ETHER),
    X1_TEXT_POINTER_CELL(msg_0_0036DC00[1], X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_USE),
    X1_TEXT_POINTER_CELL(msg_0_0036DC00[2], X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_SET),
    X1_TEXT_POINTER_CELL(msg_0_0036DC00[3], X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_USE_E_PTS),
    X1_TEXT_POINTER_CELL(msg_0_0036DC00[4], X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_EVOLVE),
    X1_TEXT_POINTER_CELL(msg_0_0036DC00[5], X1_TEXT_MAIN_MENU_ETHER_MSG_0_0036_DC00_TRANSFER),
    X1_TEXT_POINTER_CELL(msg00_1_0036DC18[0], X1_TEXT_MAIN_ETHER_USE_MENU_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_0036DC18[1], X1_TEXT_MAIN_ETHER_EVOLVE_MENU_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036DC20[1], X1_TEXT_MAIN_ETHER_CONFIRM_TEXT),
    X1_TEXT_POINTER_CELL(msg01_4_0036DC30[0], X1_TEXT_MAIN_ETHER_SET_SEARCH_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherChooseCharacterText, X1_TEXT_MAIN_ETHER_CHOOSE_CHARACTER_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherCommandHelp.text[0], X1_TEXT_MAIN_ETHER_UTILIZE_LEAD_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherCommandHelp.text[1], X1_TEXT_MAIN_ETHER_SET_HELP_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherCommandHelp.text[2], X1_TEXT_MAIN_ETHER_USE_POINTS_HELP_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherActionHelp.text[0], X1_TEXT_MAIN_ETHER_OBTAIN_HELP_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherActionHelp.text[1], X1_TEXT_MAIN_ETHER_TRANSFER_HELP_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherAcquireHelp.text[0], X1_TEXT_MAIN_ETHER_ACQUIRE_LEAD_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherAcquireHelp.text[1], X1_TEXT_MAIN_ETHER_ACQUIRED_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherAcquireHelp.text[2], X1_TEXT_MAIN_ETHER_NOT_ENOUGH_POINTS_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherAcquireHelp.text[3], X1_TEXT_MAIN_ETHER_MAX_LEVEL_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherAcquireHelp.text[4], X1_TEXT_MAIN_ETHER_ALREADY_ACQUIRED_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherAcquireHelp.text[5], X1_TEXT_MAIN_ETHER_NOT_ENOUGH_POINTS_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherAcquireHelp.text[6], X1_TEXT_MAIN_ETHER_TRANSFERRED_LOCKED_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherAcquireHelp.text[7], X1_TEXT_MAIN_ETHER_BATTLE_ONLY_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherAcquireHelp.text[8], X1_TEXT_MAIN_ETHER_NO_TRANSFER_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherTransferHelp.text[0], X1_TEXT_MAIN_ETHER_TRANSFER_LEAD_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherTransferHelp.text[1], X1_TEXT_MAIN_ETHER_TRANSFER_LEAD_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherTransferHelp.text[4], X1_TEXT_MAIN_ETHER_CANNOT_TRANSFER_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherTransferHelp.text[5], X1_TEXT_MAIN_ETHER_CHAR_ALREADY_ACQUIRED_TEXT),
    X1_TEXT_POINTER_CELL(x1_etherTransferHelp.text[6], X1_TEXT_MAIN_ETHER_SELECT_RECIPIENT_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherCancelText, X1_TEXT_MAIN_ETHER_CANCEL_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherPeriodText, X1_TEXT_MAIN_ETHER_PERIOD_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherToText, X1_TEXT_MAIN_ETHER_TO_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherPeriodNewlineText, X1_TEXT_MAIN_ETHER_PERIOD_NEWLINE_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherPeriodEndText, X1_TEXT_MAIN_ETHER_PERIOD_END_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherOfText, X1_TEXT_MAIN_ETHER_OF_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherQuestionText, X1_TEXT_MAIN_ETHER_QUESTION_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherYesNoText, X1_TEXT_MAIN_ETHER_YES_NO_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherMenuTitleText, X1_TEXT_MAIN_ETHER_MENU_TITLE_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherSelectTitleText, X1_TEXT_MAIN_ETHER_SELECT_TITLE_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherWtText, X1_TEXT_MAIN_ETHER_WT_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherPointsText, X1_TEXT_MAIN_ETHER_POINTS_TEXT),
    X1_TEXT_ARRAY_CELL(x1_etherResultTitleText, X1_TEXT_MAIN_ETHER_RESULT_TITLE_TEXT),
};
X1_TEXT_CELLS(x1_text_cells)
