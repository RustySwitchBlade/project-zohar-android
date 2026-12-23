#include "common.h"
#include "shared.h"
#include "sdv.h"
#include "main/xgl_cd.h"
#include "main/menu_1.h"
#include "main/map_1.h"
#include "menu_1.h"
#include "main/party.h"
#include "main/data.h"
#include "main/res_get_path.h"
#include "main/xgl_mc.h"
#include "x1_original_defect.h"
#include "zohar/zlog.h"
#include "main/save_block.h"
#include "ov01/data_unit_org_get.h"
#include "x1_text.h"

/* Event flags tested through xglFlagsGet. */
#define MENU_FLAG_SHION_MWS 0x3FF
#define MENU_FLAG_EQUIP_STEAL_MASK 0x3F9

/* Scenario numbers that gate menu behaviour (MenuScenarioNoGet). */
#define MENU_SCENARIO_RANGE_COUNT 5
#define MENU_SCENARIO_MWS_GATE 10
#define MENU_SCENARIO_ZIGGY_NAMED 108

/* The MWS key event item and Shion's MWS weapon id. */
#define MENU_EVENT_ITEM_SHION_MWS 10
#define MENU_WEAPON_SHION_MWS 0x45


/* mapex.bin: info texts, then item names at +0x3C0, then map names at +0x540. */
#define MAPEX_ITEM_NAME_OFFSET 0x3C0
#define MAPEX_MAP_NAME_OFFSET 0x540
#define MAPEX_BUFFER_SIZE 0x2000
#define SAVEMAP_BUFFER_SIZE 0x1000
#define SAVEMAP_ENTRY_COUNT 0x25
#define SAVEMAP_NAME_SIZE 0x21

/* Size of the MenuNumberTextGet output: at most ten digits plus the terminator. */
#define MENU_NUMBER_TEXT_SIZE 0x18
#define MENU_NUMBER_MAX_DIGITS 10

/* Face table sizes: the large and AGWS tables hold 12 entries, the small
 * character table 16. */
#define MENU_FACE_CHAR_COUNT 12
#define MENU_FACE_SMALL_COUNT 16
#define MENU_FACE_KOSMOS_SMALL 0x401
#define MENU_FACE_KOSMOS_LARGE 0xC01

#define MENU_CHAR_NAME_COUNT 30
#define MENU_TAG_COUNT 9
#define MENU_PARA_COUNT 8

/* WeaponStatus.flags: the weapon is a gun that consumes bullets. */
#define WEAPON_FLAG_NEEDS_BULLETS 0x100

/* Equipment slots per character record. */
#define MENU_WEAPON_SLOT_COUNT 3
#define MENU_ACCESSORY_SLOT_COUNT 3
#define MENU_SKILL_SLOT_COUNT 3
#define MENU_ETHER_SLOT_COUNT 12

/* Total equipWeight the equipped weapons may add up to. */
#define MENU_EQUIP_WEIGHT_LIMIT 3
#define MENU_EQUIP_WEIGHT_LIMIT_AG_05 2

/*
 * Mount codes of opt_mnt_tbl: the code of equip-mask bit N of a weapon record
 * (bits 0-3 are 0x20-0x23, bits 4-7 are 0x18-0x1B).
 */
#define MENU_MOUNT_BIT_COUNT 8
/* Equip-mask (mountMask) bits, with the pair masks for bits 0/1 and 4/5. */
enum MenuMountMask {
    MENU_MOUNT_MASK_BIT0 = 0x1,
    MENU_MOUNT_MASK_BIT1 = 0x2,
    MENU_MOUNT_MASK_BIT3 = 0x8,
    MENU_MOUNT_MASK_BIT4 = 0x10,
    MENU_MOUNT_MASK_BIT5 = 0x20,
    MENU_MOUNT_MASK_BIT7 = 0x80,
    MENU_MOUNT_MASK_LOW = 0x0F,
    MENU_MOUNT_MASK_HIGH = 0xF0,
    MENU_MOUNT_MASK_PAIR_LOW = MENU_MOUNT_MASK_BIT0 | MENU_MOUNT_MASK_BIT1,
    MENU_MOUNT_MASK_PAIR_HIGH = MENU_MOUNT_MASK_BIT4 | MENU_MOUNT_MASK_BIT5
};

enum MenuMountCode {
    MENU_MOUNT_CODE_BIT0 = 0x20,
    MENU_MOUNT_CODE_BIT1 = 0x21,
    MENU_MOUNT_CODE_BIT2 = 0x22,
    MENU_MOUNT_CODE_BIT3 = 0x23,
    MENU_MOUNT_CODE_BIT4 = 0x18,
    MENU_MOUNT_CODE_BIT5 = 0x19,
    MENU_MOUNT_CODE_BIT6 = 0x1A,
    MENU_MOUNT_CODE_BIT7 = 0x1B
};

/* Price rate classes: rate[] holds one multiplier per class. */
#define MENU_PRICE_RATE_COUNT 5
#define MENU_RATE_ITEM 0
#define MENU_RATE_AGWS 1
#define MENU_RATE_AGWS_WEAPON 2
#define MENU_RATE_AGWS_ACCESSORY 3
#define MENU_RATE_CHARACTER_GEAR 4

/* Id ranges. Event items 53-55 are the purchasable ones (boxPriceTable). */
#define MENU_ITEM_ID_END 73
#define MENU_EVENT_ITEM_LAST 254
#define MENU_EVENT_ITEM_SHOP_FIRST 53
#define MENU_EVENT_ITEM_SHOP_LAST 55
#define MENU_EVENT_ITEM_SHOP_COUNT 3
#define MENU_WEAPON_ID_COUNT 115
#define MENU_BULLET_ID_CHARACTER_LAST 63
#define MENU_BULLET_ID_AGWS_FIRST 64
#define MENU_BULLET_ID_LAST 178
#define MENU_ACCESSORY_AGWS_FIRST 129
#define MENU_ACCESSORY_ID_END 181
#define MENU_SKILL_ID_END 91
#define MENU_ETHER_ID_END 80

/* MenuSortSet buffers: two lists of up to 255 entries plus the terminator. */
#define MENU_LIST_COUNT 2
#define MENU_LIST_CAPACITY 0x100
#define MENU_LIST_NO_DATA_AMOUNT (-1)
#define MENU_LIST_MODE_SHOP (-0xA)

/* weaponRanges rows: one per character id - 1, then the AGWS and all-character
 * ranges that MenuSortSet picks for the AGWS / character filter. */
#define MENU_WEAPON_RANGE_COUNT 9
#define MENU_WEAPON_RANGE_AGWS 7
#define MENU_WEAPON_RANGE_ALL_CHARACTERS 8

/* MenuFileNameGet: resource kinds, extension, base path and motion name
 * indices, and model id layout (kind in the top nibble). */
#define MENU_FILE_NAME_SIZE 0x80
#define MENU_FILE_MODEL_LEX 0
#define MENU_FILE_MODEL_XTX 1
#define MENU_FILE_MODEL_JNT 2
#define MENU_FILE_MOTION 3
#define MENU_FILE_MODEL2_LEX 4
#define MENU_FILE_MODEL2_JNT 5
#define MENU_EXT_LEX 0
#define MENU_EXT_JNT 2
#define MENU_EXT_FPK 3
#define MENU_EXT_BIN 4
#define MENU_PATH_MOTION 0
#define MENU_PATH_YAMAMOTO_MOT 1
#define MENU_PATH_ROBO_ETC 2
#define MENU_CHARMOT_MEQP 0
#define MENU_CHARMOT_UKN_G 1
#define MENU_CHARMOT_AGWS 2
#define MENU_MODEL_KIND_CHARACTER 0
#define MENU_MODEL_KIND_AGWS 2
#define MENU_MODEL_KIND_MONSTER 4
#define MENU_MODEL_ID_UKN_AGWS 0x2201
#define MENU_MODEL_ID_MONSTER_BASE 0x4000
#define MENU_MODEL_ID_MONSTER_ALIAS 0x4037
#define MENU_MONSTER_ALIAS_MOTION_ID 114
#define MENU_MODEL2_ID_OFFSET 0x10000

typedef struct MenuNumberDigits {
    const char *text[10];
} MenuNumberDigits;


struct MenuScenarioRange {
    int scenario;
    int flag;
    int minimumFlag;
};

struct MenuScenarioRangeSet {
    struct MenuScenarioRange ranges[MENU_SCENARIO_RANGE_COUNT];
};

struct MenuScenarioTable {
    struct MenuScenarioRangeSet rangeSet;
    unsigned char unmodeled_3c[4];
};

extern MenuNumberDigits x1_numberDigitTexts;
extern const char x1_numberEmptyText[];
extern const unsigned short x1_largeFaceTable[MENU_FACE_CHAR_COUNT];
extern const unsigned short x1_largeAgwsFaceTable[MENU_FACE_CHAR_COUNT];
extern const unsigned short x1_smallFaceTable[MENU_FACE_SMALL_COUNT];
extern const unsigned short x1_smallAgwsFaceTable[MENU_FACE_CHAR_COUNT];
static void (*f_11[])();
static const char *f_base_14[];
static const char *f_exten_15[];
static const char *f_ukn_name_16[];
static const char *f_char_mot_17[];
static char *f_mons_mot_18[];
extern char x1_noneName[5];
extern const unsigned char x1_blankText[1];

extern const int x1_wpnMountIdTable[8];

extern const int x1_boxPriceTable[MENU_EVENT_ITEM_SHOP_COUNT];
extern char x1_toText[8];
extern char x1_targetText[8];
extern char x1_fromText[8];
extern char x1_userText[8];
extern char x1_menu1ReserveText[8];
extern char x1_evasionText[8];
extern char x1_epText[8];
extern char x1_menu1HpText[8];
extern char x1_evaText[8];
extern char x1_dexText[8];
extern char x1_edefText[8];
extern char x1_eatkText[8];
extern char x1_vitText[8];
extern char x1_strText[8];
extern char x1_bunnieName[7];
extern char x1_ag06Name[6];
extern char x1_ag05Name[6];
extern char x1_ag04Name[6];
extern char x1_ag03Name[6];
extern char x1_ag02Name[6];
extern char x1_ag01Name[6];
extern char x1_vx4000Name[8];
extern char x1_vx05Name[6];
extern char x1_vx9000Name[8];
extern char x1_vx7000Name[8];
extern char x1_bic16Name[7];
extern char x1_bic15Name[7];
extern char x1_bic14Name[7];
extern char x1_bic13Name[7];
extern char x1_soldierName[8];
extern char x1_maryName[5];
extern char x1_virgilName[7];
extern char x1_jrName[4];
extern char x1_momoName[5];
extern char x1_menu1ZiggyName[6];
extern char x1_shionName[6];
extern char x1_kosMosName[8];
extern char x1_chaosName[6];
extern const char x1_binExtension[5];
extern const char x1_menu1FpkExtension[5];
extern const char x1_jntExtension[5];
extern const char x1_xtxExtension[5];
extern const char x1_lexExtension[5];
extern const char x1_ukunBName[6];
extern const char x1_ukunSName[6];
extern const char x1_uknGName[6];
typedef struct SaveMapNameEntry {
    unsigned char names[2][SAVEMAP_NAME_SIZE];
    short map_id;
    unsigned char unknown[2];
} SaveMapNameEntry;

extern unsigned char *x1_map_ex_text;
extern SaveMapNameEntry *x1_save_map_text;
extern const char x1_roboEtcPath[15];
extern const char x1_yamamotoMotPath[19];
extern const char x1_motionPath[13];
extern const char x1_menuAgwsName[9];
extern const char x1_mtnMeqpName[9];
extern char x1_gunoMotionName[9];

int x1_OptMntToPosEquip(int mountCode);

int x1_xglFlagsGet(int bitOffset, int bitCount);

/* MenuLoadFile is declared in window_tex_load.h. */
extern void x1_MenuLoadFile(const char *name, void *buffer);

extern WpnRecord *x1_dataWpnGet(int weaponId);
/* The records of the battle data are read through the menu's views of them. */
extern struct AttRecord *x1_dataAttGet(int entry);
extern struct AccRecord *x1_dataAccGet(int entry);
extern struct ItmRecord *x1_dataItmGet(int entry);
extern struct FrmRecord *x1_dataFrmGet(int entry);
extern struct EngRecord *x1_dataEngGet(int entry);
extern void *x1_dataUnitOrgGet(int unitOrgId);
extern short x1_dataSpecLearnGet(int characterId, int specialId);
extern int x1_dataEtherLearnGet(int cid, int techniqueId);
extern int x1_dataSkillLearnGet(int cid, int skillId);
extern const char **x1_dataEthNameGet(int ethId);
extern const char **x1_dataItmNameGet(int index);
extern const char **x1_dataSklNameGet(int index);
extern const char **x1_dataAccNameGet(int index);
extern const char **x1_dataWepNameGet(int index);
extern const char **x1_dataBltNameGet(int index);
extern const char **x1_dataSpcNameGet(int index);
extern const char **x1_dataEngNameGet(int index);
extern const char **x1_dataFrmNameGet(int index);
extern char *x1_dataEvtItmNameGet(int index);
const char *x1_MenuCharNameGet(unsigned int charId);
static void MenuSortSubType00(int *first, int *second);
static void MenuSortSubType01(int *first, int *second);
static void MenuSortSubType02(int *first, int *second);
static void MenuSortSubType03(int *first, int *second);
static void MenuSortSubType04(int *first, int *second);
static void MenuSortSubType05(int *first, int *second);
extern struct CalcCharParaData *x1_calcTotalParaMenu(int charaId, int *attack, int *defense);

const struct MenuScenarioTable x1_scenarioRangeTable[1] = {
    {{{{500, 500, 500}, {400, 400, 399}, {399, 399, 300}, {197, 197, 100}, {56, 56, 1}}}, 0}};

/* The digit texts MenuNumberTextGet joins. The original kept them with the data of main/menu_item.c. */
MenuNumberDigits x1_numberDigitTexts = {
    {X1_TEXT_CELL(X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N0), X1_TEXT_CELL(X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N1),
     X1_TEXT_CELL(X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N2), X1_TEXT_CELL(X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N3),
     X1_TEXT_CELL(X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N4), X1_TEXT_CELL(X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N5),
     X1_TEXT_CELL(X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N6), X1_TEXT_CELL(X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N7),
     X1_TEXT_CELL(X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N8), X1_TEXT_CELL(X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N9)}};

static char f_name_0_0036D6C8[21] = "data\\endou\\mapex.bin";

static char f_name_1[23] = "data\\endou\\savemap.bin";

static const char *tag_name_3[MENU_TAG_COUNT] = {0,
                                                 X1_TEXT_CELL(X1_TEXT_MAIN_COMBATANT_TEXT),
                                                 x1_menu1ReserveText,
                                                 X1_TEXT_CELL(X1_TEXT_MAIN_REGISTERED_COMBATANT_TEXT),
                                                 X1_TEXT_CELL(X1_TEXT_MAIN_REGISTERED_RESERVE_TEXT),
                                                 x1_userText,
                                                 x1_fromText,
                                                 x1_targetText,
                                                 x1_toText};

static const char *para_name_4[MENU_PARA_COUNT] = {x1_menu1HpText,
                                                   x1_epText,
                                                   X1_TEXT_CELL(X1_TEXT_MAIN_STRENGTH_TEXT),
                                                   X1_TEXT_CELL(X1_TEXT_MAIN_VITALITY_TEXT),
                                                   X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_ATTACK_TEXT),
                                                   X1_TEXT_CELL(X1_TEXT_MAIN_ETHER_DEFENSE_TEXT),
                                                   X1_TEXT_CELL(X1_TEXT_MAIN_DEXTERITY_TEXT),
                                                   x1_evasionText};

static const char *para_name2_5[MENU_PARA_COUNT] = {x1_menu1HpText, x1_epText,   x1_strText, x1_vitText,
                                                    x1_eatkText,    x1_edefText, x1_dexText, x1_evaText};

static const char *char_name_6[MENU_CHAR_NAME_COUNT] = {x1_noneName,
                                                        x1_chaosName,
                                                        x1_kosMosName,
                                                        x1_shionName,
                                                        X1_TEXT_CELL(X1_TEXT_MAIN_BLANK_NAME_TEXT),
                                                        x1_menu1ZiggyName,
                                                        x1_momoName,
                                                        x1_jrName,
                                                        X1_TEXT_CELL(X1_TEXT_MAIN_CASSIRIA_TEXT),
                                                        X1_TEXT_CELL(X1_TEXT_MAIN_CATALINA_TEXT),
                                                        x1_virgilName,
                                                        x1_maryName,
                                                        x1_soldierName,
                                                        x1_bic13Name,
                                                        x1_bic14Name,
                                                        x1_bic15Name,
                                                        x1_bic16Name,
                                                        X1_TEXT_CELL(X1_TEXT_MAIN_VX10000_NAME),
                                                        x1_vx7000Name,
                                                        x1_vx9000Name,
                                                        X1_TEXT_CELL(X1_TEXT_MAIN_VX20000_NAME),
                                                        x1_vx05Name,
                                                        x1_vx4000Name,
                                                        x1_ag01Name,
                                                        x1_ag02Name,
                                                        x1_ag03Name,
                                                        x1_ag04Name,
                                                        x1_ag05Name,
                                                        x1_ag06Name,
                                                        x1_bunnieName};

static const char *char_name2_7[] = {X1_TEXT_CELL(X1_TEXT_MAIN_ZIGGURAT8_NAME)};

static MenuTextEntry dumm_msg_8 = {x1_noneName, (const char *)x1_blankText, x1_blankText};

static MenuTextEntry dumm_9 = {0, (const char *)x1_blankText, x1_blankText};

static MenuTextEntry dumm2_10 = {0, 0, 0};

static unsigned short opt_mnt_tbl[8] = {0x20, 0x21, 0x22, 0x23, 0x18, 0x19, 0x1A, 0x1B};

/* Sort comparators. All take the entries as int; the first two compare them unsigned. */
static void (*f_11[6])(int *, int *) = {MenuSortSubType00, MenuSortSubType01, MenuSortSubType02,
                            MenuSortSubType03, MenuSortSubType04, MenuSortSubType05};

static char msg_12[9] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_1_MSG_12);

static const char *f_base_14[3] = {x1_motionPath, x1_yamamotoMotPath, x1_roboEtcPath};

static const char *f_exten_15[5] = {x1_lexExtension, x1_xtxExtension, x1_jntExtension, x1_menu1FpkExtension, x1_binExtension};

static const char *f_ukn_name_16[] = {x1_ukunSName, x1_ukunBName};

static const char *f_char_mot_17[3] = {x1_mtnMeqpName, x1_uknGName, x1_menuAgwsName};

static char *f_mons_mot_18[] = {x1_gunoMotionName};

unsigned char x1_ParaDataChangeTbl[] = {6, 7, 0, 1, 2, 3, 4, 5};

/* Text buffer returned by MenuNumberTextGet. */
static char msg_2_00532A78[MENU_NUMBER_TEXT_SIZE];

/* Buffer that MenuFileNameGet builds file names in. */
static char fname_13[MENU_FILE_NAME_SIZE];

static int sort[MENU_LIST_COUNT][MENU_LIST_CAPACITY];

static MenuListEntry mw_list[MENU_LIST_COUNT][MENU_LIST_CAPACITY];

unsigned char *x1_MenuSaveDataGet(void) {
    return x1_SaveData + SAVE_MENU_SAVE_DATA;
}

int x1_MenuShionMwsCheck(void) {
    if (x1_MenuScenarioNoGet() < MENU_SCENARIO_MWS_GATE) {
        return 1;
    }
    if (x1_xglFlagsGet(MENU_FLAG_SHION_MWS, 1) != 0) {
        return 1;
    }
    return x1_dataEvtBoxChk(MENU_EVENT_ITEM_SHION_MWS) != 0;
}

int x1_MenuEquipStealMaskCheck(void) {
    return x1_xglFlagsGet(MENU_FLAG_EQUIP_STEAL_MASK, 1) != 0;
}

/*
 * Returns the scenario number of the first set event flag found while walking
 * the range table, or the last scanned scenario when none is set.
 */
int x1_MenuScenarioNoGet(void) {
    struct MenuScenarioRangeSet ranges = x1_scenarioRangeTable[0].rangeSet;
    int scenario = 0;
    int group = 0;

    do {
        int flag = ranges.ranges[group].flag;

        scenario = ranges.ranges[group].scenario;
        if (flag >= ranges.ranges[group].minimumFlag) {
            do {
                if (x1_xglFlagsGet(flag, 1) != 0) {
                    return scenario;
                }
                flag--;
                scenario--;
            } while (flag >= ranges.ranges[group].minimumFlag);
        }
        group++;
    } while (group < MENU_SCENARIO_RANGE_COUNT);
    return scenario;
}

int x1_MenuCursorKeepCheck(void) {
    return x1_SaveData[X1_SAVE_OPTION_CURSOR] == 0;
}

/* Returns the mapex info text of a segment; segments 0 and 1 share the first string, each higher one skips one more
 * NUL-terminated string. */
char *x1_MenuSegmentInfoTextGet(int segment) {
    unsigned char *text = x1_map_ex_text;

    while (segment >= 2) {
        while (*text++ != 0) {
        }
        segment--;
    }
    return (char *)text;
}

/* Returns the map name of a segment, found the same way in the mapex map-name block. */
char *x1_MenuSegmentMapNameGet(int segment) {
    unsigned char *text = x1_map_ex_text + MAPEX_MAP_NAME_OFFSET;

    while (segment >= 2) {
        while (*text++ != 0) {
        }
        segment--;
    }

    return (char *)text;
}

/* Returns the item name of a segment, found the same way in the mapex item-name block. */
char *x1_MenuSegmentItemNameGet(int segment) {
    unsigned char *text = x1_map_ex_text + MAPEX_ITEM_NAME_OFFSET;

    while (segment >= 2) {
        while (*text++ != 0) {
        }
        segment--;
    }

    return (char *)text;
}

/*
 * Loads mapex.bin into a 16-byte-aligned buffer at `work`. Mode 0 reads it
 * from the CD, any other mode uses MenuLoadFile. Returns the end of the buffer.
 */
unsigned char *x1_MenuMapExTextLoad(unsigned char *work, int mode) {
    unsigned char *aligned = (unsigned char *)work + (-(uintptr_t)work & 0xF);
    unsigned char *next = aligned + MAPEX_BUFFER_SIZE;

    x1_map_ex_text = aligned;
    if (mode == 0) {
        x1_xglCdReadFile(f_name_0_0036D6C8, aligned, 0, 1);
    } else {
        x1_MenuLoadFile(f_name_0_0036D6C8, aligned);
    }
    return next;
}

/* PORT: the length of the area part of a map's file name, the letters before its number ("MC_KUK" of "MC_KUK10"). */
static int SaveMapAreaLength(const char *mapName) {
    int length = 0;

    while (mapName[length] != '\0' && (mapName[length] < '0' || mapName[length] > '9'))
        length++;
    return length;
}

/*
 * PORT: the two lines a save shows for a map without a save-map entry: the area line of the first entry whose map
 * lies in the same area, and an empty second line, since the game's tables name no room there. The maps of an area
 * share their file name before the number: MC_KUK10 and MC_KUK05B are the Kukai Foundation's, and map 46, MC_ELS01,
 * is the Elsa's although maptbl lists it among the Woglinde's. The entries of the intermission and end prompts lend no
 * area: their numbers, 1 to 4 and 10 (game_over.c), are test maps in maptbl (MC_TST01). A map of an area without an
 * entry, such as the other test maps, or of no name, gets two empty lines. Each entry has its own copy, because the
 * slot list keeps the lines of three panels and draws them again later.
 */
static const unsigned char *SaveMapAreaNameGet(int mapId) {
    static unsigned char areas[SAVEMAP_ENTRY_COUNT][2][SAVEMAP_NAME_SIZE];
    static const unsigned char none[2][SAVEMAP_NAME_SIZE];
    SaveMapNameEntry *entry = x1_save_map_text;
    const char *mapName = mapId >= 0 ? x1_MapGetName(mapId) : 0;
    const char *entryName;
    int length;
    int count;

    if (mapName == 0)
        return none[0];
    length = SaveMapAreaLength(mapName);
    if (length == 0)
        return none[0];
    for (count = 0; count < SAVEMAP_ENTRY_COUNT; count++, entry++) {
        if ((entry->map_id >= 1 && entry->map_id <= 4) || entry->map_id == 10)
            continue;
        entryName = entry->map_id >= 0 ? x1_MapGetName(entry->map_id) : 0;
        if (entryName != 0 && SaveMapAreaLength(entryName) == length &&
            __builtin_memcmp(entryName, mapName, length) == 0) {
            __builtin_memcpy(areas[count][0], entry->names[0], SAVEMAP_NAME_SIZE - 1);
            return areas[count][0];
        }
    }
    return none[0];
}

/*
 * Returns the two lines (SAVEMAP_NAME_SIZE bytes each) of the save-map entry for mapId.
 * PORT: when no entry matches, the original returned the first entry's lines (Woglinde, Lab). It saved only at save
 * and event symbols and at its intermission and end prompts, whose maps all have an entry, so that never showed. A
 * save made anywhere else (the automatic save, the setting saves.save_anywhere) shows its map's area instead
 * (SaveMapAreaNameGet). A map with an entry shows that entry's lines, as before.
 */
const unsigned char *x1_MenuSaveMapNameGet(int mapId) {
    SaveMapNameEntry *entry = x1_save_map_text;
    int count = 0;

    do {
        if (entry->map_id == mapId) {
            return entry->names[0];
        }
        entry++;
        count++;
    } while (count < SAVEMAP_ENTRY_COUNT);

    return SaveMapAreaNameGet(mapId);
}

/*
 * Loads savemap.bin into a 16-byte-aligned buffer at `work`. Mode 0 reads it
 * from the CD, any other mode uses MenuLoadFile. Returns the end of the buffer.
 */
void *x1_MenuSaveMapTextLoad(void *work, int mode) {
    unsigned char *aligned = (unsigned char *)work + (-(uintptr_t)work & 0xF);
    unsigned char *next = aligned + SAVEMAP_BUFFER_SIZE;

    x1_save_map_text = (SaveMapNameEntry *)aligned;
    if (mode == 0) {
        x1_xglCdReadFile(f_name_1, aligned, 0, 1);
    } else {
        x1_MenuLoadFile(f_name_1, aligned);
    }
    return next;
}

/*
 * Returns 1 when the character has full HP, or when every party member does
 * for a negative charId. Returns 0 for MENU_CHAR_NONE.
 */
int x1_MenuCharHpCheck(int charId) {
    int attack[4];
    int defense[4];
    int party[16];
    int index;
    int count;
    MenuUnitOrg *parameters;

    if (charId == MENU_CHAR_NONE) {
        return 0;
    }
    if (charId < 0) {
        count = x1_PartyAllPartyGet(party, 0);
        for (index = 0; index < count; index++) {
            parameters = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(party[index], attack, defense);
            if (parameters->hp != parameters->maxHp) {
                break;
            }
        }
        if (index == count) {
            return 1;
        }
    } else {
        X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(charId);
        parameters = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(charId, attack, defense);
        if (parameters->hp == parameters->maxHp) {
            return 1;
        }
    }
    return 0;
}

/*
 * Returns 1 when the character has full EP, or when every party member does
 * for a negative charId. Returns 0 for MENU_CHAR_NONE.
 */
int x1_MenuCharEpCheck(int charId) {
    int attack[4];
    int defense[4];
    int party[16];
    int index;
    int count;
    MenuUnitOrg *parameters;

    if (charId == MENU_CHAR_NONE) {
        return 0;
    }
    if (charId < 0) {
        count = x1_PartyAllPartyGet(party, 0);
        for (index = 0; index < count; index++) {
            parameters = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(party[index], attack, defense);
            if (parameters->ep != parameters->maxEp) {
                break;
            }
        }
        if (index == count) {
            return 1;
        }
    } else {
        parameters = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(charId, attack, defense);
        if (parameters->ep == parameters->maxEp) {
            return 1;
        }
    }
    return 0;
}

/*
 * Maps the VX-20000 and VX-9000 AGWS ids to their main characters and other
 * AGWS ids to Shion. Other ids are returned unchanged.
 */
int x1_MenuMaryIdChange(int characterId) {
    if (characterId == MENU_CHAR_VX_20000) {
        return MENU_CHAR_MARY;
    }
    if (characterId == MENU_CHAR_VX_9000) {
        return MENU_CHAR_SOLDIER;
    }
    if (characterId < MENU_CHAR_AGWS_FIRST) {
        return characterId;
    }
    return MENU_CHAR_SHION;
}

int x1_MenuMainCharCheck(int charId) {
    return (unsigned int)(charId - MENU_CHAR_CHAOS) < 7U;
}

int x1_MenuMainAgwsCheck(int charId) {
    unsigned int isMainAgws;

    isMainAgws = (unsigned int)(charId - MENU_CHAR_VX_9000) < 2U;
    if (isMainAgws) {
        return 0;
    }
    return 1;
}

/*
 * Formats number as text in a shared buffer and returns it. digitsBeforeUnits
 * is the digit count (negative for the natural width, at most ten digits);
 * leadingZeroes == 1 pads the start with zero digits.
 */
char *x1_MenuNumberTextGet(long long number, int digitsBeforeUnits, int leadingZeroes) {
    MenuNumberDigits x1_digits = x1_numberDigitTexts;
    long long divisor;
    long long remaining;
    int digitCount;
    int places;
    int started;

    msg_2_00532A78[0] = x1_numberEmptyText[0];
    if (digitsBeforeUnits < 0) {
        divisor = 10;
        digitCount = 1;
        while (number / divisor != 0) {
            divisor *= 10;
            digitCount++;
        }
        digitsBeforeUnits = digitCount;
    }
    if (digitsBeforeUnits < MENU_NUMBER_MAX_DIGITS + 1) {
        places = digitsBeforeUnits;
    } else {
        places = MENU_NUMBER_MAX_DIGITS;
    }
    started = leadingZeroes == 1;
    remaining = number;
    while (places > 0) {
        int exponent;
        divisor = 10;
        for (exponent = 1; exponent < places; exponent++) {
            divisor *= 10;
        }
        if (started || remaining / divisor != 0) {
            started = 1;
            strcat(msg_2_00532A78, x1_digits.text[(int)(remaining / divisor)]);
        }
        places--;
        remaining %= divisor;
    }
    strcat(msg_2_00532A78, x1_digits.text[(int)(remaining % 10)]);
    return msg_2_00532A78;
}

/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */
const char x1_numberEmptyText[1] = "";

char x1_toText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_TO_TEXT);

char x1_targetText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_TARGET_TEXT);

char x1_fromText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_FROM_TEXT);

char x1_userText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_USER_TEXT);

char x1_menu1ReserveText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU1_RESERVE_TEXT);

char x1_evasionText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_EVASION_TEXT);

char x1_epText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_EP_TEXT);

char x1_menu1HpText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU1_HP_TEXT);

char x1_evaText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_EVA_TEXT);

char x1_dexText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_DEX_TEXT);

char x1_edefText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_EDEF_TEXT);

char x1_eatkText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_EATK_TEXT);

char x1_vitText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_VIT_TEXT);

char x1_strText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_STR_TEXT);

char x1_bunnieName[7] = X1_TEXT_ARRAY(X1_TEXT_MAIN_BUNNIE_NAME);

char x1_ag06Name[6] = X1_TEXT_ARRAY(X1_TEXT_MAIN_AG06_NAME);

char x1_ag05Name[6] = X1_TEXT_ARRAY(X1_TEXT_MAIN_AG05_NAME);

char x1_ag04Name[6] = X1_TEXT_ARRAY(X1_TEXT_MAIN_AG04_NAME);

char x1_ag03Name[6] = X1_TEXT_ARRAY(X1_TEXT_MAIN_AG03_NAME);

char x1_ag02Name[6] = X1_TEXT_ARRAY(X1_TEXT_MAIN_AG02_NAME);

char x1_ag01Name[6] = X1_TEXT_ARRAY(X1_TEXT_MAIN_AG01_NAME);

char x1_vx4000Name[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_VX4000_NAME);

char x1_vx05Name[6] = X1_TEXT_ARRAY(X1_TEXT_MAIN_VX05_NAME);

char x1_vx9000Name[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_VX9000_NAME);

char x1_vx7000Name[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_VX7000_NAME);

char x1_bic16Name[7] = X1_TEXT_ARRAY(X1_TEXT_MAIN_BIC16_NAME);

char x1_bic15Name[7] = X1_TEXT_ARRAY(X1_TEXT_MAIN_BIC15_NAME);

char x1_bic14Name[7] = X1_TEXT_ARRAY(X1_TEXT_MAIN_BIC14_NAME);

char x1_bic13Name[7] = X1_TEXT_ARRAY(X1_TEXT_MAIN_BIC13_NAME);

char x1_soldierName[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_SOLDIER_NAME);

char x1_maryName[5] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MARY_NAME);

char x1_virgilName[7] = X1_TEXT_ARRAY(X1_TEXT_MAIN_VIRGIL_NAME);

char x1_jrName[4] = X1_TEXT_ARRAY(X1_TEXT_MAIN_JR_NAME);

char x1_momoName[5] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MOMO_NAME);

char x1_menu1ZiggyName[6] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU1_ZIGGY_NAME);

char x1_shionName[6] = X1_TEXT_ARRAY(X1_TEXT_MAIN_SHION_NAME);

char x1_kosMosName[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_KOS_MOS_NAME);

char x1_chaosName[6] = X1_TEXT_ARRAY(X1_TEXT_MAIN_CHAOS_NAME);

char x1_noneName[5] = X1_TEXT_ARRAY(X1_TEXT_MAIN_NONE_NAME);

const unsigned char x1_blankText[1] = "";

const char x1_binExtension[5] = ".bin";

const char x1_menu1FpkExtension[5] = ".fpk";

const char x1_jntExtension[5] = ".jnt";

const char x1_xtxExtension[5] = ".xtx";

const char x1_lexExtension[5] = ".lex";

const char x1_ukunBName[6] = "ukunB";

const char x1_ukunSName[6] = "ukunS";

const char x1_uknGName[6] = "ukn_g";

unsigned char *x1_map_ex_text = 0;

SaveMapNameEntry *x1_save_map_text = 0;

const char *x1_MenuTagTextGet(int index) {
    return tag_name_3[index];
}

/*
 * Returns the face EPID of a character for the large (smallPortrait == 0) or
 * small portrait. KOS-MOS has fixed ids; Chaos to Shion and the AGWS ids use
 * the face tables.
 */
unsigned short x1_MenuFaceEpidGet(int charId, int smallPortrait) {
    unsigned short largeFaces[MENU_FACE_CHAR_COUNT];
    unsigned short largeAgwsFaces[MENU_FACE_CHAR_COUNT];
    unsigned short smallFaces[MENU_FACE_SMALL_COUNT];
    unsigned short smallAgwsFaces[MENU_FACE_CHAR_COUNT];

    if (charId == MENU_CHAR_KOSMOS) {
        unsigned short epid = MENU_FACE_KOSMOS_SMALL;
        if (smallPortrait == 0) {
            epid = MENU_FACE_KOSMOS_LARGE;
        }
        return epid;
    }
    if (smallPortrait == 0) {
        if ((unsigned int)(charId - MENU_CHAR_CHAOS) < MENU_FACE_CHAR_COUNT) {
            __builtin_memcpy(largeFaces, x1_largeFaceTable, sizeof(largeFaces));
            return largeFaces[charId - MENU_CHAR_CHAOS];
        }
        if ((unsigned int)(charId - MENU_CHAR_AGWS_FIRST) < MENU_FACE_CHAR_COUNT) {
            __builtin_memcpy(largeAgwsFaces, x1_largeAgwsFaceTable, sizeof(largeAgwsFaces));
            return largeAgwsFaces[charId - MENU_CHAR_AGWS_FIRST];
        }
    } else {
        if ((unsigned int)(charId - MENU_CHAR_CHAOS) < MENU_FACE_CHAR_COUNT) {
            __builtin_memcpy(smallFaces, x1_smallFaceTable, sizeof(smallFaces));
            return smallFaces[charId - MENU_CHAR_CHAOS];
        }
        /* The original tests the small table against the count of the large one, so ids
         * 13 to 16 fall through to the A.G.W.S. table with an index of -4 to -1 and read the
         * stack slots below it, where smallFaces lies. Those slots hold the small table
         * after any earlier small portrait call, so the port gives entries 12 to 15 of the
         * small table. Ids outside both tables read further down the original's stack and
         * get 0 here. */
        if ((unsigned int)(charId - MENU_CHAR_AGWS_FIRST) >= MENU_FACE_CHAR_COUNT) {
            static int reported;

            if (!reported) {
                reported = 1;
                X1_ORIGINAL_DEFECT(A2, "MenuFaceEpidGet: a small face id outside the A.G.W.S. table is read below it");
            }
            if ((unsigned int)(charId - MENU_CHAR_CHAOS) < MENU_FACE_SMALL_COUNT)
                return x1_smallFaceTable[charId - MENU_CHAR_CHAOS];
            return 0;
        }
        __builtin_memcpy(smallAgwsFaces, x1_smallAgwsFaceTable, sizeof(smallAgwsFaces));
        return smallAgwsFaces[charId - MENU_CHAR_AGWS_FIRST];
    }
    return 0;
}

/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */
const unsigned short x1_largeFaceTable[12] = {3328, 3073, 3072, 3840, 3585, 3329, 3584, 3328, 3328, 3841, 4096, 3840};

const unsigned short x1_largeAgwsFaceTable[12] = {2306, 2305, 2310, 2311, 2306, 2304, 2307, 2307, 2307, 2308, 2309, 2307};

const unsigned short x1_smallFaceTable[16] = {1026, 1025, 1024, 1030, 1029, 1027, 1028, 1026,
                                           1026, 1031, 1032, 1030, 1033, 1033, 1033, 1033};

const unsigned short x1_smallAgwsFaceTable[12] = {2314, 2313, 2310, 2311, 2314, 2312, 2315, 2315, 2315, 2316, 2317, 2315};




const char *x1_MenuParaNameGet(int index) {
    return para_name_4[index];
}

const char *x1_MenuParaNameGet2(int index) {
    return para_name2_5[index];
}

/* Returns the name of a character id. Ziggy shows the Ziggurat 8 name before scenario MENU_SCENARIO_ZIGGY_NAMED. */
const char *x1_MenuCharNameGet(unsigned int charId) {
    const char *name = char_name_6[charId];

    if (charId == MENU_CHAR_ZIGGY) {
        if (x1_MenuScenarioNoGet() < MENU_SCENARIO_ZIGGY_NAMED) {
            name = char_name2_7[0];
        }
    }
    return name;
}

/* Returns the text entry for an encoded index: the category is in the high bits, the item id in the low bits. */
MenuTextEntry *x1_MenuTextGet(int index) {
    unsigned int encodedIndex = (unsigned int)index;
    unsigned int itemId = encodedIndex & MENU_ENTRY_ID_MASK;
    unsigned int highIndex = encodedIndex >> MENU_ENTRY_CATEGORY_SHIFT;
    MenuTextEntry *result = 0;

    if (itemId == 0) {
        return &dumm_msg_8;
    } else {
        unsigned int textType = highIndex - 1;

        switch (textType) {
        case MENU_CATEGORY_ITEM - 1: result = (MenuTextEntry *)X1_OVERLAY_CALL(1, x1_dataItmNameGet)(itemId); break;
        case MENU_CATEGORY_EVENT_ITEM - 1: {
            const char *itemName = x1_dataEvtItmNameGet(itemId);
            const char *end = itemName;

            dumm2_10.name = itemName;
            dumm2_10.sortName = (const unsigned char *)itemName;
            while (*end++ != '\0') {
            }
            dumm2_10.auxiliary = end;
            result = &dumm2_10;
            break;
        }
        case MENU_CATEGORY_WEAPON - 1:
            result = &dumm_msg_8;
            if (x1_MenuEquipStealMaskCheck() == 0) {
                if (itemId == MENU_WEAPON_SHION_MWS) {
                    if (x1_MenuShionMwsCheck() != 0) {
                        result = (MenuTextEntry *)X1_OVERLAY_CALL(1, x1_dataWepNameGet)(MENU_WEAPON_SHION_MWS);
                    }
                } else {
                    result = (MenuTextEntry *)X1_OVERLAY_CALL(1, x1_dataWepNameGet)(itemId);
                }
            }
            break;
        case MENU_CATEGORY_BULLET - 1:
            if (x1_MenuEquipStealMaskCheck() != 0) {
                result = &dumm_msg_8;
            } else {
                result = (MenuTextEntry *)X1_OVERLAY_CALL(1, x1_dataBltNameGet)(itemId);
            }
            break;
        case MENU_CATEGORY_ACCESSORY - 1:
            if (x1_MenuEquipStealMaskCheck() == 0) {
                result = (MenuTextEntry *)X1_OVERLAY_CALL(1, x1_dataAccNameGet)(itemId);
            } else {
                result = &dumm_msg_8;
            }
            break;
        case MENU_CATEGORY_CHARACTER - 1:
        case MENU_CATEGORY_AGWS - 1:
            dumm_9.name = x1_MenuCharNameGet(itemId);
            result = &dumm_9;
            break;
        case MENU_CATEGORY_SKILL - 1: result = (MenuTextEntry *)X1_OVERLAY_CALL(1, x1_dataSklNameGet)(itemId); break;
        case MENU_CATEGORY_ETHER - 1: result = (MenuTextEntry *)X1_OVERLAY_CALL(1, x1_dataEthNameGet)(itemId); break;
        case MENU_CATEGORY_ABILITY - 1: result = (MenuTextEntry *)X1_OVERLAY_CALL(1, x1_dataSpcNameGet)(itemId); break;
        case MENU_CATEGORY_FRAME - 1: result = (MenuTextEntry *)X1_OVERLAY_CALL(1, x1_dataFrmNameGet)(itemId); break;
        case MENU_CATEGORY_ENGINE - 1: result = (MenuTextEntry *)X1_OVERLAY_CALL(1, x1_dataEngNameGet)(itemId); break;
        default: break;
        }
    }
    return result;
}

/* Returns the box flag of an encoded index, or 0 for characters. */
int x1_MenuBoxChk(int index) {
    unsigned int category = (unsigned int)index >> MENU_ENTRY_CATEGORY_SHIFT;
    int id = index & MENU_ENTRY_ID_MASK;
    int result = 0;

    switch (category) {
    case MENU_CATEGORY_ITEM: result = x1_dataItmBoxChk(id); break;
    case MENU_CATEGORY_EVENT_ITEM: result = x1_dataEvtBoxChk(id); break;
    case MENU_CATEGORY_WEAPON: result = x1_dataWpnBoxChk(id); break;
    case MENU_CATEGORY_BULLET: result = x1_dataBltBoxChk(id); break;
    case MENU_CATEGORY_ACCESSORY: result = x1_dataAccBoxChk(id); break;
    case MENU_CATEGORY_CHARACTER: result = 0; break;
    }
    return result;
}

/*
 * Increments the box count of an encoded index, or takes the AGWS on for AGWS
 * entries. Returns -1 for character entries, otherwise 0.
 */
int x1_MenuBoxInc(unsigned int index) {
    unsigned int category = index >> MENU_ENTRY_CATEGORY_SHIFT;
    int id = index & MENU_ENTRY_ID_MASK;
    int result = 0;

    switch (category) {
    case MENU_CATEGORY_ITEM: x1_dataItmBoxInc(id); break;
    case MENU_CATEGORY_EVENT_ITEM: x1_dataEvtBoxInc(id); break;
    case MENU_CATEGORY_WEAPON: x1_dataWpnBoxInc(id); break;
    case MENU_CATEGORY_BULLET: x1_dataBltBoxInc(id); break;
    case MENU_CATEGORY_ACCESSORY: x1_dataAccBoxInc(id); break;
    case MENU_CATEGORY_CHARACTER: result = -1; break;
    case MENU_CATEGORY_AGWS: x1_PartyTakeAgwsOn(id); break;
    }
    return result;
}

/* Decrements the box count of an encoded index. Returns -1 for character entries, otherwise 0. */
int x1_MenuBoxDec(unsigned int index) {
    unsigned int category = index >> MENU_ENTRY_CATEGORY_SHIFT;
    int id = index & MENU_ENTRY_ID_MASK;
    int result = 0;

    switch (category) {
    case MENU_CATEGORY_ITEM: x1_dataItmBoxDec(id); break;
    case MENU_CATEGORY_EVENT_ITEM: x1_dataEvtBoxDec(id); break;
    case MENU_CATEGORY_WEAPON: x1_dataWpnBoxDec(id); break;
    case MENU_CATEGORY_BULLET: x1_dataBltBoxDec(id); break;
    case MENU_CATEGORY_ACCESSORY: x1_dataAccBoxDec(id); break;
    case MENU_CATEGORY_CHARACTER: result = -1; break;
    }
    return result;
}

/*
 * Returns the price of an encoded entry with its category rate applied. Mode 0
 * uses the save's discount levels; mode 1 uses full rates and halves the price.
 */
int x1_MenuBoxMoneyGet(int index, int priceMode) {
    float rate[MENU_PRICE_RATE_COUNT];
    int priceValues[MENU_EVENT_ITEM_SHOP_COUNT];
    int agwsPrices[12];
    int itemId = index & MENU_ENTRY_ID_MASK;
    int price = 0;
    int category = (unsigned int)index >> MENU_ENTRY_CATEGORY_SHIFT;
    int rateIndex;
    short weaponId;

    if (itemId == 0) {
        return 0;
    }
    if (priceMode == 0) {
        const unsigned char *discountLevel = &x1_SaveData[X1_SAVE_DISCOUNT];
        for (rateIndex = 0; rateIndex < MENU_PRICE_RATE_COUNT; rateIndex++) {
            rate[rateIndex] = 1.0f - discountLevel[rateIndex] * 0.1f;
            if (rate[rateIndex] < 0.5f) {
                rate[rateIndex] = 0.5f;
            }
        }
    } else {
        for (rateIndex = MENU_PRICE_RATE_COUNT - 1; rateIndex >= 0; rateIndex--) {
            rate[rateIndex] = 1.0f;
        }
    }
    /* Base price of the entry, scaled by the rate of its category. */
    if ((unsigned int)(category - 1) < 12U) {
        switch (category) {
        case MENU_CATEGORY_ITEM: {
            int rawPrice = ((BattleItemPriceRecord *)X1_OVERLAY_CALL(1, x1_dataItmGet)(itemId))->price.value;
            price = (int)(rawPrice * rate[MENU_RATE_ITEM]);
        } break;
        case MENU_CATEGORY_EVENT_ITEM:
            if ((unsigned int)(itemId - MENU_EVENT_ITEM_SHOP_FIRST) < MENU_EVENT_ITEM_SHOP_COUNT) {
                __builtin_memcpy(priceValues, x1_boxPriceTable, sizeof(priceValues));
                price = priceValues[itemId - MENU_EVENT_ITEM_SHOP_FIRST];
            }
            break;
        case MENU_CATEGORY_WEAPON:
            price = X1_OVERLAY_CALL(1, x1_dataWpnGet)(itemId)->price.value;
            if (X1_OVERLAY_CALL(1, x1_dataWpnGet)(itemId)->categoryMask & MENU_EQUIP_CLASS_CHARACTER) {
                price = (int)(price * rate[MENU_RATE_CHARACTER_GEAR]);
            } else {
                price = (int)(price * rate[MENU_RATE_AGWS_WEAPON]);
            }
            break;
        case MENU_CATEGORY_BULLET:
            price = ((BattleBulletPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAttGet)(itemId))->price.value;
            weaponId = ((BattleBulletPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAttGet)(itemId))->weaponId;
            if (weaponId != 0) {
                if (X1_OVERLAY_CALL(1, x1_dataWpnGet)(weaponId)->categoryMask & MENU_EQUIP_CLASS_CHARACTER) {
                    price = (int)(price * rate[MENU_RATE_CHARACTER_GEAR]);
                } else {
                    price = (int)(price * rate[MENU_RATE_AGWS_WEAPON]);
                }
            }
            break;
        case MENU_CATEGORY_ACCESSORY:
            price = ((BattleAccessoryPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAccGet)(itemId))->price.value;
            if (itemId < MENU_ACCESSORY_AGWS_FIRST) {
                price = (int)(price * rate[MENU_RATE_CHARACTER_GEAR]);
            } else {
                price = (int)(price * rate[MENU_RATE_AGWS_ACCESSORY]);
            }
            break;
        case MENU_CATEGORY_FRAME: price = ((BattleFramePriceRecord *)X1_OVERLAY_CALL(1, x1_dataFrmGet)(itemId))->price.value; break;
        case MENU_CATEGORY_ENGINE: price = ((BattleEnginePriceRecord *)X1_OVERLAY_CALL(1, x1_dataEngGet)(itemId))->price.value; break;
        case MENU_CATEGORY_AGWS:
            memset(agwsPrices, 0, sizeof(agwsPrices));
            agwsPrices[5] = 50000;
            agwsPrices[9] = 80000;
            agwsPrices[10] = 300000;
            price = (int)(agwsPrices[itemId - MENU_CHAR_AGWS_FIRST] * rate[MENU_RATE_AGWS]);
            break;
        }
    }
    if (priceMode == 1) {
        price = (int)(price * 0.5f);
    }
    return price;
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const int x1_boxPriceTable[MENU_EVENT_ITEM_SHOP_COUNT] = {400, 100, 100};

/* Returns the 1-based slot that holds skillId for the character, or 0 when none does. */
int x1_MenuSkillEquipCheck(short charId, short skillId) {
    MenuUnitOrg *unitWeapons = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(charId);
    int slot;

    for (slot = 0; slot < MENU_SKILL_SLOT_COUNT; slot++) {
        if (unitWeapons->skillId[slot] == skillId) {
            return slot + 1;
        }
    }
    return 0;
}

/* Sets skillId in the given slot, or in the first empty slot when slot is negative. */
void x1_MenuSkillEquip(short charId, short skillId, int slot) {
    MenuUnitOrg *unitWeapons = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(charId);

    if (slot >= 0) {
        unitWeapons->skillId[slot] = skillId;
    } else {
        int index;

        for (index = 0; index < MENU_SKILL_SLOT_COUNT; index++) {
            if (unitWeapons->skillId[index] != 0) {
                continue;
            }
            unitWeapons->skillId[index] = skillId;
            break;
        }
    }
}

int x1_MenuRWeaponCheck(int weaponId, x1_s64 equipType) {
    if (equipType < 0x24) {
        if (0x1F < equipType) {
            switch (weaponId) {
            case 0x5B: weaponId = 0x70; break;
            case 0x5C: weaponId = 0x71; break;
            case 0x5E: weaponId = 0x72; break;
            }
        }
    }
    return weaponId;
}

int x1_MenuRWeaponCheck2(int weaponId) {
    if (weaponId != 0x71) {
        if (weaponId < 0x72) {
            if (weaponId == 0x70) {
                weaponId = 0x5B;
            }
        } else if (weaponId == 0x72) {
            weaponId = 0x5E;
        }
    } else {
        weaponId = 0x5C;
    }
    return weaponId;
}

/* Returns the mount code of the lowest set bit of the position mask, or 0. */
unsigned char x1_PosEquipToOptMnt(int posEquip) {
    int bit;

    for (bit = 0; bit < MENU_MOUNT_BIT_COUNT; bit++) {
        if (((posEquip & 0xFF) >> bit) & 1) {
            return opt_mnt_tbl[bit];
        }
    }
    return 0;
}

/*
 * Returns the position bit (1 << index in opt_mnt_tbl) for a mount code, 1 for
 * the first entry, or 0 when the code is not in the table.
 */
int x1_OptMntToPosEquip(int mountCode) {
    int position = 0;
    int equipmentPosition;

    mountCode &= 0xff;
    if (opt_mnt_tbl[0] == mountCode)
        return 1;
    goto advance_position;
    do {
    advance_position:
        position++;
        if (position >= MENU_MOUNT_BIT_COUNT)
            break;
    } while (opt_mnt_tbl[position] != mountCode);
    if (position < MENU_MOUNT_BIT_COUNT)
        equipmentPosition = (1 << position) & 0xff;
    else
        equipmentPosition = 0;
    return equipmentPosition;
}

/* OptMntToPosEquip with the single-bit results of the paired positions widened to their pair masks. */
int x1_OptMntToPosEquip2(int mountCode) {
    int posEquip = x1_OptMntToPosEquip(mountCode & 0xFF);

    switch (posEquip) {
    case 1: posEquip = 3; break;
    case 2: posEquip = 3; break;
    case 16:
    case 32: posEquip = 0x30; break;
    }

    return posEquip;
}

/* Returns the weapon position number (1-6) of a mount code, or 0 for other codes. */
int x1_OptMntToWpnPos(int mountCode) {
    int weaponPos = 0;

    switch (mountCode) {
    case MENU_MOUNT_CODE_BIT0:
    case MENU_MOUNT_CODE_BIT1: weaponPos = 1; break;
    case MENU_MOUNT_CODE_BIT4:
    case MENU_MOUNT_CODE_BIT5: weaponPos = 2; break;
    case MENU_MOUNT_CODE_BIT2: weaponPos = 3; break;
    case MENU_MOUNT_CODE_BIT6: weaponPos = 4; break;
    case MENU_MOUNT_CODE_BIT3: weaponPos = 5; break;
    case MENU_MOUNT_CODE_BIT7: weaponPos = 6; break;
    }
    return weaponPos;
}

/*
 * Returns the mount code for a mount id (1-6). Ids 1 and 2 pick one code of
 * each pair from the weapon's mount mask.
 */
int x1_WpnPosToOptMnt(int mountId, int weaponId) {
    WpnRecord *weapon = 0;
    int result = 0;

    if (weaponId != 0) {
        weapon = X1_OVERLAY_CALL(1, x1_dataWpnGet)(weaponId);
    }

    switch (mountId) {
    case 1:
        if (weapon != 0) {
            result = (weapon->mountMask & MENU_MOUNT_MASK_BIT0) != 0 ? MENU_MOUNT_CODE_BIT0 : MENU_MOUNT_CODE_BIT1;
        }
        break;
    case 2:
        if (weapon != 0) {
            result = (weapon->mountMask & MENU_MOUNT_MASK_BIT4) != 0 ? MENU_MOUNT_CODE_BIT4 : MENU_MOUNT_CODE_BIT5;
        }
        break;
    case 3: result = MENU_MOUNT_CODE_BIT2; break;
    case 4: result = MENU_MOUNT_CODE_BIT6; break;
    case 5: result = MENU_MOUNT_CODE_BIT3; break;
    case 6: result = MENU_MOUNT_CODE_BIT7; break;
    }

    return result;
}

int x1_MenuWpnMountIdChange(int unused, int mountIndex) {
    int mountIds[MENU_MOUNT_BIT_COUNT];

    __builtin_memcpy(mountIds, x1_wpnMountIdTable, sizeof(mountIds));
    (void)unused;
    if (mountIndex < 2) {
        return mountIds[mountIndex + 5];
    }
    return mountIds[mountIndex - 1];
}

int x1_PosEquipToMntPos(void) {
    return 0;
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const int x1_wpnMountIdTable[8] = {32, 24, 34, 26, 35, 27, 33, 25};

static unsigned short chrEquipGet(int charId) {
    if (charId < MENU_CHAR_AGWS_FIRST) {
        return 0x8000 >> (charId - 1);
    }
    return 0x8000 >> (charId - MENU_CHAR_AGWS_FIRST);
}

static int wpnInfoGet(int weaponType) {
    return (weaponType < MENU_CHAR_AGWS_FIRST) ? MENU_EQUIP_CLASS_CHARACTER : MENU_EQUIP_CLASS_AGWS;
}

/* Returns 1 when the character can equip the weapon, by its class and character masks. */
int x1_MenuWeaponEquipCheck(int charId, int weaponId) {
    unsigned short characterMask;
    int weaponClassMask;
    WpnRecord *weapon;

    if (charId == 0) {
        return 0;
    }
    characterMask = chrEquipGet(charId);
    weaponClassMask = wpnInfoGet(charId);
    if (weaponId == 0) {
        return 0;
    }

    weapon = x1_dataWpnGet(weaponId);
    if ((weapon->categoryMask & weaponClassMask) == 0) {
        return 0;
    }
    return (weapon->characterEquipMask & characterMask) != 0;
}

/*
 * Returns the mount code the weapon would take at weaponPosition, or 0 when the
 * weight limit, its mount masks or the positions taken by the character's other
 * weapons block it. The weapon in replacementSlot is not counted.
 */
int x1_MenuWeaponEquipPosCheck(int charId, int weaponId, int weaponPosition, int replacementSlot) {
    MenuUnitOrg *character;
    WpnRecord *weapon;
    unsigned char occupiedPositions = 0;
    unsigned short blockedPositions = 0;
    int weight;
    int slot;
    int equipmentIndex;
    int requestedPosition;
    int supportedPositions;
    int result = 0;
    int capacity;
    int mountCode;
    int bitIndex;
    int bit;
    unsigned char alternatives;
    unsigned char mountMask;

    character = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(charId);
    if ((unsigned int)(weaponId - 1) >= MENU_WEAPON_ID_COUNT) {
        return 0;
    }
    weapon = X1_OVERLAY_CALL(1, x1_dataWpnGet)(weaponId);
    supportedPositions = weapon->mountMask;
    if (!(weapon->characterEquipMask & chrEquipGet(charId))) {
        return 0;
    }
    capacity = MENU_EQUIP_WEIGHT_LIMIT;
    if (charId == MENU_CHAR_AG_05) {
        capacity = MENU_EQUIP_WEIGHT_LIMIT_AG_05;
    }
    /* Total the weight of the other equipped weapons, then check the new one fits. */
    weight = 0;
    for (equipmentIndex = 0; equipmentIndex < MENU_WEAPON_SLOT_COUNT; equipmentIndex++) {
        if (character->weapon[equipmentIndex] != 0 && equipmentIndex != replacementSlot) {
            weight += X1_OVERLAY_CALL(1, x1_dataWpnGet)(character->weapon[equipmentIndex])->equipWeight;
        }
    }
    if (capacity < weight + X1_OVERLAY_CALL(1, x1_dataWpnGet)(weaponId)->equipWeight) {
        return 0;
    }
    /* Collect the positions taken by the other weapons and the positions their mount pairs block. */
    requestedPosition = x1_OptMntToPosEquip(x1_WpnPosToOptMnt(weaponPosition, weaponId) & 0xff);
    x1_OptMntToPosEquip2(x1_WpnPosToOptMnt(weaponPosition, weaponId) & 0xff);
    for (equipmentIndex = 0; equipmentIndex < MENU_WEAPON_SLOT_COUNT; equipmentIndex++) {
        if (equipmentIndex != replacementSlot) {
            occupiedPositions =
                (occupiedPositions | x1_OptMntToPosEquip(character->weaponMount[equipmentIndex] & 0xff)) & 0xff;
        }
    }
    for (equipmentIndex = 0; equipmentIndex < MENU_MOUNT_BIT_COUNT; equipmentIndex++) {
        if ((occupiedPositions >> equipmentIndex) & 1) {
            mountCode = x1_PosEquipToOptMnt((1 << equipmentIndex) & 0xff);
            for (slot = 0; slot < MENU_WEAPON_SLOT_COUNT; slot++) {
                if (character->weaponMount[slot] == mountCode && character->weapon[slot] != 0) {
                    int existingBit;

                    weapon = X1_OVERLAY_CALL(1, x1_dataWpnGet)(character->weapon[slot]);
                    mountMask = weapon->mountMask;
                    for (bitIndex = 0; bitIndex < 2; bitIndex++) {
                        unsigned short alternatives;
                        existingBit = MENU_MOUNT_MASK_BIT7 >> bitIndex;
                        alternatives = mountMask & ~existingBit & MENU_MOUNT_MASK_HIGH;
                        if (weapon->mountMask & existingBit) {
                            if (alternatives & MENU_MOUNT_MASK_BIT4) {
                                alternatives |= MENU_MOUNT_MASK_BIT5;
                            }
                            if (alternatives & MENU_MOUNT_MASK_BIT5) {
                                alternatives |= MENU_MOUNT_MASK_BIT4;
                            }
                            blockedPositions |= alternatives;
                        }
                    }
                    for (bitIndex = 0; bitIndex < 2; bitIndex++) {
                        unsigned char lowMountMask = weapon->mountMask;
                        existingBit = MENU_MOUNT_MASK_BIT3 >> bitIndex;
                        alternatives = mountMask & ~existingBit & MENU_MOUNT_MASK_LOW;
                        if (lowMountMask & existingBit) {
                            if (alternatives & MENU_MOUNT_MASK_BIT0) {
                                alternatives |= MENU_MOUNT_MASK_BIT1;
                            }
                            if (alternatives & MENU_MOUNT_MASK_BIT1) {
                                alternatives |= MENU_MOUNT_MASK_BIT0;
                            }
                            blockedPositions |= alternatives;
                        }
                    }
                }
            }
            for (slot = 0; slot < MENU_WEAPON_SLOT_COUNT; slot++) {
                if (character->weapon[slot] == 0x4f || character->weapon[slot] == 0x54) {
                    blockedPositions |= MENU_MOUNT_MASK_PAIR_HIGH;
                }
            }
        }
    }
    /* Blocks each mount bit of the new weapon whose alternative mount bits are already occupied. */
    weapon = X1_OVERLAY_CALL(1, x1_dataWpnGet)(weaponId);
    mountMask = weapon->mountMask;
    for (bitIndex = 0; bitIndex < 2; bitIndex++) {
        unsigned short alternatives;
        bit = MENU_MOUNT_MASK_BIT7 >> bitIndex;
        alternatives = mountMask & ~bit & MENU_MOUNT_MASK_HIGH;
        if (weapon->mountMask & bit) {
            if (alternatives & MENU_MOUNT_MASK_BIT4) {
                alternatives |= MENU_MOUNT_MASK_BIT5;
            }
            if (alternatives & MENU_MOUNT_MASK_BIT5) {
                alternatives |= MENU_MOUNT_MASK_BIT4;
            }
            if (occupiedPositions & alternatives) {
                blockedPositions = (blockedPositions | bit) & 0xff;
            }
        }
    }
    for (bitIndex = 0; bitIndex < 2; bitIndex++) {
        unsigned char lowMountMask = weapon->mountMask;
        bit = MENU_MOUNT_MASK_BIT3 >> bitIndex;
        alternatives = mountMask & ~bit & MENU_MOUNT_MASK_LOW;
        if (lowMountMask & bit) {
            if (alternatives & MENU_MOUNT_MASK_BIT0) {
                alternatives |= MENU_MOUNT_MASK_BIT1;
            }
            if (alternatives & MENU_MOUNT_MASK_BIT1) {
                alternatives |= MENU_MOUNT_MASK_BIT0;
            }
            if (occupiedPositions & alternatives) {
                blockedPositions = (blockedPositions | bit) & 0xff;
            }
        }
    }
    if ((weaponId == 0x4f || weaponId == 0x54) && (occupiedPositions & MENU_MOUNT_MASK_PAIR_HIGH)) {
        blockedPositions |= MENU_MOUNT_MASK_PAIR_LOW;
    }
    if ((requestedPosition & supportedPositions) && (requestedPosition & ~blockedPositions)) {
        result = x1_WpnPosToOptMnt(weaponPosition, weaponId) & 0xff;
    }
    return result;
}

/*
 * Returns 1 when the accessory can go in slotIndex (any slot when it is
 * negative). Returns 0 when the character cannot use it or it conflicts with
 * the accessories already equipped.
 */
int x1_MenuAccessoryEquipCheck(int charId, int accessoryId, int slotIndex) {
    unsigned short characterMask;
    MenuUnitOrg *characterWeapons;
    BattleAccessoryPriceRecord *accessory;
    unsigned short categoryToScan;
    int index;

    if (charId == 0) {
        return 0;
    }

    characterMask = chrEquipGet(charId);
    characterWeapons = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(charId);

    if (accessoryId == 0) {
        return 0;
    }

    accessory = (BattleAccessoryPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAccGet)(accessoryId);
    if ((accessory->equipMask & characterMask) == 0) {
        return 0;
    }

    if (slotIndex < 0) {
        return 1;
    }

    if (characterWeapons->accessory[slotIndex] != 0) {
        BattleAccessoryPriceRecord *equipped = (BattleAccessoryPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAccGet)(characterWeapons->accessory[slotIndex]);

        if (equipped->category == accessory->category) {
            if (equipped->category != 2) {
                return 1;
            }
            if (characterWeapons->accessory[slotIndex] == accessoryId) {
                return 1;
            }
        }
    }

    categoryToScan = charId < MENU_CHAR_AGWS_FIRST ? accessory->category : 2;

    if (categoryToScan == 2) {
        for (index = 0; index < MENU_ACCESSORY_SLOT_COUNT; index++) {
            if (characterWeapons->accessory[index] == accessoryId) {
                return 0;
            }
        }
    } else if (accessory->category != 2) {
        for (index = 0; index < MENU_ACCESSORY_SLOT_COUNT; index++) {
            short equippedId = characterWeapons->accessory[index];

            if (equippedId != 0) {
                BattleAccessoryPriceRecord *equipped = (BattleAccessoryPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAccGet)(equippedId);

                if (equipped->category == accessory->category) {
                    return 0;
                }
            }
        }
    }

    return 1;
}

/*
 * Returns 0 when the weapon takes no bullets or ammoId is 0. Returns 1 for
 * ammoId -1, otherwise ammoId when that ammunition belongs to the weapon.
 */
int x1_MenuBulletCheck(int weaponId, int ammoId) {
    if (weaponId == 0) {
        return 0;
    }
    if ((x1_dataWpnGet(weaponId)->flags & WEAPON_FLAG_NEEDS_BULLETS) == 0) {
        return 0;
    }
    if (ammoId < 0) {
        return 1;
    }
    if (ammoId == 0) {
        return 0;
    }
    return (((BattleBulletPriceRecord *)x1_dataAttGet(ammoId))->weaponId ^ weaponId) == 0 ? ammoId : 0;
}

/*
 * Returns whether the weapon's bullets apply to charNo: never for Chaos and
 * Momo, func_A197E8(MENU_CHAR_SHION, 0x3E) for Shion, and the weapon-only check for the others.
 */
int x1_MenuBulletCheck2(int weaponId, int charNo) {
    switch (charNo) {
    case MENU_CHAR_CHAOS:
    case MENU_CHAR_MOMO: return 0;
    case MENU_CHAR_SHION: return X1_OVERLAY_CALL(1, x1_dataSpecLearnGet)(MENU_CHAR_SHION, 0x3E) != 0;
    default: return x1_MenuBulletCheck(weaponId, -1);
    }
}

int x1_MenuFrameEquipCheck(int charId, int frameId) {
    if (frameId == 0) {
        return 0;
    }
    return (((BattleFramePriceRecord *)x1_dataFrmGet(frameId))->equipMask & chrEquipGet(charId)) != 0;
}

int x1_MenuEngineEquipCheck(int charId, int engineId) {
    if (engineId == 0) {
        return 0;
    }
    return (((BattleEnginePriceRecord *)x1_dataEngGet(engineId))->equipMask & chrEquipGet(charId)) != 0;
}

/* Returns the character id whose AGWS id is agwsId, searching ids below MENU_CHAR_BIC_13, or 0. */
int x1_MenuAgwsPilotCheck(int agwsId) {
    int charId = 1;

    do {
        if (((MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(charId))->agwsId == agwsId) {
            return charId;
        }
        charId++;
    } while (charId < MENU_CHAR_BIC_13);
    return 0;
}

/* Returns the summed wagl value of the character's equipped weapons, or 0 when chrNo is 0. */
int x1_MenuAgwsWaglGet(int chrNo) {
    MenuUnitOrg *org;
    short weaponId;
    int result;
    int total;
    int slot;

    result = 0;
    total = 0;
    if (chrNo != 0) {
        org = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(chrNo);
        for (slot = 0; slot < MENU_WEAPON_SLOT_COUNT; slot++) {
            weaponId = org->weapon[slot];
            if (weaponId != 0) {
                total += X1_OVERLAY_CALL(1, x1_dataWpnGet)(weaponId)->wagl;
            }
        }
        result = total;
    }
    return result;
}

/* Comparator: puts the entry with the greater sort name first. */
static void MenuSortSubType05(int *first, int *second) {
    const unsigned char *firstName = x1_MenuTextGet(*first)->sortName;
    const unsigned char *secondName = x1_MenuTextGet(*second)->sortName;
    unsigned char firstChar = *firstName++;

    for (;;) {
        unsigned char secondChar;

        secondChar = *secondName++;
        if (firstChar < secondChar) {
            int savedIndex = *first;
            *first = *second;
            *second = savedIndex;
            return;
        }
        if (firstChar != secondChar || firstChar == 0) {
            return;
        }
        firstChar = *firstName++;
    }
}

/* Comparator: puts the entry with the smaller sort name first. */
static void MenuSortSubType04(int *first, int *second) {
    const unsigned char *firstName = x1_MenuTextGet(*first)->sortName;
    const unsigned char *secondName = x1_MenuTextGet(*second)->sortName;
    unsigned char firstChar;
    unsigned char secondChar;

    for (;;) {
        secondChar = *secondName++;
        firstChar = *firstName++;
        if (secondChar < firstChar) {
            int savedIndex = *first;
            *first = *second;
            *second = savedIndex;
            return;
        }
        if (firstChar != secondChar || firstChar == 0) {
            return;
        }
    }
}

/* Comparator: orders two entries by box count, ascending. */
static void MenuSortSubType03(int *first, int *second) {
    int firstCount = x1_MenuBoxChk(*first);

    if (x1_MenuBoxChk(*second) < firstCount) {
        int savedIndex = *first;
        *first = *second;
        *second = savedIndex;
    }
}

/* Comparator: orders two entries by box count, descending. */
static void MenuSortSubType02(int *first, int *second) {
    int firstCount = x1_MenuBoxChk(*first);

    if (firstCount < x1_MenuBoxChk(*second)) {
        int savedIndex = *first;
        *first = *second;
        *second = savedIndex;
    }
}

/* Comparator: orders two values descending. */
static void MenuSortSubType01(int *first, int *second) {
    unsigned int firstValue = (unsigned int)*first;
    unsigned int secondValue = (unsigned int)*second;

    if (firstValue < secondValue) {
        *first = (int)secondValue;
        *second = (int)firstValue;
    }
}

/* Comparator: orders two values ascending. */
static void MenuSortSubType00(int *first, int *second) {
    unsigned int firstValue = (unsigned int)*first;
    unsigned int secondValue = (unsigned int)*second;

    if (secondValue < firstValue) {
        *first = (int)secondValue;
        *second = (int)firstValue;
    }
}

/* Sorts a buffer's entries in place with the comparator selected by sortMode. */
void x1_MenuSortChange(int bufferIndex, int sortMode) {
    int *entries = sort[bufferIndex];
    int count = 0;
    void (*compare)(int *, int *) = f_11[sortMode];
    int *next = &entries[1];
    int entry;
    int first;
    int second;

    if (entries[0] != 0) {
        do {
            entry = *next++;
            count++;
        } while (entry != 0);
    }
    if (count != 0) {
        for (first = 0; first < count - 1; first++) {
            for (second = first + 1; second < count; second++) {
                compare(&entries[first], &entries[second]);
            }
        }
    }
}

/* Returns the number of entries in a sort buffer. */
int x1_MenuSortCheck(int listIndex) {
    int *row = sort[listIndex];
    int *entry = row + 1;
    int value;
    int count = 0;

    if (*row != 0) {
        do {
            value = *entry;
            entry++;
            count++;
        } while (value != 0);
    }
    return count;
}

/*
 * Fills sort buffer bufferIndex with the encoded ids of the categories in
 * categoryMask, narrowed by filter, and ends the list with 0.
 */
void x1_MenuSortSet(int bufferIndex, int categoryMask, int filter) {
    struct MenuWeaponRangePair {
        unsigned char first;
        unsigned char last;
    } weaponRanges[MENU_WEAPON_RANGE_COUNT];
    int party[8];
    int *entry = sort[bufferIndex];
    int id;
    int first;
    int last;
    int range;
    int weaponCategory;
    int weaponPosition;
    int bitIndex;
    unsigned int mountBits;
    int availableMounts;
    int accessoryCategory;
    int requiresAssociatedId;
    int partyCount;
    int *partyMember;
    int currentMember;
    WpnRecord *weapon;
    BattleAccessoryPriceRecord *accessory;
    MenuUnitOrg *character;
    short selectedCharId;
    short *etherId;
    int currentEtherId;

    memset(entry, 0, sizeof(sort[bufferIndex]));
    /* Items: the shop lists every item id, the inventory only the held ones. */
    if (categoryMask & MENU_SORT_ITEM) {
        if (filter == MENU_SORT_FILTER_SHOP) {
            for (id = 1; id < MENU_ITEM_ID_END; id++) {
                *entry++ = x1_MenuIdChange((short)id, MENU_CATEGORY_ITEM);
            }
        } else {
            id = 1;
            goto inventory_bound;
            do {
                if (x1_dataItmBoxChk(id) > 0) {
                    *entry++ = x1_MenuIdChange((short)id, MENU_CATEGORY_ITEM);
                }
                id++;
            inventory_bound:;
            } while (id < MENU_ITEM_ID_END);
        }
    }
    if (categoryMask & MENU_SORT_EVENT_ITEM) {
        first = 1;
        last = MENU_EVENT_ITEM_LAST;
        if (filter == MENU_SORT_FILTER_EVENT_SHOP) {
            first = MENU_EVENT_ITEM_SHOP_FIRST;
            last = MENU_EVENT_ITEM_SHOP_LAST;
        }
        for (id = first; id <= last; id++) {
            if (x1_dataEvtBoxChk(id) > 0) {
                if (id != MENU_EVENT_ITEM_SHION_MWS || x1_MenuEquipStealMaskCheck() != 1) {
                    *entry++ = (id & MENU_ENTRY_ID_MASK) + MENU_ENTRY_EVENT_ITEM_BASE;
                }
            }
        }
    }
    /* Weapons: the id range of the filter, then the mount check when a position is given. */
    if ((categoryMask & MENU_SORT_WEAPON) && x1_MenuEquipStealMaskCheck() == 0) {
        __builtin_memcpy(weaponRanges,
                         (const struct MenuWeaponRangePair[9]){
                             {1, 11}, {12, 23}, {69, 69}, {0, 0}, {41, 45}, {24, 40}, {46, 56}, {70, 114}, {1, 69}},
                         sizeof(weaponRanges));
        weaponPosition = 0;
        switch (filter) {
        case MENU_SORT_FILTER_AGWS:
            range = MENU_WEAPON_RANGE_AGWS;
            weaponCategory = MENU_EQUIP_CLASS_AGWS;
            break;
        case MENU_SORT_FILTER_CHARACTER:
            weaponCategory = MENU_EQUIP_CLASS_CHARACTER;
            range = MENU_WEAPON_RANGE_ALL_CHARACTERS;
            break;
        default:
            if (filter & MENU_EQUIP_CLASS_AGWS) {
                weaponCategory = MENU_EQUIP_CLASS_AGWS;
                weaponPosition = filter & ~MENU_EQUIP_CLASS_AGWS;
                range = MENU_WEAPON_RANGE_AGWS;
            } else {
                weaponCategory = MENU_EQUIP_CLASS_CHARACTER;
                range = filter - 1;
            }
            break;
        }
        for (id = weaponRanges[range].first; id <= weaponRanges[range].last; id++) {
            if (x1_dataWpnBoxChk(id) > 0) {
                weapon = X1_OVERLAY_CALL(1, x1_dataWpnGet)(id);
                if (!(weapon->categoryMask & weaponCategory)) {
                    continue;
                }
                if (weaponPosition != 0) {
                    availableMounts = weapon->mountMask;
                    mountBits = 0x88;
                    for (bitIndex = 0; bitIndex < 2; bitIndex++) {
                        if (availableMounts & mountBits) {
                            availableMounts &= mountBits;
                            break;
                        }
                        mountBits >>= 1;
                    }
                    if (!(availableMounts & x1_OptMntToPosEquip2(x1_WpnPosToOptMnt(weaponPosition, id) & 0xff))) {
                        continue;
                    }
                }
                *entry++ = x1_MenuIdChange((short)id, MENU_CATEGORY_WEAPON);
            }
        }
    }
    /* Bullets: the id range of one character's bullets, the AGWS ones, or both. */
    if (categoryMask & MENU_SORT_BULLET) {
        id = 0;
        last = 0;
        if (x1_MenuEquipStealMaskCheck() == 0) {
            switch (filter) {
            case MENU_CHAR_SHION:
                id = 1;
                last = 15;
                break;
            case MENU_CHAR_KOSMOS:
                id = 16;
                last = 30;
                break;
            case MENU_CHAR_ZIGGY:
                id = 31;
                last = 45;
                break;
            case MENU_CHAR_JR:
                id = 46;
                last = MENU_BULLET_ID_CHARACTER_LAST;
                break;
            case MENU_SORT_FILTER_CHARACTER:
                id = 1;
                last = MENU_BULLET_ID_CHARACTER_LAST;
                break;
            case MENU_SORT_FILTER_AGWS:
                id = MENU_BULLET_ID_AGWS_FIRST;
                last = MENU_BULLET_ID_LAST;
                break;
            case MENU_SORT_FILTER_BOTH:
                id = 1;
                last = MENU_BULLET_ID_LAST;
                break;
            }
            for (; id <= last; id++) {
                if (x1_dataBltBoxChk(id) > 0) {
                    *entry++ = x1_MenuIdChange((short)id, MENU_CATEGORY_BULLET);
                }
            }
        }
    }
    /* Accessories: by category, optionally only those with an associated id. */
    if ((categoryMask & MENU_SORT_ACCESSORY) && x1_MenuEquipStealMaskCheck() == 0) {
        accessoryCategory = filter;
        requiresAssociatedId = 0;
        if (filter > 0) {
            accessoryCategory = filter & 0xff;
            requiresAssociatedId = filter >> 8;
        }
        switch (accessoryCategory) {
        case MENU_SORT_FILTER_CHARACTER:
            for (id = 1; id < MENU_ACCESSORY_AGWS_FIRST; id++) {
                if (x1_dataAccBoxChk(id) > 0) {
                    *entry++ = x1_MenuIdChange((short)id, MENU_CATEGORY_ACCESSORY);
                }
            }
            break;
        case MENU_SORT_FILTER_AGWS:
            for (id = MENU_ACCESSORY_AGWS_FIRST; id < MENU_ACCESSORY_ID_END; id++) {
                if (x1_dataAccBoxChk(id) > 0) {
                    *entry++ = x1_MenuIdChange((short)id, MENU_CATEGORY_ACCESSORY);
                }
            }
            break;
        case 0:
        case 1:
        case 2:
            for (id = 1; id < MENU_ACCESSORY_AGWS_FIRST; id++) {
                if (x1_dataAccBoxChk(id) <= 0) {
                    continue;
                }
                accessory = (BattleAccessoryPriceRecord *)X1_OVERLAY_CALL(1, x1_dataAccGet)(id);
                if (requiresAssociatedId != 0 && accessory->associatedId == 0) {
                    continue;
                }
                switch (accessoryCategory) {
                case 0:
                    if (accessory->category == 1) {
                        *entry++ = x1_MenuIdChange((short)id, MENU_CATEGORY_ACCESSORY);
                    }
                    break;
                case 1:
                    if (accessory->category == 0) {
                        *entry++ = x1_MenuIdChange((short)id, MENU_CATEGORY_ACCESSORY);
                    }
                    break;
                case 2:
                    if (accessory->category == 2) {
                        *entry++ = x1_MenuIdChange((short)id, MENU_CATEGORY_ACCESSORY);
                    }
                    break;
                }
            }
            break;
        }
    }
    if ((categoryMask & MENU_SORT_CHARACTER) && filter == 1) {
        partyMember = party;
        partyCount = x1_PartyAllPartyGet(partyMember, 1);
        id = 0;
        if (partyCount > 0) {
            do {
                currentMember = *partyMember;
                if (currentMember == 0) {
                    break;
                }
                if (currentMember != MENU_CHAR_KOSMOS && currentMember != MENU_CHAR_ZIGGY) {
                    *entry++ = x1_MenuIdChange((short)*partyMember, MENU_CATEGORY_CHARACTER);
                }
                id++;
                partyMember++;
            } while (id < partyCount);
        }
    }
    /* Skills and ethers of the selected character. */
    if (categoryMask & MENU_SORT_SKILL) {
        selectedCharId = filter;
        for (id = 1; id < MENU_SKILL_ID_END; id++) {
            if (X1_OVERLAY_CALL(1, x1_dataSkillLearnGet)(selectedCharId, id) != 0) {
                *entry++ = (id & MENU_ENTRY_ID_MASK) + MENU_ENTRY_SKILL_BASE;
            }
        }
    }
    if (categoryMask & MENU_SORT_ETHER) {
        selectedCharId = filter;
        if (((unsigned int)filter >> 16) == 0) {
            for (id = 1; id < MENU_ETHER_ID_END; id++) {
                if (X1_OVERLAY_CALL(1, x1_dataEtherLearnGet)(selectedCharId, id) != 0) {
                    *entry++ = (id & MENU_ENTRY_ID_MASK) + MENU_ENTRY_ETHER_BASE;
                }
            }
        } else {
            id = 0;
            character = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(selectedCharId);
            etherId = character->etherId;
            currentEtherId = *etherId;
            if (currentEtherId != 0) {
                currentEtherId = (currentEtherId & MENU_ENTRY_ID_MASK) + MENU_ENTRY_ETHER_BASE;
                do {
                    do {
                        *entry++ = currentEtherId;
                        ++id;
                        ++etherId;
                    } while (0);
                    if (id < MENU_ETHER_SLOT_COUNT) {
                        currentEtherId = *etherId;
                        if (currentEtherId == 0) {
                            break;
                        }
                        currentEtherId = (currentEtherId & MENU_ENTRY_ID_MASK) + MENU_ENTRY_ETHER_BASE;
                        continue;
                    }
                    break;
                } while (1);
            }
        }
    }
    *entry = 0;
}

void *x1_MenuSortAddrGet(int listIndex) {
    return sort[listIndex];
}

int x1_MenuSortGet(int listIndex, int entryIndex) {
    /* The original does not check the entry. The technique menu asks for entry -1 while its
     * list window has no row selected. Below a list the original reads the end of the list in
     * front of it, and below list 0 the last word of fname_13, which lay in front of sort: the
     * tail of a file name buffer, zero unless a name of 124 bytes or more was built there. */
    if (entryIndex < 0) {
        static int reported;
        int flat = listIndex * MENU_LIST_CAPACITY + entryIndex;
        if (!reported) {
            reported = 1;
            X1_ORIGINAL_DEFECT(A2, "MenuSortGet: a negative entry reads the word in front of the list");
        }
        if (flat >= 0)
            return sort[flat / MENU_LIST_CAPACITY][flat % MENU_LIST_CAPACITY];
        if (flat == -1) {
            const unsigned char *tail = (const unsigned char *)&fname_13[MENU_FILE_NAME_SIZE - 4];
            return (int)((unsigned int)tail[0] | (unsigned int)tail[1] << 8 | (unsigned int)tail[2] << 16 |
                         (unsigned int)tail[3] << 24);
        }
        return 0;
    }
    return sort[listIndex][entryIndex];
}

/* Encodes a 16-bit id with a category in the high bits. */
int x1_MenuIdChange(short id, int highPart) {
    return id + (highPart << MENU_ENTRY_CATEGORY_SHIFT);
}

void x1_subListMake00(MenuListEntry *entry, int index) {
    entry->name = x1_MenuTextGet(index)->name;
    entry->amount = x1_MenuBoxChk(index);
    entry->flag = 0;
}

void x1_subListMake01(MenuListEntry *entry, int index) {
    entry->name = x1_MenuTextGet(index)->name;
    entry->amount = x1_MenuBoxMoneyGet(index, 0);
    entry->flag = 0;
}

/* Builds the display list of a sort buffer and ends it with a "No data." row. */
MenuListEntry *x1_MenuListMake(int listIndex, int mode) {
    MenuListEntry *list = mw_list[listIndex];
    MenuListEntry *entry = list;
    int *row = sort[listIndex];
    void (*fill)(MenuListEntry *, int);
    int index;
    int next;

    fill = (mode == MENU_LIST_MODE_SHOP) ? x1_subListMake01 : x1_subListMake00;

    index = *row;
    if (index != 0) {
        do {
            fill(entry, index);
            entry++;
            row++;
            next = *row;
            index = next;
        } while (next != 0);
    }
    entry->amount = MENU_LIST_NO_DATA_AMOUNT;
    entry->name = msg_12;
    entry->flag = 0;
    entry[1].name = 0;
    return list;
}

MenuListEntry *x1_MenuListGet(int listIndex) {
    return mw_list[listIndex];
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const char x1_roboEtcPath[15] = "data\\robo\\etc\\";

const char x1_yamamotoMotPath[19] = "data\\yamamoto\\mot\\";

const char x1_motionPath[13] = "data\\motion\\";

const char x1_menuAgwsName[9] = "menuagws";

const char x1_mtnMeqpName[9] = "mtn_meqp";

/* MenuFileNameGet writes the monster number into the last three digits. */
char x1_gunoMotionName[9] = "guno_000";

/* Builds the file name for a resource kind and model or motion id in a shared buffer, and returns it. */
char *x1_MenuFileNameGet(int id, unsigned int resourceKind) {
    short modelId = id;

    switch (resourceKind) {
    case MENU_FILE_MODEL_LEX:
    case MENU_FILE_MODEL_XTX:
    case MENU_FILE_MODEL_JNT:
        if (modelId == MENU_MODEL_ID_UKN_AGWS) {
            strcpy(fname_13, f_base_14[MENU_PATH_ROBO_ETC]);
            strcat(fname_13, f_ukn_name_16[0]);
        } else {
            x1_RES_GetMdlFileName(fname_13, modelId);
        }
        strcat(fname_13, f_exten_15[resourceKind]);
        break;
    case MENU_FILE_MOTION:
        switch ((modelId >> 12) & 15) {
        case MENU_MODEL_KIND_CHARACTER:
            strcpy(fname_13, f_base_14[MENU_PATH_MOTION]);
            strcat(fname_13, f_char_mot_17[MENU_CHARMOT_MEQP]);
            strcat(fname_13, f_exten_15[MENU_EXT_FPK]);
            break;
        case MENU_MODEL_KIND_AGWS:
            if (modelId == MENU_MODEL_ID_UKN_AGWS) {
                strcpy(fname_13, f_base_14[MENU_PATH_MOTION]);
                strcat(fname_13, f_char_mot_17[MENU_CHARMOT_UKN_G]);
                strcat(fname_13, f_exten_15[MENU_EXT_FPK]);
            } else {
                strcpy(fname_13, f_base_14[MENU_PATH_MOTION]);
                strcat(fname_13, f_char_mot_17[MENU_CHARMOT_AGWS]);
                strcat(fname_13, f_exten_15[MENU_EXT_FPK]);
            }
            break;
        case MENU_MODEL_KIND_MONSTER: {
            int monsterId = modelId == MENU_MODEL_ID_MONSTER_ALIAS ? MENU_MONSTER_ALIAS_MOTION_ID
                                                                   : modelId - MENU_MODEL_ID_MONSTER_BASE;
            char *motionName = f_mons_mot_18[0];

            strcpy(fname_13, f_base_14[MENU_PATH_YAMAMOTO_MOT]);
            motionName[7] = monsterId % 10 + '0';
            monsterId /= 10;
            motionName[6] = monsterId % 10 + '0';
            monsterId /= 10;
            motionName[5] = monsterId % 10 + '0';
            strcat(fname_13, motionName);
            strcat(fname_13, f_exten_15[MENU_EXT_BIN]);
        } break;
        }
        break;
    case MENU_FILE_MODEL2_LEX:
    case MENU_FILE_MODEL2_JNT:
        x1_RES_GetMdlFileName(fname_13, modelId + MENU_MODEL2_ID_OFFSET);
        if (resourceKind == MENU_FILE_MODEL2_LEX) {
            strcat(fname_13, f_exten_15[MENU_EXT_LEX]);
        } else {
            strcat(fname_13, f_exten_15[MENU_EXT_JNT]);
        }
        break;
    }
    return fname_13;
}

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(x1_numberDigitTexts.text[0], X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N0),
    X1_TEXT_POINTER_CELL(x1_numberDigitTexts.text[1], X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N1),
    X1_TEXT_POINTER_CELL(x1_numberDigitTexts.text[2], X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N2),
    X1_TEXT_POINTER_CELL(x1_numberDigitTexts.text[3], X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N3),
    X1_TEXT_POINTER_CELL(x1_numberDigitTexts.text[4], X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N4),
    X1_TEXT_POINTER_CELL(x1_numberDigitTexts.text[5], X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N5),
    X1_TEXT_POINTER_CELL(x1_numberDigitTexts.text[6], X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N6),
    X1_TEXT_POINTER_CELL(x1_numberDigitTexts.text[7], X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N7),
    X1_TEXT_POINTER_CELL(x1_numberDigitTexts.text[8], X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N8),
    X1_TEXT_POINTER_CELL(x1_numberDigitTexts.text[9], X1_TEXT_MAIN_NUMBER_DIGIT_TEXTS_N9),
    X1_TEXT_POINTER_CELL(tag_name_3[1], X1_TEXT_MAIN_COMBATANT_TEXT),
    X1_TEXT_POINTER_CELL(tag_name_3[3], X1_TEXT_MAIN_REGISTERED_COMBATANT_TEXT),
    X1_TEXT_POINTER_CELL(tag_name_3[4], X1_TEXT_MAIN_REGISTERED_RESERVE_TEXT),
    X1_TEXT_POINTER_CELL(para_name_4[2], X1_TEXT_MAIN_STRENGTH_TEXT),
    X1_TEXT_POINTER_CELL(para_name_4[3], X1_TEXT_MAIN_VITALITY_TEXT),
    X1_TEXT_POINTER_CELL(para_name_4[4], X1_TEXT_MAIN_ETHER_ATTACK_TEXT),
    X1_TEXT_POINTER_CELL(para_name_4[5], X1_TEXT_MAIN_ETHER_DEFENSE_TEXT),
    X1_TEXT_POINTER_CELL(para_name_4[6], X1_TEXT_MAIN_DEXTERITY_TEXT),
    X1_TEXT_POINTER_CELL(char_name_6[4], X1_TEXT_MAIN_BLANK_NAME_TEXT),
    X1_TEXT_POINTER_CELL(char_name_6[8], X1_TEXT_MAIN_CASSIRIA_TEXT),
    X1_TEXT_POINTER_CELL(char_name_6[9], X1_TEXT_MAIN_CATALINA_TEXT),
    X1_TEXT_POINTER_CELL(char_name_6[17], X1_TEXT_MAIN_VX10000_NAME),
    X1_TEXT_POINTER_CELL(char_name_6[20], X1_TEXT_MAIN_VX20000_NAME),
    X1_TEXT_POINTER_CELL(char_name2_7[0], X1_TEXT_MAIN_ZIGGURAT8_NAME),
    X1_TEXT_ARRAY_CELL(msg_12, X1_TEXT_MAIN_MENU_1_MSG_12),
    X1_TEXT_ARRAY_CELL(x1_toText, X1_TEXT_MAIN_TO_TEXT),
    X1_TEXT_ARRAY_CELL(x1_targetText, X1_TEXT_MAIN_TARGET_TEXT),
    X1_TEXT_ARRAY_CELL(x1_fromText, X1_TEXT_MAIN_FROM_TEXT),
    X1_TEXT_ARRAY_CELL(x1_userText, X1_TEXT_MAIN_USER_TEXT),
    X1_TEXT_ARRAY_CELL(x1_menu1ReserveText, X1_TEXT_MAIN_MENU1_RESERVE_TEXT),
    X1_TEXT_ARRAY_CELL(x1_evasionText, X1_TEXT_MAIN_EVASION_TEXT),
    X1_TEXT_ARRAY_CELL(x1_epText, X1_TEXT_MAIN_EP_TEXT),
    X1_TEXT_ARRAY_CELL(x1_menu1HpText, X1_TEXT_MAIN_MENU1_HP_TEXT),
    X1_TEXT_ARRAY_CELL(x1_evaText, X1_TEXT_MAIN_EVA_TEXT),
    X1_TEXT_ARRAY_CELL(x1_dexText, X1_TEXT_MAIN_DEX_TEXT),
    X1_TEXT_ARRAY_CELL(x1_edefText, X1_TEXT_MAIN_EDEF_TEXT),
    X1_TEXT_ARRAY_CELL(x1_eatkText, X1_TEXT_MAIN_EATK_TEXT),
    X1_TEXT_ARRAY_CELL(x1_vitText, X1_TEXT_MAIN_VIT_TEXT),
    X1_TEXT_ARRAY_CELL(x1_strText, X1_TEXT_MAIN_STR_TEXT),
    X1_TEXT_ARRAY_CELL(x1_bunnieName, X1_TEXT_MAIN_BUNNIE_NAME),
    X1_TEXT_ARRAY_CELL(x1_ag06Name, X1_TEXT_MAIN_AG06_NAME),
    X1_TEXT_ARRAY_CELL(x1_ag05Name, X1_TEXT_MAIN_AG05_NAME),
    X1_TEXT_ARRAY_CELL(x1_ag04Name, X1_TEXT_MAIN_AG04_NAME),
    X1_TEXT_ARRAY_CELL(x1_ag03Name, X1_TEXT_MAIN_AG03_NAME),
    X1_TEXT_ARRAY_CELL(x1_ag02Name, X1_TEXT_MAIN_AG02_NAME),
    X1_TEXT_ARRAY_CELL(x1_ag01Name, X1_TEXT_MAIN_AG01_NAME),
    X1_TEXT_ARRAY_CELL(x1_vx4000Name, X1_TEXT_MAIN_VX4000_NAME),
    X1_TEXT_ARRAY_CELL(x1_vx05Name, X1_TEXT_MAIN_VX05_NAME),
    X1_TEXT_ARRAY_CELL(x1_vx9000Name, X1_TEXT_MAIN_VX9000_NAME),
    X1_TEXT_ARRAY_CELL(x1_vx7000Name, X1_TEXT_MAIN_VX7000_NAME),
    X1_TEXT_ARRAY_CELL(x1_bic16Name, X1_TEXT_MAIN_BIC16_NAME),
    X1_TEXT_ARRAY_CELL(x1_bic15Name, X1_TEXT_MAIN_BIC15_NAME),
    X1_TEXT_ARRAY_CELL(x1_bic14Name, X1_TEXT_MAIN_BIC14_NAME),
    X1_TEXT_ARRAY_CELL(x1_bic13Name, X1_TEXT_MAIN_BIC13_NAME),
    X1_TEXT_ARRAY_CELL(x1_soldierName, X1_TEXT_MAIN_SOLDIER_NAME),
    X1_TEXT_ARRAY_CELL(x1_maryName, X1_TEXT_MAIN_MARY_NAME),
    X1_TEXT_ARRAY_CELL(x1_virgilName, X1_TEXT_MAIN_VIRGIL_NAME),
    X1_TEXT_ARRAY_CELL(x1_jrName, X1_TEXT_MAIN_JR_NAME),
    X1_TEXT_ARRAY_CELL(x1_momoName, X1_TEXT_MAIN_MOMO_NAME),
    X1_TEXT_ARRAY_CELL(x1_menu1ZiggyName, X1_TEXT_MAIN_MENU1_ZIGGY_NAME),
    X1_TEXT_ARRAY_CELL(x1_shionName, X1_TEXT_MAIN_SHION_NAME),
    X1_TEXT_ARRAY_CELL(x1_kosMosName, X1_TEXT_MAIN_KOS_MOS_NAME),
    X1_TEXT_ARRAY_CELL(x1_chaosName, X1_TEXT_MAIN_CHAOS_NAME),
    X1_TEXT_ARRAY_CELL(x1_noneName, X1_TEXT_MAIN_NONE_NAME),
};
X1_TEXT_CELLS(x1_text_cells)
