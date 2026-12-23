/*
 * EndouTest: the developers' test menu of the settlement screen, event texts, message
 * windows, numbers and sprites, menu models, the load and save screens, textures, JPEG
 * decoding, battle windows, models and shops. The original reached it from the title
 * through the table of test programs (x1_boot.h, test=EndouTest). The same file holds the
 * party pages of the in-game debug menu (PauseMenuPagePartyDebug, main/game_debug_menu.c).
 *
 * Differences from the original:
 * - The texture tests uploaded the rectangles of a texture set into the console's texture
 *   memory and drew them with hand-built GS packets. The port draws the same sprites with
 *   the 2D interface from the twin of the set (x1_boot.h), field by field as the comments
 *   decode the packets. The background of the texture test drew the flip buffer, which is
 *   the capture slot X1_FRAME_CAPTURE_FLIP here.
 * - Work buffers that the original took from fixed console addresses (the menu model pool at
 *   0x01000000 and its memory at 0x01100000) are a session block of game memory with the
 *   same offsets (endou_scratch).
 * - The model test asked the print module for the extended commands 0x6A to 0x6D, which
 *   name no entry of its table: in the original 0x6A read the word after the table as a
 *   function and 0x6B to 0x6D were dropped. The port's print module drops all four.
 */
#include "common.h"
#include "main/act_1.h"
#include "main/open_close_main.h"
#include "main/e_number_main.h"
#include "shared.h"
#include "main/e_battle_win_open.h"
#include "endou_test.h"
#include "main/control_entry.h"
#include "main/xgl_cd.h"
#include "main/xgl_font.h"
#include "main/end_print.h"
#include "main/e_message.h"
#include "main/act_2.h"
#include "main/data.h"
#include "main/file.h"
#include "main/game_snap_shot.h"
#include "main/menu_model.h"
#include "main/menu_shop.h"
#include "main/nml_model_set.h"
#include "main/party.h"
#include "main/res_get_path.h"
#include "main/window_tex_load.h"
#include "main/xgl_studio.h"
#include "main/xgl_thread.h"
#include "main/xgl_jpeg.h"
#include "main/xgl_pad.h"
#include "main/xgl_render.h"
#include "xgl_render.h"
#include "ov02/umn_event_text_symbol_check.h"
#include "ov02/tya_uml.h"
#include "x1_boot.h"
#include "x1_field_screens.h"
#include "x1_frame.h"
#include "x1_nml.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zr.h"

#include <stddef.h>
#include <string.h>

/* The first place at or after p with the alignment, counted from the start of the block of
 * game memory that holds p (the work area, which main/control_entry.c starts 64-aligned), as
 * the original counted it from address 0. Outside a block p itself is rounded. */
static u8 *EndouAlign(u8 *p, size_t alignment) {
    u8 *base = zmem_block_base(p);

    if (base == 0)
        return __builtin_align_up(p, alignment);
    return base + (((size_t)(p - base) + alignment - 1) & ~(alignment - 1));
}

/* The pad record of pad 1. */
extern XglPadRecord x1_PadData[2];
#define PAD1 (x1_PadData[0])

/* Held SELECT in the low half and pressed START in the high half of the pad's button word
 * (XglPadRecord.button_state) leave a test screen. The three spellings are the signed,
 * unsigned and 64-bit forms of the same value. */
#define ENDOU_EXIT_CHORD 0x08000100
#define ENDOU_EXIT_CHORD_U 0x08000100U
#define ENDOU_EXIT_CHORD_ULL 0x08000100ULL

/* Analog stick axes read as signed bytes: pushed past this is a deflection. */
#define ENDOU_STICK_DEADZONE 0x40

/* eLineMain states: draw the segments one after another or all at once. */
enum { ELINE_STATE_DRAW_SEQUENTIAL = 0x10, ELINE_STATE_DRAW_ALL = 0x20 };

/* ShopTest: shopdata.bin holds 20 shop records of 0xb8 halfwords, laid out as
 * nine columns of 20 slots plus four trailing values. */
#define ENDOU_SHOP_COUNT 20
#define ENDOU_SHOP_RECORD_WORDS 0xb8
#define ENDOU_SHOP_SLOT_COUNT 20
#define ENDOU_SHOP_TEST_MONEY_SMALL 100
#define ENDOU_SHOP_TEST_MONEY_LARGE 1000000

/* Party debug menu: the pages of PauseMenuPagePartyDebug, and the party id
 * ranges the pages walk (friends 1..7, twelve characters per toggle page,
 * AGWS ids from 0x11). */
enum {
    PARTY_DEBUG_PAGE_FRIEND,
    PARTY_DEBUG_PAGE_ATTACKER,
    PARTY_DEBUG_PAGE_OUT_FRIEND,
    PARTY_DEBUG_PAGE_LOCK_PARTY,
    PARTY_DEBUG_PAGE_TAKE_AGWS
};
#define PARTY_DEBUG_FRIEND_COUNT 7
#define PARTY_DEBUG_ROSTER_COUNT 12
#define PARTY_DEBUG_AGWS_FIRST_ID 0x11
#define PARTY_DEBUG_ID_MAX 0x1d
#define PARTY_DEBUG_ATTACK_SLOT_COUNT 3
#define PARTY_DEBUG_ATTACK_POSITION_COUNT 10
#define PARTY_DEBUG_ATTACK_POSITION_MAX (PARTY_DEBUG_ATTACK_POSITION_COUNT - 1)
#define PARTY_DEBUG_ATTACKER_ROW_LAST 5

/* Battle window test: 19 commands and a terminator. */
#define ENDOU_BATTLE_COMMAND_COUNT 20

/* Message test: four model-test strings cycled every 0x40 frames; five
 * message-test strings (the last is a terminator). */
#define ENDOU_MODEL_MESSAGE_COUNT 4
#define ENDOU_MODEL_MESSAGE_FRAMES 0x40
#define ENDOU_MESSAGE_TEST_COUNT 5

/* ModelTest floor grid: ENDOU_GRID_ROWS x ENDOU_GRID_COLUMNS projected points. */
#define ENDOU_GRID_ROWS 5
#define ENDOU_GRID_COLUMNS 6
#define ENDOU_GRID_POINT_COUNT (ENDOU_GRID_ROWS * ENDOU_GRID_COLUMNS)

/* eModelTest: the menu model pool at 0x01000000 and its memory block at 0x01100000 of the
 * console, offsets into the scratch block here. */
#define ENDOU_MENU_MODEL_POOL_OFFSET 0
#define ENDOU_MENU_MODEL_MEMORY_OFFSET 0x00100000
#define ENDOU_MENU_MODEL_MEMORY_SIZE 0x00500000
#define ENDOU_SCRATCH_SIZE (ENDOU_MENU_MODEL_MEMORY_OFFSET + ENDOU_MENU_MODEL_MEMORY_SIZE)

/* Work buffers of the file, JPEG and UML tests. */
#define ENDOU_FILE_LOAD_BUFFER_SIZE 0x100000
#define ENDOU_JPEG_BUFFER_SIZE 0x80000
#define ENDOU_UML_BUFFER_SIZE 0x20000
#define ENDOU_UML_CLEAR_SIZE 0x10000

/* Texture memory word addresses where the .xtx test images were uploaded: the texture
 * area (block 0x3800) and block 0x3C00 above it. A palette address of the tests is read
 * relative to these, in blocks of 64 words. */
#define ENDOU_TEX_VRAM_BASE 0xe0000U
#define ENDOU_FILE_VRAM_BASE 0xf0000U
#define ENDOU_VRAM_BLOCK_SHIFT 6

/* The parameter records of the battle windows. e_battle_win_open.c keeps their types to
 * itself (BattleWinOpenParams with BattleWinTask of its header, BattleWinOpenParam4,
 * BattleWinAnalysisParams, BattleWinOpen2Params), so these copies follow them member by
 * member. */
typedef struct EndouBattleWindowParams {
    int x;
    int y;
    int style;
    int window_dx;
    int window_dy;
    struct BattleWinCommand *commands;
    const char *title;
    int buttons;
    int selection;
} EndouBattleWindowParams;

typedef struct EndouBattleMessageParams {
    int x;
    int y;
    int style;
    const char *title;
    const char *text;
} EndouBattleMessageParams;

typedef struct EndouBattleRewardParams {
    int x;
    int y;
    int style;
    int width;
    const char *text;
    const char *title;
} EndouBattleRewardParams;

typedef struct ShopDataRecord {
    u16 values[0xb8];
} ShopDataRecord;

/* EMessageParam is 0x44 bytes; this window adds a reserved 0xc-byte tail, so each
 * window is 0x50 bytes. The windows arrays and msg_11 use this size. */
typedef struct EMessageTestWindow {
    EMessageParam message;
    u8 unmodeled_44[0xc];
} EMessageTestWindow;

/* The thumbnail record of the print module (PrintThumbnailInfo of end_print.c): position,
 * depth, color and the decoded picture. */
typedef struct JpegTestDisplay {
    u16 x;
    u16 y;
    u32 depth;
    signed char red;
    signed char green;
    signed char blue;
    signed char alpha;
    void *image_data;
} JpegTestDisplay;

typedef struct FileLoadState {
    int state;
    unsigned char *buffer;
    unsigned char unmodeled_08[0x40];
} FileLoadState;

typedef int s32;

typedef s32 M2C_UNK;

typedef struct StudioLight StudioLight;

typedef struct EndouTestLighting {
    DoublewordAlignedVector4 ambient;
    DoublewordAlignedVector4 parallel_intensity[3];
    Vector4 direction[3];
} EndouTestLighting;

typedef struct EndouModelLineVertex {
    int x;
    int y;
    int z;
    int terminator;
} EndouModelLineVertex;

typedef struct EndouModelLinePoint {
    EndouModelLineVertex vertex;
    unsigned char color[4];
    unsigned char unmodeled_14[12];
} EndouModelLinePoint;

typedef struct EndouOrientationStorage {
    AlignedVector4 rotation;
    AlignedVector4 scale;
} EndouOrientationStorage;

typedef struct EndouModelBackQuad {
    int vertices[4][4];
    float uv[4];
} EndouModelBackQuad;

typedef struct EndouPrintLinePoint {
    int x;
    int y;
    int z;
    u32 unmodeled_0c;
    u8 color[4];
    u8 unmodeled_14[12];
} EndouPrintLinePoint;

typedef struct EndouELinePoint {
    int x;
    int y;
    int work;
    signed char red;
    signed char green;
    signed char blue;
    signed char alpha;
} EndouELinePoint;

typedef struct EndouELineEntry {
    u8 state;
    u8 unmodeled_001[2];
    u8 duration;
    u8 progress[5];
    u8 unmodeled_009[3];
    EndouELinePoint points[5];
    u32 count;
    EndouELinePoint render[5];
} EndouELineEntry;

typedef struct EndouSpriteQuadVertex {
    int x;
    int y;
    int depth;
    unsigned char unmodeled_00c[4];
} EndouSpriteQuadVertex;

typedef struct EndouSpriteQuad {
    unsigned char flags;
    signed char coordinate_mode;
    unsigned short uv;
    unsigned char unmodeled_004[12];
    EndouSpriteQuadVertex vertices[4];
    unsigned char unmodeled_050[16];
} EndouSpriteQuad;

typedef struct EndouPrintPoint {
    short x;
    unsigned short y;
    int depth;
    unsigned char color[4];
} EndouPrintPoint;

typedef struct EndouQuadColor {
    signed char red;
    signed char green;
    signed char blue;
    signed char alpha;
} EndouQuadColor;

typedef struct EndouQuadPosition {
    short x;
    short y;
    int depth;
} EndouQuadPosition;

typedef struct EndouQuadDescriptor {
    EndouQuadPosition points[4];
    EndouQuadColor colors[4];
    unsigned int format;
} EndouQuadDescriptor;

typedef union EndouTagFontViews {
    ETagFontMainData control;
    ETagFontMainData draw;
} EndouTagFontViews;

enum FileLoadDrawState { FILE_DRAW_UNINITIALIZED = -1, FILE_DRAW_ENABLED = 1 };

struct FileLoadInfo {
    enum FileLoadDrawState status;
    unsigned char *buffer;
    char filename[64];
};

extern const char x1_attackerHeadingLabel[];
extern const char x1_attackerControlsLabel[];
static const char *text02_85[];
extern const char x1_partyDebugTitleLabel[];
extern const char x1_partyDebugToggleLabel[];
static const char *tag_16[];
static const char *msg_19[];
extern const char x1_battleWindowTestLabel[];
extern const char x1_condorPasaName[];
extern const char x1_battleWindowTitleText[];
extern const char x1_padRepeatFormat[];

extern const char x1_settlementScreenTestLabel[];
extern const char x1_textTestSquareLabel[];
extern const char x1_messageTestCrossLabel[];
extern const char x1_miscTestCircleLabel[];
extern const char x1_modelTestL1Label[];
extern const char x1_loadTestL2Label[];
extern const char x1_textureTestR1Label[];
extern const char x1_jpegTestR2Label[];
extern const char x1_battleWindowTestUpLabel[];
extern const char x1_saveTestDownLabel[];
extern const char x1_modelTestRightLabel[];
extern const char x1_shopTestLeftLabel[];
extern const char x1_GameEndouTestTitleText[];
extern const char x1_eMessageTestLabel[];
extern const char x1_reLoadTestFloorPath[];
extern const char x1_reLoadTestLabel[];
extern const char x1_kanjiTestText[];
extern const char x1_textTestLabel[];
extern const char x1_umnMailDispTestLabel[];
extern const char x1_jpegTestLabel[];
extern const char x1_takeAgwsHeadingLabel[];
extern const char x1_takeAgwsControlsLabel[];
extern const char x1_lockPartyHeadingLabel[];
extern const char x1_toggleControlsLabel[];
extern const char x1_outFriendHeadingLabel[];
extern const char x1_friendHeadingLabel[];
extern const char x1_friendControlsLabel[];
extern const char x1_menuCursorText[];
static const char *text00_75[];
static const char *text00_77[];
static const char *text00_79[];
static const char *text00_81[];
extern const char x1_shopDataPath[];
extern const char x1_shopTestLabel[];
extern const char x1_shopNumberChangeLabel[];
extern const char x1_shopRunQuitLabel[];
extern const char x1_shopNoFormat[];
extern char x1_shopHeadingIText[];
extern const char x1_shopHeadingCwText[];
extern const char x1_shopHeadingCaText[];
extern const char x1_shopHeadingCbText[];
extern const char x1_shopHeadingAwText[];
extern const char x1_shopHeadingAaText[];
extern const char x1_shopHeadingAbText[];
extern const char x1_shopHeadingAfText[];
extern const char x1_shopHeadingAeText[];
extern char x1_shopHeadingAText[];
extern const char x1_shopRowNumberFormat[];
extern const char x1_fileLoadTestMenuPath[];
extern const char x1_fileLoadTestLabel[];
CdCompletionCallback *x1_xglCdSetCallback(CdCompletionCallback *new_callback);
extern const EndouTestLighting x1_modelTestLighting;
extern const char x1_modelTestFpkName[152];
extern const char x1_modelTestMotionName[];
extern const DoublewordAlignedVector4 x1_modelTestQuadWordTable[4];
extern const char x1_modelTestLexExtension[8];
extern const char x1_modelTestXtxExtension[8];
extern const char x1_modelTestJntExtension[];
extern unsigned char x1_modelTestColumnAlphaTable[];
extern unsigned char x1_modelTestRowAlphaTable[];
extern const char x1_eNumberTestLabel[];
extern const char x1_umlTestFilePath[];
extern const char x1_umlTestLabel[];
extern const char x1_umlTestColorControl[];
extern const char x1_textureTestNewdMenuPath[];
extern const char x1_textureTestDataMenuPath[];
extern const char x1_textureTestLabel[];
extern const char x1_modelTestHiraganaKatakanaText[16];
extern const char x1_modelTestKatakanaHiraganaText[16];
extern const char x1_modelTestHiraganaText[16];
extern const char x1_modelTestKatakanaText[16];
extern const char x1_gradeOneTagText[8];
extern const char x1_temptationMessageText[16];
extern const char x1_slowMessageText[40];
extern const char x1_yesText[8];
extern const char x1_endouTestNoText[8];
extern const char x1_offText[8];
extern const char x1_onText[8];
extern const char x1_absentText[8];
extern const char x1_presentText[8];
extern const char x1_a1Text[8];
extern const char x1_p4Text[8];
extern const char x1_a2Text[8];
extern const char x1_p6Text[8];
extern const char x1_nullText[16];
extern const char x1_p1Text[8];
extern const char x1_p3Text[8];
extern const char x1_p5Text[8];
extern const char x1_p2Text[8];
extern const char x1_a3Text[8];
extern const char x1_number3Text[8];
extern const char x1_number2Text[8];
extern const char x1_number1Text[8];
extern const char x1_characterText[8];
extern const char x1_positionText[16];
extern const char x1_grandPrixText[16];
extern const char x1_arimaKinenText[16];
extern const char x1_twoYearOldFilliesChampionText[24];
extern const char x1_hanshinJuvenileFilliesText[16];
extern const char x1_olderHorsesRoyalRoadText[24];
extern const char x1_japanCupText[16];
extern const char x1_autumnMileChampionshipText[24];
extern const char x1_mileChampionshipText[16];
extern const char x1_filliesMaresChampionshipText[16];
extern const char x1_queenElizabethIiCupText[24];
extern const char x1_olderHorsesCursedTennoShoText[24];
extern const char x1_tennoShoAutumnText[16];
extern const char x1_coltsClassicsThirdLegText[24];
extern const char x1_filliesClassicsThirdLegText[24];
extern const char x1_autumnSprintChampionshipText[24];
extern const char x1_sprintersStakesText[24];
extern const char x1_springGrandPrixText[16];
extern const char x1_takarazukaKinenText[16];
extern const char x1_springMileChampionshipText[24];
extern const char x1_yasudaKinenText[16];
extern const char x1_coltsClassicsSecondLegText[32];
extern const char x1_japaneseDerbyText[16];
extern const char x1_filliesClassicsSecondLegText[32];
extern const char x1_oaksText[16];
extern const char x1_foreignBredMilersChampionshipText[32];
extern const char x1_nhkMileCupText[16];
extern const char x1_springLongDistanceChampionshipText[24];
extern const char x1_tennoShoSpringText[16];
extern const char x1_coltsClassicsFirstLegText[24];
extern const char x1_filliesClassicsFirstLegText[24];
extern const char x1_springSprintChampionshipText[24];
extern const char x1_takamatsunomiyaKinenText[16];
extern const char x1_dirtChampionshipText[16];
extern const char x1_februaryStakesText[16];
extern const char x1_horseNameListText[64];
extern const char x1_vowelKanaListText[24];
extern const char x1_winningRaceListText[144];
extern const char x1_deviceListText[144];
extern const char x1_shukaShoText[8];
extern const char x1_satsukiShoText[8];
extern const char x1_okaShoText[8];
extern const char x1_kikukaShoText[8];

extern void x1_xglCdLoadOverlay(int overlayId);
extern void x1_SeisanInit(void);
extern int x1_SeisanMain(void);
extern void x1_SeisanDisp(void);
extern void x1_xglRenderClearFrame(void);
extern void x1_MenuModelUnitOpen(MenuModelUnit *unit, int drawType);
extern void x1_MenuModelControl(MenuModelUnit *unit);
extern void x1_ACT_init(void);

extern void x1_MenuModelExtFuncSet(MenuModelUnit *unit, void (*extFunc1)(MenuModelUnit *, void *), void *extFunc2);

void x1_SeisanTest(void);
void x1_eMessageTest(void);
void x1_eNumberTest(void);
void x1_eModelTest(void);
void x1_TexturTest(void);
void x1_JpegTest(void);
void x1_BattleWindowTest(void);
void x1_ModelTest(void);
void x1_TextTest(void);
void x1_ShopTest(void);
extern int x1_WindowTexLoad(unsigned char *buffer, unsigned int request);

extern const char *x1_MenuCharNameGet(int characterId);
extern void x1_entryFirstInit(void);
void x1_GameResourceInit(int unused_area, int size);

void x1_xglRotTransPersN(void *destination, Matrix4 *matrix, const void *points, int count, int cameraId);

StudioCamera *x1_xglStudioGetActiveCamera(void);

void x1_xglLightDirection(void *light, unsigned int index, const Vector4 *direction);

void x1_xglLightIntensityAmbient(void *light, const void *intensity);

void x1_xglLightIntensityParallel(void *light, unsigned int index, const void *intensity);

void x1_eLineSet(EndouELineEntry *line);
void x1_eLineMain(EndouELineEntry *line);
void x1_endPrintDirectLine(EndouPrintLinePoint *line);
void x1_endSpriteSet(void *sprite, int mode);
void x1_eSpriteMain(ESpriteMainData *sprite);
void x1_eSpriteSet(ESprite *sprite, short spriteId);
void x1_xglStudioGetCamera(StudioCamera **camera_out, int camera_index);
extern void x1_eBattleWinOpen(EndouBattleWindowParams *params);
extern void x1_eBattleWinMain(EndouBattleWindowParams *params);
extern void x1_eBattleWinOpen2(EndouBattleRewardParams *params);
extern int x1_eBattleWinMain2(void);
extern int x1_eBattleWinMain3(void);
extern void x1_eBattleWinOpen4(EndouBattleMessageParams *params);
extern int x1_eBattleWinMain4(void);
extern void x1_xglRenderClearDepth(void);

/* EUC-JP bytes for the model-test diagnostic with its leading control byte. */
/* JP: モデルテスト
 * EN: Model test */
const char x1_eModelTestLabel[16] = "\x0B\xA5\xE2\xA5\xC7\xA5\xEB\xA5\xC6\xA5\xB9\xA5\xC8";

static const char not_found_format[16] = "%s/NotFound";

static const char read_error_format[24] = "%s/ReadError";

static int Select_82;

static int TopMode_86;

static const char *text00_83[PARTY_DEBUG_ATTACK_POSITION_COUNT];

static const char *text01_84[PARTY_DEBUG_ATTACK_SLOT_COUNT];

static BattleWinCommand data_15[ENDOU_BATTLE_COMMAND_COUNT];

static char text_17[171];

static char tag_20[17];

static int count_18;

u8 *x1_test_data = 0;

static const char *msg_45[ENDOU_MESSAGE_TEST_COUNT];

static char text00_46[176];

static int Select_74;

static int Select_76;

static int Select_78;

static int Select_80;

static FileLoadState files;

static int x_71;

static float ang_0[4];

static const char *msg00_14[ENDOU_MODEL_MESSAGE_COUNT];

static s32 no_13;

static f32 pipo_2;

static float pos_1[4];

static s32 time_10;

static u8 time_37;

static EndouPrintPoint d_42[7];

static EndouPrintPoint d_43;

static EndouPrintPoint line_34[6];

static char moji2_27[27];

static char moji_26[27];

static int x_53;

static float ang_0[4] = {0.0f, 0.0f, 0.0f, 0.0f};

static float pos_1[4] = {0.0f, 0.0f, 4.0f, 1.0f};

static const char *msg00_14[ENDOU_MODEL_MESSAGE_COUNT] = {x1_modelTestKatakanaText, x1_modelTestHiraganaKatakanaText,
                                                          x1_modelTestKatakanaHiraganaText, x1_modelTestHiraganaText};

static const char *tag_16[] = {x1_gradeOneTagText};

static const char *msg_19[] = {x1_slowMessageText, x1_temptationMessageText};

static char tag_20[17] = "BattleWindowTest";

static char moji_26[27] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";

static char moji2_27[27] = "abcdefghijklmnopqrstuvwxyz";

static EndouPrintPoint line_34[6] = {{.x = 64, .y = 256, .depth = 33554416, .color = {96, 96, 128, 0}},
                                     {.x = 128, .y = 256, .depth = 33554416, .color = {96, 96, 128, 96}},
                                     {.x = 256, .y = 256, .depth = 33554416, .color = {96, 96, 128, 128}},
                                     {.x = 384, .y = 256, .depth = 33554416, .color = {96, 96, 128, 96}},
                                     {.x = 448, .y = 256, .depth = 33554416, .color = {96, 96, 128, 0}},
                                     {.x = 0, .y = 0, .depth = 0, .color = {0, 0, 0, 0}}};

static EndouPrintPoint d_42[7] = {{.x = 100, .y = 300, .depth = 16777200, .color = {64, 64, 128, 0}},
                                  {.x = 100, .y = 316, .depth = 16777200, .color = {64, 64, 128, 0}},
                                  {.x = 200, .y = 300, .depth = 16777200, .color = {64, 64, 128, 112}},
                                  {.x = 200, .y = 316, .depth = 16777200, .color = {64, 64, 128, 128}},
                                  {.x = 400, .y = 300, .depth = 16777200, .color = {64, 64, 128, 0}},
                                  {.x = 400, .y = 316, .depth = 16777200, .color = {64, 64, 128, 0}},
                                  {.x = 0, .y = 0, .depth = 0, .color = {0, 0, 0, 0}}};

static EndouPrintPoint d_43 = {.x = 256, .y = 256, .depth = 268435455, .color = {255, 255, 255, 128}};

static const char *text00_75[] = {x1_endouTestNoText, x1_yesText};

static const char *text00_77[] = {x1_offText, x1_onText};

static const char *text00_79[] = {x1_offText, x1_onText};

static const char *text00_81[] = {x1_absentText, x1_presentText};

static const char *text00_83[PARTY_DEBUG_ATTACK_POSITION_COUNT] = {x1_nullText, x1_p1Text, x1_p2Text, x1_p3Text, x1_p4Text,
                                                                   x1_p5Text,   x1_p6Text, x1_a1Text, x1_a2Text, x1_a3Text};

static const char *text01_84[PARTY_DEBUG_ATTACK_SLOT_COUNT] = {x1_number1Text, x1_number2Text, x1_number3Text};

static const char *text02_85[] = {x1_characterText, x1_positionText};

const char x1_shopRowNumberFormat[8] = "%3d";

const char x1_modelTestJntExtension[8] = ".jnt";

static f32 pipo_2 = 0.0f;

static s32 time_10 = 0;

static s32 no_13 = 0;

const char x1_gradeOneTagText[8] = "G One";

const char x1_battleWindowTitleText[8] = "Test";

static int count_18 = 0;

const char x1_padRepeatFormat[3] = "%d";

static u8 time_37 = 0;

static int x_53 = 56832;

static int x_71 = 52992;

static int Select_74 = 0;

/* JP: あり
 * EN: Yes */
const char x1_yesText[8] = "\244\242\244\352";

/* JP: なし
 * EN: No */
const char x1_endouTestNoText[8] = "\244\312\244\267";

/* JP: ＞
 * EN: > */
const char x1_menuCursorText[4] = "\241\344";

static int Select_76 = 0;

/* JP: オン
 * EN: On */
const char x1_onText[8] = "\245\252\245\363";

/* JP: オフ
 * EN: Off */
const char x1_offText[8] = "\245\252\245\325";

static int Select_78 = 0;

static int Select_80 = 0;

/* JP: いる
 * EN: Present */
const char x1_presentText[8] = "\244\244\244\353";

/* JP: いない
 * EN: Absent */
const char x1_absentText[8] = "\244\244\244\312\244\244";

static int Select_82 = 0;

/* JP: Ａ３
 * EN: A3 */
const char x1_a3Text[8] = "\243\301\243\263";

/* JP: Ａ２
 * EN: A2 */
const char x1_a2Text[8] = "\243\301\243\262";

/* JP: Ａ１
 * EN: A1 */
const char x1_a1Text[8] = "\243\301\243\261";

/* JP: Ｐ６
 * EN: P6 */
const char x1_p6Text[8] = "\243\320\243\266";

/* JP: Ｐ５
 * EN: P5 */
const char x1_p5Text[8] = "\243\320\243\265";

/* JP: Ｐ４
 * EN: P4 */
const char x1_p4Text[8] = "\243\320\243\264";

/* JP: Ｐ３
 * EN: P3 */
const char x1_p3Text[8] = "\243\320\243\263";

/* JP: Ｐ２
 * EN: P2 */
const char x1_p2Text[8] = "\243\320\243\262";

/* JP: Ｐ１
 * EN: P1 */
const char x1_p1Text[8] = "\243\320\243\261";

/* JP: ３．
 * EN: 3. */
const char x1_number3Text[8] = "\243\263\241\245";

/* JP: ２．
 * EN: 2. */
const char x1_number2Text[8] = "\243\262\241\245";

/* JP: １．
 * EN: 1. */
const char x1_number1Text[8] = "\243\261\241\245";

/* JP: キャラ
 * EN: Character */
const char x1_characterText[8] = "\245\255\245\343\245\351";

static int TopMode_86 = 0;

static const char *msg_45[ENDOU_MESSAGE_TEST_COUNT] = {x1_deviceListText, x1_winningRaceListText, x1_vowelKanaListText,
                                                       x1_horseNameListText, 0};

const char x1_modelTestLexExtension[8] = ".lex";

const char x1_modelTestXtxExtension[8] = ".xtx";

/* JP: 秋華賞
 * EN: Shuka Sho */
const char x1_shukaShoText[8] = "\275\251\262\332\276\336";

/* JP: 皐月賞
 * EN: Satsuki Sho */
const char x1_satsukiShoText[8] = "\273\251\267\356\276\336";

/* JP: 桜花賞
 * EN: Oka Sho */
const char x1_okaShoText[8] = "\272\371\262\326\276\336";

static FileLoadState files = {
    .state = -1, .buffer = 0, .unmodeled_08 = {100, 97,  116, 97, 92, 101, 110, 100, 111, 117, 92, 109, 101,
                                               110, 117, 48,  48, 46, 120, 116, 120, 0,   0,   0,  0,   0,
                                               0,   0,   0,   0,  0,  0,   0,   0,   0,   0,   0,  0,   0,
                                               0,   0,   0,   0,  0,  0,   0,   0,   0,   0,   0,  0,   0,
                                               0,   0,   0,   0,  0,  0,   0,   0,   0,   0,   0,  0}};

static BattleWinCommand data_15[ENDOU_BATTLE_COMMAND_COUNT] = {
    {x1_februaryStakesText, x1_dirtChampionshipText, 1, 2},
    {x1_takamatsunomiyaKinenText, x1_springSprintChampionshipText, 1, 3},
    {x1_okaShoText, x1_filliesClassicsFirstLegText, 1, 4},
    {x1_satsukiShoText, x1_coltsClassicsFirstLegText, 1, 4},
    {x1_tennoShoSpringText, x1_springLongDistanceChampionshipText, 1, 4},
    {x1_nhkMileCupText, x1_foreignBredMilersChampionshipText, 1, 5},
    {x1_oaksText, x1_filliesClassicsSecondLegText, 0, 5},
    {x1_japaneseDerbyText, x1_coltsClassicsSecondLegText, 0, 5},
    {x1_yasudaKinenText, x1_springMileChampionshipText, 0, 5},
    {x1_takarazukaKinenText, x1_springGrandPrixText, 0, 6},
    {x1_sprintersStakesText, x1_autumnSprintChampionshipText, 0, 10},
    {x1_shukaShoText, x1_filliesClassicsThirdLegText, 0, 10},
    {x1_kikukaShoText, x1_coltsClassicsThirdLegText, 0, 10},
    {x1_tennoShoAutumnText, x1_olderHorsesCursedTennoShoText, 0, 10},
    {x1_queenElizabethIiCupText, x1_filliesMaresChampionshipText, 0, 11},
    {x1_mileChampionshipText, x1_autumnMileChampionshipText, 0, 11},
    {x1_japanCupText, x1_olderHorsesRoyalRoadText, 0, 11},
    {x1_hanshinJuvenileFilliesText, x1_twoYearOldFilliesChampionText, 0, 11},
    {x1_arimaKinenText, x1_grandPrixText, 0, 11},
    {0, 0, 0, 0}};

/* JP: あ あああ / い　い  ボタン  いいい  いいいいい /  赤赤赤赤赤赤赤赤赤赤赤 青青青青青青青青青青青 う / えええ ┐┐
 * おおおおおおおおおおおおおおおおお おおお！！ EN: A aaa / I  I  button  iii (test text) Iiiii / Red red red... Blue
 * blue blue... U / Eee (test text) Ooooo... Ooooh!! */
static char text_17[171] = "\244\242\037\244\242\244\242\244\242\012\244\244\241\241\244\244\241\241\036\001\245\334"
                           "\245\277\245\363\241\241\241\241\244\244\244\244\244\244\241\241\241\241"
                           "\241\241\244\244\244\244\244\244\244\244\244\244\012\014\200\000\000\300\326\300\326\300"
                           "\326\300\326\300\326\300\326\300\326\300\326\300\326\300\326\300\326\014"
                           "\000\000\200\300\304\300\304\300\304\300\304\300\304\300\304\300\304\300\304\300\304\300"
                           "\304\300\304\037\014\200\200\200\244\246\012\244\250\244\250\244\250\244"
                           "\250\244\250\244\250\037\244\252\244\252\244\252\244\252\244\252\244\252\244\252\244\252"
                           "\244\252\244\252\244\252\244\252\244\252\244\252\244\252\244\252\244\252"
                           "\244\252\244\252\244\252\241\252\241\252";

/* JP: Ｐｌ :ａｙ / Ｓｔａｔｉｏｎ２ : ;エ < ル =コ >ン ?ド ル  / パ サ ー スペ シャルウィーク グラスワンダー !
 * "セイウンスカイ キングヘイローーーー ーーーーーー あ EN: PlayStation 2 / (control codes) El Condor / Pasa / Spe(cial)
 * Shall Week / Grass Wonder Seiun Sky / King Halo ------ A */
static char text00_46[176] = "\031\001\243\320\243\354\036:"
                             "\243\341\243\371\012\243\323\243\364\243\341\243\364\243\351\243\357\243\356\243\262\037"
                             "\031\000\036:\036;\245\250\036<"
                             "\245\353\036=\245\263\036>"
                             "\245\363\036\077\245\311\036\011\245\353\036\012\245\321\036\013\245\265\036\014\241\274"
                             "\037\036\001\245\271\245\332\036\033\036"
                             "\034\036\035\036\036\245\267\245\343\245\353\245\246\245\243\241\274\245\257\037\036\002"
                             "\245\260\245\351\245\271\245\357\245\363\245\300\241\274\037\036\037\036"
                             " \036!"
                             "\036\042\245\273\245\244\245\246\245\363\245\271\245\253\245\244\037\245\255\245\363\245"
                             "\260\245\330\245\244\245\355\241\274\241\274\241\274\241\274"
                             "\241\274\241\274\241\274\241\274\241\274\241\274\037\244\242";

/* Text: {reset}I */
char x1_shopHeadingIText[8] = "\013I ";

/* Text: {reset}CW */
const char x1_shopHeadingCwText[8] = "\013CW\000\000\000\000";

/* Text: {reset}CA */
const char x1_shopHeadingCaText[8] = "\013CA\000\000\000\000";

/* Text: {reset}CB */
const char x1_shopHeadingCbText[8] = "\013CB\000\000\000\000";

/* Text: {reset}AW */
const char x1_shopHeadingAwText[8] = "\013AW\000\000\000\000";

/* Text: {reset}AA */
const char x1_shopHeadingAaText[8] = "\013AA\000\000\000\000";

/* Text: {reset}AB */
const char x1_shopHeadingAbText[8] = "\013AB\000\000\000\000";

/* Text: {reset}AF */
const char x1_shopHeadingAfText[8] = "\013AF\000\000\000\000";

/* Text: {reset}AE */
const char x1_shopHeadingAeText[8] = "\013AE\000\000\000\000";

/* Text: {reset}A */
char x1_shopHeadingAText[8] = "\013A ";

static char fname_67[64];

static float size_68;

static EMessageTestWindow msg_11;

static EndouModelLinePoint line00_3[7];

static EndouModelLinePoint line01_4[7];

static EndouModelLinePoint line02_5[7];

static EndouModelLinePoint line03_6[7];

static EndouModelLinePoint line10_7[7];

static EndouModelLinePoint line11_8[7];

static EndouModelLinePoint line12_9[7];

static EndouModelBackQuad bsp_12;

static ECursolMainData cur_25;

static EndouSpriteQuad d_28;

static ENumberSpriteDescriptor d_33;

static ENumberSpriteDescriptor d_35[2];

static ENumberSpriteDescriptor d_36;

static ENumberSpriteDescriptor d_38;

static ENumberRenderDescriptor d_39;

static ENumberRenderDescriptor d_40;

static ENumberSpriteDescriptor d_41;

static EndouQuadDescriptor d_44;

static EndouELineEntry line_23[4];

static ENumberMainData num_29[1];

static ENumberMainData num_30[1];

static ENumberMainData num_31[1];

static ENumberMainData num_32[1];

static ERibbonMainData rbn_21[4];

static ESprite spr_22[4];

static EndouTagFontViews tgf_24[2];

static unsigned char *buffer_72;

static char mm_73[352];

static inline void endouShopHeading(int y, const char *format, int shop_number) {
    x1_xglFontDebugPrintf(0, y, format, shop_number);
}

static inline void endModelCameraPosition(StudioCamera *camera, float x, float y, float z) {
    camera->position.vector.x = x;
    camera->position.vector.y = y;
    camera->position.vector.z = z;
}

/*
 * Applies a test lighting profile to a studio light: the ambient intensity,
 * then the three parallel lights.
 */
static __inline__ void EndouApplyModelLighting(StudioLight **light_slot, EndouTestLighting profile) {
    x1_xglStudioGetLight(light_slot);
    x1_xglLightIntensityAmbient(*light_slot, &profile.ambient);
    x1_xglLightIntensityParallel(*light_slot, 0, &profile.parallel_intensity[0]);
    x1_xglLightDirection(*light_slot, 0, &profile.direction[0]);
    x1_xglLightIntensityParallel(*light_slot, 1, &profile.parallel_intensity[1]);
    x1_xglLightDirection(*light_slot, 1, &profile.direction[1]);
    x1_xglLightIntensityParallel(*light_slot, 2, &profile.parallel_intensity[2]);
    x1_xglLightDirection(*light_slot, 2, &profile.direction[2]);
}

/*
 * Test menu loop: shows the test list and runs the test whose pad button is
 * pressed, until the exit chord is held.
 */
void x1_EndouTest(void) {
    /* Set the clear color used by each frame: dark green, alpha 0. */
    x1_ClearEnv.value.color_r = 0;
    x1_ClearEnv.value.color_g = 0x40;
    x1_ClearEnv.value.color_b = 0;
    x1_ClearEnv.value.color_a = 0;

    PAD1.pressed = 0;
    x1_endPrintInit();

    for (;;) {
        x1_xglRenderClearFrame();
        if ((PAD1.button_state & ENDOU_EXIT_CHORD_ULL) == ENDOU_EXIT_CHORD_ULL) {
            break;
        }

        x1_xglFontDebugPrintf(0, 0, x1_GameEndouTestTitleText);
        x1_xglFontDebugPrintf(0, 0x10, x1_settlementScreenTestLabel);
        if ((PAD1.pressed & PAD_TRIANGLE) != 0) {
            x1_SeisanTest();
        }

        x1_xglFontDebugPrintf(0, 0x20, x1_textTestSquareLabel);
        if ((PAD1.buttons & PAD_SQUARE) != 0) {
            x1_TextTest();
        }

        x1_xglFontDebugPrintf(0, 0x30, x1_messageTestCrossLabel);
        if ((PAD1.pressed & PAD_CROSS) != 0) {
            x1_eMessageTest();
        }

        x1_xglFontDebugPrintf(0, 0x40, x1_miscTestCircleLabel);
        if ((PAD1.pressed & PAD_CIRCLE) != 0) {
            x1_eNumberTest();
        }

        x1_xglFontDebugPrintf(0, 0x50, x1_modelTestL1Label);
        if ((PAD1.pressed & PAD_L1) != 0) {
            x1_eModelTest();
        }

        x1_xglFontDebugPrintf(0, 0x60, x1_loadTestL2Label);
        if ((PAD1.pressed & PAD_L2) != 0) {
            x1_MenuFileMain(1);
        }

        x1_xglFontDebugPrintf(0, 0x70, x1_textureTestR1Label);
        if ((PAD1.pressed & PAD_R1) != 0) {
            x1_TexturTest();
        }

        x1_xglFontDebugPrintf(0, 0x80, x1_jpegTestR2Label);
        if ((PAD1.pressed & PAD_R2) != 0) {
            x1_JpegTest();
        }

        x1_xglFontDebugPrintf(0, 0x90, x1_battleWindowTestUpLabel);
        if ((PAD1.pressed & PAD_UP) != 0) {
            x1_BattleWindowTest();
        }

        x1_xglFontDebugPrintf(0, 0xa0, x1_saveTestDownLabel);
        if ((PAD1.pressed & PAD_DOWN) != 0) {
            x1_MenuFileMain(0);
        }

        x1_xglFontDebugPrintf(0, 0xb0, x1_modelTestRightLabel);
        if ((PAD1.pressed & PAD_RIGHT) != 0) {
            x1_ModelTest();
        }

        x1_xglFontDebugPrintf(0, 0xc0, x1_shopTestLeftLabel);
        if ((PAD1.pressed & PAD_LEFT) != 0) {
            x1_ShopTest();
        }

        x1_xglSleep();
    }
}

/*
 * Loads the event text overlay and shows its messages in a message window,
 * advancing pages with R1, until the exit chord is held.
 */
void x1_TextTest(void) {
    EMessageParam message;
    UmnEventTextRecord *record;

    x1_xglCdLoadOverlay(2);
    x1_xglRenderClearFrame();
    x1_WorkEnd = x1_UmnEventTextInit(x1_WorkEnd);
    /* UmnEventTextMake reads the event text to UmnEventTextMakeWork, which only the U.M.N.
     * terminal sets. Before the terminal ran it is 0, and the original read the file to the
     * bottom of the console's memory. The port gives the read the work area after the record
     * buffer instead (at most 7,044 bytes, event00.txt to event18.txt). */
    if (x1_UmnEventTextMakeWork == 0)
        x1_UmnEventTextMakeWork = x1_WorkEnd;
    x1_UmnEventTextMake(1);
    x1_endPrintInit();

    record = x1_UmnEventTextNextGet(0);
    if (record == 0) {
        return;
    }

    x1_eMessageSet(&message, record->text);
    message.x = 0x40;
    message.y = 0x40;
    message.draw_parameter = 0x00fffff0;
    message.page_available = 2;
    x1_eMessageModeChange(&message, E_MODE_OPEN_START);

    while (x1_xglFontDebugPrintf(0, 0x10, x1_textTestLabel),
           (PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U) {
        x1_eMessageMain(&message);
        if ((PAD1.pressed & PAD_R1) != 0 && x1_eMessageNextPage(&message, 0) == 0) {
            record = x1_UmnEventTextNextGet(1);
            if (record == 0) {
                return;
            }
            x1_eMessageTextChange(&message, record->text);
            x1_eMessageModeChange(&message, E_MODE_OPEN_START);
        }

        x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
        x1_xglSleep();
    }
}

/*
 * Shop debug test: shows the shop records for the selected shop and runs
 * MenuShopMain on it. Exits on Cross or the exit chord.
 */
void x1_ShopTest(void) {
    unsigned int ab_column_offset;
    typedef struct ShopFile {
        u16 records[ENDOU_SHOP_COUNT][ENDOU_SHOP_RECORD_WORDS];
    } ShopFile;
    int row_index;
    int menu_open;
    unsigned int menu_selection = 1;
    ShopFile *shop_file;
    unsigned short pressed;

    x1_xglCdLoadOverlay(1);
    X1_OVERLAY_CALL(1, x1_entryFirstInit)();
    x1_ACT_init();

    shop_file = (ShopFile *)EndouAlign(x1_WorkEnd, 128);
    x1_WorkEnd = (u8 *)shop_file + x1_xglCdReadFile(x1_shopDataPath, shop_file, 0, 1);
    x1_PartyFriendOn(3);
    x1_PartyFriendOn(2);
    menu_open = 0;
    x1_PartyFriendOn(7);
    x1_PartyTakeAgwsOn(PARTY_DEBUG_AGWS_FIRST_ID);
    x1_PartyTakeAgwsOn(0x18);
    if ((PAD1.buttons & PAD_SELECT) != 0)
        x1_dataMoneyBoxInc(ENDOU_SHOP_TEST_MONEY_SMALL);
    else
        x1_dataMoneyBoxInc(ENDOU_SHOP_TEST_MONEY_LARGE);
    x1_xglRenderClearFrame();

    for (;;) {
        x1_xglFontDebugPrintf(0, 0x10, x1_shopTestLabel);
        if ((PAD1.button_state & ENDOU_EXIT_CHORD_U) == ENDOU_EXIT_CHORD_U)
            break;
        pressed = PAD1.pressed;
        if ((pressed & PAD_CROSS) != 0)
            break;

        /*
         * Mode 0 browses the shop records; mode 1 runs the shop menu for the
         * selected shop.
         */
        switch (menu_open) {
        case 0: {
            u16 repeated;
            u16(*selected_page)[ENDOU_SHOP_RECORD_WORDS];
            const u16 *entry_values;
            const u16 *neighbor_values;
            const u16 *extra_values;

            repeated = PAD1.repeated;
            if ((repeated & PAD_UP) != 0)
                menu_selection = menu_selection == 1 ? ENDOU_SHOP_COUNT : menu_selection - 1;
            if ((repeated & PAD_DOWN) != 0)
                menu_selection = menu_selection == ENDOU_SHOP_COUNT ? 1 : menu_selection + 1;
            if ((pressed & PAD_CIRCLE) != 0)
                menu_open = 1;
            x1_xglFontDebugPrintf(0, 0x20, x1_shopNumberChangeLabel);
            x1_xglFontDebugPrintf(0x80, 0x20, x1_shopRunQuitLabel);
            endouShopHeading(0x30, x1_shopNoFormat, menu_selection);

            {
                u16(*const page)[ENDOU_SHOP_RECORD_WORDS] = &shop_file->records[menu_selection];

                endouShopHeading(0x40, x1_shopHeadingIText, menu_selection);
                endouShopHeading(0x50, x1_shopHeadingCwText, menu_selection);
                selected_page = page - 1;
                endouShopHeading(0x60, x1_shopHeadingCaText, menu_selection);
                endouShopHeading(0x70, x1_shopHeadingCbText, menu_selection);
                endouShopHeading(0x80, x1_shopHeadingAwText, menu_selection);
                endouShopHeading(0x90, x1_shopHeadingAaText, menu_selection);
                endouShopHeading(0xa0, x1_shopHeadingAbText, menu_selection);
                endouShopHeading(0xb0, x1_shopHeadingAfText, menu_selection);
                endouShopHeading(0xc0, x1_shopHeadingAeText, menu_selection);
                endouShopHeading(0xd0, x1_shopHeadingAText, menu_selection);

                row_index = 0;
                extra_values = page[-1] + 4;
                entry_values = selected_page[0];
                neighbor_values = selected_page[0] + 0x8c;

                do {
                    x1_xglFontDebugPrintf((row_index % 10) * 0x18 + 0x10, (row_index / 10) * 8 + 0x40, x1_shopRowNumberFormat,
                                       *entry_values);
                    x1_xglFontDebugPrintf((row_index % 10) * 0x18 + 0x10, (row_index / 10) * 8 + 0x50, x1_shopRowNumberFormat,
                                       neighbor_values[-0x78]);
                    x1_xglFontDebugPrintf((row_index % 10) * 0x18 + 0x10, (row_index / 10) * 8 + 0x60, x1_shopRowNumberFormat,
                                       entry_values[0x28]);
                    x1_xglFontDebugPrintf((row_index % 10) * 0x18 + 0x10, (row_index / 10) * 8 + 0x70, x1_shopRowNumberFormat,
                                       neighbor_values[-0x50]);
                    x1_xglFontDebugPrintf((row_index % 10) * 0x18 + 0x10, (row_index / 10) * 8 + 0x80, x1_shopRowNumberFormat,
                                       entry_values[0x50]);
                    x1_xglFontDebugPrintf((row_index % 10) * 0x18 + 0x10, (row_index / 10) * 8 + 0x90, x1_shopRowNumberFormat,
                                       neighbor_values[-0x28]);
                    ab_column_offset = 6 * ENDOU_SHOP_SLOT_COUNT;
                    x1_xglFontDebugPrintf((row_index % 10) * 0x18 + 0x10, (row_index / 10) * 8 + 0xa0, x1_shopRowNumberFormat,
                                       entry_values[ab_column_offset]);
                    x1_xglFontDebugPrintf((row_index % 10) * 0x18 + 0x10, (row_index / 10) * 8 + 0xb0, x1_shopRowNumberFormat,
                                       *neighbor_values++);
                    x1_xglFontDebugPrintf((row_index % 10) * 0x18 + 0x10, (row_index / 10) * 8 + 0xc0, x1_shopRowNumberFormat,
                                       (entry_values++)[0xa0]);
                } while (++row_index < ENDOU_SHOP_SLOT_COUNT);
                for (row_index = 0; row_index < 4; row_index++) {
                    int x = (row_index % 10) * 0x18 + 0x10;
                    int y = (row_index / 10) * 8;

                    x1_xglFontDebugPrintf(x, y + 0xd0, x1_shopRowNumberFormat, extra_values[0xb0 + row_index]);
                }
            }
            break;
        }
        case 1:
            menu_open = 0;
            x1_MenuShopMain(menu_selection);
            x1_xglRenderClearFrame();
            break;
        }
        x1_xglSleep();
    }
}

void x1_SeisanTest(void) {
    const int exit_chord = ENDOU_EXIT_CHORD;

    x1_xglCdLoadOverlay(1);
    x1_SeisanInit();
    x1_xglRenderClearFrame();

    while ((PAD1.button_state & exit_chord) != exit_chord) {
        x1_SeisanMain();
        x1_SeisanDisp();
        x1_xglSleep();
    }
}

/*
 * Model test: loads the model with its motion and accessory actor, then runs
 * the pad-driven viewer until the exit chord is held.
 */
void x1_ModelTest(void) {
    StudioLight *light;
    u8 **work_end = &x1_WorkEnd;
    s32 *message_time = &time_10;
    int motion;

    motion = 1;
    x1_xglStudioChange(0);
    EndouApplyModelLighting(&light, x1_modelTestLighting);
    {
        int point_index;
        StudioCamera *temp_17_4;
        StudioCamera *temp_2;
        StudioCamera *temp_2_2;
        f32 temp_f0_21;
        f32 temp_f0_22;
        f32 temp_f0_23;
        f32 temp_f0_24;
        f32 temp_f0_25;
        f32 temp_f0_26;
        f32 temp_f0_27;
        f32 temp_f1;
        f32 temp_f20;
        f32 temp_f2;
        s32 temp_2_11;
        s32 temp_2_14;
        s32 temp_2_16;
        s32 temp_2_18;
        s32 temp_2_20;
        s32 temp_2_22;
        s32 temp_2_24;
        s32 temp_2_26;
        s32 temp_2_5;
        s32 temp_2_7;
        s32 temp_2_9;
        u16 temp_16;
        u16 temp_4;
        u16 var_3_2;
        u8 *temp_3;
        u8 *temp_3_10;
        u8 *temp_3_11;
        u8 *temp_3_2;
        u8 *temp_3_3;
        u8 *temp_3_4;
        u8 *temp_3_5;
        u8 *temp_3_6;
        u8 *temp_3_7;
        u8 *temp_3_8;
        u8 *temp_3_9;
        Actor *temp_23_9;
        Actor *temp_2_12;
        Actor *temp_2_3;
        u8 *resource_buffer;
        u8 *accessory_resource_buffer;

        /* Set up the two studio cameras. */
        temp_2 = x1_xglStudioGetCamera2(0);
        temp_2->rotation.vector.x = 0.0f;
        temp_2->rotation.vector.y = 0.0f;
        temp_2->rotation.vector.z = 0.0f;
        endModelCameraPosition(temp_2, 0.0f, 1.0f, 4.0f);
        temp_2->active = 1;
        temp_2->state = 1;
        temp_2_2 = x1_xglStudioGetCamera2(1);
        temp_2_2->state = 1;
        endModelCameraPosition(temp_2_2, -1.0f, 1.0f, 4.0f);
        temp_2_2->rotation.vector.y = 0.0f;
        temp_2_2->rotation.vector.z = 0.0f;
        temp_2_2->active = 0;
        temp_2_2->rotation.vector.x = 0.0f;
        x1_GameResourceInit(GAME_RESOURCE_BASE_ADDRESS, GAME_RESOURCE_BUFFER_SIZE);
        x1_ACT_init();
        /* Create the main actor and load its model files. */
        temp_2_3 = x1_ACT_create(-1, 0x2101);
        x1_ACT_initMotion(temp_2_3);
        {
            char sp70[128] = "\0";
            char spF0[128] = "\0";
            EndouTestLighting unused_lighting;

            x1_RES_GetMdlFileName(sp70, temp_2_3->inUseId);
            resource_buffer = EndouAlign(*work_end, 128);
            strcpy(spF0, sp70);
            strcat(spF0, x1_modelTestLexExtension);
            temp_2_5 = x1_xglCdReadFile(spF0, resource_buffer, 0, 0);
            /* The scene renderer draws the model and its texture set through their twins. */
            x1_nml_twin_register_file(spF0, resource_buffer);
            temp_3 = (*work_end) + temp_2_5;
            temp_2_3->modelResource = resource_buffer;
            (*work_end) = temp_3;
            resource_buffer = EndouAlign(temp_3, 128);
            strcpy(spF0, sp70);
            strcat(spF0, x1_modelTestXtxExtension);
            temp_2_7 = x1_xglCdReadFile(spF0, resource_buffer, 0, 0);
            /* The scene renderer draws the model and its texture set through their twins. */
            x1_nml_twin_register_file(spF0, resource_buffer);
            temp_3_2 = (*work_end) + temp_2_7;
            temp_2_3->matrixResource = resource_buffer;
            (*work_end) = temp_3_2;
            resource_buffer = EndouAlign(temp_3_2, 128);
            strcpy(spF0, sp70);
            strcat(spF0, x1_modelTestJntExtension);
            temp_2_9 = x1_xglCdReadFile(spF0, resource_buffer, 0, 0);
        }
        temp_3_3 = ((*work_end) + temp_2_9);
        temp_2_3->move = resource_buffer;
        resource_buffer = EndouAlign(temp_3_3, 128);
        (*work_end) = temp_3_3;
        temp_2_11 = x1_xglCdReadFile(x1_modelTestFpkName, resource_buffer, 0, 0);
        temp_3_4 = (*work_end) + temp_2_11;
        temp_2_3->animPackTables[0] = resource_buffer;
        (*work_end) = temp_3_4;
        x1_ACT_allocMatrix(temp_2_3, -1);
        x1_ACT_setModelWrapper(temp_2_3, 0);
        x1_ACT_setMotion(temp_2_3, 1);
        /* Create the second actor and load its model files. */
        temp_2_12 = x1_ACT_create(-1, 1);
        x1_ACT_initMotion(temp_2_12);
        {
            char sp1E0[128] = "\0";
            char sp260[128] = "\0";

            x1_RES_GetMdlFileName(sp1E0, temp_2_12->inUseId);
            resource_buffer = EndouAlign(*work_end, 128);
            strcpy(sp260, sp1E0);
            strcat(sp260, x1_modelTestLexExtension);
            temp_2_14 = x1_xglCdReadFile(sp260, resource_buffer, 0, 0);
            /* The scene renderer draws the model and its texture set through their twins. */
            x1_nml_twin_register_file(sp260, resource_buffer);
            temp_3_5 = (*work_end) + temp_2_14;
            temp_2_12->modelResource = resource_buffer;
            (*work_end) = temp_3_5;
            resource_buffer = EndouAlign(temp_3_5, 128);
            strcpy(sp260, sp1E0);
            strcat(sp260, x1_modelTestXtxExtension);
            temp_2_16 = x1_xglCdReadFile(sp260, resource_buffer, 0, 0);
            /* The scene renderer draws the model and its texture set through their twins. */
            x1_nml_twin_register_file(sp260, resource_buffer);
            temp_3_6 = (*work_end) + temp_2_16;
            temp_2_12->matrixResource = resource_buffer;
            (*work_end) = temp_3_6;
            resource_buffer = EndouAlign(temp_3_6, 128);
            strcpy(sp260, sp1E0);
            strcat(sp260, x1_modelTestJntExtension);
            temp_2_18 = x1_xglCdReadFile(sp260, resource_buffer, 0, 0);
        }
        temp_3_7 = (*work_end) + temp_2_18;
        temp_2_12->move = resource_buffer;
        resource_buffer = EndouAlign(temp_3_7, 128);
        (*work_end) = temp_3_7;
        temp_2_20 = x1_xglCdReadFile(x1_modelTestMotionName, resource_buffer, 0, 0);
        temp_3_8 = (*work_end) + temp_2_20;
        temp_2_12->animPackTables[0] = resource_buffer;
        (*work_end) = temp_3_8;
        x1_ACT_allocMatrix(temp_2_12, -1);
        x1_ACT_setModelWrapper(temp_2_12, 0);
        x1_ACT_setMotion(temp_2_12, 1);
        /* Create the accessory actor and load its files. */
        temp_23_9 = x1_ACT_create(-1, 0x3003);
        {
            char sp2E0[128] = "\0";
            char sp360[128] = "\0";

            x1_RES_GetMdlFileName(sp2E0, temp_23_9->inUseId);
            accessory_resource_buffer = EndouAlign(*work_end, 128);
            strcpy(sp360, sp2E0);
            strcat(sp360, x1_modelTestLexExtension);
            temp_2_22 = x1_xglCdReadFile(sp360, accessory_resource_buffer, 0, 0);
            /* The scene renderer draws the model and its texture set through their twins. */
            x1_nml_twin_register_file(sp360, accessory_resource_buffer);
            temp_3_9 = (*work_end) + temp_2_22;
            temp_23_9->modelResource = accessory_resource_buffer;
            (*work_end) = temp_3_9;
            accessory_resource_buffer = EndouAlign(temp_3_9, 128);
            strcpy(sp360, sp2E0);
            strcat(sp360, x1_modelTestXtxExtension);
            temp_2_24 = x1_xglCdReadFile(sp360, accessory_resource_buffer, 0, 0);
            /* The scene renderer draws the model and its texture set through their twins. */
            x1_nml_twin_register_file(sp360, accessory_resource_buffer);
            temp_3_10 = (*work_end) + temp_2_24;
            temp_23_9->matrixResource = accessory_resource_buffer;
            (*work_end) = temp_3_10;
            accessory_resource_buffer = EndouAlign(temp_3_10, 128);
            strcpy(sp360, sp2E0);
            strcat(sp360, x1_modelTestJntExtension);
            if (x1_xglCdGetFileSize(sp360) < 0) {
                temp_23_9->move = NULL;
            } else {
                temp_2_26 = x1_xglCdReadFile(sp360, accessory_resource_buffer, 0, 0);
                temp_3_11 = (*work_end) + temp_2_26;
                temp_23_9->move = accessory_resource_buffer;
                (*work_end) = temp_3_11;
            }
        }
        x1_ACT_allocMatrix(temp_23_9, -1);
        x1_ACT_setModelWrapper(temp_23_9, 0);
        x1_ACT_setArms(temp_23_9, temp_2_3, 0x108U, 0);
        {
            /*
             * Each frame: the pad moves the model and camera, then the model, grid
             * lines and message are drawn.
             */
            while ((PAD1.button_state & ENDOU_EXIT_CHORD) != ENDOU_EXIT_CHORD) {
                var_3_2 = PAD1.pressed;
                if (var_3_2 & PAD_R1) {
                    x1_ACT_setMotion(temp_2_3, ++motion);
                    var_3_2 = PAD1.pressed;
                }
                if (var_3_2 & PAD_R2) {
                    x1_ACT_setMotion(temp_2_3, --motion);
                }
                temp_4 = PAD1.buttons;
                if (temp_4 & PAD_SELECT) {
                    AlignedVector4 reset_position = {0.0f, 0.0f, 0.0f, 1.0f};
                    AlignedVector4 reset_rotation = {0.0f, 0.0f, 0.0f, 1.0f};
                    AlignedVector4 reset_scale = {1.0f, 1.0f, 1.0f, 1.0f};
                    temp_4 = PAD1.buttons;
                    temp_2_3->position = reset_position;
                    temp_2_3->rotation = reset_rotation;
                    temp_2_3->scale = reset_scale;
                }
                {
                    Matrix4 camera_matrix;
                    float world_points[ENDOU_GRID_ROWS][ENDOU_GRID_COLUMNS][4];
                    EndouModelLineVertex screen_points[ENDOU_GRID_ROWS][ENDOU_GRID_COLUMNS];
                    Matrix4 projection_matrix;
                    unsigned char column_alphas[ENDOU_GRID_ROWS];
                    unsigned char row_alphas[ENDOU_GRID_COLUMNS];
                    DoublewordAlignedVector4 quad_words[4];
                    /*
                     * Triangle scales the model; without it the same inputs move its
                     * position.
                     */
                    if (temp_4 & PAD_TRIANGLE) {
                        if (temp_4 & PAD_RIGHT) {
                            temp_2_3->scale.x += 0.1f;
                        }
                        if (temp_4 & PAD_LEFT) {
                            temp_2_3->scale.x -= 0.1f;
                        }
                        if (temp_4 & PAD_UP) {
                            temp_2_3->scale.y += 0.1f;
                        }
                        if (temp_4 & PAD_DOWN) {
                            temp_2_3->scale.y -= 0.1f;
                        }
                        if (temp_4 & PAD_L1) {
                            temp_2_3->scale.z += 0.1f;
                        }
                        if ((unsigned short)(temp_4 & PAD_L2)) {
                            temp_2_3->scale.z -= 0.1f;
                        }
                    } else {
                        if (temp_4 & PAD_RIGHT) {
                            temp_2_3->position.x += 0.1f;
                        }
                        if (temp_4 & PAD_LEFT) {
                            temp_2_3->position.x -= 0.1f;
                        }
                        if (temp_4 & PAD_UP) {
                            temp_2_3->position.y += 0.1f;
                        }
                        if (temp_4 & PAD_DOWN) {
                            temp_2_3->position.y -= 0.1f;
                        }
                        if (temp_4 & PAD_L1) {
                            temp_2_3->position.z += 0.1f;
                        }
                        if ((unsigned short)(temp_4 & PAD_L2)) {
                            temp_2_3->position.z -= 0.1f;
                        }
                    }
                    if (PAD1.position[0] < -ENDOU_STICK_DEADZONE) {
                        temp_2_3->rotation.y += 0.04f;
                    }
                    if (PAD1.position[0] >= ENDOU_STICK_DEADZONE + 1) {
                        temp_2_3->rotation.y -= 0.04f;
                    }
                    if (PAD1.position[1] < -ENDOU_STICK_DEADZONE) {
                        temp_2_3->rotation.x += 0.04f;
                    }
                    if (PAD1.position[1] >= ENDOU_STICK_DEADZONE + 1) {
                        temp_2_3->rotation.x -= 0.04f;
                    }
                    temp_17_4 = x1_xglStudioGetCamera2(0);
                    if (PAD1.position[2] < -ENDOU_STICK_DEADZONE) {
                        ang_0[1] += 0.04f;
                    }
                    if (PAD1.position[2] >= ENDOU_STICK_DEADZONE + 1) {
                        ang_0[1] -= 0.04f;
                    }
                    if (PAD1.position[3] < -ENDOU_STICK_DEADZONE) {
                        ang_0[0] += 0.04f;
                    }
                    if (PAD1.position[3] >= ENDOU_STICK_DEADZONE + 1) {
                        ang_0[0] -= 0.04f;
                    }
                    x1_xglMatrixStackUnit();
                    x1_xglMatrixStackRotZ(ang_0[2]);
                    x1_xglMatrixStackRotY(ang_0[1]);
                    x1_xglMatrixStackRotX(ang_0[0]);
                    x1_xglMatrixStackTrans(pos_1);
                    x1_xglMatrixStackSave(camera_matrix);
                    temp_f0_21 = ang_0[0];
                    temp_16 = PAD1.buttons;
                    temp_17_4->rotation.vector.x = temp_f0_21;
                    temp_f0_22 = ang_0[1];
                    temp_17_4->rotation.vector.y = temp_f0_22;
                    temp_f1 = ang_0[2];
                    temp_17_4->rotation.vector.z = temp_f1;
                    temp_f2 = camera_matrix[3][0];
                    temp_17_4->position.vector.x = temp_f2;
                    temp_f0_23 = camera_matrix[3][1] + 1.0f;
                    temp_17_4->position.vector.y = temp_f0_23;
                    temp_f20 = camera_matrix[3][2];
                    temp_17_4->position.vector.z = temp_f20;
                    if (temp_16 & PAD_R1) {
                        temp_f0_24 = ZGS_DOUBLE_TO_FLOAT(pipo_2 + 0.2);
                        pipo_2 = temp_f0_24;
                    }
                    if (temp_16 & PAD_R2) {
                        temp_f0_26 = ZGS_DOUBLE_TO_FLOAT(pipo_2 - 0.2);
                        pipo_2 = temp_f0_26;
                    }
                    temp_f0_25 = pipo_2;
                    temp_f0_27 = temp_f20 + temp_f0_25;
                    temp_17_4->position.vector.z = temp_f0_27;
                    temp_2_12->position = temp_2_3->position;
                    temp_2_12->position.x += 1.0f;
                    temp_2_12->rotation = temp_2_3->rotation;
                    temp_2_12->scale = temp_2_3->scale;
                    x1_ACT_updateMotion(temp_2_3);
                    x1_ACT_updateMotion(temp_2_12);
                    x1_xglStudioGetActiveCamera()->active = 0;
                    x1_xglStudioGetCamera2(0)->active = 1;
                    x1_ACT_modelDraw(temp_2_3);
                    x1_xglStudioGetActiveCamera()->active = 0;
                    x1_xglStudioGetCamera2(0)->active = 1;
                    x1_ACT_modelDraw(temp_2_12);
                    x1_nmlModelFlush();
                    {
                        int row;

                        for (point_index = 0; point_index < ENDOU_GRID_COLUMNS; point_index++) {
                            float x = point_index * 0.5f + -1.25f;

                            for (row = 0; row < ENDOU_GRID_ROWS; row++) {
                                world_points[row][point_index][0] = x;
                                world_points[row][point_index][1] = 0.0f;
                                world_points[row][point_index][3] = 1.0f;
                                world_points[row][point_index][2] = row * 0.5f + -1.0f;
                            }
                        }
                        {
                            for (point_index = 0; point_index < ENDOU_GRID_COLUMNS; point_index++) {
                                world_points[0][point_index][2] -= 0.5f;
                                world_points[4][point_index][2] += 0.5f;
                            }
                            for (point_index = 0; point_index < ENDOU_GRID_ROWS; point_index++) {
                                world_points[point_index][0][0] -= 0.5f;
                                world_points[point_index][5][0] += 0.5f;
                            }
                        }
                    }
                    /*
                     * Copy the alpha tables, then project the grid points to screen
                     * space.
                     */
                    __builtin_memcpy(column_alphas, x1_modelTestColumnAlphaTable, sizeof(column_alphas));
                    __builtin_memcpy(row_alphas, x1_modelTestRowAlphaTable, sizeof(row_alphas));
                    x1_xglMatrixStackUnit();
                    x1_xglMatrixStackSave(projection_matrix);
                    x1_xglRotTransPersN(screen_points, &projection_matrix, world_points, ENDOU_GRID_POINT_COUNT, 0);
                    {
                        for (point_index = 0; point_index < ENDOU_GRID_ROWS; point_index++) {
                            unsigned char *color;
                            line00_3[point_index].vertex = screen_points[point_index][1];
                            color = line00_3[point_index].color;
                            color[0] = -0x80;
                            color[2] = -0x10;
                            color[1] = -0x10;
                            color[3] = column_alphas[point_index];
                            line00_3[point_index].vertex.terminator = 1;
                        }
                        line00_3[5].vertex.terminator = 0;

                        {
                            for (point_index = 0; point_index < ENDOU_GRID_ROWS; point_index++) {
                                unsigned char *color;
                                line01_4[point_index].vertex = screen_points[point_index][2];
                                color = line01_4[point_index].color;
                                color[0] = -0x80;
                                color[2] = -0x10;
                                color[1] = -0x10;
                                color[3] = column_alphas[point_index];
                                line01_4[point_index].vertex.terminator = 1;
                            }
                            (line01_4 + point_index)->vertex.terminator = 0;
                        }

                        {
                            for (point_index = 0; point_index < ENDOU_GRID_ROWS; point_index++) {
                                unsigned char *color;
                                line02_5[point_index].vertex = screen_points[point_index][3];
                                color = line02_5[point_index].color;
                                color[0] = -0x80;
                                color[2] = -0x10;
                                color[1] = -0x10;
                                color[3] = column_alphas[point_index];
                                line02_5[point_index].vertex.terminator = 1;
                            }
                            (line02_5 + point_index)->vertex.terminator = 0;
                        }

                        {
                            for (point_index = 0; point_index < ENDOU_GRID_ROWS; point_index++) {
                                unsigned char *color;
                                line03_6[point_index].vertex = screen_points[point_index][4];
                                color = line03_6[point_index].color;
                                color[0] = -0x80;
                                color[2] = -0x10;
                                color[1] = -0x10;
                                color[3] = column_alphas[point_index];
                                line03_6[point_index].vertex.terminator = 1;
                            }
                            (line03_6 + point_index)->vertex.terminator = 0;
                        }

                        {
                            for (point_index = 0; point_index < ENDOU_GRID_COLUMNS; point_index++) {
                                unsigned char *color;
                                line10_7[point_index].vertex = screen_points[1][point_index];
                                color = line10_7[point_index].color;
                                color[0] = -0x80;
                                color[2] = -0x10;
                                color[1] = -0x10;
                                color[3] = row_alphas[point_index];
                                line10_7[point_index].vertex.terminator = 1;
                            }
                            (line10_7 + point_index)->vertex.terminator = 0;
                        }

                        {
                            for (point_index = 0; point_index < ENDOU_GRID_COLUMNS; point_index++) {
                                unsigned char *color;
                                line11_8[point_index].vertex = screen_points[2][point_index];
                                color = line11_8[point_index].color;
                                color[0] = -0x80;
                                color[2] = -0x10;
                                color[1] = -0x10;
                                color[3] = row_alphas[point_index];
                                line11_8[point_index].vertex.terminator = 1;
                            }
                            (line11_8 + point_index)->vertex.terminator = 0;
                        }

                        {
                            for (point_index = 0; point_index < ENDOU_GRID_COLUMNS; point_index++) {
                                unsigned char *color;
                                line12_9[point_index].vertex = screen_points[3][point_index];
                                color = line12_9[point_index].color;
                                color[0] = -0x80;
                                color[2] = -0x10;
                                color[1] = -0x10;
                                color[3] = row_alphas[point_index];
                                line12_9[point_index].vertex.terminator = 1;
                            }
                            (line12_9 + point_index)->vertex.terminator = 0;
                        }
                    }
                    /* Submit the seven grid line sets to the print layer. */
                    x1_endPrintExtFunc(0xFFFFF0, END_PRINT_CMD_LINE_RAW, line00_3);
                    x1_endPrintExtFunc(0xFFFFF1, END_PRINT_CMD_LINE_RAW, line01_4);
                    x1_endPrintExtFunc(0xFFFFF2, END_PRINT_CMD_LINE_RAW, line02_5);
                    x1_endPrintExtFunc(0xFFFFF3, END_PRINT_CMD_LINE_RAW, line03_6);
                    x1_endPrintExtFunc(0xFFFFF4, END_PRINT_CMD_LINE_RAW, line10_7);
                    x1_endPrintExtFunc(0xFFFFF5, END_PRINT_CMD_LINE_RAW, line11_8);
                    x1_endPrintExtFunc(0xFFFFF6, END_PRINT_CMD_LINE_RAW, line12_9);
                    __builtin_memcpy(quad_words, x1_modelTestQuadWordTable, sizeof(quad_words));
                    x1_endPrintExtFunc(0, 0x6A, NULL);
                    x1_endPrintExtFunc(0, 0x6C, NULL);
                    /* Show the next message when the timer runs out. */
                    if (*message_time == 0) {
                        x1_eMessageSet(&msg_11.message, msg00_14[no_13]);
                        msg_11.message.mode = EMESSAGE_MODE_LINE_START;
                        *message_time = ENDOU_MODEL_MESSAGE_FRAMES;
                        no_13 = (no_13 + 1) & 3;
                    }
                    (*message_time)--;
                    msg_11.message.x = 0;
                    msg_11.message.draw_parameter = 0xFFFFF0;
                    msg_11.message.y = 0;
                    x1_eMessageMain(&msg_11.message);
                    x1_endPrintExtFunc(0, 0x6B, NULL);
                    bsp_12.uv[0] = 0.0f;
                    bsp_12.uv[2] = 0.234375f;
                    bsp_12.uv[3] = 0.046875f;
                    bsp_12.uv[1] = 0.0f;
                    x1_xglRotTransPersN(bsp_12.vertices, NULL, quad_words, 4, 0);
                    x1_endPrintExtFunc(0, 0x6D, &bsp_12);
                    x1_xglSleep();
                }
            }
        }
    }
}

/*
 * Battle window debug test: opens and closes the battle window variants from
 * the pad, until the exit chord is held.
 */
void x1_BattleWindowTest(void) {
    EndouBattleWindowParams window;
    EndouBattleMessageParams message;
    BattleWinAnalysisParams analysis;
    EndouBattleRewardParams reward;

    window.x = 16;
    window.style = 0x00fffffd;
    window.title = tag_16[0];
    window.commands = data_15;
    window.y = 144;
    window.window_dy = 160;
    window.window_dx = 0;
    x1_xglRenderClearFrame();
    x1_xglSleep();
    x1_xglCdLoadOverlay(1);
    x1_eBattleWinInit();

    if ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U) {
        do {
            x1_xglFontDebugPrintf(0, 0, x1_battleWindowTestLabel);
            if ((PAD1.pressed & PAD_TRIANGLE) != 0) {
                message.x = 16;
                message.y = 32;
                message.title = x1_battleWindowTitleText;
                message.style = 0x00fffffd;
                message.text = text_17;
                x1_eBattleWinOpen4(&message);
            }
            if ((PAD1.pressed & PAD_SQUARE) != 0 && x1_eBattleWinPageCheck4() != 0)
                x1_eBattleWinClose4();
            x1_eBattleWinMain4();
            if ((PAD1.pressed & PAD_TRIANGLE) != 0) {
                memset(&analysis, 0, sizeof(analysis));
                analysis.x = 64;
                analysis.experience = 0x2107a;
                analysis.y = 256;
                analysis.weakness_flags = 0x208;
                analysis.current_hp = 100;
                analysis.max_hp = 200;
                analysis.tech_points = 495;
                analysis.ether_points = 689;
                analysis.skill_points = 800;
                analysis.money = 0xdac0;
                analysis.item = 5;
                analysis.rare_item = 10;
                analysis.style = 0x00fffff0;
                analysis.name = x1_condorPasaName;
                analysis.item_text = 0;
                analysis.rare_item_text = 0;
                x1_eBattleWinOpen3(&analysis);
            }
            if ((PAD1.pressed & PAD_SQUARE) != 0)
                x1_eBattleWinClose3();
            x1_eBattleWinMain3();
            if ((PAD1.pressed & PAD_L1) != 0) {
                reward.width = 0x800000b4;
                reward.x = 16;
                reward.y = 32;
                reward.text = msg_19[count_18];
                reward.style = 0x00fffff0;
                reward.title = tag_20;
                x1_eBattleWinOpen2(&reward);
                count_18 ^= 1;
            }
            if ((PAD1.pressed & PAD_L2) != 0)
                x1_eBattleWinClose2();
            x1_eBattleWinMain2();
            if ((PAD1.pressed & PAD_R1) != 0)
                x1_eBattleWinOpen(&window);
            if ((PAD1.pressed & PAD_R2) != 0)
                x1_eBattleWinClose(&window);
            window.buttons = PAD1.repeated;
            x1_xglFontDebugPrintf(0, 32, x1_padRepeatFormat, PAD1.repeated);
            x1_eBattleWinMain(&window);
            x1_xglSleep();
        } while ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U);
    }
}

/*
 * Number, sprite and line display test: sets up the displays and a camera, then
 * redraws them each frame until the exit chord is held.
 */
void x1_eNumberTest(void) {
    EndouPrintLinePoint line[3];
    XglClock sp60;
    s16 sp70[2];
    StudioCamera *camera;
    StudioCamera *studio_camera;
    int primary_order;
    int number_order;
    int sprite_order;
    StudioCamera *second_camera;
    u8 sprite_tick;
    short blink_sprite_id;
    int cursor_pressed;
    EndouPrintPoint *x1_cursor;

    /* Initialize the sprites, ribbons, lines, cursor and text tags. */
    x1_eSpriteSet(&spr_22[0], 0x200);
    x1_eSpriteSet(&spr_22[1], 0x200);
    x1_eSpriteSet(&spr_22[2], 0x200);
    x1_eSpriteSet(&spr_22[3], 0x200);
    x1_eRibbonSet(&rbn_21[0], 1);
    x1_eRibbonSet(&rbn_21[1], 0);
    x1_eRibbonSet(&rbn_21[2], 0);
    x1_eLineSet(&line_23[0]);
    x1_eLineSet(&line_23[1]);
    x1_eLineSet(&line_23[2]);
    x1_eLineSet(&line_23[3]);
    x1_eCursolSet(&cur_25, 0);
    x1_eTagFontSet(&tgf_24[0].control, moji_26);
    x1_eTagFontSet(&tgf_24[1].control, moji2_27);
    x1_cursor = &d_43;
    x1_xglRenderClearFrame();
    x1_xglStudioChange(0);
    x1_xglStudioGetCamera(&camera, 0);
    PAD1.pressed = 0;
    studio_camera = camera;
    studio_camera->rotation.vector.x = 0.0f;
    studio_camera->rotation.vector.y = 0.0f;
    studio_camera->rotation.vector.z = 0.0f;
    studio_camera->position.vector.x = 0.0f;
    studio_camera->position.vector.y = 0.0f;
    studio_camera->position.vector.z = 1.0f;
    studio_camera->active = 1;
    studio_camera->state = 1;
    second_camera = x1_xglStudioGetCamera2(0);
    second_camera->position.vector.y = 1.0f;
    second_camera->position.vector.z = 4.0f;
    second_camera->rotation.vector.x = 0.0f;
    second_camera->rotation.vector.y = 0.0f;
    second_camera->rotation.vector.z = 0.0f;
    second_camera->position.vector.x = 0.0f;
    second_camera->active = 1;
    second_camera->state = 1;
    x1_WindowTexLoad(NULL, 1U);
    if ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U) {
        primary_order = 0xFFFFFF;
        number_order = 0xFFFFFE;
        sprite_order = 0x02FFFFF0;
        do {
            /* Each frame: submit the number, sprite, ribbon and line displays. */
            x1_xglFontDebugPrintf(0, 0, x1_eNumberTestLabel);
            d_28.uv = 0xE00;
            d_28.vertices[0].x = 0x100;
            d_28.vertices[0].y = 0x40;
            d_28.vertices[0].depth = primary_order;
            d_28.coordinate_mode = 0;
            d_28.flags = 1;
            x1_endPrintExtFunc(0, END_PRINT_CMD_SPRITE_QUAD, &d_28);
            line[0].x = 0x70F8;
            line[0].y = 0x84B8;
            line[1].x = 0x8F38;
            line[1].y = 0x7BF8;
            line[0].z = primary_order;
            line[0].color[1] = 0x40;
            line[0].color[0] = 0x40;
            line[0].color[3] = 0x80;
            line[0].color[2] = 0x80;
            line[1].z = primary_order;
            line[1].color[0] = 0x80;
            line[1].color[3] = 0;
            line[1].color[2] = 0;
            line[1].color[1] = 0;
            line[2].z = 0;
            x1_endPrintDirectLine(line);
            x1_eNumberSet(num_29, 0);
            num_29[0].x = 0x10;
            num_29[0].y = 0x80;
            num_29[0].x1_digits = 5;
            num_29[0].work = number_order;
            num_29[0].value = -1;
            num_29[0].format = 0;
            x1_eNumberMain(num_29);
            x1_xglClockRead(&sp60);
            x1_eNumberSet(&num_30[0], 0);
            num_30[0].x = 0x10;
            num_30[0].y = 0xA0;
            __builtin_memcpy(&num_30[0].value, &sp60, sizeof(num_30[0].value));
            num_30[0].work = number_order;
            num_30[0].format = 2;
            x1_eNumberMain(num_30);
            x1_eNumberSet(&num_31[0], 0);
            num_31[0].x = 0x40;
            num_31[0].y = 0xC0;
            num_31[0].work = number_order;
            num_31[0].format = 3;
            sp70[1] = 0xC8;
            sp70[0] = 0;
            num_31[0].value = *(int *)sp70;
            num_31[0].x1_digits = 3;
            num_31[0].colorModeFirst = 1;
            num_31[0].colorModeSecond = 2;
            num_31[0].alignment = 0;
            num_31[0].firstOnly = 0;
            x1_eNumberMain(num_31);
            x1_eNumberSet(&num_32[0], 0);
            num_32[0].x = 0x40;
            num_32[0].y = 0xE0;
            num_32[0].format = 7;
            num_32[0].x1_digits = 4;
            num_32[0].value = 0x4D2;
            num_32[0].work = number_order;
            x1_eNumberMain(num_32);
            d_33.spriteId = 1024;
            x1_endSpriteSet(&d_33, 0xFF);
            d_33.x = 0x64;
            d_33.y = 0x60;
            d_33.work = sprite_order;
            x1_endPrintExtFunc(d_33.work, END_PRINT_CMD_SPRITE, &d_33);
            x1_endPrintExtFunc(0xFFFFFF, END_PRINT_CMD_LINE, line_34);
            d_35[0].spriteId = 0x31C;
            d_35[1].spriteId = 0x31F;
            x1_endSpriteSet(&d_35[0], 0xFF);
            x1_endSpriteSet(&d_35[1], 0xFF);
            d_35[0].x = 0xC8;
            d_35[0].y = 0x60;
            d_35[1].x = d_35[0].x + d_35[0].width - d_35[1].width;
            d_35[1].y = d_35[0].y + d_35[0].height - d_35[1].height;
            d_35[1].work = 0x02FFFFF2;
            d_35[0].work = sprite_order;
            d_35[1].color[0] = 0xFF;
            d_35[1].color[1] = 0x20;
            d_35[1].color[2] = d_35[1].color[1];
            x1_endPrintExtFunc(d_35[0].work, END_PRINT_CMD_SPRITE, &d_35[0]);
            x1_endPrintExtFunc(d_35[1].work, END_PRINT_CMD_SPRITE, &d_35[1]);
            sprite_tick = time_37++;
            blink_sprite_id = ((sprite_tick >> 4) & 1) + 0x10D;
            d_36.spriteId = blink_sprite_id;
            x1_endSpriteSet(&d_36, 0xFF);
            d_36.x = 0x108;
            d_36.y = 0x60;
            d_36.work = sprite_order;
            x1_endPrintExtFunc(d_36.work, END_PRINT_CMD_SPRITE, &d_36);
            d_38.spriteId = 0x609;
            x1_endSpriteSet(&d_38, 0xFF);
            d_38.x = 0x108;
            d_38.y = 0x80;
            d_38.work = sprite_order;
            x1_endPrintExtFunc(d_38.work, END_PRINT_CMD_SPRITE, &d_38);
            rbn_21[0].work = 0xFFFFF0;
            rbn_21[0].x = 0x40;
            rbn_21[0].y = 0x80;
            rbn_21[0].width = 0x100;
            rbn_21[0].height = 0x20;
            x1_eRibbonMain(&rbn_21[0]);
            d_39.payload.number.value = 0x7B;
            d_39.argument1 = 3;
            d_39.x = 0xA;
            d_39.y = 0x40;
            d_39.work = primary_order;
            d_39.payload.number.alpha = -0x80;
            d_39.argument2 = 0;
            d_39.payload.number.blue = -0x80;
            d_39.payload.number.green = -0x80;
            d_39.payload.number.red = -0x80;
            x1_endPrintExtFunc(d_39.work, END_PRINT_CMD_NUMBER, &d_39);
            {
                short c5 = 5, c1 = 1, c80 = 0x50;
                d_40.x = 0xA;
                d_40.work = primary_order;
                d_40.argument1 = c5;
                d_40.y = c80;
                d_40.argument2 = c1;
                d_40.payload.number.alpha = -0x80;
                d_40.payload.number.value = 0;
                d_40.payload.number.blue = -0x80;
                d_40.payload.number.green = -0x80;
                d_40.payload.number.red = -0x80;
                x1_endPrintExtFunc(d_40.work, END_PRINT_CMD_NUMBER, &d_40);
            }
            d_41.spriteId = 258;
            d_41.x = 0xA;
            d_41.y = 0x60;
            d_41.work = primary_order;
            x1_endPrintExtFunc(d_41.work, END_PRINT_CMD_SPRITE, &d_41);
            cursor_pressed = PAD1.pressed & PAD_CIRCLE;
            cur_25.x = 0x10;
            cur_25.y = 0xC8;
            cur_25.work = 0xFFFFF4;
            if (cursor_pressed) {
                cur_25.state = E_MODE_SHOW_START;
            }
            x1_eCursolMain(&cur_25);
            x1_endPrintExtFunc(0x01000000, END_PRINT_CMD_RIBBON, d_42);
            if ((PAD1.buttons & PAD_UP) != 0) {
                int cursor_y = x1_cursor->y;

                x1_cursor->y = cursor_y - 2;
            }
            if ((PAD1.buttons & PAD_DOWN) != 0) {
                int cursor_y = x1_cursor->y;

                x1_cursor->y = cursor_y + 2;
            }
            x1_endPrintExtFunc(x1_cursor->depth, END_PRINT_CMD_POINT, x1_cursor);
            if (PAD1.pressed & PAD_CIRCLE) {
                spr_22[0].state = 0x22;
                spr_22[1].state = 0x22;
                spr_22[2].state = 0x22;
                spr_22[3].state = 0x22;
            }
            spr_22[0].x = 0x64;
            spr_22[0].y = 0xC8;
            spr_22[0].work = primary_order;
            x1_eSpriteMain((ESpriteMainData *)&spr_22[0]);
            spr_22[1].y = 0xC8;
            spr_22[1].x = 0xA4;
            spr_22[1].work = primary_order;
            x1_eSpriteMain((ESpriteMainData *)&spr_22[1]);
            spr_22[2].x = 0xC8;
            spr_22[2].y = spr_22[2].x;
            spr_22[2].work = primary_order;
            x1_eSpriteMain((ESpriteMainData *)&spr_22[2]);
            spr_22[3].x = 0x190;
            spr_22[3].y = spr_22[3].x;
            spr_22[3].work = primary_order;
            x1_eSpriteMain((ESpriteMainData *)&spr_22[3]);
            tgf_24[0].draw.x = 0x40;
            tgf_24[0].draw.y = 0x12C;
            tgf_24[0].draw.work = primary_order;
            x1_eTagFontMain(&tgf_24[0].draw);
            tgf_24[1].draw.y = 0x140;
            tgf_24[1].draw.x = 0x40;
            tgf_24[1].draw.work = primary_order;
            x1_eTagFontMain(&tgf_24[1].draw);
            d_44.points[0].depth = 0x01FFFFF0;
            d_44.points[1].depth = 0x01FFFFF0;
            d_44.points[2].depth = 0x01FFFFF0;
            d_44.points[3].depth = 0x01FFFFF0;
            d_44.points[0].y = 0x32;
            d_44.points[1].y = 0x64;
            d_44.points[2].y = 0x14;
            d_44.points[3].y = 0x82;
            d_44.colors[3].red = -0x80;
            d_44.colors[2].red = -0x80;
            d_44.colors[1].red = -0x80;
            d_44.colors[0].red = -0x80;
            d_44.colors[3].green = -0x80;
            d_44.colors[2].green = -0x80;
            d_44.colors[1].green = -0x80;
            d_44.colors[0].green = -0x80;
            d_44.colors[3].blue = -0x80;
            d_44.colors[2].blue = -0x80;
            d_44.colors[1].blue = -0x80;
            d_44.colors[0].blue = -0x80;
            d_44.colors[0].alpha = -0x80;
            d_44.colors[1].alpha = -0x80;
            d_44.colors[2].alpha = -0x80;
            d_44.colors[3].alpha = -0x80;
            d_44.points[0].x = 0;
            d_44.points[1].x = 0;
            d_44.points[2].x = 0xA0;
            d_44.points[3].x = 0xA0;
            d_44.format = 0x1A11;
            /*
             * Three line strips, each with four colored points. START and SELECT
             * pick the draw mode of each.
             */
            line_23[1].count = 4;
            line_23[1].points[0].x = 0xB4;
            line_23[1].points[0].y = 0x46;
            line_23[1].points[0].work = 0x7FFFFFFF;
            line_23[1].points[1].x = 0xB4;
            line_23[1].points[1].y = 0x78;
            line_23[1].points[1].work = 0x7FFFFFFF;
            line_23[1].points[2].x = 0x96;
            line_23[1].points[2].y = 0x96;
            line_23[1].points[2].work = 0x7FFFFFFF;
            line_23[1].points[3].x = 0x64;
            line_23[1].points[3].y = 0x96;
            line_23[1].points[3].work = 0x7FFFFFFF;
            line_23[1].points[0].red = -1;
            line_23[1].points[0].green = 0;
            line_23[1].points[0].blue = 0;
            line_23[1].points[0].alpha = -0x80;
            line_23[1].points[1].red = 0;
            line_23[1].points[1].green = 0;
            line_23[1].points[1].blue = -1;
            line_23[1].points[1].alpha = -0x80;
            line_23[1].points[2].red = 0;
            line_23[1].points[2].green = -1;
            line_23[1].points[2].blue = 0;
            line_23[1].points[2].alpha = -0x80;
            line_23[1].points[3].red = -1;
            line_23[1].points[3].green = -1;
            line_23[1].points[3].blue = -1;
            line_23[1].points[3].alpha = -0x80;
            if (PAD1.pressed & PAD_START) {
                line_23[1].state = ELINE_STATE_DRAW_ALL;
            }
            if (PAD1.pressed & PAD_SELECT) {
                line_23[1].state = ELINE_STATE_DRAW_SEQUENTIAL;
            }
            x1_eLineMain(&line_23[1]);
            line_23[2].count = 4;
            line_23[2].points[0].x = 0x64;
            line_23[2].points[0].y = 0x64;
            line_23[2].points[0].work = 0x7FFFFFFF;
            line_23[2].points[1].y = 0x46;
            line_23[2].points[1].x = 0x82;
            line_23[2].points[1].work = 0x7FFFFFFF;
            line_23[2].points[2].x = 0x82;
            line_23[2].points[2].y = 0x78;
            line_23[2].points[2].work = 0x7FFFFFFF;
            line_23[2].points[3].y = 0x78;
            line_23[2].points[3].x = 0xB4;
            line_23[2].points[3].work = 0x7FFFFFFF;
            line_23[2].points[0].red = -1;
            line_23[2].points[0].green = 0;
            line_23[2].points[0].blue = 0;
            line_23[2].points[0].alpha = -0x80;
            line_23[2].points[1].red = 0;
            line_23[2].points[1].green = 0;
            line_23[2].points[1].blue = -1;
            line_23[2].points[1].alpha = -0x80;
            line_23[2].points[2].red = 0;
            line_23[2].points[2].green = -1;
            line_23[2].points[2].blue = 0;
            line_23[2].points[2].alpha = -0x80;
            line_23[2].points[3].red = -1;
            line_23[2].points[3].green = -1;
            line_23[2].points[3].blue = -1;
            line_23[2].points[3].alpha = -0x80;
            if (PAD1.pressed & PAD_START) {
                line_23[2].state = ELINE_STATE_DRAW_ALL;
            }
            if (PAD1.pressed & PAD_SELECT) {
                line_23[2].state = ELINE_STATE_DRAW_SEQUENTIAL;
            }
            x1_eLineMain(&line_23[2]);
            line_23[3].count = 4;
            line_23[3].points[0].x = 0x82;
            line_23[3].points[0].y = 0x78;
            line_23[3].points[0].work = 0x7FFFFFFF;
            line_23[3].points[1].x = 0x64;
            line_23[3].points[1].y = 0x96;
            line_23[3].points[1].work = 0x7FFFFFFF;
            line_23[3].points[2].x = 0x64;
            line_23[3].points[2].y = 0x64;
            line_23[3].points[2].work = 0x7FFFFFFF;
            line_23[3].points[3].x = 0x96;
            line_23[3].points[3].y = 0x64;
            line_23[3].points[3].work = 0x7FFFFFFF;
            line_23[3].points[0].red = -1;
            line_23[3].points[0].green = 0;
            line_23[3].points[0].blue = 0;
            line_23[3].points[0].alpha = -0x80;
            line_23[3].points[1].red = 0;
            line_23[3].points[1].green = 0;
            line_23[3].points[1].blue = -1;
            line_23[3].points[1].alpha = -0x80;
            line_23[3].points[2].red = 0;
            line_23[3].points[2].green = -1;
            line_23[3].points[2].blue = 0;
            line_23[3].points[2].alpha = -0x80;
            line_23[3].points[3].red = -1;
            line_23[3].points[3].green = -1;
            line_23[3].points[3].blue = -1;
            line_23[3].points[3].alpha = -0x80;
            if (PAD1.pressed & PAD_START) {
                line_23[3].state = ELINE_STATE_DRAW_ALL;
            }
            if (PAD1.pressed & PAD_SELECT) {
                line_23[3].state = ELINE_STATE_DRAW_SEQUENTIAL;
            }
            x1_eLineMain(&line_23[3]);
            x1_endPrintExtFunc(0xFFFFFF, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, NULL);
            x1_xglSleep();
        } while ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U);
    }
}

/* The scratch memory of the tests that the original placed at fixed console addresses (the
 * menu model pool at 0x01000000 and its memory at 0x01100000): one block of game memory
 * for the session, with the same offsets. Null when the game range has no room, which is
 * logged. */
static u8 *endou_scratch(void) {
    static ZmemScope *scope;
    static u8 *area;

    if (area == 0) {
        if (scope == 0)
            scope = zmem_scope_open(ZMEM_SESSION, "x1 endou test");
        area = scope != 0 ? zmem_alloc(scope, ENDOU_SCRATCH_SIZE, 128, "endou test scratch") : 0;
        if (area == 0)
            zlog_write(zlog_channel("x1"), ZLOG_ERROR, "no memory for the scratch area of EndouTest");
    }
    return area;
}

/*
 * Per-frame model test update: opens the model on first use, then runs its
 * control. The original's record was the task slot, whose bytes +0x11 and +0x13 are the
 * open flag and the ext function flag of MenuModelUnit.
 */
void x1_eModelTestMain(MenuModelUnit *unit, void *context) {
    (void)context;
    if (unit->active == 0) {
        return;
    }

    if (unit->extFuncFlag == 0) {
        x1_MenuModelUnitOpen(unit, 2);
        unit->extFuncFlag = 20;
    }

    x1_MenuModelControl(unit);
}

/*
 * Model test: loads the menu model overlay and runs the model test unit until
 * the exit chord is held.
 */
void x1_eModelTest(void) {
    MenuModelUnit *model_id;
    u8 *scratch = endou_scratch();

    if (scratch == 0)
        return;
    x1_xglCdLoadOverlay(1);
    x1_ACT_init();
    x1_xglRenderClearFrame();
    x1_xglSleep();
    x1_MenuLoadInit();
    x1_MenuModelInit(scratch + ENDOU_MENU_MODEL_POOL_OFFSET);
    x1_MenuModelMemoryInit(scratch + ENDOU_MENU_MODEL_MEMORY_OFFSET, ENDOU_MENU_MODEL_MEMORY_SIZE);
    x1_MenuModelMemorySet(0);
    x1_MenuModelCreate(&model_id, 29);
    x1_MenuModelExtFuncSet(model_id, x1_eModelTestMain, 0);

    while ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U) {
        x1_xglFontDebugPrintf(0, 0, x1_eModelTestLabel);
        x1_MenuModelMain();
        x1_xglSleep();
    }
}

void x1_ePrintTest(void) {}

/*
 * Message window test: shows two message windows and a current message, and
 * lets the pad change its text, page and mode, until the exit chord is held.
 */
void x1_eMessageTest(void) {
    EMessageTestWindow windows[2];
    EMessageTestWindow current;
    int message_index = 0;

    x1_WindowTexLoad(0, 0);
    x1_endPrintInit();
    x1_eMessageSet(&windows[0].message, msg_45[0]);
    x1_eMessageSet(&windows[1].message, msg_45[0]);
    windows[1].message.mode = E_MODE_SHOW_START;
    x1_eMessageSet(&current.message, text00_46);
    current.message.page_available = 1;
    x1_eMessageTextChange(&current.message, text00_46);

    PAD1.pressed = 0;
    current.message.x = 0x40;
    current.message.y = 300;
    current.message.draw_parameter = 0x00fffff0;
    current.message.mode = EMESSAGE_MODE_LINE_START;
    x1_ClearEnv.value.color_g = 0x40;
    x1_ClearEnv.value.color_r = 0;
    x1_ClearEnv.value.color_b = 0;
    x1_ClearEnv.value.color_a = 0;

    if ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U) {
        do {
            x1_xglFontDebugPrintf(0, 0, x1_eMessageTestLabel);
            if ((PAD1.pressed & PAD_CIRCLE) != 0) {
                x1_eMessageNextPage(&current.message, 0);
            }
            if ((PAD1.pressed & PAD_SELECT) != 0) {
                message_index += 1;
                if (message_index >= ENDOU_MESSAGE_TEST_COUNT) {
                    message_index = 0;
                }
                windows[0].message.text = msg_45[message_index];
            }
            if ((PAD1.pressed & PAD_R1) != 0) {
                windows[0].message.mode = E_MODE_OPEN_START;
                windows[1].message.mode = E_MODE_OPEN_START;
                x1_eMessageNextPage(&current.message, 1);
                current.message.mode = E_MODE_OPEN_START;
            }
            if ((PAD1.pressed & PAD_R2) != 0) {
                windows[0].message.mode = E_MODE_HIDE_START;
                windows[1].message.mode = E_MODE_HIDE_START;
                current.message.mode = E_MODE_HIDE_START;
            }
            if ((PAD1.buttons & PAD_L1) != 0) {
                windows[0].message.text_y_offset -= 1;
            }
            if ((PAD1.buttons & PAD_L2) != 0) {
                windows[0].message.text_y_offset += 1;
            }
            if ((PAD1.buttons & PAD_UP) != 0) {
                windows[0].message.color_a -= 1;
            }
            if ((PAD1.buttons & PAD_DOWN) != 0) {
                windows[0].message.color_a += 1;
            }

            x1_xglFontDebugHex(0, 0x10, windows[0].message.color_b, 2);
            windows[0].message.draw_parameter = 0x01ffffff;
            windows[1].message.draw_parameter = 0x01ffff00;
            windows[0].message.x = 100;
            windows[0].message.y = 100;
            windows[1].message.x = 0xa4;
            windows[1].message.y = 0xa4;
            x1_eMessageDraw(&windows[1].message);
            x1_eMessageMain(&current.message);
            x1_endPrintExtFunc(0x00ffffff, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
            x1_xglSleep();
        } while ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U);
    }
}

/*
 * Draws the flip buffer over the whole picture as the background of the texture test. The
 * original's packet (TestEnv_47) was a sprite with texture coordinates in texels (PRIM
 * 0x116) from (0x6FF8, 0x71F8) to (0x8FF8, 0x8DF8) with the texels (0, 0) to (512, 448), the
 * color 0x80 in every channel and depth 0, the depth test "greater or equal" (TEST 0x50000),
 * linear magnification (TEX1 0x20), and TEX0 0x664120000 with the base of the flip buffer
 * (sRender.flip_base << 5): the buffer read as 24-bit color 512 wide, its color taken as it
 * is (TCC 1, modulate by 0x80). The flip buffer is the capture slot X1_FRAME_CAPTURE_FLIP.
 */
void x1_BgTest(void) {
    ZrFrame *frame = x1_frame_current();
    static const float whole[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    ZrState state;

    if (frame == 0 || x1_frame_session() == 0)
        return;
    zr_state_default(&state);
    state.depth_test = ZR_DEPTH_GEQUAL;
    state.depth_write = 1;
    state.filter_linear = 1;
    zr_fx_draw_capture(frame, X1_FRAME_CAPTURE_FLIP, &state, whole, x1_screen_rgba(0x80, 0x80, 0x80, 0x80));
}

/* A full-picture sprite of one picture of a texture set, as the texture tests drew it. */
typedef struct EndouTextureSprite {
    ZrImage *image;
    int width;
    int height;
    int x0, y0, x1, y1;         /* corners in the drawing space, 4 fraction bits */
    float s0, t0, s1, t1;       /* normalised texture coordinates */
    uint32_t z;
    int blend;
} EndouTextureSprite;

static void EndouTextureSpriteDraw(ZrFrame *frame, const EndouTextureSprite *sprite) {
    Zr2dVertex corners[2];
    ZrState state;
    uint32_t rgba = x1_screen_rgba(0x80, 0x80, 0x80, 0x80);

    if (frame == 0 || sprite->image == 0)
        return;
    zr_state_default(&state);
    state.blend = sprite->blend ? ZR_BLEND_NORMAL : state.blend;
    state.depth_test = ZR_DEPTH_GEQUAL;
    state.depth_write = 1;
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = sprite->image;
    state.texture_function = ZR_TFX_MODULATE;
    state.texture_alpha = 1;
    zr_2d_set_state(frame, &state);
    x1_screen_vertex(&corners[0], sprite->x0, sprite->y0, x1_screen_depth(sprite->z), rgba, sprite->s0, sprite->t0);
    x1_screen_vertex(&corners[1], sprite->x1, sprite->y1, x1_screen_depth(sprite->z), rgba, sprite->s1, sprite->t1);
    zr_2d_sprite(frame, corners);
}

/*
 * Loads two texture files into the work area, then uploads the textures and
 * draws them each frame until the exit chord is held.
 *
 * The original uploaded every rectangle of newd\endou\menu01.xtx to the texture area (its
 * VRAM offset plus 0xE0000) and drew one sprite over the whole picture (TestEnv_52): a
 * sprite with normalised coordinates (PRIM 0x16), the scissor of the whole picture, the
 * alpha and depth tests "always" (TEST 0x30003), the color 0x80 and the texture TEX0
 * 0x2000000629343800: block 0x3800 1024 wide, 8-bit indices, 1024 by 256, read through the
 * palette at x_53 + 0xE0000 that Left and Right move by 0x100 words. The port takes that
 * picture from the twin of the set. The set is not on the retail disc (newd is a folder of
 * the development machines), so as in the original the test returns at once there.
 */
void x1_TexturTest(void) {
    u8 *work_start = x1_WorkEnd;
    u8 *texture_file = EndouAlign(work_start, 16);
    int size;
    u8 *texture_end;
    void *second_file;
    X1TextureSet *set;

    size = x1_xglCdReadFile(x1_textureTestNewdMenuPath, texture_file, 0, 0);
    if (size < 0)
        return;
    texture_end = texture_file + size;
    second_file = EndouAlign(texture_end, 16);
    x1_WorkEnd = texture_end;
    size = x1_xglCdReadFile(x1_textureTestDataMenuPath, second_file, 0, 0);
    if (size < 0)
        return;
    x1_WorkEnd = (u8 *)second_file + size;
    x1_xglRenderClearDepth();
    set = x1_texture_set_open(x1_textureTestNewdMenuPath);

    for (;;) {
        EndouTextureSprite sprite;
        u16 repeated;

        x1_BgTest();
        x1_xglFontDebugPrintf(0, 0, x1_textureTestLabel);
        if ((PAD1.button_state & ENDOU_EXIT_CHORD_U) == ENDOU_EXIT_CHORD_U)
            break;
        x1_xglFontDebugHex(0, 0x20, x_53, 5);
        repeated = PAD1.repeated;
        if ((repeated & PAD_RIGHT) != 0)
            x_53 += 0x100;
        if ((repeated & PAD_LEFT) != 0)
            x_53 -= 0x100;
        memset(&sprite, 0, sizeof(sprite));
        sprite.image = x1_texture_set_image_palette(set, 0, 16, X1_TEXTURE_FORMAT_INDEX_8,
                                                    (unsigned int)x_53 >> ENDOU_VRAM_BLOCK_SHIFT, &sprite.width,
                                                    &sprite.height);
        sprite.x0 = 0x6FF8;
        sprite.y0 = 0x71F8;
        sprite.x1 = 0x8FF8;
        sprite.y1 = 0x8DF8;
        sprite.s1 = 1.0f;
        sprite.t1 = 1.0f;
        sprite.z = 0x40000;
        EndouTextureSpriteDraw(x1_frame_current(), &sprite);
        x1_xglSleep();
    }
    x1_texture_set_close(set);
    x1_xglRenderClearFrame();
    x1_WorkEnd = work_start;
}

void x1_UmnPrintTest(void) {}

/*
 * Mail display test: shows two text windows, scrolls and changes the mode of
 * the first one with the pad, until the exit chord is held. The first member of a page
 * view is its page number, which the test sets to the mode numbers 0 to 5.
 */
void x1_UmnMailDispTest(void) {
    TyaUmlDispParam windows[2];

    x1_tyaUmlDispInit();
    x1_tyaUmlDispParamReset(&windows[0], 0);
    x1_tyaUmlDispInit();
    x1_tyaUmlDispParamReset(&windows[1], 0);

    windows[0].resource_id = 2;
    windows[0].render_x = 0x710;
    windows[0].render_y = 0x730;
    windows[0].render_width = 0x1e0;
    windows[0].render_height = 0xc8;
    windows[0].clip_width = 0x1e0;
    windows[0].clip_height = 0x180;

    windows[1].resource_id = 3;
    windows[1].render_x = 0x710;
    windows[1].render_y = 0x808;
    windows[1].render_width = 0x1e0;
    windows[1].render_height = 0xc8;
    windows[1].clip_width = 0x1e0;
    windows[1].clip_height = 0x180;

    while ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U) {
        x1_xglFontDebugPrintf(0, 0, x1_umnMailDispTestLabel);
        if ((PAD1.repeated & PAD_UP) != 0) {
            windows[0].clip_y -= 8;
        }
        if ((PAD1.repeated & PAD_DOWN) != 0) {
            windows[0].clip_y += 8;
        }
        if ((PAD1.repeated & PAD_LEFT) != 0) {
            windows[0].clip_x -= 8;
        }
        if ((PAD1.repeated & PAD_RIGHT) != 0) {
            windows[0].clip_x += 8;
        }
        if ((PAD1.pressed & PAD_R1) != 0) {
            windows[0].resource_id = 0;
        }
        if ((PAD1.pressed & PAD_R2) != 0) {
            windows[0].resource_id = 1;
        }
        if ((PAD1.pressed & PAD_TRIANGLE) != 0) {
            windows[0].resource_id = 2;
        }
        if ((PAD1.pressed & PAD_CIRCLE) != 0) {
            windows[0].resource_id = 3;
        }
        if ((PAD1.pressed & PAD_SQUARE) != 0) {
            windows[0].resource_id = 4;
        }
        if ((PAD1.pressed & PAD_CROSS) != 0) {
            windows[0].resource_id = 5;
        }
        x1_tyaUmlDispMain(&windows[0]);
        x1_tyaUmlDispMain(&windows[1]);
        x1_xglSleep();
    }
}

/* The twin of the floor texture of the reload test (data\endou\floor.xtx). */
static X1TextureSet *reload_test_set;

/*
 * Font draw callback of the reload test. The original closed the font's direct block,
 * uploaded the floor texture (the 0x4002 quadwords after the file's 0x30-byte header) into
 * the font's place of the texture memory (BITBLTBUF 0x0008380000000000: block 0x3800, 512
 * wide, 512 by 128 32-bit words, WinTexEnv_65), then drew one sprite (TestEnv_66): TEX0
 * 0x20070005DD343840, 8-bit indices at block 0x3840 1024 wide through the palette at
 * block 0x3800, the texels (0, 0) to (128, 128) at (0x7C00, 0x7BF8) to (0x8400, 0x83F8),
 * depth 0x10000000, color 0x80. Then it sent the font's own texture back. The port draws
 * the same picture from the twin of the floor texture, and the font needs nothing back.
 */
static void e_test(FontDrawCursor *x1_cursor, void *argument) {
    EndouTextureSprite sprite;

    (void)argument;
    memset(&sprite, 0, sizeof(sprite));
    sprite.image = x1_texture_set_image_palette(reload_test_set, 0x40, 16, X1_TEXTURE_FORMAT_INDEX_8, 0, &sprite.width,
                                                &sprite.height);
    if (sprite.image != 0 && sprite.width > 0 && sprite.height > 0) {
        sprite.x0 = 0x7C00;
        sprite.y0 = 0x7BF8;
        sprite.x1 = 0x8400;
        sprite.y1 = 0x83F8;
        sprite.s1 = 128.0f / (float)sprite.width;
        sprite.t1 = 128.0f / (float)sprite.height;
        sprite.z = 0x10000000;
        EndouTextureSpriteDraw(x1_cursor->frame, &sprite);
    }
    x1_xglFontReloadTexture(x1_cursor, 0);
}

/*
 * Texture reload test: loads the floor file, then draws kanji text through the
 * reload callback until the exit chord is held.
 */
void x1_ReLoadTest(void) {
    x1_xglRenderClearFrame();
    x1_xglSleep();
    x1_test_data = EndouAlign(x1_WorkEnd, 16);
    x1_WorkEnd = x1_test_data + x1_xglCdReadFile(x1_reLoadTestFloorPath, x1_test_data, 0, 0);
    if (reload_test_set == 0)
        reload_test_set = x1_texture_set_open(x1_reLoadTestFloorPath);

    while ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U) {
        x1_xglFontDebugPrintf(0, 0, x1_reLoadTestLabel);
        x1_xglFontPrint(0x40, 0x28, 0x00ffffff, x1_kanjiTestText);
        x1_xglFontPrintExtFunc(0x01ffffffU, e_test, 0);
        x1_xglFontPrint(0x40, 0x48, 0x02ffffff, x1_kanjiTestText);
        x1_xglSleep();
    }
}

/*
 * CD event callback: copies a looked-up file name, stores a scaled file size,
 * sleeps while progress events arrive, and stops on a not-found or read error.
 */
static void endCallback(int result, int amount) {
    switch (result) {
    case CD_EVENT_LOOKUP: {
        /* The original received the name's address in amount. */
        const char *source = x1_xglCdLookupName();
        char *destination = fname_67;
        if (source == 0)
            source = "";
        do {
            *destination = *source++;
        } while (((unsigned int)*destination++ << 24) != 0);
        break;
    }
    case CD_EVENT_SIZE: size_68 = x1_I2F(amount) * progress_percent; break;
    case CD_EVENT_PROGRESS:
    case CD_EVENT_PROGRESS_ASYNC:
        if (result != CD_EVENT_PROGRESS_ASYNC)
            x1_xglSleep();
        break;
    case CD_EVENT_NOT_FOUND: {
        for (;;) {
            x1_xglFontDebugPrintf(8, 216, not_found_format, fname_67);
            x1_xglSleep();
        }
    }
    case CD_EVENT_READ_ERROR: {
        for (;;) {
            x1_xglFontDebugPrintf(8, 216, read_error_format, fname_67);
            x1_xglSleep();
        }
    }
    case CD_EVENT_DONE: break;
    default: break;
    }
}

/*
 * File load test: reads the menu file through the CD callback, then draws the
 * test texture until the exit chord is held.
 *
 * The original uploaded the file's texture (the 0x4002 quadwords after its 0x30-byte header)
 * to block 0x3C00, 512 wide in 32-bit words, 1024 by 128 (eNumberTexEnv_69), and drew a
 * sprite with texture coordinates in texels and blending (PRIM 0x156, ALPHA 0x44, TEST
 * 0x50000 "greater or equal", TestEnv_70): the texels (256, 0) to (512, 256) of TEX0
 * 0x2000000669343C00 (8-bit indices at block 0x3C00 1024 wide, 1024 by 512, through the
 * palette at x_71 + 0xF0000) at (0x7FF8, 0x7FF8) to (0x8FF8, 0x8DF8), depth 0x40000000,
 * color 0x80. The port takes the picture from the twin of the file.
 *
 * The port's file layer reports a missing file by its return value and sends no event for
 * it, so the test hands its callback the not-found event itself, as the original's reader
 * did. data\endou\menu00.xtx is not on the retail disc: the screen then shows NotFound for
 * good, as in the original.
 */
void x1_FileLoadTest(void) {
    CdCompletionCallback *previous_callback;
    unsigned int pad_mask;
    X1TextureSet *set;

    x1_xglRenderClearFrame();
    x1_xglSleep();
    files.buffer = EndouAlign(x1_WorkEnd, 128);
    x1_WorkEnd = files.buffer + ENDOU_FILE_LOAD_BUFFER_SIZE;
    previous_callback = x1_xglCdSetCallback(endCallback);
    if (x1_xglCdReadFile(x1_fileLoadTestMenuPath, files.buffer, 0, 0) < 0) {
        if (fname_67[0] == 0)
            snprintf(fname_67, sizeof(fname_67), "%s", x1_fileLoadTestMenuPath);
        endCallback(CD_EVENT_NOT_FOUND, 0);
    }
    files.state = 1U;
    pad_mask = ENDOU_EXIT_CHORD_U;
    set = x1_texture_set_open(x1_fileLoadTestMenuPath);

    if ((PAD1.button_state & pad_mask) != pad_mask)
        do {
            x1_xglFontDebugPrintf(0, 0, x1_fileLoadTestLabel);
            if (files.state == 1) {
                EndouTextureSprite sprite;

                x1_xglFontDebugHex(0, 0x20, x_71, 5);
                if ((PAD1.repeated & PAD_RIGHT) != 0) {
                    x_71 += 0x100;
                }
                if ((PAD1.repeated & PAD_LEFT) != 0) {
                    x_71 -= 0x100;
                }
                memset(&sprite, 0, sizeof(sprite));
                sprite.image = x1_texture_set_image_palette(set, 0, 16, X1_TEXTURE_FORMAT_INDEX_8,
                                                            (unsigned int)x_71 >> ENDOU_VRAM_BLOCK_SHIFT, &sprite.width,
                                                            &sprite.height);
                if (sprite.image != 0 && sprite.width > 0 && sprite.height > 0) {
                    sprite.x0 = 0x7FF8;
                    sprite.y0 = 0x7FF8;
                    sprite.x1 = 0x8FF8;
                    sprite.y1 = 0x8DF8;
                    sprite.s0 = 256.0f / (float)sprite.width;
                    sprite.s1 = 512.0f / (float)sprite.width;
                    sprite.t1 = 256.0f / (float)sprite.height;
                    sprite.z = 0x40000000;
                    sprite.blend = 1;
                    EndouTextureSpriteDraw(x1_frame_current(), &sprite);
                }
            }
            x1_xglSleep();
        } while ((PAD1.button_state & pad_mask) != pad_mask);
    x1_texture_set_close(set);
    x1_xglCdSetCallback(previous_callback);
}

/*
 * JPEG test: saves a thumbnail into the source buffer, decodes it, and shows
 * the image until the exit chord is held.
 */
void x1_JpegTest(void) {
    JpegTestDisplay display;
    JpegDecodeControl request;
    u8 *source_buffer;
    u8 *destination_buffer;

    source_buffer = EndouAlign(x1_WorkEnd, 128);
    x1_WorkEnd = source_buffer + ENDOU_JPEG_BUFFER_SIZE;
    memset(source_buffer, 0, ENDOU_JPEG_BUFFER_SIZE);

    destination_buffer = EndouAlign(x1_WorkEnd, 128);
    x1_WorkEnd = destination_buffer + ENDOU_JPEG_BUFFER_SIZE;
    memset(destination_buffer, 0, ENDOU_JPEG_BUFFER_SIZE);

    x1_GameSnapShotSaveThumbnail(100, source_buffer);

    /* No size limits: the decoder takes the picture's own size. */
    memset(&request, 0, sizeof(request));
    request.source = source_buffer;
    request.destination = destination_buffer;
    x1_xglJpegDecode(&request);

    display.x = 100;
    display.y = 100;
    display.depth = 0x00ffffffU;
    display.alpha = -0x80;
    display.blue = -0x80;
    display.green = -0x80;
    display.red = -0x80;
    display.image_data = destination_buffer;

    while ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U) {
        x1_xglFontDebugPrintf(0, 0, x1_jpegTestLabel);
        x1_endPrintExtFunc(0, END_PRINT_CMD_THUMBNAIL, &display);
        x1_xglSleep();
    }
}

/*
 * UML test: reads the UML test file, converts its backslash-coded fields into
 * text, and shows the result until the exit chord is held.
 */
void x1_UmlTest(void) {
    unsigned int source_byte;
    x1_u64 character;
    unsigned char *file_buffer;
    const char *text;
    unsigned char *output;
    unsigned char *read_buffer;
    const char *file_name;

    x1_xglRenderClearFrame();
    x1_xglSleep();
    /* The original rounded with ^ 127 after + 127, which keeps the low bits of an address that
     * was not aligned: WorkEnd is kept 128-aligned by the code before, so this is a rounding up. */
    file_buffer = EndouAlign(x1_WorkEnd, 128);
    x1_WorkEnd = file_buffer + ENDOU_UML_BUFFER_SIZE;
    buffer_72 = file_buffer;
    memset(file_buffer, 0, ENDOU_UML_CLEAR_SIZE);
    file_name = x1_umlTestFilePath;
    read_buffer = file_buffer;
    x1_xglCdReadFile(file_name, read_buffer, 0, 0);
    output = (unsigned char *)mm_73;
    text = (const char *)buffer_72;
    source_byte = (unsigned char)*text;
    goto test_character;
    do {
        character &= 0xffUL;
        if (character == '\\') {
            unsigned char x1_digits[16];
            unsigned char value;
            int digit_count;
            int place;
            int index;
            int trailing_index;
            unsigned char trailing_count;
            unsigned char trailing_fields;
            unsigned char trailing_value;

            ++text;
            source_byte = (unsigned char)*text;
            if (source_byte == 't') {
                text += 2;
                digit_count = 0;
                value = 0;
                while ((unsigned char)((unsigned char)*text - '0') < 10) {
                    x1_digits[digit_count++] = (unsigned char)*text++ - '0';
                }
                place = 1;
                for (index = 0; index < digit_count - 1; ++index)
                    place *= 10;
                for (index = 0; index < digit_count; ++index) {
                    value += x1_digits[index] * place;
                    place /= 10;
                }
                *output++ = value;
                ++text;
                *output++ = '\t';
                trailing_fields = 2;
                trailing_count = 0;
                for (; trailing_fields != 0; --trailing_fields) {
                    while ((unsigned char)((unsigned char)*text - '0') < 10) {
                        x1_digits[trailing_count] = (unsigned char)*text - '0';
                        ++trailing_count;
                        ++text;
                    }
                    place = 1;
                    for (trailing_index = 0; trailing_index < trailing_count - 1; ++trailing_index)
                        place *= 10;
                    trailing_value = 0;
                    for (trailing_index = 0; trailing_index < trailing_count; ++trailing_index) {
                        trailing_value += x1_digits[trailing_index] * place;
                        place /= 10;
                    }
                    ++text;
                }
                source_byte = (unsigned char)*text;
            }
        } else {
            *output = source_byte;
            ++output;
            ++text;
            source_byte = (unsigned char)*text;
        }
    test_character:
        character = source_byte;
    } while (character != 0);
    *output = 0;
    while ((PAD1.button_state & ENDOU_EXIT_CHORD_U) != ENDOU_EXIT_CHORD_U) {
        x1_xglFontDebugPrintf(0, 0, x1_umlTestLabel);
        x1_xglFontPrint(0, 64, 0x00fffff0, x1_umlTestColorControl);
        x1_xglFontPrint(0, 64, 0x00ffffff, mm_73);
        x1_xglSleep();
    }
}

/*
 * Party debug page: moves the roster cursor, toggles the take-AGWS flag of the
 * selected member on Circle, and draws the roster.
 */
void x1_PauseMenuPagePartyDebugTakeAgws(void) {
    int i;

    switch (PAD1.repeated) {
    case PAD_LEFT: Select_74 -= 1; break;
    case PAD_RIGHT: Select_74 += 1; break;
    case PAD_UP: Select_74 -= 2; break;
    case PAD_DOWN: Select_74 += 2; break;
    default: break;
    }

    if (Select_74 < 0) {
        Select_74 += PARTY_DEBUG_ROSTER_COUNT;
    }
    Select_74 %= PARTY_DEBUG_ROSTER_COUNT;

    if (PAD1.pressed & PAD_CIRCLE) {
        if (x1_PartyTakeAgwsCheck(Select_74 + PARTY_DEBUG_AGWS_FIRST_ID) != 0) {
            x1_PartyTakeAgwsOff(Select_74 + PARTY_DEBUG_AGWS_FIRST_ID);
        } else {
            x1_PartyTakeAgwsOn(Select_74 + PARTY_DEBUG_AGWS_FIRST_ID);
        }
    }

    x1_xglFontDebugPrintf(8, 0x20, x1_takeAgwsHeadingLabel);
    x1_xglFontDebugPrintf((Select_74 % 2) * 0x80 + 8, (Select_74 / 2) * 0x10 + 0x30, x1_menuCursorText);
    for (i = 0; i < PARTY_DEBUG_ROSTER_COUNT; i++) {
        x1_xglFontDebugPrintf((i % 2) * 0x80 + 0x10, (i / 2) * 0x10 + 0x30,
                           x1_MenuCharNameGet(i + PARTY_DEBUG_AGWS_FIRST_ID));
        x1_xglFontDebugPrintf((i % 2) * 0x80 + 0x68, (i / 2) * 0x10 + 0x30,
                           text00_75[x1_PartyTakeAgwsCheck(i + PARTY_DEBUG_AGWS_FIRST_ID)]);
    }
    x1_xglFontDebugPrintf(8, 0xc0, x1_takeAgwsControlsLabel);
}

/*
 * Party debug page: moves the roster cursor, toggles the locked-party flag of
 * the selected member on Circle, and draws the roster.
 */
void x1_PauseMenuPagePartyDebugLockParty(void) {
    int i;

    switch (PAD1.repeated) {
    case PAD_LEFT: Select_76 -= 1; break;
    case PAD_RIGHT: Select_76 += 1; break;
    case PAD_UP: Select_76 -= 2; break;
    case PAD_DOWN: Select_76 += 2; break;
    default: break;
    }

    if (Select_76 < 0) {
        Select_76 += PARTY_DEBUG_ROSTER_COUNT;
    }
    Select_76 %= PARTY_DEBUG_ROSTER_COUNT;

    if (PAD1.pressed & PAD_CIRCLE) {
        if (x1_PartyLockPartyCheck(Select_76 + 1) != 0) {
            x1_PartyLockPartyOff(Select_76 + 1);
        } else {
            x1_PartyLockPartyOn(Select_76 + 1);
        }
    }

    x1_xglFontDebugPrintf(8, 0x20, x1_lockPartyHeadingLabel);
    x1_xglFontDebugPrintf((Select_76 % 2) * 0x80 + 8, (Select_76 / 2) * 0x10 + 0x30, x1_menuCursorText);
    for (i = 0; i < PARTY_DEBUG_ROSTER_COUNT; i++) {
        x1_xglFontDebugPrintf((i % 2) * 0x80 + 0x10, (i / 2) * 0x10 + 0x30, x1_MenuCharNameGet(i + 1));
        x1_xglFontDebugPrintf((i % 2) * 0x80 + 0x58, (i / 2) * 0x10 + 0x30, text00_77[x1_PartyLockPartyCheck(i + 1)]);
    }
    x1_xglFontDebugPrintf(8, 0xc0, x1_toggleControlsLabel);
}

/*
 * Party debug page: moves the roster cursor, toggles the out-friend flag of the
 * selected member on Circle, and draws the roster.
 */
void x1_PauseMenuPagePartyDebugOutFriend(void) {
    int i;

    switch (PAD1.repeated) {
    case PAD_LEFT: Select_78 -= 1; break;
    case PAD_RIGHT: Select_78 += 1; break;
    case PAD_UP: Select_78 -= 2; break;
    case PAD_DOWN: Select_78 += 2; break;
    default: break;
    }

    if (Select_78 < 0) {
        Select_78 += PARTY_DEBUG_ROSTER_COUNT;
    }
    Select_78 %= PARTY_DEBUG_ROSTER_COUNT;

    if (PAD1.pressed & PAD_CIRCLE) {
        if (x1_PartyOutFriendCheck(Select_78 + 1) != 0) {
            x1_PartyOutFriendOff(Select_78 + 1);
        } else {
            x1_PartyOutFriendOn(Select_78 + 1);
        }
    }

    x1_xglFontDebugPrintf(8, 0x20, x1_outFriendHeadingLabel);
    x1_xglFontDebugPrintf((Select_78 % 2) * 0x80 + 8, (Select_78 / 2) * 0x10 + 0x30, x1_menuCursorText);
    for (i = 0; i < PARTY_DEBUG_ROSTER_COUNT; i++) {
        x1_xglFontDebugPrintf((i % 2) * 0x80 + 0x10, (i / 2) * 0x10 + 0x30, x1_MenuCharNameGet(i + 1));
        x1_xglFontDebugPrintf((i % 2) * 0x80 + 0x58, (i / 2) * 0x10 + 0x30, text00_79[x1_PartyOutFriendCheck(i + 1)]);
    }
    x1_xglFontDebugPrintf(8, 0xc0, x1_toggleControlsLabel);
}

/*
 * Party debug page: moves the roster cursor, toggles the friend flag of the
 * selected member on Circle, and draws the roster.
 */
void x1_PauseMenuPagePartyDebugFriend(void) {
    int i;

    switch (PAD1.repeated) {
    case PAD_LEFT: Select_80 -= 1; break;
    case PAD_RIGHT: Select_80 += 1; break;
    case PAD_UP: Select_80 -= 2; break;
    case PAD_DOWN: Select_80 += 2; break;
    default: break;
    }

    if (Select_80 < 0) {
        Select_80 += PARTY_DEBUG_FRIEND_COUNT;
    }
    Select_80 %= PARTY_DEBUG_FRIEND_COUNT;

    if (PAD1.pressed & PAD_CIRCLE) {
        if (x1_PartyFriendCheck(Select_80 + 1) != 0) {
            x1_PartyFriendOff(Select_80 + 1);
        } else {
            x1_PartyFriendOn(Select_80 + 1);
        }
    }

    x1_xglFontDebugPrintf(8, 0x20, x1_friendHeadingLabel);
    x1_xglFontDebugPrintf((Select_80 % 2) * 0x80 + 8, (Select_80 / 2) * 0x10 + 0x30, x1_menuCursorText);
    for (i = 0; i < PARTY_DEBUG_FRIEND_COUNT; i++) {
        x1_xglFontDebugPrintf((i % 2) * 0x80 + 0x10, (i / 2) * 0x10 + 0x30, x1_MenuCharNameGet(i + 1));
        x1_xglFontDebugPrintf((i % 2) * 0x80 + 0x58, (i / 2) * 0x10 + 0x30, text00_81[x1_PartyFriendCheck(i + 1)]);
    }
    x1_xglFontDebugPrintf(8, 0xc0, x1_friendControlsLabel);
}

/*
 * Party debug page: Up/Down selects a battle member row, and Left/Right
 * changes the character or attack position of that row.
 */
void x1_PauseMenuPagePartyDebugAttacker(void) {
    PartyDataPrefix *party;
    int character;
    int position;
    int i;

    if (PAD1.repeated & PAD_UP) {
        if (Select_82 == 0) {
            Select_82 = PARTY_DEBUG_ATTACKER_ROW_LAST;
        } else {
            Select_82 -= 1;
        }
    }
    if (PAD1.repeated & PAD_DOWN) {
        if (Select_82 == PARTY_DEBUG_ATTACKER_ROW_LAST) {
            Select_82 = 0;
        } else {
            Select_82 += 1;
        }
    }

    if (Select_82 < PARTY_DEBUG_ATTACK_SLOT_COUNT) {
        party = x1_PartyDataGet();
        character = party->attack_slots[Select_82].party_id;
        if (PAD1.repeated & PAD_LEFT) {
            character = (character != 0) ? character - 1 : PARTY_DEBUG_ID_MAX;
        }
        if (PAD1.repeated & PAD_RIGHT) {
            character = (character != PARTY_DEBUG_ID_MAX) ? character + 1 : 0;
        }
        party = x1_PartyDataGet();
        party->attack_slots[Select_82].party_id = character;
    } else {
        party = x1_PartyDataGet();
        position = party->attack_slots[Select_82 - PARTY_DEBUG_ATTACK_SLOT_COUNT].attack_position;
        if (PAD1.repeated & PAD_LEFT) {
            position = (position != 0) ? position - 1 : PARTY_DEBUG_ATTACK_POSITION_MAX;
        }
        if (PAD1.repeated & PAD_RIGHT) {
            position = (position != PARTY_DEBUG_ATTACK_POSITION_MAX) ? position + 1 : 0;
        }
        party = x1_PartyDataGet();
        party->attack_slots[Select_82 - PARTY_DEBUG_ATTACK_SLOT_COUNT].attack_position = position;
    }

    party = x1_PartyDataGet();
    x1_xglFontDebugPrintf(8, 0x20, x1_attackerHeadingLabel);
    x1_xglFontDebugPrintf(8, Select_82 * 0x10 + 0x30, x1_menuCursorText);
    for (i = 0; i < PARTY_DEBUG_ATTACK_SLOT_COUNT; i++) {
        x1_xglFontDebugPrintf(0x10, i * 0x10 + 0x30, text01_84[i]);
        x1_xglFontDebugPrintf(0x30, i * 0x10 + 0x30, text02_85[0]);
        x1_xglFontDebugPrintf(0x70, i * 0x10 + 0x30, x1_MenuCharNameGet(party->attack_slots[i].party_id));
    }
    for (i = 0; i < PARTY_DEBUG_ATTACK_SLOT_COUNT; i++) {
        x1_xglFontDebugPrintf(0x10, i * 0x10 + 0x60, text01_84[i]);
        x1_xglFontDebugPrintf(0x30, i * 0x10 + 0x60, text02_85[1]);
        x1_xglFontDebugPrintf(0x70, i * 0x10 + 0x60, text00_83[party->attack_slots[i].attack_position]);
    }
    x1_xglFontDebugPrintf(8, 0xc0, x1_attackerControlsLabel);
}

/*
 * Party debug menu: Square moves to the next page, then runs the current page.
 */
void x1_PauseMenuPagePartyDebug(void) {
    x1_xglFontDebugPrintf(8, 0x10, x1_partyDebugTitleLabel);
    x1_xglFontDebugPrintf(8, 0xb0, x1_partyDebugToggleLabel);

    if (PAD1.repeated & PAD_SQUARE) {
        if (TopMode_86 == PARTY_DEBUG_PAGE_TAKE_AGWS) {
            TopMode_86 = PARTY_DEBUG_PAGE_FRIEND;
        } else {
            TopMode_86 += 1;
        }
    }

    switch (TopMode_86) {
    case PARTY_DEBUG_PAGE_FRIEND: x1_PauseMenuPagePartyDebugFriend(); return;
    case PARTY_DEBUG_PAGE_ATTACKER: x1_PauseMenuPagePartyDebugAttacker(); return;
    case PARTY_DEBUG_PAGE_OUT_FRIEND: x1_PauseMenuPagePartyDebugOutFriend(); return;
    case PARTY_DEBUG_PAGE_LOCK_PARTY: x1_PauseMenuPagePartyDebugLockParty(); return;
    case PARTY_DEBUG_PAGE_TAKE_AGWS: x1_PauseMenuPagePartyDebugTakeAgws(); break;
    }
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
/* JP: 清算画面テスト  △
 * EN: Settlement screen test  Triangle */
const char x1_settlementScreenTestLabel[24] =
    "\013\300\266\273\273\262\350\314\314\245\306\245\271\245\310\241\241\241\241\242\244";

/* JP: テキスト　□
 * EN: Text  Square */
const char x1_textTestSquareLabel[16] = "\013\245\306\245\255\245\271\245\310\241\241\242\242";

/* JP: メッセージテスト　×
 * EN: Message test  X */
const char x1_messageTestCrossLabel[24] =
    "\013\245\341\245\303\245\273\241\274\245\270\245\306\245\271\245\310\241\241\241\337";

/* JP: いろいろテスト  ○
 * EN: Misc test  Circle */
const char x1_miscTestCircleLabel[24] =
    "\013\244\244\244\355\244\244\244\355\245\306\245\271\245\310\241\241\241\241\241\373";

/* JP: モデルテスト  Ｌ１
 * EN: Model test  L1 */
const char x1_modelTestL1Label[24] =
    "\013\245\342\245\307\245\353\245\306\245\271\245\310\241\241\241\241\243\314\243\261";

/* JP: ロードテスト  Ｌ２
 * EN: Load test  L2 */
const char x1_loadTestL2Label[24] = "\013\245\355\241\274\245\311\245\306\245\271\245\310\241\241\241\241\243\314\243\262";

/* JP: テクスチャテストＲ１
 * EN: Texture test R1 */
const char x1_textureTestR1Label[24] =
    "\013\245\306\245\257\245\271\245\301\245\343\245\306\245\271\245\310\243\322\243\261";

/* JP: ＪＰＥＧテスト　Ｒ２
 * EN: JPEG test  R2 */
const char x1_jpegTestR2Label[24] = "\013\243\312\243\320\243\305\243\307\245\306\245\271\245\310\241\241\243\322\243\262";

/* JP: バトルウィンドー　↑
 * EN: Battle window  Up */
const char x1_battleWindowTestUpLabel[24] =
    "\013\245\320\245\310\245\353\245\246\245\243\245\363\245\311\241\274\241\241\242\254";

/* JP: セーブテスト  ↓
 * EN: Save test  Down */
const char x1_saveTestDownLabel[24] =
    "\013\245\273\241\274\245\326\245\306\245\271\245\310\241\241\241\241\241\241\242\255";

/* JP: モデルテスト  →
 * EN: Model test  Right */
const char x1_modelTestRightLabel[24] =
    "\013\245\342\245\307\245\353\245\306\245\271\245\310\241\241\241\241\241\241\242\252";

/* JP: ショップテスト  ←
 * EN: Shop test  Left */
const char x1_shopTestLeftLabel[24] =
    "\013\245\267\245\347\245\303\245\327\245\306\245\271\245\310\241\241\241\241\242\253";

/* JP: テキストテスト
 * EN: Text test */
const char x1_textTestLabel[16] = "\013\245\306\245\255\245\271\245\310\245\306\245\271\245\310";

const char x1_shopDataPath[32] = "data\\endou\\shop\\shopdata.bin";

/* JP: ショップテスト
 * EN: Shop test */
const char x1_shopTestLabel[16] = "\013\245\267\245\347\245\303\245\327\245\306\245\271\245\310";

/* JP: ナンバーチェンジ　↑↓
 * EN: Number change  Up/Down */
const char x1_shopNumberChangeLabel[24] =
    "\013\245\312\245\363\245\320\241\274\245\301\245\247\245\363\245\270\241\241\242\254\242\255";

/* JP: 実行　○  終了　×
 * EN: Run Circle  Quit X */
const char x1_shopRunQuitLabel[24] =
    "\013\274\302\271\324\241\241\241\373\241\241\241\241\275\252\316\273\241\241\241\337";

/* Text: {reset}ShopNo = %2d */
const char x1_shopNoFormat[24] = "\013ShopNo = %2d";

const EndouTestLighting x1_modelTestLighting = {
    .ambient = {0.3f, 0.3f, 0.3f, 1.0f},
    .parallel_intensity = {{0.6f, 0.6f, 0.6f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}},
    .direction = {{.x = 0.0f, .y = 0.0f, .z = 1.0f, .w = 1.0f},
                  {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 1.0f},
                  {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 1.0f}}};

const char x1_modelTestMotionName[32] = "newd\\motion\\chaos_cf.fpk";

const DoublewordAlignedVector4 x1_modelTestQuadWordTable[4] = {
    {-0.5f, 0.1f, 0.0f, 1.0f},
    {-0.5f, -0.1f, 0.0f, 1.0f},
    {0.5f, 0.1f, 0.0f, 1.0f},
    {0.5f, -0.1f, 0.0f, 1.0f},
};

/* JP: もでるてすと
 * EN: Model test */
const char x1_modelTestHiraganaText[16] = "\244\342\244\307\244\353\244\306\244\271\244\310";

/* JP: モデルてすと
 * EN: Model test */
const char x1_modelTestKatakanaHiraganaText[16] = "\245\342\245\307\245\353\244\306\244\271\244\310";

/* JP: もでるテスト
 * EN: Model test */
const char x1_modelTestHiraganaKatakanaText[16] = "\244\342\244\307\244\353\245\306\245\271\245\310";

/* JP: モデルテスト
 * EN: Model test */
const char x1_modelTestKatakanaText[16] = "\245\342\245\307\245\353\245\306\245\271\245\310";

/* JP: バトルウィンドーテスト
 * EN: Battle window test */
const char x1_battleWindowTestLabel[24] =
    "\013\245\320\245\310\245\353\245\246\245\243\245\363\245\311\241\274\245\306\245\271\245\310";

/* JP: Ｅコンドルパサー
 * EN: E. Condor Pasa */
const char x1_condorPasaName[24] = "\243\305\245\263\245\363\245\311\245\353\245\321\245\265\241\274";

/* JP: 誘惑 / 誘惑誘惑
 * EN: Temptation / Temptation temptation */
const char x1_temptationMessageText[16] = "\315\266\317\307\n\315\266\317\307\315\266\317\307";

/* JP: スロウ / data\endou\bustup.xtx
 * EN: Slow / data\endou\bustup.xtx */
const char x1_slowMessageText[40] =
    "\241\241\245\271\245\355\245\246\n\000\000\000\000\000\000\000data\\endou\\bustup.xtx";

/* JP: いろいろテスト
 * EN: Misc test */
const char x1_eNumberTestLabel[16] = "\013\244\244\244\355\244\244\244\355\245\306\245\271\245\310";

/* JP: メッセージテスト
 * EN: Message test */
const char x1_eMessageTestLabel[24] = "\013\245\341\245\303\245\273\241\274\245\270\245\306\245\271\245\310";

const char x1_textureTestNewdMenuPath[24] = "newd\\endou\\menu01.xtx";

const char x1_textureTestDataMenuPath[24] = "data\\endou\\menu01.xtx";

/* JP: テクスチャーテスト
 * EN: Texture test */
const char x1_textureTestLabel[24] = "\013\245\306\245\257\245\271\245\301\245\343\241\274\245\306\245\271\245\310";

/* JP: Ｕ．Ｍ．Ｎ．ＭａｉｌＤｉｓｐ
 * EN: U.M.N. MailDisp */
const char x1_umnMailDispTestLabel[32] = "\013\243\325\241\245\243\315\241\245\243\316\241\245\243\315\243\341\243\351\243"
                                      "\354\243\304\243\351\243\363\243\360";

const char x1_reLoadTestFloorPath[24] = "data\\endou\\floor.xtx";

/* JP: リロードテスト
 * EN: Reload test */
const char x1_reLoadTestLabel[16] = "\013\245\352\245\355\241\274\245\311\245\306\245\271\245\310";

/* JP: 漢字のテスト０１２３ＡＢＣＤ
 * EN: Kanji test 0123ABCD */
const char x1_kanjiTestText[32] =
    "\264\301\273\372\244\316\245\306\245\271\245\310\243\260\243\261\243\262\243\263\243\301\243\302\243\303\243\304";

const char x1_fileLoadTestMenuPath[24] = "data\\endou\\menu00.xtx";

/* JP: ロードテスト
 * EN: Load test */
const char x1_fileLoadTestLabel[16] = "\013\245\355\241\274\245\311\245\306\245\271\245\310";

/* JP: ＪＰＥＧテスト
 * EN: JPEG test */
const char x1_jpegTestLabel[16] = "\013\243\312\243\320\243\305\243\307\245\306\245\271\245\310";

const char x1_umlTestFilePath[24] = "data\\endou\\test00.txt";

/* JP: ＵＭＬテスト
 * EN: UML test */
const char x1_umlTestLabel[16] = "\013\243\325\243\315\243\314\245\306\245\271\245\310";

/* Text: {effect 0}{line height 12}{color #AD0000} */
const char x1_umlTestColorControl[16] = "\r\000\025\002\001\014\014\255";

/* JP: ー　ＡＧＷＳ設定　ー
 * EN: - AGWS settings - */
const char x1_takeAgwsHeadingLabel[24] =
    "\241\274\241\241\243\301\243\307\243\327\243\323\300\337\304\352\241\241\241\274";

/* JP: 十字キー：カーソル移動  ○：あり／なし
 * EN: D-pad: move cursor  Circle: yes/no */
const char x1_takeAgwsControlsLabel[48] =
    "\275\275\273\372\245\255\241\274\241\247\245\253\241\274\245\275\245\353\260\334\306\260\241\241\241\241\241\241"
    "\241\373\241\247\244\242\244\352\241\277\244\312\244\267";

/* JP: ー　ロックパーティー設定　ー
 * EN: - Locked party settings - */
const char x1_lockPartyHeadingLabel[32] =
    "\241\274\241\241\245\355\245\303\245\257\245\321\241\274\245\306\245\243\241\274\300\337\304\352\241\241\241\274";

/* JP: 十字キー：カーソル移動  ○：オン／オフ
 * EN: D-pad: move cursor  Circle: on/off */
const char x1_toggleControlsLabel[48] =
    "\275\275\273\372\245\255\241\274\241\247\245\253\241\274\245\275\245\353\260\334\306\260\241\241\241\241\241\241"
    "\241\373\241\247\245\252\245\363\241\277\245\252\245\325";

/* JP: ー　アウトフレンド設定　ー
 * EN: - Out-friend settings - */
const char x1_outFriendHeadingLabel[32] =
    "\241\274\241\241\245\242\245\246\245\310\245\325\245\354\245\363\245\311\300\337\304\352\241\241\241\274";

/* JP: ー　フレンド設定　ー
 * EN: - Friend settings - */
const char x1_friendHeadingLabel[24] = "\241\274\241\241\245\325\245\354\245\363\245\311\300\337\304\352\241\241\241\274";

/* JP: 十字キー：カーソル移動  ○：いる／いない
 * EN: D-pad: move cursor  Circle: present/absent */
const char x1_friendControlsLabel[48] =
    "\275\275\273\372\245\255\241\274\241\247\245\253\241\274\245\275\245\353\260\334\306\260\241\241\241\241\241\241"
    "\241\373\241\247\244\244\244\353\241\277\244\244\244\312\244\244";

/* JP: ＮＵＬＬ
 * EN: NULL */
const char x1_nullText[16] = "\243\316\243\325\243\314\243\314";

/* JP: ポジション
 * EN: Position */
const char x1_positionText[16] = "\245\335\245\270\245\267\245\347\245\363";

/* JP: ー　バトルメンバー設定　ー
 * EN: - Battle member settings - */
const char x1_attackerHeadingLabel[32] =
    "\241\274\241\241\245\320\245\310\245\353\245\341\245\363\245\320\241\274\300\337\304\352\241\241\241\274";

/* JP: ↑↓：カーソル移動　←→：キャラ／ポジション変更
 * EN: Up/Down: move cursor  Left/Right: change character/position */
const char x1_attackerControlsLabel[56] =
    "\242\254\242\255\241\247\245\253\241\274\245\275\245\353\260\334\306\260\241\241\242\253\242\252\241\247\245\255"
    "\245\343\245\351\241\277\245\335\245\270\245\267\245\347\245\363\312\321\271\271";

/* JP: ＝＝　パーティーデバックメニュー　＝＝
 * EN: == Party debug menu == */
const char x1_partyDebugTitleLabel[40] = "\241\341\241\341\241\241\245\321\241\274\245\306\245\243\241\274\245\307\245\320"
                                      "\245\303\245\257\245\341\245\313\245\345\241\274\241\241\241\341\241\341";

/* JP: □：設定切り替え
 * EN: Square: toggle setting */
const char x1_partyDebugToggleLabel[32] = "\242\242\241\247\300\337\304\352\300\332\244\352\302\330\244\250";

/* JP: グランプリ
 * EN: Grand Prix */
const char x1_grandPrixText[16] = "\245\260\245\351\245\363\245\327\245\352";

/* JP: 有馬記念
 * EN: Arima Kinen */
const char x1_arimaKinenText[16] = "\315\255\307\317\265\255\307\260";

/* JP: ２歳牝馬チャンピオン
 * EN: 2-year-old fillies' champion */
const char x1_twoYearOldFilliesChampionText[24] =
    "\243\262\272\320\314\306\307\317\245\301\245\343\245\363\245\324\245\252\245\363";

/* JP: 阪神ＪＦ
 * EN: Hanshin Juvenile Fillies */
const char x1_hanshinJuvenileFilliesText[16] = "\272\345\277\300\243\312\243\306";

/* JP: 古馬王道　世界の壁
 * EN: Older horses' royal road: the world's wall */
const char x1_olderHorsesRoyalRoadText[24] = "\270\305\307\317\262\246\306\273\241\241\300\244\263\246\244\316\312\311";

/* JP: ジャパンカップ
 * EN: Japan Cup */
const char x1_japanCupText[16] = "\245\270\245\343\245\321\245\363\245\253\245\303\245\327";

/* JP: 秋のマイル王決定戦
 * EN: Autumn mile championship */
const char x1_autumnMileChampionshipText[24] = "\275\251\244\316\245\336\245\244\245\353\262\246\267\350\304\352\300\357";

/* JP: マイルＣＳ
 * EN: Mile Championship */
const char x1_mileChampionshipText[16] = "\245\336\245\244\245\353\243\303\243\323";

/* JP: 牝馬女王決定戦
 * EN: Fillies' and mares' championship */
const char x1_filliesMaresChampionshipText[16] = "\314\306\307\317\275\367\262\246\267\350\304\352\300\357";

/* JP: エリザベス女王杯
 * EN: Queen Elizabeth II Cup */
const char x1_queenElizabethIiCupText[24] = "\245\250\245\352\245\266\245\331\245\271\275\367\262\246\307\325";

/* JP: 古馬王道　魔の天皇賞
 * EN: Older horses' royal road: the cursed Tenno Sho */
const char x1_olderHorsesCursedTennoShoText[24] =
    "\270\305\307\317\262\246\306\273\241\241\313\342\244\316\305\267\271\304\276\336";

/* JP: 天皇賞（秋）
 * EN: Tenno Sho (Autumn) */
const char x1_tennoShoAutumnText[16] = "\305\267\271\304\276\336\241\312\275\251\241\313";

/* JP: 牡馬クラシック第三弾
 * EN: Third leg of the colts' classics */
const char x1_coltsClassicsThirdLegText[24] =
    "\262\264\307\317\245\257\245\351\245\267\245\303\245\257\302\350\273\260\303\306";

/* JP: 牝馬クラシック第三弾
 * EN: Third leg of the fillies' classics */
const char x1_filliesClassicsThirdLegText[24] =
    "\314\306\307\317\245\257\245\351\245\267\245\303\245\257\302\350\273\260\303\306";

/* JP: 秋の短距離王決定戦
 * EN: Autumn sprint championship */
const char x1_autumnSprintChampionshipText[24] =
    "\275\251\244\316\303\273\265\367\316\245\262\246\267\350\304\352\300\357";

/* JP: スプリンターズＳ
 * EN: Sprinters Stakes */
const char x1_sprintersStakesText[24] = "\245\271\245\327\245\352\245\363\245\277\241\274\245\272\243\323";

/* JP: 春のグランプリ
 * EN: Spring Grand Prix */
const char x1_springGrandPrixText[16] = "\275\325\244\316\245\260\245\351\245\363\245\327\245\352";

/* JP: 宝塚記念
 * EN: Takarazuka Kinen */
const char x1_takarazukaKinenText[16] = "\312\365\304\315\265\255\307\260";

/* JP: 春のマイル王決定戦
 * EN: Spring mile championship */
const char x1_springMileChampionshipText[24] = "\275\325\244\316\245\336\245\244\245\353\262\246\267\350\304\352\300\357";

/* JP: 安田記念
 * EN: Yasuda Kinen */
const char x1_yasudaKinenText[16] = "\260\302\305\304\265\255\307\260";

/* JP: 牡馬クラシック第二弾　東京優駿
 * EN: Second leg of the colts' classics: Tokyo Yushun */
const char x1_coltsClassicsSecondLegText[32] = "\262\264\307\317\245\257\245\351\245\267\245\303\245\257\302\350\306\363"
                                            "\303\306\241\241\305\354\265\376\315\245\275\331";

/* JP: 日本ダービー
 * EN: Japanese Derby */
const char x1_japaneseDerbyText[16] = "\306\374\313\334\245\300\241\274\245\323\241\274";

/* JP: 牝馬クラシック第二弾　牝馬優駿
 * EN: Second leg of the fillies' classics: Yushun Himba */
const char x1_filliesClassicsSecondLegText[32] = "\314\306\307\317\245\257\245\351\245\267\245\303\245\257\302\350\306\363"
                                              "\303\306\241\241\314\306\307\317\315\245\275\331";

/* JP: オークス
 * EN: Oaks */
const char x1_oaksText[16] = "\245\252\241\274\245\257\245\271";

/* JP: 外国産馬３歳マイル王決定戦
 * EN: Championship for foreign-bred 3-year-old milers */
const char x1_foreignBredMilersChampionshipText[32] =
    "\263\260\271\361\273\272\307\317\243\263\272\320\245\336\245\244\245\353\262\246\267\350\304\352\300\357";

/* JP: ＮＨＫマイルＣ
 * EN: NHK Mile Cup */
const char x1_nhkMileCupText[16] = "\243\316\243\310\243\313\245\336\245\244\245\353\243\303";

/* JP: 春の古馬長距離王決定戦
 * EN: Spring long-distance championship for older horses */
const char x1_springLongDistanceChampionshipText[24] =
    "\275\325\244\316\270\305\307\317\304\271\265\367\316\245\262\246\267\350\304\352\300\357";

/* JP: 天皇賞（春）
 * EN: Tenno Sho (Spring) */
const char x1_tennoShoSpringText[16] = "\305\267\271\304\276\336\241\312\275\325\241\313";

/* JP: 牡馬クラシック第一弾
 * EN: First leg of the colts' classics */
const char x1_coltsClassicsFirstLegText[24] =
    "\262\264\307\317\245\257\245\351\245\267\245\303\245\257\302\350\260\354\303\306";

/* JP: 牝馬クラシック第一弾
 * EN: First leg of the fillies' classics */
const char x1_filliesClassicsFirstLegText[24] =
    "\314\306\307\317\245\257\245\351\245\267\245\303\245\257\302\350\260\354\303\306";

/* JP: 春の短距離王決定戦
 * EN: Spring sprint championship */
const char x1_springSprintChampionshipText[24] =
    "\275\325\244\316\303\273\265\367\316\245\262\246\267\350\304\352\300\357";

/* JP: 高松宮記念
 * EN: Takamatsunomiya Kinen */
const char x1_takamatsunomiyaKinenText[16] = "\271\342\276\276\265\334\265\255\307\260";

/* JP: ダート王決定戦
 * EN: Dirt championship */
const char x1_dirtChampionshipText[16] = "\245\300\241\274\245\310\262\246\267\350\304\352\300\357";

/* JP: フェブラリーＳ
 * EN: February Stakes */
const char x1_februaryStakesText[16] = "\245\325\245\247\245\326\245\351\245\352\241\274\243\323";

const char x1_modelTestFpkName[152] = {
    110, 101, 119,  100, 92,   121, 97, 109, 97,   109, 111,  116, 111, 92, 102,  112, 107, 92, 97,   103, 48,   50,
    46,  102, 112,  107, 0,    0,   0,  0,   0,    0,   0,    0,   0,   0,  0,    0,   0,   0,  -51,  -52, 76,   62,
    -51, -52, 76,   62,  -51,  -52, 76, 62,  0,    0,   -128, 63,  0,   0,  0,    0,   0,   0,  0,    0,   0,    0,
    0,   0,   0,    0,   -128, 63,  0,  0,   0,    0,   0,    0,   0,   0,  0,    0,   0,   0,  0,    0,   -128, 63,
    0,   0,   0,    0,   0,    0,   0,  0,   0,    0,   0,    0,   0,   0,  -128, 63,  0,   0,  0,    0,   0,    0,
    0,   0,   0,    0,   -128, 63,  0,  0,   -128, 63,  0,    0,   0,   0,  0,    0,   0,   0,  0,    0,   0,    0,
    0,   0,   -128, 63,  0,    0,   0,  0,   0,    0,   0,    0,   0,   0,  0,    0,   0,   0,  -128, 63};

/* JP: スペシャルウィーク /  グラスワンダー / エルコンドルパサー
 * EN: Special Week / Grass Wonder / El Condor Pasa */
const char x1_horseNameListText[64] = "\r\002\n\245\271\245\332\245\267\245\343\245\353\245\246\245\243\241\274\245\257\n"
                                   "\014\200\000\000\245\260\245\351\245\271\245\357\245\363\245\300\241\274\n\245\250"
                                   "\245\353\245\263\245\363\245\311\245\353\245\321\245\265\241\274";

/* JP: ?あ / い / う / え / お
 * EN: A / I / U / E / O */
const char x1_vowelKanaListText[24] = "\r\002\031\001\014\?\000\000\244\242\n\244\244\n\244\246\n\244\250\n\244\252";

/* JP: 天皇賞春秋連覇 / スペシャルウィーク / グランプリ３連覇 / グラスワンダー / エルコンドルパサー / サンデーサイレンス
 * / 皐月賞 / 日本ダービー / 菊花賞 EN: Tenno Sho spring/autumn double / Special Week / Grand Prix triple / Grass Wonder
 * / El Condor Pasa / Sunday Silence / Satsuki Sho / Japanese Derby / Kikuka Sho */
const char x1_winningRaceListText[144] =
    "\r\002\014\037\037\037\305\267\271\304\276\336\275\325\275\251\317\242\307\306\n\245\271\245\332\245\267\245\343"
    "\245\353\245\246\245\243\241\274\245\257\n\245\260\245\351\245\363\245\327\245\352\243\263\317\242\307\306\n\245"
    "\260\245\351\245\271\245\357\245\363\245\300\241\274\n\245\250\245\353\245\263\245\363\245\311\245\353\245\321\245"
    "\265\241\274\n\245\265\245\363\245\307\241\274\245\265\245\244\245\354\245\363\245\271\n\273\251\267\356\276\336\n"
    "\306\374\313\334\245\300\241\274\245\323\241\274\n\265\306\262\326\276\336";

/* JP: ＰｌａｙＳｔａｔｉｏｎ２ /  ゼノサ 璽  /  ＭＥＭＯＲＹＣＡＲＤ /  差込口 ＭＥＭＯＲＹＣＡＲＤ /  差込口２
 * ハードディスク EN: PlayStation 2 / Xenosa(ga) (seal) / MEMORY CARD / slot MEMORY CARD / slot 2 Hard disk */
const char x1_deviceListText[144] =
    "\015\002\031\001\031\002\243\320\243\354\243\341\243\371\243\323\243\364\243\341\243\364\243\351\243\357\243\356"
    "\243\262\012\031\000\245\274\245\316\245\265\241"
    "\274\245\254\012\031\001\014\200\000\000\243\315\243\305\243\315\243\317\243\322\243\331\243\303\243\301\243\322"
    "\243\304\012\031\000\272\271\271\376\270\375\243"
    "\261\012\031\001\014\000\200\000\243\315\243\305\243\315\243\317\243\322\243\331\243\303\243\301\243\322\243\304"
    "\012\031\000\272\271\271\376\270\375\243\262\037"
    "\031\000\014\000\000\200\245\317\241\274\245\311\245\307\245\243\245\271\245\257\000\000\000";

unsigned char x1_modelTestColumnAlphaTable[8] = {0, 96, 128, 96, 0, 0, 0, 0};

unsigned char x1_modelTestRowAlphaTable[8] = {0, 96, 128, 128, 96, 0, 0, 0};

/* JP: 菊花賞
 * EN: Kikuka Sho */
const char x1_kikukaShoText[8] = "\265\306\262\326\276\336";
