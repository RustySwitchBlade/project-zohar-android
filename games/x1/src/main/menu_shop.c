#include "main/step_loop.h"
#include "common.h"
#include "shared.h"
#include "main/data.h"
#include "main/e_battle_win_open.h"
#include "main/e_message.h"
#include "main/e_number_main.h"
#include "main/end_print.h"
#include "main/file.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/game_snap_shot.h"
#include "main/look_at_player.h"
#include "main/menu_1.h"
#include "main/menu_model.h"
#include "main/menu_pages_draw.h"
#include "main/menu_shop.h"
#include "main/menu_top_command_check.h"
#include "main/nml_model_set.h"
#include "main/open_close_main.h"
#include "main/party.h"
#include "main/res_get_path.h"
#include "main/sdv.h"
#include "main/window_tex_load.h"
#include "main/xgl_2.h"
#include "main/xgl_camera.h"
#include "main/xgl_cd.h"
#include "main/xgl_dma.h"
#include "main/xgl_font.h"
#include "main/xgl_render.h"
#include "main/xgl_sound.h"
#include "main/xgl_studio.h"
#include "main/xgl_task.h"
#include "ov01/calc.h"
#include "ov01/data_eth_name_get.h"
#include "ov01/data_unit_org_get.h"
#include "menu_shop.h"
#include "x1_frame.h"
#include "x1_text.h"

/* Shop state machine (MenuShopWorkData.state / nextState). */
enum {
    SHOP_STATE_MODE_SELECT = 0x20,  /* Buy / Sell / Tune A.G.W.S. / Quit */
    SHOP_STATE_BUY_LIST = 0x30,     /* item list, buy mode */
    SHOP_STATE_SELL_LIST = 0x90,    /* item list, sell mode */
    SHOP_STATE_QUANTITY = 0xA0,     /* choose how many */
    SHOP_STATE_CONFIRM = 0xA2,      /* "Buy it?" / "Sell it?" */
    SHOP_STATE_RESULT = 0xA4,       /* "purchased." / "sold." */
    SHOP_STATE_AGWS_MENU = 0xC0,    /* Buy Frame / Buy Generator / Restore FHP / Quit */
    SHOP_STATE_RESTORE_UNIT = 0xC2, /* pick the A.G.W.S. to restore */
    SHOP_STATE_RESTORE_CONFIRM = 0xC4,
    SHOP_STATE_RESTORE_DONE = 0xC6,
    SHOP_STATE_AGWS_BUY_LIST = 0xD0, /* frame / generator price list */
    SHOP_STATE_AGWS_BUY_UNIT = 0xD2, /* pick the A.G.W.S. to fit it to */
    SHOP_STATE_AGWS_BUY_CONFIRM = 0xD4,
    SHOP_STATE_AGWS_BUY_DONE = 0xD6,
    SHOP_STATE_EXIT = 0xF0,
    SHOP_STATE_END = 0xFF
};

/* High nibble of the A.G.W.S. tuning states. */
#define SHOP_STATE_GROUP_AGWS_MENU 0xC
#define SHOP_STATE_GROUP_AGWS_BUY 0xD

/* MenuShopWorkData.stateFlags */
#define SHOP_FLAG_STATE_ENTERED 0x01

/* MenuShopWorkData.mode: the command chosen in SHOP_STATE_MODE_SELECT. */
enum { SHOP_MODE_BUY = 0, SHOP_MODE_SELL = 1, SHOP_MODE_TUNE_AGWS = 2, SHOP_MODE_QUIT = 3 };

/* MenuShopWorkData.category: list category (also the bit index in categoryMask). */
enum {
    SHOP_CAT_ITEM = 0,
    SHOP_CAT_CHAR_WEAPON = 1,
    SHOP_CAT_CHAR_ACCESSORY = 2,
    SHOP_CAT_CHAR_AMMO = 3,
    SHOP_CAT_AGWS_WEAPON = 4,
    SHOP_CAT_AGWS_ACCESSORY = 5,
    SHOP_CAT_AGWS_AMMO = 6,
    SHOP_CAT_AGWS = 7,
    SHOP_CAT_CARD = 8,
    SHOP_CAT_COUNT = 9
};

/* High word of an item key (key >> 16): what kind of record the key names. */
enum {
    ITEM_KIND_ITEM = 1,
    ITEM_KIND_EVENT = 2,
    ITEM_KIND_WEAPON = 3,
    ITEM_KIND_BULLET = 4,
    ITEM_KIND_ACCESSORY = 5,
    ITEM_KIND_AGWS = 7,
    ITEM_KIND_FRAME = 11,
    ITEM_KIND_ENGINE = 12
};
#define ITEM_KEY_FRAME 0xB0000
#define ITEM_KEY_ENGINE 0xC0000

/* MenuSortSet category masks and filters (the sell lists). */
#define SHOP_SORT_ITEM 1
#define SHOP_SORT_EVENT 2
#define SHOP_SORT_WEAPON 4
#define SHOP_SORT_BULLET 8
#define SHOP_SORT_ACCESSORY 16
#define SHOP_SORT_FILTER_CHARACTER (-1)
#define SHOP_SORT_FILTER_AGWS (-2)

/* WindowDX.state: set to OPEN_REQUEST, WindowDXMain runs the open animation, then OPEN. */
#define WINDOW_STATE_OPEN_REQUEST 1
#define WINDOW_STATE_OPEN 3

/* MenuShopModelDisp: MenuModelUnit.extFuncFlag. */
enum { SHOP_MODEL_OPEN = 0, SHOP_MODEL_SHOWN = 10, SHOP_MODEL_SWAP = 0x1E, SHOP_MODEL_FADE_OUT = 0x1F };

/* Draw-order keys of the shop's UI tasks. */
#define SHOP_DEPTH_TOP 0x00FFFFF0
#define SHOP_DEPTH_LIST 0x000FFFF0
#define SHOP_DEPTH_SELECT 0x00FFFFF4
#define SHOP_DEPTH_PARAMETER 0x00FFFF00

/* MoveSlide rate of every sliding panel. */
#define SHOP_SLIDE_RATE 3.0f

/* Help caption bar (MenuShopPas). */
#define SHOP_PAS_LABEL_COUNT 16
#define SHOP_PAS_WINDOW_WIDTH 272
#define SHOP_PAS_WINDOW_HIDDEN_X (-272)
#define SHOP_PAS_WINDOW_SHOWN_X (-16)
#define SHOP_PAS_LABEL_HIDDEN_X 288
#define SHOP_PAS_LABEL_SHOWN_X 16
/* Caption index: 0 "Store", 3..11 the categories, then the A.G.W.S. commands. */
#define SHOP_PAS_LABEL_STORE 0
#define SHOP_PAS_LABEL_CATEGORY_FIRST 3
#define SHOP_PAS_LABEL_AGWS_TUNING 12
#define SHOP_PAS_LABEL_FHP_RESTORATION 13
#define SHOP_PAS_LABEL_BUY_FRAME 14
#define SHOP_PAS_LABEL_BUY_GENERATOR 15

/* Bit of MenuShopWorkData.categoryMask: category n is available. */
enum {
    SHOP_CAT_MASK_ITEM = 1 << SHOP_CAT_ITEM,
    SHOP_CAT_MASK_CHAR_WEAPON = 1 << SHOP_CAT_CHAR_WEAPON,
    SHOP_CAT_MASK_CHAR_ACCESSORY = 1 << SHOP_CAT_CHAR_ACCESSORY,
    SHOP_CAT_MASK_CHAR_AMMO = 1 << SHOP_CAT_CHAR_AMMO,
    SHOP_CAT_MASK_AGWS_WEAPON = 1 << SHOP_CAT_AGWS_WEAPON,
    SHOP_CAT_MASK_AGWS_ACCESSORY = 1 << SHOP_CAT_AGWS_ACCESSORY,
    SHOP_CAT_MASK_AGWS_AMMO = 1 << SHOP_CAT_AGWS_AMMO,
    SHOP_CAT_MASK_AGWS = 1 << SHOP_CAT_AGWS,
    SHOP_CAT_MASK_CARD = 1 << SHOP_CAT_CARD
};

/* Item key of an event (key) item, and the three card items sold in the Cards category. */
#define ITEM_KEY_EVENT 0x20000
#define SHOP_CARD_EVENT_1 0x35
#define SHOP_CARD_EVENT_2 0x36
#define SHOP_CARD_EVENT_3 0x37
/* MenuScenarioNo from which the first two cards, then the third, are for sale. */
#define SHOP_CARD_SCENARIO_FIRST 0x73
#define SHOP_CARD_SCENARIO_THIRD 0x12D

/* MenuShopSortSet types above the category range, and their menuShopRecordSortTable rows. */
#define SHOP_SORT_TYPE_FRAME 0x12
#define SHOP_SORT_TYPE_ENGINE 0x13
#define SHOP_TABLE_FRAME 9
#define SHOP_TABLE_ENGINE 10

/* MenuKeepSelect holds one entry per list; each entry is this many bytes. */
#define MENU_KEEP_ENTRY_SIZE 5

/* Item list window (MenuShopList, MenuShopListChange00/01). */
#define SHOP_LIST_WIDTH 272
#define SHOP_LIST_ROW_HEIGHT 24
#define SHOP_LIST_Y 0x50
#define SHOP_LIST_SHOWN_X 0x10
#define SHOP_LIST_ENTER_X (-0x120)
#define SHOP_LIST_HIDDEN_X (-0x110)
/* MenuShopList.state */
enum {
    SHOP_LIST_CLOSED = 0,
    SHOP_LIST_IDLE = 1,
    SHOP_LIST_ITEMS_OPEN = 10,
    SHOP_LIST_ITEMS_SHOWN = 11,
    SHOP_LIST_CLOSING = 12,
    SHOP_LIST_AGWS_OPEN = 30, /* frame / generator price list */
    SHOP_LIST_AGWS_SHOWN = 31
};

/* Right-hand panels: x of the off-screen (hidden) slot, x when shown beside the list, width. */
#define SHOP_PANEL_HIDDEN_X 528
#define SHOP_PANEL_SHOWN_X 0x130
#define SHOP_PANEL_WIDTH 0x100

/* Sprite tint of a usable (lit) and an unusable (dim) party portrait. */
#define SHOP_SPRITE_LIT 0x80
#define SHOP_SPRITE_DIM 0x40

/* Price of restoring an A.G.W.S.'s FHP. */
#define SHOP_RESTORE_COST 100

/* Most copies of one item the player can hold. */
#define SHOP_STOCK_MAX 99

/* Flags of the item / weapon / bullet / accessory records. */
#define SHOP_ITEM_FLAG_NO_SALE 0x1000
#define SHOP_WEAPON_FLAG_BULLET 0x100

/* MenuShopPay (MenuShopSeisan02): which price is shown. */
enum { SHOP_PAY_KIND_RESTORE = 1, SHOP_PAY_KIND_BUY = 2 };
/* MenuShopSeisan02Work.state */
enum {
    SHOP_PAY_CLOSED = 0,
    SHOP_PAY_IDLE = 1,
    SHOP_PAY_RESTORE_OPEN = 10,
    SHOP_PAY_RESTORE_SHOWN = 11,
    SHOP_PAY_RESTORE_CLOSING = 12,
    SHOP_PAY_BUY_OPEN = 20,
    SHOP_PAY_BUY_SHOWN = 21,
    SHOP_PAY_BUY_CLOSING = 22
};

/* A.G.W.S. target panel (MenuShopEx02) state. */
enum {
    SHOP_UNITS_CLOSED = 0,
    SHOP_UNITS_IDLE = 1,
    SHOP_UNITS_RESTORE_OPEN = 10,
    SHOP_UNITS_RESTORE_SHOWN = 11,
    SHOP_UNITS_CLOSING = 12,
    SHOP_UNITS_BUY_OPEN = 20,
    SHOP_UNITS_BUY_SHOWN = 21
};

/* Category icon strip (MenuShopIcon): two frame sprites, then one icon per category. */
#define SHOP_ICON_CATEGORY_FIRST 2
#define SHOP_ICON_COUNT (SHOP_ICON_CATEGORY_FIRST + SHOP_CAT_COUNT)
#define SHOP_ICON_SPACING 21
#define SHOP_ICON_SLIDE_MAX 16
#define SHOP_ICON_LIFT_MAX 6

/* Category underline (MenuShopLine). */
#define SHOP_LINE_END_X 512
#define SHOP_LINE_ALPHA_MAX 120
#define SHOP_LINE_ALPHA_STEP 8

/* MenuShopParaSet modes: which stat comparison to build. */
enum {
    SHOP_PARA_FRAME = 0,      /* stats of the frame being bought */
    SHOP_PARA_ENGINE = 1,     /* stats of the generator being bought */
    SHOP_PARA_RESTORE = 2,    /* current FHP of the unit to restore */
    SHOP_PARA_FRAME_FIT = 3,  /* unit stats before / after fitting the frame */
    SHOP_PARA_ENGINE_FIT = 4, /* unit stats before / after fitting the generator */
    SHOP_PARA_CHAR_WEAPON = 10,
    SHOP_PARA_CHAR_ACCESSORY = 11,
    SHOP_PARA_CHAR_AMMO = 12,
    SHOP_PARA_AGWS_WEAPON = 13,
    SHOP_PARA_AGWS_ACCESSORY = 14,
    SHOP_PARA_AGWS_AMMO = 15,
    SHOP_PARA_AGWS = 16
};
/* Rows of the stat panel: character gear shows 7, A.G.W.S. gear 6. */
#define SHOP_PARA_CHAR_COUNT 7
#define SHOP_PARA_AGWS_COUNT 6

/* Command menus and the confirmation popup (MenuShopSelect). */
#define SHOP_MENU_MAIN 0
#define SHOP_MENU_AGWS 1
#define SHOP_MENU_COMMAND_COUNT 4
/* MenuShopSelectWork.popupFlags */
#define SHOP_POPUP_SLIDES_LEFT 1

/* Description bar at the bottom (MenuShopInfo). */
#define SHOP_INFO_MESSAGE_SIZE 128
#define SHOP_INFO_HEIGHT 54
#define SHOP_INFO_SHOWN_Y 386
#define SHOP_INFO_HIDDEN_Y 480

/* A.G.W.S. model ids from here up are the Hyams AG series; lower ids are the Vector VX series. */
#define SHOP_AGWS_HYAMS_FIRST_ID 23

/* A.G.W.S. unit ids run from the first up to (not including) the end id. */
#define SHOP_AGWS_UNIT_FIRST 0x11
#define SHOP_AGWS_UNIT_END 0x21

/* MenuShopWorkData.waitFrames: input lockout after entering a state, after a choice, etc. */
#define SHOP_WAIT_SHORT 2
#define SHOP_WAIT_ENTER 8
#define SHOP_WAIT_TRANSITION 0xC
#define SHOP_WAIT_EXIT 0x10

/* Items bought at once move 1 per press, a whole page of this many per left/right press. */
#define SHOP_QUANTITY_PAGE_STEP 10

/* Commands of the A.G.W.S. menu (SHOP_STATE_AGWS_MENU), in sortOption order. */
#define SHOP_AGWS_CMD_FRAME 0
#define SHOP_AGWS_CMD_GENERATOR 1
#define SHOP_AGWS_CMD_RESTORE 2
#define SHOP_AGWS_CMD_QUIT 3
#define SHOP_AGWS_CMD_COUNT 4

/* MenuKeepSelect offsets of the frame and generator price lists. */
#define SHOP_KEEP_FRAME_LIST (SHOP_SORT_TYPE_FRAME * MENU_KEEP_ENTRY_SIZE)
#define SHOP_KEEP_ENGINE_LIST (SHOP_SORT_TYPE_ENGINE * MENU_KEEP_ENTRY_SIZE)

/* ShopData.records[] row holding the A.G.W.S. frames on sale. */
#define SHOP_RECORD_FRAME 7

/* MenuShopMain(shopType): the shop that only buys from the player. */
#define SHOP_TYPE_SELL_ONLY 20

/* MenuShopMain: the buffer of shopdata.bin, the task count and the model memory. */
#define SHOP_DATA_BUFFER_SIZE 8192
#define SHOP_TASK_COUNT 16
#define SHOP_MODEL_MEMORY_SIZE 0x180000

/* Each list selection updates the item and its signed model key together. */
#define MENU_SHOP_PREVIEW_ITEM(listIndex)                                                                              \
    {                                                                                                                  \
        MenuShopWork->itemId = x1_MenuSortGet(0, (listIndex));                                                         \
        MenuShopWork->modelId = (s16)MenuShopWork->itemId;                                                             \
    }

/* The kind of record an item key names: its high halfword. */
#define SHOP_ITEM_KIND(key) ((short)((unsigned int)(key) >> 16))

/* One column of goods on sale: up to 20 ids, ending at the first 0, so a
 * zero first id means the column is empty. */
typedef struct ShopDataCategory {
    unsigned short ids[20];
} ShopDataCategory;

/* The A.G.W.S. units on sale, by unit id, 0 for an empty slot. */
typedef struct ShopDataTail {
    unsigned short agwsSlots[4];
} ShopDataTail;

/* One 0x170-byte record of shopdata.bin, read from the disc file in place: nine 20-id
 * columns (items, weapons, accessories, ammo, A.G.W.S. weapons, accessories and ammo,
 * frames and generators) and the four A.G.W.S. unit ids. */
typedef struct MenuShopData {
    ShopDataCategory records[9];
    ShopDataTail tail;
} MenuShopData;

_Static_assert(sizeof(MenuShopData) == 0x170, "a shop record of shopdata.bin is 0x170 bytes");

/* The battle data getters (ov01). The shop reads their records through its own views
 * (include/main/sdv.h, include/ov01/data_unit_org_get.h, include/ov01/calc.h). */
struct ItmRecord *x1_dataItmGet(int entry);
struct AttRecord *x1_dataAttGet(int entry);
struct AccRecord *x1_dataAccGet(int entry);
struct FrmRecord *x1_dataFrmGet(int entry);
struct EngRecord *x1_dataEngGet(int entry);
WpnRecord *x1_dataWpnGet(int weapon);
/* A unit's origin record: the first CALC_UNIT_RECORD_SIZE bytes of a CalcUnitParam. */
void *x1_dataUnitOrgGet(int unitOrgId);
/* A recalculated copy of the origin record of `unitId`, with the weapon attack and the two
 * defence terms in attack[0], defense[0] and defense[1]. */
struct CalcCharParaData *x1_calcTotalParaMenu(int charaId, int *attack, int *defense);

/* Help caption bar (MenuShopPas). */
typedef struct MenuShopHelpWork {
    unsigned char unmodeled_00[4];
    short x;
    short y;
    int depth;
    WindowDX window;
    EMessageParam messages[SHOP_PAS_LABEL_COUNT];
    WindowDXRect bounds; /* the scissor box of the captions */
} MenuShopHelpWork;

/* Description bar (MenuShopInfo). */
typedef struct MenuShopInfoWork {
    unsigned char unmodeled_00[2];
    unsigned char flag;
    unsigned char unmodeled_03;
    int unmodeled_04;
    int depth;
    WindowDX window;
    MenuTopInfoPanel panel; /* the description bar MenuInfoWindow draws */
    char message[SHOP_INFO_MESSAGE_SIZE];
} MenuShopInfoWork;

/* Item list window (MenuShopList). */
typedef struct MenuShopListDisplay {
    unsigned char state;
    unsigned char active;
    unsigned char initialFlags[2];
    unsigned int category;
    int depth;
    WindowSPCursor window;
} MenuShopListDisplay;

/* A command menu: the window, the panel MenuSelectWindow draws and its command list. */
typedef struct MenuShopCommandPane {
    WindowDX window;
    MenuTopMenuPanel panel;
    MenuTopCommandEntry commands[8];
} MenuShopCommandPane;

/* The yes / no popup. */
typedef struct MenuShopChoicePane {
    WindowDX window;
    MenuTopMenuPanel panel;
} MenuShopChoicePane;

/* Command menus and the confirmation popup (MenuShopSelect). */
typedef struct MenuShopSelectWork {
    unsigned char unmodeled_00[3];
    unsigned char popupFlags;
    int depth;
    MenuShopCommandPane menus[2];
    MenuShopChoicePane choices[1];
} MenuShopSelectWork;

/* A ribbon with a label and a number (the stock, money and equipped headers). */
typedef struct MenuShopExHeader {
    ERibbonMainData ribbon;
    ETagFontMainData label;
    ENumberMainData number;
} MenuShopExHeader;

/* A ribbon with the portraits of the party or of the A.G.W.S. */
typedef struct MenuShopExParty {
    ERibbonMainData ribbon;
    ETagFontMainData label;
    ESprite sprites[7];
} MenuShopExParty;

/* Party and equipment panels beside the item list (MenuShopEx). */
typedef struct MenuShopExDisplay {
    unsigned char state;
    unsigned char active;
    unsigned char flags;
    unsigned char slideFlags;
    int depth;
    MenuShopExHeader headers[2];
    MenuShopExParty parties[2];
    MenuShopExHeader equipment;
} MenuShopExDisplay;

/* Bullet panel of the A.G.W.S. weapons (MenuShopEx2). */
typedef struct MenuShopEx2Work {
    unsigned char unmodeled_00[4];
    int depth;
    WindowDX window;
    EMessageParam message;
} MenuShopEx2Work;

/* A.G.W.S. target panel of the restore and buy steps (MenuShopEx02). */
typedef struct MenuShopUnitPanel {
    unsigned char state;
    unsigned char active;
    unsigned char selectionFlags;
    unsigned char flags;
    int depth;
    ERibbonMainData ribbon;
    ETagFontMainData label;
    ESprite portraits[7];
    ECursolMainData cursor;
} MenuShopUnitPanel;

/*
 * Quantity and money panel of a purchase or sale (MenuShopSeisan). Each divider is a
 * line strip for END_PRINT_CMD_LINE: two points and a third whose zero depth ends the
 * strip.
 */
typedef struct MenuShopSalePanel {
    unsigned char state;
    unsigned char active;
    unsigned char flags;
    unsigned char selectionFlags;
    int depth;
    WindowDX window;
    ETagFontMainData labels[4];
    ENumberMainData numbers[6];
    ESprite sprites[2];
    ERibbonPoint quantityDivider[3];
    ERibbonPoint moneyDivider[3];
    ERibbonMainData ribbon;
} MenuShopSalePanel;

/* Price popup of the FHP restoration and the A.G.W.S. purchase (MenuShopSeisan02). */
typedef struct MenuShopSeisan02Work {
    unsigned char state;
    unsigned char flag;
    unsigned char kind;
    unsigned char unmodeled_03;
    int depth;
    WindowDX window;
    ETagFontMainData tags[2];
    ENumberMainData numbers[3];
    ESprite sprite;
    ERibbonPoint points[3]; /* a line strip; the zero depth of points[2] ends it */
    unsigned char unmodeled_980[4];
} MenuShopSeisan02Work;

/* Category icon strip (MenuShopIcon): two frame sprites, then one icon per category. */
typedef struct MenuShopIconIds {
    short ids[SHOP_ICON_COUNT];
} MenuShopIconIds;

typedef struct MenuShopIconDisplay {
    signed char state;
    unsigned char unmodeled_01;
    unsigned char slide;
    unsigned char phase;
    short animation;
    short active;
    signed char categoryLift[SHOP_CAT_COUNT];
    unsigned char unmodeled_11[3];
    int depth;
    float scale;
    ESprite sprites[SHOP_ICON_COUNT];
} MenuShopIconDisplay;

/* Stat panel of the selected item (MenuShopParameter). */
typedef struct MenuShopParameterDisplay {
    unsigned char state;
    unsigned char active;
    unsigned char count;
    unsigned char twoColumns;
    int depth;
    WindowDX window;
    ETagFontMainData labels[9];
    ENumberMainData numbers[9];
} MenuShopParameterDisplay;

typedef struct MenuShopParameterDigits8 {
    unsigned char digits[8];
} MenuShopParameterDigits8;

typedef struct MenuShopParameterDigits7 {
    signed char digits[7];
} MenuShopParameterDigits7;

/* Category underline (MenuShopLine): a line strip whose sixth point (zero depth) ends it. */
typedef struct MenuShopDividerWork {
    unsigned char unmodeled_00[3];
    unsigned char alpha;
    int depth;
    ERibbonPoint vertices[6];
} MenuShopDividerWork;

/* The model task keeps the model it shows after its task header. */
typedef struct MenuShopModelTask {
    TskObject base;
    int modelId;
} MenuShopModelTask;

/* The stat rows of the comparison panel; MenuAgwsPara (menu_agws_para_set.c) has the same
 * seven halfwords. */
typedef struct AgwsParaDisplay {
    short value[7];
} AgwsParaDisplay;

typedef struct MenuShopSortEntry {
    const unsigned short *itemIds;
    unsigned int highWord;
    int count;
} MenuShopSortEntry;

typedef struct MenuShopSortTable {
    MenuShopSortEntry entries[11];
} MenuShopSortTable;

typedef struct MenuShopSortOption {
    unsigned char type;
    unsigned char unmodeled_01[3];
    int order;
} MenuShopSortOption;

typedef struct MenuShopSortOptionTable {
    MenuShopSortOption entries[9];
} MenuShopSortOptionTable;

typedef struct MenuShopRowCountTable {
    unsigned char values[18];
} MenuShopRowCountTable;

/* The shop's screen: the work records of its tasks, laid out one after the other in the
 * menu work area as the original did. */
typedef struct MenuShopScreen {
    MenuShopHelpWork pas;
    MenuShopInfoWork info;
    MenuShopListDisplay list;
    MenuShopSelectWork select;
    MenuShopExDisplay ex;
    MenuShopEx2Work ex2;
    MenuShopUnitPanel ex02;
    MenuShopSalePanel seisan;
    MenuShopSeisan02Work seisan02;
    MenuShopIconDisplay icon;
    MenuShopParameterDisplay parameter;
    MenuShopDividerWork line;
} MenuShopScreen;

extern int x1_MenuScenarioNo;
extern unsigned char x1_MenuKeepSelect[0x64];
extern AgwsParaDisplay x1_MenuAgwsPara;

/* menu_1.c */
void *x1_MenuSortAddrGet(int list);
int x1_MenuSortGet(int list, int index);
MenuListEntry *x1_MenuListGet(int list);
int x1_MenuSortCheck(int list);
MenuListEntry *x1_MenuListMake(int list, int mode);
int x1_MenuBoxInc(unsigned int item);
int x1_MenuBoxDec(unsigned int item);
int x1_MenuCharHpCheck(int unitId);
const char *x1_MenuCharNameGet(int unitId);
char *x1_MenuNumberTextGet(long long number, int digits, int leadingZeroes);
int x1_MenuWeaponEquipCheck(int unitId, int weaponId);
int x1_MenuFrameEquipCheck(int unitId, int frameId);
int x1_MenuEngineEquipCheck(int unitId, int engineId);
/* menu_agws_para_set.c */
void x1_MenuAgwsParaSet(int unitId, int mode);
/* menu_model.c */
extern XglTaskScheduler *x1_MenuModelTask;
/* window_tex_load.c */
int x1_WindowTexLoad(unsigned char *buffer, unsigned int request);
extern int x1_MenuLoadCount;
int x1_MenuSelectMove2(int selection, int count);
/* e_number_main.c */
void x1_eSpriteSet(ESprite *sprite, short spriteId);
void x1_eSpriteMain(ESprite *sprite);
/* xgl_font.c */

int x1_subMenuShopEquipCheck(int item, int category);
int x1_MenuShopNoSaleCheck(int item);
void x1_MenuShopSortSet(int list, int type, int order, int option);
int x1_MenuShopListChange00(int list);
int x1_MenuShopListChange01(int list);
void x1_MenuShopListColorChange(int list, int kind);
void x1_MenuShopParaSet(unsigned int mode);
void x1_MenuShopParaSet2(int item, int mode);
void x1_MenuShopInfoSet(void);
void x1_MenuShopCore(void);
void x1_MenuShopAgwsListChange(void);
void x1_MenuShopModelDisp(MenuModelUnit *unit, void *context);

/* Where the command menus wait off the right edge of the wide picture. They lie in the middle of the
 * picture and slide in from the right, so their place is moved out by the picture's extension. */
static int MenuShopMenuHiddenX(void) {
    return SHOP_PANEL_HIDDEN_X + x1_frame_picture_extend();
}

/* The anchor of the confirmation popup: the edge it slides in from. */
static int MenuShopPopupAnchor(const MenuShopSelectWork *work) {
    return (work->popupFlags & SHOP_POPUP_SLIDES_LEFT) ? ZR_ANCHOR_LEFT : ZR_ANCHOR_RIGHT;
}

/* Prints the text of the description bar. The bar spans the picture and its text is laid out from the
 * bar's left end, so the text keeps that edge: a text that crossed the middle would be torn apart by
 * the span. */
static void MenuShopPas(TskObject *task, void *data);
static void MenuShopInfo(TskObject *task, void *data);
static void MenuShopList(TskObject *task, void *data);
static void MenuShopSelect(TskObject *task, void *data);
static void MenuShopEx(TskObject *task, void *data);
static void MenuShopEx2(TskObject *task, void *data);
static void MenuShopEx02(TskObject *task, void *data);
static void MenuShopSeisan(TskObject *task, void *data);
static void MenuShopSeisan02(TskObject *task, void *data);
static void MenuShopIcon(TskObject *task, void *data);
static void MenuShopParameter(TskObject *task, void *data);
static void MenuShopLine(TskObject *task, void *data);
static void MenuShopModelMain(TskObject *task, void *data);

extern const MenuShopSortTable x1_menuShopRecordSortTable;
extern const char x1_menuShopDebugModeFormat[];
extern const char x1_menuShopDebugCategoryFormat[];
extern const char x1_menuShopDebugListFormat[];
extern const char x1_menuShopDebugUnitSelectionFormat[];
extern const char *x1_menuShopMainPromptTexts[4];
extern const char *x1_menuShopQuantityPromptTexts[4];
extern const char *x1_menuShopUnitCountPromptTexts[3];
extern const char *x1_menuShopFramePromptTexts[4];
extern const char *x1_menuShopPurchasedPromptTexts[3];
extern const char *x1_menuShopExchangePromptTexts[8];
extern const char *x1_menuShopMakerNames[2];
extern const char x1_menuShopBlankText[];
extern char x1_menuShopPeriodEndText[];
extern const MenuShopIconIds x1_menuShopIconSpriteTable;
extern const float x1_menuShopIconScaleGrowStep;
extern const float x1_menuShopIconScaleShrinkStep;
extern const MenuShopParameterDigits8 x1_menuShopCharacterDigitsTable[];
extern MenuShopParameterDigits7 x1_menuShopAgwsDigitsTable[];
extern const MenuShopSortOptionTable x1_menuShopSortOptionTable;
extern const MenuShopRowCountTable x1_menuShopRowCountTable;
extern const DoublewordAlignedVector4 x1_menuShopModelCameraVector;
extern const char x1_menuShopDataPath[];

static const char *msg00_0_0036DAF0[16] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_STORE_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_SELL_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_ITEMS_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_CHARACTER_WEAPONS_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_CHARACTER_ACCESSORIES_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_CHARACTER_AMMO_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_AGWS_WEAPONS_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_AGWS_ACCESSORIES_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_AGWS_AMMO_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_AGWS_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_CARDS_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_AGWS_TUNING_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_FHP_RESTORATION_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_FRAME_TEXT),
                                           X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_GENERATOR_TEXT)};

static const char *msg00_1_0036DB30[8] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_SELL_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_AGWS_TUNING_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_QUIT_TEXT_2),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_FRAME_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_GENERATOR_COMMAND_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_RESTORE_FHP_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_QUIT_TEXT_2)};

static const char *msg01_2_0036DB50[4] = {
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_IT_PROMPT_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_SELL_IT_PROMPT_TEXT),
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_RESTORE_IT_PROMPT_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_YES_NO_TEXT)};

static const char *msg00_4_0036DB60[] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_PRICE_COLUMN_TEXT),
                                         X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_STOCK_COLUMN_TEXT)};

static const char *msg00_5_0036DB68[5] = {
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_STOCK_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_MONEY_TEXT),
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_TARGET_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_EQUIP_TEXT),
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_PRICE_TEXT)};

static const char *msg00_6[3] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_TEXT),
                                 X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_SELL_TEXT),
                                 X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_PAY_TEXT)};

static const char *msg01_7[4] = {
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_STOCK_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_TOTAL_TEXT),
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_MONEY_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_RESULT_TEXT)};

static const char *msg01_8_0036DBA0[] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_MONEY_TEXT),
                                         X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_RESULT_TEXT)};

static const char *msg00_9[7] = {
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_STR_TEXT),  X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_VIT_TEXT),
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_EATK_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_EDEF_TEXT),
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_DEX_TEXT),  X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_EVA_TEXT),
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_AGL_TEXT)};

static const char *msg01_10[6] = {
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_FHP_TEXT),  X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_DPOW_TEXT),
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_PARM_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_EARM_TEXT),
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_AGL_TEXT),  X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_WAGL_TEXT)};

AgwsParaDisplay x1_MenuShopPara = {.value = {0, 0, 0, 0, 0, 0, 0}};

AgwsParaDisplay x1_MenuShopPara2 = {.value = {0, 0, 0, 0, 0, 0, 0}};

static MenuShopWorkData *MenuShopWork;

static MenuShopData ShopData;

static WindowSPCursor *MenuShopWinSP;

static XglTaskScheduler *MenuShopTask;

static unsigned char *ShopDataBufTop;

/* The shop's screen, for the check of a draw run, and whether a whole pass has run, which
 * starts every task. */
static MenuShopScreen *MenuShopScreenWork;
static int MenuShopPassed;

/*
 * What the category strip and the underline had before the last pass: the pass moves them by
 * a step, and the picture shows them where it has reached between that and the pass's values
 * (main/step_loop.h).
 */
static struct {
    unsigned char slide;
    float scale;
    signed char categoryLift[SHOP_CAT_COUNT];
    unsigned char lineAlpha;
} MenuShopIconFrom;

/*
 * The value a slide of this pass has reached, as the logic reads it: a slide that a pass moved
 * shows the part of its step that the picture has reached, and the logic goes on from the
 * value the step ended on (main/step_loop.h). The field keeps the value it shows.
 */
static short MenuShopSlideLogical(short *field) {
    short shown = *field;
    short logical = x1_StepShownLogical(field);

    *field = shown;
    return logical;
}

/* In a draw run: writes again the value shown of a slide that the last pass moved. */
static void MenuShopSlideShown(short *field) {
    (void)x1_StepShownAgain(field);
}

/*
 * Clears the A.G.W.S. slots that PartyTakeAgwsCheck reports as taken, then
 * moves the remaining slots to the front.
 */
void x1_MenuShopAgwsListChange(void) {
    int i;
    int next;

    for (i = 0; i < 4; i++) {
        if (ShopData.tail.agwsSlots[i] != 0 && x1_PartyTakeAgwsCheck(ShopData.tail.agwsSlots[i]) != 0)
            ShopData.tail.agwsSlots[i] = 0;
    }

    for (i = 0; i < 3; i++) {
        if (!ShopData.tail.agwsSlots[i]) {
            for (next = i + 1; next < 4; next++) {
                if (ShopData.tail.agwsSlots[next] != 0) {
                    ShopData.tail.agwsSlots[i] = ShopData.tail.agwsSlots[next];
                    ShopData.tail.agwsSlots[next] = 0;
                    break;
                }
            }
        }
    }
}

static void TskObjectSet3(TskObject *task, TskObjectWorker worker, void *data) {
    task->data = data;
    task->worker = worker;
    task->state = 0;
}

/*
 * Task driver: runs the worker once when the task starts and then on every
 * frame. Removes the task once the shop reaches SHOP_STATE_END.
 */
static int tskTskMain3(XglTaskPrefix *entry) {
    TskObject *task = (TskObject *)entry;
    TskObjectWorker worker = task->worker;

    /* A draw run (main/step_loop.h) draws the tasks that have started and removes none. */
    if (x1_StepDrawRun) {
        if (task->state == 2)
            worker(task, task->data);
        return 0;
    }

    if (MenuShopWork->state == SHOP_STATE_END) {
        x1_xglTaskWaitRemove(&task->base);
        return 0;
    }

    if (task->state != 0) {
        if (task->state != 2)
            return 0;
    } else {
        worker(task, task->data);
        task->state = 2;
    }

    worker(task, task->data);
    return 0;
}

/* Adds a UI task that runs `worker` on `data`. */
static void MenuShopTaskAdd(TskObjectWorker worker, void *data) {
    XglTaskPrefix *entry =
        x1_xglTaskEntryNext(MenuShopTask, tskTskMain3, MenuShopTask != 0 ? MenuShopTask->active_tail : 0);

    TskObjectSet3((TskObject *)entry, worker, data);
}

/*
 * Extension callback of the shop's model unit (installed with
 * MenuModelExtFuncSet). Runs the open, swap and fade-out steps selected by
 * extFuncFlag.
 */
void x1_MenuShopModelDisp(MenuModelUnit *unit, void *context) {
    Actor *x1_actor = unit->x1_actor;
    ActorMenuControl *transform;
    int state;

    if (x1_actor == 0) {
        if (MenuShopWork->modelPending != 0) {
            x1_MenuModelUnitBreak(unit);
            MenuShopWork->modelPending = 0;
        }
    }

    if (unit->active != 0) {
        transform = &x1_actor->menu;
        if (MenuShopWork->modelPending != 0) {
            unit->extFuncFlag = SHOP_MODEL_SWAP;
            MenuShopWork->modelPending = 0;
        }

        state = unit->extFuncFlag;
        switch (state) {
        case SHOP_MODEL_SHOWN: break;
        case SHOP_MODEL_OPEN:
            transform->rotation.y = -0.2f;
            x1_MenuModelUnitOpen(unit, 2);
            unit->extFuncFlag = SHOP_MODEL_SHOWN;
            return;
        case SHOP_MODEL_SWAP:
            x1_MenuModelUnitOpen(unit, 1);
            unit->extFuncFlag = SHOP_MODEL_FADE_OUT;
            /* fall through */
        case SHOP_MODEL_FADE_OUT:
            if (transform->transparency == 0.0f)
                unit->taskPhase = -1;
            break;
        default: break;
        }
    }
}

/*
 * Model task. State 0 sets up the studio cameras. State 2 creates the model
 * of the selected A.G.W.S. or marks the model as pending.
 */
static void MenuShopModelMain(TskObject *task, void *data) {
    MenuShopModelTask *model = (MenuShopModelTask *)task;
    DoublewordAlignedVector4 position;
    DoublewordAlignedVector4 rotation;
    StudioCamera *camera;
    StudioCamera *camera2;
    MenuShopWorkData *work;
    int *modelId;
    int category;
    int enabled;

    /* No model exists while a draw run is taken (MenuShopDrawable). */
    if (x1_StepDrawRun)
        return;
    modelId = &model->modelId;
    enabled = MenuShopWork->modelBreakPending;
    work = MenuShopWork;
    if (enabled == 0)
        return;

    switch (task->state) {
    case 0:
        *modelId = 0;
        position = x1_menuShopModelCameraVector;
        x1_MenuModelOut[0] = 0;
        memset(&rotation, 0, sizeof(rotation));
        rotation.w = 1.0f;
        camera = x1_xglStudioGetCamera2(0);
        x1_xglCameraInit(camera);
        camera->state = 1;
        camera->rotation.vector = rotation;
        camera->position.vector = position;
        camera2 = x1_xglStudioGetCamera2(2);
        camera2->active = 1;
        camera2->state = 1;
        break;
    case 2:
        if (MenuShopWork->mode != 0)
            break;
        switch (MenuShopWork->state) {
        case SHOP_STATE_BUY_LIST:
        case SHOP_STATE_QUANTITY:
        case SHOP_STATE_CONFIRM:
        case SHOP_STATE_RESULT:
            category = MenuShopWork->category;
            if (category == SHOP_CAT_AGWS) {
                if ((MenuShopWork->itemId >> 16) != category)
                    break;
                if (*modelId != MenuShopWork->modelId) {
                    MenuShopWork->modelPending = 1;
                    *modelId = MenuShopWork->modelId;
                    work = MenuShopWork;
                }
                if (work->modelId == 0)
                    break;
                if (x1_MenuModelOut[0] != 0)
                    break;
                work->modelPending = 0;
                x1_MenuModelCreate(x1_MenuModelOut, work->modelId);
                x1_MenuModelExtFuncSet(x1_MenuModelOut[0], x1_MenuShopModelDisp, 0);
                *modelId = MenuShopWork->modelId;
                break;
            }
            /* fall through */
        default: MenuShopWork->modelPending = 1; break;
        }
        break;
    }
}

/*
 * Help caption bar. State 0 opens its window and caption messages. State 2
 * slides the window and the captions that match the current shop state.
 */
static void MenuShopPas(TskObject *task, void *data) {
    MenuShopHelpWork *work = data;
    short messageX[16];
    short windowX;
    int i;
    WindowDX *window;
    short *target;
    const char **text;

    switch (task->state) {
    case 0:
        work->x = SHOP_PAS_WINDOW_HIDDEN_X;
        work->y = 8;
        work->depth = SHOP_DEPTH_TOP;
        window = &work->window;
        x1_WindowDXSet(window);
        window->x = work->x;
        work->window.style = work->depth;
        work->window.width = SHOP_PAS_WINDOW_WIDTH;
        work->window.y = work->y;
        work->window.height = 32;
        work->window.state = WINDOW_STATE_OPEN_REQUEST;
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        x1_WindowDXMain(window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        work->window.state = WINDOW_STATE_OPEN;
        text = msg00_0_0036DAF0;
        for (i = 0; i < SHOP_PAS_LABEL_COUNT; i++, text++) {
            x1_eMessageSet(&work->messages[i], *text);
            work->messages[i].mode = 32;
            work->messages[i].x = SHOP_PAS_LABEL_HIDDEN_X;
            work->messages[i].draw_parameter = work->depth + 2;
            work->messages[i].y = work->y + 3;
        }
        break;
    case 2:
        windowX = SHOP_PAS_WINDOW_SHOWN_X;
        /* Hide every caption, then show the ones for the current shop state. */
        for (i = 0; i < SHOP_PAS_LABEL_COUNT; i++)
            messageX[i] = SHOP_PAS_LABEL_HIDDEN_X;
        switch (MenuShopWork->state) {
        case SHOP_STATE_MODE_SELECT: messageX[SHOP_PAS_LABEL_STORE] = SHOP_PAS_LABEL_SHOWN_X; break;
        case SHOP_STATE_BUY_LIST:
        case SHOP_STATE_SELL_LIST:
        case SHOP_STATE_QUANTITY:
        case SHOP_STATE_CONFIRM:
        case SHOP_STATE_RESULT:
            messageX[MenuShopWork->category + SHOP_PAS_LABEL_CATEGORY_FIRST] = SHOP_PAS_LABEL_SHOWN_X;
            break;
        case SHOP_STATE_AGWS_MENU: messageX[SHOP_PAS_LABEL_AGWS_TUNING] = SHOP_PAS_LABEL_SHOWN_X; break;
        case SHOP_STATE_RESTORE_UNIT:
        case SHOP_STATE_RESTORE_CONFIRM:
        case SHOP_STATE_RESTORE_DONE: messageX[SHOP_PAS_LABEL_FHP_RESTORATION] = SHOP_PAS_LABEL_SHOWN_X; break;
        case SHOP_STATE_AGWS_BUY_LIST:
        case SHOP_STATE_AGWS_BUY_UNIT:
        case SHOP_STATE_AGWS_BUY_CONFIRM:
        case SHOP_STATE_AGWS_BUY_DONE:
            if (MenuShopWork->sort_mode_selector != 0)
                messageX[SHOP_PAS_LABEL_BUY_FRAME] = SHOP_PAS_LABEL_SHOWN_X;
            else
                messageX[SHOP_PAS_LABEL_BUY_GENERATOR] = SHOP_PAS_LABEL_SHOWN_X;
            break;
        default: windowX = SHOP_PAS_WINDOW_HIDDEN_X; break;
        }
        window = &work->window;
        /* The caption bar slides in from the left edge, with its text and clip. */
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        x1_MoveSlide(&window->x, &windowX, SHOP_SLIDE_RATE);
        x1_WindowDXMain(window);
        work->bounds.x = window->x + 3;
        work->bounds.y = work->window.y + 3;
        work->bounds.width = work->window.width - 6;
        work->bounds.height = work->window.height - 6;
        work->bounds.style = work->depth;
        x1_endPrintExtFunc(work->depth, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_SET, &work->bounds);
        target = messageX;
        for (i = 0; i < 16; i++, target++) {
            x1_MoveSlide(&work->messages[i].x, target, SHOP_SLIDE_RATE);
            if (work->messages[i].x < 256)
                x1_eMessageMain(&work->messages[i]);
        }
        x1_endPrintExtFunc(work->depth, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_RESET, 0);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/*
 * Description bar at the bottom of the shop. State 0 opens the window. State 2
 * picks the description for the current shop state and slides the bar.
 */
static void MenuShopInfo(TskObject *task, void *data) {
    MenuShopInfoWork *work = data;
    const char *const *mainPrompts = x1_menuShopMainPromptTexts;
    const char *const *quantityPrompts = x1_menuShopQuantityPromptTexts;
    const char *const *countPrompts = x1_menuShopUnitCountPromptTexts;
    const char *const *agwsPrompts = x1_menuShopFramePromptTexts;
    const char *const *resultPrompts = x1_menuShopPurchasedPromptTexts;
    const char *const *exchangePrompts = x1_menuShopExchangePromptTexts;
    const char *const *makerNames = x1_menuShopMakerNames;
    short targetY;
    short targetH;
    MenuTopInfoPanel *panel;
    CalcUnitParam *unit;
    short value;

    switch (task->state) {
    case 0:
        work->depth = SHOP_DEPTH_TOP;
        x1_WindowDXSet(&work->window);
        work->window.x = -16;
        work->window.y = SHOP_INFO_HIDDEN_Y;
        work->window.width = 544;
        work->window.height = SHOP_INFO_HEIGHT;
        work->window.style = work->depth;
        work->window.close_callback = x1_MenuInfoWindow;
        work->window.state = WINDOW_STATE_OPEN_REQUEST;
        panel = &work->panel;
        work->window.close_callback_arg = panel;
        x1_frame_anchor_set(ZR_ANCHOR_SPAN);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        work->window.state = WINDOW_STATE_OPEN;
        panel->x = 0;
        work->panel.y = 0;
        work->panel.text = 0;
        work->flag = 0;
        work->unmodeled_04 = 0;
        memset(work->message, 0, SHOP_INFO_MESSAGE_SIZE);
        return;
    case 2: break;
    default: return;
    }

    /* Pick the description text for the current shop state. A draw run (main/step_loop.h)
     * keeps the text of the pass and shows the slide of the pass. */
    targetY = SHOP_INFO_SHOWN_Y;
    targetH = SHOP_INFO_HEIGHT;
    switch (x1_StepDrawRun ? -1 : MenuShopWork->state) {
    case SHOP_STATE_MODE_SELECT: x1_eMessageCpy(work->message, mainPrompts[MenuShopWork->mode]); break;
    case SHOP_STATE_BUY_LIST:
    case SHOP_STATE_SELL_LIST:
        if (MenuShopWork->itemId == 0) {
            x1_eMessageCpy(work->message, x1_menuShopBlankText);
        } else if ((MenuShopWork->itemId >> 16) == ITEM_KIND_AGWS) {
            if (MenuShopWork->modelId >= SHOP_AGWS_HYAMS_FIRST_ID)
                x1_eMessageCpy(work->message, makerNames[0]);
            else
                x1_eMessageCpy(work->message, makerNames[1]);
        } else {
            x1_eMessageCpy(work->message, x1_MenuTextGet(MenuShopWork->itemId)->auxiliary);
        }
        break;
    case SHOP_STATE_QUANTITY:
        if (MenuShopWork->itemId != 0) {
            x1_eMessageCpy(work->message, quantityPrompts[2]);
            x1_eMessageCat(quantityPrompts[3]);
        }
        break;
    case SHOP_STATE_CONFIRM:
        if (MenuShopWork->itemId != 0) {
            x1_s64 money;

            x1_eMessageCpy(work->message, x1_MenuNumberTextGet(MenuShopWork->quantity, 2, 0));
            x1_eMessageCat(countPrompts[2]);
            x1_eMessageCat(x1_MenuTextGet(MenuShopWork->itemId)->name);
            x1_eMessageCat(countPrompts[0]);
            switch (MenuShopWork->mode) {
            case SHOP_MODE_BUY: money = x1_MenuBoxMoneyGet(MenuShopWork->itemId, 0) * MenuShopWork->quantity; break;
            default: money = x1_MenuBoxMoneyGet(MenuShopWork->itemId, 1) * MenuShopWork->quantity; break;
            }
            x1_eMessageCat(x1_MenuNumberTextGet(money, 10, 0));
            x1_eMessageCat(countPrompts[1]);
        }
        break;
    case SHOP_STATE_RESULT:
        if (MenuShopWork->itemId != 0) {
            x1_eMessageCpy(work->message, x1_MenuNumberTextGet(MenuShopWork->quantity, 2, 0));
            x1_eMessageCat(resultPrompts[0]);
            x1_eMessageCat(x1_MenuTextGet(MenuShopWork->itemId)->name);
            x1_eMessageCat(x1_menuShopBlankText);
            x1_eMessageCat(resultPrompts[MenuShopWork->mode + 1]);
        }
        break;
    case SHOP_STATE_AGWS_MENU: x1_eMessageCpy(work->message, agwsPrompts[MenuShopWork->sortOption]); break;
    case SHOP_STATE_RESTORE_UNIT:
    case SHOP_STATE_RESTORE_CONFIRM:
        x1_eMessageCpy(work->message, x1_MenuCharNameGet(MenuShopWork->unitId));
        x1_eMessageCat(exchangePrompts[0]);
        break;
    case SHOP_STATE_RESTORE_DONE:
        x1_eMessageCpy(work->message, x1_MenuCharNameGet(MenuShopWork->unitId));
        x1_eMessageCat(exchangePrompts[7]);
        break;
    case SHOP_STATE_AGWS_BUY_LIST:
        if (MenuShopWork->listIndex < 0 || MenuShopWork->equipmentId == 0) {
            x1_eMessageCpy(work->message, x1_menuShopBlankText);
        } else {
            x1_eMessageCpy(work->message, X1_OVERLAY_CALL(1, x1_dataFrmNameGet)(MenuShopWork->equipmentId)[1]);
        }
        break;
    case SHOP_STATE_AGWS_BUY_UNIT:
    case SHOP_STATE_AGWS_BUY_CONFIRM:
        if (MenuShopWork->listIndex >= 0) {
            unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(MenuShopWork->unitId);
            x1_eMessageCpy(work->message, x1_MenuCharNameGet(MenuShopWork->unitId));
            x1_eMessageCat(exchangePrompts[1]);
            if (MenuShopWork->sort_mode_selector != 0) {
                value = unit->frameId;
                if (value != 0)
                    x1_eMessageCat(*X1_OVERLAY_CALL(1, x1_dataFrmNameGet)(value));
                x1_eMessageCat(exchangePrompts[2]);
                x1_eMessageCat(exchangePrompts[3]);
                if (MenuShopWork->equipmentId != 0)
                    x1_eMessageCat(*X1_OVERLAY_CALL(1, x1_dataFrmNameGet)(MenuShopWork->equipmentId));
            } else {
                value = unit->engineId;
                if (value != 0)
                    x1_eMessageCat(*X1_OVERLAY_CALL(1, x1_dataEngNameGet)(value));
                x1_eMessageCat(exchangePrompts[2]);
                x1_eMessageCat(exchangePrompts[3]);
                if (MenuShopWork->equipmentId != 0)
                    x1_eMessageCat(*X1_OVERLAY_CALL(1, x1_dataEngNameGet)(MenuShopWork->equipmentId));
            }
            x1_eMessageCat(x1_text(X1_TEXT_MAIN_MENU_SHOP_PERIOD_TEXT_2));
        } else {
            x1_eMessageCpy(work->message, x1_menuShopBlankText);
        }
        break;
    case SHOP_STATE_AGWS_BUY_DONE:
        x1_eMessageCpy(work->message, x1_MenuCharNameGet(MenuShopWork->unitId));
        if (MenuShopWork->sort_mode_selector != 0) {
            x1_eMessageCat(exchangePrompts[4]);
            x1_eMessageCat(exchangePrompts[6]);
            if (MenuShopWork->equipmentId != 0)
                x1_eMessageCat(*X1_OVERLAY_CALL(1, x1_dataFrmNameGet)(MenuShopWork->equipmentId));
        } else {
            x1_eMessageCat(exchangePrompts[5]);
            x1_eMessageCat(exchangePrompts[6]);
            if (MenuShopWork->equipmentId != 0)
                x1_eMessageCat(*X1_OVERLAY_CALL(1, x1_dataEngNameGet)(MenuShopWork->equipmentId));
        }
        x1_eMessageCat(x1_menuShopPeriodEndText);
        break;
    default: targetY = SHOP_INFO_HIDDEN_Y; break;
    }
    x1_MoveSlide(&work->window.y, &targetY, SHOP_SLIDE_RATE);
    x1_MoveSlide(&work->window.height, &targetH, SHOP_SLIDE_RATE);
    work->panel.text = work->message;
    /* The description bar crosses the picture and slides in from below. */
    x1_frame_anchor_set(ZR_ANCHOR_SPAN);
    x1_WindowDXMain(&work->window);
    x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

/*
 * Command menus and the choice popup (buy/sell confirm, restore, A.G.W.S.
 * confirm). State 0 opens the panels; state 2 moves them to match the current
 * shop state.
 */
/* Fills the command list of menu `menuIndex` and locks the commands the shop cannot offer. */
static MenuTopCommandEntry *MenuShopSelectListMake(MenuShopSelectWork *work, int menuIndex) {
    MenuShopCommandPane *pane = &work->menus[menuIndex];
    int commandIndex;

    memset(pane->commands, 0, sizeof(pane->commands));
    for (commandIndex = 0; commandIndex < SHOP_MENU_COMMAND_COUNT; commandIndex++) {
        pane->commands[commandIndex].name = msg00_1_0036DB30[menuIndex * SHOP_MENU_COMMAND_COUNT + commandIndex];
        pane->commands[commandIndex].locked = 0;
    }
    pane->commands[commandIndex].name = 0;
    if (menuIndex == SHOP_MENU_MAIN) {
        if (MenuShopWork->noCategories != 0)
            pane->commands[SHOP_MODE_BUY].locked = 1;
        if (MenuShopWork->equipmentStatus == 0)
            pane->commands[SHOP_MODE_TUNE_AGWS].locked = 1;
    }
    return pane->commands;
}

static void MenuShopSelect(TskObject *task, void *data) {
    MenuShopSelectWork *work = data;
    int i;

    switch (task->state) {
    case 0:
        work->depth = SHOP_DEPTH_SELECT;
        for (i = 0; i < 2; i++) {
            x1_WindowDXSet(&work->menus[i].window);
            work->menus[i].window.x = MenuShopMenuHiddenX();
            work->menus[i].window.style = work->depth;
            if (i == SHOP_MENU_MAIN)
                work->menus[0].window.width = 205;
            else
                work->menus[i].window.width = 205;
            work->menus[i].window.height = 102;
            work->menus[i].window.close_callback_arg = &work->menus[i].panel;
            work->menus[i].window.close_callback = x1_MenuSelectWindow;
            work->menus[i].window.tag_id = x1_text(X1_TEXT_MAIN_MENU_SHOP_MENU_TAG_TEXT);
            work->menus[i].panel.x1_cursor = 0;
            work->menus[i].panel.commands = MenuShopSelectListMake(work, i);
            work->menus[i].panel.rows = 2;
            work->menus[i].window.state = WINDOW_STATE_OPEN_REQUEST;
            x1_WindowDXMain(&work->menus[i].window);
            work->menus[i].window.state = WINDOW_STATE_OPEN;
        }
        for (i = 0; i < 1; i++) {
            x1_WindowDXSet(&work->choices[i].window);
            work->choices[i].window.x = SHOP_PANEL_HIDDEN_X;
            work->choices[i].window.width = 169;
            work->choices[i].window.height = 102;
            work->choices[i].window.style = work->depth;
            work->choices[i].window.tag_id = x1_text(X1_TEXT_MAIN_MENU_SHOP_SELECT_TAG_TEXT);
            work->choices[i].panel.text = msg01_2_0036DB50[3];
            work->choices[i].panel.heading = msg01_2_0036DB50[0];
            work->choices[i].window.close_callback_arg = &work->choices[i].panel;
            work->choices[i].window.close_callback = x1_MenuSelectWindow;
            work->choices[i].panel.x1_cursor = 0;
            work->choices[i].panel.rows = 1;
            work->choices[i].window.state = WINDOW_STATE_OPEN_REQUEST;
            /* The popup waits off the right edge before it is first placed. */
            x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
            x1_WindowDXMain(&work->choices[i].window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            work->choices[i].window.state = WINDOW_STATE_OPEN;
        }
        work->popupFlags = 0;
        break;
    case 2: {
        short menuX[2];
        short choiceX[2];
        MenuShopWorkData *shop;

        for (i = 0; i < 2; i++) {
            unsigned char popupVisible;

            menuX[i] = MenuShopMenuHiddenX();
            popupVisible = work->popupFlags & SHOP_POPUP_SLIDES_LEFT;
            if (popupVisible)
                choiceX[i] = -176;
            else
                choiceX[i] = SHOP_PANEL_HIDDEN_X;
        }
        shop = MenuShopWork;
        /* Place the command menu and the popup for the current shop state. A draw run
         * (main/step_loop.h) moves and changes nothing and shows the slides of the pass. */
        switch (x1_StepDrawRun ? -1 : shop->state) {
        case SHOP_STATE_MODE_SELECT:
            if (shop->stateFlags & SHOP_FLAG_STATE_ENTERED) {
                work->menus[SHOP_MENU_MAIN].window.x = MenuShopMenuHiddenX();
                work->menus[SHOP_MENU_MAIN].window.y = 192;
            }
            menuX[SHOP_MENU_MAIN] = 152;
            work->menus[SHOP_MENU_MAIN].panel.x1_cursor = shop->mode;
            break;
        case SHOP_STATE_AGWS_MENU:
            if (shop->stateFlags & SHOP_FLAG_STATE_ENTERED) {
                work->menus[SHOP_MENU_AGWS].window.x = MenuShopMenuHiddenX();
                work->menus[SHOP_MENU_AGWS].window.y = 192;
            }
            menuX[SHOP_MENU_AGWS] = 160;
            work->menus[SHOP_MENU_AGWS].panel.x1_cursor = shop->sortOption;
            break;
        case SHOP_STATE_CONFIRM: {
            unsigned char updatePopup;

            updatePopup = shop->stateFlags & SHOP_FLAG_STATE_ENTERED;

            /* Heading and position of the confirm popup depend on the mode and category. */
            if (updatePopup) {
                switch (shop->mode) {
                case SHOP_MODE_BUY:
                    work->choices[0].panel.heading = msg01_2_0036DB50[0];
                    switch (shop->category) {
                    case SHOP_CAT_ITEM:
                        work->choices[0].window.x = SHOP_PANEL_HIDDEN_X;
                        work->choices[0].window.y = 256;
                        work->popupFlags &= ~SHOP_POPUP_SLIDES_LEFT;
                        break;
                    case SHOP_CAT_AGWS:
                        work->choices[0].window.x = -136;
                        work->choices[0].window.y = 208;
                        work->popupFlags |= SHOP_POPUP_SLIDES_LEFT;
                        break;
                    case SHOP_CAT_CARD:
                        work->choices[0].window.x = SHOP_PANEL_HIDDEN_X;
                        work->choices[0].window.y = 256;
                        work->popupFlags &= ~SHOP_POPUP_SLIDES_LEFT;
                        break;
                    default:
                        work->choices[0].window.x = -136;
                        work->choices[0].window.y = 80;
                        work->popupFlags |= SHOP_POPUP_SLIDES_LEFT;
                        break;
                    }
                    break;
                default:
                    work->choices[0].panel.heading = msg01_2_0036DB50[1];
                    switch (shop->category) {
                    case SHOP_CAT_ITEM:
                    case SHOP_CAT_CARD:
                        work->choices[0].window.x = SHOP_PANEL_HIDDEN_X;
                        work->choices[0].window.y = 256;
                        work->popupFlags &= ~SHOP_POPUP_SLIDES_LEFT;
                        break;
                    case SHOP_CAT_CHAR_WEAPON:
                        work->choices[0].window.x = -136;
                        work->choices[0].window.y = 272;
                        work->popupFlags |= SHOP_POPUP_SLIDES_LEFT;
                        break;
                    case SHOP_CAT_AGWS_WEAPON:
                        work->choices[0].window.x = -136;
                        work->choices[0].window.y = 272;
                        work->popupFlags |= SHOP_POPUP_SLIDES_LEFT;
                        break;
                    case SHOP_CAT_AGWS:
                        work->choices[0].window.x = -136;
                        work->choices[0].window.y = 192;
                        work->popupFlags |= SHOP_POPUP_SLIDES_LEFT;
                        break;
                    default:
                        work->choices[0].window.x = -136;
                        work->choices[0].window.y = 80;
                        work->popupFlags |= SHOP_POPUP_SLIDES_LEFT;
                        break;
                    }
                    break;
                }
            }
            switch (MenuShopWork->category) {
            case SHOP_CAT_ITEM:
            case SHOP_CAT_CARD: choiceX[0] = 304; break;
            case SHOP_CAT_AGWS: choiceX[0] = 48; break;
            default: choiceX[0] = 32; break;
            }
            work->choices[0].panel.x1_cursor = MenuShopWork->quantityAction;
            break;
        }
        case SHOP_STATE_RESTORE_CONFIRM:
            if (shop->stateFlags & SHOP_FLAG_STATE_ENTERED) {
                work->choices[0].panel.heading = msg01_2_0036DB50[2];
                work->choices[0].window.x = -136;
                work->choices[0].window.y = 192;
                work->popupFlags |= SHOP_POPUP_SLIDES_LEFT;
            }
            choiceX[0] = 88;
            work->choices[0].panel.x1_cursor = MenuShopWork->quantityAction;
            break;
        case SHOP_STATE_AGWS_BUY_CONFIRM:
            if (shop->stateFlags & SHOP_FLAG_STATE_ENTERED) {
                work->choices[0].panel.heading = msg01_2_0036DB50[0];
                work->choices[0].window.x = SHOP_PANEL_HIDDEN_X;
                work->choices[0].window.y = 176;
                work->popupFlags &= ~SHOP_POPUP_SLIDES_LEFT;
            }
            choiceX[0] = 304;
            work->choices[0].panel.x1_cursor = MenuShopWork->quantityAction;
            break;
        }
        for (i = 0; i < 2; i++) {
            x1_MoveSlide(&work->menus[i].window.x, &menuX[i], SHOP_SLIDE_RATE);
            x1_WindowDXMain(&work->menus[i].window);
        }
        x1_MoveSlide(&work->choices[0].window.x, &choiceX[0], SHOP_SLIDE_RATE);
        /* The popup keeps the edge it slides in from: over the list on the left or over the panels on the right. */
        x1_frame_anchor_set(MenuShopPopupAnchor(work));
        x1_WindowDXMain(&work->choices[0].window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
    }
}

/*
 * Fills the sort list `list` with item keys for `type`: the card items, or the
 * record table of the category. The list ends with a zero entry.
 */
void x1_MenuShopSortSet(int list, int type, int order, int option) {
    MenuShopSortTable table;
    int *output = x1_MenuSortAddrGet(list);

    table = x1_menuShopRecordSortTable;

    if (type == SHOP_SORT_TYPE_FRAME)
        type = SHOP_TABLE_FRAME;
    if (type == SHOP_SORT_TYPE_ENGINE)
        type = SHOP_TABLE_ENGINE;

    if (type == SHOP_CAT_CARD) {
        if (x1_MenuScenarioNo >= SHOP_CARD_SCENARIO_FIRST) {
            *output++ = ITEM_KEY_EVENT + SHOP_CARD_EVENT_1;
            *output++ = ITEM_KEY_EVENT + SHOP_CARD_EVENT_2;
        }
        if (x1_MenuScenarioNo >= SHOP_CARD_SCENARIO_THIRD)
            *output++ = ITEM_KEY_EVENT + SHOP_CARD_EVENT_3;
    } else {
        int i = 0;

        if (table.entries[type].count > 0) {
            const unsigned short *itemIds = table.entries[type].itemIds;

            do {
                int itemId = *itemIds++;
                unsigned int itemValue = (unsigned short)itemId;

                if (itemId == 0)
                    break;
                *output++ = itemValue + (table.entries[type].highWord << 16);
                i++;
            } while (i < table.entries[type].count);
        }
    }

    *output = 0;
}

/*
 * Counts the party units (or A.G.W.S.) that have `item` equipped in the slot
 * group of `category`. Returns 0 when a unit record is missing.
 */
int x1_subMenuShopEquipCheck(int item, int category) {
    int partyIds[16];
    int selectedSlot[8];
    short selectedItem = (short)item;
    int partyCount = 0;
    int matches = 0;
    int party;
    int remaining;
    short *equipment;
    CalcUnitParam *unit;

    memset(selectedSlot, 0, sizeof(selectedSlot));
    selectedSlot[1] = 1;
    selectedSlot[4] = 1;
    switch (MenuShopWork->category) {
    case SHOP_CAT_CHAR_WEAPON:
    case SHOP_CAT_CHAR_ACCESSORY:
    case SHOP_CAT_CHAR_AMMO: partyCount = x1_PartyAllPartyGet(partyIds, 0); break;
    case SHOP_CAT_AGWS_WEAPON:
    case SHOP_CAT_AGWS_ACCESSORY:
    case SHOP_CAT_AGWS_AMMO: partyCount = x1_PartyAgwsGet(partyIds); break;
    }
    if (partyCount == 0)
        return 0;
    switch (MenuShopWork->category) {
    case SHOP_CAT_CHAR_WEAPON:
        for (party = 0; party < partyCount; party++) {
            unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(partyIds[party]);
            if (unit == NULL)
                return 0;
            if (unit->weaponId[selectedSlot[partyIds[party] - 1]] == selectedItem)
                matches++;
        }
        break;
    case SHOP_CAT_CHAR_AMMO:
        for (party = 0; party < partyCount; party++) {
            unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(partyIds[party]);
            if (unit == NULL)
                return 0;
            if (unit->attachmentId[selectedSlot[partyIds[party] - 1]] == selectedItem)
                matches++;
        }
        break;
    case SHOP_CAT_CHAR_ACCESSORY:
        for (party = 0; party < partyCount; party++) {
            unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(partyIds[party]);
            if (unit == NULL)
                return 0;
            for (equipment = unit->accessoryId, remaining = 2; remaining >= 0; equipment++, remaining--) {
                if (*equipment == selectedItem)
                    matches++;
            }
        }
        break;
    case SHOP_CAT_AGWS_WEAPON:
        for (party = 0; party < partyCount; party++) {
            unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(partyIds[party]);
            if (unit == NULL)
                return 0;
            for (equipment = unit->weaponId, remaining = 2; remaining >= 0; equipment++, remaining--) {
                if (*equipment == selectedItem)
                    matches++;
            }
        }
        break;
    case SHOP_CAT_AGWS_AMMO:
        for (party = 0; party < partyCount; party++) {
            unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(partyIds[party]);
            if (unit == NULL)
                return 0;
            for (equipment = unit->attachmentId, remaining = 2; remaining >= 0; equipment++, remaining--) {
                if (*equipment == selectedItem)
                    matches++;
            }
        }
        break;
    case SHOP_CAT_AGWS_ACCESSORY:
        for (party = 0; party < partyCount; party++) {
            unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(partyIds[party]);
            if (unit == NULL)
                return 0;
            for (equipment = unit->accessoryId, remaining = 2; remaining >= 0; equipment++, remaining--) {
                if (*equipment == selectedItem)
                    matches++;
            }
        }
        break;
    }
    return matches;
}

/* Returns 1 when the item key (kind in the high word) has SHOP_ITEM_FLAG_NO_SALE set. */
int x1_MenuShopNoSaleCheck(int item) {
    int itemId;
    int category;
    int flags;

    itemId = item & 0xFFFF;
    category = (unsigned int)item >> 16;
    flags = 0;

    if (itemId == 0)
        return 0;

    switch (category) {
    case ITEM_KIND_ITEM: flags = ((BattleItemPriceRecord *)X1_OVERLAY_CALL(1, x1_dataItmGet)(itemId))->flags; break;
    case ITEM_KIND_WEAPON: flags = X1_OVERLAY_CALL(1, x1_dataWpnGet)(itemId)->flags; break;
    case ITEM_KIND_BULLET: flags = ((BattleBulletPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAttGet)(itemId))->flags; break;
    case ITEM_KIND_ACCESSORY: flags = ((BattleAccessoryPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAccGet)(itemId))->flags; break;
    }

    if ((flags & SHOP_ITEM_FLAG_NO_SALE) != 0)
        return 1;
    return 0;
}

/*
 * Sets the flag of the entries of `list` that cannot be picked. In buy mode
 * (or kind 2) those cost more than the money box holds; otherwise they are
 * the items that cannot be sold.
 */
void x1_MenuShopListColorChange(int list, int kind) {
    int *sorted = x1_MenuSortAddrGet(list);
    int count = x1_MenuSortCheck(list);
    MenuListEntry *entry = x1_MenuListGet(list);
    int i;

    if (MenuShopWork->mode == SHOP_MODE_BUY || kind == 2) {
        for (i = 0; i < count; i++) {
            if (x1_MenuBoxMoneyGet(x1_MenuSortGet(list, i), 0) > x1_dataMoneyBoxChk())
                entry[i].flag = 1;
        }
    } else {
        for (i = 0; i < count; i++) {
            int noSale;

            x1_MenuBoxChk(x1_MenuSortGet(list, i));
            x1_subMenuShopEquipCheck(x1_MenuSortGet(list, i), 0);
            noSale = x1_MenuShopNoSaleCheck(sorted[i]);
            if (noSale == 1)
                entry[i].flag = noSale;
        }
    }
}

/*
 * Rebuilds the item list window for the current category and mode, then runs
 * its selection. Returns the result of WindowSPSelect.
 */
int x1_MenuShopListChange00(int list) {
    struct MenuShopSortOptionTable sortOptions;
    struct MenuShopRowCountTable rowCounts;
    MenuShopWorkData *shop;
    WindowSPCursor *window;
    short width;
    unsigned int columns;
    unsigned int drawFlags;

    if (MenuShopWork->mode == SHOP_MODE_BUY) {
        x1_MenuShopSortSet(0, MenuShopWork->category, 0, 0);
        x1_MenuListMake(0, -10);
        x1_MenuShopListColorChange(0, 0);
    } else {
        sortOptions = x1_menuShopSortOptionTable;
        x1_MenuSortSet(0, sortOptions.entries[MenuShopWork->category].type,
                       sortOptions.entries[MenuShopWork->category].order);
        x1_MenuListMake(0, 0);
        x1_MenuShopListColorChange(0, 0);
    }
    rowCounts = x1_menuShopRowCountTable;
    shop = MenuShopWork;
    columns = 1;
    drawFlags = 7;
    width = SHOP_LIST_WIDTH - shop->mode * 32;
    window = MenuShopWinSP;
    window->width = width;
    window->height = rowCounts.values[shop->category + shop->mode * SHOP_CAT_COUNT] * SHOP_LIST_ROW_HEIGHT + 6;
    window->rows = rowCounts.values[shop->category + shop->mode * SHOP_CAT_COUNT];
    MenuShopWinSP->columns = columns;
    MenuShopWinSP->title = msg00_4_0036DB60[MenuShopWork->mode];
    MenuShopWinSP->draw_flags = drawFlags;
    MenuShopWinSP->items = x1_MenuListGet(0);
    x1_WindowSPItemChange(MenuShopWinSP);
    x1_WindowSPSetSelect(
        MenuShopWinSP,
        &x1_MenuKeepSelect[(MenuShopWork->category + MenuShopWork->mode * SHOP_CAT_COUNT) * MENU_KEEP_ENTRY_SIZE]);
    if (MenuShopWork->mode == SHOP_MODE_BUY)
        MenuShopWinSP->mode = 6;
    return x1_WindowSPSelect(MenuShopWinSP, 0);
}

/*
 * Rebuilds the frame or generator price list (A.G.W.S. purchase) and runs its
 * selection. Returns the result of WindowSPSelect.
 */
int x1_MenuShopListChange01(int list) {
    int type = SHOP_SORT_TYPE_FRAME;
    WindowSPCursor *window;
    short window_width;

    if (MenuShopWork->sort_mode_selector == 0)
        type = SHOP_SORT_TYPE_ENGINE;

    x1_MenuShopSortSet(0, type, 0, 0);
    x1_MenuListMake(0, -10);
    x1_MenuShopListColorChange(0, 2);

    window = MenuShopWinSP;
    MenuShopWinSP->rows = 9;
    window_width = SHOP_LIST_WIDTH;
    window->height = 222;
    window->width = window_width;
    MenuShopWinSP->columns = 1;
    MenuShopWinSP->title = x1_text(X1_TEXT_MAIN_MENU_SHOP_PRICE_LIST_TITLE_TEXT);
    MenuShopWinSP->draw_flags = 7;
    MenuShopWinSP->items = x1_MenuListGet(0);
    x1_WindowSPItemChange(MenuShopWinSP);
    x1_WindowSPSetSelect(MenuShopWinSP, &x1_MenuKeepSelect[type * MENU_KEEP_ENTRY_SIZE]);

    MenuShopWinSP->mode = 6;
    return x1_WindowSPSelect(MenuShopWinSP, 0);
}

/*
 * Item list window. State 0 hides it. State 2 slides it in for the item or
 * price list of the current state and out again when the shop leaves it.
 */
static void MenuShopList(TskObject *task, void *data) {
    struct MenuShopListDisplay *work = data;
    MenuShopWorkData *selection;
    short closeX;
    short secondTargetX;

    switch (task->state) {
    case 0:
        work->window.x = SHOP_LIST_HIDDEN_X;
        work->window.y = SHOP_LIST_Y;
        work->depth = SHOP_DEPTH_LIST;
        work->window.style = SHOP_DEPTH_LIST;
        work->window.draw_flags = 7;
        work->window.title = x1_menuShopBlankText;
        work->window.rows = 0xb;
        work->window.height = 0x10e;
        work->window.state = 0;
        work->window.items = 0;
        x1_WindowSPSet(&work->window);
        work->initialFlags[0] = 0;
        work->initialFlags[1] = 0;
        work->state = SHOP_LIST_CLOSED;
        work->active = 0;
        return;
    case 2:
        /* A draw run changes no state: it shows the slide of the pass and draws the list. */
        if (x1_StepDrawRun) {
            MenuShopSlideShown(&work->window.x);
            if (work->active != 0) {
                /* The list slides in from the left edge. */
                x1_frame_anchor_set(ZR_ANCHOR_LEFT);
                x1_WindowSPMain(&work->window);
                x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
            }
            break;
        }
        switch (work->state) {
        case SHOP_LIST_CLOSED:
            work->active = 0;
            work->state = SHOP_LIST_IDLE;
            /* fall through */
        case SHOP_LIST_IDLE:
            switch (MenuShopWork->state) {
            case SHOP_STATE_BUY_LIST:
            case SHOP_STATE_SELL_LIST: work->state = SHOP_LIST_ITEMS_OPEN; break;
            case SHOP_STATE_AGWS_BUY_LIST: work->state = SHOP_LIST_AGWS_OPEN; break;
            }
            break;
        case SHOP_LIST_ITEMS_OPEN:
            work->window.x = SHOP_LIST_ENTER_X;
            work->window.y = SHOP_LIST_Y;
            x1_MenuShopListChange00(0);
            work->window.state = 0x11;
            work->state = SHOP_LIST_ITEMS_SHOWN;
            work->active = 1;
            selection = MenuShopWork;
            work->category = selection->category;
            goto update_open_window;
        case SHOP_LIST_ITEMS_SHOWN:
            selection = MenuShopWork;
        update_open_window: {
            short targetX = SHOP_LIST_SHOWN_X;
            if (selection->state == SHOP_STATE_CONFIRM) {
                unsigned char category = selection->category;

                if (selection->mode == SHOP_MODE_BUY) {
                    if (category != SHOP_CAT_ITEM && category != SHOP_CAT_CARD && category != SHOP_CAT_AGWS)
                        targetX = SHOP_LIST_ENTER_X;
                } else if (category != SHOP_CAT_ITEM && category != SHOP_CAT_CARD && category != SHOP_CAT_CHAR_WEAPON &&
                           category != SHOP_CAT_AGWS_WEAPON) {
                    targetX = SHOP_LIST_ENTER_X;
                }
            }
            x1_MoveSlide(&work->window.x, &targetX, SHOP_SLIDE_RATE);
            selection = MenuShopWork;
            if (selection->state == SHOP_STATE_MODE_SELECT) {
                work->state = SHOP_LIST_CLOSING;
                selection = MenuShopWork;
            }
            if (work->category != selection->category)
                work->state = SHOP_LIST_ITEMS_OPEN;
            break;
        }
        case SHOP_LIST_CLOSING:
            closeX = -((unsigned short)work->window.width + 0x10);
            x1_MoveSlide(&work->window.x, &closeX, SHOP_SLIDE_RATE);
            if (MenuShopSlideLogical(&work->window.x) == closeX)
                work->state = SHOP_LIST_CLOSED;
            break;
        case SHOP_LIST_AGWS_OPEN:
            work->window.x = SHOP_LIST_ENTER_X;
            work->window.y = SHOP_LIST_Y;
            x1_MenuShopListChange01(0);
            work->window.state = 0x11;
            work->state = SHOP_LIST_AGWS_SHOWN;
            work->active = 1;
            /* fall through */
        case SHOP_LIST_AGWS_SHOWN:
            secondTargetX = SHOP_LIST_SHOWN_X;
            x1_MoveSlide(&work->window.x, &secondTargetX, SHOP_SLIDE_RATE);
            if (MenuShopWork->state == SHOP_STATE_AGWS_MENU)
                work->state = SHOP_LIST_CLOSING;
            break;
        }
        if (work->active != 0) {
            x1_frame_anchor_set(ZR_ANCHOR_LEFT);
            x1_WindowSPMain(&work->window);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        }
        break;
    }
}

/*
 * Party and equipment panels beside the item list: headers, party rosters and
 * the equipment total. State 0 sets up the panel objects; state 2 slides them
 * to match the current shop state and category.
 */
static void MenuShopEx(TskObject *task, void *data) {
    struct MenuShopExDisplay *work = data;
    MenuShopWorkData **shop = &MenuShopWork;
    short ribbonX[2];
    short rosterX[2];
    short ribbonY[2];
    short rosterY[2];
    short totalX[1];
    short totalY[1];
    int i;
    int j;

    switch (task->state) {
    case 0:
        work->depth = SHOP_DEPTH_TOP;
        for (i = 0; i < 2; i++) {
            x1_eRibbonSet(&work->headers[i].ribbon, 3);
            work->headers[i].ribbon.x = SHOP_PANEL_HIDDEN_X;
            work->headers[i].ribbon.y = 0;
            work->headers[i].ribbon.width = SHOP_PANEL_WIDTH;
            work->headers[i].ribbon.height = 0x18;
            work->headers[i].ribbon.x = 0x220;
            work->headers[i].ribbon.y = 0x53 + 0x20 * i;
            work->headers[i].ribbon.work = work->depth;
            x1_eTagFontSet(&work->headers[i].label, msg00_5_0036DB68[i]);
            work->headers[i].label.work = work->depth + 2;
            x1_eNumberSet(&work->headers[i].number, 0);
            work->headers[i].number.work = work->depth + 2;
        }
        for (i = 0; i < 2; i++) {
            x1_eRibbonSet(&work->parties[i].ribbon, 3);
            work->parties[i].ribbon.width = SHOP_PANEL_WIDTH;
            work->parties[i].ribbon.work = work->depth;
            work->parties[i].ribbon.x = 0x220;
            work->parties[i].ribbon.y = 0x93;
            x1_eTagFontSet(&work->parties[i].label, msg00_5_0036DB68[2]);
            work->parties[i].label.work = work->depth + 2;
        }
        work->parties[0].ribbon.height = 0x30;
        for (j = 0; j < (*shop)->partyCount; j++) {
            x1_eSpriteSet(&work->parties[0].sprites[j], x1_MenuFaceEpidGet((*shop)->partyIds[j], 1));
            work->parties[0].sprites[j].work = work->depth + 2;
        }
        work->parties[1].ribbon.height = 0x60;
        for (j = 0; j < (*shop)->unitCount; j++) {
            x1_eSpriteSet(&work->parties[1].sprites[j], x1_MenuFaceEpidGet((*shop)->unitIds[j], 1));
            work->parties[1].sprites[j].work = work->depth + 2;
        }
        x1_eRibbonSet(&work->equipment.ribbon, 3);
        work->equipment.ribbon.x = SHOP_PANEL_HIDDEN_X;
        work->equipment.ribbon.width = SHOP_PANEL_WIDTH;
        work->equipment.ribbon.work = work->depth;
        work->equipment.ribbon.height = 0x18;
        work->equipment.ribbon.y = 0x93;
        x1_eTagFontSet(&work->equipment.label, msg00_5_0036DB68[3]);
        work->equipment.label.work = work->depth + 2;
        x1_eNumberSet(&work->equipment.number, 0);
        work->equipment.number.work = work->depth + 2;
        work->slideFlags = 0;
        work->equipment.number.format = 0;
        work->flags = 0;
        work->equipment.number.x1_digits = 1;
        break;
    case 2:

        for (i = 0; i < 2; i++) {
            ribbonX[i] = SHOP_PANEL_HIDDEN_X;
            ribbonY[i] = 0x53 + 0x20 * i;
        }
        rosterY[0] = 0x93;
        rosterY[1] = 0x43;
        rosterX[0] = SHOP_PANEL_HIDDEN_X;
        rosterX[1] = SHOP_PANEL_HIDDEN_X;
        totalX[0] = SHOP_PANEL_HIDDEN_X;
        totalY[0] = 0xcb;

        /* Choose which panels slide in for the current shop state. A draw run
         * (main/step_loop.h) changes nothing and shows the slides of the pass. */
        switch (x1_StepDrawRun ? -1 : (*shop)->state) {
        case SHOP_STATE_BUY_LIST:
        case SHOP_STATE_SELL_LIST:
        case SHOP_STATE_RESULT:
            if ((unsigned char)((*shop)->stateFlags & SHOP_FLAG_STATE_ENTERED)) {
                if ((*shop)->mode == SHOP_MODE_BUY)
                    x1_eTagFontSet(&work->headers[0].label, msg00_5_0036DB68[0]);
                else
                    x1_eTagFontSet(&work->headers[0].label, msg00_5_0036DB68[4]);
                work->slideFlags |= 2;
            }
            for (i = 0; i < 2; i++) {
                ribbonX[i] = SHOP_PANEL_SHOWN_X;
                ribbonY[i] = 0x53 + 0x20 * i;
                if (work->slideFlags & 2) {
                    work->headers[i].ribbon.y = 0x53 + 0x20 * i;
                    work->slideFlags &= ~2;
                }
            }
            /* category - 1: 0..2 character gear, 3..5 A.G.W.S. gear, 6 A.G.W.S. */
            switch ((*shop)->category - 1) {
            case 0:
            case 1:
            case 2:
                work->equipment.ribbon.y = totalY[0] = 0xcb;
                totalX[0] = SHOP_PANEL_SHOWN_X;
                x1_eTagFontSet(&work->parties[0].label, msg00_5_0036DB68[2]);
                rosterX[0] = SHOP_PANEL_SHOWN_X;
                rosterY[0] = 0x93;
                work->parties[0].ribbon.y = 0x93;
                work->slideFlags |= 2;
                break;
            case 3:
            case 4:
            case 5:
                work->equipment.ribbon.y = totalY[0] = 0xfb;
                totalX[0] = SHOP_PANEL_SHOWN_X;
                x1_eTagFontSet(&work->parties[1].label, msg00_5_0036DB68[2]);
                rosterX[1] = SHOP_PANEL_SHOWN_X;
                rosterY[1] = 0x93;
                work->parties[1].ribbon.y = 0x93;
                work->slideFlags |= 2;
                break;
            case 6:
                ribbonX[0] = SHOP_PANEL_HIDDEN_X;
                ribbonX[1] = SHOP_PANEL_SHOWN_X;
                ribbonY[1] = 0x118;
                break;
            }
            break;
        case SHOP_STATE_QUANTITY:
        case SHOP_STATE_CONFIRM:
            switch ((*shop)->category - 1) {
            case 0:
            case 1:
            case 2:
                rosterX[0] = SHOP_PANEL_SHOWN_X;
                rosterY[0] = 0xf0;
                break;
            case 3:
            case 4:
            case 5:
                rosterX[1] = SHOP_PANEL_SHOWN_X;
                rosterY[1] = 0xe8;
                break;
            case 6:
                ribbonX[1] = SHOP_PANEL_SHOWN_X;
                ribbonY[1] = 0x118;
                break;
            }
            break;
        }

        /* The header, party and total panels slide in from the right edge. */
        x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
        for (i = 0; i < 2; i++) {
            x1_MoveSlide(&work->headers[i].ribbon.x, &ribbonX[i], SHOP_SLIDE_RATE);
            if (x1_StepDrawRun || MenuShopSlideLogical(&work->headers[i].ribbon.x) == ribbonX[i])
                x1_MoveSlide(&work->headers[i].ribbon.y, &ribbonY[i], SHOP_SLIDE_RATE);
            x1_eRibbonMain(&work->headers[i].ribbon);
            work->headers[i].number.x = work->headers[i].ribbon.x + 0x40;
            work->headers[i].number.y = work->headers[i].ribbon.y + 4;
            work->headers[i].number.format = 0;
            if (i == 0) {
                if ((*shop)->mode == SHOP_MODE_BUY) {
                    work->headers[i].number.x1_digits = 2;
                    if ((*shop)->listIndex >= 0)
                        work->headers[0].number.value = x1_MenuBoxChk(x1_MenuSortGet(0, (*shop)->listIndex));
                    else
                        work->headers[0].number.value = 0;
                } else {
                    work->headers[i].number.x1_digits = 6;
                    if ((*shop)->listIndex >= 0)
                        work->headers[0].number.value = x1_MenuBoxMoneyGet(x1_MenuSortGet(0, (*shop)->listIndex), 1);
                    else
                        work->headers[0].number.value = 0;
                }
            } else {
                work->headers[i].number.x1_digits = 9;
                if ((*shop)->listIndex >= 0)
                    work->headers[i].number.value = x1_dataMoneyBoxChk();
                else
                    work->headers[i].number.value = 0;
            }
            x1_eNumberMain(&work->headers[i].number);
            work->headers[i].label.x = work->headers[i].number.x - 8;
            work->headers[i].label.y = work->headers[i].ribbon.y + 4;
            x1_eTagFontMain(&work->headers[i].label);
        }

        for (i = 0; i < 2; i++) {
            x1_MoveSlide(&work->parties[i].ribbon.x, &rosterX[i], SHOP_SLIDE_RATE);
            if (x1_StepDrawRun || MenuShopSlideLogical(&work->parties[i].ribbon.x) == rosterX[i])
                x1_MoveSlide(&work->parties[i].ribbon.y, &rosterY[i], SHOP_SLIDE_RATE);
            x1_eRibbonMain(&work->parties[i].ribbon);
            if (i == 0) {
                for (j = 0; j < (*shop)->partyCount; j++) {
                    int usable;

                    usable = 0;
                    if ((*shop)->modelId != 0) {
                        switch (SHOP_ITEM_KIND((*shop)->itemId)) {
                        case ITEM_KIND_WEAPON:
                            if (x1_MenuWeaponEquipCheck((*shop)->partyIds[j], (*shop)->modelId))
                                usable = 1;
                            break;
                        case ITEM_KIND_ACCESSORY:
                            if (x1_MenuAccessoryEquipCheck((*shop)->partyIds[j], (*shop)->modelId, -1))
                                usable = 1;
                            break;
                        case ITEM_KIND_BULLET:
                            usable = x1_MenuWeaponEquipCheck(
                                         (*shop)->partyIds[j],
                                         ((BattleBulletPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAttGet)((*shop)->modelId))->weaponId) != 0;
                            break;
                        }
                    }
                    if (usable == 1) {
                        work->parties[i].sprites[j].color[2] = SHOP_SPRITE_LIT;
                        work->parties[i].sprites[j].color[1] = SHOP_SPRITE_LIT;
                        work->parties[i].sprites[j].color[0] = SHOP_SPRITE_LIT;
                    } else {
                        work->parties[i].sprites[j].color[2] = SHOP_SPRITE_DIM;
                        work->parties[i].sprites[j].color[1] = SHOP_SPRITE_DIM;
                        work->parties[i].sprites[j].color[0] = SHOP_SPRITE_DIM;
                    }
                    work->parties[i].sprites[j].x = work->parties[i].ribbon.x + (j % 4) * 20 + 0x40;
                    work->parties[i].sprites[j].y = work->parties[i].ribbon.y + (j / 4) * 24;
                    x1_eSpriteMain(&work->parties[i].sprites[j]);
                }
            } else {
                for (j = 0; j < (*shop)->unitCount; j++) {
                    int usable;

                    usable = 0;
                    if (!x1_StepDrawRun)
                        x1_eSpriteSet(&work->parties[i].sprites[j], x1_MenuFaceEpidGet((*shop)->unitIds[j], 1));
                    if ((*shop)->modelId != 0) {
                        switch (SHOP_ITEM_KIND((*shop)->itemId)) {
                        case ITEM_KIND_WEAPON:
                            if (x1_MenuWeaponEquipCheck((*shop)->unitIds[j], (*shop)->modelId))
                                usable = 1;
                            break;
                        case ITEM_KIND_ACCESSORY:
                            if (x1_MenuAccessoryEquipCheck((*shop)->unitIds[j], (*shop)->modelId, -1))
                                usable = 1;
                            break;
                        case ITEM_KIND_BULLET:
                            usable = x1_MenuWeaponEquipCheck(
                                         (*shop)->unitIds[j],
                                         ((BattleBulletPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAttGet)((*shop)->modelId))->weaponId) != 0;
                            break;
                        }
                    }
                    if (usable == 1) {
                        work->parties[i].sprites[j].color[2] = SHOP_SPRITE_LIT;
                        work->parties[i].sprites[j].color[1] = SHOP_SPRITE_LIT;
                        work->parties[i].sprites[j].color[0] = SHOP_SPRITE_LIT;
                    } else {
                        work->parties[i].sprites[j].color[2] = SHOP_SPRITE_DIM;
                        work->parties[i].sprites[j].color[1] = SHOP_SPRITE_DIM;
                        work->parties[i].sprites[j].color[0] = SHOP_SPRITE_DIM;
                    }
                    work->parties[i].sprites[j].x = work->parties[i].ribbon.x + (j & 1) * 64 + 0x40;
                    work->parties[i].sprites[j].work = work->parties[i].ribbon.work + 2;
                    work->parties[i].sprites[j].y = work->parties[i].ribbon.y + (j / 2) * 32;
                    x1_eSpriteMain(&work->parties[i].sprites[j]);
                }
            }
            /* Place the label relative to the ribbon rather than sprites[0].x, which stays 0
             * when unitCount (or partyCount) is 0 and would float "Target" onto the left side
             * of a widescreen viewport under ZR_ANCHOR_RIGHT. */
            work->parties[i].label.x = work->parties[i].ribbon.x + 0x38;
            work->parties[i].label.y = work->parties[i].ribbon.y + i * 28 + 16;
            x1_eTagFontMain(&work->parties[i].label);
        }
        x1_MoveSlide(&work->equipment.ribbon.x, &totalX[0], SHOP_SLIDE_RATE);
        if (x1_StepDrawRun || MenuShopSlideLogical(&work->equipment.ribbon.x) == totalX[0])
            x1_MoveSlide(&work->equipment.ribbon.y, &totalY[0], SHOP_SLIDE_RATE);
        x1_eRibbonMain(&work->equipment.ribbon);
        work->equipment.number.x = work->equipment.ribbon.x + 0x40;
        work->equipment.number.y = work->equipment.ribbon.y + 4;
        work->equipment.number.value = (*shop)->canEquip;
        x1_eNumberMain(&work->equipment.number);
        work->equipment.label.x = work->equipment.number.x - 8;
        work->equipment.label.y = work->equipment.ribbon.y + 4;
        x1_eTagFontMain(&work->equipment.label);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/*
 * Sale panel with the quantity and money of a purchase or sale. State 0 sets
 * up the window; state 2 slides it in for the quantity and confirm states and
 * updates its numbers.
 */
static void MenuShopSeisan(TskObject *task, void *data) {
    struct MenuShopSalePanel *work = data;
    short targetX[1];
    int i;

    switch (task->state) {
    case 0:
        work->depth = SHOP_DEPTH_TOP;
        x1_WindowDXSet(&work->window);
        work->window.x = SHOP_PANEL_HIDDEN_X;
        work->window.style = work->depth;
        work->window.y = 0x50;
        work->window.width = 0xc0;
        work->window.height = 0x98;
        work->window.tag_id = msg00_6[0];
        work->window.state = WINDOW_STATE_OPEN_REQUEST;
        x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        work->window.state = WINDOW_STATE_OPEN;
        for (i = 0; i < 4; i++) {
            x1_eTagFontSet(&work->labels[i], msg01_7[i]);
            work->labels[i].work = work->depth + 2;
        }
        for (i = 0; i < 6; i++) {
            x1_eNumberSet(&work->numbers[i], 0);
            work->numbers[i].work = work->depth + 2;
        }
        for (i = 0; i < 2; i++) {
            x1_eSpriteSet(&work->sprites[i], i + 0x705);
            work->sprites[i].work = work->depth + 2;
        }
        for (i = 0; i < 2; i++) {
            work->quantityDivider[i].red = work->quantityDivider[i].green = work->quantityDivider[i].blue = -0x60;
            work->quantityDivider[i].alpha = -0x80;
            work->quantityDivider[i].work = work->depth + 2;
        }
        work->quantityDivider[2].work = 0;
        for (i = 0; i < 2; i++) {
            work->moneyDivider[i].red = work->moneyDivider[i].green = work->moneyDivider[i].blue = -0x60;
            work->moneyDivider[i].alpha = -0x80;
            work->moneyDivider[i].work = work->depth + 2;
        }
        work->moneyDivider[2].work = 0;
        x1_eRibbonSet(&work->ribbon, 0);
        {
            int cellIndex;
            for (cellIndex = 0; cellIndex < 6; cellIndex++) {
                if (cellIndex < 4) {
                    work->ribbon.points[cellIndex].red = 0x20;
                    work->ribbon.points[cellIndex].green = 0x34;
                    work->ribbon.points[cellIndex].blue = 0x34;
                } else {
                    work->ribbon.points[cellIndex].blue = 0;
                    work->ribbon.points[cellIndex].green = 0;
                    work->ribbon.points[cellIndex].red = 0;
                }
                if ((unsigned int)(cellIndex - 2) < 2)
                    work->ribbon.points[cellIndex].alpha = 0x20;
                else
                    work->ribbon.points[cellIndex].alpha = 0;
            }
        }
        work->flags = 0;
        work->selectionFlags = 0;
        break;
    case 2:
        targetX[0] = SHOP_PANEL_HIDDEN_X;
        if (MenuShopWork->state == SHOP_STATE_QUANTITY || MenuShopWork->state == SHOP_STATE_CONFIRM)
            targetX[0] = SHOP_PANEL_SHOWN_X;
        x1_MoveSlide(&work->window.x, targetX, SHOP_SLIDE_RATE);
        /* The sale panel slides in from the right edge. */
        x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
        work->window.title_font.render.text = msg00_6[MenuShopWork->mode & 1];
        x1_WindowDXMain(&work->window);
        for (i = 0; i < 4; i++) {
            work->labels[i].x = (unsigned short)work->window.x + 0x43;
            work->labels[i].y = (unsigned short)work->window.y + ((i % 2) * 0x30 + (i / 2) * 0x4c) + 4;
            x1_eTagFontMain(&work->labels[i]);
        }
        for (i = 0; i < 2; i++) {
            if (MenuShopWork->mode == SHOP_MODE_BUY)
                work->sprites[i].spriteId = i + 0x705;
            else
                work->sprites[i].spriteId = 0x706 - i;
            work->sprites[i].x = (unsigned short)work->window.x + 0x39;
            work->sprites[i].y = (unsigned short)work->window.y + i * 0x4c + 0x1c;
            x1_eSpriteMain(&work->sprites[i]);
        }
        work->ribbon.x = (unsigned short)work->window.x + 0x37;
        work->ribbon.y = (unsigned short)work->window.y + 0x1c;
        work->ribbon.width = 0x2c;
        work->ribbon.height = 0x10;
        work->ribbon.work = work->depth + 1;
        for (i = 0; i < 6; i++)
            x1_eRibbonMain(&work->ribbon);
        /* Fill the quantity and money numbers for the selected item. */
        {
            MenuShopWorkData *selection = MenuShopWork;
            if (selection->listIndex >= 0) {
                unsigned char quantityLimit;
                signed char quantity;
                int unitPrice;
                work->numbers[0].x1_digits = work->numbers[1].x1_digits = work->numbers[2].x1_digits = 2;
                work->numbers[3].x1_digits = work->numbers[4].x1_digits = work->numbers[5].x1_digits = 9;
                quantityLimit = MenuShopWork->quantityLimit;
                work->numbers[0].value = quantityLimit;
                quantity = MenuShopWork->quantity;
                work->numbers[1].value = quantity;
                if (MenuShopWork->mode == SHOP_MODE_BUY) {
                    work->numbers[2].value = quantityLimit + quantity;
                    work->numbers[3].value = MenuShopWork->availableMoney;
                    unitPrice = x1_MenuBoxMoneyGet(x1_MenuSortGet(0, MenuShopWork->listIndex), 0);
                    selection = MenuShopWork;
                    work->numbers[4].value = unitPrice * selection->quantity;
                    work->numbers[5].value = (int)selection->availableMoney - work->numbers[4].value;
                } else {
                    work->numbers[2].value = quantityLimit - quantity;
                    work->numbers[3].value = MenuShopWork->availableMoney;
                    unitPrice = x1_MenuBoxMoneyGet(x1_MenuSortGet(0, MenuShopWork->listIndex), 1);
                    selection = MenuShopWork;
                    work->numbers[4].value = unitPrice * selection->quantity;
                    work->numbers[5].value = (int)selection->availableMoney + work->numbers[4].value;
                }
            }
            i = 0;
            if (selection->listIndex >= 0) {
                do {
                    work->numbers[i].x = (unsigned short)work->window.x + 0x47;
                    work->numbers[i].y = (unsigned short)work->window.y + ((i % 3) * 0x18 + (i / 3) * 0x4c) + 4;
                    work->numbers[i].format = 0;
                    x1_eNumberMain(&work->numbers[i]);
                    if (++i >= 6)
                        break;
                } while (MenuShopWork->listIndex >= 0);
            }
        }
        work->quantityDivider[0].x = (unsigned short)work->window.x + 0x1a;
        work->quantityDivider[1].x = (unsigned short)work->window.x + 0x5d;
        work->quantityDivider[1].y = (unsigned short)work->window.y + 0x30;
        work->quantityDivider[0].y = (unsigned short)work->window.y + 0x30;
        work->moneyDivider[0].x = (unsigned short)work->window.x + 0x14;
        work->moneyDivider[1].x = (unsigned short)work->window.x + 0xaa;
        work->moneyDivider[1].y = (unsigned short)work->window.y + 0x7c;
        work->moneyDivider[0].y = (unsigned short)work->window.y + 0x7c;
        x1_endPrintExtFunc(work->depth, END_PRINT_CMD_LINE, work->quantityDivider);
        x1_endPrintExtFunc(work->depth, END_PRINT_CMD_LINE, work->moneyDivider);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/*
 * Price popup for the FHP restoration and the A.G.W.S. purchase. State 0 sets
 * up the window; state 2 slides it in and out with the shop state and shows
 * the price of the step.
 */
static void MenuShopSeisan02(TskObject *task, void *data) {
    MenuShopSeisan02Work *work = data;
    int i;
    short slideTarget48;
    short slideTargetBack;
    short slideTarget288;
    short slideTarget528;

    switch (task->state) {
    case 0:
        work->depth = SHOP_DEPTH_TOP;
        x1_WindowDXSet(&work->window);
        work->window.x = SHOP_PANEL_HIDDEN_X;
        work->window.y = 80;
        work->window.style = work->depth;
        work->window.width = 208;
        work->window.height = 80;
        work->window.tag_id = x1_text(X1_TEXT_MAIN_MENU_SHOP_PAY_TEXT);
        work->window.state = WINDOW_STATE_OPEN_REQUEST;
        x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        work->window.state = WINDOW_STATE_OPEN;
        for (i = 0; i < 2; i++) {
            x1_eTagFontSet(&work->tags[i], msg01_8_0036DBA0[i]);
            work->tags[i].work = work->depth + 2;
        }
        for (i = 0; i < 3; i++) {
            x1_eNumberSet(&work->numbers[i], 0);
            work->numbers[i].work = work->depth + 2;
        }
        x1_eSpriteSet(&work->sprite, 1798);
        work->sprite.work = work->depth + 2;
        for (i = 0; i < 2; i++) {
            work->points[i].red = -96;
            work->points[i].green = -96;
            work->points[i].blue = -96;
            work->points[i].alpha = -128;
            work->points[i].work = work->depth + 2;
        }
        work->points[2].work = 0;
        work->unmodeled_03 = 0;
        work->state = 0;
        break;
    case 2:
        /* Open, slide and close the popup for the restore or the buy step. A draw run
         * (main/step_loop.h) changes no state and shows the slide of the pass. */
        switch (x1_StepDrawRun ? -1 : work->state) {
        case SHOP_PAY_CLOSED:
            work->flag = 0;
            work->state = SHOP_PAY_IDLE;
            /* fall through */
        case SHOP_PAY_IDLE:
            switch (MenuShopWork->state) {
            case SHOP_STATE_RESTORE_UNIT: work->state = SHOP_PAY_RESTORE_OPEN; break;
            case SHOP_STATE_AGWS_BUY_CONFIRM: work->state = SHOP_PAY_BUY_OPEN; break;
            }
            break;
        case SHOP_PAY_RESTORE_OPEN:
            work->window.x = -224;
            work->window.y = 80;
            work->state = SHOP_PAY_RESTORE_SHOWN;
            work->kind = SHOP_PAY_KIND_RESTORE;
            work->flag = 1;
            /* fall through */
        case SHOP_PAY_RESTORE_SHOWN:
            slideTarget48 = 48;
            x1_MoveSlide(&work->window.x, &slideTarget48, SHOP_SLIDE_RATE);
            if (MenuShopWork->state == SHOP_STATE_AGWS_MENU)
                work->state = SHOP_PAY_RESTORE_CLOSING;
            break;
        case SHOP_PAY_RESTORE_CLOSING:
            slideTargetBack = -224;
            x1_MoveSlide(&work->window.x, &slideTargetBack, SHOP_SLIDE_RATE);
            if (MenuShopSlideLogical(&work->window.x) == slideTargetBack)
                work->state = SHOP_PAY_CLOSED;
            break;
        case SHOP_PAY_BUY_OPEN:
            work->window.x = SHOP_PANEL_HIDDEN_X;
            work->window.y = 64;
            work->kind = SHOP_PAY_KIND_BUY;
            work->state = SHOP_PAY_BUY_SHOWN;
            work->flag = 1;
            /* fall through */
        case SHOP_PAY_BUY_SHOWN:
            slideTarget288 = 288;
            x1_MoveSlide(&work->window.x, &slideTarget288, SHOP_SLIDE_RATE);
            switch (MenuShopWork->state) {
            case SHOP_STATE_AGWS_MENU:
            case SHOP_STATE_AGWS_BUY_LIST:
            case SHOP_STATE_AGWS_BUY_UNIT: work->state = SHOP_PAY_BUY_CLOSING; break;
            }
            break;
        case SHOP_PAY_BUY_CLOSING:
            slideTarget528 = SHOP_PANEL_HIDDEN_X;
            x1_MoveSlide(&work->window.x, &slideTarget528, SHOP_SLIDE_RATE);
            if (MenuShopSlideLogical(&work->window.x) == slideTarget528)
                work->state = SHOP_PAY_CLOSED;
            break;
        }
        if (x1_StepDrawRun)
            MenuShopSlideShown(&work->window.x);

        if (!work->flag)
            return;
        /* The restore popup slides in from the left edge and the purchase popup from the right edge. */
        x1_frame_anchor_set(work->kind == SHOP_PAY_KIND_RESTORE ? ZR_ANCHOR_LEFT : ZR_ANCHOR_RIGHT);
        x1_WindowDXMain(&work->window);
        for (i = 0; i < 2; i++) {
            work->tags[i].x = work->window.x + 75;
            work->tags[i].y = work->window.y + (48 * (i % 2) + 76 * (i / 2)) + 7;
            x1_eTagFontMain(&work->tags[i]);
        }
        i = 1;
        work->sprite.x = work->window.x + 65;
        work->sprite.y = work->window.y + 31;
        x1_eSpriteMain(&work->sprite);
        work->numbers[0].value = x1_dataMoneyBoxChk();
        if (work->kind == i) {
            work->numbers[1].value = SHOP_RESTORE_COST;
        } else {
            int item;

            if (MenuShopWork->sort_mode_selector != 0)
                item = ITEM_KEY_FRAME + (unsigned short)MenuShopWork->equipmentId;
            else
                item = ITEM_KEY_ENGINE + (unsigned short)MenuShopWork->equipmentId;
            work->numbers[1].value = x1_MenuBoxMoneyGet(item, 0);
        }
        work->numbers[2].value = work->numbers[0].value - work->numbers[1].value;
        for (i = 0; i < 3; i++) {
            work->numbers[i].x1_digits = 9;
            work->numbers[i].x = work->window.x + 83;
            work->numbers[i].y = work->window.y + 24 * i + 7;
            work->numbers[i].format = 0;
            x1_eNumberMain(&work->numbers[i]);
        }
        work->points[0].x = work->window.x + 28;
        work->points[1].x = work->window.x + 181;
        work->points[1].y = work->window.y + 51;
        work->points[0].y = work->window.y + 51;
        x1_endPrintExtFunc(work->depth, END_PRINT_CMD_LINE, &work->points[0]);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/*
 * A.G.W.S. target panel for the restore and buy steps: the unit portraits, the
 * cursor and the slide. State 0 sets up the panel; state 2 slides it and marks
 * the units that cannot take the selected part.
 */
static void MenuShopEx02(TskObject *task, void *data) {
    struct MenuShopUnitPanel *work = data;
    short openX;
    short closeX;
    int i;

    switch (task->state) {
    case 0: {
        short *unitIds;
        work->depth = SHOP_DEPTH_LIST;
        x1_eRibbonSet(&work->ribbon, 3);
        work->ribbon.x = SHOP_PANEL_HIDDEN_X;
        work->ribbon.y = 0x40;
        work->ribbon.work = work->depth;
        work->ribbon.width = SHOP_PANEL_WIDTH;
        work->ribbon.height = 0x90;
        x1_eTagFontSet(&work->label, x1_text(X1_TEXT_MAIN_MENU_SHOP_TARGET_TAG_TEXT));
        work->label.work = work->depth + 2;
        for (i = 0; i < MenuShopWork->unitCount; i++) {
            unitIds = MenuShopWork->unitIds;
            x1_eSpriteSet(&work->portraits[i], x1_MenuFaceEpidGet(unitIds[i], 0));
            work->portraits[i].work = work->depth + 2;
        }
        x1_eCursolSet(&work->cursor, 0);
        work->cursor.work = work->depth + 4;
        work->cursor.state = 0;
        work->active = work->flags = work->selectionFlags = 0;
        work->state = 0;
        return;
    }
    case 2:
        /* A draw run (main/step_loop.h) changes no state and shows the slide of the pass. */
        switch (x1_StepDrawRun ? -1 : work->state) {
        case SHOP_UNITS_CLOSED:
            work->active = 0;
            work->state = SHOP_UNITS_IDLE;
            /* fall through */
        case SHOP_UNITS_IDLE:
            switch (MenuShopWork->state) {
            case SHOP_STATE_AGWS_BUY_LIST:
            case SHOP_STATE_AGWS_BUY_UNIT: work->state = SHOP_UNITS_BUY_OPEN; break;
            case SHOP_STATE_RESTORE_UNIT: work->state = SHOP_UNITS_RESTORE_OPEN; break;
            }
            break;
        case SHOP_UNITS_RESTORE_OPEN:
        case SHOP_UNITS_BUY_OPEN:
            work->ribbon.x = SHOP_PANEL_HIDDEN_X;
            work->active = 1;
            if (work->state == SHOP_UNITS_RESTORE_OPEN) {
                work->state = SHOP_UNITS_RESTORE_SHOWN;
                work->cursor.state = 0x20;
            } else {
                work->state = SHOP_UNITS_BUY_SHOWN;
            }
            /* fall through */
        case SHOP_UNITS_RESTORE_SHOWN:
        case SHOP_UNITS_BUY_SHOWN: {
            unsigned char shopState;
            openX = SHOP_PANEL_SHOWN_X;
            x1_MoveSlide(&work->ribbon.x, &openX, SHOP_SLIDE_RATE);
            shopState = MenuShopWork->state;
            if (shopState == SHOP_STATE_AGWS_MENU) {
                work->state = SHOP_UNITS_CLOSING;
            }
            if (MenuShopWork->state == SHOP_STATE_AGWS_BUY_CONFIRM) {
                work->state = SHOP_UNITS_CLOSING;
            }
            if (work->state == SHOP_UNITS_BUY_SHOWN) {
                for (i = 0; i < MenuShopWork->unitCount; i++) {
                    int canEquip = 0;
                    short *unitIds = MenuShopWork->unitIds;
                    x1_eSpriteSet(&work->portraits[i], x1_MenuFaceEpidGet(unitIds[i], 0));
                    if (MenuShopWork->sort_mode_selector != 0) {
                        short *currentIds = MenuShopWork->unitIds;
                        if (x1_MenuFrameEquipCheck(currentIds[i], MenuShopWork->equipmentId) != 0)
                            canEquip = 1;
                    } else {
                        short *currentIds = MenuShopWork->unitIds;
                        canEquip = x1_MenuEngineEquipCheck(currentIds[i], MenuShopWork->equipmentId) != 0;
                    }
                    if (canEquip == 0) {
                        work->portraits[i].color[2] = SHOP_SPRITE_DIM;
                        work->portraits[i].color[1] = SHOP_SPRITE_DIM;
                        work->portraits[i].color[0] = SHOP_SPRITE_DIM;
                    } else {
                        work->portraits[i].color[2] = -0x80;
                        work->portraits[i].color[1] = -0x80;
                        work->portraits[i].color[0] = -0x80;
                    }
                }
                if (MenuShopWork->state == SHOP_STATE_AGWS_BUY_UNIT && work->cursor.state == 0)
                    work->cursor.state = 0x20;
                if (MenuShopWork->state == SHOP_STATE_AGWS_BUY_LIST)
                    work->cursor.state = 0;
            } else {
                for (i = 0; i < MenuShopWork->unitCount; i++) {
                    short *unitIds = MenuShopWork->unitIds;
                    x1_eSpriteSet(&work->portraits[i], x1_MenuFaceEpidGet(unitIds[i], 0));
                    unitIds = MenuShopWork->unitIds;
                    if (x1_MenuCharHpCheck(unitIds[i]) != 0) {
                        work->portraits[i].color[2] = SHOP_SPRITE_DIM;
                        work->portraits[i].color[1] = SHOP_SPRITE_DIM;
                        work->portraits[i].color[0] = SHOP_SPRITE_DIM;
                    } else {
                        work->portraits[i].color[2] = -0x80;
                        work->portraits[i].color[1] = -0x80;
                        work->portraits[i].color[0] = -0x80;
                    }
                }
            }
            break;
        }
        case SHOP_UNITS_CLOSING:
            closeX = SHOP_PANEL_HIDDEN_X;
            x1_MoveSlide(&work->ribbon.x, &closeX, SHOP_SLIDE_RATE);
            if (MenuShopSlideLogical(&work->ribbon.x) == closeX)
                work->state = SHOP_UNITS_CLOSED;
            work->cursor.state = 0;
            break;
        }
        if (x1_StepDrawRun)
            MenuShopSlideShown(&work->ribbon.x);
        if (work->active != 0) {
            /* The target panel slides in from the right edge. */
            x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
            x1_eRibbonMain(&work->ribbon);
            work->label.x = work->ribbon.x + 8;
            work->label.y = work->ribbon.y + 0x44;
            x1_eTagFontMain(&work->label);
            for (i = 0; i < MenuShopWork->unitCount; i++) {
                work->portraits[i].x = work->ribbon.x + (i & 1) * 0x40 + 0x40;
                work->portraits[i].y = work->ribbon.y + (i / 2) * 0x30;
                work->portraits[i].work = work->depth + 2;
                x1_eSpriteMain(&work->portraits[i]);
            }
            work->cursor.x = work->ribbon.x + ((unsigned char)MenuShopWork->unitSelection & 1) * 0x40 + 0x40;
            work->cursor.y = work->ribbon.y + (MenuShopWork->unitSelection / 2) * 0x30 + 0x10;
            work->cursor.work = work->depth + 4;
            x1_eCursolMain(&work->cursor);
            x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        }
        break;
    }
}

/*
 * Icon strip of the categories along the top of the shop. State 0 creates the
 * sprites; state 2 slides and lifts them according to the shop state.
 */
static void MenuShopIcon(TskObject *task, void *data) {
    struct MenuShopIconDisplay *work = data;
    float shownSlide;
    float shownScale;
    int i;

    switch (task->state) {
    case 0: {
        struct MenuShopIconIds spriteIds = x1_menuShopIconSpriteTable;
        work->depth = SHOP_DEPTH_TOP;
        for (i = 0; i < SHOP_ICON_COUNT; i++) {
            x1_eSpriteSet(&work->sprites[i], spriteIds.ids[i]);
            work->sprites[i].work = work->depth;
        }
    }
        {
            short topY = 12;
            for (i = 1; i >= 0; i--)
                work->sprites[i].y = topY;
        }
        for (i = SHOP_ICON_CATEGORY_FIRST; i < SHOP_ICON_COUNT; i++) {
            work->sprites[i].y = 12;
            if (((MenuShopWork->categoryMask >> (i - SHOP_ICON_CATEGORY_FIRST)) & 1) == 0) {
                work->sprites[i].color[2] = SHOP_SPRITE_DIM;
                work->sprites[i].color[1] = SHOP_SPRITE_DIM;
                work->sprites[i].color[0] = SHOP_SPRITE_DIM;
            }
        }
        work->active = 1;
        work->slide = SHOP_ICON_SLIDE_MAX;
        work->scale = 1.0f;
        work->animation = 0;
        work->phase = 0;
        for (i = 0; i < SHOP_CAT_COUNT; i++)
            work->categoryLift[i] = 0;
        work->state = 2;
        return;
    case 2:
        /* A pass moves the strip by a step and keeps the values it had, and a draw run leaves
         * them as they are. The picture shows them where it has reached between the two
         * (main/step_loop.h). */
        if (!x1_StepDrawRun) {
            MenuShopIconFrom.slide = work->slide;
            MenuShopIconFrom.scale = work->scale;
            for (i = 0; i < SHOP_CAT_COUNT; i++)
                MenuShopIconFrom.categoryLift[i] = work->categoryLift[i];
            switch (MenuShopWork->state) {
            case SHOP_STATE_MODE_SELECT:
                if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
                    for (i = SHOP_ICON_CATEGORY_FIRST; i < SHOP_ICON_COUNT; i++) {
                        work->sprites[i].color[2] = -0x80;
                        work->sprites[i].color[1] = -0x80;
                        work->sprites[i].color[0] = -0x80;
                    }
                }
                if (work->slide != 0)
                    work->slide--;
                if (work->scale != 1.0f)
                    work->scale = ZGS_DOUBLE_TO_FLOAT(work->scale + 0.2);
                break;
            case SHOP_STATE_QUANTITY:
            case SHOP_STATE_RESULT:
            case SHOP_STATE_CONFIRM:
            case SHOP_STATE_BUY_LIST:
            case SHOP_STATE_SELL_LIST:
                if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
                    for (i = SHOP_ICON_CATEGORY_FIRST; i < SHOP_ICON_COUNT; i++) {
                        if (((MenuShopWork->categoryMask >> (i - SHOP_ICON_CATEGORY_FIRST)) & 1) == 0) {
                            work->sprites[i].color[2] = SHOP_SPRITE_DIM;
                            work->sprites[i].color[1] = SHOP_SPRITE_DIM;
                            work->sprites[i].color[0] = SHOP_SPRITE_DIM;
                        } else {
                            work->sprites[i].color[2] = -0x80;
                            work->sprites[i].color[1] = -0x80;
                            work->sprites[i].color[0] = -0x80;
                        }
                    }
                }
                if (work->slide != 0)
                    work->slide--;
                work->scale += x1_menuShopIconScaleGrowStep;
                if (work->scale > 1.0f)
                    work->scale = 1.0f;
                break;
            case SHOP_STATE_EXIT:
                work->active = 0;
                /* fall through */
            case SHOP_STATE_END:
                if (work->slide != SHOP_ICON_SLIDE_MAX)
                    work->slide++;
                break;
            default:
                if (work->slide != 0)
                    work->slide--;
                work->scale -= x1_menuShopIconScaleShrinkStep;
                if (work->scale < 0.0f)
                    work->scale = 0.0f;
                break;
            }
            for (i = 0; i < SHOP_CAT_COUNT; i++) {
                if (i == MenuShopWork->category) {
                    unsigned char state = MenuShopWork->state;
                    if (state != SHOP_STATE_MODE_SELECT && state != SHOP_STATE_EXIT &&
                        (state >> 4) != SHOP_STATE_GROUP_AGWS_MENU && (state >> 4) != SHOP_STATE_GROUP_AGWS_BUY) {
                        if (work->categoryLift[i] != SHOP_ICON_LIFT_MAX)
                            work->categoryLift[i]++;
                        continue;
                    }
                }
                if (work->categoryLift[i] != 0)
                    work->categoryLift[i]--;
            }
            work->phase++;
        }
        shownSlide = x1_StepBetweenF((float)MenuShopIconFrom.slide, (float)work->slide, x1_StepDrawReached);
        shownScale = x1_StepBetweenF(MenuShopIconFrom.scale, work->scale, x1_StepDrawReached);
        {
            for (i = 0; i < 2; i++) {
                float cosine;
                float alpha;
                work->sprites[i].x = 0x102 + i * 0xdd;
                cosine = x1_xglCos((float)i * 3.1415927f);
                work->sprites[i].x = (int)((float)work->sprites[i].x + cosine * -(shownSlide * 2.0f));
                work->sprites[i].y = 14;
                alpha = (128.0f - shownSlide * 0.0625f * 128.0f) * shownScale;
                work->sprites[i].color[3] = (signed char)(int)alpha;
            }
        }
        {
            for (i = SHOP_ICON_CATEGORY_FIRST; i < SHOP_ICON_COUNT; i++) {
                float alpha;
                work->sprites[i].x = 0x121 + (i - SHOP_ICON_CATEGORY_FIRST) * SHOP_ICON_SPACING;
                work->sprites[i].x =
                    (int)((float)work->sprites[i].x +
                          x1_xglCos((float)(i - SHOP_ICON_CATEGORY_FIRST) * 0.448798954f) * -(shownSlide * 2.0f));
                work->sprites[i].y = x1_StepBetween(MenuShopIconFrom.categoryLift[i - SHOP_ICON_CATEGORY_FIRST],
                                                    work->categoryLift[i - SHOP_ICON_CATEGORY_FIRST],
                                                    x1_StepDrawReached) +
                                            12;
                alpha = (128.0f - shownSlide * 0.0625f * 128.0f) * shownScale;
                work->sprites[i].color[3] = (signed char)(int)alpha;
            }
        }
        /* The icon strip lies in the right half along the top, with its fade in from the edge. */
        x1_frame_anchor_set(ZR_ANCHOR_RIGHT);
        for (i = 0; i < SHOP_ICON_COUNT; i++)
            x1_eSpriteMain(&work->sprites[i]);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/*
 * Fills MenuShopPara with the stat change from equipping `item`. Modes 0 and 1
 * put it in the accessory slot, mode 2 in the attachment slot. The unit record
 * is restored afterwards.
 */
void x1_MenuShopParaSet2(int item, int mode) {
    int attack[4];
    int defense[4];
    unsigned char savedUnit[CALC_UNIT_RECORD_SIZE];
    CalcUnitParam previous;
    CalcUnitParam *unit;
    CalcUnitParam *calculated;
    int i;

    /* The comparison is made on unit 3 with nothing equipped. The origin record and the
     * recalculated copy are the CALC_UNIT_RECORD_SIZE bytes of the original record, so only
     * those bytes are saved and copied. */
    unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(3);
    memcpy(savedUnit, unit, CALC_UNIT_RECORD_SIZE);
    for (i = 0; i < 3; i++) {
        unit->weaponId[i] = unit->accessoryId[i] = unit->attachmentId[i] = 0;
    }
    memcpy(&previous, X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(3, attack, defense), CALC_UNIT_RECORD_SIZE);
    previous.baseAtk += (unsigned short)attack[0];
    previous.phyDefense += (unsigned short)defense[0];
    previous.magDefense += (unsigned short)defense[1];

    /* Modes 0 (weapon) and 1 (accessory) both use the first accessory slot, as the original does. */
    switch (mode) {
    case 0: unit->accessoryId[0] = item; break;
    case 1: unit->accessoryId[0] = item; break;
    case 2: unit->attachmentId[0] = item; break;
    }

    calculated = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(3, attack, defense);
    calculated->baseAtk += (unsigned short)attack[0];
    calculated->phyDefense += (unsigned short)defense[0];
    calculated->magDefense += (unsigned short)defense[1];
    x1_MenuShopPara.value[0] = (unsigned short)calculated->baseAtk - (unsigned short)previous.baseAtk;
    x1_MenuShopPara.value[1] = (unsigned short)calculated->phyDefense - (unsigned short)previous.phyDefense;
    x1_MenuShopPara.value[2] = (unsigned short)calculated->magAttack - (unsigned short)previous.magAttack;
    x1_MenuShopPara.value[3] = (unsigned short)calculated->magDefense - (unsigned short)previous.magDefense;
    x1_MenuShopPara.value[4] = calculated->hitStat - previous.hitStat;
    x1_MenuShopPara.value[5] = calculated->evadeStat - previous.evadeStat;
    x1_MenuShopPara.value[6] = calculated->agility - previous.agility;
    memcpy(unit, savedUnit, CALC_UNIT_RECORD_SIZE);
}

/*
 * Fills the stat comparison rows (MenuShopPara, and MenuShopPara2 for the
 * restore mode) for the SHOP_PARA_* `mode`.
 */
void x1_MenuShopParaSet(unsigned int mode) {
    int attack[4];
    int defense[4];
    BattleFramePriceRecord *frame;
    BattleEnginePriceRecord *engine;
    CalcUnitParam *calculated;
    CalcUnitParam *unit;
    MenuShopWorkData *selection;
    WpnRecord *weapon;
    BattleAccessoryPriceRecord *accessory;
    short oldEquipment;
    int i;

    memset(&x1_MenuShopPara, 0, sizeof(x1_MenuShopPara));
    memset(&x1_MenuShopPara2, 0, sizeof(x1_MenuShopPara2));
    switch (mode) {
    case SHOP_PARA_FRAME:
        if (MenuShopWork->equipmentId != 0) {
            frame = (BattleFramePriceRecord *)X1_OVERLAY_CALL(1, x1_dataFrmGet)(MenuShopWork->equipmentId);
            x1_MenuShopPara.value[0] = frame->frameHp;
            x1_MenuShopPara.value[2] = frame->physicalArmor;
            x1_MenuShopPara.value[3] = frame->etherArmor;
            x1_MenuShopPara.value[4] = frame->agility;
        }
        break;
    case SHOP_PARA_ENGINE:
        if (MenuShopWork->equipmentId != 0) {
            engine = (BattleEnginePriceRecord *)X1_OVERLAY_CALL(1, x1_dataEngGet)(MenuShopWork->equipmentId);
            x1_MenuShopPara.value[1] = engine->drivePower;
        }
        break;
    case SHOP_PARA_RESTORE:
        if (MenuShopWork->unitId != 0) {
            calculated = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(MenuShopWork->unitId, attack, defense);
            x1_MenuAgwsParaSet(MenuShopWork->unitId, 0);
            for (i = 0; i < 6; i++) {
                x1_MenuShopPara.value[i] = x1_MenuAgwsPara.value[i];
                x1_MenuShopPara2.value[i] = x1_MenuAgwsPara.value[i];
            }
            x1_MenuShopPara.value[0] = calculated->currentHp;
        }
        break;
    case SHOP_PARA_FRAME_FIT:
    case SHOP_PARA_ENGINE_FIT:
        unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(MenuShopWork->unitId);
        x1_MenuAgwsParaSet(MenuShopWork->unitId, 10);
        for (i = 0; i < 6; i++)
            x1_MenuShopPara.value[i] = x1_MenuAgwsPara.value[i];
        if (mode == SHOP_PARA_FRAME_FIT) {
            if (x1_MenuFrameEquipCheck(MenuShopWork->unitId, MenuShopWork->equipmentId)) {
                selection = MenuShopWork;
                oldEquipment = unit->frameId;
                unit->frameId = selection->equipmentId;
            } else {
                for (i = 0; i < 6; i++)
                    x1_MenuShopPara2.value[i] = x1_MenuShopPara.value[i];
                break;
            }
        } else {
            if (x1_MenuEngineEquipCheck(MenuShopWork->unitId, MenuShopWork->equipmentId)) {
                selection = MenuShopWork;
                oldEquipment = unit->engineId;
                unit->engineId = selection->equipmentId;
            } else {
                for (i = 0; i < 6; i++)
                    x1_MenuShopPara2.value[i] = x1_MenuShopPara.value[i];
                break;
            }
        }
        x1_MenuAgwsParaSet(selection->unitId, 10);
        for (i = 0; i < 6; i++)
            x1_MenuShopPara2.value[i] = x1_MenuAgwsPara.value[i];
        if (mode == SHOP_PARA_FRAME_FIT)
            unit->frameId = oldEquipment;
        else
            unit->engineId = oldEquipment;
        break;
    case SHOP_PARA_CHAR_WEAPON:
        if (SHOP_ITEM_KIND(MenuShopWork->itemId) != ITEM_KIND_WEAPON)
            return;
        x1_MenuShopParaSet2(MenuShopWork->modelId, 0);
        return;
    case SHOP_PARA_CHAR_ACCESSORY:
        if (SHOP_ITEM_KIND(MenuShopWork->itemId) != ITEM_KIND_ACCESSORY)
            return;
        x1_MenuShopParaSet2(MenuShopWork->modelId, 1);
        return;
    case SHOP_PARA_CHAR_AMMO:
        if (SHOP_ITEM_KIND(MenuShopWork->itemId) == ITEM_KIND_BULLET)
            x1_MenuShopPara.value[0] = ((BattleBulletPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAttGet)(MenuShopWork->modelId))->attack;
        break;
    case SHOP_PARA_AGWS_WEAPON:
        if (SHOP_ITEM_KIND(MenuShopWork->itemId) == ITEM_KIND_WEAPON) {
            weapon = X1_OVERLAY_CALL(1, x1_dataWpnGet)(MenuShopWork->modelId);
            x1_MenuShopPara.value[1] = weapon->attack;
            x1_MenuShopPara.value[2] = weapon->physicalArmor;
            x1_MenuShopPara.value[5] = weapon->wagl;
        }
        break;
    case SHOP_PARA_AGWS_ACCESSORY:
        if (SHOP_ITEM_KIND(MenuShopWork->itemId) == ITEM_KIND_ACCESSORY) {
            accessory = (BattleAccessoryPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAccGet)(MenuShopWork->modelId);
            x1_MenuShopPara.value[2] = accessory->phyDefense;
            x1_MenuShopPara.value[3] = accessory->magicDefense;
        }
        break;
    case SHOP_PARA_AGWS_AMMO:
        if (SHOP_ITEM_KIND(MenuShopWork->itemId) == ITEM_KIND_BULLET)
            x1_MenuShopPara.value[1] = ((BattleBulletPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAttGet)(MenuShopWork->modelId))->attack;
        break;
    case SHOP_PARA_AGWS:
        if (SHOP_ITEM_KIND(MenuShopWork->itemId) == ITEM_KIND_AGWS) {
            x1_MenuAgwsParaSet(MenuShopWork->modelId, 0);
            for (i = 0; i < 6; i++)
                x1_MenuShopPara.value[i] = x1_MenuAgwsPara.value[i];
        }
        break;
    }
}

/*
 * Stat panel of the selected item. State 0 sets up the window and the labels;
 * state 2 loads the stat rows for the current category and slides the panel.
 */
static void MenuShopParameter(TskObject *task, void *data) {
    struct MenuShopParameterDisplay *work = data;
    MenuShopParameterDigits8 characterDigits = x1_menuShopCharacterDigitsTable[0];
    MenuShopParameterDigits7 agwsDigits = x1_menuShopAgwsDigitsTable[0];
    short targetX;
    int i;

    switch (task->state) {
    case 0:
        work->depth = SHOP_DEPTH_PARAMETER;
        x1_WindowDXSet(&work->window);
        work->window.x = -0x1f0;
        work->window.style = work->depth;
        work->window.y = 0x149;
        work->window.width = 0x1e0;
        work->window.height = 0x36;
        work->window.state = WINDOW_STATE_OPEN_REQUEST;
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        work->window.state = WINDOW_STATE_OPEN;
        for (i = 0; i < 9; i++) {
            x1_eTagFontSet(&work->labels[i], 0);
            work->labels[i].work = work->depth + 2;
            work->labels[i].color[0] = 0x70;
        }
        for (i = 0; i < 9; i++) {
            x1_eNumberSet(&work->numbers[i], 0);
            work->numbers[i].format = 5;
            work->numbers[i].work = work->depth + 2;
        }
        work->count = 0;
        work->twoColumns = 0;
        break;
    case 2:
        targetX = -0x1f0;
        /* Load the stat rows for the current state and category. A draw run (main/step_loop.h)
         * keeps the rows the pass loaded. */
        switch (x1_StepDrawRun ? -1 : MenuShopWork->state) {
        case SHOP_STATE_BUY_LIST: {
            int category = MenuShopWork->category;
            switch (category) {
            case SHOP_CAT_CHAR_WEAPON:
            case SHOP_CAT_CHAR_ACCESSORY:
            case SHOP_CAT_CHAR_AMMO:
                switch (category) {
                case SHOP_CAT_CHAR_WEAPON: x1_MenuShopParaSet(SHOP_PARA_CHAR_WEAPON); break;
                case SHOP_CAT_CHAR_ACCESSORY: x1_MenuShopParaSet(SHOP_PARA_CHAR_ACCESSORY); break;
                case SHOP_CAT_CHAR_AMMO: x1_MenuShopParaSet(SHOP_PARA_CHAR_AMMO); break;
                }
                work->twoColumns = 0;
                work->count = SHOP_PARA_CHAR_COUNT;
                for (i = 0; i < work->count; i++)
                    work->labels[i].render.text = msg00_9[i];
                for (i = 0; i < work->count; i++) {
                    work->numbers[i].format = 5;
                    work->numbers[i].x1_digits = characterDigits.digits[i];
                    work->numbers[i].colorModeSecond = 0;
                    work->numbers[i].firstOnly = 1;
                    work->numbers[i].value = x1_MenuShopPara.value[i];
                }
                break;
            case SHOP_CAT_AGWS_WEAPON:
            case SHOP_CAT_AGWS_ACCESSORY:
            case SHOP_CAT_AGWS_AMMO:
            case SHOP_CAT_AGWS:
                switch (category) {
                case SHOP_CAT_AGWS_WEAPON: x1_MenuShopParaSet(SHOP_PARA_AGWS_WEAPON); break;
                case SHOP_CAT_AGWS_ACCESSORY: x1_MenuShopParaSet(SHOP_PARA_AGWS_ACCESSORY); break;
                case SHOP_CAT_AGWS_AMMO: x1_MenuShopParaSet(SHOP_PARA_AGWS_AMMO); break;
                case SHOP_CAT_AGWS: x1_MenuShopParaSet(SHOP_PARA_AGWS); break;
                }
                work->count = SHOP_PARA_AGWS_COUNT;
                work->twoColumns = 1;
                for (i = 0; i < work->count; i++)
                    work->labels[i].render.text = msg01_10[i];
                for (i = 0; i < work->count; i++) {
                    work->numbers[i].format = 5;
                    work->numbers[i].x1_digits = agwsDigits.digits[i];
                    work->numbers[i].colorModeSecond = 0;
                    work->numbers[i].firstOnly = 1;
                    work->numbers[i].value = x1_MenuShopPara.value[i];
                }
                break;
            }
        }
            /* fall through */
        case SHOP_STATE_QUANTITY:
        case SHOP_STATE_CONFIRM:
        case SHOP_STATE_RESULT:
            if (MenuShopWork->mode == SHOP_MODE_BUY && MenuShopWork->category != SHOP_CAT_ITEM &&
                MenuShopWork->category != SHOP_CAT_CARD)
                targetX = 0x10;
            break;
        case SHOP_STATE_AGWS_BUY_LIST:
        case SHOP_STATE_AGWS_BUY_UNIT:
        case SHOP_STATE_AGWS_BUY_CONFIRM:
        case SHOP_STATE_AGWS_BUY_DONE:
            if (MenuShopWork->sort_mode_selector != 0)
                x1_MenuShopParaSet(SHOP_PARA_FRAME_FIT);
            else
                x1_MenuShopParaSet(SHOP_PARA_ENGINE_FIT);
            work->count = SHOP_PARA_AGWS_COUNT;
            work->twoColumns = 1;
            for (i = 0; i < work->count; i++)
                work->labels[i].render.text = msg01_10[i];
            for (i = 0; i < work->count; i++) {
                work->numbers[i].format = 5;
                work->numbers[i].x1_digits = agwsDigits.digits[i];
                work->numbers[i].value =
                    (unsigned int)x1_MenuShopPara.value[i] + ((unsigned int)x1_MenuShopPara2.value[i] << 16);
                work->numbers[i].colorModeSecond = 0;
                work->numbers[i].firstOnly = 1;
                if (x1_MenuShopPara.value[i] < x1_MenuShopPara2.value[i]) {
                    work->numbers[i].colorModeSecond = 2;
                    work->numbers[i].firstOnly = 0;
                } else if (x1_MenuShopPara2.value[i] < x1_MenuShopPara.value[i]) {
                    work->numbers[i].colorModeSecond = 1;
                    work->numbers[i].firstOnly = 0;
                }
            }
            targetX = 0x10;
            break;
        case SHOP_STATE_RESTORE_UNIT:
        case SHOP_STATE_RESTORE_CONFIRM:
        case SHOP_STATE_RESTORE_DONE:
            x1_MenuShopParaSet(SHOP_PARA_RESTORE);
            work->count = SHOP_PARA_AGWS_COUNT;
            work->twoColumns = 1;
            for (i = 0; i < work->count; i++)
                work->labels[i].render.text = msg01_10[i];
            for (i = 0; i < work->count; i++) {
                work->numbers[i].format = 5;
                work->numbers[i].colorModeSecond = 0;
                work->numbers[i].x1_digits = agwsDigits.digits[i];
                work->numbers[i].firstOnly = 1;
                work->numbers[i].value =
                    (unsigned int)x1_MenuShopPara.value[i] + ((unsigned int)x1_MenuShopPara2.value[i] << 16);
            }
            work->numbers[0].format = 3;
            work->numbers[0].colorModeSecond = 0;
            work->numbers[0].firstOnly = 0;
            targetX = 0x10;
            break;
        }
        x1_MoveSlide(&work->window.x, &targetX, SHOP_SLIDE_RATE);
        /* The stat panel slides in from the left edge. */
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        if (work->twoColumns == 0) {
            work->window.y = 0x139;
            work->window.height = 0x36;
        } else {
            work->window.y = 0x149;
            work->window.height = 0x26;
        }
        x1_WindowDXMain(&work->window);
        for (i = 0; i < work->count; i++) {
            if (work->twoColumns == 0) {
                work->labels[i].x = (unsigned short)work->window.x + (i / 3) * 0xa0 + 0x30;
                work->labels[i].y = (unsigned short)work->window.y + (i % 3) * 0x10 + 3;
            } else {
                work->labels[i].x = (unsigned short)work->window.x + (i / 2) * 0xa0 + 0x30;
                work->labels[i].y = (unsigned short)work->window.y + (i % 2) * 0x10 + 3;
            }
            x1_eTagFontMain(&work->labels[i]);
        }
        for (i = 0; i < work->count; i++) {
            if (work->twoColumns == 0) {
                work->numbers[i].x = (unsigned short)work->window.x + (i / 3) * 0xa0 + 0x60;
                work->numbers[i].y = (unsigned short)work->window.y + (i % 3) * 0x10 + 3;
            } else {
                work->numbers[i].x = (unsigned short)work->window.x + (i / 2) * 0xa0 + 0x60;
                work->numbers[i].y = (unsigned short)work->window.y + (i % 2) * 0x10 + 3;
            }
            x1_eNumberMain(&work->numbers[i]);
        }
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        return;
    }
}

/*
 * Bullet panel for the A.G.W.S. weapons of the buy list. It shows the bullet
 * name of the selected weapon and slides in only when the weapon has one.
 */
static void MenuShopEx2(TskObject *task, void *data) {
    MenuShopEx2Work *work = data;
    short x;
    WpnRecord *weapon;

    switch (task->state) {
    case 0:
        work->depth = SHOP_DEPTH_PARAMETER;
        x1_WindowDXSet(&work->window);
        work->window.x = -0xB6;
        work->window.style = work->depth;
        work->window.y = 0x100;
        work->window.width = 0xA6;
        work->window.height = 0x1E;
        work->window.tag_id = x1_text(X1_TEXT_MAIN_MENU_SHOP_BULLET_TITLE_TEXT);
        work->window.state = WINDOW_STATE_OPEN_REQUEST;
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        work->window.state = WINDOW_STATE_OPEN;
        x1_eMessageSet(&work->message, 0);
        work->message.mode = 0x20;
        work->message.draw_parameter = work->depth + 2;
        break;

    case 2:
        x = -0xB6;
        /* A draw run keeps the bullet text of the pass, and only slides the window. */
        if (!x1_StepDrawRun && MenuShopWork->state == SHOP_STATE_BUY_LIST &&
            MenuShopWork->category == SHOP_CAT_AGWS_WEAPON && MenuShopWork->listIndex >= 0) {
            weapon = X1_OVERLAY_CALL(1, x1_dataWpnGet)((short)x1_MenuSortGet(0, MenuShopWork->listIndex));
            if (weapon != 0 && (weapon->flags & SHOP_WEAPON_FLAG_BULLET) && weapon->bullet != 0) {
                work->message.text = *X1_OVERLAY_CALL(1, x1_dataBltNameGet)(weapon->bullet);
                x = 0x10;
            }
        }
        x1_MoveSlide(&work->window.x, &x, SHOP_SLIDE_RATE);
        /* The bullet panel slides in from the left edge. */
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        x1_WindowDXMain(&work->window);
        work->message.x = work->window.x + 3;
        work->message.y = work->window.y + 3;
        x1_eMessageMain(&work->message);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */

/*
 * Underline of the selected category. State 0 sets up the vertices; state 2
 * moves them under the current category icon and fades them in or out.
 */
static void MenuShopLine(TskObject *task, void *data) {
    MenuShopDividerWork *work = data;
    short targets[4];
    short verticalTarget[1];
    int i;
    short *target;
    signed char shownAlpha;

    switch (task->state) {
    case 0:
        work->depth = SHOP_DEPTH_TOP;
        for (i = 0; i < 5; i++) {
            work->vertices[i].red = work->vertices[i].green = work->vertices[i].blue = 96;
            work->vertices[i].alpha = (signed char)0x80;
            work->vertices[i].x = 0;
            work->vertices[i].y = 48;
            work->vertices[i].work = work->depth;
        }
        work->vertices[5].work = 0;
        break;
    case 2:
        verticalTarget[0] = 48;
        targets[0] = MenuShopWork->category * SHOP_ICON_SPACING + 294;
        targets[1] = MenuShopWork->category * SHOP_ICON_SPACING + 298;
        targets[2] = MenuShopWork->category * SHOP_ICON_SPACING + 302;
        targets[3] = SHOP_LINE_END_X;
        /* The fade moves by a step in a pass, and a draw run leaves it where the pass put it. */
        if (!x1_StepDrawRun) {
            MenuShopIconFrom.lineAlpha = work->alpha;
            switch (MenuShopWork->state) {
            case SHOP_STATE_BUY_LIST:
            case SHOP_STATE_SELL_LIST:
            case SHOP_STATE_QUANTITY:
            case SHOP_STATE_CONFIRM:
            case SHOP_STATE_RESULT:
                if (targets[0] == work->vertices[1].x)
                    verticalTarget[0] = 40;
                if (work->alpha != SHOP_LINE_ALPHA_MAX)
                    work->alpha += SHOP_LINE_ALPHA_STEP;
                break;
            default:
                if (work->alpha != 0)
                    work->alpha -= SHOP_LINE_ALPHA_STEP;
                break;
            }
        }
        shownAlpha = (signed char)x1_StepBetween(MenuShopIconFrom.lineAlpha, work->alpha, x1_StepDrawReached);
        work->vertices[0].x = 0;
        work->vertices[5].x = SHOP_LINE_END_X;
        target = targets;
        for (i = 1; i < 5; i++, target++) {
            x1_MoveSlide(&work->vertices[i].x, target, SHOP_SLIDE_RATE);
            work->vertices[i].alpha = shownAlpha;
        }
        work->vertices[0].alpha = shownAlpha;
        x1_MoveSlide(&work->vertices[2].y, verticalTarget, 8.0f);
        /* The underline crosses the picture: its left end goes to the left edge, its notch and right end to the right. */
        x1_frame_anchor_set(ZR_ANCHOR_SPAN);
        x1_endPrintExtFunc(work->depth, END_PRINT_CMD_LINE, work->vertices);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/*
 * Builds MenuShopWork->categoryMask: the categories the current mode offers,
 * from the record counts in buy mode or from the sort lists in sell mode.
 */
void x1_MenuShopInfoSet(void) {
    MenuShopWork->categoryMask = 0;

    if (MenuShopWork->mode == SHOP_MODE_BUY) {
        if (MenuShopWork->noCategories != 0)
            return;
        if (ShopData.records[SHOP_CAT_ITEM].ids[0] != 0)
            MenuShopWork->categoryMask = SHOP_CAT_MASK_ITEM;
        if (ShopData.records[SHOP_CAT_CHAR_WEAPON].ids[0] != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_CHAR_WEAPON;
        if (ShopData.records[SHOP_CAT_CHAR_ACCESSORY].ids[0] != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_CHAR_ACCESSORY;
        if (ShopData.records[SHOP_CAT_CHAR_AMMO].ids[0] != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_CHAR_AMMO;
        if (ShopData.records[SHOP_CAT_AGWS_WEAPON].ids[0] != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_AGWS_WEAPON;
        if (ShopData.records[SHOP_CAT_AGWS_ACCESSORY].ids[0] != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_AGWS_ACCESSORY;
        if (ShopData.records[SHOP_CAT_AGWS_AMMO].ids[0] != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_AGWS_AMMO;
        if (ShopData.tail.agwsSlots[0] != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_AGWS;
        if (x1_MenuScenarioNo >= SHOP_CARD_SCENARIO_FIRST)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_CARD;
    } else {
        x1_MenuSortSet(0, SHOP_SORT_ITEM, 0);
        if (x1_MenuSortCheck(0) != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_ITEM;
        x1_MenuSortSet(0, SHOP_SORT_WEAPON, SHOP_SORT_FILTER_CHARACTER);
        if (x1_MenuSortCheck(0) != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_CHAR_WEAPON;
        x1_MenuSortSet(0, SHOP_SORT_ACCESSORY, SHOP_SORT_FILTER_CHARACTER);
        if (x1_MenuSortCheck(0) != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_CHAR_ACCESSORY;
        x1_MenuSortSet(0, SHOP_SORT_BULLET, SHOP_SORT_FILTER_CHARACTER);
        if (x1_MenuSortCheck(0) != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_CHAR_AMMO;
        x1_MenuSortSet(0, SHOP_SORT_WEAPON, SHOP_SORT_FILTER_AGWS);
        if (x1_MenuSortCheck(0) != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_AGWS_WEAPON;
        x1_MenuSortSet(0, SHOP_SORT_ACCESSORY, SHOP_SORT_FILTER_AGWS);
        if (x1_MenuSortCheck(0) != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_AGWS_ACCESSORY;
        x1_MenuSortSet(0, SHOP_SORT_BULLET, SHOP_SORT_FILTER_AGWS);
        if (x1_MenuSortCheck(0) != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_AGWS_AMMO;
        if (x1_dataEvtBoxChk(SHOP_CARD_EVENT_1) != 0 || x1_dataEvtBoxChk(SHOP_CARD_EVENT_2) != 0 ||
            x1_dataEvtBoxChk(SHOP_CARD_EVENT_3) != 0)
            MenuShopWork->categoryMask |= SHOP_CAT_MASK_CARD;
    }
}

/* The bounds of the quantity a purchase may reach, and whether this press has played its
 * cursor sound yet. */
typedef struct MenuShopQuantityChange {
    int maximumQuantity;
    int calculatedTotal;
    int playChangeSound;
    int minimumQuantity;
} MenuShopQuantityChange;

/* Adds one to the quantity of a purchase while it stays within the limit and the money. */
static void subMenuShopNumerInc(MenuShopQuantityChange *quantityState) {
    int unitCost;

    if (MenuShopWork->quantity < quantityState->maximumQuantity) {
        unitCost = x1_MenuBoxMoneyGet(MenuShopWork->itemId, 0);
        quantityState->calculatedTotal = unitCost * (MenuShopWork->quantity + 1);
        if (MenuShopWork->availableMoney >= quantityState->calculatedTotal) {
            MenuShopWork->quantity++;
            if (quantityState->playChangeSound != 0) {
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
                quantityState->playChangeSound = 0;
            }
        }
    }
}

/* Takes one from the quantity of a purchase down to the minimum. */
static void subMenuShopNumerDec(MenuShopQuantityChange *quantityState) {
    if (quantityState->minimumQuantity < MenuShopWork->quantity) {
        MenuShopWork->quantity = MenuShopWork->quantity - 1;
        if (quantityState->playChangeSound != 0) {
            x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            quantityState->playChangeSound = 0;
        }
    }
}

/* Debug overlay of the state, the next state and the selection values. A draw run prints it
 * again. */
static void MenuShopDebugDraw(void) {
    x1_xglFontDebugHex(0, 0x48, MenuShopWork->state, 2);
    x1_xglFontDebugHex(0, 0x50, MenuShopWork->nextState, 2);
    x1_xglFontDebugPrintf(0, 0x60, x1_menuShopDebugModeFormat, MenuShopWork->mode);
    x1_xglFontDebugPrintf(0, 0x68, x1_menuShopDebugCategoryFormat, MenuShopWork->category);
    x1_xglFontDebugPrintf(0, 0x70, x1_menuShopDebugListFormat, MenuShopWork->listIndex);
    x1_xglFontDebugPrintf(0, 0x80, x1_menuShopDebugUnitSelectionFormat, MenuShopWork->unitSelection);
}

/*
 * Advances the shop state machine by one frame: applies the pending state
 * change, then handles the input of the current state.
 */
void x1_MenuShopCore(void) {
    if (MenuShopWork->state != MenuShopWork->nextState) {
        MenuShopWork->state = MenuShopWork->nextState;
        MenuShopWork->stateFlags |= SHOP_FLAG_STATE_ENTERED;
    } else {
        MenuShopWork->stateFlags &= 0xFE;
    }
    if (MenuShopWork->waitFrames != 0) {
        MenuShopWork->waitFrames--;
    }

    switch (MenuShopWork->state) {
    case SHOP_STATE_MODE_SELECT:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            MenuShopWork->stateFlags |= 0x10;
            MenuShopWork->waitFrames = SHOP_WAIT_ENTER;
            break;
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        MenuShopWork->mode = x1_MenuSelectMove(MenuShopWork->mode, 4, 0);
        if (x1_PadData.half_2a == PAD_CIRCLE)
            switch (MenuShopWork->mode) {
            case SHOP_MODE_BUY:
            case SHOP_MODE_SELL: {
                u8 listStates[2] = {SHOP_STATE_BUY_LIST, SHOP_STATE_SELL_LIST};
                u8 *nextStates = listStates;
                int categoryIndex;

                x1_MenuShopInfoSet();
                if (MenuShopWork->categoryMask != 0) {
                    for (categoryIndex = 0; categoryIndex < SHOP_CAT_CARD; categoryIndex++) {
                        if ((MenuShopWork->categoryMask >> categoryIndex) & 1) {
                            MenuShopWork->category = categoryIndex;
                            break;
                        }
                    }
                    MenuShopWork->nextState = nextStates[MenuShopWork->mode];
                    MenuShopWork->stateFlags |= 0xC;
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    MenuShopWork->waitFrames = SHOP_WAIT_TRANSITION;
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
                break;
            }
            case SHOP_MODE_TUNE_AGWS:
                if (MenuShopWork->equipmentStatus != 0) {
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    MenuShopWork->nextState = SHOP_STATE_AGWS_MENU;
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
                break;
            case SHOP_MODE_QUIT:
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                MenuShopWork->nextState = SHOP_STATE_EXIT;
                break;
            }
        if (x1_PadData.half_2a & PAD_CROSS) {
            MenuShopWork->nextState = SHOP_STATE_EXIT;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;

    case SHOP_STATE_BUY_LIST:
    case SHOP_STATE_SELL_LIST:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            MenuShopWork->listIndex = x1_MenuShopListChange00(1);
            MenuShopWork->itemId = MenuShopWork->modelId = 0;
            MenuShopWork->availableMoney = x1_dataMoneyBoxChk();
        }
        if (MenuShopWork->waitFrames == 0) {
            MenuShopWork->listIndex = x1_WindowSPSelect(MenuShopWinSP, x1_PadData.mappedRepeat);
            x1_WindowSPKeepSelect(MenuShopWinSP,
                                  &x1_MenuKeepSelect[(MenuShopWork->category + MenuShopWork->mode * SHOP_CAT_COUNT) *
                                                     MENU_KEEP_ENTRY_SIZE]);
            if (MenuShopWork->listIndex >= 0) {
                MenuShopWork->canEquip =
                    x1_subMenuShopEquipCheck(x1_MenuSortGet(0, MenuShopWork->listIndex), MenuShopWork->category);
            } else {
                MenuShopWork->canEquip = 0;
            }
            if (MenuShopWork->listIndex >= 0) {
                MENU_SHOP_PREVIEW_ITEM(MenuShopWork->listIndex);
            } else {
                MenuShopWork->itemId = MenuShopWork->modelId = 0;
            }
            if (x1_PadData.mappedRepeat & (PAD_LEFT | PAD_RIGHT)) {
                u8 previousCategory;
                int categoryStep;
                int category;
                int count;

                previousCategory = MenuShopWork->category;
                x1_WindowSPKeepSelectCheck(&x1_MenuKeepSelect[(previousCategory + MenuShopWork->mode * SHOP_CAT_COUNT) *
                                                              MENU_KEEP_ENTRY_SIZE]);
                categoryStep = (x1_PadData.mappedRepeat & PAD_RIGHT) ? 1 : -1;
                category = MenuShopWork->category;
                for (count = 0; count < SHOP_CAT_COUNT; count += categoryStep) {
                    category += categoryStep;
                    if (category < 0) {
                        category = SHOP_CAT_CARD;
                    }
                    if (category >= SHOP_CAT_COUNT) {
                        category = SHOP_CAT_ITEM;
                    }
                    if ((MenuShopWork->categoryMask >> category) & 1) {
                        MenuShopWork->category = category;
                        break;
                    }
                }
                if (previousCategory != MenuShopWork->category) {
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    MenuShopWork->listIndex = x1_MenuShopListChange00(0);
                    if (MenuShopWork->listIndex >= 0) {
                        MenuShopWork->canEquip = x1_subMenuShopEquipCheck(x1_MenuSortGet(0, MenuShopWork->listIndex),
                                                                          MenuShopWork->category);
                        MENU_SHOP_PREVIEW_ITEM(MenuShopWork->listIndex);
                    }
                    MenuShopWork->waitFrames = SHOP_WAIT_ENTER;
                }
            } else if (x1_PadData.half_2a & PAD_CIRCLE) {
                if (x1_MenuSortCheck(0) != 0) {
                    if (MenuShopWork->mode == SHOP_MODE_BUY) {
                        if (x1_MenuBoxMoneyGet(MenuShopWork->itemId, 0) > MenuShopWork->availableMoney ||
                            x1_MenuBoxChk(MenuShopWork->itemId) >= SHOP_STOCK_MAX) {
                            x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                        } else {
                            MenuShopWork->nextState = SHOP_STATE_QUANTITY;
                            MenuShopWork->quantity = 1;
                            MenuShopWork->quantityLimit = x1_MenuBoxChk(MenuShopWork->itemId);
                            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                        }
                    } else if (x1_MenuShopNoSaleCheck(MenuShopWork->itemId) != 0) {
                        x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                    } else {
                        MenuShopWork->nextState = SHOP_STATE_QUANTITY;
                        MenuShopWork->quantity = 1;
                        MenuShopWork->quantityLimit = x1_MenuBoxChk(MenuShopWork->itemId);
                        x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    }
                }
            } else if (x1_PadData.half_2a & PAD_CROSS) {
                if (x1_MenuCursorKeepCheck() == 0) {
                    MenuShopWork->mode = SHOP_MODE_BUY;
                }
                MenuShopWork->nextState = SHOP_STATE_MODE_SELECT;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            }
        } else {
            MenuShopWork->listIndex = x1_WindowSPSelect(MenuShopWinSP, 0);
        }
        break;

    /* Quantity: up and down step by one, left and right by a page. */
    case SHOP_STATE_QUANTITY: {
        MenuShopQuantityChange quantityState;
        int i;

        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            if (MenuShopWork->category == SHOP_CAT_AGWS) {
                MenuShopWork->nextState = SHOP_STATE_CONFIRM;
                MenuShopWork->waitFrames = 1;
            } else {
                MenuShopWork->waitFrames = SHOP_WAIT_ENTER;
            }
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        if (MenuShopWork->mode == SHOP_MODE_BUY) {
            quantityState.maximumQuantity = SHOP_STOCK_MAX - MenuShopWork->quantityLimit;
            quantityState.minimumQuantity = 1;
            quantityState.playChangeSound = 1;
            quantityState.calculatedTotal = 0;
            if (x1_PadData.mappedRepeat & PAD_DOWN) {
                subMenuShopNumerDec(&quantityState);
            }
            if (x1_PadData.mappedRepeat & PAD_UP) {
                subMenuShopNumerInc(&quantityState);
            }
            if (x1_PadData.mappedRepeat & PAD_RIGHT) {
                for (i = 0; i < SHOP_QUANTITY_PAGE_STEP; i++) {
                    subMenuShopNumerInc(&quantityState);
                }
            }
            if (x1_PadData.mappedRepeat & PAD_LEFT) {
                for (i = 0; i < SHOP_QUANTITY_PAGE_STEP; i++) {
                    subMenuShopNumerDec(&quantityState);
                }
            }
        } else {
            int minimumQuantity = 1;
            u8 quantityLimit;

            quantityLimit = MenuShopWork->quantityLimit;
            if ((x1_PadData.mappedRepeat & PAD_DOWN) && MenuShopWork->quantity != minimumQuantity) {
                MenuShopWork->quantity--;
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            }
            if ((x1_PadData.mappedRepeat & PAD_UP) && MenuShopWork->quantity != quantityLimit) {
                MenuShopWork->quantity++;
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            }
            if ((x1_PadData.mappedRepeat & PAD_RIGHT) && MenuShopWork->quantity != quantityLimit) {
                MenuShopWork->quantity += SHOP_QUANTITY_PAGE_STEP;
                if (MenuShopWork->quantity > quantityLimit) {
                    MenuShopWork->quantity = quantityLimit;
                }
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            }
            if ((x1_PadData.mappedRepeat & PAD_LEFT) && MenuShopWork->quantity != minimumQuantity) {
                MenuShopWork->quantity -= SHOP_QUANTITY_PAGE_STEP;
                if (MenuShopWork->quantity < minimumQuantity) {
                    MenuShopWork->quantity = minimumQuantity;
                }
                x1_xglSoundEffectNormalID(SE_CURSOR, 0);
            }
        }
        if (x1_PadData.half_2a & PAD_CIRCLE) {
            MenuShopWork->nextState = SHOP_STATE_CONFIRM;
            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
        }
        if (x1_PadData.half_2a & PAD_CROSS) {
            if (MenuShopWork->mode == SHOP_MODE_BUY) {
                MenuShopWork->nextState = SHOP_STATE_BUY_LIST;
            } else {
                MenuShopWork->nextState = SHOP_STATE_SELL_LIST;
            }
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;
    }

    case SHOP_STATE_CONFIRM:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            MenuShopWork->quantityAction = 0;
            MenuShopWork->waitFrames = SHOP_WAIT_ENTER;
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        MenuShopWork->quantityAction = x1_MenuSelectMove(MenuShopWork->quantityAction, 2, 0);
        if (x1_PadData.half_2a & PAD_CIRCLE) {
            if (MenuShopWork->quantityAction == 0) {
                int i;

                if (MenuShopWork->mode == SHOP_MODE_BUY) {
                    for (i = 0; i < MenuShopWork->quantity; i++) {
                        x1_MenuBoxInc(x1_MenuSortGet(0, MenuShopWork->listIndex));
                    }
                    x1_dataMoneyBoxDec(x1_MenuBoxMoneyGet(MenuShopWork->itemId, 0) * MenuShopWork->quantity);
                } else {
                    for (i = 0; i < MenuShopWork->quantity; i++) {
                        x1_MenuBoxDec(MenuShopWork->itemId);
                    }
                    x1_dataMoneyBoxInc(x1_MenuBoxMoneyGet(MenuShopWork->itemId, 1) * MenuShopWork->quantity);
                    MenuShopWork->stateFlags |= 0x10;
                }
                MenuShopWork->nextState = SHOP_STATE_RESULT;
            } else if (MenuShopWork->category == SHOP_CAT_AGWS) {
                u8 listStates[2] = {SHOP_STATE_BUY_LIST, SHOP_STATE_SELL_LIST};

                MenuShopWork->nextState = *(listStates + MenuShopWork->mode);
            } else {
                MenuShopWork->nextState = SHOP_STATE_QUANTITY;
            }
            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
        }
        if (x1_PadData.half_2a & PAD_CROSS) {
            if (MenuShopWork->category == SHOP_CAT_AGWS) {
                u8 listStates[2] = {SHOP_STATE_BUY_LIST, SHOP_STATE_SELL_LIST};

                MenuShopWork->nextState = *(listStates + MenuShopWork->mode);
            } else {
                MenuShopWork->nextState = SHOP_STATE_QUANTITY;
            }
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;

    case SHOP_STATE_RESULT:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            if (MenuShopWork->mode == SHOP_MODE_BUY && MenuShopWork->category == SHOP_CAT_AGWS) {
                int partyUnitIds[16];
                int i;

                MenuShopWork->unitCount = x1_PartyAgwsGet(partyUnitIds);
                for (i = 0; i < MenuShopWork->unitCount; i++) {
                    MenuShopWork->unitIds[i] = partyUnitIds[i];
                }
                x1_MenuShopAgwsListChange();
            }
            MenuShopWork->listIndex = x1_MenuShopListChange00(1);
            MenuShopWork->waitFrames = SHOP_WAIT_ENTER;
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        if (x1_PadData.half_2a & PAD_CIRCLE) {
            u8 listStates[2] = {SHOP_STATE_BUY_LIST, SHOP_STATE_SELL_LIST};

            MenuShopWork->nextState = *(listStates + MenuShopWork->mode);
            if (MenuShopWork->mode == SHOP_MODE_BUY) {
                x1_MenuShopListColorChange(0, 0);
            }
            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
        }
        break;

    case SHOP_STATE_AGWS_MENU:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            MenuShopWork->waitFrames = SHOP_WAIT_ENTER;
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        MenuShopWork->sortOption = x1_MenuSelectMove(MenuShopWork->sortOption, SHOP_AGWS_CMD_COUNT, 0);
        if (x1_PadData.mappedPressed == PAD_CIRCLE) {
            switch (MenuShopWork->sortOption) {
            case SHOP_AGWS_CMD_FRAME:
            case SHOP_AGWS_CMD_GENERATOR:
                if (MenuShopWork->sortOption == SHOP_AGWS_CMD_FRAME) {
                    MenuShopWork->sort_mode_selector = 1;
                } else {
                    MenuShopWork->sort_mode_selector = 0;
                }
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                if (MenuShopWork->sort_mode_selector != 0) {
                    x1_WindowSPKeepSelectCheck(&x1_MenuKeepSelect[SHOP_KEEP_FRAME_LIST]);
                } else {
                    x1_WindowSPKeepSelectCheck(&x1_MenuKeepSelect[SHOP_KEEP_ENGINE_LIST]);
                }
                MenuShopWork->listIndex = x1_MenuShopListChange01(0);
                MenuShopWork->nextState = SHOP_STATE_AGWS_BUY_LIST;
                MenuShopWork->waitFrames = SHOP_WAIT_TRANSITION;
                break;
            case SHOP_AGWS_CMD_RESTORE:
                if (x1_dataMoneyBoxChk() >= SHOP_RESTORE_COST) {
                    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                    MenuShopWork->nextState = SHOP_STATE_RESTORE_UNIT;
                } else {
                    x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                }
                MenuShopWork->waitFrames = SHOP_WAIT_TRANSITION;
                break;
            case SHOP_AGWS_CMD_QUIT:
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
                MenuShopWork->nextState = SHOP_STATE_MODE_SELECT;
                break;
            }
        }
        if (x1_PadData.mappedPressed == PAD_CROSS) {
            if (x1_MenuCursorKeepCheck() == 0) {
                MenuShopWork->mode = SHOP_MODE_BUY;
            }
            MenuShopWork->nextState = SHOP_STATE_MODE_SELECT;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;

    case SHOP_STATE_RESTORE_UNIT:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            MenuShopWork->waitFrames = SHOP_WAIT_TRANSITION;
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        MenuShopWork->unitSelection = x1_MenuSelectMove2(MenuShopWork->unitSelection, MenuShopWork->unitCount);
        MenuShopWork->unitId = MenuShopWork->unitIds[MenuShopWork->unitSelection];
        if (x1_PadData.mappedPressed == PAD_CIRCLE) {
            if (x1_dataMoneyBoxChk() >= SHOP_RESTORE_COST && x1_MenuCharHpCheck(MenuShopWork->unitId) == 0) {
                MenuShopWork->nextState = SHOP_STATE_RESTORE_CONFIRM;
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
            } else {
                x1_xglSoundEffectNormalID(SE_BUZZER, 0);
            }
        }
        if (x1_PadData.mappedPressed == PAD_CROSS) {
            if (x1_MenuCursorKeepCheck() == 0) {
                MenuShopWork->sortOption = 0;
            }
            MenuShopWork->nextState = SHOP_STATE_AGWS_MENU;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;

    case SHOP_STATE_RESTORE_CONFIRM:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            MenuShopWork->quantityAction = 0;
            MenuShopWork->waitFrames = SHOP_WAIT_ENTER;
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        MenuShopWork->quantityAction = x1_MenuSelectMove(MenuShopWork->quantityAction, 2, 0);
        if (x1_PadData.mappedPressed == PAD_CIRCLE) {
            if (MenuShopWork->quantityAction == 0) {
                MenuShopWork->nextState = SHOP_STATE_RESTORE_DONE;
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
            } else {
                MenuShopWork->nextState = SHOP_STATE_RESTORE_UNIT;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            }
        }
        if (x1_PadData.mappedPressed == PAD_CROSS) {
            MenuShopWork->nextState = SHOP_STATE_RESTORE_UNIT;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;

    case SHOP_STATE_RESTORE_DONE:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            int repairAttack[4];
            int repairDefense[4];
            CalcUnitParam *unit;
            CalcUnitParam *para;

            unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(MenuShopWork->unitIds[MenuShopWork->unitSelection]);
            para = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(MenuShopWork->unitIds[MenuShopWork->unitSelection],
                                                                             repairAttack, repairDefense);
            unit->currentHp = para->maxHp;
            x1_dataMoneyBoxDec(SHOP_RESTORE_COST);
            MenuShopWork->waitFrames = SHOP_WAIT_SHORT;
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        if (x1_PadData.mappedPressed == PAD_CIRCLE) {
            if (x1_dataMoneyBoxChk() >= SHOP_RESTORE_COST) {
                MenuShopWork->nextState = SHOP_STATE_RESTORE_UNIT;
            } else {
                MenuShopWork->nextState = SHOP_STATE_AGWS_MENU;
            }
            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
        }
        break;

    case SHOP_STATE_AGWS_BUY_LIST:
        if (MenuShopWork->waitFrames == 0) {
            MenuShopWork->listIndex = x1_WindowSPSelect(MenuShopWinSP, x1_PadData.mappedRepeat);
            if (MenuShopWork->sort_mode_selector != 0) {
                x1_WindowSPKeepSelect(MenuShopWinSP, &x1_MenuKeepSelect[SHOP_KEEP_FRAME_LIST]);
            } else {
                x1_WindowSPKeepSelect(MenuShopWinSP, &x1_MenuKeepSelect[SHOP_KEEP_ENGINE_LIST]);
            }
            if (MenuShopWork->listIndex >= 0) {
                int itemId;
                int unitId;

                itemId = x1_MenuSortGet(0, MenuShopWork->listIndex);
                MenuShopWork->itemId = itemId;
                MenuShopWork->modelId = (s16)MenuShopWork->itemId;
                if (MenuShopWork->listIndex >= 0) {
                    MenuShopWork->equipmentId = MenuShopWork->modelId;
                    MenuShopWork->unitId = SHOP_AGWS_UNIT_FIRST;
                    for (unitId = SHOP_AGWS_UNIT_FIRST; unitId < SHOP_AGWS_UNIT_END; unitId++) {
                        if (x1_MenuFrameEquipCheck(unitId, MenuShopWork->equipmentId) != 0) {
                            MenuShopWork->unitId = unitId;
                            break;
                        }
                    }
                    if (x1_PadData.mappedPressed == PAD_CIRCLE) {
                        int money;

                        money = x1_dataMoneyBoxChk();
                        if (money >= x1_MenuBoxMoneyGet(MenuShopWork->itemId, 0)) {
                            MenuShopWork->nextState = SHOP_STATE_AGWS_BUY_CONFIRM;
                            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                            MenuShopWork->waitFrames = SHOP_WAIT_SHORT;
                            if (x1_MenuCursorKeepCheck() == 0) {
                                MenuShopWork->unitSelection = 0;
                            }
                        } else {
                            x1_xglSoundEffectNormalID(SE_BUZZER, 0);
                            MenuShopWork->waitFrames = SHOP_WAIT_SHORT;
                        }
                    }
                }
            }
            if (x1_PadData.mappedPressed == PAD_CROSS) {
                if (x1_MenuCursorKeepCheck() == 0) {
                    MenuShopWork->sortOption = 0;
                }
                MenuShopWork->nextState = SHOP_STATE_AGWS_MENU;
                MenuShopWork->waitFrames = SHOP_WAIT_SHORT;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            }
        } else {
            MenuShopWork->listIndex = x1_WindowSPSelect(MenuShopWinSP, 0);
            if (MenuShopWork->listIndex >= 0) {
                int itemId;

                itemId = x1_MenuSortGet(0, MenuShopWork->listIndex);
                MenuShopWork->itemId = itemId;
                MenuShopWork->modelId = (s16)MenuShopWork->itemId;
                MenuShopWork->equipmentId = MenuShopWork->modelId;
            }
        }
        break;

    case SHOP_STATE_AGWS_BUY_UNIT: {
        CalcUnitParam *unit;
        int unitSelection;
        int canEquip;
        s16 previousEquipmentId;

        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        unitSelection = x1_MenuSelectMove2(MenuShopWork->unitSelection, MenuShopWork->unitCount);
        if (MenuShopWork->unitSelection != unitSelection) {
            x1_MenuAgwsParaSet(MenuShopWork->unitId, 10);
        }
        MenuShopWork->unitSelection = unitSelection;
        MenuShopWork->unitId = MenuShopWork->unitIds[MenuShopWork->unitSelection];
        if (x1_PadData.mappedPressed == PAD_CIRCLE) {
            if (MenuShopWork->sort_mode_selector != 0) {
                canEquip = x1_MenuFrameEquipCheck(MenuShopWork->unitId, MenuShopWork->equipmentId);
            } else {
                canEquip = x1_MenuEngineEquipCheck(MenuShopWork->unitId, MenuShopWork->equipmentId);
            }
            if (canEquip != 0) {
                MenuShopWork->nextState = SHOP_STATE_AGWS_BUY_CONFIRM;
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
            } else {
                x1_xglSoundEffectNormalID(SE_BUZZER, 0);
            }
        }
        if (x1_PadData.mappedPressed == PAD_CROSS) {
            MenuShopWork->nextState = SHOP_STATE_AGWS_BUY_LIST;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(MenuShopWork->unitId);
        if (MenuShopWork->sort_mode_selector != 0) {
            previousEquipmentId = unit->frameId;
            unit->frameId = MenuShopWork->equipmentId;
        } else {
            previousEquipmentId = unit->engineId;
            unit->engineId = MenuShopWork->equipmentId;
        }
        x1_MenuAgwsParaSet(MenuShopWork->unitId, 1);
        if (MenuShopWork->sort_mode_selector != 0) {
            unit->frameId = previousEquipmentId;
        } else {
            unit->engineId = previousEquipmentId;
        }
        break;
    }

    case SHOP_STATE_AGWS_BUY_CONFIRM:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            MenuShopWork->quantityAction = 0;
            MenuShopWork->waitFrames = SHOP_WAIT_ENTER;
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        MenuShopWork->quantityAction = x1_MenuSelectMove(MenuShopWork->quantityAction, 2, 0);
        if (x1_PadData.mappedPressed == PAD_CIRCLE) {
            if (MenuShopWork->quantityAction == 0) {
                MenuShopWork->nextState = SHOP_STATE_AGWS_BUY_DONE;
                x1_xglSoundEffectNormalID(SE_DECIDE, 0);
            } else {
                MenuShopWork->nextState = SHOP_STATE_AGWS_BUY_LIST;
                x1_xglSoundEffectNormalID(SE_CANCEL, 0);
            }
        }
        if (x1_PadData.mappedPressed == PAD_CROSS) {
            MenuShopWork->nextState = SHOP_STATE_AGWS_BUY_LIST;
            x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        }
        break;

    case SHOP_STATE_AGWS_BUY_DONE:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            CalcUnitParam *unit;
            int equipmentKey;

            unit = (CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(MenuShopWork->unitId);
            if (MenuShopWork->sort_mode_selector != 0) {
                unit->frameId = MenuShopWork->equipmentId;
            } else {
                unit->engineId = MenuShopWork->equipmentId;
            }
            x1_MenuAgwsParaSet(MenuShopWork->unitId, 0);
            if (MenuShopWork->sort_mode_selector != 0) {
                equipmentKey = (u16)MenuShopWork->equipmentId + ITEM_KEY_FRAME;
            } else {
                equipmentKey = (u16)MenuShopWork->equipmentId + ITEM_KEY_ENGINE;
            }
            x1_dataMoneyBoxDec(x1_MenuBoxMoneyGet(equipmentKey, 0));
            x1_MenuShopListColorChange(0, 2);
            MenuShopWork->waitFrames = SHOP_WAIT_ENTER;
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        if (x1_PadData.mappedPressed == PAD_CIRCLE) {
            MenuShopWork->nextState = SHOP_STATE_AGWS_BUY_LIST;
            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
        }
        break;

    case SHOP_STATE_EXIT:
        if (MenuShopWork->stateFlags & SHOP_FLAG_STATE_ENTERED) {
            MenuShopWork->waitFrames = SHOP_WAIT_EXIT;
        }
        if (MenuShopWork->waitFrames != 0) {
            break;
        }
        MenuShopWork->nextState = SHOP_STATE_END;
        break;
    }
    MenuShopWork->stateFlags &= 0xFD;
    MenuShopDebugDraw();
}

/*
 * The read of shopdata.bin. The original read it with MenuLoadFile and waited for
 * MenuLoadSync to fall to zero. That count only covers reads that have started, and the
 * port's MenuFontLoad (window_tex_load.c) starts the font read without the menu's callback,
 * so the reads queued behind it are not counted yet and the count can be zero before the
 * table arrives. The shop counts its table's read through the menu's count as the original
 * did and also waits for the end of that read.
 */
static int MenuShopDataLoaded;

static void MenuShopDataLoadCallback(int event, int value) {
    switch (event) {
    case CD_EVENT_SIZE: ++x1_MenuLoadCount; break;
    case CD_EVENT_DONE:
        --x1_MenuLoadCount;
        MenuShopDataLoaded = 1;
        break;
    case -1:
    case -2:
        x1_MenuLoadCount = event;
        MenuShopDataLoaded = 1;
        break;
    }
    (void)value;
}

/*
 * 1 when the screen can run as a draw run (main/step_loop.h) in its present state: after the
 * first whole pass, until the shop ends, and while every menu model task can be drawn without
 * its logic. Every task of the screen draws what it drew, its list included, with its slides
 * and fades where the picture has reached.
 */
static int MenuShopDrawable(void) {
    if (!MenuShopPassed || MenuShopScreenWork == 0 || MenuShopWork == 0) {
        return 0;
    }
    if (MenuShopWork->state == 0 || MenuShopWork->state == SHOP_STATE_END) {
        return 0;
    }
    return x1_MenuTasksDrawable();
}

/*
 * Runs the shop menu for `shopType` (1-based row of the shop data): sets up the
 * workspace and the UI tasks, loads the data, then runs MenuShopCore until the
 * shop reaches SHOP_STATE_END.
 */
void x1_MenuShopMain(int shopType) {
    X1StepPass shopPass = X1_STEP_PASS_INIT;
    int partyIds[16];
    unsigned char *workspace;
    unsigned char *modelMemory;
    MenuShopScreen *screen;
    int memberIndex;
    int unitCount;

    /* Copies the field picture into the draw buffer, which the renderer keeps by itself, and
     * after the menu flag is set into the flip buffer (main/end_print.c), so that the frozen
     * field stays behind the shop. */
    x1_endPrintDirectFrameCopy(0, x1_sRender.width << 5, x1_sRender.height << 5);
    x1_GameLoopState.flags |= GAME_FLAG_UMN;
    x1_xglSleep();
    x1_endPrintInit();
    x1_GameLoopState.flags |= GAME_FLAG_UMN;
    x1_MenuCfTaikiPush();
    x1_MenuGameDataPush();
    x1_xglStudioChange(0);
    x1_endPrintDirectFrameCopy(0, x1_sRender.height << 5, x1_sRender.flip_base << 5);

    /* The work area after the menu's: the shop table, the control block, the background
     * tasks, the scheduler and the work record of each task, in the original's order. */
    workspace = __builtin_align_up((unsigned char *)x1_MenuWorkEndGet(), 128);
    ShopDataBufTop = workspace;
    MenuShopWork = (MenuShopWorkData *)__builtin_align_up(workspace + SHOP_DATA_BUFFER_SIZE, 2048);
    workspace = (unsigned char *)(MenuShopWork + 1);
    memset(MenuShopWork, 0, sizeof(*MenuShopWork));
    workspace = x1_MenuBgTaskInit(workspace, 3);
    MenuShopTask = (XglTaskScheduler *)workspace;
    workspace = x1_xglTaskInitial(workspace, SHOP_TASK_COUNT, 0);
    screen = __builtin_align_up((MenuShopScreen *)workspace, _Alignof(MenuShopScreen));
    workspace = (unsigned char *)(screen + 1);

    /* Create the UI tasks, each on its own work record. */
    MenuShopTaskAdd(MenuShopPas, &screen->pas);
    MenuShopTaskAdd(MenuShopInfo, &screen->info);
    MenuShopTaskAdd(MenuShopList, &screen->list);
    MenuShopWinSP = &screen->list.window;
    MenuShopTaskAdd(MenuShopSelect, &screen->select);
    MenuShopTaskAdd(MenuShopEx, &screen->ex);
    MenuShopTaskAdd(MenuShopEx2, &screen->ex2);
    MenuShopTaskAdd(MenuShopEx02, &screen->ex02);
    MenuShopTaskAdd(MenuShopSeisan, &screen->seisan);
    MenuShopTaskAdd(MenuShopSeisan02, &screen->seisan02);
    MenuShopTaskAdd(MenuShopIcon, &screen->icon);
    MenuShopTaskAdd(MenuShopParameter, &screen->parameter);
    MenuShopTaskAdd(MenuShopLine, &screen->line);
    MenuShopTaskAdd(MenuShopModelMain, 0);
    workspace = x1_MenuModelInit(workspace);

    modelMemory = x1_GameResourceWorkAlloc(SHOP_MODEL_MEMORY_SIZE);
    x1_xglStudioChange(0);
    x1_MenuModelMemoryInit(modelMemory, SHOP_MODEL_MEMORY_SIZE);
    x1_MenuModelMemorySet(20);
    x1_MenuModelMenuMotionLoad();
    x1_MenuWorkEndCheck();
    x1_MenuLoadInit();
    x1_endBackTexDraw((unsigned char *)-1);
    x1_xglSleep();
    x1_MenuFontLoad(1, 1);
    x1_WindowTexLoad(0, 0x10001);
    x1_WindowTexLoad(0, 0x10002);
    MenuShopDataLoaded = 0;
    x1_xglCdReadFileCallback(x1_menuShopDataPath, ShopDataBufTop, 1, MenuShopDataLoadCallback);
    x1_xglSoundEffectNormalID(SE_DECIDE, 0);

    /* One pass per logic frame while the reads end. The background's fade is drawn at the part
     * reached on the frames between passes, which change nothing else. */
    for (;;) {
        int run = x1_StepPassBegin(&shopPass);

        x1_StepPassDrawable(&shopPass, 1);
        if (!run && !x1_StepDrawRun) {
            x1_StepPassEnd(&shopPass);
            continue;
        }
        if (run && !(x1_MenuLoadSync() != 0 || MenuShopDataLoaded == 0)) {
            break;
        }
        x1_MenuBgTaskMain();
        x1_StepPassEnd(&shopPass);
    }
    x1_StepPassLeave(&shopPass);
    shopPass = (X1StepPass)X1_STEP_PASS_INIT;

    memcpy(&ShopData, ShopDataBufTop + (shopType - 1) * sizeof(MenuShopData), sizeof(MenuShopData));
    if (shopType == SHOP_TYPE_SELL_ONLY)
        MenuShopWork->noCategories = 1;
    if (shopType == 6 && x1_MenuEquipStealMaskCheck() == 1)
        MenuShopWork->noCategories = 1;
    x1_MenuShopAgwsListChange();
    MenuShopWork->nextState = SHOP_STATE_MODE_SELECT;
    x1_MenuKeepSelectReset();
    MenuShopWork->partyCount = x1_PartyAllPartyGet(partyIds, 1);
    for (memberIndex = 0; memberIndex < MenuShopWork->partyCount; memberIndex++)
        MenuShopWork->partyIds[memberIndex] = (short)partyIds[memberIndex];
    MenuShopWork->unitCount = x1_PartyAgwsGet(partyIds);
    for (memberIndex = 0; memberIndex < MenuShopWork->unitCount; memberIndex++)
        MenuShopWork->unitIds[memberIndex] = (short)partyIds[memberIndex];
    unitCount = MenuShopWork->unitCount;

    if (unitCount != 0 && ShopData.records[SHOP_RECORD_FRAME].ids[0] != 0)
        MenuShopWork->equipmentStatus = 1;
    else
        MenuShopWork->equipmentStatus = 0;
    if (ShopData.tail.agwsSlots[0] != 0)
        MenuShopWork->modelBreakPending = 1;
    else
        MenuShopWork->modelBreakPending = 0;
    x1_MenuScenarioNo = x1_MenuScenarioNoGet();

    MenuShopScreenWork = screen;
    MenuShopPassed = 0;

    /* One pass per logic frame, run at once for a press (main/step_loop.h). A frame without a
     * pass draws the screen as a draw run while it can. */
    for (;;) {
        int run = x1_StepPassBegin(&shopPass);

        x1_StepPassDrawable(&shopPass, MenuShopDrawable());
        if (!run && !x1_StepDrawRun) {
            x1_StepPassEnd(&shopPass);
            continue;
        }
        if (!x1_StepDrawRun) {
            x1_GameSnapShotCheck();
            if (MenuShopWork->state == SHOP_STATE_END) {
                break;
            }
            x1_MenuShopCore();
        } else {
            MenuShopDebugDraw();
        }
        x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
        x1_MenuBgTaskMain();
        x1_nmlModelFlush();
        x1_xglTaskExecute(MenuShopTask);
        if (!x1_StepDrawRun) {
            x1_MenuModelMain();
            MenuShopPassed = 1;
        } else {
            /* The menu models enter their actors again with the pose of the pass. Their loader
             * has no part in a draw run. */
            x1_xglTaskExecute(x1_MenuModelTask);
        }
        x1_StepPassEnd(&shopPass);
    }
    x1_StepPassLeave(&shopPass);
    MenuShopScreenWork = 0;

    x1_MenuLoadCancel();
    x1_MenuBgTaskBreak();
    MenuShopWork->state = SHOP_STATE_END;
    x1_xglTaskExecute(MenuShopTask);
    if (MenuShopWork->modelBreakPending != 0)
        x1_MenuModelAllBreak();
    x1_MenuCfTaikiPop();
    x1_MenuFontLoad(0, 0);
    x1_WindowTexLoad(0, 0);
    x1_GameResourceWorkReload();
    x1_GameCfPlayerLoadResource(1);
    x1_MenuGameDataPop();
    x1_GameLoopState.flags &= ~GAME_FLAG_UMN;
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
/* MenuShopModelMain sets the model camera's position to this vector. */
const DoublewordAlignedVector4 x1_menuShopModelCameraVector = {-2.0f, 1.8f, 8.5f, 1.0f};

/* MenuShopInfo copies this pair and chooses the AG or VX maker prompt. */
const char *x1_menuShopMakerNames[2] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_HYAMS_MAKER_TEXT),
                                        X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_VECTOR_MAKER_TEXT)};

const char *x1_menuShopMainPromptTexts[4] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_ITEMS_WEAPONS_TEXT),
                                             X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_SELL_ITEMS_WEAPONS_TEXT),
                                             X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_TUNE_AGWS_TEXT),
                                             X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_QUIT_TEXT)};

const char *x1_menuShopQuantityPromptTexts[4] = {
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_ITEMS_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_SELL_ITEMS_TEXT),
    X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_SELECT_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_QUANTITY_PROMPT_TEXT)};

const char *x1_menuShopFramePromptTexts[4] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_FRAME_DESCRIPTION_TEXT),
                                              X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_BUY_GENERATOR_DESCRIPTION_TEXT),
                                              X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_RESTORE_FHP_DESCRIPTION_TEXT),
                                              X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_QUIT_TEXT)};

const MenuShopSortOptionTable x1_menuShopSortOptionTable = {
    .entries = {{.type = 1, .unmodeled_01 = {0, 0, 0}, .order = 0},
                {.type = 4, .unmodeled_01 = {0, 0, 0}, .order = -1},
                {.type = 16, .unmodeled_01 = {0, 0, 0}, .order = -1},
                {.type = 8, .unmodeled_01 = {0, 0, 0}, .order = -1},
                {.type = 4, .unmodeled_01 = {0, 0, 0}, .order = -2},
                {.type = 16, .unmodeled_01 = {0, 0, 0}, .order = -2},
                {.type = 8, .unmodeled_01 = {0, 0, 0}, .order = -2},
                {.type = 2, .unmodeled_01 = {0, 0, 0}, .order = -1},
                {.type = 2, .unmodeled_01 = {0, 0, 0}, .order = -1}}};

const MenuShopRowCountTable x1_menuShopRowCountTable = {
    .values = {11, 9, 9, 9, 6, 9, 9, 4, 3, 11, 7, 9, 9, 6, 9, 9, 4, 3}};

const char x1_menuShopDebugModeFormat[16] = "tra  %3d";

const char x1_menuShopDebugCategoryFormat[16] = "cate %3d";

const char x1_menuShopDebugListFormat[16] = "list %3d";

const char x1_menuShopDebugUnitSelectionFormat[16] = "ag_sl %3d";

const char x1_menuShopDataPath[40] = "data\\endou\\shop\\shopdata.bin";

const float x1_menuShopIconScaleGrowStep = 0.20000000298023224f;

const float x1_menuShopIconScaleShrinkStep = 0.20000000298023224f;

const char x1_menuShopBlankText[8] = "";

const MenuShopParameterDigits8 x1_menuShopCharacterDigitsTable[1] = {{.digits = {3, 3, 3, 3, 2, 2, 2, 3}}};

const char *x1_menuShopUnitCountPromptTexts[3] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_IS_TEXT),
                                                  X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_GOLD_UNIT_TEXT),
                                                  X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_UNIT_OF_TEXT)};

const char *x1_menuShopPurchasedPromptTexts[3] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_UNIT_OF_TEXT),
                                                  X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_PURCHASED_TEXT),
                                                  X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_SOLD_TEXT)};

const char *x1_menuShopExchangePromptTexts[8] = {X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_FHP_FULLY_RESTORED_TEXT),
                                                 X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_EQUIPPED_WITH_TEXT),
                                                 X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_PERIOD_TEXT),
                                                 X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_EXCHANGE_WITH_TEXT),
                                                 X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_POSSESSIVE_FRAME_TEXT),
                                                 X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_POSSESSIVE_GENERATOR_TEXT),
                                                 X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_EXCHANGED_WITH_TEXT),
                                                 X1_TEXT_CELL(X1_TEXT_MAIN_MENU_SHOP_FHP_HAS_BEEN_RESTORED_TEXT)};

const MenuShopSortTable x1_menuShopRecordSortTable = {{{ShopData.records[0].ids, 1, 20},
                                                       {ShopData.records[1].ids, 3, 20},
                                                       {ShopData.records[2].ids, 5, 20},
                                                       {ShopData.records[3].ids, 4, 20},
                                                       {ShopData.records[4].ids, 3, 20},
                                                       {ShopData.records[5].ids, 5, 20},
                                                       {ShopData.records[6].ids, 4, 20},
                                                       {ShopData.tail.agwsSlots, 7, 4},
                                                       {0, 0, 0},
                                                       {ShopData.records[7].ids, 11, 20},
                                                       {ShopData.records[8].ids, 12, 20}}};

const MenuShopIconIds x1_menuShopIconSpriteTable = {
    {0x0109, 0x010a, 0x0322, 0x0324, 0x0325, 0x0328, 0x0326, 0x0327, 0x0329, 0x032a, 0x0323}};

/* Text: . \x1F */
char x1_menuShopPeriodEndText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_SHOP_PERIOD_END_TEXT);

MenuShopParameterDigits7 x1_menuShopAgwsDigitsTable[1] = {{{4, 3, 3, 3, 2, 2, 3}}};

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[0], X1_TEXT_MAIN_MENU_SHOP_STORE_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[1], X1_TEXT_MAIN_MENU_SHOP_BUY_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[2], X1_TEXT_MAIN_MENU_SHOP_SELL_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[3], X1_TEXT_MAIN_MENU_SHOP_ITEMS_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[4], X1_TEXT_MAIN_MENU_SHOP_CHARACTER_WEAPONS_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[5], X1_TEXT_MAIN_MENU_SHOP_CHARACTER_ACCESSORIES_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[6], X1_TEXT_MAIN_MENU_SHOP_CHARACTER_AMMO_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[7], X1_TEXT_MAIN_MENU_SHOP_AGWS_WEAPONS_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[8], X1_TEXT_MAIN_MENU_SHOP_AGWS_ACCESSORIES_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[9], X1_TEXT_MAIN_MENU_SHOP_AGWS_AMMO_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[10], X1_TEXT_MAIN_MENU_SHOP_AGWS_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[11], X1_TEXT_MAIN_MENU_SHOP_CARDS_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[12], X1_TEXT_MAIN_MENU_SHOP_AGWS_TUNING_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[13], X1_TEXT_MAIN_MENU_SHOP_FHP_RESTORATION_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[14], X1_TEXT_MAIN_MENU_SHOP_BUY_FRAME_TEXT),
    X1_TEXT_POINTER_CELL(msg00_0_0036DAF0[15], X1_TEXT_MAIN_MENU_SHOP_BUY_GENERATOR_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_0036DB30[0], X1_TEXT_MAIN_MENU_SHOP_BUY_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_0036DB30[1], X1_TEXT_MAIN_MENU_SHOP_SELL_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_0036DB30[2], X1_TEXT_MAIN_MENU_SHOP_AGWS_TUNING_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_0036DB30[3], X1_TEXT_MAIN_MENU_SHOP_QUIT_TEXT_2),
    X1_TEXT_POINTER_CELL(msg00_1_0036DB30[4], X1_TEXT_MAIN_MENU_SHOP_BUY_FRAME_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_0036DB30[5], X1_TEXT_MAIN_MENU_SHOP_BUY_GENERATOR_COMMAND_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_0036DB30[6], X1_TEXT_MAIN_MENU_SHOP_RESTORE_FHP_TEXT),
    X1_TEXT_POINTER_CELL(msg00_1_0036DB30[7], X1_TEXT_MAIN_MENU_SHOP_QUIT_TEXT_2),
    X1_TEXT_POINTER_CELL(msg01_2_0036DB50[0], X1_TEXT_MAIN_MENU_SHOP_BUY_IT_PROMPT_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036DB50[1], X1_TEXT_MAIN_MENU_SHOP_SELL_IT_PROMPT_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036DB50[2], X1_TEXT_MAIN_MENU_SHOP_RESTORE_IT_PROMPT_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036DB50[3], X1_TEXT_MAIN_MENU_SHOP_YES_NO_TEXT),
    X1_TEXT_POINTER_CELL(msg00_4_0036DB60[0], X1_TEXT_MAIN_MENU_SHOP_PRICE_COLUMN_TEXT),
    X1_TEXT_POINTER_CELL(msg00_4_0036DB60[1], X1_TEXT_MAIN_MENU_SHOP_STOCK_COLUMN_TEXT),
    X1_TEXT_POINTER_CELL(msg00_5_0036DB68[0], X1_TEXT_MAIN_MENU_SHOP_STOCK_TEXT),
    X1_TEXT_POINTER_CELL(msg00_5_0036DB68[1], X1_TEXT_MAIN_MENU_SHOP_MONEY_TEXT),
    X1_TEXT_POINTER_CELL(msg00_5_0036DB68[2], X1_TEXT_MAIN_MENU_SHOP_TARGET_TEXT),
    X1_TEXT_POINTER_CELL(msg00_5_0036DB68[3], X1_TEXT_MAIN_MENU_SHOP_EQUIP_TEXT),
    X1_TEXT_POINTER_CELL(msg00_5_0036DB68[4], X1_TEXT_MAIN_MENU_SHOP_PRICE_TEXT),
    X1_TEXT_POINTER_CELL(msg00_6[0], X1_TEXT_MAIN_MENU_SHOP_BUY_TEXT),
    X1_TEXT_POINTER_CELL(msg00_6[1], X1_TEXT_MAIN_MENU_SHOP_SELL_TEXT),
    X1_TEXT_POINTER_CELL(msg00_6[2], X1_TEXT_MAIN_MENU_SHOP_PAY_TEXT),
    X1_TEXT_POINTER_CELL(msg01_7[0], X1_TEXT_MAIN_MENU_SHOP_STOCK_TEXT),
    X1_TEXT_POINTER_CELL(msg01_7[1], X1_TEXT_MAIN_MENU_SHOP_TOTAL_TEXT),
    X1_TEXT_POINTER_CELL(msg01_7[2], X1_TEXT_MAIN_MENU_SHOP_MONEY_TEXT),
    X1_TEXT_POINTER_CELL(msg01_7[3], X1_TEXT_MAIN_MENU_SHOP_RESULT_TEXT),
    X1_TEXT_POINTER_CELL(msg01_8_0036DBA0[0], X1_TEXT_MAIN_MENU_SHOP_MONEY_TEXT),
    X1_TEXT_POINTER_CELL(msg01_8_0036DBA0[1], X1_TEXT_MAIN_MENU_SHOP_RESULT_TEXT),
    X1_TEXT_POINTER_CELL(msg00_9[0], X1_TEXT_MAIN_MENU_SHOP_STR_TEXT),
    X1_TEXT_POINTER_CELL(msg00_9[1], X1_TEXT_MAIN_MENU_SHOP_VIT_TEXT),
    X1_TEXT_POINTER_CELL(msg00_9[2], X1_TEXT_MAIN_MENU_SHOP_EATK_TEXT),
    X1_TEXT_POINTER_CELL(msg00_9[3], X1_TEXT_MAIN_MENU_SHOP_EDEF_TEXT),
    X1_TEXT_POINTER_CELL(msg00_9[4], X1_TEXT_MAIN_MENU_SHOP_DEX_TEXT),
    X1_TEXT_POINTER_CELL(msg00_9[5], X1_TEXT_MAIN_MENU_SHOP_EVA_TEXT),
    X1_TEXT_POINTER_CELL(msg00_9[6], X1_TEXT_MAIN_MENU_SHOP_AGL_TEXT),
    X1_TEXT_POINTER_CELL(msg01_10[0], X1_TEXT_MAIN_MENU_SHOP_FHP_TEXT),
    X1_TEXT_POINTER_CELL(msg01_10[1], X1_TEXT_MAIN_MENU_SHOP_DPOW_TEXT),
    X1_TEXT_POINTER_CELL(msg01_10[2], X1_TEXT_MAIN_MENU_SHOP_PARM_TEXT),
    X1_TEXT_POINTER_CELL(msg01_10[3], X1_TEXT_MAIN_MENU_SHOP_EARM_TEXT),
    X1_TEXT_POINTER_CELL(msg01_10[4], X1_TEXT_MAIN_MENU_SHOP_AGL_TEXT),
    X1_TEXT_POINTER_CELL(msg01_10[5], X1_TEXT_MAIN_MENU_SHOP_WAGL_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopMakerNames[0], X1_TEXT_MAIN_MENU_SHOP_HYAMS_MAKER_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopMakerNames[1], X1_TEXT_MAIN_MENU_SHOP_VECTOR_MAKER_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopMainPromptTexts[0], X1_TEXT_MAIN_MENU_SHOP_BUY_ITEMS_WEAPONS_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopMainPromptTexts[1], X1_TEXT_MAIN_MENU_SHOP_SELL_ITEMS_WEAPONS_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopMainPromptTexts[2], X1_TEXT_MAIN_MENU_SHOP_TUNE_AGWS_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopMainPromptTexts[3], X1_TEXT_MAIN_MENU_SHOP_QUIT_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopQuantityPromptTexts[0], X1_TEXT_MAIN_MENU_SHOP_BUY_ITEMS_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopQuantityPromptTexts[1], X1_TEXT_MAIN_MENU_SHOP_SELL_ITEMS_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopQuantityPromptTexts[2], X1_TEXT_MAIN_MENU_SHOP_SELECT_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopQuantityPromptTexts[3], X1_TEXT_MAIN_MENU_SHOP_QUANTITY_PROMPT_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopFramePromptTexts[0], X1_TEXT_MAIN_MENU_SHOP_BUY_FRAME_DESCRIPTION_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopFramePromptTexts[1], X1_TEXT_MAIN_MENU_SHOP_BUY_GENERATOR_DESCRIPTION_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopFramePromptTexts[2], X1_TEXT_MAIN_MENU_SHOP_RESTORE_FHP_DESCRIPTION_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopFramePromptTexts[3], X1_TEXT_MAIN_MENU_SHOP_QUIT_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopUnitCountPromptTexts[0], X1_TEXT_MAIN_MENU_SHOP_IS_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopUnitCountPromptTexts[1], X1_TEXT_MAIN_MENU_SHOP_GOLD_UNIT_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopUnitCountPromptTexts[2], X1_TEXT_MAIN_MENU_SHOP_UNIT_OF_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopPurchasedPromptTexts[0], X1_TEXT_MAIN_MENU_SHOP_UNIT_OF_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopPurchasedPromptTexts[1], X1_TEXT_MAIN_MENU_SHOP_PURCHASED_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopPurchasedPromptTexts[2], X1_TEXT_MAIN_MENU_SHOP_SOLD_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopExchangePromptTexts[0], X1_TEXT_MAIN_MENU_SHOP_FHP_FULLY_RESTORED_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopExchangePromptTexts[1], X1_TEXT_MAIN_MENU_SHOP_EQUIPPED_WITH_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopExchangePromptTexts[2], X1_TEXT_MAIN_MENU_SHOP_PERIOD_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopExchangePromptTexts[3], X1_TEXT_MAIN_MENU_SHOP_EXCHANGE_WITH_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopExchangePromptTexts[4], X1_TEXT_MAIN_MENU_SHOP_POSSESSIVE_FRAME_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopExchangePromptTexts[5], X1_TEXT_MAIN_MENU_SHOP_POSSESSIVE_GENERATOR_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopExchangePromptTexts[6], X1_TEXT_MAIN_MENU_SHOP_EXCHANGED_WITH_TEXT),
    X1_TEXT_POINTER_CELL(x1_menuShopExchangePromptTexts[7], X1_TEXT_MAIN_MENU_SHOP_FHP_HAS_BEEN_RESTORED_TEXT),
    X1_TEXT_ARRAY_CELL(x1_menuShopPeriodEndText, X1_TEXT_MAIN_MENU_SHOP_PERIOD_END_TEXT),
};
X1_TEXT_CELLS(x1_text_cells)
