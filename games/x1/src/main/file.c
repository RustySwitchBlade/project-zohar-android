#include "main/step_loop.h"
#include "common.h"
#include "main/e_battle_win_open.h"
#include "main/open_close_main.h"
#include "main/end_print.h"
#include "main/e_number_main.h"
#include "main/menu_1.h"
#include "shared.h"
#include "file.h"
#include "main/file.h"
#include "main/xgl_hdd.h"
#include "main/xgl_jpeg.h"
#include "main/menu_top_command_check.h"
#include "file.private.h"
#include "main/look_at_player.h"
#include "main/map_1.h"
#include "main/menu_para_pt_rate_get.h"
#include "main/xgl_mc.h"
#include "main/xgl_pad.h"
#include "main/xgl_font.h"
#include "main/xgl_sound.h"
#include "main/xgl_task.h"
#include "main/xgl_thread.h"
#include "main/window_tex_load.h"
#include "main/game_snap_shot.h"
#include "main/menu_system.h"
#include "quadword.h"
#include "tya_draw_gauge.h"
#include "main/tya_draw_gauge.h"
#include "x1_autosave.h"
#include "x1_field_screens.h"
#include "x1_frame.h"
#include "x1_picture.h"
#include "x1_save_picture.h"
#include "zohar/zlog.h"
#include "zohar/zr.h"
#include "zohar/zsv.h"
#include "x1_text.h"

/* FileWork->text_index / MenuFileMain's mode: what the menu was opened for. */
#define FILE_MODE_SAVE 0
#define FILE_MODE_LOAD 1

/*
 * The file menu's state machine (FileWork->state, set from FileWork->command).
 *
 * The port's card is the save store (main/xgl_mc.c): one formatted card in port 0 whose
 * free space never runs out, and an empty port 1. A save of 165 KB fits in each of the 99
 * slots, and the store does not change while the screen is open. So the screens of an
 * unformatted card (CARD_UNFORMATTED to FORMAT_FAILED), of a card without room
 * (NO_CARD_SPACE) and of a card taken out during the screen cannot be reached. The screens
 * of a device without saves (NO_SAVE_DATA) and of a failed read or write of the store
 * (ERROR_REQUEST_FAILED, ERROR_NO_CARD after a failed directory read, ERROR_CANNOT_ACCESS
 * after a failed slot read) are reached as on the console. The hard disk states are reached
 * through FileWork->use_hdd, which nothing sets, as in the original.
 *
 * The list of the two card slots is not shown: SELECT_DEVICE takes the card of port 0 at once
 * and closes the screen when a later state comes back to it. The messages name no card and no
 * console (games/x1/text/main.en.txt): the saves are files in a folder of the computer.
 */
enum FileMenuState {
    FILE_STATE_SELECT_DEVICE = 0x24, /* takes the save folder, or closes the screen on a way back */
    FILE_STATE_CHECK_DEVICE = 0x25,  /* free space and save directory */
    FILE_STATE_LOAD_SLOTS = 0x27,    /* read the save data of every existing slot */
    FILE_STATE_SLOT_LIST = 0x28,     /* browse the three-panel slot list */
    FILE_STATE_SLOT_REJECTED = 0x29, /* the chosen slot cannot be used */
    FILE_STATE_CONFIRM_SLOT = 0x2a,  /* yes/no for the chosen slot */
    FILE_STATE_SAVE_WRITE = 0x2c,
    FILE_STATE_SAVE_CREATE = 0x2d, /* create the save folder first */
    FILE_STATE_SAVE_DONE = 0x2e,
    FILE_STATE_LOAD_READ = 0x50,
    FILE_STATE_LOAD_DONE = 0x52,
    FILE_STATE_CARD_UNFORMATTED = 0x80,
    FILE_STATE_FORMAT_CONFIRM = 0x82,
    FILE_STATE_FORMAT = 0x84,
    FILE_STATE_FORMAT_DONE = 0x86,
    FILE_STATE_FORMAT_FAILED = 0x87,
    FILE_STATE_ERROR_REQUEST_FAILED = 0x90, /* "Save failed." / "Load failed." */
    FILE_STATE_ERROR_NO_CARD = 0x91,
    FILE_STATE_ERROR_CANNOT_ACCESS = 0x92,
    FILE_STATE_ERROR_HDD_TOO_MANY_SAVES = 0x94,
    FILE_STATE_ERROR_HDD_TOO_MANY_FOLDERS = 0x95,
    FILE_STATE_ERROR_HDD_NO_SPACE = 0x96,
    FILE_STATE_CANCEL_CONFIRM = 0xa0, /* "Cancel Save." / "Cancel load." */
    FILE_STATE_INSERT_CARD = 0xa1,
    FILE_STATE_NO_CARD_SPACE = 0xb0, /* not enough free blocks */
    FILE_STATE_NO_SAVE_DATA = 0xb8,
    FILE_STATE_CLOSING = 0xf0,
    FILE_STATE_DONE = 0xff /* ends the file menu */
};

/* FileObjectDataSystem->state[slot]: what a save slot holds. */
enum FileSlotState {
    FILE_SLOT_EXISTING = 1, /* a save exists */
    FILE_SLOT_NEW = 2,      /* empty, room for a new save */
    FILE_SLOT_FULL = 3,     /* empty, no room left */
    FILE_SLOT_CORRUPT = 4,
    FILE_SLOT_AUTO_NONE = 5 /* PORT: the autosave entry without an autosave yet */
};

/* Save slots and the placeholder entries after them in FileObjectData. */
#define FILE_SLOT_COUNT MC_SAVE_SLOT_COUNT
#define FILE_ENTRY_NEW_DATA 99  /* thumbnail shown for FILE_SLOT_NEW */
#define FILE_ENTRY_UNUSABLE 100 /* ... for FILE_SLOT_FULL */
#define FILE_ENTRY_CORRUPT 101  /* ... for FILE_SLOT_CORRUPT */
#define FILE_ENTRY_SNAPSHOT 102 /* the current game's snapshot */
/* PORT: the automatic save's slot (port/x1_autosave.c), shown first in the list before slot 1. Its
 * number stands for it where the screen keeps a slot: the selected and current slots, a panel's slot. */
#define FILE_ENTRY_AUTOSAVE 103
#define FILE_ENTRY_COUNT 104

/* The map whose saves are counted in unit_map_count; the load list refuses
 * such saves. Map names are two 33-byte lines. */
#define FILE_UNIT_MAP_NO 10
#define FILE_MAP_NAME_LINE_SIZE 33

/* MenuScenarioNoGet() above these values saves scenario rank 3 / 2. */
#define FILE_SCENARIO_RANK3_ABOVE 300
#define FILE_SCENARIO_RANK2_ABOVE 100

/* FileSaveRecord.version of the current save format. */
#define FILE_SAVE_VERSION 3

/* Save size per slot in kilobytes of free space. */
#define FILE_CARD_SAVE_KB 165
#define FILE_HDD_SAVE_KB 225

/* Thumbnails are 4 KB JPEGs of 128 by 112 pixels; decoded buffers are kept in an LRU cache
 * matching zgs_save_picture's shelf size so scrolling through slots avoids re-decoding. */
#define FILE_THUMBNAIL_SIZE X1_SAVE_THUMBNAIL_SIZE
#define FILE_THUMBNAIL_QUALITY 30
#define FILE_THUMBNAIL_WIDTH 128
#define FILE_THUMBNAIL_HEIGHT 112
#define FILE_JPEG_BUFFERS 32
#define FILE_JPEG_WINDOW 5

/* The card data image (data\carddata.new, the icon files of a save folder) and the
 * directory scan work. */
#define FILE_CARD_DATA_BUF_SIZE 0x12000
#define FILE_EXIST_CHECK_SIZE 0x2000

/* Party members stored per save, and the face icons a panel shows. */
#define FILE_PARTY_IDS_MAX 16
#define FILE_PARTY_FACES_MAX 6

/* PORT: the pieces of the autosave's age (FileThumbnailTab.note). */
#define FILE_AUTO_NOTE_PIECES 8

/* Slot panels: three visible plus one scrolling in. */
#define FILE_PANELS_VISIBLE 3
#define FILE_PANELS_MAX 4
#define FILE_PANEL_TOP 64
#define FILE_PANEL_PITCH 112
#define FILE_PANEL_X 16
/* The slot panels lie in the middle of the picture and slide in from the right and out to the left, so
 * the places where they wait are moved out by the extension of a wide picture. */
#define FILE_PANEL_OFFSCREEN_X (-512 - x1_frame_picture_extend())
#define FILE_PANEL_ENTER_X (528 + x1_frame_picture_extend())
#define FILE_SCROLL_SPEED 14
#define FILE_SCROLL_SPEED_FAST 28

/* tskFileData's own panel animation states (FileDataContext.state). */
enum FilePanelState {
    FILE_PANEL_HIDDEN = 0,
    FILE_PANEL_WAIT = 1,
    FILE_PANEL_OPEN = 10,
    FILE_PANEL_SLIDE_IN = 12,
    FILE_PANEL_SLIDE_OUT = 14, /* all but the selected panel leave */
    FILE_PANEL_EXPAND = 16,    /* selected panel moves to the middle */
    FILE_PANEL_CLOSE = 18,
    FILE_PANEL_BROWSE = 50,
    FILE_PANEL_EXPANDED = 52,
    FILE_PANEL_SCROLL = 60
};

/* xglSoundEffectNormalID ids. */
#define FILE_SE_DECIDE 1
#define FILE_SE_CANCEL 2
#define FILE_SE_CURSOR 3
#define FILE_SE_BUZZER 5
#define FILE_SE_SAVE_DONE 0x19
#define FILE_SE_LOAD_DONE 0x1a

/* Slot list: a fast scroll takes this many steps. */
#define FILE_FAST_SCROLL_STEPS 10

/* Frames FileWork->menu_substate counts down before a state proceeds. */
#define FILE_WAIT_FRAMES 16
/* Frames the slot list waits after a cursor move before it accepts another. */
#define FILE_INPUT_REPEAT_DELAY 4

/* Yes/No prompts (FileWork->action_selection). */
#define FILE_CHOICE_YES 0
#define FILE_CHOICE_NO 1
#define FILE_CONFIRM_ROWS 2

/* Device list: entries 0 and 1 are the memory card slots, entry 2 is the
 * Cancel row. FileSlotNameGet() names devices instead: 0 and 1 are the card
 * slots, 2 is the hard disk drive. */
#define FILE_DEVICE_CANCEL 2
#define FILE_DEVICE_HDD 2
#define FILE_DEVICE_ROWS 3

/* Frames MenuFile skips before running the state again
 * (FileWork->dispatch_delay): after a state change, and before an HDD
 * request or an error state. */
#define FILE_DELAY_SHORT 12
#define FILE_DELAY_LONG 16

/* FileWork->input_flags bits. */
#define FILE_INPUT_ENTER 1 /* the state was just entered */
#define FILE_INPUT_SKIP 2  /* no pad input on the first frame */

/* GameLoopState.flags: set while the file menu is up. The field stops its effects under
 * the bit, as during the U.M.N. simulation. */
#define FILE_RUNTIME_FLAG_MENU_OPEN GAME_FLAG_UMN

/* FileObjectSystem.load_state: FileObjectAllLoad's progress. */
enum FileLoadState {
    FILE_LOAD_START = 0,
    FILE_LOAD_NEXT_SLOT = 2,
    FILE_LOAD_REQUEST = 4,
    FILE_LOAD_RESULT = 6,
    FILE_LOAD_SLOT_DONE = 8,
    FILE_LOAD_FAILED = 9
};

/* The top banner (MenuFilePas) slides in the names of the current action
 * (Save / Load), the two memory card slots, the HDD and Format. The slot
 * names are FILE_PAS_CARD + card number. */
#define FILE_PAS_MESSAGES 6
#define FILE_PAS_CARD 2
#define FILE_PAS_HDD 4
#define FILE_PAS_FORMAT 5
#define FILE_PAS_X_SHOWN 16
#define FILE_PAS_X_HIDDEN 288

/* Windows and messages slide in from the right edge of the 512-wide screen
 * (x = 544); the device/confirmation lists wait off the left edge. */
#define FILE_SLIDE_IN_X (544 + x1_frame_picture_extend())
#define FILE_SELECT_HIDDEN_X (-258 - x1_frame_picture_extend())
/* Where the explanation text leaves to. */
#define FILE_EX_HIDDEN_X (-140 - x1_frame_picture_extend())

/* Progress gauge drawn during card and save-data requests. */
#define FILE_GAUGE_Y 296
#define FILE_GAUGE_WIDTH 256
#define FILE_GAUGE_HEIGHT 8
#define FILE_GAUGE_ALPHA 128
#define FILE_GAUGE_FILLED_RED 161
#define FILE_GAUGE_FILLED_GREEN 232
#define FILE_GAUGE_FILLED_BLUE 205
#define FILE_GAUGE_UNFILLED 64
/* Gauge steps of the card's save-folder creation (FILE_STATE_SAVE_CREATE). */
#define FILE_CREATE_STEPS 7

/* The back buffer drawn over the whole screen (endBackTexDraw): texels (0, 0) to (512, 448)
 * on the sprite from (-0.5, -0.5) to (511.5, 447.5) of the screen, in the drawing space with
 * 4 fraction bits. */
#define FILE_BACK_X0 28664
#define FILE_BACK_Y0 29176
#define FILE_BACK_X1 0x8ff8
#define FILE_BACK_Y1 0x8df8

/*
 * A thumbnail decoder buffer: the object number whose thumbnail it holds (-1 for none) and
 * the picture, RGBA, which the print module uploads and draws (END_PRINT_CMD_THUMBNAIL). The
 * original kept a transfer tag before the picture, for the transfer to the texture area.
 */
typedef struct FileJpegDecodeSlotView {
    signed char number;
    unsigned int last_used;
    unsigned char x1_image[FILE_THUMBNAIL_WIDTH * FILE_THUMBNAIL_HEIGHT * 4];
} FileJpegDecodeSlotView;

typedef struct FileObjectEntryView {
    struct FileJpegDecodeSlotView *jpeg;
    unsigned char thumbnail[FILE_THUMBNAIL_SIZE];
    unsigned char state;
    signed char number;
    unsigned char unmodeled_1006;
    signed char chapter;
    signed char shion_level;
    unsigned char unmodeled_1009[3];
    int map_number;
    int party_ids[FILE_PARTY_IDS_MAX];
    u64 money;
    /* The number field shows the clock through its first four bytes. */
    union {
        XglClock clock;
        unsigned int packed;
    } elapsed;
} FileObjectEntryView;

/* The rectangle of a scissor command: the print module's PrintRect. */
struct FilePassClip {
    short x;
    short y;
    int color;
    short width;
    short height;
};

/* A face icon: one record that eSpriteSet fills and eSpriteMain draws (main/e_number_main.c
 * reads it through two views). */
typedef union FileFaceSprite {
    ESprite set;
    ESpriteMainData draw;
} FileFaceSprite;

/* The record of the thumbnail command, the print module's PrintThumbnailInfo: position,
 * depth, color and the picture. */
struct FileThumbnailPacket {
    short x;
    short y;
    int color;
    signed char channels[4];
    const void *x1_image;
};

struct FileThumbnailContext {
    unsigned char state;
    unsigned char visible;
    unsigned char slot;
    unsigned char unmodeled_03;
    short x;
    short y;
    int color;
    /* The window and the widgets drawn in it. */
    struct FileThumbnailBody {
        WindowDX window;
        ETagFontMainData labels[2];
        EMessageParam messages[2];
        ENumberMainData numbers[5];
        FileFaceSprite faces[FILE_PARTY_FACES_MAX];
    } body;
    /* The slot tab above the panel. */
    struct FileThumbnailTab {
        ETagFontMainData label;
        ENumberMainData number;
        ERibbonMainData ribbon;
        /* PORT: the age of the autosave, at the right end of the window's title line: its words and each
         * of its digits, since a digit ends a text of the tag font. */
        ETagFontMainData note[FILE_AUTO_NOTE_PIECES];
    } tab;
    struct FileThumbnailPacket thumbnail;
};

struct FileDataContext {
    unsigned char state;
    unsigned char visible;
    unsigned char extra_panel;
    unsigned char initial_flags;
    int initial_value;
    int work;
    struct FileThumbnailContext panels[FILE_PANELS_MAX];
    ECursolMainData x1_cursor;
    struct FilePassClip clip;
};

typedef struct FilePasWork {
    unsigned char unmodeled_00[0x04];
    short x;
    short y;
    int color;
    WindowDX window;
    EMessageParam messages[FILE_PAS_MESSAGES];
    struct FilePassClip rect;
} FilePasWork;

struct FileInfoContext {
    unsigned char unmodeled_00[4];
    int work;
    WindowDX window;
    MenuTopInfoPanel contents; /* the message panel MenuInfoWindow draws */
    char text[256];
};

struct FileDeviceTexts {
    const char *text[3];
};

struct FileOperationTexts {
    const char *text[3];
};

struct FileSelectionTexts {
    const char *text[4];
};

struct FileListTexts {
    const char *text[2];
};

struct FileConfirmationTexts {
    const char *text[12];
};

struct FileSlotTexts {
    const char *text[3];
};

struct FileSlotStateTexts {
    const char *text[2][3];
};

struct FileCardTexts {
    const char *text[7];
};

struct FileRequestTexts {
    const char *text[9];
};

struct FileFormatTexts {
    const char *text[3];
};

struct FileFinishTexts {
    const char *text[2];
};

struct FileProgressTexts {
    const char *text[4];
};

/*
 * The selection windows: the device list (lists 0 and 1, with the entries) and the yes/no
 * prompts (lists 2 and 3). Each list is the panel that MenuSelectWindow
 * (main/menu_top_command_check.c) draws in its window: rows is the layout, x1_cursor the
 * selected row, text and heading the lines of a prompt and commands the entries of a list.
 * An entry's locked byte greys it out.
 */
struct FileSelectContext {
    unsigned char unmodeled_00[2];
    unsigned char initial_flags;
    unsigned char initial_state;
    int work;
    unsigned char animation_flags[4];
    short targets[4];
    WindowDX windows[4];
    MenuTopMenuPanel lists[4];
    MenuTopCommandEntry entries[6];
};

struct FileSelectSource {
    const char *message;
    const char *title;
};

/* The work areas of the screen's five tasks. The original placed them after the work block
 * in the menu work area at fixed distances, which held the records of its own layout. */
typedef struct FileTaskWork {
    FilePasWork pas;
    struct FileInfoContext info;
    struct FileSelectContext select;
    FileExplanation explanation;
    struct FileDataContext data;
} FileTaskWork;

char x1_MenuFileSlot1Text[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_FILE_SLOT1_TEXT);
char x1_MenuFileSlot2Text[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_FILE_SLOT2_TEXT);
char x1_MenuFileHardDiskDriveText[16] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_FILE_HARD_DISK_DRIVE_TEXT);
char x1_MenuFileFormatText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_FILE_FORMAT_TEXT);
char x1_MenuFileLoadText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_FILE_LOAD_TEXT);
char x1_MenuFileSaveText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_FILE_SAVE_TEXT);
char x1_MenuFileCancelText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_FILE_CANCEL_TEXT);
char x1_MenuFileHardDiskDrivePath[24] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_FILE_HARD_DISK_DRIVE_PATH);
char x1_MenuFileMemoryCardSlot2Path[24] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_FILE_MEMORY_CARD_SLOT2_PATH);
char x1_MenuFileMemoryCardSlot1Path[32] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_FILE_MEMORY_CARD_SLOT1_PATH);

extern const struct FileDeviceTexts x1_fileDeviceTexts;
extern struct FileOperationTexts x1_fileOperationTexts;
extern struct FileSelectionTexts x1_fileSelectionTexts;
extern struct FileListTexts x1_fileListTexts[];
extern struct FileConfirmationTexts x1_fileConfirmationTexts;
extern struct FileSlotTexts x1_fileSlotTexts;
extern struct FileSlotStateTexts x1_fileSlotStateTexts;
extern struct FileCardTexts x1_fileCardTexts;
extern struct FileRequestTexts x1_fileRequestTexts;
extern struct FileFormatTexts x1_fileFormatTexts;
extern struct FileFinishTexts x1_fileFinishTexts[];
extern struct FileProgressTexts x1_fileProgressTexts;
extern char x1_periodText[];
extern char x1_periodEndText[];
extern XglTaskScheduler *x1_FileTask;
extern unsigned char *x1_FileCardDataBuf;
extern unsigned char *x1_FileExistCheckWork;
extern const unsigned char x1_cardDataNewPath[];
extern const unsigned char x1_newDataThumbnailPath[];
extern const unsigned char x1_unusedDataThumbnailPath[];
extern const unsigned char x1_brokenDataThumbnailPath[];
extern char x1_cancelText[];
extern char x1_fileSelectText[];
static struct FileSelectSource msg01_2_0036D650[];
extern char x1_slotNumberText[];
static char *msg00_5_0036D668[];
extern const char x1_shortNumberFormat[];
extern const char x1_wideNumberFormat[];
extern char x1_timeText[8];
extern char x1_fileMoneyText[8];
extern char x1_saveStateBlankText[8];

/* The pads (main/xgl_pad.c): pressed is the buttons pressed this frame, directions the
 * buttons and directions held, direction_repeated the held ones that repeat. */
extern XglPadRecord x1_PadData[2];
/* main/e_number_main.c defines these on the two views of a sprite record. */
void x1_eSpriteSet(ESprite *sprite, short spriteId);
void x1_eSpriteMain(ESpriteMainData *sprite);
void x1_FileJpegDecode(int number);
void x1_MenuLoadFile(const char *name, void *destination);
void x1_MenuFile(void);
void x1_FileThumbnailDisp(struct FileThumbnailContext *panel);
extern int x1_xglHddMcLoad(void *save);
/* main/window_tex_load.c, main/menu_1.c and main/xgl_font.c, without a public declaration. */
int x1_WindowTexLoad(unsigned char *buffer, unsigned int request);
void *x1_MenuSaveMapTextLoad(void *work, int mode);
void x1_xglFontDebugPrintf(int x, int y, const char *format, ...);

/* PORT: the saves are in one folder, which the messages do not name: the names of the two card
 * slots ("slot 1", "slot 2"), which the original put into its messages, are empty. */
static char fileNoDeviceName[1] = "";
/* Whether this opening of the screen has taken its device, see FILE_STATE_SELECT_DEVICE. */
static int fileDeviceTaken = 0;

static char *name_0_0036D628[3] = {
    fileNoDeviceName,
    fileNoDeviceName,
    x1_MenuFileHardDiskDriveText,
};

FileWorkBlock *x1_FileWork = 0;

FileJpegDecodeSlotView *x1_FileJpegDec = 0;

FileObjectEntryView *x1_FileObjectData = 0;

static char *msg00_1_0036D638[6];

static char *msg00_1_0036D638[6] = {
    x1_MenuFileSaveText,          x1_MenuFileLoadText,  x1_MenuFileMemoryCardSlot1Path, x1_MenuFileMemoryCardSlot2Path,
    x1_MenuFileHardDiskDrivePath, x1_MenuFileFormatText};

static const char *msg00_4_0036D658[3] = {X1_TEXT_CELL(X1_TEXT_MAIN_SAVING_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_LOADING_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_FORMATTING_TEXT)};

static char *msg00_5_0036D668[] = {x1_timeText, x1_fileMoneyText};

char x1_saveStateBlankText[8] = "";

char x1_periodText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_PERIOD_TEXT);

char x1_cancelText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_CANCEL_TEXT);

char x1_fileSelectText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_FILE_SELECT_TEXT);

/* Text: \x01Money */
char x1_fileMoneyText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_FILE_MONEY_TEXT);

/* Text: \x01Time */
char x1_timeText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_TIME_TEXT);

char x1_slotNumberText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_SLOT_NUMBER_TEXT);

const char x1_shortNumberFormat[8] = "%3d";

const char x1_wideNumberFormat[4] = "%6d";

XglTaskScheduler *x1_FileTask = 0;

unsigned char *x1_FileCardDataBuf = 0;

FileSaveRecord *x1_FileSaveData = 0;

unsigned char *x1_FileExistCheckWork = 0;

FileObjectSystem *x1_FileObjectDataSystem = 0;

static TyaGaugeArgs gauge;

/* 1 when the last pass of the state machine drew the gauge: a draw run draws it again with
 * the values the pass left. The pass clears it before the machine runs. */
static int fileGaugeShown;

static void FileGaugeDraw(void) {
    fileGaugeShown = 1;
    x1_tyaDrawGauge(&gauge);
}

/*
 * The screen's records. The original took the work block from the menu work area and put the
 * buffers at a fixed address of main memory, the start of the field's player block, which
 * GameCfPlayerLoadResource then loads again after a save. They are the port's own here.
 */
static FileWorkBlock fileWorkBlock;
static FileTaskWork fileTaskWork;
static unsigned char fileCardData[FILE_CARD_DATA_BUF_SIZE];
static FileObjectSystem fileObjectSystem;
static FileJpegDecodeSlotView fileJpegSlots[FILE_JPEG_BUFFERS];
static unsigned int fileJpegTick;
static FileObjectEntryView fileObjects[FILE_ENTRY_COUNT];
static FileSaveRecord fileSaveRecord;
static unsigned char fileExistCheck[FILE_EXIST_CHECK_SIZE];

/* Bumps the save version and recomputes the checksum. */
static void VersionUpDate(SaveDataHeader *save_data) {
    save_data->version += 1;
    x1_FileCheckSumGet((FileChecksumData *)save_data, (long long *)&save_data->checksum);
}

/*
 * Converts a version 0 save record to version 1: copies the head and block
 * fields, clears the added ones and bumps the version. The record is built in static
 * storage: it is as large as the save block.
 */
static void VersionChange00To01(SaveDataVersions *save_data) {
    static SaveData01 new_data;

    new_data.added_40 = 0;
    new_data.head = save_data->version_00.head;
    new_data.head.added_3c = 0;
    new_data.added_44 = 0;
    new_data.block = save_data->version_00.block;
    save_data->version_01 = new_data;
    VersionUpDate(&save_data->header);
}

/* Does nothing. */
void x1_FileVersionCheck(SaveDataHeader *save_data) {}

/* PORT: 1 while the list shows the autosave entry before slot 1 (FILE_ENTRY_AUTOSAVE). */
static int fileAutoShown;

/* PORT: the place of a slot in the list, and the slot at a place: the autosave entry, when shown, is
 * the first place and the save slots follow it. */
static int FileListPlace(int slot) {
    if (!fileAutoShown)
        return slot;
    return slot == FILE_ENTRY_AUTOSAVE ? 0 : slot + 1;
}

static int FileListSlot(int place) {
    if (!fileAutoShown)
        return place;
    return place == 0 ? FILE_ENTRY_AUTOSAVE : place - 1;
}

/* Returns the slot index of number + offset, wrapped into the range of the save slots.
 * PORT: the range of the list, with the autosave entry first when it is shown. */
int x1_FileObjectDataNoGet(int number, int offset) {
    const int count = FILE_SLOT_COUNT + fileAutoShown;

    number = FileListPlace(number) + offset;
    if (number < 0)
        return FileListSlot(number + count);
    if (number < count)
        return FileListSlot(number);
    return FileListSlot(number - count);
}

/* Marks the save entries up to FILE_ENTRY_UNUSABLE as empty and frees every JPEG decoder buffer. */
void x1_FileObjectDataClear(void) {
    int i;

    for (i = 0; i <= FILE_ENTRY_UNUSABLE; ++i) {
        x1_FileObjectData[i].state = 0;
        x1_FileObjectData[i].number = -1;
    }
    x1_FileObjectData[FILE_ENTRY_AUTOSAVE].state = 0;
    x1_FileObjectData[FILE_ENTRY_AUTOSAVE].number = -1;
    fileJpegTick = 0;
    for (i = 0; i <= FILE_JPEG_BUFFERS - 1; ++i) {
        x1_FileJpegDec[i].number = -1;
        x1_FileJpegDec[i].last_used = 0;
    }
}

/*
 * Tells whether a thumbnail can be decoded into a decoder buffer: a JPEG of 128 by 112 pixels
 * whose segments and end marker lie inside its FILE_THUMBNAIL_SIZE bytes. The decoder trusts
 * its input and writes the picture's own size, so a damaged thumbnail of a save with a valid
 * checksum would make it read past the thumbnail or write past the buffer. The original
 * decoded every thumbnail. A save of the game always holds a valid one.
 */
static int FileThumbnailValid(const unsigned char *jpeg) {
    int at = 2;
    int length;
    int i;

    if (jpeg[0] != 0xff || jpeg[1] != 0xd8)
        return 0;
    while (at + 4 <= FILE_THUMBNAIL_SIZE) {
        if (jpeg[at] != 0xff)
            return 0;
        length = (jpeg[at + 2] << 8) | jpeg[at + 3];
        if (length < 2 || at + 2 + length > FILE_THUMBNAIL_SIZE)
            return 0;
        switch (jpeg[at + 1]) {
        case 0xc0:
            if (length < 7 || ((jpeg[at + 5] << 8) | jpeg[at + 6]) != FILE_THUMBNAIL_HEIGHT ||
                ((jpeg[at + 7] << 8) | jpeg[at + 8]) != FILE_THUMBNAIL_WIDTH)
                return 0;
            break;
        case 0xda:
            for (i = at + 2 + length; i + 1 < FILE_THUMBNAIL_SIZE; i++) {
                if (jpeg[i] == 0xff && jpeg[i + 1] == 0xd9)
                    return 1;
            }
            return 0;
        }
        at += 2 + length;
    }
    return 0;
}

/* Decodes the JPEG at source into destination through xglJpegDecode, 32-bit pixels in rows of
 * the picture's width. A thumbnail that cannot be decoded leaves the buffer black. */
void x1_FileThumbnailDecode(unsigned char *source, unsigned char *destination) {
    JpegDecodeControl request;

    if (!FileThumbnailValid(source)) {
        memset(destination, 0, FILE_THUMBNAIL_WIDTH * FILE_THUMBNAIL_HEIGHT * 4);
        zlog_write(zlog_channel("x1"), ZLOG_WARN, "save screen: a save thumbnail is damaged and is not shown");
        return;
    }
    memset(&request, 0, sizeof(request));
    request.source = source;
    request.destination = destination;
    request.originX = 0;
    request.originY = 0;
    request.imageLimits.width = 0;
    request.imageLimits.height = 0;
    x1_xglJpegDecode(&request);
}

/*
 * Computes the checksum of a save record: a weighted sum of its bytes, taken
 * with the stored checksum field cleared. The original summed a copy of the record with the
 * field cleared. The port sums the record and counts the field's bytes as zero, which gives
 * the same sum without a second block on the stack.
 */
void x1_FileCheckSumGet(FileChecksumData *source, long long *checksum) {
    const byte *data = source->data;
    const size_t field = offsetof(FileChecksumData, fields.stored_checksum);
    unsigned int count = 0;
    int i = 0;
    long long sum = 0;

    do {
        byte value = count >= field && count < field + sizeof(source->fields.stored_checksum) ? 0 : *data;

        sum += (long long)value * i + 0x7ca;
        ++data;
        ++i;
        ++count;
    } while (count <= 0x163af);
    *checksum = sum;
}

int x1_FileCheckSumCheck(FileChecksumData *data) {
    long long checksum;

    x1_FileCheckSumGet(data, &checksum);
    return data->fields.stored_checksum == checksum;
}

/*
 * Fills save entry number for a slot state: the saved game's chapter, map,
 * time, party and thumbnail for an existing save, or a placeholder entry for
 * a new, full or corrupt slot.
 */
void x1_FileObjectDataInput(int number, int state) {
    FileObjectEntryView *entry = x1_FileObjectData + number;
    int i;
    int *party_ids;
    PartyDataPrefix *party;
    short map_number;
    u64 money;
    unsigned char *thumbnail;

    memset(entry, 0, sizeof(*entry));
    switch (state) {
    case FILE_SLOT_NEW: *entry = x1_FileObjectData[FILE_ENTRY_NEW_DATA]; break;
    case FILE_SLOT_FULL: *entry = x1_FileObjectData[FILE_ENTRY_UNUSABLE]; break;
    case FILE_SLOT_CORRUPT: *entry = x1_FileObjectData[FILE_ENTRY_CORRUPT]; break;
    case FILE_SLOT_EXISTING:
        if (x1_FileSaveData->version != FILE_SAVE_VERSION) {
            *entry = x1_FileObjectData[FILE_ENTRY_CORRUPT];
            x1_FileObjectDataSystem->state[number] = FILE_SLOT_CORRUPT;
        } else if (!x1_FileCheckSumCheck((FileChecksumData *)x1_FileSaveData)) {
            *entry = x1_FileObjectData[FILE_ENTRY_CORRUPT];
            x1_FileObjectDataSystem->state[number] = FILE_SLOT_CORRUPT;
        } else {
            party_ids = entry->party_ids;
            entry->chapter = x1_FileSaveData->chapter;
            entry->shion_level = x1_FileSaveData->shion_level;
            map_number = x1_FileSaveData->map_number;
            money = x1_FileSaveData->money;
            entry->elapsed.clock = x1_FileSaveData->elapsed;
            entry->map_number = map_number;
            entry->money = money;
            x1_PartyTimeDispChange(&entry->elapsed.clock);
            party = &x1_FileSaveData->party;
            memset(party_ids, 0, sizeof(entry->party_ids));
            x1_PartyAllPartyGet2(party_ids, party);
            thumbnail = x1_FileSaveData->thumbnail;
            for (i = 0; i < FILE_THUMBNAIL_SIZE; ++i)
                entry->thumbnail[i] = thumbnail[i];
        }
        break;
    }
    entry->number = number;
}

/* Refreshes LRU stamps for the slots visible around the current slot so they are never evicted
 * while active; previously decoded slots remain cached in the LRU pool until needed. */
void x1_FileJpegCheck(void) {
    signed char valid_numbers[FILE_JPEG_WINDOW];
    FileJpegDecodeSlotView *slot;
    int i;
    int j;

    i = -1;
    do {
        valid_numbers[i + 1] = x1_FileObjectDataNoGet(x1_FileWork->current_slot, i);
        i = i + 1;
    } while (i < FILE_JPEG_WINDOW - 1);

    for (i = 0; i < FILE_JPEG_BUFFERS; ++i) {
        slot = x1_FileJpegDec + i;
        if (slot->number < 0)
            continue;
        for (j = 0; j < FILE_JPEG_WINDOW; ++j) {
            if (slot->number == valid_numbers[j]) {
                slot->last_used = ++fileJpegTick;
                break;
            }
        }
    }
}

/* PORT: the slot of the save store an entry shows (zsv.h): a save slot, the autosave slot, or none (-2) for the
 * placeholder entries and the hard disk, which has no store. */
static int FileStoreSlot(int number) {
    if (x1_FileWork != 0 && x1_FileWork->use_hdd)
        return -2;
    if (number >= 0 && number < FILE_SLOT_COUNT)
        return number;
    return number == FILE_ENTRY_AUTOSAVE ? ZSV_SLOT_AUTOSAVE : -2;
}

/* Decodes the thumbnail of object number into a free or LRU JPEG buffer; returns at once if a buffer already holds
 * it. */
void x1_FileJpegDecode(int number) {
    FileObjectEntryView *entry;
    FileJpegDecodeSlotView *jpeg = x1_FileJpegDec;
    FileJpegDecodeSlotView *queued;
    FileJpegDecodeSlotView *victim = 0;
    int i;

    if (number < 0)
        return;
    entry = x1_FileObjectData + number;
    queued = jpeg;
    for (i = 0; i < FILE_JPEG_BUFFERS; ++i) {
        if (queued->number == number) {
            queued->last_used = ++fileJpegTick;
            entry->jpeg = queued;
            return;
        }
        ++queued;
    }
    /* PORT: the autosave entry has a thumbnail only when it holds a save. */
    if (number == FILE_ENTRY_AUTOSAVE && x1_FileObjectDataSystem->state[number] != FILE_SLOT_EXISTING)
        return;

    for (i = 0; i < FILE_JPEG_BUFFERS; ++i) {
        FileJpegDecodeSlotView *slot = jpeg + i;

        if (slot->number < 0) {
            victim = slot;
            break;
        }
        if (victim == 0 || slot->last_used < victim->last_used)
            victim = slot;
    }
    if (victim == 0)
        return;
    if (victim->number >= 0 && x1_FileObjectData[victim->number].jpeg == victim)
        x1_FileObjectData[victim->number].jpeg = 0;
    x1_FileThumbnailDecode(entry->thumbnail, victim->x1_image);
    /* PORT: the sharper picture of the slot's save, drawn in place of these pixels above the
     * original resolution when the slot has one for this thumbnail (engine/zgs_save_picture.h). */
    zgs_save_picture_load(x1_save_picture_game(), victim->x1_image, FileStoreSlot(number), entry->thumbnail);
    entry->jpeg = victim;
    victim->number = (signed char)number;
    victim->last_used = ++fileJpegTick;
}

/* Queues thumbnail decodes for the save slots around the current slot. */
void x1_FileObjectJpegSet(void) {
    int offset;
    int slot;

    x1_FileJpegCheck();
    offset = -1;
    do {
        slot = x1_FileObjectDataNoGet(x1_FileWork->current_slot, offset);
        offset += 1;
        x1_FileJpegDecode(slot);
    } while (offset < FILE_JPEG_WINDOW - 1);
}

/* Re-queues the thumbnail of number when a JPEG buffer holds it, after its save data changed. */
void x1_FileObjectJpegDecChange(int number) {
    int i;

    for (i = 0; i < FILE_JPEG_BUFFERS; ++i) {
        FileJpegDecodeSlotView *slot = &x1_FileJpegDec[i];

        if (slot->number == number) {
            slot->number = -1;
            slot->last_used = 0;
            if (number >= 0 && x1_FileObjectData[number].jpeg == slot)
                x1_FileObjectData[number].jpeg = 0;
            x1_FileJpegDecode(number);
            break;
        }
    }
}

/*
 * Advances the load of existing save slots: reads slots from the HDD or memory card and fills
 * their entries, batching immediate host card reads per tick while preserving checksum/corrupt
 * handling and progress gauge updates. Returns 1 while the load runs and 0 once it has finished
 * or failed.
 */
int x1_FileObjectAllLoad(void) {
    struct HddLoadRequest hdd_request;
    McRequestArguments card_request = {0};
    int index;
    int loaded_count;
    int state;
    int slots_this_call = 0;
    const int max_slots_per_call = 16;
    unsigned char *load_state = &x1_FileObjectDataSystem->load_state;
    unsigned char *load_index = &x1_FileObjectDataSystem->load_index;

    for (;;) {
        switch (*load_state) {
        case FILE_LOAD_START: {
            FileWorkBlock *initial_work = x1_FileWork;

            gauge.x = 123;
            gauge.y = FILE_GAUGE_Y;
            gauge.vertex_attribute = 0xffffffffU;
            loaded_count = 0;
            gauge.width = FILE_GAUGE_WIDTH;
            index = 0;
            gauge.height = FILE_GAUGE_HEIGHT;
            gauge.current = 0;
            gauge.maximum = 0;
            gauge.filled_color[0] = FILE_GAUGE_FILLED_RED;
            gauge.filled_color[1] = FILE_GAUGE_FILLED_GREEN;
            gauge.filled_color[2] = FILE_GAUGE_FILLED_BLUE;
            gauge.filled_color[3] = FILE_GAUGE_ALPHA;
            gauge.unfilled_color[0] = FILE_GAUGE_UNFILLED;
            gauge.unfilled_color[1] = FILE_GAUGE_UNFILLED;
            gauge.unfilled_color[2] = FILE_GAUGE_UNFILLED;
            gauge.unfilled_color[3] = FILE_GAUGE_ALPHA;
            __builtin_memset(&initial_work->hdd_result, 0, sizeof(initial_work->hdd_result));
            for (; index < FILE_SLOT_COUNT; index++) {
                state = x1_FileObjectDataSystem->state[index];

                if (state != FILE_SLOT_EXISTING) {
                    int empty = state <= 0;

                    if (empty) {
                        continue;
                    }
                    if (state < 5) {
                        x1_FileObjectDataInput(index, state);
                        loaded_count++;
                    }
                } else {
                    gauge.maximum++;
                }
            }
            *load_state = FILE_LOAD_NEXT_SLOT;
            *load_index = 0;
            if (loaded_count == FILE_SLOT_COUNT) {
                FileWorkBlock *work = x1_FileWork;

                work->hdd_result = 0;
                if (!work->use_hdd) {
                    unsigned short *card_status = work->card.status;

                    if (card_status[work->card_number] != MC_STATUS_READY) {
                        work->hdd_result = -1;
                    }
                }
                *load_state = FILE_LOAD_START;
                return 0;
            }
            if (x1_FileWork->use_hdd) {
                x1_FileWork->hdd_result = x1_xglHddMcLoadMount();
            }
        }
        /* fall through */
        /* Moves on to the next existing slot, or finishes when none is left. */
        case FILE_LOAD_NEXT_SLOT:
            gauge.current++;
            while (*load_index < FILE_SLOT_COUNT) {
                if (x1_FileObjectDataSystem->state[*load_index] == FILE_SLOT_EXISTING) {
                    *load_state = FILE_LOAD_REQUEST;
                    break;
                }
                (*load_index)++;
            }
            if (*load_index == FILE_SLOT_COUNT) {
                *load_state = FILE_LOAD_START;
                if (x1_FileWork->use_hdd) {
                    x1_FileWork->hdd_result = x1_xglHddMcUmount();
                }
                return 0;
            }
        /* fall through */
        /* Starts the read of the slot at load_index. */
        case FILE_LOAD_REQUEST:
            if (x1_FileWork->use_hdd) {
                hdd_request.card = *load_index;
                hdd_request.data = x1_FileSaveData;
                hdd_request.size = sizeof(*x1_FileSaveData);
                memset(x1_FileSaveData, 0, sizeof(*x1_FileSaveData));
                x1_FileWork->hdd_result = x1_xglHddMcLoadCore(&hdd_request);
                *load_state = FILE_LOAD_RESULT;
            } else {
                int pump;

                card_request.slot = *load_index;
                card_request.buffer = x1_FileSaveData;
                card_request.size = sizeof(*x1_FileSaveData);
                memset(x1_FileSaveData, 0, sizeof(*x1_FileSaveData));
                x1_xglMcRequest(x1_FileWork->card_number, MC_REQUEST_LOAD, &card_request, &x1_FileWork->request_result);
                *load_state = FILE_LOAD_RESULT;
                /* Advance the immediate host memory-card state machine so each slot completes
                 * without waiting multiple logic frames. */
                for (pump = 0; pump < 8; ++pump) {
                    x1_FileWork->card.word = x1_xglMcMain();
                    if (x1_FileWork->card.status[x1_FileWork->card_number] != MC_STATUS_BUSY && !x1_xglMcQueued())
                        break;
                }
                if (x1_FileWork->card.status[x1_FileWork->card_number] == MC_STATUS_BUSY) {
                    FileGaugeDraw();
                    return 1;
                }
            }
        /* fall through */
        /* Stores the read result: the slot is loaded, or marked corrupt and the load fails. */
        case FILE_LOAD_RESULT:
            if (x1_FileWork->use_hdd) {
                if (x1_FileWork->hdd_result != 0) {
                    x1_FileObjectDataSystem->state[*load_index] = FILE_SLOT_CORRUPT;
                    x1_FileObjectDataInput(*load_index, FILE_SLOT_CORRUPT);
                    *load_state = FILE_LOAD_FAILED;
                } else {
                    x1_FileObjectDataInput(*load_index, FILE_SLOT_EXISTING);
                    *load_state = FILE_LOAD_SLOT_DONE;
                }
            } else {
                FileWorkBlock *work = x1_FileWork;
                unsigned short *card_status = work->card.status;
                int status = card_status[work->card_number];

                if (status != MC_STATUS_READY) {
                    if (status != MC_STATUS_BUSY) {
                        x1_FileObjectDataSystem->state[*load_index] = FILE_SLOT_CORRUPT;
                        x1_FileObjectDataInput(*load_index, FILE_SLOT_CORRUPT);
                        x1_FileWork->hdd_result = -1;
                        *load_state = FILE_LOAD_FAILED;
                    }
                } else {
                    x1_FileObjectDataInput(*load_index, FILE_SLOT_EXISTING);
                    *load_state = FILE_LOAD_SLOT_DONE;
                }
            }
            if (*load_state == FILE_LOAD_SLOT_DONE) {
                *load_state = FILE_LOAD_NEXT_SLOT;
                (*load_index)++;
                slots_this_call++;
                if (slots_this_call < max_slots_per_call)
                    continue;
            }
            if (*load_state == FILE_LOAD_FAILED) {
                *load_state = FILE_LOAD_START;
                if (x1_FileWork->use_hdd) {
                    x1_FileWork->hdd_result = x1_xglHddMcUmount();
                }
                return 0;
            }
            FileGaugeDraw();
            return 1;
        default:
            FileGaugeDraw();
            return 1;
        }
    }
}

/*
 * PORT: fills the autosave entry from the autosave slot (port/x1_autosave.c): a save read and checked
 * as the slot list checks each slot (FileObjectDataInput), a damaged one, or none yet. The age and
 * label texts are taken once, as the screen opens.
 */
static char fileAutoLabel[48];
static char fileAutoNote[32];
static char fileAutoNoteText[FILE_AUTO_NOTE_PIECES][32];
static int fileAutoNotePieces;
static int fileAutoNoteWidth;

/* Cuts the age into the pieces the tag font draws: runs of words, and one piece per digit. */
static void FileAutosaveNoteSplit(void) {
    const char *at = fileAutoNote;
    int length;

    fileAutoNotePieces = 0;
    fileAutoNoteWidth = 0;
    while (*at != 0 && fileAutoNotePieces < FILE_AUTO_NOTE_PIECES) {
        length = 0;
        if (*at >= '0' && *at <= '9') {
            length = 1;
        } else {
            while (at[length] != 0 && !(at[length] >= '0' && at[length] <= '9') && length < 31)
                length++;
        }
        memcpy(fileAutoNoteText[fileAutoNotePieces], at, (size_t)length);
        fileAutoNoteText[fileAutoNotePieces][length] = 0;
        fileAutoNoteWidth += x1_endPrintTagFontWidth(fileAutoNoteText[fileAutoNotePieces]);
        fileAutoNotePieces++;
        at += length;
    }
}
static char fileAutoEmpty[48];
static char fileAutoLocked[48];

static void FileAutosaveEntryLoad(void) {
    int state = x1_autosave_slot_state(0);

    x1_autosave_entry_texts(fileAutoLabel, fileAutoEmpty, fileAutoLocked, sizeof(fileAutoLabel));
    fileAutoNote[0] = 0;
    if (state == ZSV_SLOT_VALID && x1_autosave_read(x1_FileSaveData, MC_SAVE_DATA_SIZE) == Z_OK) {
        x1_FileObjectDataSystem->state[FILE_ENTRY_AUTOSAVE] = FILE_SLOT_EXISTING;
        x1_FileObjectDataInput(FILE_ENTRY_AUTOSAVE, FILE_SLOT_EXISTING);
        x1_autosave_age_text(fileAutoNote, sizeof(fileAutoNote));
    } else if (state == ZSV_SLOT_ABSENT) {
        /* The details of an empty slot (its time, money and level are shown as blanks), without its picture. */
        x1_FileObjectDataSystem->state[FILE_ENTRY_AUTOSAVE] = FILE_SLOT_AUTO_NONE;
        x1_FileObjectData[FILE_ENTRY_AUTOSAVE] = x1_FileObjectData[FILE_ENTRY_NEW_DATA];
        memset(x1_FileObjectData[FILE_ENTRY_AUTOSAVE].thumbnail, 0, FILE_THUMBNAIL_SIZE);
        x1_FileObjectData[FILE_ENTRY_AUTOSAVE].jpeg = 0;
        x1_FileObjectData[FILE_ENTRY_AUTOSAVE].number = FILE_ENTRY_AUTOSAVE;
    } else {
        x1_FileObjectDataSystem->state[FILE_ENTRY_AUTOSAVE] = FILE_SLOT_CORRUPT;
        x1_FileObjectDataInput(FILE_ENTRY_AUTOSAVE, FILE_SLOT_CORRUPT);
    }
    FileAutosaveNoteSplit();
}

/* Does nothing. */
void x1_FileSinkiSaveDataPush(void) {}

/* The save block as the record the screen reads and writes. */
static FileSaveRecord *FileSaveBlock(void) {
    return (FileSaveRecord *)x1_SaveData;
}

/*
 * Prepares the save buffer for writing: copies the snapshot thumbnail, sets
 * the map name, unit count, scenario rank and time, then the checksum.
 * PORT: the thumbnail is given, and the map name goes into the card's icon data only when card_data
 * is set (the automatic save, x1_FileAutosaveBuild, writes no icon data).
 */
static void FileSaveDataFill(const unsigned char *thumbnail, int card_data) {
    FileSaveRecord *save = FileSaveBlock();
    long long checksum;
    const unsigned char *name;
    int scenario;
    int rank;
    int i;
    short map_no;

    x1_GamePushSaveDataUser();
    for (i = 0; i < FILE_THUMBNAIL_SIZE; ++i)
        save->thumbnail[i] = thumbnail[i];
    map_no = x1_GameLoopState.map_number;
    save->map_number = map_no;
    if (card_data) {
        name = x1_MenuSaveMapNameGet(map_no);
        x1_xglMcSetMapName(name, name + FILE_MAP_NAME_LINE_SIZE);
    }
    if (map_no == FILE_UNIT_MAP_NO)
        save->unit_map_count++;
    scenario = x1_MenuScenarioNoGet();
    if (scenario > FILE_SCENARIO_RANK3_ABOVE)
        rank = 3;
    else if (scenario > FILE_SCENARIO_RANK2_ABOVE)
        rank = 2;
    else
        rank = 1;
    save->version = FILE_SAVE_VERSION;
    save->save_count++;
    save->chapter = rank;
    x1_PartyTimeUpDate();
    x1_xglClockRead(&save->date);
    x1_FileCheckSumGet((FileChecksumData *)x1_SaveData, &checksum);
    save->checksum = checksum;
}

void x1_FileSaveDataPush(void) {
    FileSaveDataFill(x1_FileObjectData[FILE_ENTRY_SNAPSHOT].thumbnail, 1);
}

static void FileSnapShotTake(unsigned char *thumbnail);

/*
 * PORT: the automatic save (port/x1_autosave.c). Writes into block the save block that the save
 * screen would write if it were opened here, as a save symbol opens it: the controlled actor's state
 * kept as GameStateSave keeps it, a thumbnail of the last picture, and FileSaveDataPush's fields. The
 * live block (which holds the story flags and the party while the game runs), the game loop's state
 * and the play time's count are put back as they were, so that the game goes on as if nothing had
 * happened: the save count and the unit map count of the live block do not grow.
 */
void x1_FileAutosaveBuild(unsigned char *block) {
    static unsigned char live[MC_SAVE_DATA_SIZE];
    static unsigned char thumbnail[FILE_THUMBNAIL_SIZE];
    static GameLoopState state;
    XglClock count_time = x1__CountTime;
    Actor *actor = x1_GameLoopState.controlled_actor;

    memcpy(live, x1_SaveData, MC_SAVE_DATA_SIZE);
    state = x1_GameLoopState;
    if (actor != 0) {
        QuadwordCopy(&x1_GameLoopState.saved_actor_position, &actor->position);
        QuadwordCopy(&x1_GameLoopState.saved_actor_rotation, &actor->rotation);
    }
    FileSnapShotTake(thumbnail);
    FileSaveDataFill(thumbnail, 0);
    memcpy(block, x1_SaveData, MC_SAVE_DATA_SIZE);
    memcpy(x1_SaveData, live, MC_SAVE_DATA_SIZE);
    x1_GameLoopState = state;
    x1__CountTime = count_time;
}

char *x1_FileSlotNameGet(int slot) {
    return name_0_0036D628[slot];
}

void x1_TskObjectSet(TskObject *task, TskObjectWorker worker, void *data) {
    task->data = data;
    task->worker = worker;
    task->state = 0;
}

/* Runs the task's worker each frame, starting it on the first call; removes the task once the file menu is done. */
void x1_tskTskMain(TskObject *task) {
    TskObjectWorker worker = task->worker;

    /* A draw run (main/step_loop.h) only draws the tasks that run: it neither starts a task nor
     * removes one. */
    if (x1_StepDrawRun) {
        if (task->state == 2 && x1_FileWork->state != FILE_STATE_DONE)
            worker(task, task->data);
        return;
    }
    if (x1_FileWork->state == FILE_STATE_DONE) {
        x1_xglTaskWaitRemove(&task->base);
        return;
    }

    if (task->state != 0) {
        if (task->state != 2)
            return;
    } else {
        worker(task, task->data);
        task->state = 2;
    }

    worker(task, task->data);
}

/* The scheduler's callback of a file menu task. The task record starts with the scheduler's link prefix. */
static int FileTaskCallback(XglTaskPrefix *task) {
    x1_tskTskMain((TskObject *)task);
    return 0;
}

/*
 * Whether a slide has got to its target. A pass that moves the field by a part of the step
 * leaves the part reached in it, so the logical value is taken for the check and the part
 * reached goes back in (main/step_loop.h).
 */
static int FileSlideAt(short *field, short target) {
    int at = x1_StepShownLogical(field) == target;

    x1_StepShownAgain(field);
    return at;
}

/* Drives the top banner: slides in the action, card, HDD and format labels that the current FileWork->state uses, and
 * hides the rest. */
static void MenuFilePas(TskObject *task, void *data) {
    FilePasWork *work = data;
    int i;
    int lengths[FILE_PAS_MESSAGES];
    unsigned short targets[FILE_PAS_MESSAGES];
    short slide_target;
    int card_target;

    for (i = 0; i < FILE_PAS_MESSAGES; ++i)
        lengths[i] = x1_MenuPasLengthGet(msg00_1_0036D638[i]);

    switch (task->state) {
    case 0:
        work->x = -272;
        work->y = 8;
        work->color = 0xfffff0;
        x1_WindowDXSet(&work->window);
        work->window.x = work->x;
        work->window.style = work->color;
        work->window.width = 352;
        work->window.y = work->y;
        work->window.height = 32;
        work->window.state = 1;
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        x1_WindowDXMain(&work->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        work->window.state = 3;
        for (i = 0; i < FILE_PAS_MESSAGES; ++i) {
            x1_eMessageSet(&work->messages[i], msg00_1_0036D638[i]);
            work->messages[i].mode = 32;
            work->messages[i].x = FILE_PAS_X_HIDDEN;
            work->messages[i].draw_parameter = work->color + 2;
            work->messages[i].y = work->y + 3;
        }
        break;
    case 2:
        slide_target = -16;
        for (i = 0; i < FILE_PAS_MESSAGES; ++i)
            targets[i] = FILE_PAS_X_HIDDEN;
        switch (x1_FileWork->state) {
        case FILE_STATE_SELECT_DEVICE:
        case FILE_STATE_CARD_UNFORMATTED:
        case FILE_STATE_FORMAT_CONFIRM: targets[x1_FileWork->text_index] = FILE_PAS_X_SHOWN; break;
        case FILE_STATE_CHECK_DEVICE:
        case 38:
        case FILE_STATE_LOAD_SLOTS:
        case FILE_STATE_SLOT_LIST:
        case FILE_STATE_SLOT_REJECTED:
        case FILE_STATE_CONFIRM_SLOT:
        case FILE_STATE_SAVE_WRITE:
        case FILE_STATE_SAVE_CREATE:
        case FILE_STATE_SAVE_DONE:
        case FILE_STATE_LOAD_READ:
        case FILE_STATE_LOAD_DONE:
        case 136:
        case FILE_STATE_ERROR_REQUEST_FAILED:
        case FILE_STATE_ERROR_NO_CARD:
        case FILE_STATE_ERROR_CANNOT_ACCESS:
        case 147:
        case FILE_STATE_ERROR_HDD_TOO_MANY_SAVES:
        case FILE_STATE_ERROR_HDD_TOO_MANY_FOLDERS:
        case FILE_STATE_ERROR_HDD_NO_SPACE:
        case 152:
        case FILE_STATE_CANCEL_CONFIRM:
        case FILE_STATE_INSERT_CARD:
        case FILE_STATE_NO_CARD_SPACE:
        case FILE_STATE_NO_SAVE_DATA:
            targets[x1_FileWork->text_index] = FILE_PAS_X_SHOWN;
            /* PORT: the banner names the device only for the hard disk. The original put
             * "/MEMORY CARD slot 1" or 2 behind "Save" or "Load". */
            if (x1_FileWork->use_hdd)
                targets[FILE_PAS_HDD] = targets[x1_FileWork->text_index] + (unsigned short)lengths[x1_FileWork->text_index];
            break;
        case FILE_STATE_FORMAT:
        case FILE_STATE_FORMAT_DONE:
        case FILE_STATE_FORMAT_FAILED:
            targets[x1_FileWork->text_index] = -(unsigned short)lengths[x1_FileWork->text_index];
            targets[FILE_PAS_FORMAT] = FILE_PAS_X_SHOWN;
            card_target = (unsigned short)lengths[FILE_PAS_FORMAT] + FILE_PAS_X_SHOWN;
            targets[FILE_PAS_CARD + x1_FileWork->card_number] = card_target;
            break;
        default: slide_target = -352; break;
        }
        /* The banner slides in from the left edge, with its text and clip. */
        x1_frame_anchor_set(ZR_ANCHOR_LEFT);
        x1_MoveSlide(&work->window.x, &slide_target, 3.0f);
        x1_WindowDXMain(&work->window);
        work->rect.x = work->window.x + 3;
        work->rect.y = work->window.y + 3;
        work->rect.color = work->color;
        work->rect.width = work->window.width - 6;
        work->rect.height = work->window.height - 6;
        x1_endPrintExtFunc(work->color, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_SET, &work->rect);
        for (i = 0; i < FILE_PAS_MESSAGES; ++i) {
            x1_MoveSlide(&work->messages[i].x, (short *)&targets[i], 3.0f);
            if (work->messages[i].x < 256)
                x1_eMessageMain(&work->messages[i]);
        }
        x1_endPrintExtFunc(work->color, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_RESET, 0);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/* Prints the text of the info window. The bar spans the picture and its text is laid out from the bar's
 * left end, so the text keeps that edge: a text that crossed the middle would be torn apart by the span. */
/*
 * Drives the info window: copies the message of the current FileWork->state
 * into view->text and slides the window to the height and y it needs.
 */
static void MenuFileInfo(TskObject *task, void *data) {
    struct FileDeviceTexts device_text;
    struct FileOperationTexts operation_text;
    struct FileSelectionTexts selection_text;
    struct FileListTexts list_text;
    struct FileConfirmationTexts confirmation_text;
    struct FileSlotTexts slot_text;
    struct FileSlotStateTexts slot_state_text;
    struct FileCardTexts card_text;
    struct FileRequestTexts request_text;
    const char *status_text;
    struct FileFormatTexts format_text;
    struct FileFinishTexts finish_text;
    struct FileProgressTexts progress_text;
    short target_y;
    short target_height;
    struct FileInfoContext *view;

    device_text = x1_fileDeviceTexts;
    operation_text = x1_fileOperationTexts;
    selection_text = x1_fileSelectionTexts;
    view = data;
    list_text = x1_fileListTexts[0];
    confirmation_text = x1_fileConfirmationTexts;
    slot_text = x1_fileSlotTexts;
    slot_state_text = x1_fileSlotStateTexts;
    card_text = x1_fileCardTexts;
    request_text = x1_fileRequestTexts;
    status_text = x1_text(X1_TEXT_MAIN_INSERT_CARD_PROMPT_TEXT);
    format_text = x1_fileFormatTexts;
    finish_text = x1_fileFinishTexts[0];
    progress_text = x1_fileProgressTexts;

    switch (task->state) {
    case 0: {
        MenuTopInfoPanel *contents;

        view->work = 0xfffff0;
        x1_WindowDXSet(&view->window);
        view->window.x = -16;
        view->window.y = 480;
        view->window.width = 544;
        view->window.height = 54;
        view->window.state = 0;
        contents = &view->contents;
        view->window.close_callback = x1_MenuInfoWindow;
        view->window.style = view->work;
        view->window.close_callback_arg = contents;
        contents->x = 0;
        view->window.state = 1;
        view->contents.y = 0;
        view->contents.text = 0;
        x1_frame_anchor_set(ZR_ANCHOR_SPAN);
        x1_WindowDXMain(&view->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        view->window.state = 3;
        view->contents.inputLock = 1;
        memset(view->text, 0, sizeof(view->text));
        break;
    }
    case 2:
        target_y = 378;
        target_height = 54;
        /* A draw run keeps the text and the targets of the last pass: the slides below show again. */
        switch (x1_StepDrawRun ? -1 : x1_FileWork->state) {
        case FILE_STATE_SELECT_DEVICE:
            /* PORT: the state passes at once, without its message. */
            target_y = 480;
            break;
        case FILE_STATE_CHECK_DEVICE:
        case 38:
        case FILE_STATE_LOAD_SLOTS: {
            unsigned char update_text = x1_FileWork->input_flags & FILE_INPUT_ENTER;

            if (update_text) {
                if (x1_FileWork->use_hdd) {
                    x1_eMessageCpy(view->text, operation_text.text[2]);
                    x1_eMessageCat(x1_FileSlotNameGet(FILE_DEVICE_HDD));
                    x1_eMessageCat(operation_text.text[1]);
                } else {
                    x1_eMessageCpy(view->text, operation_text.text[2]);
                    x1_eMessageCat(x1_FileSlotNameGet(x1_FileWork->card_number));
                    x1_eMessageCat(operation_text.text[0]);
                }
            }
            target_y = 352;
            target_height = 78;
            break;
        }
        case FILE_STATE_SLOT_LIST:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER)
                x1_eMessageCpy(view->text, list_text.text[x1_FileWork->text_index]);
            target_y = 404;
            target_height = 30;
            break;
        case FILE_STATE_SLOT_REJECTED:
            /* PORT: the autosave entry says why it cannot be chosen. */
            if (x1_FileWork->selected_slot == FILE_ENTRY_AUTOSAVE) {
                x1_eMessageCpy(view->text,
                               x1_FileObjectDataSystem->state[FILE_ENTRY_AUTOSAVE] == FILE_SLOT_AUTO_NONE &&
                                       x1_FileWork->text_index == FILE_MODE_LOAD
                                   ? fileAutoEmpty
                                   : x1_FileWork->text_index == FILE_MODE_SAVE ? fileAutoLocked
                                                                              : slot_state_text.text[1][1]);
                break;
            }
            switch (x1_FileObjectDataSystem->state[x1_FileWork->selected_slot]) {
            case FILE_SLOT_NEW: x1_eMessageCpy(view->text, slot_state_text.text[x1_FileWork->text_index][2]); break;
            case FILE_SLOT_FULL: x1_eMessageCpy(view->text, slot_state_text.text[x1_FileWork->text_index][0]); break;
            case FILE_SLOT_CORRUPT: x1_eMessageCpy(view->text, slot_state_text.text[x1_FileWork->text_index][1]); break;
            }
            break;
        case FILE_STATE_CONFIRM_SLOT:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                if (x1_FileWork->text_index == FILE_MODE_SAVE) {
                    if (x1_FileWork->use_hdd) {
                        x1_eMessageCpy(view->text, x1_FileSlotNameGet(FILE_DEVICE_HDD));
                        if (x1_FileObjectDataSystem->state[x1_FileWork->selected_slot] == FILE_SLOT_NEW)
                            x1_eMessageCat(confirmation_text.text[10]);
                        else
                            x1_eMessageCpy(view->text, confirmation_text.text[1]);
                    } else {
                        int card_slot = x1_FileWork->selected_slot;

                        if (x1_FileObjectDataSystem->state[card_slot] == FILE_SLOT_NEW) {
                            x1_eMessageCpy(view->text, confirmation_text.text[0]);
                            x1_eMessageCat(x1_FileSlotNameGet(x1_FileWork->card_number));
                            x1_eMessageCat(x1_periodText);
                        } else {
                            x1_eMessageCpy(view->text, confirmation_text.text[1]);
                        }
                    }
                } else {
                    if (x1_FileWork->use_hdd) {
                        x1_eMessageCpy(view->text, slot_text.text[2]);
                        x1_eMessageCat(x1_FileSlotNameGet(FILE_DEVICE_HDD));
                        x1_eMessageCat(x1_periodText);
                    } else {
                        x1_eMessageCpy(view->text, slot_text.text[0]);
                        x1_eMessageCat(x1_FileSlotNameGet(x1_FileWork->card_number));
                        x1_eMessageCat(x1_periodText);
                    }
                }
            }
            break;
        case FILE_STATE_SAVE_WRITE:
        case FILE_STATE_SAVE_CREATE:
        case FILE_STATE_LOAD_READ:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                if (x1_FileWork->use_hdd) {
                    if (x1_FileWork->text_index == FILE_MODE_SAVE)
                        x1_eMessageCpy(view->text, confirmation_text.text[4]);
                    else
                        x1_eMessageCpy(view->text, confirmation_text.text[5]);
                    x1_eMessageCat(x1_FileSlotNameGet(FILE_DEVICE_HDD));
                    x1_eMessageCat(confirmation_text.text[6]);
                } else {
                    if (x1_FileWork->text_index == FILE_MODE_SAVE)
                        x1_eMessageCpy(view->text, confirmation_text.text[7]);
                    else
                        x1_eMessageCpy(view->text, confirmation_text.text[8]);
                    x1_eMessageCat(x1_FileSlotNameGet(x1_FileWork->card_number));
                    x1_eMessageCat(confirmation_text.text[9]);
                }
            }
            target_y = 336;
            target_height = 78;
            break;
        case FILE_STATE_FORMAT:
            if ((x1_FileWork->input_flags & FILE_INPUT_ENTER) && !x1_FileWork->use_hdd) {
                x1_eMessageCpy(view->text, confirmation_text.text[2]);
                x1_eMessageCat(x1_FileSlotNameGet(x1_FileWork->card_number));
                x1_eMessageCat(confirmation_text.text[11]);
            }
            target_y = 336;
            target_height = 78;
            break;
        case FILE_STATE_SAVE_DONE:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER)
                x1_eMessageCpy(view->text, confirmation_text.text[3]);
            break;
        case FILE_STATE_LOAD_DONE:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER)
                x1_eMessageCpy(view->text, slot_text.text[1]);
            break;
        case FILE_STATE_CARD_UNFORMATTED:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                if (x1_FileWork->use_hdd) {
                    x1_eMessageCpy(view->text, card_text.text[4]);
                    x1_eMessageCat(x1_FileSlotNameGet(FILE_DEVICE_HDD));
                    x1_eMessageCat(card_text.text[6]);
                } else {
                    x1_eMessageCpy(view->text, card_text.text[0]);
                    x1_eMessageCat(x1_FileSlotNameGet(x1_FileWork->card_number));
                    x1_eMessageCat(card_text.text[5]);
                }
            }
            break;
        case FILE_STATE_FORMAT_CONFIRM:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                x1_eMessageCpy(view->text, card_text.text[1]);
                x1_eMessageCat(x1_FileSlotNameGet(x1_FileWork->card_number));
                x1_eMessageCat(x1_periodText);
            }
            break;
        case FILE_STATE_FORMAT_DONE:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER)
                x1_eMessageCpy(view->text, card_text.text[2]);
            break;
        case FILE_STATE_FORMAT_FAILED:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER)
                x1_eMessageCpy(view->text, card_text.text[3]);
            break;
        case FILE_STATE_ERROR_REQUEST_FAILED:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER)
                x1_eMessageCpy(view->text, request_text.text[x1_FileWork->text_index]);
            break;
        case FILE_STATE_ERROR_NO_CARD:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                x1_eMessageCpy(view->text, request_text.text[4]);
                x1_eMessageCat(x1_FileSlotNameGet(x1_FileWork->card_number));
                x1_eMessageCat(x1_periodEndText);
            }
            break;
        case FILE_STATE_ERROR_CANNOT_ACCESS:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                if (x1_FileWork->use_hdd) {
                    x1_eMessageCpy(view->text, request_text.text[6]);
                    x1_eMessageCat(x1_FileSlotNameGet(FILE_DEVICE_HDD));
                    x1_eMessageCat(request_text.text[8]);
                } else {
                    x1_eMessageCpy(view->text, request_text.text[5]);
                    x1_eMessageCat(x1_FileSlotNameGet(x1_FileWork->card_number));
                    x1_eMessageCat(request_text.text[7]);
                }
            }
            break;
        case FILE_STATE_ERROR_HDD_TOO_MANY_SAVES:
        case FILE_STATE_ERROR_HDD_TOO_MANY_FOLDERS:
        case FILE_STATE_ERROR_HDD_NO_SPACE:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER)
                x1_eMessageCpy(view->text, progress_text.text[x1_FileWork->state - FILE_STATE_ERROR_HDD_TOO_MANY_SAVES]);
            target_y = 336;
            target_height = 78;
            break;
        case 151:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                if (x1_FileWork->use_hdd) {
                    x1_eMessageCpy(view->text, x1_FileSlotNameGet(FILE_DEVICE_HDD));
                    x1_eMessageCat(request_text.text[6]);
                } else {
                    char *card_message = view->text;

                    x1_eMessageCpy(card_message, x1_FileSlotNameGet(x1_FileWork->card_number));
                    x1_eMessageCat(request_text.text[5]);
                }
            }
            break;
        case FILE_STATE_CANCEL_CONFIRM:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER)
                x1_eMessageCpy(view->text, request_text.text[x1_FileWork->text_index + 2]);
            break;
        case FILE_STATE_INSERT_CARD:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER)
                x1_eMessageCpy(view->text, status_text);
            target_y = 336;
            target_height = 78;
            break;
        case FILE_STATE_NO_CARD_SPACE:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                if (x1_FileWork->use_hdd) {
                    x1_eMessageCpy(view->text, x1_FileSlotNameGet(FILE_DEVICE_HDD));
                    x1_eMessageCat(format_text.text[1]);
                } else {
                    x1_eMessageCpy(view->text, format_text.text[0]);
                    x1_eMessageCat(x1_FileSlotNameGet(x1_FileWork->card_number));
                    x1_eMessageCat(format_text.text[2]);
                }
            }
            if (x1_FileWork->use_hdd) {
                target_y = 352;
                target_height = 78;
            } else {
                target_y = 328;
                target_height = 102;
            }
            break;
        case FILE_STATE_NO_SAVE_DATA:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                if (x1_FileWork->use_hdd) {
                    x1_eMessageCpy(view->text, finish_text.text[1]);
                    x1_eMessageCat(x1_FileSlotNameGet(FILE_DEVICE_HDD));
                    x1_eMessageCat(x1_periodEndText);
                } else {
                    x1_eMessageCpy(view->text, finish_text.text[0]);
                }
            }
            break;
        default: target_y = 480; break;
        }
        x1_MoveSlide(&view->window.y, &target_y, 3.0f);
        x1_MoveSlide(&view->window.height, &target_height, 3.0f);
        view->contents.text = view->text;
        /* The info window crosses the picture and slides in from below. */
        x1_frame_anchor_set(ZR_ANCHOR_SPAN);
        x1_WindowDXMain(&view->window);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
        break;
    }
}

/* Greys out each card entry whose status is none, PS1 or PocketStation. The original nested
 * this function in tskFileSelect. */
static void ListColorChage(struct FileSelectContext *view) {
    int i;

    for (i = 0; i < 2; ++i) {
        unsigned short *card_statuses = x1_FileWork->card.status;
        int card_status = card_statuses[i];
        switch (card_status) {
        case MC_STATUS_NONE:
        case MC_STATUS_PS1_CARD:
        case MC_STATUS_POCKETSTATION: view->entries[i].locked = 1; break;
        default: view->entries[i].locked = 0; break;
        }
    }
}

/*
 * Drives the four selection windows: builds them on the first frame, then
 * slides them to the targets of the current FileWork->state.
 */
static void tskFileSelect(TskObject *task, void *data) {
    struct FileSelectContext *const view = data;
    int i;

    switch (task->state) {
    case 0: {
        struct FileSelectSource *confirmation;

        view->work = 0xfffff0;
        view->entries[0].name = x1_text(X1_TEXT_MAIN_MEMORY_CARD_SLOT1_TEXT);
        view->entries[1].name = x1_text(X1_TEXT_MAIN_MEMORY_CARD_SLOT2_TEXT);
        for (i = 0; i < 2; ++i)
            view->entries[i].locked = 0;
        view->entries[i].name = x1_cancelText;
        view->entries[i].locked = 0;
        view->entries[i + 1].name = 0;
        ListColorChage(view);
        for (i = 0; i < 2; ++i) {
            x1_WindowDXSet(&view->windows[i]);
            view->windows[i].style = view->work;
            view->windows[i].close_callback_arg = &view->lists[i];
            view->windows[i].close_callback = x1_MenuSelectWindow;
            view->windows[i].width = 245;
            view->windows[i].height = 78;
            view->lists[i].x1_cursor = 0;
            view->lists[i].commands = view->entries;
            view->windows[i].tag_id = x1_fileSelectText;
            view->lists[i].rows = 2;
        }
        view->windows[i].height = 102;
        confirmation = msg01_2_0036D650;
        for (i = 2; i < 4; ++i) {
            x1_WindowDXSet(&view->windows[i]);
            view->windows[i].style = view->work;
            view->windows[i].close_callback_arg = &view->lists[i];
            view->windows[i].close_callback = x1_MenuSelectWindow;
            view->windows[i].width = 207;
            view->windows[i].tag_id = x1_fileSelectText;
            view->lists[i].text = confirmation->title;
            view->windows[i].height = 102;
            view->lists[i].x1_cursor = 0;
            view->lists[i].heading = confirmation->message;
            view->lists[i].rows = 1;
        }
        for (i = 0; i < 4; ++i) {
            view->windows[i].x = FILE_SELECT_HIDDEN_X;
            view->windows[i].y = 0;
            view->windows[i].state = 1;
            x1_WindowDXMain(&view->windows[i]);
            view->windows[i].state = 3;
            view->targets[i] = FILE_SELECT_HIDDEN_X;
            view->animation_flags[i] = 0;
        }
        view->initial_flags = 0;
        view->initial_state = 0;
        return;
    }
    case 2: {
        short targets[4];

        for (i = 0; i < 4; ++i)
            targets[i] = FILE_SELECT_HIDDEN_X;
        /* A draw run changes no window or cursor: the slides below show the last pass again. */
        switch (x1_StepDrawRun ? -1 : x1_FileWork->state) {
        case FILE_STATE_SELECT_DEVICE:
        case FILE_STATE_CHECK_DEVICE:
        case 38:
        case FILE_STATE_LOAD_SLOTS:
            /* PORT: the list of the two card slots is never shown (see FILE_STATE_SELECT_DEVICE
             * in x1_MenuFile): its window stays at its hidden place. The original slid it in
             * for the choice and kept it through the check of the chosen card. */
            break;
        case FILE_STATE_CONFIRM_SLOT:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                view->windows[2].x = FILE_SLIDE_IN_X;
                view->windows[2].y = 224;
            }
            view->lists[2].x1_cursor = x1_FileWork->action_selection;
            targets[2] = 160;
            break;
        case FILE_STATE_FORMAT_CONFIRM:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                view->windows[2].x = FILE_SLIDE_IN_X;
                view->windows[2].y = 160;
            }
            view->lists[2].x1_cursor = x1_FileWork->action_selection;
            targets[2] = 160;
            break;
        case FILE_STATE_CANCEL_CONFIRM:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                view->windows[3].x = FILE_SLIDE_IN_X;
                view->windows[3].y = 160;
            }
            view->lists[3].x1_cursor = x1_FileWork->action_selection;
            targets[3] = 160;
            break;
        }
        for (i = 0; i < 4; ++i) {
            x1_MoveSlide(&view->windows[i].x, &targets[i], 3.0f);
            x1_WindowDXMain(&view->windows[i]);
        }
        break;
    }
    }
}

/* Drives the explanation text: shows it for the save, load and format states and slides it away otherwise. */
static void tskFileEx(TskObject *task, void *data) {
    FileExplanation *text = data;

    switch (task->state) {
    case 0:
        text->color = 0xffffff;
        x1_eMessageSet(&text->message, 0);
        text->message.draw_parameter = text->color;
        text->message.mode = 32;
        text->open = 0;
        break;
    case 2:
        /* A draw run changes no state: the text slides and draws as the last pass left it. */
        switch (x1_StepDrawRun ? -1 : x1_FileWork->state) {
        case -1: break;
        case FILE_STATE_SAVE_WRITE:
        case FILE_STATE_SAVE_CREATE:
        case FILE_STATE_LOAD_READ:
        case FILE_STATE_FORMAT:
            if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
                if (!text->open) {
                    text->open = 1;
                    text->message.x = FILE_SLIDE_IN_X;
                    if (x1_FileWork->state == 132) {
                        text->target_x = 192;
                        text->message.y = 192;
                        text->message.text = msg00_4_0036D658[2];
                    } else {
                        text->target_x = 224;
                        text->message.y = 256;
                        text->message.text = msg00_4_0036D658[x1_FileWork->text_index];
                    }
                }
            }
            break;
        default:
            text->target_x = FILE_EX_HIDDEN_X;
            if (text->message.x == FILE_EX_HIDDEN_X)
                text->open = 0;
            break;
        }
        if (text->open) {
            x1_MoveSlide(&text->message.x, &text->target_x, 3.0f);
            do {
                x1_eMessageMain(&text->message);
            } while (0);
        }
        break;
    }
}

/*
 * Draws one save-slot panel: state 0 builds its widgets once, state 2 places
 * and draws them for the panel's slot each frame.
 */
/*
 * PORT: the look of the autosave entry. Its ribbon, the band behind the thumbnail and the slot tab, is
 * amber where the save slots' is blue-grey, and its tab reads AUTOSAVE in gold instead of the slot
 * number. A panel shows one slot after another while the list scrolls, so each draw sets the look of
 * the slot it shows.
 */
static void FileRibbonLook(ERibbonMainData *ribbon, int autosave) {
    int point;

    for (point = 0; point < 6; point++) {
        if (point < 4) {
            ribbon->points[point].red = autosave ? 120 : 32;
            ribbon->points[point].green = autosave ? 80 : 52;
            ribbon->points[point].blue = autosave ? 8 : 52;
        } else {
            ribbon->points[point].red = autosave ? 72 : 0;
            ribbon->points[point].green = autosave ? 40 : 32;
            ribbon->points[point].blue = autosave ? 0 : 52;
        }
    }
}

/* The colour of a tag of the tab: gold for the autosave, the tag's own grey otherwise. A tag keeps
 * red, blue and green in this order. */
static void FileTagLook(ETagFontMainData *tag, int autosave) {
    tag->color[0] = 0x80;
    tag->color[1] = autosave ? 0x28 : 0x80;
    tag->color[2] = autosave ? 0x70 : 0x80;
}

void x1_FileThumbnailDisp(struct FileThumbnailContext *panel) {
    int i;
    int party_index;
    int party_count;
    FileObjectEntryView *entry;
    const unsigned char *map_name;

    /* A draw run does not build a panel that the last pass did not draw. */
    if (x1_StepDrawRun && panel->state == 0)
        return;
    switch (panel->state) {
        do {
        case 0:
            x1_WindowDXSet(&panel->body.window);
            panel->body.window.x = 576 + x1_frame_picture_extend();
            panel->body.window.style = panel->color;
            panel->body.window.width = 336;
            panel->body.window.tag_id = x1_text(X1_TEXT_MAIN_SHION_LEVEL_TEXT);
            panel->body.window.height = 96;
            panel->body.window.state = 1;
            panel->body.window.y = 0;
            x1_WindowDXMain(&panel->body.window);
            panel->body.window.state = 3;
            for (i = 0; i < 2; ++i) {
                x1_eMessageSet(&panel->body.messages[i], 0);
                panel->body.messages[i].draw_parameter = panel->color + 2;
                panel->body.messages[i].mode = 32;
            }
            {
                ETagFontMainData *label = panel->body.labels;
                char **text = msg00_5_0036D668;
                for (i = 0; i < 2; ++i) {
                    x1_eTagFontSet(label++, *text++);
                    panel->body.labels[i].work = panel->color + 2;
                }
            }
            for (i = 0; i < 5; ++i) {
                x1_eNumberSet(&panel->body.numbers[i], 0);
                panel->body.numbers[i].work = panel->color + 2;
            }
            /* The slot tab: the label "No.", the slot number and the ribbon under them. */
            x1_eTagFontSet(&panel->tab.label, x1_slotNumberText);
            panel->tab.label.work = panel->color + 2;
            x1_eNumberSet(&panel->tab.number, 0);
            panel->tab.number.work = panel->color + 2;
            x1_eRibbonSet(&panel->tab.ribbon, 1);
            panel->tab.ribbon.width = 144;
            panel->tab.ribbon.work = panel->color + 1;
            panel->tab.ribbon.height = 110;
            for (i = 0; i < FILE_AUTO_NOTE_PIECES; ++i) {
                x1_eTagFontSet(&panel->tab.note[i], 0);
                panel->tab.note[i].work = panel->color + 2;
            }
            panel->state = 2;
            /* Fall through to the first display. */
        case 2:
            if (!panel->visible)
                break;
            entry = x1_FileObjectData + panel->slot;
            if (!entry)
                break;
            panel->body.window.x = panel->x + 144;
            panel->body.window.y = panel->y;
            /* PORT: the autosave's window is tinted amber; a window keeps red, blue and green in this order. */
            panel->body.window.color_r = panel->slot == FILE_ENTRY_AUTOSAVE ? 0x98 : 0x80;
            panel->body.window.color_g = panel->slot == FILE_ENTRY_AUTOSAVE ? 0x48 : 0x80;
            panel->body.window.color_b = panel->slot == FILE_ENTRY_AUTOSAVE ? 0x78 : 0x80;
            x1_WindowDXMain(&panel->body.window);
            {
                ETagFontMainData *label = panel->body.labels;
                int row_offset = 0;
                for (i = 0; i < 2; ++i) {
                    panel->body.labels[i].x = panel->body.window.x + 67;
                    panel->body.labels[i].y = panel->body.window.y + row_offset + 54;
                    x1_eTagFontMain(label++);
                    row_offset += 18;
                }
            }
            switch (x1_FileObjectDataSystem->state[panel->slot]) {
            case FILE_SLOT_AUTO_NONE:
                panel->body.messages[1].text = 0;
                panel->body.messages[0].text = fileAutoEmpty;
                break;
            case FILE_SLOT_NEW:
                panel->body.messages[1].text = 0;
                panel->body.messages[0].text = x1_text(X1_TEXT_MAIN_NEW_FILE_TEXT);
                break;
            case FILE_SLOT_CORRUPT:
                panel->body.messages[1].text = 0;
                panel->body.messages[0].text = x1_text(X1_TEXT_MAIN_CORRUPT_DATA_TEXT);
                break;
            case FILE_SLOT_FULL:
                if (x1_FileWork->text_index == FILE_MODE_SAVE)
                    panel->body.messages[0].text = x1_text(X1_TEXT_MAIN_CANNOT_SAVE_TEXT);
                else
                    panel->body.messages[0].text = x1_text(X1_TEXT_MAIN_CANNOT_LOAD_TEXT);
                panel->body.messages[1].text = 0;
                break;
            default:
                map_name = x1_MenuSaveMapNameGet(entry->map_number);
                panel->body.messages[0].text = (const char *)map_name;
                panel->body.messages[1].text = (const char *)map_name + FILE_MAP_NAME_LINE_SIZE;
                break;
            }
            {
                EMessageParam *message = panel->body.messages;
                int row_offset = 0;
                for (i = 0; i < 2; ++i) {
                    panel->body.messages[i].x = panel->body.window.x + 3;
                    panel->body.messages[i].y = panel->body.window.y + row_offset + 3;
                    x1_eMessageMain(message++);
                    row_offset += 24;
                }
            }
            panel->body.numbers[0].value = entry->elapsed.packed;
            if (x1_FileObjectDataSystem->state[panel->slot] == FILE_SLOT_EXISTING)
                panel->body.numbers[0].format = 2;
            else
                panel->body.numbers[0].format = 11;
            panel->body.numbers[1].value = entry->money;
            panel->body.numbers[1].x1_digits = 9;
            panel->body.numbers[1].format = 14;
            {
                ENumberMainData *number = panel->body.numbers;
                for (i = 0; i < 2; ++i) {
                    int row_offset = i * 9;
                    panel->body.numbers[i].x = panel->body.window.x + 72;
                    panel->body.numbers[i].y = panel->body.window.y + row_offset * 2 + 54;
                    x1_eNumberMain(number++);
                }
            }
            panel->body.numbers[2].x1_digits = 1;
            panel->body.numbers[2].value = entry->chapter;
            panel->body.numbers[2].format = 1;
            panel->body.numbers[3].x1_digits = 2;
            panel->body.numbers[3].value = entry->shion_level;
            panel->body.numbers[3].format = 1;
            /* i is 2 after the loop: the level follows the chapter. */
            panel->body.numbers[i + 1].x = panel->body.window.x + 82;
            panel->body.numbers[i + 1].y = panel->body.window.y - 13;
            party_index = 0;
            x1_eNumberMain(&panel->body.numbers[3]);
            party_count = 0;
            for (; party_index < FILE_PARTY_IDS_MAX && entry->party_ids[party_index] != 0; ++party_index) {
                if (++party_count == FILE_PARTY_FACES_MAX)
                    break;
            }
            if (party_count > 0) {
                FileFaceSprite *face = panel->body.faces;
                int column_offset = 0;
                int *member = entry->party_ids;
                party_index = party_count;
                do {
                    x1_eSpriteSet(&face->set, (short)x1_MenuFaceEpidGet(*member++, 1));
                    face->set.x = panel->body.window.x + column_offset * 4 + 196;
                    face->set.work = panel->body.window.style + 2;
                    face->set.y = panel->body.window.y + 58;
                    x1_eSpriteMain(&face->draw);
                    face++;
                    column_offset += 5;
                    --party_index;
                } while (party_index != 0);
            }
            panel->tab.ribbon.x = panel->x;
            panel->tab.ribbon.y = panel->y - 14;
            FileRibbonLook(&panel->tab.ribbon, panel->slot == FILE_ENTRY_AUTOSAVE);
            x1_eRibbonMain(&panel->tab.ribbon);
            panel->tab.label.x = panel->x + 8;
            panel->tab.label.y = panel->y - 14;
            panel->tab.label.render.text = panel->slot == FILE_ENTRY_AUTOSAVE ? fileAutoLabel : x1_slotNumberText;
            FileTagLook(&panel->tab.label, panel->slot == FILE_ENTRY_AUTOSAVE);
            x1_eTagFontMain(&panel->tab.label);
            if (panel->slot == FILE_ENTRY_AUTOSAVE) {
                /* PORT: the autosave has no number; its age stands at the right of the title line. */
                int x = panel->body.window.x + panel->body.window.width - 6 - fileAutoNoteWidth;

                for (i = 0; i < fileAutoNotePieces; ++i) {
                    panel->tab.note[i].render.text = fileAutoNoteText[i];
                    panel->tab.note[i].x = x;
                    panel->tab.note[i].y = panel->body.window.y - 14;
                    FileTagLook(&panel->tab.note[i], 1);
                    x1_eTagFontMain(&panel->tab.note[i]);
                    x += x1_endPrintTagFontWidth(fileAutoNoteText[i]);
                }
            } else {
                panel->tab.number.x1_digits = 2;
                panel->tab.number.value = panel->slot + 1;
                panel->tab.number.format = 1;
                panel->tab.number.x = panel->tab.label.x + 30;
                panel->tab.number.y = panel->tab.label.y + 2;
                x1_eNumberMain(&panel->tab.number);
            }
            panel->thumbnail.x1_image = entry->jpeg != 0 ? entry->jpeg->x1_image : 0;
            panel->thumbnail.x = panel->x + 16;
            panel->thumbnail.y = panel->y + 1;
            panel->thumbnail.color = panel->color + 2;
            panel->thumbnail.channels[0] = panel->thumbnail.channels[1] = panel->thumbnail.channels[2] =
                panel->thumbnail.channels[3] = -128;
            x1_endPrintExtFunc(panel->thumbnail.color, END_PRINT_CMD_THUMBNAIL, &panel->thumbnail);
            break;
        } while (0);
    }
}

/*
 * Drives the slot-list panels: slides them in when the slot list opens, moves
 * them through browse, expand, scroll and close, and draws the visible ones.
 */
static void tskFileData(TskObject *task, void *data) {
    int i;
    int complete;
    short entrance_x;
    short entrance_y;
    short exit_x;
    short exit_y;
    short expanded_y;
    short closing_x;
    struct FileDataContext *view = data;

    switch (task->state) {
    case 0: {
        int offscreen_x = FILE_PANEL_OFFSCREEN_X;

        view->work = 0xffff00;
        for (i = 0; i < FILE_PANELS_MAX; ++i) {
            view->panels[i].color = view->work;
            view->panels[i].y = FILE_PANEL_TOP + i * FILE_PANEL_PITCH;
            view->panels[i].x = offscreen_x;
            view->panels[i].slot = 0;
            view->panels[i].state = 0;
            view->panels[i].visible = 0;
        }
        view->panels[3].x = FILE_PANEL_X;
        x1_eCursolSet(&view->x1_cursor, 0);
        view->x1_cursor.work = view->work + 2;
        view->x1_cursor.state = 32;
        view->visible = 0;
        view->initial_value = 0;
        view->initial_flags = 0;
        view->state = FILE_PANEL_HIDDEN;
        view->extra_panel = 0;
        return;
    }
    case 2:
        if (x1_StepDrawRun) {
            /* The panels draw where the picture has reached on the way the last pass moved them. */
            for (i = 0; i < FILE_PANELS_MAX; ++i) {
                x1_StepShownAgain(&view->panels[i].x);
                x1_StepShownAgain(&view->panels[i].y);
            }
        }
        switch (x1_StepDrawRun ? -1 : view->state) {
        case FILE_PANEL_HIDDEN: view->visible = 0; view->state = FILE_PANEL_WAIT;
        case FILE_PANEL_WAIT:
            if (x1_FileWork->state == FILE_STATE_SLOT_LIST) {
                view->visible = 1;
                view->state = FILE_PANEL_OPEN;
            }
            break;
        case FILE_PANEL_OPEN:
            for (i = 0; i < FILE_PANELS_VISIBLE; ++i) {
                view->panels[i].y = FILE_PANEL_TOP + i * FILE_PANEL_PITCH;
                view->panels[i].x = FILE_PANEL_ENTER_X;
            }
            view->x1_cursor.state = 32;
            view->state = FILE_PANEL_SLIDE_IN;
        case FILE_PANEL_SLIDE_IN: {
            int panel_index;

            complete = 0;
            entrance_x = FILE_PANEL_X;
            for (panel_index = 0; panel_index < FILE_PANELS_VISIBLE; ++panel_index) {
                x1_MoveSlide(&view->panels[panel_index].x, &entrance_x, 3.0f);
                if (FileSlideAt(&view->panels[panel_index].x, entrance_x)) {
                    entrance_y = FILE_PANEL_TOP + panel_index * FILE_PANEL_PITCH;
                    x1_MoveSlide(&view->panels[panel_index].y, &entrance_y, 3.0f);
                    if (FileSlideAt(&view->panels[panel_index].y, entrance_y))
                        ++complete;
                }
            }
            if (complete == FILE_PANELS_VISIBLE)
                view->state = FILE_PANEL_BROWSE;
            break;
        }
        case FILE_PANEL_SLIDE_OUT: {
            int exit_complete;
            int panel_index;

            exit_complete = 0;
            exit_x = FILE_PANEL_OFFSCREEN_X;
            exit_y = FILE_PANEL_TOP;
            for (panel_index = 0; panel_index < FILE_PANELS_VISIBLE; ++panel_index) {
                if (x1_FileWork->selected_panel != panel_index) {
                    x1_MoveSlide(&view->panels[panel_index].x, &exit_x, 3.0f);
                    if (FileSlideAt(&view->panels[panel_index].x, exit_x))
                        ++exit_complete;
                } else {
                    x1_MoveSlide(&view->panels[panel_index].y, &exit_y, 3.0f);
                    if (FileSlideAt(&view->panels[panel_index].y, exit_y))
                        ++exit_complete;
                }
            }
            if (exit_complete == FILE_PANELS_VISIBLE)
                view->state = FILE_PANEL_EXPANDED;
            break;
        }
        case FILE_PANEL_EXPAND: {

            expanded_y = 112;
            x1_MoveSlide(&view->panels[x1_FileWork->selected_panel].y, &expanded_y, 3.0f);
            if (FileSlideAt(&view->panels[x1_FileWork->selected_panel].y, expanded_y))
                view->state = FILE_PANEL_EXPANDED;
            break;
        }
        case FILE_PANEL_CLOSE: {
            int exit_complete;
            int panel_index;

            exit_complete = 0;
            closing_x = FILE_PANEL_OFFSCREEN_X;
            for (panel_index = 0; panel_index < FILE_PANELS_VISIBLE; ++panel_index) {
                x1_MoveSlide(&view->panels[panel_index].x, &closing_x, 3.0f);
                if (FileSlideAt(&view->panels[panel_index].x, closing_x))
                    ++exit_complete;
            }
            if (exit_complete == FILE_PANELS_VISIBLE)
                view->state = FILE_PANEL_HIDDEN;
            break;
        }
        /* Picks the next panel state from the file state, and scrolls the panels. */
        case FILE_PANEL_BROWSE:
            switch (x1_FileWork->state) {
            case FILE_STATE_SELECT_DEVICE:
            case FILE_STATE_ERROR_REQUEST_FAILED:
            case FILE_STATE_ERROR_NO_CARD:
            case FILE_STATE_ERROR_CANNOT_ACCESS:
            case 147:
            case FILE_STATE_CLOSING: view->state = FILE_PANEL_CLOSE; break;
            case FILE_STATE_SLOT_REJECTED:
            case FILE_STATE_CONFIRM_SLOT: view->state = FILE_PANEL_SLIDE_OUT; break;
            case FILE_STATE_SAVE_WRITE:
            case FILE_STATE_SAVE_CREATE:
            case FILE_STATE_SAVE_DONE:
            case FILE_STATE_LOAD_READ: view->state = FILE_PANEL_EXPAND; break;
            }
            if (x1_FileWork->scroll_direction) {
                int scroll_speed;
                int scroll_index;

                for (scroll_index = 0; scroll_index < FILE_PANELS_VISIBLE; ++scroll_index) {
                    int direction = x1_FileWork->scroll_direction;

                    view->panels[scroll_index].y += direction * FILE_PANEL_PITCH;
                }
                {
                    FileWorkBlock *scroll_work = x1_FileWork;

                    view->panels[3].x = FILE_PANEL_X;
                    if (scroll_work->scroll_direction < 0)
                        view->panels[3].y = 288;
                    else
                        view->panels[3].y = FILE_PANEL_TOP;
                    scroll_speed = FILE_SCROLL_SPEED;
                    if (scroll_work->fast_scroll)
                        scroll_speed = FILE_SCROLL_SPEED_FAST;
                    /* The slots moved by one panel above, so the picture goes on from there by the step. */
                    for (scroll_index = 0; scroll_index < FILE_PANELS_MAX; ++scroll_index) {
                        short scroll_from = view->panels[scroll_index].y;

                        view->panels[scroll_index].y += scroll_speed * -x1_FileWork->scroll_direction;
                        x1_StepShownMove(&view->panels[scroll_index].y, scroll_from, view->panels[scroll_index].y);
                    }
                }
                view->extra_panel = 1;
                view->state = FILE_PANEL_SCROLL;
            }
            break;
        case FILE_PANEL_EXPANDED:
            switch (x1_FileWork->state) {
            case FILE_STATE_ERROR_REQUEST_FAILED:
            case FILE_STATE_ERROR_NO_CARD:
            case FILE_STATE_ERROR_CANNOT_ACCESS:
            case 147:
            case FILE_STATE_ERROR_HDD_TOO_MANY_SAVES:
            case FILE_STATE_ERROR_HDD_TOO_MANY_FOLDERS:
            case FILE_STATE_ERROR_HDD_NO_SPACE:
            case 151:
            case 152: view->state = FILE_PANEL_CLOSE; break;
            case FILE_STATE_CLOSING: view->state = FILE_PANEL_CLOSE; break;
            case FILE_STATE_SAVE_WRITE:
            case FILE_STATE_SAVE_CREATE:
            case FILE_STATE_SAVE_DONE: view->state = FILE_PANEL_EXPAND; break;
            case FILE_STATE_SLOT_LIST: view->state = FILE_PANEL_SLIDE_IN; break;
            }
            break;
        case FILE_PANEL_SCROLL: {
            int scroll_speed = FILE_SCROLL_SPEED;
            int scroll_done = 0;

            if (x1_FileWork->fast_scroll)
                scroll_speed = FILE_SCROLL_SPEED_FAST;

            for (i = 0; i < FILE_PANELS_MAX; ++i) {
                short scroll_from = view->panels[i].y;

                view->panels[i].y += scroll_speed * -x1_FileWork->scroll_direction;
                if (i == 0)
                    scroll_done = view->panels[0].y == FILE_PANEL_TOP;
                x1_StepShownMove(&view->panels[i].y, scroll_from, view->panels[i].y);
            }
            if (scroll_done) {
                view->extra_panel = 0;
                view->state = FILE_PANEL_BROWSE;
                x1_FileWork->scroll_direction = 0;
            }
            break;
        }
        }
        if (view->visible) {
            FileWorkBlock *work;

            for (i = 0; i < FILE_PANELS_VISIBLE && !x1_StepDrawRun; ++i)
                view->panels[i].slot = x1_FileObjectDataNoGet(x1_FileWork->current_slot, i);
            if (view->extra_panel && !x1_StepDrawRun) {
                if (x1_FileWork->scroll_direction < 0)
                    view->panels[3].slot = x1_FileObjectDataNoGet(x1_FileWork->current_slot, 3);
                else
                    view->panels[3].slot = x1_FileObjectDataNoGet(x1_FileWork->current_slot, -1);
            }
            /* The clip covers the whole picture, which a wide picture has beyond the original's 512 on each side. */
            view->clip.x = -x1_frame_picture_extend();
            view->clip.y = 48;
            view->clip.color = view->work;
            view->clip.width = 512 + 2 * x1_frame_picture_extend();
            view->clip.height = 336;
            x1_endPrintExtFunc(view->work, END_PRINT_CMD_SCISSOR_SET, &view->clip);
            x1_endPrintExtFunc(view->work, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_SET, &view->clip);
            for (i = 0; i < view->extra_panel + FILE_PANELS_VISIBLE; ++i) {
                view->panels[i].visible = 1;
                x1_FileThumbnailDisp(&view->panels[i]);
            }
            work = x1_FileWork;
            view->x1_cursor.x = view->panels[work->selected_panel].x;
            view->x1_cursor.y = view->panels[work->selected_panel].y + 32;
            x1_eCursolMain(&view->x1_cursor);
            x1_endPrintExtFunc(view->work, END_PRINT_CMD_SCISSOR_RESET, 0);
            x1_endPrintExtFunc(view->work, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_SCISSOR_RESET, 0);
        }
        break;
    }
}

/*
 * Runs the file menu state machine for one frame: applies the pending command,
 * waits out dispatch_delay, then runs the handler of FileWork->state.
 */
void x1_MenuFile(void) {
    unsigned char delay;
    unsigned char state;
    int card_status;
    union FileCardStatus *card;
    McRequestArguments card_request;
    union {
        struct HddExistRequest exist;
        struct HddCheckState create;
        struct HddLoadRequest load;
        struct HddSaveRequest save;
    } hdd_request;

    if (x1_FileWork->state != x1_FileWork->command) {
        x1_FileWork->state = x1_FileWork->command;
        x1_FileWork->input_flags |= FILE_INPUT_ENTER;
    } else {
        x1_FileWork->input_flags &= 0xfe;
    }
    x1_FileWork->card.word = x1_xglMcMain();
    delay = x1_FileWork->dispatch_delay;
    if (delay != 0) {
        x1_FileWork->dispatch_delay = delay - 1;
        return;
    }
    state = x1_FileWork->state;
    switch (state) {
    case FILE_STATE_SELECT_DEVICE:
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            /* PORT: there is no device to choose. The saves are in one folder, the card of
             * port 0 (see FileMenuState), so the first time the screen takes it without showing
             * the list of the two card slots. Every way back to that list (Cancel in the slot
             * list, the end of an error message) closes the screen, as its Cancel row did. */
            x1_FileWork->use_hdd = 0;
            x1_FileWork->card_number = 0;
            x1_FileWork->device_selection = 0;
            x1_FileWork->hide_selection = 1;
            if (!fileDeviceTaken) {
                fileDeviceTaken = 1;
                x1_FileWork->command = FILE_STATE_CHECK_DEVICE;
            } else {
                x1_FileWork->command = FILE_STATE_CLOSING;
                if (x1_FileWork->text_index == FILE_MODE_LOAD) {
                    x1_FileWork->result = 1;
                }
            }
        }
        break;
    /* Reads the free space and save directory of the chosen device, then picks the next state. */
    case FILE_STATE_CHECK_DEVICE: {
        int hdd_slot;
        int card_slot;
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            if (x1_FileWork->use_hdd) {
                x1_FileWork->dispatch_delay = FILE_DELAY_SHORT;
                x1_FileWork->available_blocks = x1_xglHddMcGetFree();
            } else {
                x1_xglMcRequest(x1_FileWork->card_number, MC_REQUEST_FREE_SPACE, 0, &x1_FileWork->available_blocks);
                card_request.slot = -1;
                card_request.buffer = x1_FileExistCheckWork;
                x1_xglMcRequest(x1_FileWork->card_number, MC_REQUEST_DIRECTORY, &card_request, &x1_FileWork->directory_result);
                x1_FileWork->menu_substate = 0;
            }
        } else if (x1_FileWork->use_hdd) {
            if (x1_FileWork->available_blocks < 0) {
                if (x1_FileWork->text_index == FILE_MODE_SAVE) {
                    switch (x1_FileWork->available_blocks) {
                    case HDD_CHECK_ACCESS: x1_FileWork->command = FILE_STATE_ERROR_CANNOT_ACCESS; break;
                    case HDD_CHECK_TOO_MANY_FOLDERS: x1_FileWork->command = FILE_STATE_ERROR_HDD_TOO_MANY_FOLDERS; break;
                    case HDD_CHECK_TOO_MANY_SAVES: x1_FileWork->command = FILE_STATE_ERROR_HDD_TOO_MANY_SAVES; break;
                    case HDD_CHECK_NO_SPACE: x1_FileWork->command = FILE_STATE_ERROR_HDD_NO_SPACE; break;
                    }
                } else {
                    switch (x1_FileWork->available_blocks) {
                    case HDD_CHECK_ACCESS: x1_FileWork->command = FILE_STATE_ERROR_CANNOT_ACCESS; break;
                    case HDD_CHECK_TOO_MANY_FOLDERS:
                    case HDD_CHECK_TOO_MANY_SAVES:
                    case HDD_CHECK_NO_SPACE: x1_FileWork->command = FILE_STATE_NO_SAVE_DATA; break;
                    }
                }
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                x1_FileWork->dispatch_delay = FILE_DELAY_LONG;
                break;
            }
            hdd_request.exist.card = -1;
            hdd_request.exist.found = x1_FileExistCheckWork;
            x1_FileWork->directory_result = x1_xglHddMcExist(&hdd_request.exist);
            if (x1_FileWork->directory_result == 0) {
                if (x1_FileWork->text_index == FILE_MODE_SAVE) {
                    if (x1_FileWork->available_blocks < FILE_HDD_SAVE_KB) {
                        x1_FileWork->command = FILE_STATE_NO_CARD_SPACE;
                        x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                    } else {
                        for (hdd_slot = 0; hdd_slot < FILE_SLOT_COUNT; hdd_slot++) {
                            if (x1_FileWork->available_blocks >= FILE_HDD_SAVE_KB) {
                                x1_FileObjectDataSystem->state[hdd_slot] = FILE_SLOT_NEW;
                                x1_FileWork->available_blocks -= FILE_HDD_SAVE_KB;
                            } else {
                                x1_FileObjectDataSystem->state[hdd_slot] = FILE_SLOT_FULL;
                            }
                        }
                        x1_FileExistCheckWork[MC_LATEST_SLOT_INDEX] = 0;
                        x1_FileWork->command = FILE_STATE_LOAD_SLOTS;
                    }
                } else {
                    x1_FileWork->command = FILE_STATE_NO_SAVE_DATA;
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                }
            } else if (x1_FileWork->directory_result < 0) {
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                x1_FileWork->command = FILE_STATE_ERROR_CANNOT_ACCESS;
            } else {
                x1_FileWork->selected_slot = 0;
                x1_FileWork->slot_count = FILE_SLOT_COUNT;
                if (x1_FileWork->directory_result == 0 && x1_FileWork->available_blocks < FILE_HDD_SAVE_KB) {
                    if (x1_FileWork->text_index == FILE_MODE_SAVE) {
                        x1_FileWork->command = FILE_STATE_NO_CARD_SPACE;
                    } else {
                        x1_FileWork->command = FILE_STATE_NO_SAVE_DATA;
                    }
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                    break;
                }
                for (hdd_slot = 0; hdd_slot < FILE_SLOT_COUNT; hdd_slot++) {
                    if (x1_FileExistCheckWork[hdd_slot] != 0) {
                        x1_FileObjectDataSystem->state[hdd_slot] = FILE_SLOT_EXISTING;
                    } else if (x1_FileWork->available_blocks >= FILE_HDD_SAVE_KB) {
                        x1_FileObjectDataSystem->state[hdd_slot] = FILE_SLOT_NEW;
                        x1_FileWork->available_blocks -= FILE_HDD_SAVE_KB;
                    } else {
                        x1_FileObjectDataSystem->state[hdd_slot] = FILE_SLOT_FULL;
                    }
                }
                if (x1_FileWork->text_index == FILE_MODE_SAVE) {
                    x1_FileWork->command = FILE_STATE_LOAD_SLOTS;
                } else {
                    switch (x1_FileWork->directory_result) {
                    default: x1_FileWork->command = FILE_STATE_LOAD_SLOTS; break;
                    case 0:
                        x1_FileWork->command = FILE_STATE_NO_SAVE_DATA;
                        x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                        break;
                    }
                }
            }
        } else {
            card = &x1_FileWork->card;
            card_status = card->status[x1_FileWork->card_number];
            switch (card_status) {
            case MC_STATUS_READY:
                if (x1_FileWork->menu_substate != 0) {
                    x1_FileWork->selected_slot = 0;
                    x1_FileWork->slot_count = FILE_SLOT_COUNT;
                    if (x1_FileWork->directory_result == 0 && x1_FileWork->available_blocks < FILE_CARD_SAVE_KB) {
                        if (x1_FileWork->text_index == FILE_MODE_SAVE) {
                            x1_FileWork->command = FILE_STATE_NO_CARD_SPACE;
                        } else {
                            x1_FileWork->command = FILE_STATE_NO_SAVE_DATA;
                        }
                        x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                        break;
                    } else {
                        for (card_slot = 0; card_slot < FILE_SLOT_COUNT; card_slot++) {
                            if (x1_FileExistCheckWork[card_slot] != 0) {
                                x1_FileObjectDataSystem->state[card_slot] = FILE_SLOT_EXISTING;
                            } else if (x1_FileWork->available_blocks >= FILE_CARD_SAVE_KB) {
                                x1_FileObjectDataSystem->state[card_slot] = FILE_SLOT_NEW;
                                x1_FileWork->available_blocks -= FILE_CARD_SAVE_KB;
                            } else {
                                x1_FileObjectDataSystem->state[card_slot] = FILE_SLOT_FULL;
                            }
                        }
                        if (x1_FileWork->directory_result < 0) {
                            x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                            x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                        } else {
                            if (x1_FileWork->text_index == FILE_MODE_SAVE) {
                                x1_FileWork->command = FILE_STATE_LOAD_SLOTS;
                            } else {
                                switch (x1_FileWork->directory_result) {
                                default: x1_FileWork->command = FILE_STATE_LOAD_SLOTS; break;
                                case 0:
                                    /* PORT: an autosave alone is a save to load. */
                                    if (x1_autosave_slot_state(0) == ZSV_SLOT_VALID) {
                                        x1_FileWork->command = FILE_STATE_LOAD_SLOTS;
                                        break;
                                    }
                                    x1_FileWork->command = FILE_STATE_NO_SAVE_DATA;
                                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                                    break;
                                }
                            }
                        }
                    }
                }
                x1_FileWork->menu_substate = 1;
                break;
            case MC_STATUS_NONE:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            case MC_STATUS_BUSY: break;
            default:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            }
        }
        break;
    }
    case FILE_STATE_DONE: break;
    /* Loads every slot of the chosen device, then opens the slot list. */
    case FILE_STATE_LOAD_SLOTS:
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            x1_FileWork->selected_slot = x1_FileExistCheckWork[MC_LATEST_SLOT_INDEX];
            x1_FileWork->panel_count = FILE_PANELS_VISIBLE;
            x1_FileWork->selected_panel = 0;
            x1_FileWork->scroll_direction = 0;
            x1_FileWork->current_slot = x1_FileWork->selected_slot;
            x1_FileObjectDataClear();
            /* PORT: the autosave entry before slot 1, and in the load screen the cursor on it when it
             * is the newest save. */
            fileAutoShown = !x1_FileWork->use_hdd && x1_autosave_entry_shown();
            if (fileAutoShown) {
                FileAutosaveEntryLoad();
                if (x1_FileWork->text_index == FILE_MODE_LOAD &&
                    x1_FileObjectDataSystem->state[FILE_ENTRY_AUTOSAVE] == FILE_SLOT_EXISTING &&
                    (x1_FileWork->directory_result == 0 || x1_autosave_newer_than(x1_FileWork->selected_slot))) {
                    x1_FileWork->selected_slot = FILE_ENTRY_AUTOSAVE;
                    x1_FileWork->current_slot = FILE_ENTRY_AUTOSAVE;
                } else if (x1_FileWork->selected_slot == 0) {
                    /* A list that opens on slot 1 shows the autosave above it. */
                    x1_FileWork->current_slot = FILE_ENTRY_AUTOSAVE;
                    x1_FileWork->selected_panel = 1;
                }
            }
            x1_FileObjectDataSystem->first_slot = x1_FileWork->current_slot;
        } else if (x1_FileWork->use_hdd) {
            int load_result = x1_FileObjectAllLoad();
            if (load_result == 0) {
                if (x1_FileWork->hdd_result >= 0) {
                    x1_FileWork->slot_count = FILE_SLOT_COUNT;
                    x1_FileObjectJpegSet();
                    x1_FileWork->command = FILE_STATE_SLOT_LIST;
                    x1_FileWork->dispatch_delay = FILE_DELAY_SHORT;
                }
            }
            if (x1_FileWork->hdd_result != 0) {
                x1_FileWork->command = FILE_STATE_ERROR_CANNOT_ACCESS;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
            }
        } else {
            unsigned short loaded_card_status;
            int load_result = x1_FileObjectAllLoad();
            if (load_result == 0) {
                if (x1_FileWork->hdd_result >= 0) {
                    x1_FileWork->slot_count = FILE_SLOT_COUNT;
                    x1_FileObjectJpegSet();
                    x1_FileWork->command = FILE_STATE_SLOT_LIST;
                    x1_FileWork->dispatch_delay = FILE_DELAY_SHORT;
                }
            }
            if (x1_FileWork->hdd_result >= 0) {
                break;
            }
            card = &x1_FileWork->card;
            loaded_card_status = card->status[x1_FileWork->card_number];
            switch (loaded_card_status) {
            default:
                x1_FileWork->command = FILE_STATE_ERROR_CANNOT_ACCESS;
                x1_FileWork->slot_count = 0;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            case MC_STATUS_BUSY: break;
            case MC_STATUS_NONE:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            }
        }
        break;
    /* Browses the slot list: the pad moves the cursor, circle picks a slot, cross returns to the device list. */
    case FILE_STATE_SLOT_LIST: {
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            x1_FileWork->scroll_direction = 0;
        }
        if ((x1_FileWork->input_flags & FILE_INPUT_SKIP) == 0) {
            if (x1_FileWork->scroll_direction == 0) {
                unsigned short action = 0;

                if (x1_FileWork->fast_scroll != 0) {
                    if (x1_FileWork->scroll_repeat_count == FILE_FAST_SCROLL_STEPS) {
                        x1_FileWork->fast_scroll = 0;
                    } else {
                        x1_FileWork->scroll_repeat_count++;
                        action = x1_FileWork->scroll_repeat_direction < 0 ? PAD_UP : PAD_DOWN;
                    }
                    x1_FileWork->menu_substate = 0;
                } else {
                    if (x1_FileWork->menu_substate == 0) {
                        u16 menu_input = x1_PadData[0].directions;

                        if (menu_input & PAD_UP) {
                            if (x1_FileWork->selected_panel == 0 || (x1_PadData[0].direction_repeated & PAD_UP)) {
                                action = PAD_UP;
                            }
                        } else if (menu_input & PAD_DOWN) {
                            if (x1_FileWork->selected_panel == FILE_PANELS_VISIBLE - 1 ||
                                (x1_PadData[0].direction_repeated & PAD_DOWN)) {
                                action = PAD_DOWN;
                            }
                        } else {
                            action = PAD_CROSS;
                            if ((menu_input & PAD_CROSS) == 0) {
                                action = menu_input & PAD_CIRCLE;
                            }
                        }
                        if (action != 0) {
                            x1_FileWork->menu_substate = FILE_INPUT_REPEAT_DELAY;
                        }
                    } else {
                        x1_FileWork->menu_substate--;
                    }
                }
                if (action == PAD_UP) {
                    x1_FileWork->selected_slot = x1_FileObjectDataNoGet(x1_FileWork->selected_slot, -1);
                    if (x1_FileWork->selected_panel == 0) {
                        x1_FileWork->scroll_direction = -1;
                        x1_FileWork->current_slot = x1_FileObjectDataNoGet(x1_FileWork->current_slot, -1);
                        x1_FileObjectJpegSet();
                    } else {
                        x1_FileWork->selected_panel--;
                    }
                    x1_xglSoundEffectNormalID(FILE_SE_CURSOR, 0);
                }
                if (action == PAD_DOWN) {
                    x1_FileWork->selected_slot = x1_FileObjectDataNoGet(x1_FileWork->selected_slot, 1);
                    if (x1_FileWork->selected_panel == x1_FileWork->panel_count - 1) {
                        x1_FileWork->scroll_direction = 1;
                        x1_FileWork->current_slot = x1_FileObjectDataNoGet(x1_FileWork->current_slot, 1);
                        x1_FileObjectJpegSet();
                    } else {
                        x1_FileWork->selected_panel++;
                    }
                    x1_xglSoundEffectNormalID(FILE_SE_CURSOR, 0);
                }
                if (action == PAD_CROSS) {
                    x1_FileWork->command = FILE_STATE_SELECT_DEVICE;
                    x1_xglSoundEffectNormalID(FILE_SE_CANCEL, 0);
                }
                if (action == PAD_CIRCLE && x1_FileWork->selected_slot == FILE_ENTRY_AUTOSAVE &&
                    (x1_FileWork->text_index == FILE_MODE_SAVE ||
                     x1_FileObjectDataSystem->state[FILE_ENTRY_AUTOSAVE] != FILE_SLOT_EXISTING)) {
                    /* PORT: the autosave entry is only loaded from, and only when it holds a save. */
                    x1_FileWork->command = FILE_STATE_SLOT_REJECTED;
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                } else if (action == PAD_CIRCLE) {
                    unsigned char object_status = x1_FileObjectDataSystem->state[x1_FileWork->selected_slot];
                    switch (object_status) {
                    case FILE_SLOT_NEW:
                        if (x1_FileWork->text_index == FILE_MODE_SAVE) {
                            x1_FileWork->command = FILE_STATE_CONFIRM_SLOT;
                            x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                        } else {
                            x1_FileWork->command = FILE_STATE_SLOT_REJECTED;
                            x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                        }
                        break;
                    case FILE_SLOT_FULL:
                    case FILE_SLOT_CORRUPT:
                        x1_FileWork->command = FILE_STATE_SLOT_REJECTED;
                        x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                        break;
                    default:
                        if (x1_FileWork->text_index == FILE_MODE_SAVE) {
                            x1_FileWork->command = FILE_STATE_CONFIRM_SLOT;
                            x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                        } else {
                            signed char selected_slot = x1_FileWork->selected_slot;
                            FileObjectEntryView *selected_entry = &x1_FileObjectData[selected_slot];
                            if (selected_entry->map_number == FILE_UNIT_MAP_NO) {
                                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                            } else {
                                x1_FileWork->command = FILE_STATE_CONFIRM_SLOT;
                                x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                            }
                        }
                        break;
                    }
                }
            } else {
                x1_FileWork->menu_substate = 0;
            }
        }
        if (x1_FileWork->use_hdd == 0) {
            card = &x1_FileWork->card;
            card_status = card->status[x1_FileWork->card_number];
            switch (card_status) {
            case MC_STATUS_READY:
            case MC_STATUS_BUSY: break;
            case MC_STATUS_NONE:
            default:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            }
        }
        break;
    }
    case FILE_STATE_SLOT_REJECTED: {
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            x1_FileWork->dispatch_delay = FILE_DELAY_SHORT;
        } else if (x1_FileWork->use_hdd) {
            if (x1_PadData[0].pressed & PAD_CIRCLE) {
                x1_FileWork->command = FILE_STATE_SLOT_LIST;
                x1_FileWork->dispatch_delay = FILE_DELAY_SHORT;
                x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
            }
        } else {
            card = &x1_FileWork->card;
            card_status = card->status[x1_FileWork->card_number];
            switch (card_status) {
            case MC_STATUS_READY:
                if (x1_PadData[0].pressed & PAD_CIRCLE) {
                    x1_FileWork->command = FILE_STATE_SLOT_LIST;
                    x1_FileWork->dispatch_delay = FILE_DELAY_SHORT;
                    x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                }
                break;
            case MC_STATUS_BUSY: break;
            case MC_STATUS_NONE:
            default:
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                break;
            }
        }
        break;
    }
    case FILE_STATE_CONFIRM_SLOT: {
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            x1_FileWork->dispatch_delay = 10;
            if (x1_FileWork->text_index == FILE_MODE_SAVE) {
                x1_FileWork->action_selection = FILE_CHOICE_NO;
            } else {
                x1_FileWork->action_selection = FILE_CHOICE_YES;
            }
            if (!x1_FileWork->use_hdd) {
                x1_xglMcRequest(x1_FileWork->card_number, MC_REQUEST_FREE_SPACE, 0, &x1_FileWork->available_blocks);
            }
        } else if (x1_FileWork->use_hdd) {
            if (!(x1_FileWork->input_flags & FILE_INPUT_SKIP)) {
                x1_FileWork->action_selection = x1_MenuSelectMove(x1_FileWork->action_selection, FILE_CONFIRM_ROWS, 0);
                if (x1_PadData[0].pressed & PAD_CIRCLE) {
                    if (x1_FileWork->action_selection == FILE_CHOICE_YES) {
                        if (x1_FileWork->text_index != FILE_MODE_SAVE) {
                            x1_FileWork->command = FILE_STATE_LOAD_READ;
                        } else {
                            switch (x1_FileObjectDataSystem->state[x1_FileWork->selected_slot]) {
                            case FILE_SLOT_NEW: x1_FileWork->command = FILE_STATE_SAVE_CREATE; break;
                            default: x1_FileWork->command = FILE_STATE_SAVE_CREATE; break;
                            }
                        }
                        x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                    } else {
                        x1_FileWork->command = FILE_STATE_SLOT_LIST;
                        x1_FileWork->dispatch_delay = FILE_DELAY_SHORT;
                        x1_xglSoundEffectNormalID(FILE_SE_CANCEL, 0);
                    }
                }
                if (x1_PadData[0].pressed & PAD_CROSS) {
                    x1_FileWork->command = FILE_STATE_SLOT_LIST;
                    x1_FileWork->dispatch_delay = FILE_DELAY_SHORT;
                    x1_xglSoundEffectNormalID(FILE_SE_CANCEL, 0);
                }
            }
        } else {
            card = &x1_FileWork->card;
            card_status = card->status[x1_FileWork->card_number];
            switch (card_status) {
            case MC_STATUS_NONE:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            case MC_STATUS_READY:
                if (!(x1_FileWork->input_flags & FILE_INPUT_SKIP)) {
                    x1_FileWork->action_selection = x1_MenuSelectMove(x1_FileWork->action_selection, FILE_CONFIRM_ROWS, 0);
                    if (x1_PadData[0].pressed & PAD_CIRCLE) {
                        if (x1_FileWork->action_selection == FILE_CHOICE_YES) {
                            if (x1_FileWork->text_index != FILE_MODE_SAVE) {
                                x1_FileWork->command = FILE_STATE_LOAD_READ;
                            } else if (x1_FileObjectDataSystem->state[x1_FileWork->selected_slot] != FILE_SLOT_NEW ||
                                       x1_FileWork->available_blocks >= FILE_CARD_SAVE_KB) {
                                x1_FileWork->command = FILE_STATE_SAVE_CREATE;
                            } else {
                                x1_FileWork->command = FILE_STATE_NO_CARD_SPACE;
                            }
                            x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                        } else {
                            x1_FileWork->command = FILE_STATE_SLOT_LIST;
                            x1_FileWork->dispatch_delay = FILE_DELAY_SHORT;
                            x1_xglSoundEffectNormalID(FILE_SE_CANCEL, 0);
                        }
                    }
                    if (x1_PadData[0].pressed & PAD_CROSS) {
                        x1_FileWork->dispatch_delay = FILE_DELAY_SHORT;
                        x1_FileWork->command = FILE_STATE_SLOT_LIST;
                        x1_xglSoundEffectNormalID(FILE_SE_CANCEL, 0);
                    }
                }
                break;
            case MC_STATUS_BUSY: break;
            default: x1_FileWork->command = FILE_STATE_ERROR_REQUEST_FAILED; break;
            }
        }
        break;
    }
    /* Writes the save data to the selected slot, then updates the free space and the slot states: empty slots that fit
     * another save are marked new. */
    case FILE_STATE_SAVE_WRITE: {
        int hdd_existing_slot;
        int card_existing_slot;
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            if (x1_FileWork->use_hdd) {
                x1_FileWork->dispatch_delay = FILE_DELAY_LONG;
            } else {
                card_request.slot = x1_FileWork->selected_slot;
                card_request.buffer = x1_SaveData;
                card_request.size = MC_SAVE_DATA_SIZE;
                x1_xglMcRequest(x1_FileWork->card_number, MC_REQUEST_SAVE, &card_request, &x1_FileWork->hdd_result);
                x1_xglMcRequest(x1_FileWork->card_number, MC_REQUEST_FREE_SPACE, 0, &x1_FileWork->available_blocks);
                x1_FileWork->menu_substate = 0;
                FileGaugeDraw();
            }
        } else if (x1_FileWork->use_hdd) {
            hdd_request.save.card = x1_FileWork->selected_slot;
            hdd_request.save.data = x1_SaveData;
            hdd_request.save.size = MC_SAVE_DATA_SIZE;
            x1_FileWork->directory_result = x1_xglHddMcSave(&hdd_request.save);
            if (x1_FileWork->directory_result != 0) {
                x1_FileWork->command = FILE_STATE_ERROR_REQUEST_FAILED;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
            } else {
                x1_xglSoundEffectNormalID(FILE_SE_SAVE_DONE, 0);
                x1_FileWork->available_blocks = x1_xglHddMcGetFree();
                *x1_FileSaveData = *FileSaveBlock();
                hdd_existing_slot = 0;
                x1_FileObjectDataInput(x1_FileWork->selected_slot, FILE_SLOT_EXISTING);
                x1_FileObjectDataSystem->state[x1_FileWork->selected_slot] = FILE_SLOT_EXISTING;
                x1_FileObjectJpegDecChange(x1_FileWork->selected_slot);
                for (; hdd_existing_slot < FILE_SLOT_COUNT; hdd_existing_slot++) {
                    if (x1_FileObjectDataSystem->state[hdd_existing_slot] == FILE_SLOT_NEW) {
                        x1_FileWork->available_blocks -= FILE_HDD_SAVE_KB;
                    }
                }
                for (hdd_existing_slot = 0; hdd_existing_slot < FILE_SLOT_COUNT; hdd_existing_slot++) {
                    if (x1_FileObjectDataSystem->state[hdd_existing_slot] == FILE_SLOT_FULL &&
                        x1_FileWork->available_blocks >= FILE_HDD_SAVE_KB) {
                        x1_FileObjectDataInput(hdd_existing_slot, FILE_SLOT_NEW);
                        x1_FileObjectDataSystem->state[hdd_existing_slot] = FILE_SLOT_NEW;
                        x1_FileObjectJpegDecChange(hdd_existing_slot);
                        x1_FileWork->available_blocks -= FILE_HDD_SAVE_KB;
                    }
                }
                x1_FileWork->command = FILE_STATE_SAVE_DONE;
            }
        } else {
            card = &x1_FileWork->card;
            card_status = card->status[x1_FileWork->card_number];
            if (card_status != MC_STATUS_READY) {
                if (card_status != MC_STATUS_BUSY) {
                    x1_FileWork->command = FILE_STATE_ERROR_REQUEST_FAILED;
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                } else {
                    FileGaugeDraw();
                }
            } else if (x1_FileWork->menu_substate == 0) {
                x1_xglSoundEffectNormalID(FILE_SE_SAVE_DONE, 0);
                *x1_FileSaveData = *FileSaveBlock();
                x1_FileObjectDataInput(x1_FileWork->selected_slot, FILE_SLOT_EXISTING);
                x1_FileObjectDataSystem->state[x1_FileWork->selected_slot] = FILE_SLOT_EXISTING;
                x1_FileObjectJpegDecChange(x1_FileWork->selected_slot);
                x1_FileWork->menu_substate = 1;
                FileGaugeDraw();
            } else {
                for (card_existing_slot = 0; card_existing_slot < FILE_SLOT_COUNT; card_existing_slot++) {
                    if (x1_FileObjectDataSystem->state[card_existing_slot] == FILE_SLOT_NEW) {
                        x1_FileWork->available_blocks -= FILE_CARD_SAVE_KB;
                    }
                }
                for (card_existing_slot = 0; card_existing_slot < FILE_SLOT_COUNT; card_existing_slot++) {
                    if (x1_FileObjectDataSystem->state[card_existing_slot] == FILE_SLOT_FULL &&
                        x1_FileWork->available_blocks >= FILE_CARD_SAVE_KB) {
                        x1_FileObjectDataInput(card_existing_slot, FILE_SLOT_NEW);
                        x1_FileObjectDataSystem->state[card_existing_slot] = FILE_SLOT_NEW;
                        x1_FileObjectJpegDecChange(card_existing_slot);
                        x1_FileWork->available_blocks -= FILE_CARD_SAVE_KB;
                    }
                }
                x1_FileWork->command = FILE_STATE_SAVE_DONE;
            }
        }
        break;
    }
    /* Creates the save folder for the selected slot before the data is written. */
    case FILE_STATE_SAVE_CREATE: {
        int create_result;

        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            if (x1_FileWork->use_hdd) {
                x1_FileWork->menu_substate = FILE_WAIT_FRAMES;
            } else {
                card_request.slot = x1_FileWork->selected_slot;
                card_request.buffer = x1_FileCardDataBuf;
                x1_FileSaveDataPush();
                gauge.x = 128;
                gauge.y = FILE_GAUGE_Y;
                gauge.vertex_attribute = 0xffffffffU;
                gauge.width = FILE_GAUGE_WIDTH;
                gauge.height = FILE_GAUGE_HEIGHT;
                gauge.current = 0;
                gauge.maximum = FILE_CREATE_STEPS;
                gauge.filled_color[0] = FILE_GAUGE_FILLED_RED;
                gauge.filled_color[1] = FILE_GAUGE_FILLED_GREEN;
                gauge.filled_color[2] = FILE_GAUGE_FILLED_BLUE;
                gauge.filled_color[3] = FILE_GAUGE_ALPHA;
                gauge.unfilled_color[0] = FILE_GAUGE_UNFILLED;
                gauge.unfilled_color[1] = FILE_GAUGE_UNFILLED;
                gauge.unfilled_color[2] = FILE_GAUGE_UNFILLED;
                gauge.unfilled_color[3] = FILE_GAUGE_ALPHA;
                x1_xglMcRequest(x1_FileWork->card_number, MC_REQUEST_CREATE, &card_request,
                             &x1_FileWork->directory_result);
                FileGaugeDraw();
                break;
            }
        }
        if (x1_FileWork->use_hdd) {
            if (x1_FileWork->menu_substate == 0) {
                hdd_request.create.status = x1_FileWork->selected_slot;
                hdd_request.create.transfer.bytes = x1_FileCardDataBuf;
                hdd_request.create.dataSize = MC_SAVE_DATA_SIZE;
                x1_FileSaveDataPush();
                create_result = x1_xglHddMcCreate(&hdd_request.create);
                x1_FileWork->directory_result = create_result;
                switch (create_result) {
                case 0: x1_FileWork->command = FILE_STATE_SAVE_WRITE; break;
                case HDD_CREATE_TOO_MANY_SAVES:
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                    x1_FileWork->command = FILE_STATE_ERROR_HDD_TOO_MANY_SAVES;
                    x1_FileWork->dispatch_delay = FILE_DELAY_LONG;
                    break;
                case HDD_CREATE_TOO_MANY_FOLDERS:
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                    x1_FileWork->command = FILE_STATE_ERROR_HDD_TOO_MANY_FOLDERS;
                    x1_FileWork->dispatch_delay = FILE_DELAY_LONG;
                    break;
                case HDD_CREATE_NO_SPACE:
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                    x1_FileWork->command = FILE_STATE_ERROR_HDD_NO_SPACE;
                    x1_FileWork->dispatch_delay = FILE_DELAY_LONG;
                    break;
                default:
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                    x1_FileWork->command = FILE_STATE_ERROR_REQUEST_FAILED;
                    x1_FileWork->dispatch_delay = FILE_DELAY_LONG;
                    break;
                }
            } else {
                x1_FileWork->menu_substate--;
            }
        } else {
            card = &x1_FileWork->card;
            card_status = card->status[x1_FileWork->card_number];
            switch (card_status) {
            default:
                x1_FileWork->command = FILE_STATE_ERROR_REQUEST_FAILED;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            case MC_STATUS_BUSY:
                gauge.current = x1_FileWork->directory_result;
                FileGaugeDraw();
                break;
            case MC_STATUS_READY:
                if (x1_FileWork->directory_result < 0) {
                    x1_FileWork->command = FILE_STATE_ERROR_REQUEST_FAILED;
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                } else {
                    x1_FileWork->command = FILE_STATE_SAVE_WRITE;
                }
                gauge.current = FILE_CREATE_STEPS;
                FileGaugeDraw();
                break;
            }
        }
        break;
    }
    case FILE_STATE_SAVE_DONE: {
        if (x1_FileWork->use_hdd) {
            if (x1_PadData[0].pressed & PAD_CIRCLE) {
                x1_FileWork->command = FILE_STATE_SLOT_LIST;
                x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                x1_FileWork->menu_substate = FILE_WAIT_FRAMES;
            }
        } else {
            card = &x1_FileWork->card;
            card_status = card->status[x1_FileWork->card_number];
            switch (card_status) {
            case MC_STATUS_READY:
                if (x1_PadData[0].pressed & PAD_CIRCLE) {
                    x1_FileWork->command = FILE_STATE_SLOT_LIST;
                    x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                    x1_FileWork->menu_substate = FILE_WAIT_FRAMES;
                }
                break;
            case MC_STATUS_BUSY: break;
            case MC_STATUS_NONE:
            default:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            }
        }
        break;
    }
    case FILE_STATE_LOAD_READ: {
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            if (x1_FileWork->use_hdd) {
                x1_FileWork->dispatch_delay = FILE_DELAY_LONG;
            } else if (x1_FileWork->selected_slot == FILE_ENTRY_AUTOSAVE) {
                /* PORT: the autosave is read from its slot at once; the card has no request to finish,
                 * and the next frame goes on as after a card's read. */
                memset(x1_FileSaveData, 0, MC_SAVE_DATA_SIZE);
                x1_FileWork->directory_result = x1_autosave_read(x1_FileSaveData, MC_SAVE_DATA_SIZE) == Z_OK ? 0 : -1;
                if (x1_FileWork->directory_result != 0) {
                    x1_FileWork->command = FILE_STATE_ERROR_REQUEST_FAILED;
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                }
            } else {
                card_request.slot = x1_FileWork->selected_slot;
                card_request.buffer = x1_FileSaveData;
                card_request.size = MC_SAVE_DATA_SIZE;
                memset(x1_FileSaveData, 0, MC_SAVE_DATA_SIZE);
                x1_xglMcRequest(x1_FileWork->card_number, MC_REQUEST_LOAD, &card_request, &x1_FileWork->directory_result);
            }
        } else {
            if (x1_FileWork->use_hdd) {
                hdd_request.load.card = x1_FileWork->selected_slot;
                hdd_request.load.data = x1_FileSaveData;
                hdd_request.load.size = MC_SAVE_DATA_SIZE;
                memset(x1_FileSaveData, 0, MC_SAVE_DATA_SIZE);
                x1_FileWork->directory_result = x1_xglHddMcLoad(&hdd_request.load);
                if (x1_FileWork->directory_result != 0) {
                    x1_FileWork->command = FILE_STATE_ERROR_REQUEST_FAILED;
                    x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                    break;
                }
                *FileSaveBlock() = *x1_FileSaveData;
                x1_FileVersionCheck((SaveDataHeader *)x1_SaveData);
                x1_xglSoundEffectNormalID(FILE_SE_LOAD_DONE, 0);
                x1_FileWork->command = FILE_STATE_LOAD_DONE;
            } else {
                card = &x1_FileWork->card;
                card_status = card->status[x1_FileWork->card_number];
                if (card_status != MC_STATUS_READY) {
                    if (card_status != MC_STATUS_BUSY) {
                        x1_FileWork->command = FILE_STATE_ERROR_REQUEST_FAILED;
                        x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                    }
                    break;
                }
                *FileSaveBlock() = *x1_FileSaveData;
                x1_FileVersionCheck((SaveDataHeader *)x1_SaveData);
                x1_xglSoundEffectNormalID(FILE_SE_LOAD_DONE, 0);
                x1_FileWork->command = FILE_STATE_LOAD_DONE;
            }
        }
        break;
    }
    case FILE_STATE_LOAD_DONE: {
        if (x1_FileWork->use_hdd) {
            if (x1_PadData[0].pressed & PAD_CIRCLE) {
                x1_FileWork->command = FILE_STATE_CLOSING;
                x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
            }
        } else {
            card = &x1_FileWork->card;
            card_status = card->status[x1_FileWork->card_number];
            switch (card_status) {
            case MC_STATUS_READY:
                if (x1_PadData[0].pressed & PAD_CIRCLE) {
                    x1_FileWork->command = FILE_STATE_CLOSING;
                    x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                }
                break;
            case MC_STATUS_BUSY: break;
            case MC_STATUS_NONE:
            default:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            }
        }
        break;
    }
    case FILE_STATE_CARD_UNFORMATTED: {
        if (x1_FileWork->use_hdd) {
            if (x1_PadData[0].pressed & PAD_CIRCLE) {
                x1_FileWork->command = FILE_STATE_CANCEL_CONFIRM;
                x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
            }
        } else {
            card = &x1_FileWork->card;
            card_status = card->status[x1_FileWork->card_number];
            switch (card_status) {
            case MC_STATUS_UNFORMATTED:
                if (x1_PadData[0].pressed & PAD_CIRCLE) {
                    x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                    x1_FileWork->command = FILE_STATE_FORMAT_CONFIRM;
                }
                break;
            case MC_STATUS_NONE:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            case MC_STATUS_BUSY: break;
            default:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            }
        }
        break;
    }
    case FILE_STATE_FORMAT_CONFIRM: {
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            x1_FileWork->action_selection = FILE_CHOICE_NO;
        }
        card = &x1_FileWork->card;
        card_status = card->status[x1_FileWork->card_number];
        switch (card_status) {
        case MC_STATUS_UNFORMATTED:
            x1_FileWork->action_selection = x1_MenuSelectMove(x1_FileWork->action_selection, FILE_CONFIRM_ROWS, 0);
            if (x1_PadData[0].pressed & PAD_CIRCLE) {
                if (x1_FileWork->action_selection == FILE_CHOICE_YES) {
                    x1_xglMcRequest(x1_FileWork->card_number, MC_REQUEST_FORMAT, 0, &x1_FileWork->available_blocks);
                    x1_FileWork->command = FILE_STATE_FORMAT;
                } else {
                    x1_FileWork->command = FILE_STATE_CANCEL_CONFIRM;
                }
                x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
            }
            if (x1_PadData[0].pressed & PAD_CROSS) {
                x1_FileWork->command = FILE_STATE_SELECT_DEVICE;
                x1_xglSoundEffectNormalID(FILE_SE_CANCEL, 0);
            }
            break;
        case MC_STATUS_NONE:
            x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
            x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
            break;
        case MC_STATUS_BUSY: break;
        default:
            x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
            x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
            break;
        }
        break;
    }
    case FILE_STATE_FORMAT: {
        card = &x1_FileWork->card;
        card_status = card->status[x1_FileWork->card_number];
        switch (card_status) {
        case MC_STATUS_READY:
            x1_FileWork->command = FILE_STATE_FORMAT_DONE;
            x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
            break;
        case MC_STATUS_UNFORMATTED:
        case MC_STATUS_BUSY: break;
        default:
            x1_FileWork->command = FILE_STATE_FORMAT_FAILED;
            x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
            break;
        }
        break;
    }
    case FILE_STATE_FORMAT_DONE: {
        if (x1_FileWork->dispatch_delay == 0) {
            if (x1_PadData[0].pressed & PAD_CIRCLE) {
                x1_FileWork->command = FILE_STATE_CHECK_DEVICE;
                x1_FileWork->hide_selection = 1;
            }
            card = &x1_FileWork->card;
            card_status = card->status[x1_FileWork->card_number];
            switch (card_status) {
            case MC_STATUS_NONE:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            case MC_STATUS_READY:
            case MC_STATUS_BUSY: break;
            default:
                x1_FileWork->command = FILE_STATE_ERROR_NO_CARD;
                x1_xglSoundEffectNormalID(FILE_SE_BUZZER, 0);
                break;
            }
        }
        break;
    }
    case FILE_STATE_FORMAT_FAILED:
        if (x1_FileWork->dispatch_delay != 0) {
            break;
        }
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            x1_FileWork->command = FILE_STATE_CANCEL_CONFIRM;
            x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
        }
        break;
    case FILE_STATE_ERROR_REQUEST_FAILED:
    case FILE_STATE_ERROR_NO_CARD:
    case FILE_STATE_ERROR_CANNOT_ACCESS:
    case 0x93:
    case FILE_STATE_ERROR_HDD_TOO_MANY_SAVES:
    case FILE_STATE_ERROR_HDD_TOO_MANY_FOLDERS:
    case FILE_STATE_ERROR_HDD_NO_SPACE:
    case 0x97:
        if (x1_FileWork->dispatch_delay != 0) {
            break;
        }
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            x1_FileWork->command = FILE_STATE_CANCEL_CONFIRM;
            x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
        }
        break;
    case FILE_STATE_CANCEL_CONFIRM:
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            x1_FileWork->action_selection = FILE_CHOICE_NO;
            x1_FileWork->dispatch_delay = 8;
            x1_xglHddCheck();
        }
        if (x1_FileWork->dispatch_delay == 0) {
            x1_FileWork->action_selection = x1_MenuSelectMove(x1_FileWork->action_selection, FILE_CONFIRM_ROWS, 0);
            if (x1_PadData[0].pressed & PAD_CIRCLE) {
                if (x1_FileWork->action_selection == FILE_CHOICE_YES) {
                    x1_FileWork->result = 1;
                    x1_FileWork->command = FILE_STATE_CLOSING;
                    x1_xglSoundEffectNormalID(FILE_SE_CANCEL, 0);
                } else {
                    x1_FileWork->command = FILE_STATE_SELECT_DEVICE;
                    x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
                }
            }
        }
        break;
    case FILE_STATE_INSERT_CARD:
        if (x1_FileWork->dispatch_delay != 0) {
            break;
        }
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            x1_FileWork->command = FILE_STATE_SELECT_DEVICE;
            x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
        }
        break;
    case FILE_STATE_NO_CARD_SPACE:
        if (x1_FileWork->dispatch_delay != 0) {
            break;
        }
        if (x1_PadData[0].pressed & PAD_CIRCLE) {
            x1_FileWork->command = FILE_STATE_CANCEL_CONFIRM;
            x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
        }
        break;
    case FILE_STATE_NO_SAVE_DATA:
        if (x1_FileWork->dispatch_delay != 0) {
            break;
        }
        /* PORT: with no other device to try, the message ends the screen, on Cross as well.
         * The original asked "Cancel load." and went back to the list of the card slots on No. */
        if (x1_PadData[0].pressed & (PAD_CIRCLE | PAD_CROSS)) {
            x1_FileWork->result = 1;
            x1_FileWork->command = FILE_STATE_CLOSING;
            x1_xglSoundEffectNormalID(FILE_SE_CANCEL, 0);
        }
        break;
    case FILE_STATE_CLOSING:
        if (x1_FileWork->input_flags & FILE_INPUT_ENTER) {
            x1_FileWork->menu_substate = FILE_WAIT_FRAMES;
        }
        if (x1_FileWork->menu_substate == 0) {
            x1_FileWork->command = FILE_STATE_DONE;
        } else {
            x1_FileWork->menu_substate--;
        }
        break;
    default: break;
    }
    x1_FileWork->input_flags &= 0xfd;
    /* Debug overlay: state, command, input flags, substate, slot and card values. */
    x1_xglFontDebugHex(0, 0x48, x1_FileWork->state, 2);
    x1_xglFontDebugHex(0, 0x50, x1_FileWork->command, 2);
    x1_xglFontDebugHex(0, 0x58, x1_FileWork->input_flags, 2);
    x1_xglFontDebugHex(0, 0x60, x1_FileWork->menu_substate, 2);
    x1_xglFontDebugPrintf(0, 0x68, x1_shortNumberFormat, x1_FileWork->debug_value_11);
    x1_xglFontDebugPrintf(0x10, 0x68, x1_shortNumberFormat, x1_FileWork->debug_value_12);
    x1_xglFontDebugPrintf(0, 0x70, x1_shortNumberFormat, x1_FileWork->device_selection);
    x1_xglFontDebugPrintf(0x10, 0x70, x1_shortNumberFormat, x1_FileWork->debug_value_14);
    x1_xglFontDebugPrintf(0, 0x78, x1_shortNumberFormat, x1_FileWork->debug_value_16);
    x1_xglFontDebugPrintf(0x10, 0x78, x1_shortNumberFormat, x1_FileWork->debug_value_17);
    x1_xglFontDebugPrintf(0, 0x80, x1_shortNumberFormat, x1_FileWork->selected_panel);
    x1_xglFontDebugPrintf(0x10, 0x80, x1_shortNumberFormat, x1_FileWork->panel_count);
    x1_xglFontDebugPrintf(0, 0x88, x1_shortNumberFormat, x1_FileWork->scroll_direction);
    x1_xglFontDebugPrintf(0x10, 0x88, x1_shortNumberFormat, x1_FileWork->debug_value_1b);
    x1_xglFontDebugPrintf(0, 0x90, x1_shortNumberFormat, x1_FileWork->action_selection);
    x1_xglFontDebugPrintf(0, 0x98, x1_shortNumberFormat, x1_FileWork->selected_slot);
    x1_xglFontDebugPrintf(0x10, 0x98, x1_shortNumberFormat, x1_FileWork->slot_count);
    x1_xglFontDebugPrintf(0x20, 0x30, x1_text(X1_TEXT_MAIN_MEMORY_CARD_MARKER_TEXT));
    x1_xglFontDebugHex(0x20, 0x38, x1_FileWork->card.status[0], 2);
    x1_xglFontDebugHex(0x20, 0x40, x1_FileWork->card.status[1], 2);
    x1_xglFontDebugPrintf(0x20, 0x50, x1_wideNumberFormat, x1_FileWork->available_blocks);
    x1_xglFontDebugPrintf(0x20, 0x58, x1_wideNumberFormat, x1_FileWork->directory_result);
    x1_xglFontDebugPrintf(0x20, 0x60, x1_wideNumberFormat, x1_FileWork->hdd_result);
    x1_xglFontDebugPrintf(0x20, 0x68, x1_wideNumberFormat, x1_FileWork->request_result);
}

/*
 * Copies the picture drawn so far into the back buffer, which the original did with
 * endPrintDirectFrameCopy from the display buffer. In the port the back buffer is the capture
 * slot of the print module (main/end_print.c) and every frame starts from the picture of the
 * frame before, so the capture holds the last finished picture. endPrintDirectFrameCopy does
 * the same, but only with a current packet, which the port's renderer no longer has.
 */
static void FileFrameCopy(void) {
    ZrFrame *frame = x1_screen_frame();

    if (frame != 0)
        zr_target_capture(frame, X1_FRAME_CAPTURE_END_BACK);
}

/*
 * Draws the back buffer over the whole screen in color: four RGBA bytes, or 0x80 on every
 * channel, which leaves the picture as it is, when color is (unsigned char *)-1.
 *
 * The original added the draw to the current packet at once: a sprite from (-0.5, -0.5) to
 * (511.5, 447.5) with texels (0, 0) to (512, 448) of the back buffer (TEX0: the flip base, 512
 * wide, 32-bit, alpha from the texture, modulated), without blending, with the alpha test
 * "never" keeping the frame buffer write (color and alpha are written, depth is not), the
 * depth test "always" and the depth buffer masked, which it unmasked after the sprite.
 */
void x1_endBackTexDraw(unsigned char *color) {
    unsigned char rgba[4];
    ZrFrame *frame;
    ZrState state;
    int i;

    if (color == (unsigned char *)-1) {
        rgba[0] = rgba[1] = rgba[2] = rgba[3] = 0x80;
    } else {
        for (i = 0; i < 4; ++i)
            rgba[i] = color[i];
    }
    frame = x1_screen_frame();
    if (frame == 0)
        return;
    zr_state_default(&state);
    state.blend = ZR_BLEND_NONE;
    state.alpha_test = ZR_ATEST_ALWAYS;
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 0;
    state.mask_write = ZR_MASK_FROM_ALPHA;
    state.texture_function = ZR_TFX_MODULATE;
    state.texture_alpha = 1;
    state.filter_linear = 0;
    zr_fx_draw_capture(frame, X1_FRAME_CAPTURE_END_BACK, &state, 0, x1_screen_rgba(rgba[0], rgba[1], rgba[2], rgba[3]));
}

/*
 * Takes the thumbnail of the current picture into the snapshot entry. The original encoded
 * it straight into the entry's 0x1000 bytes and ended the program when it was larger. The
 * port encodes into a buffer of its own and keeps an empty thumbnail then, which the slot
 * list shows black.
 */
static void FileSnapShotTake(unsigned char *thumbnail) {
    static unsigned char encoded[0x10000];
    unsigned int size;

    memset(thumbnail, 0, FILE_THUMBNAIL_SIZE);
    size = x1_GameSnapShotSaveThumbnail(FILE_THUMBNAIL_QUALITY, encoded);
    if (size > FILE_THUMBNAIL_SIZE || size > sizeof(encoded)) {
        zlog_write(zlog_channel("x1"), ZLOG_ERROR, "save screen: the thumbnail takes %u bytes, more than %d",
                   size, FILE_THUMBNAIL_SIZE);
        zgs_save_picture_take(x1_save_picture_game(), 0);
        return;
    }
    memcpy(thumbnail, encoded, size);
    /* PORT: the sharper picture of the same frame, written beside the block that holds this thumbnail
     * (engine/zgs_save_picture.h). */
    zgs_save_picture_take(x1_save_picture_game(), thumbnail);
}

/*
 * PORT: field snapshot pre-captured on entry to the main menu (main/window_tex_load.c) so that
 * choosing the menu's Save row (saves.save_anywhere) enters the save screen directly from the
 * menu without flashing the field and still stores the field's thumbnail and sharper picture.
 */
static unsigned char sPreCaptureThumbnail[FILE_THUMBNAIL_SIZE];
static int sPreCaptureValid;
static int sFromMenu;

void x1_FilePreCaptureFieldSnapshot(void) {
    FileSnapShotTake(sPreCaptureThumbnail);
    sPreCaptureValid = 1;
}

void x1_FileDiscardPreCapture(void) {
    if (sPreCaptureValid) {
        sPreCaptureValid = 0;
        zgs_save_picture_release(x1_save_picture_game());
    }
}

void x1_FileSetFromMenu(int from_menu) {
    sFromMenu = from_menu ? 1 : 0;
}

/*
 * Runs the file menu from setup to teardown: work area, tasks, staging buffers
 * and save data, then the state machine until it finishes, then the previous
 * screen is restored. Returns 1 when FileWork->result stayed 0; cancelling a load or accepting a
 * confirmation sets it to 1.
 */
/* 1 once the screen's tasks have run: they have started and a draw run can draw them. */
static int fileTasksStarted;

/*
 * Whether the screen can draw on a frame without a pass (main/step_loop.h): its tasks and the
 * gauge of the last pass only draw what the state machine left. The states that request or
 * wait for a card or disk are drawable too: the machine's polling runs in the passes alone and
 * a draw run shows the slides, the panels and the background at the part reached. The last
 * state, which no task draws, stays on the picture of the last pass.
 */
static int FileDrawable(void) {
    if (!fileTasksStarted || x1_FileWork == 0)
        return 0;
    return x1_FileWork->state != FILE_STATE_DONE;
}

/* A frame without a pass: the screen drawn as the last pass left it. */
static void FileDrawRun(void) {
    if (fileGaugeShown)
        x1_tyaDrawGauge(&gauge);
    x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
    x1_MenuBgTaskMain();
    x1_xglTaskExecute(x1_FileTask);
}

int x1_MenuFileMain(int menu_mode) {
    X1StepPass filePass = X1_STEP_PASS_INIT;
    unsigned char *task_work;
    XglTaskPrefix *entry;
    FileObjectEntryView *images;
    int i;
    int fromMenu = sFromMenu;

    sFromMenu = 0;

    FileFrameCopy();
    x1_GameLoopState.flags |= FILE_RUNTIME_FLAG_MENU_OPEN;
    x1_xglSleep();
    x1_endPrintInit();
    x1_GameLoopState.flags |= FILE_RUNTIME_FLAG_MENU_OPEN;
    x1_MenuCfTaikiPush();
    FileFrameCopy();
    x1_endBackTexDraw((unsigned char *)-1);
    x1_xglSleep();

    /* The work block, then the menu background task, the screen's scheduler and the map
     * names in the menu work area. */
    x1_FileWork = &fileWorkBlock;
    memset(x1_FileWork, 0, sizeof(*x1_FileWork));
    fileAutoShown = 0;
    task_work = x1_MenuBgTaskInit(x1_MenuWorkEndGet(), 1);
    x1_FileTask = (XglTaskScheduler *)task_work;
    task_work = x1_xglTaskInitial(task_work, 0x10, 0);
    memset(&fileTaskWork, 0, sizeof(fileTaskWork));

    entry = x1_xglTaskEntryNext(x1_FileTask, FileTaskCallback, x1_FileTask->active_tail);
    x1_TskObjectSet((TskObject *)entry, MenuFilePas, &fileTaskWork.pas);
    entry = x1_xglTaskEntryNext(x1_FileTask, FileTaskCallback, x1_FileTask->active_tail);
    x1_TskObjectSet((TskObject *)entry, MenuFileInfo, &fileTaskWork.info);
    entry = x1_xglTaskEntryNext(x1_FileTask, FileTaskCallback, x1_FileTask->active_tail);
    x1_TskObjectSet((TskObject *)entry, tskFileSelect, &fileTaskWork.select);
    entry = x1_xglTaskEntryNext(x1_FileTask, FileTaskCallback, x1_FileTask->active_tail);
    x1_TskObjectSet((TskObject *)entry, tskFileEx, &fileTaskWork.explanation);
    entry = x1_xglTaskEntryNext(x1_FileTask, FileTaskCallback, x1_FileTask->active_tail);
    x1_TskObjectSet((TskObject *)entry, tskFileData, &fileTaskWork.data);

    /* The buffers: card data, slot table, thumbnail decoders, entries, the read record and
     * the directory scan work. */
    x1_FileCardDataBuf = fileCardData;
    x1_FileObjectDataSystem = &fileObjectSystem;
    memset(x1_FileObjectDataSystem, 0, sizeof(*x1_FileObjectDataSystem));
    for (i = 0; i < FILE_SLOT_COUNT; ++i)
        x1_FileObjectDataSystem->card_status[i] = -1;
    x1_FileJpegDec = fileJpegSlots;
    memset(x1_FileJpegDec, 0, sizeof(fileJpegSlots));
    x1_FileObjectData = fileObjects;
    memset(x1_FileObjectData, 0, sizeof(fileObjects));
    images = x1_FileObjectData;
    /* Sets chapter, level and money of placeholder entries 99 to 101 to -1. */
    for (i = 0; i <= 2; ++i) {
        images[i + FILE_ENTRY_NEW_DATA].chapter = -1;
        images[i + FILE_ENTRY_NEW_DATA].shion_level = -1;
        images[i + FILE_ENTRY_NEW_DATA].money = -1;
    }
    x1_FileSaveData = &fileSaveRecord;
    x1_FileExistCheckWork = fileExistCheck;
    memset(x1_FileExistCheckWork, 0, FILE_EXIST_CHECK_SIZE);
    if (menu_mode == 0) {
        if (fromMenu && sPreCaptureValid) {
            memcpy(x1_FileObjectData[FILE_ENTRY_SNAPSHOT].thumbnail, sPreCaptureThumbnail, FILE_THUMBNAIL_SIZE);
            sPreCaptureValid = 0;
        } else {
            sPreCaptureValid = 0;
            FileSnapShotTake(x1_FileObjectData[FILE_ENTRY_SNAPSHOT].thumbnail);
        }
    } else if (sPreCaptureValid) {
        x1_FileDiscardPreCapture();
    }
    x1_MenuLoadInit();
    x1_MenuFontLoad(1, 1);
    x1_WindowTexLoad(0, 0x10001);
    x1_WindowTexLoad(0, 0x10002);
    task_work = x1_MenuSaveMapTextLoad(task_work, 1);
    if (menu_mode == 0)
        x1_MenuLoadFile((const char *)x1_cardDataNewPath, x1_FileCardDataBuf);
    x1_MenuLoadFile((const char *)x1_newDataThumbnailPath, x1_FileObjectData[FILE_ENTRY_NEW_DATA].thumbnail);
    x1_MenuLoadFile((const char *)x1_unusedDataThumbnailPath, x1_FileObjectData[FILE_ENTRY_UNUSABLE].thumbnail);
    x1_MenuLoadFile((const char *)x1_brokenDataThumbnailPath, x1_FileObjectData[FILE_ENTRY_CORRUPT].thumbnail);
    x1_MenuWorkEndCheck();
    if (menu_mode == 0)
        x1_xglSoundEffectNormalID(FILE_SE_DECIDE, 0);
    /* One pass per logic frame while the reads end. The background's fade is drawn at the part
     * reached on the frames between passes, which change nothing else. */
    for (;;) {
        int run = x1_StepPassBegin(&filePass);

        x1_StepPassDrawable(&filePass, 1);
        if (!run && !x1_StepDrawRun) {
            x1_StepPassEnd(&filePass);
            continue;
        }
        if (run && x1_MenuLoadSync() == 0) {
            break;
        }
        x1_MenuBgTaskMain();
        x1_StepPassEnd(&filePass);
    }
    x1_StepPassLeave(&filePass);
    filePass = (X1StepPass)X1_STEP_PASS_INIT;
    x1_FileWork->text_index = menu_mode;
    fileDeviceTaken = 0;
    x1_FileWork->command = FILE_STATE_SELECT_DEVICE;
    x1_FileWork->input_flags = FILE_INPUT_SKIP;
    x1_FileWork->result = 0;
    /* Runs the state machine each frame until FILE_STATE_DONE. */
    /* One pass per logic frame, run at once for a press (main/step_loop.h). */
    fileTasksStarted = 0;
    for (;;) {
        int run = x1_StepPassBegin(&filePass);

        /* The screen draws on the frames between passes too while its state allows. */
        x1_StepPassDrawable(&filePass, FileDrawable());
        if (!run && !x1_StepDrawRun) {
            x1_StepPassEnd(&filePass);
            continue;
        }
        if (!run) {
            FileDrawRun();
            x1_StepPassEnd(&filePass);
            continue;
        }
        x1_GameSnapShotCheck();
        if (x1_FileWork->state != FILE_STATE_DONE) {
            fileGaugeShown = 0;
            x1_MenuFile();
        } else {
            break;
        }
        x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
        x1_MenuBgTaskMain();
        x1_xglTaskExecute(x1_FileTask);
        fileTasksStarted = 1;
        x1_StepPassEnd(&filePass);
    }
    fileTasksStarted = 0;
    x1_StepPassLeave(&filePass);
    /* PORT: the sharper pictures of the slots and the one taken for this screen's save,
     * plus any low-res decoded thumbnail images uploaded to x1_picture. */
    zgs_save_picture_release(x1_save_picture_game());
    for (i = 0; i < FILE_JPEG_BUFFERS; ++i)
        x1_picture_release(fileJpegSlots[i].x1_image);
    x1_MenuBgTaskBreak();
    x1_xglTaskExecute(x1_FileTask);
    x1_MenuCfTaikiPop();
    x1_MenuFontLoad(0, 0);
    x1_WindowTexLoad(0, 0);
    if (menu_mode == 0)
        x1_GameCfPlayerLoadResource(0);
    x1_MapChangeFadeSet();
    x1_GameLoopState.flags &= ~FILE_RUNTIME_FLAG_MENU_OPEN;
    return x1_FileWork->result == 0;
}

struct FileConfirmationTexts x1_fileConfirmationTexts = {
    {X1_TEXT_CELL(X1_TEXT_MAIN_NEW_DATA_SAVE_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_OVERWRITE_SAVE_DATA_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_FORMATTING_CARD_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_SAVE_COMPLETE_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_SAVING_TO_CARD_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_LOADING_FROM_CARD_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_POWER_OFF_WARNING_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_SAVING_TO_CARD_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_LOADING_FROM_CARD_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_CARD_REMOVE_WARNING_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_SAVING_NEW_DATA_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_CARD_REMOVE_WARNING_TEXT)}};

struct FileSlotStateTexts x1_fileSlotStateTexts = {
    {{X1_TEXT_CELL(X1_TEXT_MAIN_SAVE_FAILED_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_SAVE_DATA_CORRUPTED_TEXT),
      x1_saveStateBlankText},
     {X1_TEXT_CELL(X1_TEXT_MAIN_LOAD_FAILED_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_LOAD_FAILED_CORRUPTED_TEXT),
      X1_TEXT_CELL(X1_TEXT_MAIN_LOAD_FAILED_NOT_FOUND_TEXT)}}};

struct FileProgressTexts x1_fileProgressTexts = {
    {X1_TEXT_CELL(X1_TEXT_MAIN_MAX_SAVE_FILES_EXCEEDED_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MAX_FOLDERS_EXCEEDED_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_NOT_ENOUGH_SPACE_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_MAX_SAVE_FILES_HDD_TEXT)}};

const unsigned char x1_cardDataNewPath[24] = "data\\carddata.new";

const unsigned char x1_newDataThumbnailPath[24] = "data\\endou\\new_d.jpg";

const unsigned char x1_unusedDataThumbnailPath[24] = "data\\endou\\n_use.jpg";

const unsigned char x1_brokenDataThumbnailPath[24] = "data\\endou\\brk_d.jpg";

/* Text: Special Items | Categorical Order | Numerical Order | Alphabetical Order | Sort by */
char x1_MenuItemInfoLabelsText[96] = X1_TEXT_ARRAY(X1_TEXT_MAIN_MENU_ITEM_INFO_LABELS_TEXT);

static struct FileSelectSource msg01_2_0036D650[] = {
    {.message = X1_TEXT_CELL(X1_TEXT_MAIN_IS_THIS_OKAY_TEXT), .title = X1_TEXT_CELL(X1_TEXT_MAIN_YES_NO_TEXT)}};

const struct FileDeviceTexts x1_fileDeviceTexts = {{x1_MenuFileCancelText, x1_MenuFileSaveText, x1_MenuFileLoadText}};

struct FileOperationTexts x1_fileOperationTexts = {{X1_TEXT_CELL(X1_TEXT_MAIN_CARD_REMOVE_WARNING_TEXT),
                                                    X1_TEXT_CELL(X1_TEXT_MAIN_POWER_OFF_WARNING_TEXT),
                                                    X1_TEXT_CELL(X1_TEXT_MAIN_CHECKING_CARD_TEXT)}};

struct FileSelectionTexts x1_fileSelectionTexts = {
    {X1_TEXT_CELL(X1_TEXT_MAIN_SELECT_SLOT_TO_SAVE_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_SELECT_SLOT_TO_LOAD_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_NO_CARD_IN_SLOT_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_HDD_NOT_CONNECTED_TEXT)}};

struct FileSlotTexts x1_fileSlotTexts = {{X1_TEXT_CELL(X1_TEXT_MAIN_LOAD_SLOT_PROMPT_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_LOAD_COMPLETE_TEXT),
                                          X1_TEXT_CELL(X1_TEXT_MAIN_LOAD_SLOT_PROMPT_BREAK_TEXT)}};

struct FileCardTexts x1_fileCardTexts = {
    {X1_TEXT_CELL(X1_TEXT_MAIN_CARD_IN_SLOT_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_FORMAT_CARD_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_FORMAT_COMPLETE_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_FORMAT_FAILED_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_UNFORMATTED_CARD_PREFIX_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_UNFORMATTED_SUFFIX_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_UNFORMATTED_SUFFIX_TEXT)}};

struct FileRequestTexts x1_fileRequestTexts = {
    {X1_TEXT_CELL(X1_TEXT_MAIN_SAVE_FAILED_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_LOAD_FAILED_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_CANCEL_SAVE_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_CANCEL_LOAD_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_NO_CARD_IN_SLOT_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_CARD_IN_SLOT_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_CARD_IN_SLOT_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_CANNOT_BE_ACCESSED_TEXT),
     X1_TEXT_CELL(X1_TEXT_MAIN_CANNOT_BE_ACCESSED_TEXT)}};

struct FileFormatTexts x1_fileFormatTexts = {{X1_TEXT_CELL(X1_TEXT_MAIN_INSUFFICIENT_CARD_SPACE_TEXT),
                                              X1_TEXT_CELL(X1_TEXT_MAIN_INSUFFICIENT_FREE_SPACE_TEXT),
                                              X1_TEXT_CELL(X1_TEXT_MAIN_SAVE_SPACE_REQUIREMENT_TEXT)}};

struct FileListTexts x1_fileListTexts[1] = {
    {{X1_TEXT_CELL(X1_TEXT_MAIN_SELECT_SAVE_LOCATION_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_SELECT_LOAD_DATA_TEXT)}}};

struct FileFinishTexts x1_fileFinishTexts[1] = {
    {{X1_TEXT_CELL(X1_TEXT_MAIN_SAVE_DATA_NOT_EXIST_TEXT), X1_TEXT_CELL(X1_TEXT_MAIN_SAVE_DATA_NOT_EXIST_CARD_TEXT)}}};

/* Text: . \x1F */
char x1_periodEndText[8] = X1_TEXT_ARRAY(X1_TEXT_MAIN_PERIOD_END_TEXT);

int x1_FileWorkEndTop = 0;

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_ARRAY_CELL(x1_MenuFileSlot1Text, X1_TEXT_MAIN_MENU_FILE_SLOT1_TEXT),
    X1_TEXT_ARRAY_CELL(x1_MenuFileSlot2Text, X1_TEXT_MAIN_MENU_FILE_SLOT2_TEXT),
    X1_TEXT_ARRAY_CELL(x1_MenuFileHardDiskDriveText, X1_TEXT_MAIN_MENU_FILE_HARD_DISK_DRIVE_TEXT),
    X1_TEXT_ARRAY_CELL(x1_MenuFileFormatText, X1_TEXT_MAIN_MENU_FILE_FORMAT_TEXT),
    X1_TEXT_ARRAY_CELL(x1_MenuFileLoadText, X1_TEXT_MAIN_MENU_FILE_LOAD_TEXT),
    X1_TEXT_ARRAY_CELL(x1_MenuFileSaveText, X1_TEXT_MAIN_MENU_FILE_SAVE_TEXT),
    X1_TEXT_ARRAY_CELL(x1_MenuFileCancelText, X1_TEXT_MAIN_MENU_FILE_CANCEL_TEXT),
    X1_TEXT_ARRAY_CELL(x1_MenuFileHardDiskDrivePath, X1_TEXT_MAIN_MENU_FILE_HARD_DISK_DRIVE_PATH),
    X1_TEXT_ARRAY_CELL(x1_MenuFileMemoryCardSlot2Path, X1_TEXT_MAIN_MENU_FILE_MEMORY_CARD_SLOT2_PATH),
    X1_TEXT_ARRAY_CELL(x1_MenuFileMemoryCardSlot1Path, X1_TEXT_MAIN_MENU_FILE_MEMORY_CARD_SLOT1_PATH),
    X1_TEXT_POINTER_CELL(msg00_4_0036D658[0], X1_TEXT_MAIN_SAVING_TEXT),
    X1_TEXT_POINTER_CELL(msg00_4_0036D658[1], X1_TEXT_MAIN_LOADING_TEXT),
    X1_TEXT_POINTER_CELL(msg00_4_0036D658[2], X1_TEXT_MAIN_FORMATTING_TEXT),
    X1_TEXT_ARRAY_CELL(x1_periodText, X1_TEXT_MAIN_PERIOD_TEXT),
    X1_TEXT_ARRAY_CELL(x1_cancelText, X1_TEXT_MAIN_CANCEL_TEXT),
    X1_TEXT_ARRAY_CELL(x1_fileSelectText, X1_TEXT_MAIN_FILE_SELECT_TEXT),
    X1_TEXT_ARRAY_CELL(x1_fileMoneyText, X1_TEXT_MAIN_FILE_MONEY_TEXT),
    X1_TEXT_ARRAY_CELL(x1_timeText, X1_TEXT_MAIN_TIME_TEXT),
    X1_TEXT_ARRAY_CELL(x1_slotNumberText, X1_TEXT_MAIN_SLOT_NUMBER_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[0], X1_TEXT_MAIN_NEW_DATA_SAVE_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[1], X1_TEXT_MAIN_OVERWRITE_SAVE_DATA_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[2], X1_TEXT_MAIN_FORMATTING_CARD_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[3], X1_TEXT_MAIN_SAVE_COMPLETE_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[4], X1_TEXT_MAIN_SAVING_TO_CARD_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[5], X1_TEXT_MAIN_LOADING_FROM_CARD_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[6], X1_TEXT_MAIN_POWER_OFF_WARNING_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[7], X1_TEXT_MAIN_SAVING_TO_CARD_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[8], X1_TEXT_MAIN_LOADING_FROM_CARD_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[9], X1_TEXT_MAIN_CARD_REMOVE_WARNING_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[10], X1_TEXT_MAIN_SAVING_NEW_DATA_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileConfirmationTexts.text[11], X1_TEXT_MAIN_CARD_REMOVE_WARNING_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSlotStateTexts.text[0][0], X1_TEXT_MAIN_SAVE_FAILED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSlotStateTexts.text[0][1], X1_TEXT_MAIN_SAVE_DATA_CORRUPTED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSlotStateTexts.text[1][0], X1_TEXT_MAIN_LOAD_FAILED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSlotStateTexts.text[1][1], X1_TEXT_MAIN_LOAD_FAILED_CORRUPTED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSlotStateTexts.text[1][2], X1_TEXT_MAIN_LOAD_FAILED_NOT_FOUND_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileProgressTexts.text[0], X1_TEXT_MAIN_MAX_SAVE_FILES_EXCEEDED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileProgressTexts.text[1], X1_TEXT_MAIN_MAX_FOLDERS_EXCEEDED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileProgressTexts.text[2], X1_TEXT_MAIN_NOT_ENOUGH_SPACE_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileProgressTexts.text[3], X1_TEXT_MAIN_MAX_SAVE_FILES_HDD_TEXT),
    X1_TEXT_ARRAY_CELL(x1_MenuItemInfoLabelsText, X1_TEXT_MAIN_MENU_ITEM_INFO_LABELS_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036D650[0].message, X1_TEXT_MAIN_IS_THIS_OKAY_TEXT),
    X1_TEXT_POINTER_CELL(msg01_2_0036D650[0].title, X1_TEXT_MAIN_YES_NO_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileOperationTexts.text[0], X1_TEXT_MAIN_CARD_REMOVE_WARNING_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileOperationTexts.text[1], X1_TEXT_MAIN_POWER_OFF_WARNING_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileOperationTexts.text[2], X1_TEXT_MAIN_CHECKING_CARD_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSelectionTexts.text[0], X1_TEXT_MAIN_SELECT_SLOT_TO_SAVE_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSelectionTexts.text[1], X1_TEXT_MAIN_SELECT_SLOT_TO_LOAD_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSelectionTexts.text[2], X1_TEXT_MAIN_NO_CARD_IN_SLOT_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSelectionTexts.text[3], X1_TEXT_MAIN_HDD_NOT_CONNECTED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSlotTexts.text[0], X1_TEXT_MAIN_LOAD_SLOT_PROMPT_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSlotTexts.text[1], X1_TEXT_MAIN_LOAD_COMPLETE_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileSlotTexts.text[2], X1_TEXT_MAIN_LOAD_SLOT_PROMPT_BREAK_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileCardTexts.text[0], X1_TEXT_MAIN_CARD_IN_SLOT_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileCardTexts.text[1], X1_TEXT_MAIN_FORMAT_CARD_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileCardTexts.text[2], X1_TEXT_MAIN_FORMAT_COMPLETE_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileCardTexts.text[3], X1_TEXT_MAIN_FORMAT_FAILED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileCardTexts.text[4], X1_TEXT_MAIN_UNFORMATTED_CARD_PREFIX_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileCardTexts.text[5], X1_TEXT_MAIN_UNFORMATTED_SUFFIX_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileCardTexts.text[6], X1_TEXT_MAIN_UNFORMATTED_SUFFIX_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileRequestTexts.text[0], X1_TEXT_MAIN_SAVE_FAILED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileRequestTexts.text[1], X1_TEXT_MAIN_LOAD_FAILED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileRequestTexts.text[2], X1_TEXT_MAIN_CANCEL_SAVE_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileRequestTexts.text[3], X1_TEXT_MAIN_CANCEL_LOAD_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileRequestTexts.text[4], X1_TEXT_MAIN_NO_CARD_IN_SLOT_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileRequestTexts.text[5], X1_TEXT_MAIN_CARD_IN_SLOT_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileRequestTexts.text[6], X1_TEXT_MAIN_CARD_IN_SLOT_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileRequestTexts.text[7], X1_TEXT_MAIN_CANNOT_BE_ACCESSED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileRequestTexts.text[8], X1_TEXT_MAIN_CANNOT_BE_ACCESSED_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileFormatTexts.text[0], X1_TEXT_MAIN_INSUFFICIENT_CARD_SPACE_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileFormatTexts.text[1], X1_TEXT_MAIN_INSUFFICIENT_FREE_SPACE_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileFormatTexts.text[2], X1_TEXT_MAIN_SAVE_SPACE_REQUIREMENT_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileListTexts[0].text[0], X1_TEXT_MAIN_SELECT_SAVE_LOCATION_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileListTexts[0].text[1], X1_TEXT_MAIN_SELECT_LOAD_DATA_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileFinishTexts[0].text[0], X1_TEXT_MAIN_SAVE_DATA_NOT_EXIST_TEXT),
    X1_TEXT_POINTER_CELL(x1_fileFinishTexts[0].text[1], X1_TEXT_MAIN_SAVE_DATA_NOT_EXIST_CARD_TEXT),
    X1_TEXT_ARRAY_CELL(x1_periodEndText, X1_TEXT_MAIN_PERIOD_END_TEXT),
};
X1_TEXT_CELLS(x1_text_cells)
