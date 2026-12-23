#include "common.h"
#include "x2_cheats.h"
#include "main/yg2path.h"
#include "main/xgl_render.h"
#include "shared.h"
#include "main/xgl_cd_arena.h"
#include "main/bg_layer.h"
#include "main/xgl_tick.h"
#include "main/font_obj.h"
#include "main/cursor_buffer.h"
#include "main/menu_scene.h"
#include "main/save_screen.h"
#include "main/menu_draw.h"
#include "main/ysegf.h"
#include "main/se_bank_load.h"
#include "main/menu_selection.h"
#include "main/pt_member.h"
#include "main/txd_table_entry.h"
#include "main/xgl_cd.h"
#include "main/xgl_camera.h"
#include "main/pad.h"
#include "main/save_party_init.h"
#include "main/xenoActor.h"
#include "main/sound_driver.h"
#include "main/nml_model_set.h"
#include "main/xgl_2.h"
#include "main/xgl_studio.h"
#include "main/xgl_font.h"
#include "main/pxy_packet_state.h"
#include "main/xgl_thread.h"
#include "main/step_loop.h"
#include "main/gr_screen.h"
#include "main/game_data.h"
#include "ov01/data_record_get.h"
#include "ov01/data_box.h"
#include "main/vibration.h"
#include "main/xgl_pad.h"
#include "main/xgl_jpeg.h"
#include "main/fade_ctrl.h"
#include "main/tya_display_setting.h"
#include "main/game_over_095.h"
#include "ov01/calc.h"
#include "main/xgl_flags.h"
#include "x2_draw.h"
#include "x2_picture.h"
#include "main/uwamono_record.h"
#include "x2_release.h"
#include "x2_text.h"
#include "x2_frame.h"
#include "x2_autosave.h"
#include "main/res_get_path.h"
#include "x2_module.h"
#include "zohar/zgame.h"
#include "zohar/zsettings_page.h"

#include <stdio.h>
#include <string.h>

#include <math.h>

/* Uninitialized static data of this TU (.bss 0x0069A4860..0x0069A4900 area): matrix and vector scratch objects used by
 * menuModelDraw and the menu scene; mainCommandCursors holds the two cursors of the main command cards. */
static Matrix4 menuModelDrawMatrix;
static Vector4 menuModelDrawVector;
static Matrix4 menuModelRotatedMatrix[1];
static Vector4 menuModelRotatedVector[1];

static int x2_menuFastTextOn(void) {
    const ZGameRunArgs *session = x2_frame_session();
    return session != 0 && session->fast_text_on != 0 && session->fast_text_on(session->service_user);
}
static ListCursor mainCommandCursors[2];

struct ControlSlot;

typedef void (*ControlCallback)(struct ControlSlot *slot);
typedef int (*ControlStep)(struct ControlSlot *slot);

typedef struct ControlSlot {
    ControlCallback callback; /* called by menuSlotDraw */
    ControlStep step;         /* the slot's state-machine step, run every frame by menuSceneRunLoop */
    ListCursor *link;     /* the cursor (or table of cursors) the slot reads */
    unsigned short value; /* written when flag is set */
    u8 state;
    u8 flag;
    u8 flags;             /* bit 1 set here */
    u8 unmodeled_11[3];
} ControlSlot;

/* Uninitialized static data of this TU in address order (.bss 0x006A4928..0x006A5510). */
static ListCursor menuTabCursor[1];
static MenuBlock mainMenuBlock;
static MenuBlock itemMenuBlock;
static FontTrack extraPanelTrack;
static FontTrack equipPanelTrack[1];
static ListCursor windowListCursor[1];
static ListCursor recordItemCursor[1];
static ListCursor learnedEtherCursor[1];
static ListCursor commandPageCursor[1];
static ListCursor equipSlotCursor[1];
static ListCursor equipItemCursor[1];
static ListCursor skillBoardCursorTable[3];
static ListCursor menuConfigCursor[1];
static ListCursor mapChoiceCursor[1];
static MsgRange menuMessageRangeState[1];
static void *menuSkillModelPxyBuffers[12];
static void *menuSkillModelTxyBuffers[12];
static u8 menuSkillModelLoadTally[16];
static float menuRingColumnAngle[4];
static u8 equipItemList[128];
static FontTrack menuBandTrack[1];
static u8 menuTutorialSavedCells[32];
static ControlSlot menuSlots[11];
static void *menuUmnImageBuffers[8];
static FontTrack itemListRowTracks[4];

/*
 * PORT: the tabs of the options page (zohar/zsettings_page.h): the game's own options, then the program's settings by
 * category. L1 and R1 change the tab, which the bar of the page's labels names as the main menu's pages with several
 * parts do. A program tab lists its settings by pages of the same window as the game's options, with the list
 * windows' page marks. Left and right change a value, circle switches a setting on or off or opens a Selection window
 * of its choices. R2 turns the pages of a long help. All of this changes in the slot's step: the draws only read it.
 */
#define MENU_CONFIG_TAB_OPTIONS 64
#define MENU_CONFIG_TAB_ROWS 10
#define MENU_CONFIG_CHOICES 64
#define MENU_CONFIG_CHOICE_ROWS 8
#define MENU_CONFIG_TEXT 96
#define MENU_CONFIG_HELP 1536
#define MENU_CONFIG_HELP_LINES 2
#define MENU_CONFIG_HELP_WIDTH 464
/* The width of a row from its label's start to the window's inner right edge, and the least room of its value. */
#define MENU_CONFIG_ROW_WIDTH 0x13E
#define MENU_CONFIG_VALUE_ROOM 0x50
static int menuConfigTab;
static ZcfgOption *menuConfigTabOptions[MENU_CONFIG_TAB_OPTIONS];
static int menuConfigTabCount;
static int menuConfigTabCursor;
static char menuConfigTabLabel[MENU_CONFIG_TAB_OPTIONS][MENU_CONFIG_TEXT];
static char menuConfigTabValue[MENU_CONFIG_TAB_OPTIONS][MENU_CONFIG_TEXT];
/* Where the values of the tab start, from the left end of its labels: after the longest label, at the game's own
 * column at least. */
static int menuConfigTabValueX;
static int menuConfigChoiceOpen;
static int menuConfigChoiceCount;
static int menuConfigChoiceCursor;
static int menuConfigChoiceValues[MENU_CONFIG_CHOICES];
static char menuConfigChoiceText[MENU_CONFIG_CHOICES][MENU_CONFIG_TEXT];
/* The Selection window's width, from its longest choice. */
static int menuConfigChoiceWidth;
/* The help of the row in lines, its page shown and two buffers of a page: the help bar takes a new text when its
 * pointer changes. */
static char menuConfigHelp[MENU_CONFIG_HELP];
static int menuConfigHelpPage;
/* How much wider than the original's the help bar was when the help was last laid out. */
static int menuConfigHelpWiden;
static int menuConfigHelpPages;
static unsigned char menuConfigHelpShown[2][MENU_CONFIG_HELP];
static int menuConfigHelpBuffer;
/* The options page opened from the title (x2_menuConfigTitleRun), and its end. */
static int menuConfigFromTitle;
static int menuConfigTitleDone;
static void menuConfigTabsDraw(int originY);
static void menuConfigDrawTab(int x, int y);
static void menuConfigHelpMarkDraw(void);
static unsigned char *menuConfigMessageText(void);

/* Initialized small data of this TU's functions (0x0069D4C8..0x0069D514, .sdata). Values from the original bytes, types
 * from the existing extern declarations. */
int x2_menuLicenseState = 0;
ListCursor *x2_menuCurrentLink = 0;
int x2_menuCurrentSlot = 0;
int x2_menuPreviousCardCursor = 0;
int x2_menuSceneFlags = 0;
unsigned char x2_menuCopilotModeFlag = 0;
int x2_menuChoiceOpenFlag = 0;
int x2_countdownActive = 0;
signed char x2_menuCursorMemory = 0;
signed char x2_menuCursorMemoryAlt = 0;
signed char x2_menuConfigButtonIndexTable[] = {0, 2, 0, 0, 0, 0, 0, 0};
signed char x2_menuMapChoiceDefaultTable[8] = {2, 0, 0, 0, 1, 1, 0, 2};
signed char x2_menuMapChoice = 0;
signed char x2_menuChoiceAction = 0;
signed char x2_menuKeyCheckPending = 0;
unsigned char x2_menuCardAvailabilityBits = 0;
unsigned char x2_menuEquipRowCount = 4;
int x2_menuItemCategoryMask = 0;
unsigned short x2_menuPartnerMask = 0;
unsigned char x2_menuExtraPageIndex = 0;
int x2_menuSavedCursor = -1;

/* Uninitialized static data of this TU's own functions (0x0069E220..0x0069E268, .sbss). Types from the uses in this
 * file. */
static char menuNumberBuffer[8];
static signed char menuSavedSlotState;
static signed char menuSkillModelsReady;
static float menuRingTilt;
static float menuRingTiltPrev;
static unsigned char learnedEtherList[4];
static int equipItemCount;
static signed char mainCommandKindTable[8];
/* PORT: the kind of the Save card that the setting saves.save_anywhere adds after the others of the lower row; it leaves
 * the menu and the field opens the save screen (x2_GameSaveScreenOpen). */
#define MENU_KIND_SAVE 4
int x2_menuSaveChosen;
static unsigned char menuTutorialSavedHeader[4];
static unsigned char menuTutorialSavedFlags0;
static unsigned char menuTutorialSavedFlags1;
static int menuTutorialSavedSkillPoints;
static int menuTutorialSavedClassPoints;
static unsigned char menuTutorialSavedCursors[3];
static unsigned char menuTutorialSavedLicenseState;
static signed char menuUmnImageCount;
static signed char menuUmnImageIndex;
static void *menuUmnImageSourceBuffer;
/* Frame counter of the %t and %g commands of the menu tutorial script. */
static u8 menuTutorialTimer;

/* Control buffer tables: entries below CONTROL_ENTRY_SECTOR_COUNT take CD sector buffers, the rest buffer
   reserves (menuSkillModelBuffersAlloc). */
#define CONTROL_ENTRY_COUNT 11
#define CONTROL_ENTRY_SECTOR_COUNT 4
/* ControlSlot flags bit 1: the slot is active (set by menuSlotSetDirection). */
#define CONTROL_SLOT_FLAG_ACTIVE 0x02
/* ControlSlot flags bit 0: the mark of the slot that is current (set and cleared by the menuFocus and menuScene
 * functions). */
#define CONTROL_SLOT_FLAG_MARK 0x01
/* U.M.N. destination list (menuMapListDraw): row pitch, the text id of row 0 for menuMainTxdEntry, and the right edge
   of the row text. */
#define MENU_ITEM_ROW_HEIGHT 0x20
#define MENU_ITEM_TXD_BASE 0x1E0
#define MENU_ITEM_TEXT_RIGHT_X 0x100
/* Menu sound effect ids for seVoiceStartDefault: cursor move or open, accept, refuse, back out of a list, and
   return to the previous state. */
#define MENU_SE_CURSOR 0x01000001
#define MENU_SE_CONFIRM 0x01000002
#define MENU_SE_REFUSE 0x01000003
#define MENU_SE_BACK 0x01000007
#define MENU_SE_CANCEL 0x01000008

void x2_menuSceneReset(void) {
    x2_xglCdPendingReadsClear();
    x2_ptReset();
    x2_commandRecordTextsBind();
    x2_menuSceneResetStub();
    x2_xglTickReset();
    x2_cursorBufferInit(mainCommandCursors, 6, 6, 0);
    x2_cursorBufferInit(&mainCommandCursors[1], 4, 4, 0);
    x2_cursorBufferInit(menuTabCursor, 0, 0, 0);
    x2_menuSceneFlags = 0;
    x2_menuCopilotModeFlag = 0;
    x2_menuSceneResetNoop();
    x2_fontObjInitGlobals();
    x2_menuSkillModelReset();
    x2_bgLayerInit();
    /* Final packet slot 9 of the render state (menuCallbackHook in the original) runs the callback queue. */
    x2_sRender.menu_callback = (XglRenderPacketCallback)x2_xglCallbackQueueRun;
    x2_cursorBufferTablesInit();
}

void x2_cursorBufferTablesInit(void) {
    x2_cursorBufferInit(mainCommandCursors, 6, 6, 0);
    x2_cursorBufferInit(&mainCommandCursors[1], 4, 4, 0);
    x2_cursorBufferInit(windowListCursor, x2_selectionWindowCount, 0xA, 0);
    x2_cursorBufferInit(recordItemCursor, 0x6B, 0x12, 0);
    x2_cursorBufferInit(learnedEtherCursor, 3, 4, 0);
    x2_cursorBufferInit(commandPageCursor, 7, 7, 0);
    x2_cursorBufferInit(equipSlotCursor, x2_menuEquipRowCount, 4, 0);
    x2_cursorBufferInit(equipItemCursor, 8, 8, 0);
    x2_cursorBufferInit(skillBoardCursorTable, 4, 4, 0);
    x2_cursorBufferInit(&skillBoardCursorTable[1], 8, 8, 0);
    x2_cursorBufferInit(&skillBoardCursorTable[2], 4, 4, 0);
    x2_cursorBufferInit(mapChoiceCursor, 8, 8, 0);
    x2_cursorBufferInit(menuConfigCursor, 8, 8, 0);
    menuSavedSlotState = 0;
    x2_menuKeyCheckPending = 0;
}

/* Refreshes a cursor buffer: while menuCursorMemory is set only the unit size and capacity change, otherwise a full
 * init. */
void x2_cursorBufferSetOrInit(ListCursor *buffer, int capacity, int unit_size, int mode_flags) {
    if (x2_menuCursorMemory != 0) {
        buffer->unit_size = unit_size;
        x2_cursorBufferSetCapacity(buffer, capacity);
    } else {
        x2_cursorBufferInit(buffer, capacity, unit_size, mode_flags);
    }
}

/* Rewinds the cursors of the menu's cursor buffers (their cursor and previous_cursor words) and clears
 * menuSavedSlotState. */
void x2_cursorBuffersRewind(void) {
    ListCursor *entries;

    windowListCursor[0].previous_cursor = 0;
    windowListCursor[0].cursor = 0;
    menuSavedSlotState = 0;
    recordItemCursor[0].previous_cursor = 0;
    recordItemCursor[0].cursor = 0;
    learnedEtherCursor[0].previous_cursor = 0;
    learnedEtherCursor[0].cursor = 0;
    commandPageCursor[0].previous_cursor = 0;
    commandPageCursor[0].cursor = 0;
    equipSlotCursor[0].previous_cursor = 0;
    equipSlotCursor[0].cursor = 0;
    equipItemCursor[0].previous_cursor = 0;
    equipItemCursor[0].cursor = 0;
    entries = skillBoardCursorTable;
    entries[0].previous_cursor = 0;
    entries[0].cursor = 0;
    entries[1].previous_cursor = 0;
    entries[1].cursor = 0;
    entries[2].previous_cursor = 0;
    entries[2].cursor = 0;
    mapChoiceCursor[0].previous_cursor = 0;
    mapChoiceCursor[0].cursor = 0;
    menuConfigCursor[0].previous_cursor = 0;
    menuConfigCursor[0].cursor = 0;
}

/* ControlSlot.state values; 2 and 3 are not named yet. */
enum ControlState {
    CONTROL_STATE_IDLE = 0,
    CONTROL_STATE_BROWSE = 1,
    CONTROL_STATE_RUNNING = 4,
    CONTROL_STATE_CHOICE = 5,
    CONTROL_STATE_CHOICE_APPLY = 6,
    CONTROL_STATE_WAIT = 7
};

/* Stores flag in the slot and marks the slot active (flags bit 1). */
void x2_menuSlotSetDirection(ControlSlot *slot, int flag, int value) {
    flag &= 0xFF;
    if (flag != 0) {
        slot->value = (short)value;
    }
    slot->flag = flag;
    slot->flags |= CONTROL_SLOT_FLAG_ACTIVE;
}

extern void *menuUmnImageBuffers[];
extern FontTrack itemListRowTracks[];

void x2_menuUmnImageReset(void) {
    int i;
    void **sequenceSlot;

    sequenceSlot = menuUmnImageBuffers;
    sequenceSlot += 7;
    for (i = 0; i < 8; i++) {
        if (*sequenceSlot != 0) {
            x2_picture_release(*sequenceSlot);
        }
        *sequenceSlot = 0;
        sequenceSlot -= 1;
    }
    menuUmnImageCount = 0;
    menuUmnImageIndex = 0;
    menuUmnImageSourceBuffer = 0;
    x2_fontTrackSetBoth(&itemListRowTracks[0], 0, 0);
    x2_fontTrackSetBoth(&itemListRowTracks[1], 0, 0);
    x2_fontTrackSetBoth(&itemListRowTracks[2], 0, 0);
    x2_fontTrackSetBoth(&itemListRowTracks[3], 0, 0);
}

extern const char *x2_menuUmnImageFileNames[];

void x2_menuUmnImageLoad(int count) {
    int remaining;
    void *buffer;
    void **sequenceSlot;

    if (count > 0) {
        if (count < 9) {
            for (remaining = 0; remaining < 8; remaining++) {
                if (menuUmnImageBuffers[remaining] != 0) {
                    x2_picture_release(menuUmnImageBuffers[remaining]);
                    menuUmnImageBuffers[remaining] = 0;
                }
            }
            menuUmnImageSourceBuffer = x2_xglCdBufferReserve(0xE000);
            if (count > 0) {
                remaining = count;
                sequenceSlot = menuUmnImageBuffers;
                do {
                    remaining -= 1;
                    buffer = x2_xglCdBufferReserve(0xE000);
                    *sequenceSlot = buffer;
                    sequenceSlot += 1;
                } while (remaining != 0);
            }
            menuUmnImageCount = (signed char)count;
            menuUmnImageIndex = 0;
            x2_xglCdReadFileAsync(x2_menuUmnImageFileNames[0], menuUmnImageSourceBuffer, 4, 0);
        }
    }
}


/* A U.M.N. picture of 448 x 32 pixels of 32 bits, as decoded into its buffer. */
#define MENU_UMN_IMAGE_WIDTH 448
#define MENU_UMN_IMAGE_HEIGHT 32

/* The picture just decoded into buffer goes to the image of the render services that the buffer names
 * (x2_picture_image), which menu_umn_emit_image_sprite draws. */
static void menu_umn_image_decoded(const void *buffer) {
    ZrImage *image;

    if (buffer == 0) {
        return;
    }
    image = x2_picture_image(buffer, MENU_UMN_IMAGE_WIDTH, MENU_UMN_IMAGE_HEIGHT);
    if (image != 0) {
        zr_image_update(image, buffer);
    }
}

/* Sets up JPEG decode of sequence slot index, then advances the sequence counter menuUmnImageIndex and reads the next
   file while it is below menuUmnImageCount. */
void x2_menuUmnImageDecode(u8 sequenceIndex) {
    JpegDecodeControl request;

    memset(&request, 0, sizeof(request));
    request.source = (u8 *)menuUmnImageSourceBuffer;
    request.destination = (u8 *)menuUmnImageBuffers[sequenceIndex];
    x2_xglJpegDecode(&request);
    menu_umn_image_decoded(menuUmnImageBuffers[sequenceIndex]);
    menuUmnImageIndex += 1;
    if ((u8)menuUmnImageIndex < (u8)menuUmnImageCount) {
        x2_xglCdReadFileAsync(x2_menuUmnImageFileNames[(u8)menuUmnImageIndex], menuUmnImageSourceBuffer, 4,
                           (u8)menuUmnImageIndex);
    }
}

/* One U.M.N. picture: the width x height picture decoded at texture (its image, menu_umn_image_decoded) as a sprite
 * over (x, y) to (x + width, y + height) in pixels, one texel a pixel, bilinearly filtered and clamped to the
 * picture, in the colour (shade, shade, shade) and mixed with the picture by the fixed amount alpha
 * ((Cs - Cd) * FIX + Cd), depth test always passing. The original first sent the picture to texture memory. */
static void menu_umn_emit_image_sprite(const void *texture, int width, int height, int x, int y, int shade,
                                       int alpha) {
    ZrImage *image = x2_picture_image(texture, width, height);
    ZrState state;
    X2DrawVertex corners[2];

    if (image == 0) {
        return;
    }
    x2_draw_state(&state);
    x2_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
    x2_draw_blend(&state, 0, 1, 2, 1, alpha);
    x2_draw_filter(&state, 1);
    state.clamp_u = 1;
    state.clamp_v = 1;
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = image;
    state.texture_alpha = 1;
    state.texture_function = ZR_TFX_MODULATE;
    memset(corners, 0, sizeof(corners));
    corners[0].x = x << 4;
    corners[0].y = y << 4;
    corners[1].x = (x + width) << 4;
    corners[1].y = (y + height) << 4;
    corners[1].u = width << 4;
    corners[1].v = height << 4;
    corners[0].rgba = corners[1].rgba = 0x80000000u | ((u32)(shade & 0xFF) * 0x010101u);
    x2_draw_primitives(&state, X2_DRAW_SPRITES, corners, 2, width, height);
}

/* Draws the U.M.N. picture of sequenceIndex at (x, y) once it is decoded; scale (0..128) sets its shade and alpha. */
void x2_menuUmnImageDraw(int x, int y, int sequenceIndex, int scale) {
    void *texture;
    int shade;
    int alpha;

    texture = menuUmnImageBuffers[sequenceIndex];
    shade = ((scale * 96) >> 7) + 32;
    alpha = ((scale << 5) >> 7) + 96;
    if (texture != 0) {
        if ((unsigned char)menuUmnImageIndex >= sequenceIndex + 1) {
            menu_umn_emit_image_sprite(texture, 448, 32, x, y, shade, alpha);
        }
    }
}

extern unsigned char x2_mapListTitleText[];

/* Draws the U.M.N. destination list (title "  Map") with one row per destination. Row i's track lane (i & 1) takes the
 * highlight target, 128 on the selected item and 0 otherwise, and the packet scale is that lane's current value. */
void x2_menuMapListDraw(ListCursor *list) {
    int *target;
    int panelTop;
    int panelHeight;
    int rowY;
    int textX;
    int i;
    int scale;
    int textWidth;
    int selected;

    panelTop = 0x94 - list->capacity * 7;
    panelHeight = list->capacity * MENU_ITEM_ROW_HEIGHT + 0x1B;
    x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_MENU_TEXT_INIT_MARKUP), 0);
    x2_panelDrawNineSlice(x2_menuPanelFrame, 0x1A, panelTop, 0x1CC, panelHeight);
    x2_fontTrackEase(&itemListRowTracks[0]);
    x2_fontTrackEase(&itemListRowTracks[1]);
    x2_fontTrackEase(&itemListRowTracks[2]);
    x2_fontTrackEase(&itemListRowTracks[3]);
    i = 0;
    if (list->capacity != 0) {
        rowY = panelTop;
        do {
            /* Each track of itemListRowTracks serves two rows: the even row on its x lane, the odd row on its y
             * lane. */
            if (i & 1) {
                target = &itemListRowTracks[i >> 1].target_pair.y;
            } else {
                target = &itemListRowTracks[i >> 1].target_pair.x;
            }
            selected = (i == list->cursor);
            *target = selected << 7;
            if (i & 1) {
                target = &itemListRowTracks[i >> 1].current_pair.y;
            } else {
                target = &itemListRowTracks[i >> 1].current_pair.x;
            }
            scale = *target;
            x2_menuUmnImageDraw(0x20, rowY + 0x13, i, scale);
            textX = MENU_ITEM_TEXT_RIGHT_X;
            textWidth = x2_xglFontGetStringWidth(x2_menuMainTxdEntry(i + MENU_ITEM_TXD_BASE));
            textX -= textWidth * 15 >> 5;
            x2_textDrawSegment(textX, rowY + 0x19, x2_menuMainTxdEntry(i + MENU_ITEM_TXD_BASE),
                            selected == 0 ? selected | 2 : selected);
            rowY += MENU_ITEM_ROW_HEIGHT;
            i++;
        } while (i < list->capacity);
    }
    x2_fontObjResetAndBuild();
    x2_menuDrawTitledFrame(0x1E, panelTop + 5, 0x1C4, panelHeight - 10, x2_mapListTitleText);
}

extern unsigned int x2_menuSkillModelSizes[];
extern void *menuSkillModelPxyBuffers[];
extern void *menuSkillModelTxyBuffers[];
extern unsigned char menuSkillModelLoadTally[];

/* Sets up the two 11-entry tables (menuSkillModelPxyBuffers and menuSkillModelTxyBuffers) from the .pxy and .txy size
   pairs at menuSkillModelSizes: the first four entries use the sector allocator, the rest the buffer reserve; then
   clears menuSkillModelLoadTally and menuSkillModelsReady. */
void x2_menuSkillModelBuffersAlloc(void) {
    int index;

    for (index = 0; index < CONTROL_ENTRY_COUNT; index++) {
        if (index < CONTROL_ENTRY_SECTOR_COUNT) {
            menuSkillModelPxyBuffers[index] = x2_xglCdSectorAlloc(x2_menuSkillModelSizes[2 * index]);
            menuSkillModelTxyBuffers[index] = x2_xglCdSectorAlloc(x2_menuSkillModelSizes[2 * index + 1]);
        } else {
            menuSkillModelPxyBuffers[index] = x2_xglCdBufferReserve(x2_menuSkillModelSizes[2 * index]);
            menuSkillModelTxyBuffers[index] = x2_xglCdBufferReserve(x2_menuSkillModelSizes[2 * index + 1]);
        }
        menuSkillModelLoadTally[index] = 0;
    }
    menuSkillModelsReady = 0;
}

/* Clears the eleven per-index tables (two int tables and one byte table), then the flag at menuSkillModelsReady, and
   hands off to menuUmnImageReset. */
void x2_menuSkillModelReset(void) {
    int index;

    for (index = 0; index < CONTROL_ENTRY_COUNT; index++) {
        menuSkillModelPxyBuffers[index] = 0;
        menuSkillModelTxyBuffers[index] = 0;
        menuSkillModelLoadTally[index] = 0;
    }
    menuSkillModelsReady = 0;
    x2_menuUmnImageReset();
}

/* Clears the tail indices 4..10 of the same tables that menuSkillModelReset clears, then the flag at
   menuSkillModelsReady, and hands off to menuUmnImageReset. */
void x2_menuSkillModelTailReset(void) {
    int index;

    for (index = CONTROL_ENTRY_SECTOR_COUNT; index < CONTROL_ENTRY_COUNT; index++) {
        menuSkillModelPxyBuffers[index] = 0;
        menuSkillModelTxyBuffers[index] = 0;
        menuSkillModelLoadTally[index] = 0;
    }
    menuSkillModelsReady = 0;
    x2_menuUmnImageReset();
}

void x2_menuSkillModelReadDone(int key) {
    menuSkillModelLoadTally[((u8)key) >> 1] += 1;
    if (menuSkillModelLoadTally[2] == 3 && menuSkillModelLoadTally[3] == menuSkillModelLoadTally[2] &&
        menuSkillModelLoadTally[4] == menuSkillModelLoadTally[3] &&
        menuSkillModelLoadTally[5] == menuSkillModelLoadTally[4] &&
        menuSkillModelLoadTally[6] == menuSkillModelLoadTally[5] &&
        menuSkillModelLoadTally[7] == menuSkillModelLoadTally[6] &&
        menuSkillModelLoadTally[8] == menuSkillModelLoadTally[7] &&
        menuSkillModelLoadTally[9] == menuSkillModelLoadTally[8] &&
        menuSkillModelLoadTally[10] == menuSkillModelLoadTally[9]) {
        menuSkillModelsReady = 1;
    }
}

extern const char *x2_menuSkillModelFileNames[];

/* Runs once per index: the byte at menuSkillModelLoadTally[index] is set on the first call, then the two files of that
   index are read into the buffers held in menuSkillModelPxyBuffers and menuSkillModelTxyBuffers (buffers and file ids
   not yet proved). */
void x2_menuSkillModelLoadOnce(int index) {
    u8 *tally;
    void *firstBuffer;
    void *secondBuffer;

    tally = &menuSkillModelLoadTally[index];
    if (*tally == 0) {
        firstBuffer = menuSkillModelPxyBuffers[index];
        *tally += 1;
        if (firstBuffer != 0) {
            x2_xglCdReadFileAsync(x2_menuSkillModelFileNames[index * 2], firstBuffer, 3, (index * 2) & 0xFE);
        }
        secondBuffer = menuSkillModelTxyBuffers[index];
        if (secondBuffer != 0) {
            x2_xglCdReadFileAsync(x2_menuSkillModelFileNames[index * 2 + 1], secondBuffer, 3, (index * 2 + 1) & 0xFF);
        }
    }
}

void x2_menuSkillModelTailLoad(void) {
    int index;

    menuSkillModelsReady = 0;
    for (index = CONTROL_ENTRY_SECTOR_COUNT; index < CONTROL_ENTRY_COUNT; index++) {
        menuSkillModelPxyBuffers[index] = x2_xglCdBufferReserve(x2_menuSkillModelSizes[2 * index]);
        menuSkillModelTxyBuffers[index] = x2_xglCdBufferReserve(x2_menuSkillModelSizes[2 * index + 1]);
        menuSkillModelLoadTally[index] = 0;
    }
    for (index = CONTROL_ENTRY_SECTOR_COUNT; index < CONTROL_ENTRY_COUNT; index++) {
        x2_menuSkillModelLoadOnce(index);
    }
}

extern u8 x2_menuTutorialActive;
extern char *x2_menuTutorialLine;
extern unsigned char equipItemList[];
extern unsigned char x2_menuConfigRowKindTable[];
extern ControlSlot menuSlots[];

/* Chooses the menu text id for the current state and passes it to msgRangeSetText when it changed. */
void x2_menuMessageTextUpdate(void) {
    unsigned char *previousText;
    unsigned char *nextText;
    int currentSlot;
    int entry;

    previousText = menuMessageRangeState[0].text;
    nextText = previousText;
    if (x2_menuTutorialActive != 0) {
        nextText = x2_menuTutorialLine;
    } else if (x2_menuCurrentSlot == 0) {
        if ((u8)menuSlots[0].state == 0) {
            if (x2_menuCopilotModeFlag != 0 && mainCommandCursors[0].cursor == 4) {
                nextText = x2_menuMainTxdEntry(433);
            } else {
                nextText = x2_menuMainTxdEntry(mainCommandCursors[0].cursor + 410);
            }
        } else {
            if (mainCommandKindTable[mainCommandCursors[1].cursor] == MENU_KIND_SAVE) {
                nextText = (void *)x2_save_anywhere_help();
            } else {
                nextText = x2_menuMainTxdEntry(mainCommandKindTable[mainCommandCursors[1].cursor] + 416);
            }
        }
    } else if ((x2_menuSceneFlags & 2) != 0) {
        if (x2_menuCopilotModeFlag != 0 && mainCommandCursors[0].cursor == 4) {
            nextText = x2_menuMainTxdEntry(433);
        } else {
            nextText = x2_menuMainTxdEntry(mainCommandCursors[0].cursor + 410);
        }
    } else if (x2_menuCurrentSlot == 6) {
        switch (menuTabCursor[0].cursor) {
        case 0:
            if (x2_menuCopilotModeFlag != 0) {
                nextText = x2_menuMainTxdEntry(431);
            } else {
                nextText = x2_menuMainTxdEntry(428);
            }
            break;
        case 1:
            if (x2_menuCopilotModeFlag != 0) {
                nextText = x2_menuMainTxdEntry(432);
            } else {
                nextText = x2_menuMainTxdEntry(429);
            }
            break;
        }
    } else {
        currentSlot = x2_menuCurrentSlot;
        switch (currentSlot) {
        case 1:
            if ((u8)menuSlots[currentSlot].state == 1) {
                switch (menuTabCursor[0].cursor) {
                case 0: nextText = x2_menuMainTxdEntry(402); break;
                case 1: nextText = x2_menuMainTxdEntry(420); break;
                }
            } else {
                if (windowListCursor[0].capacity != 0) {
                    nextText = x2_hitActionTextGet(x2_selectionUsableItemList[windowListCursor[0].cursor], 1);
                } else {
                    nextText = x2_menuMainTxdEntry(402);
                }
            }
            break;
        case 8:
            if ((u8)menuSlots[currentSlot].state == 1) {
                switch (menuTabCursor[0].cursor) {
                case 0: nextText = x2_menuMainTxdEntry(402); break;
                case 1: nextText = x2_menuMainTxdEntry(420); break;
                }
            } else {
                if (x2_selectionKeyItemBitTest(recordItemCursor[0].cursor + 1) != 0) {
                    nextText = x2_dataBoxCategory3TextGet(recordItemCursor[0].cursor + 1, 1);
                } else {
                    nextText = x2_menuMainTxdEntry(400);
                }
            }
            break;
        case 2: {
            if (learnedEtherCursor[0].capacity != 0) {
                nextText = x2_battleLookupTextGet(learnedEtherList[learnedEtherCursor[0].cursor], 1);
            } else {
                nextText = x2_menuMainTxdEntry(411);
            }
            break;
        }
        case 3: {
            if ((u8)menuSlots[currentSlot].state == 6) {
                ListCursor *cursors = skillBoardCursorTable;

                if (x2_selectionEntryBitOutsideMask(cursors[0].cursor, cursors[1].cursor, cursors[2].cursor,
                                                 x2_menuItemCategoryMask) != 0) {
                    nextText = x2_menuMainTxdEntry(400);
                } else {
                    nextText = x2_selectionSubTextGet(cursors[0].cursor, cursors[1].cursor, cursors[2].cursor, 1);
                }
            } else if ((u8)menuSlots[currentSlot].state == 1) {
                if (menuTabCursor[0].cursor != 0) {
                    nextText = x2_menuMainTxdEntry(437);
                } else {
                    nextText = x2_menuMainTxdEntry(435);
                }
            } else {
                ListCursor *cursors = skillBoardCursorTable;

                if (x2_ptGetMenuMember()->buffer->openGroup < cursors[0].cursor) {
                    nextText = x2_menuMainTxdEntry(436);
                } else {
                    nextText = x2_menuMainTxdEntry(435);
                }
            }
            break;
        }
        case 5:
            if ((u8)menuSlots[currentSlot].state == 1 || (x2_menuCopilotModeFlag == 0 && equipItemCount <= 0)) {
                switch (menuTabCursor[0].cursor) {
                case 0:
                    if (x2_menuCopilotModeFlag != 0) {
                        nextText = x2_menuMainTxdEntry(434);
                    } else {
                        nextText = x2_menuMainTxdEntry(424);
                    }
                    break;
                case 1: nextText = x2_menuMainTxdEntry(425); break;
                case 2: nextText = x2_menuMainTxdEntry(426); break;
                case 3: nextText = x2_menuMainTxdEntry(427); break;
                }
            } else {
                ListCursor *cursorWords = equipSlotCursor;

                if ((cursorWords->mode_flags & 1) != 0) {
                    if (x2_menuCopilotModeFlag != 0) {
                        nextText = x2_itemTextGet(x2_ptGetMenuMember()->buffer->entries[cursorWords->cursor], 1);
                    } else {
                        entry = x2_ptGetMenuMember()->buffer->entries[cursorWords->cursor];
                        if (x2_selectionEntryBitOutsideMask(entry >> 5 & 3, entry >> 2 & 7, entry & 3,
                                                         x2_menuItemCategoryMask) != 0) {
                            nextText = x2_menuMainTxdEntry(400);
                        } else {
                            nextText = x2_selectionRecordTextGet(entry, 1);
                        }
                    }
                } else if (x2_menuCopilotModeFlag != 0) {
                    if (menuTabCursor[0].cursor == 0) {
                        if (x2_selectionPlainCount != 0) {
                            nextText = x2_itemTextGet(x2_selectionAccessoryList[equipItemCursor[0].cursor], 1);
                        } else {
                            nextText = x2_menuMainTxdEntry(434);
                        }
                    }
                } else {
                    entry = equipItemList[equipItemCursor[0].cursor];
                    if (x2_selectionEntryBitOutsideMask(entry >> 5 & 3, entry >> 2 & 7, entry & 3, x2_menuItemCategoryMask) !=
                        0) {
                        nextText = x2_menuMainTxdEntry(400);
                    } else {
                        nextText = x2_selectionRecordTextGet(entry, 1);
                    }
                }
            }
            break;
        case 9: nextText = menuConfigMessageText(); break;
        case 7: nextText = x2_menuMainTxdEntry(403); break;
        case 4: nextText = x2_menuMainTxdEntry(413); break;
        }
    }
    if (previousText != nextText) {
        x2_msgRangeSetText(menuMessageRangeState, nextText);
    }
}


/* Rebuilds the cursor buffers for the layout selected by menuCurrentSlot and sets their capacities from the context. */
void x2_menuRebuildCursorBuffers(void) {
    PartyMember *context;
    int i;
    int count;
    int mode;
    int capacity;

    x2_ptState.menuSlot = mainMenuBlock.cursorByte;
    switch (x2_menuCurrentSlot) {
    case 4:
        if (x2_menuCopilotModeFlag != 0) {
            x2_menuPartnerMask = 1;
            for (i = 0; i < x2_ptGetMenuMember()->buffer->entry_count; i++) {
                if (x2_ptGetMenuMember()->buffer->entries[i] == 0x24) {
                    x2_menuPartnerMask |= 2;
                }
            }
            if (menuSlots[4].state == 5) {
                context = x2_ptGetMenuMember();
                capacity = x2_selectionCopilotRecordCount(context->id, x2_menuPartnerMask);
                x2_cursorBufferSetCapacity(commandPageCursor, capacity);
                return;
            }
            x2_cursorBufferSetCapacity(commandPageCursor, x2_selectionMemberCapacityTable[x2_ptGetMenuMember()->id - 3]);
            return;
        }
        if (menuSlots[4].state == 5) {
            context = x2_ptGetMenuMember();
            capacity = x2_selectionPairRecordCount(context->id, x2_menuPartnerMask);
            x2_cursorBufferSetCapacity(commandPageCursor, capacity);
            return;
        }
        context = x2_ptGetMenuMember();
        capacity = x2_selectionMemberCapacity(context->id);
        x2_cursorBufferSetCapacity(commandPageCursor, capacity);
        return;
    case 2:
        learnedEtherList[0] = learnedEtherList[1] = learnedEtherList[2] = learnedEtherList[3] = 0;
        count = 0;
        for (i = 1; i < 4; i++) {
            if (x2_menuCopilotModeFlag != 0) {
                if (x2_ptGetMenuMember()->id == 12 && x2_dataSkillLearnGet(6, i) != 0) {
                    learnedEtherList[count] = i;
                    count++;
                }
            } else if (x2_dataSkillLearnGet(x2_ptGetMenuMember()->id, i) != 0) {
                learnedEtherList[count] = i;
                count++;
            }
        }
        x2_cursorBufferSetCapacity(learnedEtherCursor, count);
        return;
    case 5:
        x2_cursorBufferSetOrInit(equipSlotCursor, x2_ptGetMenuMember()->buffer->entry_count, 4, 0);
        if (x2_menuCopilotModeFlag == 0) {
            mode = 0;
            switch (menuTabCursor[0].cursor) {
            case 2: mode = 0; break;
            case 0: mode = 1; break;
            case 1: mode = 2; break;
            case 3: mode = 3; break;
            }
            context = x2_ptGetMenuMember();
            equipItemCount = x2_selectionCollectEntries(equipItemList, context, mode, x2_menuItemCategoryMask);
            x2_menuEquipRowCount = x2_selectionSubIsTaken(x2_ptGetMenuMember(), 1, 7, 1) + 3;
            x2_cursorBufferSetCapacity(equipItemCursor, equipItemCount);
            equipItemCursor[0].unit_size = 4;
        }
        return;
    case 3: {
        float *angles = menuRingColumnAngle;
        float x = -0.52359879f;
        float y = -0.34906587f;
        float z = -0.17453294f;
        angles[0] = x;
        angles[1] = y;
        angles[2] = z;
        angles[3] = 0;
    } break;
    }
}

/* Moves the current xglFontCmdMark (flags bit 0) from the old current link to link, and makes link current. */
void x2_menuLinkSetCurrent(ListCursor *link) {
    if (x2_menuCurrentLink != 0) {
        x2_menuCurrentLink->mode_flags &= ~1;
    }
    if (link != 0) {
        link->mode_flags |= 1;
    }
    x2_menuCurrentLink = link;
}

/* Calls menuSlotSetDirection on slot from with flag 3 when from is below to, else 4, but only while flags bit 0x10
   is clear and flags 0x2 is set. */
void x2_menuSlotSetLeaveDirection(int from, int to) {
    if (menuSlots[from].flags & 0x10) {
        return;
    }
    if ((menuSlots[from].flags & CONTROL_SLOT_FLAG_ACTIVE) == 0) {
        return;
    }
    if (from < to) {
        x2_menuSlotSetDirection(&menuSlots[from], 3, 0x80);
    } else {
        x2_menuSlotSetDirection(&menuSlots[from], 4, 0x80);
    }
}

/* Re-issues menuSlotSetDirection on slot to: when its flags bit 0x2 is set, only a flag of 3 or 4 passes. The mode is
   1 when to is below from, 2 when from is below to, and 0 with a zero value when they are equal. */
void x2_menuSlotSetEnterDirection(int to, int from) {
    if (menuSlots[to].flags & CONTROL_SLOT_FLAG_ACTIVE) {
        u8 flag = menuSlots[to].flag;

        if (flag != 3) {
            if (flag != 4) {
                return;
            }
        }
    }
    if (to < from) {
        x2_menuSlotSetDirection(&menuSlots[to], 1, 0x80);
    } else if (from < to) {
        x2_menuSlotSetDirection(&menuSlots[to], 2, 0x80);
    } else {
        x2_menuSlotSetDirection(&menuSlots[to], 0, 0);
    }
}

extern MenuBlock mainMenuBlock;
extern int x2_menuPendingSelection;

void x2_menuFocusRootSlot(void) {
    menuSlots[x2_menuCurrentSlot].flags &= ~CONTROL_SLOT_FLAG_MARK;
    x2_menuSlotSetLeaveDirection(x2_menuCurrentSlot, 0);
    x2_menuSlotSetEnterDirection(7, x2_menuCurrentSlot);
    menuSlots[0].flags |= CONTROL_SLOT_FLAG_MARK;
    x2_menuSceneFlags &= ~1;
    x2_menuPendingSelection = -1;
    mainMenuBlock.flags &= ~1;
    x2_menuCurrentSlot = 0;
    x2_menuSetMode(&mainMenuBlock, 0);
    x2_menuSetSelected(&mainMenuBlock, -1);
    mainMenuBlock.flags &= ~2;
    itemMenuBlock.flags &= ~1;
    x2_menuLinkSetCurrent(0);
    x2_cursorBufferInit(menuTabCursor, 0, 0, 0);
}

void x2_menuFocusSlot(int index, int flag) {
    ControlSlot *slot = &menuSlots[index];

    slot->state = 0;
    slot->flags |= CONTROL_SLOT_FLAG_MARK;
    x2_menuLinkSetCurrent(slot->link);
    x2_menuSlotSetLeaveDirection(x2_menuCurrentSlot, index);
    if (flag != 0) {
        x2_menuSlotSetEnterDirection(7, x2_menuCurrentSlot);
    } else {
        x2_menuSlotSetLeaveDirection(7, index);
    }
    x2_menuSlotSetEnterDirection(index, x2_menuCurrentSlot);
    x2_menuCurrentSlot = index;
}

void x2_menuFocusMainSlot(void) {
    ControlSlot *slot = &menuSlots[7];

    x2_menuSceneFlags |= 1;
    if (x2_menuCopilotModeFlag != 0 && mainCommandCursors[0].cursor == 2) {
        MenuBlock *menu = &mainMenuBlock;

        x2_menuSetMode(menu, 1);
        x2_menuEnableItems(menu, 0xF0F);
        if (menu->cursor < 3) {
            x2_menuSavedCursor = menu->cursor;
            x2_menuSetCursor(menu, menu->cursor + 3);
        }
        x2_menuEnableItems(menu, 0x40E);
        x2_menuPlaceItemCursor(menu, menu->cursor);
        x2_fontTrackAdvance(&menu->tracks[0]);
        x2_fontTrackAdvance(&menu->tracks[1]);
        x2_fontTrackAdvance(&menu->tracks[2]);
    } else {
        x2_menuSetMode(&mainMenuBlock, 1);
        if (x2_menuCopilotModeFlag != 0) {
            x2_menuEnableItems(&mainMenuBlock, 0x401);
        }
    }
    slot->state = 0;
    slot->flags |= CONTROL_SLOT_FLAG_MARK;
    mainMenuBlock.flags |= 1;
    x2_menuLinkSetCurrent(slot->link);
    x2_menuSlotSetLeaveDirection(x2_menuCurrentSlot, 7);
    x2_menuSlotSetEnterDirection(7, x2_menuCurrentSlot);
    x2_menuCurrentSlot = 7;
}

/* Clears the mark bit of the current slot, then sets menuPendingSelection to -1 before the tail call. */
void x2_menuCancelToMainSlot(void) {
    x2_menuPendingSelection = -1;
    menuSlots[x2_menuCurrentSlot].flags &= ~CONTROL_SLOT_FLAG_MARK;
    x2_menuFocusMainSlot();
}

void x2_menuFocusRootSlot(void);
/* Rewinds the cursors of the menu's cursor buffers (their cursor and previous_cursor words) and clears
 * menuSavedSlotState. */
/* Rebuilds the cursor buffers for the layout selected by menuCurrentSlot and sets their capacities from the context. */
void x2_menuRebuildCursorBuffers(void);

typedef union MenuLatch {
    int word;
    u8 bytes[4];
} MenuLatch;

/* Initialized small data of this TU's menu functions (0x0069D514..0x0069D53F, .sdata); the definitions follow the
 * MenuLatch type. */
MenuLatch x2_menuCursorLatch = {-1};
u8 x2_menuTutorialActive = 0;
signed char x2_menuTutorialToggleFlags = 0;
u8 x2_menuLayoutMode = 0;
u8 x2_menuTutorialRestartCount = 0;
u8 x2_menuTutorialHintFlags = 0;
int x2_menuTutorialIndex = 0;
char *x2_menuTutorialLine = 0;
u8 x2_menuTutorialStage = 0;
u8 x2_menuTutorialPanelFlag = 0;
unsigned char x2_mapListTitleText[6] = X2_TEXT_ARRAY(X2_TEXT_MAIN_MAP_LIST_TITLE_TEXT);
u8 x2_mapUnlockProgressTable[7] = {0x0c, 0x3b, 0x49, 0x53, 0x5c, 0x6d, 0x6d};
float x2_selectionRingOpacity = 0.0f;

extern MenuLatch x2_menuCursorLatch;

/* Scene-change handler (menuState is the menu state id): clears the current slot, refreshes the cursors, then switches
   on menuState to set the menu mode and the cursor buffers. */
void x2_menuSceneSetState(int menuState) {
    int savedCursor;
    MenuBlock *stateBlock = &itemMenuBlock;
    ControlSlot *controlSlot = &menuSlots[menuState];

    mainMenuBlock.flags &= ~2;
    menuSlots[x2_menuCurrentSlot].flags &= ~CONTROL_SLOT_FLAG_MARK;
    x2_menuSetValuesMode(stateBlock, 0);
    stateBlock->flags &= ~(1 | 4);
    x2_menuSetSelected(&mainMenuBlock, -1);
    x2_menuPlaceCursor(0, 0, 0, 0);
    if (x2_menuSavedCursor != -1 && menuState != 3) {
        x2_menuEnableItems(&mainMenuBlock, 0xF0F);
        x2_menuSetCursor(&mainMenuBlock, x2_menuSavedCursor);
        x2_menuSavedCursor = -1;
    }
    if (x2_menuPendingSelection == -1) {
        savedCursor = x2_menuCursorLatch.word = x2_menuPendingSelection;
    }
    if (!x2_menuCursorMemory && menuState != x2_menuCurrentSlot) {
        x2_cursorBuffersRewind();
    }
    switch (menuState) {
    case 1:
        x2_seVoiceStartDefault(0x01000006);
        x2_menuSceneFlags &= ~1;
        x2_menuSetMode(&mainMenuBlock, 9);
        mainMenuBlock.flags &= ~1;
        x2_cursorBufferInit(menuTabCursor, 2, 2, 0);
        if (!x2_menuCursorMemoryAlt && x2_menuCurrentSlot == 8) {
            x2_menuFocusSlot(menuState, 0);
            menuSlots[menuState].state = 7;
        } else {
            x2_menuFocusSlot(menuState, 0);
        }
        break;
    case 8:
        x2_seVoiceStartDefault(0x01000006);
        x2_menuSceneFlags &= ~1;
        x2_selectionKeyItemBitsFill();
        x2_menuFocusSlot(menuState, 0);
        break;
    case 2:
        if (x2_menuCursorMemoryAlt != 0 && x2_menuCopilotModeFlag != 0 && x2_ptFindRecord(12) && x2_ptFindRecord(6)) {
            x2_menuSetCursor(&mainMenuBlock, x2_ptFindSlot(12) - 7);
            x2_seVoiceStartDefault(0x01000006);
            x2_menuSceneFlags |= 1;
            x2_menuSetMode(&mainMenuBlock, 3);
            mainMenuBlock.flags &= ~1;
            x2_menuFocusSlot(menuState, 1);
        } else if (x2_menuPendingSelection == -1) {
            if (x2_menuCurrentSlot == 0) {
                x2_seVoiceStartDefault(0x01000002);
            }
            x2_menuFocusMainSlot();
        } else {
            x2_seVoiceStartDefault(0x01000006);
            x2_menuSceneFlags |= 1;
            x2_menuSetMode(&mainMenuBlock, 3);
            mainMenuBlock.flags &= ~1;
            x2_menuFocusSlot(menuState, 1);
        }
        x2_cursorBufferInit(menuTabCursor, 0, 0, 0);
        break;
    case 3:
        if (x2_menuPendingSelection == -1) {
            if (x2_menuCurrentSlot == 0) {
                x2_seVoiceStartDefault(0x01000002);
            }
            x2_menuSceneFlags |= 1;
            if (x2_menuCopilotModeFlag != 0) {
                x2_menuSetMode(&mainMenuBlock, 1);
                x2_menuEnableItems(&mainMenuBlock, 0xF0F);
                if (mainMenuBlock.cursor < 3) {
                    x2_menuSavedCursor = mainMenuBlock.cursor;
                    x2_menuSetCursor(&mainMenuBlock, mainMenuBlock.cursor + 3);
                }
                x2_menuEnableItems(&mainMenuBlock, 0x40E);
                x2_menuPlaceItemCursor(&mainMenuBlock, mainMenuBlock.cursor);
                x2_fontTrackAdvance(&mainMenuBlock.tracks[0]);
                x2_fontTrackAdvance(&mainMenuBlock.tracks[1]);
                x2_fontTrackAdvance(&mainMenuBlock.tracks[2]);
            } else {
                x2_menuSetMode(&mainMenuBlock, 1);
            }
            mainMenuBlock.flags |= 1;
            controlSlot = &menuSlots[7];
            controlSlot->state = 0;
            controlSlot->flags |= CONTROL_SLOT_FLAG_MARK;
            x2_menuLinkSetCurrent(controlSlot->link);
            x2_menuSlotSetLeaveDirection(x2_menuCurrentSlot, 7);
            x2_menuSlotSetEnterDirection(7, x2_menuCurrentSlot);
            x2_menuCurrentSlot = 7;
        } else {
            savedCursor = mainMenuBlock.cursor;
            x2_seVoiceStartDefault(0x01000006);
            x2_menuSceneFlags |= 1;
            x2_menuSetMode(&mainMenuBlock, 3);
            if (x2_menuCopilotModeFlag != 0) {
                x2_menuEnableItems(&mainMenuBlock, 0xF0F);
                if (savedCursor < 3) {
                    x2_menuSavedCursor = savedCursor;
                    x2_menuSetCursor(&mainMenuBlock, savedCursor + 3);
                } else {
                    x2_menuSetCursor(&mainMenuBlock, savedCursor);
                }
                x2_menuEnableItems(&mainMenuBlock, 0x40E);
                x2_menuPlaceItemCursor(&mainMenuBlock, mainMenuBlock.cursor);
                x2_fontTrackAdvance(&mainMenuBlock.tracks[0]);
                x2_fontTrackAdvance(&mainMenuBlock.tracks[1]);
                x2_fontTrackAdvance(&mainMenuBlock.tracks[2]);
                x2_menuCursorLatch.word = mainMenuBlock.cursor;
            }
            mainMenuBlock.flags &= ~1;
            x2_menuFocusSlot(menuState, 1);
        }
        x2_cursorBufferInit(menuTabCursor, 2, 2, 0);
        break;
    case 4:
        if (x2_menuPendingSelection == -1) {
            if (!x2_menuCurrentSlot) {
                x2_seVoiceStartDefault(0x01000002);
            }
            x2_menuFocusMainSlot();
            x2_cursorBufferInit(menuTabCursor, 0, 0, 0);
        } else {
            x2_seVoiceStartDefault(0x01000006);
            x2_menuSceneFlags |= 1;
            x2_menuSetMode(&mainMenuBlock, 3);
            mainMenuBlock.flags &= ~1;
            x2_menuFocusSlot(menuState, 1);
            x2_cursorBufferInit(menuTabCursor, 2, 2, 0);
        }
        break;
    case 5:
        x2_ptState.menuSlot = mainMenuBlock.cursor;
        if (x2_menuPendingSelection == -1) {
            if (x2_menuCurrentSlot == 0) {
                x2_seVoiceStartDefault(0x01000002);
            }
            x2_menuFocusMainSlot();
            x2_cursorBufferInit(menuTabCursor, 0, 4, 0);
            break;
        }
        x2_seVoiceStartDefault(0x01000006);
        x2_menuSceneFlags |= 1;
        x2_menuSetMode(&mainMenuBlock, 3);
        mainMenuBlock.flags &= ~1;
        x2_cursorBufferInit(menuTabCursor, 4, 4, 0);
        if (x2_menuCopilotModeFlag) {
            x2_cursorBufferSetOrInit(equipItemCursor, x2_selectionPlainCount, 8, 0);
            x2_cursorBufferSetOrInit(equipSlotCursor, x2_ptGetMenuMember()->buffer->entry_count, 4, 0);
            x2_cursorBufferSetCapacity(menuTabCursor, 1);
        } else {
            x2_menuEquipRowCount = (u8)(x2_selectionSubIsTaken(x2_ptGetMenuMember(), 1, 7, 1) + 3);
            x2_cursorBufferSetOrInit(equipSlotCursor, x2_ptGetMenuMember()->buffer->entry_count, 4, 0);
            x2_cursorBufferSetCapacity(menuTabCursor, 4);
        }
        x2_menuFocusSlot(menuState, 1);
        break;
    case 6:
        if (x2_menuCurrentSlot == 0) {
            x2_seVoiceStartDefault(0x01000002);
        }
        x2_menuSceneFlags &= ~1;
        x2_menuSetMode(&mainMenuBlock, 1);
        mainMenuBlock.flags &= ~1;
        controlSlot->state = 0;
        controlSlot->flags |= CONTROL_SLOT_FLAG_MARK;
        x2_menuLinkSetCurrent(controlSlot->link);
        x2_menuSlotSetLeaveDirection(x2_menuCurrentSlot, 7);
        x2_menuSlotSetEnterDirection(7, x2_menuCurrentSlot);
        x2_menuCurrentSlot = menuState;
        x2_cursorBufferInit(menuTabCursor, 2, 2, 0);
        break;
    case 9:
        x2_menuSceneFlags &= ~1;
        x2_menuFocusSlot(menuState, 0);
        x2_cursorBufferInit(menuTabCursor, 0, 0, 0);
        x2_xglCdBufferRewind();
        x2_fontObjLoadTexture(8);
        x2_fontObjLoadTexture(9);
        break;
    case 10:
        x2_menuSceneFlags &= ~1;
        x2_menuFocusSlot(menuState, 0);
        x2_cursorBufferInit(menuTabCursor, 0, 0, 0);
        x2_xglCdBufferRewind();
        x2_menuUmnImageLoad(mapChoiceCursor[0].capacity);
        break;
    case 7:
    case 0:
    default: x2_menuFocusRootSlot(); return;
    }
    x2_ptState.menuSlot = mainMenuBlock.cursor;
    x2_menuRebuildCursorBuffers();
}

/* Resets the active studio camera: travel position and rotation to zero (position z 14), fov to 40 degrees,
   then sets its window to (0, 0)-(512, 448). */
void x2_menuSceneCameraSetup(void) {
    XglCamera *camera = x2_xglStudioSelectGetActiveCamera(0);

    camera->travel.position.z = 14.0f;
    camera->travel.fov = 0.69813174f;
    camera->travel.position.x = 0.0f;
    camera->travel.position.y = 0.0f;
    camera->travel.rotation.x = 0.0f;
    camera->travel.rotation.y = 0.0f;
    camera->travel.rotation.z = 0.0f;
    x2_xglCameraSetWindow(camera, 0, 0, 512, 448);
}

void x2_menuUmnImageReset(void);
/* Sets up the two 11-entry tables (menuSkillModelPxyBuffers and menuSkillModelTxyBuffers) from the .pxy and .txy size
 * pairs at menuSkillModelSizes: the first four entries use the sector allocator, the rest the buffer reserve; then
 * clears menuSkillModelLoadTally and menuSkillModelsReady. */
void x2_menuSkillModelBuffersAlloc(void);

void x2_menuSceneLoadAssets(void) {
    while (x2_xglCdServiceIfPending() != 0) {
    }
    x2_xglCdArenaOpen(0, 0);
    x2_xglCdBufferAlloc(0x140000);
    x2_menuUmnImageReset();
    x2_menuSkillModelBuffersAlloc();
    x2_bgLayerLoadAll();
    x2_fontObjLoadTexture(2);
    x2_fontObjLoadTexture(3);
    x2_fontObjLoadTexture(0);
}

void x2_menuSceneUnloadAssets(void) {
    x2_menuUmnImageReset();
    x2_xglCdBufferClear();
    x2_bgLayerResetState();
    x2_fontObjClearSlots();
    x2_xglCdArenaClose();
}

/* menuSceneInit's step and draw callbacks (defined below in this file). */
struct MenuActor;
struct ControlRecord;
struct MenuInputBlock;
int x2_menuMainCommandStep(ControlSlot *slot);
void x2_menuDrawMainCards(ControlSlot *slot);
int x2_menuItemListStep(ControlSlot *slot);
void x2_menuDrawSlotItems(ControlSlot *slot);
int x2_menuEtherPlaceStep(ControlSlot *slot);
void x2_menuDrawEtherPage(ControlSlot *slot);
int x2_menuSkillChargeStep(ControlSlot *slot);
void x2_menuDrawSkillPage(ControlSlot *slot);
int x2_menuTechPageStep(ControlSlot *slot);
void x2_menuDrawCommandPage(ControlSlot *slot);
int x2_menuEquipAssignStep(ControlSlot *slot);
void x2_menuDrawEquipPage(ControlSlot *slot);
int x2_menuPartyFormationStep(ControlSlot *slot);
void x2_menuPartyFormationDrawNone(ControlSlot *slot);
int x2_menuPartyChoiceStep(ControlSlot *slot);
void x2_menuDrawPartyPage(ControlSlot *slot);
int x2_menuKeyItemStep(ControlSlot *slot);
void x2_menuDrawKeyItemDetail(ControlSlot *slot);
int x2_menuConfigSlotStep(ControlSlot *slot);
void x2_menuDrawConfigPage(ControlSlot *slot);
int x2_menuMapChoiceStep(ControlSlot *slot);
void x2_menuMapDraw(ControlSlot *slot);
extern FontTrack extraPanelTrack;
extern FontTrack equipPanelTrack[];
extern u8 x2_mapUnlockProgressTable[7];
extern u8 x2_menuTutorialPanelFlag;
extern u8 x2_menuTutorialStage;
extern u8 x2_menuTutorialHintFlags;
extern float menuRingColumnAngle[4];

void x2_menuSceneInit(void) {
    int i;
    int r;
    int flag;
    int flagsB;
    int seen;
    int k;
    ControlSlot *slot;
    ControlSlot *slot7;
    u8 *slotFlags;
    ListCursor **slotLink;

    x2_ptRefresh();
    x2_ptState.nearbySearchType = x2_uwamonoGetNearbyUnitType();
    x2_menuSceneLoadAssets();

    /* PORT: the options as the settings of the program hold them now, a change of the settings page since the game
     * started included (x2_options.h). */
    x2_padApplySaveSettings();
    x2_menuCursorMemory = x2_SaveData.cursor_memory;
    x2_menuCursorMemoryAlt = x2_SaveData.cursor_memory_alt;
    x2_menuCardAvailabilityBits = 24;
    x2_menuCurrentSlot = 0;
    x2_menuPendingSelection = -1;
    x2_menuChoiceOpenFlag = 0;
    x2_countdownActive = 0;
    equipItemCount = 0;
    x2_menuSavedCursor = -1;
    x2_menuCursorLatch.word = -1;
    x2_menuChoiceAction = 0;
    if (x2_xglFlagsGet1(231)) {
        x2_menuCardAvailabilityBits = (x2_menuCardAvailabilityBits | 4) + 16;
    }
    if (x2_xglFlagsGet1(232)) {
        x2_menuCardAvailabilityBits = (x2_menuCardAvailabilityBits | 2) + 16;
    }
    if (x2_ptState.nearbySearchType == 9 ||
        (x2_ptState.progress->mapId != -1 && (unsigned int)(x2_gameWork.mapId - 5510) >= 601)) {
        x2_menuCardAvailabilityBits = (x2_menuCardAvailabilityBits | 1) + 16;
    }

    x2_menuEquipRowCount = 3;
    x2_menuItemCategoryMask = 1;
    for (i = 1; i < 32; i++) {
        if (x2_dataBoxChkCategory4(i)) {
            x2_menuItemCategoryMask |= 1 << i;
            if (x2_dataBoxChkCategory3(i + 76) == 0) {
                x2_dataBoxIncCategory3(i + 76);
            }
        }
    }

    if (x2_menuCopilotModeFlag != 0) {
        x2_menuPartnerMask = 1;
    } else {
        x2_menuPartnerMask = 1;
        for (i = 0; i < 16; i++) {
            if (x2_slotPairTest(i + 1)) {
                x2_menuPartnerMask |= 1 << i;
            }
        }
    }
    if (x2_menuCopilotModeFlag != 0) {
        x2_menuEquipRowCount = 3;
    }

    x2_selectionRebuildWindowList();
    x2_selectionRebuildList();
    x2_menuFocusRootSlot();
    x2_menuSaveChosen = 0;
    if (x2_save_anywhere_on()) {
        x2_menuCardAvailabilityBits += 16;
    }
    x2_cursorBufferSetOrInit(mainCommandCursors, 6, 6, 0);
    x2_cursorBufferSetOrInit(&mainCommandCursors[1], x2_menuCardAvailabilityBits >> 4, 4, 0);

    mainCommandKindTable[0] = -1;
    mainCommandKindTable[1] = -1;
    mainCommandKindTable[2] = -1;
    mainCommandKindTable[3] = -1;
    for (i = 0; i < (x2_menuCardAvailabilityBits >> 4); i++) {
        mainCommandKindTable[i] = -1;
        seen = 0;
        for (k = 0; k < 4; k++) {
            if (x2_menuCardAvailabilityBits & (1 << k)) {
                if (seen == i) {
                    mainCommandKindTable[i] = k;
                    break;
                }
                seen++;
            }
        }
    }
    if (x2_save_anywhere_on()) {
        mainCommandKindTable[(x2_menuCardAvailabilityBits >> 4) - 1] = MENU_KIND_SAVE;
    }

    x2_menuResetItems(&mainMenuBlock, x2_menuCopilotModeFlag);
    x2_menuResetItems(&itemMenuBlock, x2_menuCopilotModeFlag);
    x2_menuHide(&mainMenuBlock, 0);
    x2_menuHide(&itemMenuBlock, 4);
    x2_menuSetValuesMode(&itemMenuBlock, 0);
    x2_fontTrackSetBoth(&extraPanelTrack, 0x200, 0);
    /* PORT: keep the parked button-hint panel past the left edge of wider pictures while hidden. */
    x2_fontTrackSetBoth(equipPanelTrack, -0x110 - (x2_frame_picture_extend() > 0 ? x2_frame_picture_extend() : 0),
                        x2_menuEquipRowCount * 16 + x2_menuCopilotModeFlag * 12 + 0x104);

    r = x2_xglFlagsGet8(401);
    flag = r < 12 || (unsigned int)(r - 102) < 4;
    if ((unsigned int)(r - 50) < 8 || (unsigned int)(r - 79) < 9) {
        x2_menuExtraPageIndex = 2;
    } else {
        x2_menuExtraPageIndex = flag;
    }
    if (r < 7) {
        mainMenuBlock.items[3].flags |= 0x100000;
    }

    x2_cursorBufferSetOrInit(windowListCursor, x2_selectionWindowCount, 10, 0);
    x2_cursorBufferSetOrInit(recordItemCursor, 107, 18, 0);
    x2_cursorBufferSetOrInit(learnedEtherCursor, 3, 4, 0);
    x2_cursorBufferSetOrInit(commandPageCursor, 7, 7, 0);
    x2_cursorBufferSetOrInit(equipSlotCursor, x2_menuEquipRowCount, 4, 0);
    x2_cursorBufferSetOrInit(equipItemCursor, 8, 8, 0);
    x2_cursorBufferSetOrInit(skillBoardCursorTable, 4, 4, 0);
    x2_cursorBufferSetOrInit(&skillBoardCursorTable[1], 8, 8, 0);
    x2_cursorBufferSetOrInit(&skillBoardCursorTable[2], 4, 4, 0);
    x2_cursorBufferSetOrInit(mapChoiceCursor, 8, 8, 0);

    x2_menuCurrentLink = 0;
    flagsB = x2_xglFlagsGet8(401);
    mapChoiceCursor[0].capacity = 0;
    for (i = 0; i < 7; i++) {
        if (x2_mapUnlockProgressTable[i] <= flagsB) {
            mapChoiceCursor[0].capacity += 1;
        }
    }
    if (x2_ptState.progress->mapFlag != 0) {
        mapChoiceCursor[0].capacity = 8;
    }
    if (flagsB < 91) {
        x2_menuMapChoiceDefaultTable[0] = 0;
    } else {
        x2_menuMapChoiceDefaultTable[0] = 2;
    }

    x2_cursorBufferSetOrInit(menuConfigCursor, 7, 8, 0);
    x2_menuPlaceCursor(0, 0, 0, 0);
    x2_menuSceneFlags = 0;

    for (i = 0; i < 11; i++) {
        menuSlots[i].value = 0;
        menuSlots[i].flag = 0;
        menuSlots[i].flags = 0;
        menuSlots[i].link = 0;
        menuSlots[i].state = 0;
        menuSlots[i].step = 0;
        menuSlots[i].callback = 0;
    }
    slot = menuSlots;
    slotFlags = &slot->flags;
    *slotFlags |= CONTROL_SLOT_FLAG_MARK | 0x10;
    slotLink = &slot->link;
    slot->step = x2_menuMainCommandStep;
    slot->callback = x2_menuDrawMainCards;
    *slotLink = mainCommandCursors;
    x2_menuSlotSetDirection(slot, 1, 128);
    if (x2_menuCursorMemory != 0) {
        slot->state = menuSavedSlotState;
    }

    slot[1].step = x2_menuItemListStep;
    slot[1].callback = x2_menuDrawSlotItems;
    slot[1].link = windowListCursor;
    slot[2].step = x2_menuEtherPlaceStep;
    slot[2].callback = x2_menuDrawEtherPage;
    slot[3].step = x2_menuSkillChargeStep;
    slot[3].callback = x2_menuDrawSkillPage;
    slot[4].step = x2_menuTechPageStep;
    slot[4].callback = x2_menuDrawCommandPage;
    slot[5].step = x2_menuEquipAssignStep;
    slot[5].callback = x2_menuDrawEquipPage;
    slot[6].step = x2_menuPartyFormationStep;
    slot[6].callback = x2_menuPartyFormationDrawNone;
    slot[7].step = x2_menuPartyChoiceStep;
    slot7 = &slot[7];
    slot[2].link = learnedEtherCursor;
    slot7->callback = x2_menuDrawPartyPage;
    slot[3].link = skillBoardCursorTable;
    slot[4].link = commandPageCursor;
    slot[5].link = equipItemCursor;
    x2_menuSlotSetDirection(slot7, 1, 128);

    slot[8].step = x2_menuKeyItemStep;
    slot[8].callback = x2_menuDrawKeyItemDetail;
    slot[8].link = recordItemCursor;
    slot[9].step = x2_menuConfigSlotStep;
    slot[9].callback = x2_menuDrawConfigPage;
    slot[9].link = menuConfigCursor;
    slot[10].step = x2_menuMapChoiceStep;
    slot[10].callback = x2_menuMapDraw;
    slot[10].link = mapChoiceCursor;
    x2_menuResetState(menuMessageRangeState);

    x2_menuTutorialActive = 0;
    x2_menuTutorialLine = 0;
    x2_menuTutorialPanelFlag = 0;
    x2_menuTutorialStage = 0;
    x2_menuTutorialHintFlags = 0;
    x2_xglPadSetRepeat(0, 0xF00C, 6, 2);

    menuRingTilt = 0.47123894f;
    menuRingTiltPrev = 0.47123894f;
    menuRingColumnAngle[0] = -0.5235988f;
    menuRingColumnAngle[1] = -0.34906587f;
    menuRingColumnAngle[2] = -0.17453294f;
    menuRingColumnAngle[3] = 0;
    x2_yg2PathInit();
    x2_ysegfResetSelection();
    x2_menuRebuildCursorBuffers();
    x2_menuMessageTextUpdate();

    if (x2_menuKeyCheckPending != 0) {
        if (mainCommandKindTable[0] == 0) {
            menuSlots[0].state = 1;
            x2_cursorBufferSetOffset(*slotLink + 1, 0);
        } else {
            x2_menuKeyCheckPending = 0;
        }
    }
}

extern const float x2_menuModelRowHeight;
extern const float x2_menuModelRowStep;
extern const float x2_menuModelBaseY;

void x2_menuModelDraw(int index, float tx, float ty, float tz, float rotX, float rotY, float scale, int hasTransform) {
    void *txyBlock;
    void *modelId;

    if (hasTransform != 0) {
        x2_xglMatrixStackUnit();
        x2_xglMatrixStackRotY(0.2f);
        menuModelDrawVector.x = -2.75f;
        menuModelDrawVector.z = 9.5f;
        menuModelDrawVector.w = 1.0f;
        menuModelDrawVector.y = x2_menuModelBaseY - (float)mainMenuBlock.position.current_pair.y * x2_menuModelRowHeight * x2_menuModelRowStep;
        x2_xglMatrixStackTrans(&menuModelDrawVector);
        x2_xglMatrixStackRotX(rotX);
        x2_xglMatrixStackRotY(rotY);
        menuModelDrawVector.x = tx;
        menuModelDrawVector.y = ty;
        menuModelDrawVector.z = tz;
        menuModelDrawVector.w = 1.0f;
        x2_xglMatrixStackTrans(&menuModelDrawVector);
        menuModelDrawVector.x = menuModelDrawVector.y = menuModelDrawVector.z = scale;
        menuModelDrawVector.w = 1.0f;
        x2_xglMatrixStackScale(&menuModelDrawVector);
        x2_xglMatrixStackSave(menuModelDrawMatrix);
    }
    x2_nmlModelSetDrawMatrix(menuModelDrawMatrix);
    txyBlock = menuSkillModelTxyBuffers[index];
    if (txyBlock != 0) {
        x2_nmlModelSetTexture(txyBlock);
    }
    modelId = menuSkillModelPxyBuffers[index];
    if (modelId != 0) {
        x2_pxySubmitModel(modelId);
    }
}

void x2_menuModelDrawRotated(int index, float tx, float ty, float tz, float rotX, float rotY, float rotZ, float yaw,
                          int hasTransform) {
    void *txyBlock;
    void *modelId;
    float modelScale;

    if (hasTransform != 0) {
        x2_xglMatrixStackUnit();
        x2_xglMatrixStackRotY(yaw);
        menuModelRotatedVector[0].x = tx;
        menuModelRotatedVector[0].y = ty;
        menuModelRotatedVector[0].z = tz;
        menuModelRotatedVector[0].w = 1.0f;
        x2_xglMatrixStackTrans(menuModelRotatedVector);
        x2_xglMatrixStackRotX(rotX);
        x2_xglMatrixStackRotY(rotY);
        x2_xglMatrixStackRotZ(rotZ);
        modelScale = 5.0f;
        menuModelRotatedVector[0].w = 1.0f;
        menuModelRotatedVector[0].z = modelScale;
        menuModelRotatedVector[0].y = modelScale;
        menuModelRotatedVector[0].x = modelScale;
        x2_xglMatrixStackScale(menuModelRotatedVector);
        x2_xglMatrixStackSave(menuModelRotatedMatrix[0]);
    }
    x2_nmlModelSetDrawMatrix(menuModelRotatedMatrix[0]);
    txyBlock = menuSkillModelTxyBuffers[index];
    if (txyBlock != 0) {
        x2_nmlModelSetTexture(txyBlock);
    }
    modelId = menuSkillModelPxyBuffers[index];
    if (modelId != 0) {
        x2_pxySubmitModel(modelId);
    }
}

typedef union FloatBits {
    float f;
    int i;
} FloatBits;

extern float x2_selectionRingOpacity;

/* PORT: the tick that the logic frame's draw of the rings read. */
static int menuRingTick;


/* PORT: the rings' tilt and column turns that the draw of a logic frame showed, for the logic frame and the one
 * before it, and the opacity of the two party models (main/step_loop.h). A picture between two logic frames shows
 * them on their way from the logic frame before; the turns go the shorter way round. */
typedef struct MenuRingForm {
    unsigned long long logic;
    float tilt;
    float column[4];
    float opacity;
} MenuRingForm;

static MenuRingForm menuRingForms[2] = {{~0ull, 0.0f, {0.0f}, 0.0f}, {~0ull, 0.0f, {0.0f}, 0.0f}};
static MenuRingForm menuRingOpacities[2] = {{~0ull, 0.0f, {0.0f}, 0.0f}, {~0ull, 0.0f, {0.0f}, 0.0f}};

/* The logic frame's own form is kept on its draw; a draw run reads it. */
static void menuRingFormKeep(MenuRingForm forms[2]) {
    const unsigned long long logic = x2_xglStepLogicFrame();

    if (forms[1].logic != logic) {
        forms[0] = forms[1];
        forms[1].logic = logic;
    }
}

static int menuRingFormBetween(const MenuRingForm forms[2]) {
    return x2_StepShown < 1.0f && forms[0].logic != ~0ull && forms[0].logic + 1 == forms[1].logic;
}

static void menuRingFormShown(float *tilt, float column[4]) {
    const MenuRingForm *before = &menuRingForms[0];
    const MenuRingForm *now = &menuRingForms[1];
    int i;

    if (!x2_StepDrawRun) {
        menuRingFormKeep(menuRingForms);
        menuRingForms[1].tilt = menuRingTilt;
        for (i = 0; i < 4; i++) {
            menuRingForms[1].column[i] = menuRingColumnAngle[i];
        }
    }
    *tilt = now->tilt;
    for (i = 0; i < 4; i++) {
        column[i] = now->column[i];
    }
    if (menuRingFormBetween(menuRingForms)) {
        *tilt = before->tilt + (now->tilt - before->tilt) * x2_StepShown;
        for (i = 0; i < 4; i++) {
            float turn = now->column[i] - before->column[i];

            while (turn > 3.14159274f) {
                turn -= 6.2831855f;
            }
            while (turn < -3.14159274f) {
                turn += 6.2831855f;
            }
            column[i] = before->column[i] + turn * x2_StepShown;
        }
    }
}

static float menuRingOpacityShown(void) {
    if (!x2_StepDrawRun) {
        menuRingFormKeep(menuRingOpacities);
        menuRingOpacities[1].opacity = x2_selectionRingOpacity;
    }
    if (menuRingFormBetween(menuRingOpacities)) {
        return menuRingOpacities[0].opacity + (menuRingOpacities[1].opacity - menuRingOpacities[0].opacity) * x2_StepShown;
    }
    return menuRingOpacities[1].opacity;
}

void x2_menuSelectionRingDraw(int mode) {
    float columnSpeed[4];
    int passCount;
    PartyMember *ctx;
    int tick;
    int i;
    int row;
    int col;
    int entryCount;
    int k;
    unsigned char highlight;
    int busy;
    float zoom;
    float pulse;
    float f22;
    float f21;
    float tilt;
    float f20;
    float cellRadius;
    float cellAngle;
    float prev;
    int flag3;
    int tailIdx;
    float cellY;
    int flag;
    float spacing;
    float shownTilt;
    float shownColumn[4];
    float opacity;

    passCount = (mode != 0) ? 2 : 1;
    if ((menuSlots[3].flags & CONTROL_SLOT_FLAG_ACTIVE) && *(unsigned char *)&menuSkillModelsReady != 0) {
        ctx = x2_ptGetMenuMember();
        flag = menuSlots[3].flag;
        switch (flag) {
        case 1:
        case 2: i = 128 - menuSlots[3].value; break;
        case 3:
        case 4: i = menuSlots[3].value; break;
        default: i = 128; break;
        }
        i = (i * i) >> 7;
        zoom = (float)i * 0.0078125f;
        f20 = 3.14159274f;
        /* PORT: a draw run of the menu (main/step_loop.h) turns the rings by the logic frame's tick, which the
         * loop has advanced since, and a picture between two logic frames shows the rings' turn and pulse
         * on their way from the tick before. */
        if (!x2_StepDrawRun) {
            menuRingTick = x2_xglTickGet();
        }
        tick = menuRingTick;
        if (x2_StepShown < 1.0f) {
            const float shown = (float)tick - 1.0f + x2_StepShown;
            const float turn = shown - 4096.0f * floorf(shown / 4096.0f);

            pulse = (x2_xglSin((shown - 16.0f * floorf(shown / 16.0f)) * f20 * 0.125f) + 1.0f) * 1.5f;
            f21 = (4095.0f - turn) * f20 * 0.001953125f;
        } else {
            pulse = (x2_xglSin((float)(tick & 0xF) * f20 * 0.125f) + 1.0f) * 1.5f;
            f21 = (float)((~tick) & 0xFFF) * f20 * 0.001953125f;
        }
        menuRingFormShown(&shownTilt, shownColumn);
        f22 = zoom * 0.4f;
        for (i = 0; i < passCount; i++) {
            {
                x2_nmlModelSetTransparency(zoom * 0.7f);
                x2_menuModelDraw(2, 0.0f, 0.0f, 0.0f, shownTilt, f21, 0.2f, 1);
                x2_nmlModelSetTransparency(f22);
                x2_menuModelDraw(7, 0.0f, 0.0f, 0.0f, shownTilt, f21, 0.2f, 0);
                x2_nmlModelSetTransparency(f22);
                x2_menuModelDraw(8, 0.0f, 0.0f, 0.0f, shownTilt, f21, 0.2f, 0);
                x2_nmlModelSetTransparency(f22);
                x2_menuModelDraw(9, 0.0f, 0.0f, 0.0f, shownTilt, f21, 0.2f, 0);
                x2_nmlModelSetTransparency(f22);
                x2_menuModelDraw(10, 0.0f, 0.0f, 0.0f, shownTilt, f21, 0.2f, 0);
                x2_nmlModelSetTransparency(pulse * zoom);
                x2_menuModelDraw(10 - skillBoardCursorTable[0].cursor, 0.0f, 0.0f, 0.0f, shownTilt, f21, 0.2f, 0);
            }
        }
        columnSpeed[0] = columnSpeed[1] = columnSpeed[2] = columnSpeed[3] = 0.0210000016f;
        for (i = 0; i < 28; i++) {
            col = i >> 3;
            row = i & 7;
            entryCount = x2_selectionSlotTakenCount(ctx, col, row);
            if (entryCount != 0) {
                cellRadius = (float)(3 - col) * 0.184f + 0.355f;
                cellY = 0.0f;
                if (col < 3) {
                    cellAngle = (float)row;
                    cellAngle *= 3.14159274f;
                    cellAngle *= 0.25f;
                    f22 = x2_xglCos(cellAngle) * cellRadius;
                    f20 = x2_xglSin(cellAngle) * cellRadius;
                    columnSpeed[col] = columnSpeed[col] - 0.0005f * (float)entryCount;
                } else {
                    cellAngle = (float)row;
                    cellAngle *= 3.14159274f;
                    cellAngle *= 0.5f;
                    f22 = x2_xglCos(cellAngle) * cellRadius;
                    f20 = x2_xglSin(cellAngle) * cellRadius;
                    columnSpeed[col] = columnSpeed[col] - 0.001f * (float)entryCount;
                }
                busy = x2_selectionGroupIsComplete(ctx, col);
                if (passCount != 0) {
                    k = passCount;
                    do {
                        if ((unsigned char)menuSlots[3].state != 4 && (unsigned char)menuSlots[3].state != 1 &&
                            (skillBoardCursorTable[0].cursor * 8 + skillBoardCursorTable[1].cursor) == i) {
                            highlight = 1;
                            x2_nmlModelSetTransparency(pulse * zoom);
                        } else {
                            highlight = 0;
                            x2_nmlModelSetTransparency(zoom);
                        }
                        x2_menuModelDraw(entryCount + 2, f22, cellY, f20, shownTilt, -shownColumn[i >> 3], 0.2f, 1);
                        if (!((busy != 0 || entryCount < 3) && highlight == 0)) {
                            x2_nmlModelSetTransparency(zoom);
                            x2_menuModelDraw(entryCount + 2, f22, cellY, f20, shownTilt, -shownColumn[i >> 3], 0.2f,
                                          0);
                        }
                        k--;
                    } while (k != 0);
                }
            }
        }
        /* PORT: the rings' tilt and turns move once per logic frame; a draw run moves nothing. */
        if (x2_StepDrawRun) {
            goto ringsMoved;
        }
        f21 = menuRingTilt;
        tilt = f21;
        tilt += (tilt - menuRingTiltPrev) * 0.7f;
        tilt += (float)x2_PadData[0].rightY * 0.000199999995f;
        menuRingTiltPrev = f21;
        if (tilt < 0.0f) {
            tilt = 0.0f;
        }
        menuRingTilt = tilt;
        if (1.57079637f < tilt) {
            ((FloatBits *)&menuRingTilt)->f = 1.57079637f;
        }
        if (x2_PadData[0].directionHeld & PAD_R3) {
            tilt = menuRingTilt + (0.471238941f - menuRingTilt) * 0.1f;
            menuRingTilt = tilt;
        }
        for (i = 0; i < 4; i++) {
            menuRingColumnAngle[i] = menuRingColumnAngle[i] + columnSpeed[i];
            while (6.2831855f < menuRingColumnAngle[i]) {
                menuRingColumnAngle[i] -= 6.2831855f;
            }
        }
    ringsMoved:;
    }
    /* PORT: the opacity of the two party models eases once per logic frame and is shown on its way
     * between two logic frames. */
    if (!x2_StepDrawRun) {
        u8 slotFlags, slotFlag;

        /* The logic frame's own state of the slot: the picture's values may be in (main/step_loop.h). */
        x2_StepShownLogicalRead(&menuSlots[7].flags, X2_STEP_SHOWN_BYTE_HELD, &slotFlags);
        x2_StepShownLogicalRead(&menuSlots[7].flag, X2_STEP_SHOWN_BYTE_HELD, &slotFlag);
        if (menuSkillModelLoadTally[0] != 3 || menuSkillModelLoadTally[1] != menuSkillModelLoadTally[0]) {
            x2_selectionRingOpacity = 0.0f;
        }
        if (!(mainMenuBlock.flags & 2) && (slotFlags & CONTROL_SLOT_FLAG_ACTIVE) && slotFlag == 0 &&
            ((mainMenuBlock.layout < 2U) || mainMenuBlock.layout == 5 || mainMenuBlock.layout == 6)) {
            x2_selectionRingOpacity = x2_selectionRingOpacity + (1.0f - x2_selectionRingOpacity) * 0.08f;
        } else {
            x2_selectionRingOpacity = x2_selectionRingOpacity * 0.9f;
        }
    }
    opacity = menuRingOpacityShown();
    if (menuSkillModelLoadTally[0] == 3) {
        if (menuSkillModelLoadTally[1] == menuSkillModelLoadTally[0]) {
            if (0.0f < opacity) {
                x2_nmlModelSetTransparency(opacity);
                x2_menuModelDrawRotated(0, -2.8f, -2.4f, 3.6f, -0.2f, -0.4f, -0.1f, 0.0f, 1);
                x2_nmlModelSetTransparency(opacity);
                x2_menuModelDrawRotated(1, 2.6f, -2.4f, 2.6f, -0.2f, -0.4f, -0.1f, -0.24f, 1);
            }
        }
    }
}

/* Submits the four object requests of the layout at base: ids 0xE4 and 0xE6, then 0xEA twice. */
void x2_menuDrawLabelBarFrame(int base) {
    x2_menuDrawCell(0xE4, 0, base, 0x11);
    x2_menuDrawCell(0xE6, 0, base - 0x1D, 0x11);
    x2_menuDrawCellSized(0xEA, 0, base, 0x200, 0x10, 0x801);
    x2_menuDrawCellSized(0xEA, 0, base + 0x19, 0x200, 0x10, 0x801);
}

/* Draws the menu overlays, each one gated by its flag, then flushes the font queue. */
void x2_menuSceneDrawOverlays(void) {
    x2_ptState.menuSlot = mainMenuBlock.cursorByte;
    if (x2_menuTutorialPanelFlag != 0) {
        mainMenuBlock.position.target_pair.y = -0x30;
    } else {
        mainMenuBlock.position.target_pair.y = 0;
    }
    if (x2_menuTutorialActive != 0) {
        x2_screenFadeQuadDraw(0x40);
    }
    x2_fontObjResetAndBuild();
    if (x2_menuChoiceOpenFlag != 0) {
        x2_choiceDraw();
    }
    if (x2_countdownActive != 0) {
        x2_countdownDraw();
    }
    x2_xglFontFlush();
}

extern u8 x2_menuMainCardLabelMarkup[];
extern char x2_menuMainCardLabelBuffer[];
extern signed char x2_menuMainCardLabelRangeTable[];
extern short x2_menuMainCardLabelIdTable[];

/* PORT: the label of the Save card (MENU_KIND_SAVE), which has no picture of its own: the save screen's own word for
 * saving, centred at (centreX, y), brighter on the selected card. */
static void menuSaveCardLabel(int centreX, int y, int selected) {
    const unsigned char *label = x2_menuMainTxdEntry(0x200);
    int width = x2_xglFontGetStringWidth((const char *)label);

    if (selected) {
        x2_fontObjSetColor(0x3F80000080808080ULL);
    } else {
        x2_fontObjSetColor(0x3F80000080606060ULL);
    }
    x2_textDrawShadow(centreX - width / 2, y, label, 0xFE00ULL << 46);
    x2_fontObjResetColor();
}

void x2_menuDrawMainCards(ControlSlot *slot) {
    int originY;
    int labelCount;
    int i;
    int labelSpan;
    int lo;
    int centerX;
    int width;
    int w;
    int scale;
    int k13;
    short *labelIds;
    char *labelBuffer;
    char *labelText;
    int cellDrawX;
    int cellPitch;
    u8 *labelMarkup;
    int cellW;
    int cellX;
    int cardX;
    int w2;
    int k;
    int slots;

    if (x2_menuTutorialActive != 0 && (slot->flags & 4) == 0) {
        return;
    }
    originY = mainMenuBlock.position.current_pair.y;
    x2_fontObjResetAndBuild();
    /* PORT: the bar of the help text and the bar of the page's labels cross the picture: they run from edge to edge of
     * a wider picture. */
    x2_frame_anchor_set(ZR_ANCHOR_SPAN);
    x2_menuDrawScrollFrame(x2_menuTutorialPanelFlag * 3 + 4);
    x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
    if (x2_menuCurrentSlot == 9) {
        /* PORT: the options page names its tabs in the bar of the page's labels, in place of the row of the Options
         * card, as the pages of several parts do. */
        menuConfigTabsDraw(originY);
    }
    if (x2_menuCurrentSlot != 0 && x2_menuCurrentSlot != 9) {
        if (x2_menuCurrentSlot != 10) {
            x2_frame_anchor_set(ZR_ANCHOR_SPAN);
            x2_menuDrawLabelBarFrame(originY + 57);
            x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
            if ((x2_menuSceneFlags & 2) == 0) {
                labelCount = 12;
                if (x2_menuCurrentSlot != 7) {
                    labelCount = menuSlots[0].link->cursor * 2 + (x2_menuCopilotModeFlag != 0);
                }
                labelIds = x2_menuMainCardLabelIdTable + x2_menuMainCardLabelRangeTable[labelCount * 2];
                labelCount = x2_menuMainCardLabelRangeTable[labelCount * 2 + 1];
                x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_MENU_TEXT_INIT_MARKUP), 0);
                i = 0;
                if (labelCount > 0) {
                    labelBuffer = x2_menuMainCardLabelBuffer + 2;
                    labelText = x2_menuMainCardLabelBuffer;
                    labelMarkup = x2_menuMainCardLabelMarkup;
                    labelSpan = 612;
                    do {
                        slots = labelCount + 1;
                        centerX = labelSpan / slots - 50;
                        labelSpan += 612;
                        strcpy(labelBuffer, x2_menuMainTxdEntry(*labelIds++));
                        width = x2_xglFontGetStringWidth(labelText);
                        if (i == menuTabCursor[0].cursor || x2_menuCurrentSlot == 7) {
                            labelMarkup[2] = 0x0D;
                            labelMarkup[1] = 0x0D;
                            k13 = 13;
                            w = width * k13;
                            width = w >> 4;
                            labelMarkup[4] = 0x6D;
                            labelMarkup[5] = 0x72;
                            labelMarkup[6] = 0x7F;
                            labelMarkup[10] = 0x0B;
                            labelMarkup[11] = 0x20;
                            labelMarkup[12] = 0x54;
                            x2_textDrawSegment(0, 0, labelMarkup, 0);
                            x2_textDrawSegment(centerX - (w >> 5), originY + 61, labelText, 0);
                            if (x2_menuCurrentSlot == 4 || (unsigned char)menuSlots[x2_menuCurrentSlot].state == 1) {
                                x2_menuDrawSelectArrows(centerX - ((width + 16) >> 1), width + 16, originY);
                            }
                        } else {
                            w2 = 12;
                            w2 = width * w2;
                            labelMarkup[2] = 12;
                            labelMarkup[1] = 12;
                            labelMarkup[10] = 0;
                            labelMarkup[11] = 1;
                            labelMarkup[4] = 0x38;
                            labelMarkup[5] = 0x37;
                            labelMarkup[6] = 0x6A;
                            labelMarkup[12] = 0x4E;
                            x2_textDrawSegment(0, 0, labelMarkup, 0);
                            x2_textDrawSegment(centerX - (w2 >> 5), originY + 62, labelText, 0);
                        }
                        i++;
                    } while (i < labelCount);
                }
            }
        }
    }

    for (i = 0; i < 6; i++) {
        w = i * 83;
        cardX = w + 9;
        x2_panelDrawNineSlice(x2_menuCardPanelFrame, cardX, originY + 16, 79, 32);
        if ((unsigned int)(x2_menuCurrentSlot - 1) < 8 || (unsigned char)slot->state == 0) {
            if (i == slot->link[0].cursor) {
                x2_panelDrawNineSlice(x2_menuCardSelectedPanelFrame, w + 1, originY + 8, 95, 48);
            }
            if (i == x2_menuCurrentSlot - 1 ||
                ((x2_menuCurrentSlot == 0 || x2_menuCurrentSlot == 7) && i == slot->link[0].cursor &&
                 (x2_menuSceneFlags & 2) == 0) ||
                ((x2_menuSceneFlags & 2) != 0 && i == x2_menuPreviousCardCursor)) {
                x2_menuDrawCell(203 + i * 2, cardX, originY + 16, 1);
                if (x2_menuCurrentSlot != 0 && (x2_menuSceneFlags & 2) == 0) {
                    x2_menuDrawCell(224, cardX + 31, originY + 39, 1);
                }
            } else {
                x2_menuDrawCell(202 + i * 2, cardX, originY + 16, 1);
            }
        } else {
            x2_menuDrawCell(202 + i * 2, cardX, originY + 16, 1);
        }
    }

    if (x2_menuCurrentSlot == 0 || x2_menuCurrentSlot == 10) {
        centerX = x2_menuCardAvailabilityBits >> 4;
        if (centerX == 0) {
            centerX = 1;
        }
        for (i = 0; i < (int)centerX; i++) {
            if (mainCommandKindTable[i] != -1) {
                cellPitch = 0x1F0 / (int)centerX;
                cellX = cellPitch * i;
                cellW = cellPitch - 4;
                cellDrawX = cellX + 10;
                x2_panelDrawNineSlice(x2_menuCardPanelFrame, cellDrawX, originY + 58, cellW, 24);
                if ((unsigned char)slot->state == 1 && i == slot->link[1].cursor) {
                    x2_panelDrawNineSlice(x2_menuCardSelectedPanelFrame, cellX + 2, originY + 50, cellPitch + 12, 40);
                    if (mainCommandKindTable[i] == MENU_KIND_SAVE) {
                        menuSaveCardLabel(cellDrawX + (cellW >> 1), originY + 62, 1);
                    } else {
                        x2_menuDrawCell(mainCommandKindTable[i] * 2 + 215, cellDrawX + (cellW >> 1) - 48, originY + 54, 1);
                    }
                } else if (mainCommandKindTable[i] == MENU_KIND_SAVE) {
                    menuSaveCardLabel(cellDrawX + (cellW >> 1), originY + 62, 0);
                } else {
                    x2_menuDrawCell(mainCommandKindTable[i] * 2 + 214, cellDrawX + (cellW >> 1) - 48, originY + 54, 1);
                }
            }
        }
    }
    /* PORT: the help text is laid out from the left end of its bar, the button hints at its right end. */
    x2_frame_anchor_set(ZR_ANCHOR_LEFT);
    x2_msgRangeDrawRevealed(menuMessageRangeState, 24, (x2_menuTutorialPanelFlag != 0) ? 348 : 392);
    x2_frame_anchor_set(ZR_ANCHOR_RIGHT);
    if (x2_menuCurrentSlot == 9) {
        menuConfigHelpMarkDraw();
    }
    if ((x2_menuTutorialHintFlags & 2) != 0) {
        x2_menuDrawKindIcon(440, 368, 3);
        x2_menuDrawKindIcon(440, 388, 0);
        x2_menuDrawKindIcon(440, 408, 1);
        x2_textDrawSegment(458, 370, x2_menuMainTxdEntry(450), 0);
        x2_textDrawSegment(458, 390, x2_menuMainTxdEntry(451), 0);
        x2_textDrawSegment(458, 410, x2_menuMainTxdEntry(452), 0);
    } else if ((x2_menuTutorialHintFlags & 4) != 0) {
        x2_menuDrawKindIcon(440, 388, 3);
        x2_menuDrawKindIcon(440, 408, 1);
        x2_textDrawSegment(458, 390, x2_menuMainTxdEntry(450), 0);
        x2_textDrawSegment(458, 410, x2_menuMainTxdEntry(452), 0);
    }
    x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

/* Draws the item list of the slot's link, then the labels in the table itemMenuBlock. */
void x2_menuDrawSlotItems(ControlSlot *slot) {
    x2_menuDrawItemList(0xD, 0x5F, slot->link);
    x2_menuDrawItems(&itemMenuBlock);
}

/* Submits the four layout packets; menuCopilotModeFlag picks one of two coordinate sets. */
void x2_menuDrawEtherPage(ControlSlot *slot) {
    x2_menuDrawMemberItemList(0xD, 0xD4, learnedEtherCursor, learnedEtherList);
    if (x2_menuCopilotModeFlag != 0) {
        x2_menuDrawCell(0x161, 0x11, 0xB7, 1);
        x2_menuDrawCell(0x163, 0xAF, 0xB7, 1);
        x2_menuDrawCellSized(0x162, 0x21, 0xB7, 0x8E, 0x11, 1);
        x2_menuDrawCell(0x139, 0x48, 0xB6, 1);
    } else {
        x2_menuDrawCell(0x161, 0x11, 0xB7, 1);
        x2_menuDrawCell(0x163, 0x9E, 0xB7, 1);
        x2_menuDrawCellSized(0x162, 0x21, 0xB7, 0x7D, 0x11, 1);
        x2_menuDrawCell(0x139, 0x40, 0xB6, 1);
    }
    x2_menuDrawItems(&itemMenuBlock);
}

extern int x2_menuLicenseState;
extern signed char x2_menuTutorialToggleFlags;

void x2_menuDrawSkillPage(ControlSlot *slot) {
    int baseY = mainMenuBlock.position.current_pair.y;
    int show;

    if (x2_menuCursorLatch.word != -1 && (slot->flags & CONTROL_SLOT_FLAG_MARK) == 0) {
        x2_ptState.menuSlot = x2_menuCursorLatch.bytes[0];
    } else if (x2_menuCopilotModeFlag != 0) {
        x2_menuCursorLatch.word = x2_ptState.menuSlot;
    }

    show = 0;
    if (x2_menuTutorialActive != 0) {
        if ((slot->flags & 4) != 0) {
            if (((u8)x2_menuTutorialToggleFlags & 4) != 0) {
                show = 1;
            }
        } else if (((u8)x2_menuTutorialToggleFlags & 4) == 0) {
            show = 1;
        }
    } else {
        show = 1;
    }
    if (show) {
        x2_menuDrawClassInfo(17, baseY + 332);
    }

    show = 0;
    if (x2_menuTutorialActive != 0) {
        if ((slot->flags & 4) != 0) {
            if (((u8)x2_menuTutorialToggleFlags & 2) != 0) {
                show = 1;
            }
        } else if (((u8)x2_menuTutorialToggleFlags & 2) == 0) {
            show = 1;
        }
    } else {
        show = 1;
    }
    if (show) {
        x2_menuDrawSkillBoard(254, baseY + 95, skillBoardCursorTable, &skillBoardCursorTable[1], &skillBoardCursorTable[2],
                           x2_menuLicenseState - 4, x2_menuItemCategoryMask);
    }

    if (x2_menuCursorLatch.word != -1 && (slot->flags & CONTROL_SLOT_FLAG_MARK) == 0) {
        x2_ptState.menuSlot = mainMenuBlock.cursorByte;
    }
}

/* Draws the attack or command panel of the actor and the matching info panel. */
void x2_menuDrawCommandPage(ControlSlot *slot) {
    int noSavedCursor;

    if (slot->state == 5) {
        if (x2_menuCopilotModeFlag != 0) {
            noSavedCursor = -1;
            if (x2_menuSavedCursor != noSavedCursor) {
                x2_ptState.menuSlot = (u8)x2_menuSavedCursor;
            }
            x2_menuDrawSpecialAttack(13, 183, commandPageCursor, x2_ptGetMenuMember()->id, x2_menuPartnerMask);
            x2_menuDrawCopilotInfo(275, 95, commandPageCursor, x2_ptGetMenuMember()->id, x2_menuPartnerMask);
            if (x2_menuSavedCursor != noSavedCursor) {
                x2_ptState.menuSlot = mainMenuBlock.cursorByte;
            }
        } else {
            x2_menuDrawSpecialAttack(13, 183, commandPageCursor, x2_ptGetMenuMember()->id, x2_menuPartnerMask);
            x2_menuDrawPartnerInfo(275, 95, commandPageCursor, x2_ptGetMenuMember()->id, x2_menuPartnerMask);
            return;
        }
    } else {
        if (x2_menuCopilotModeFlag != 0) {
            noSavedCursor = -1;
            if (x2_menuSavedCursor != noSavedCursor) {
                x2_ptState.menuSlot = (u8)x2_menuSavedCursor;
            }
            x2_menuDrawAttackCommand(13, 183, commandPageCursor, x2_ptGetMenuMember()->id);
            x2_menuDrawCommandDetail(275, 95, commandPageCursor, x2_ptGetMenuMember()->id);
            if (x2_menuSavedCursor != noSavedCursor) {
                x2_ptState.menuSlot = mainMenuBlock.cursorByte;
            }
        } else {
            x2_menuDrawAttackCommand(13, 183, commandPageCursor, x2_ptGetMenuMember()->id);
            x2_menuDrawCommandInfo(275, 95, commandPageCursor, x2_ptGetMenuMember()->id);
            return;
        }
    }
}


void x2_menuDrawEquipPage(ControlSlot *slot) {
    int listEntry = 0;
    int highlight;
    PartyMember *ctx;
    ListCursor *cursor;
    void *text;
    int x;
    int y;
    int style;
    int lineY;

    if (x2_menuCopilotModeFlag != 0) {
        if (x2_menuSavedCursor != -1) {
            x2_ptState.menuSlot = (u8)x2_menuSavedCursor;
        }
        if (menuTabCursor[0].cursor == 0 && (u8)((u8)slot->state - 4) < 2) {
            ctx = x2_ptGetMenuMember();
            if (ctx->buffer->entry_count < x2_menuEquipRowCount) {
                ctx = x2_ptGetMenuMember();
                highlight = ctx->buffer->entry_count;
            } else {
                highlight = equipSlotCursor[0].cursor;
            }
            cursor = equipItemCursor;
            if (cursor->capacity == 0) {
                highlight = -1;
            } else if (((cursor->mode_flags | (equipSlotCursor)->mode_flags) & 1) == 0) {
                highlight = -1;
            } else {
                ctx = x2_ptGetMenuMember();
                if (x2_selectionFindIndex(ctx, x2_selectionAccessoryList[cursor->cursor]) == -1) {
                    listEntry = x2_selectionAccessoryList[cursor->cursor];
                } else {
                    highlight = -1;
                }
            }
            ctx = x2_ptGetMenuMember();
            x2_menuDrawCharStats(0xC5, 0x63, ctx, listEntry, highlight);
        } else if (menuTabCursor[0].cursor == 0 && (u8)slot->state == 6) {
            ctx = x2_ptGetMenuMember();
            x2_menuDrawCharStats(0xC5, 0x63, ctx, 0, equipSlotCursor[0].cursor);
        } else {
            ctx = x2_ptGetMenuMember();
            x2_menuDrawCharStats(0xC5, 0x63, ctx, 0, -1);
        }
        x2_menuDrawPlainItemList(0x124, 0x5F, equipItemCursor);
        ctx = x2_ptGetMenuMember();
        x2_menuDrawEquipPanel(0x7C, 0xF7, equipSlotCursor, ctx->buffer->entries, x2_menuEquipRowCount);
        x2_menuDrawItemHighlighted(&mainMenuBlock, x2_ptState.menuSlot + 3);
        x2_menuDrawItemHighlighted(&mainMenuBlock, x2_ptState.menuSlot + 6);
        if (x2_menuSavedCursor != -1) {
            x2_ptState.menuSlot = mainMenuBlock.cursorByte;
        }
    } else {
        if (menuTabCursor[0].cursor == 0 && (u8)((u8)slot->state - 4) < 2) {
            ctx = x2_ptGetMenuMember();
            if (ctx->buffer->entry_count < x2_menuEquipRowCount) {
                ctx = x2_ptGetMenuMember();
                highlight = ctx->buffer->entry_count;
            } else {
                highlight = equipSlotCursor[0].cursor;
            }
            cursor = equipItemCursor;
            if (cursor->capacity != 0 && ((cursor->mode_flags | (equipSlotCursor)->mode_flags) & 1) != 0 &&
                x2_selectionFindIndex(x2_ptGetMenuMember(), equipItemList[cursor->cursor]) == -1) {
                listEntry = x2_selectionRecordTable[equipItemList[cursor->cursor]].dispatch_value;
            } else {
                highlight = -1;
            }
            ctx = x2_ptGetMenuMember();
            x2_menuDrawCharStats(0xB4, 0x63, ctx, listEntry, highlight);
        } else if (menuTabCursor[0].cursor == 0 && (u8)slot->state == 6) {
            ctx = x2_ptGetMenuMember();
            x2_menuDrawCharStats(0xB4, 0x63, ctx, 0, equipSlotCursor[0].cursor);
        } else {
            ctx = x2_ptGetMenuMember();
            x2_menuDrawCharStats(0xB4, 0x63, ctx, 0, -1);
        }
        if (menuTabCursor[0].cursor != 0) {
            x2_fontObjSetOpacity(0x40);
        }
        ctx = x2_ptGetMenuMember();
        x2_menuDrawEquipPanel(0x6B, 0xF7, equipSlotCursor, ctx->buffer->entries, x2_menuEquipRowCount);
        x2_fontObjResetOpacity();
        x2_menuDrawItemCategory(0x113, 0x5F, equipItemCursor, equipItemList, x2_menuItemCategoryMask);
    }

    if (menuTabCursor[0].cursor == 0 && (u8)slot->state != 1) {
        x2_fontTrackSetTarget(equipPanelTrack, -0x10, (x2_menuEquipRowCount << 4) + x2_menuCopilotModeFlag * 12 + 0x104);
    } else {
        /* PORT: park the hidden panel past the left edge of ultrawide screens while keeping the active position beside
         * the equip boxes. */
        int extend = x2_frame_picture_extend() > 0 ? x2_frame_picture_extend() : 0;
        x2_fontTrackSetTarget(equipPanelTrack, -0x110 - extend,
                              (x2_menuEquipRowCount << 4) + x2_menuCopilotModeFlag * 12 + 0x104);
    }
    x = equipPanelTrack[0].current_pair.x;
    y = equipPanelTrack[0].current_pair.y;
    x2_panelDrawNineSlice(x2_menuPanelFrame, x, y, 0x77, 0x30);
    x2_menuDrawKindIcon(x + 0x18, y + 4, 3);
    x2_menuDrawKindIcon(x + 0x18, y + 0x18, 2);
    if ((u8)slot->state == 6) {
        x2_textDrawSegment(x + 0x2A, y + 5, x2_menuMainTxdEntry(0x108), 0);
        x2_textDrawSegment(x + 0x2A, y + 0x19, x2_menuMainTxdEntry(0x109), 0);
        return;
    }
    x2_textDrawSegment(x + 0x2A, y + 5, x2_menuMainTxdEntry(0x106), 0);
    lineY = y + 0x19;
    text = x2_menuMainTxdEntry(0x107);
    ctx = x2_ptGetMenuMember();
    if (ctx->buffer->entry_count == 0 || (u8)slot->state == 5) {
        style = 2;
    } else {
        style = 0;
    }
    x2_textDrawSegment(x + 0x2A, lineY, text, style);
}

void x2_menuPartyFormationDrawNone(ControlSlot *slot) {}

/* Draws the detail panel of the record's value through menuDrawItemListDetail. */
void x2_menuDrawKeyItemDetail(ControlSlot *slot) {
    x2_menuDrawItemListDetail(0x1F, 0x5F, slot->link);
}

/* Draws the controller page for a slot whose state is 7, otherwise the general config page. */
void x2_menuDrawConfigPage(ControlSlot *slot) {
    if ((unsigned char)slot->state != 7 && menuConfigTab != 0) {
        /* PORT: a tab of the program's settings (menuConfigTab). */
        menuConfigDrawTab(121, 100);
    } else if ((unsigned char)slot->state != 7) {
        x2_menuDrawConfig(121, 100, slot->link, x2_menuConfigRowKindTable);
    } else {
        do {
            x2_menuDrawControllerConfig();
        } while (0);
    }
}

/* Draws the U.M.N. destination list (title "  Map") with one row per destination. Row i's track lane (i & 1) takes the
 * highlight target, 128 on the selected item and 0 otherwise, and the packet scale is that lane's current value. */
void x2_menuMapListDraw(ListCursor *list);

void x2_menuMapDraw(ControlSlot *slot) {
    do {
        x2_menuMapListDraw(slot->link);
    } while (0);
}

extern u8 x2_extraTitleText[];

/* Draws the scene's font track, panels and text, then the item list when the state is 5. */
void x2_menuDrawPartyPage(ControlSlot *slot) {
    int rosterCount;
    int i;
    int x;
    int y;
    int step;
    PartyMember *member;

    x2_menuDrawItems(&mainMenuBlock);
    if (mainMenuBlock.layout == 0 || mainMenuBlock.layout == 5) {
        x2_fontTrackSetTarget(&extraPanelTrack, 0x118, 0);
    } else {
        x2_fontTrackSetTarget(&extraPanelTrack, 0x200, 0xFF);
    }
    x2_fontTrackEase(&extraPanelTrack);
    /* PORT: the panel of the extra page and the play time runs into the right edge of the picture and waits beyond it
     * while hidden: at the right edge of a wider picture. */
    x2_frame_anchor_set(ZR_ANCHOR_RIGHT);
    x2_panelDrawNineSlice(x2_menuPanelFrame, extraPanelTrack.current_pair.x, 0x149, 0xF0, 0x2B);
    x2_menuDrawTitledFrame(extraPanelTrack.current_pair.x + 6, 0x14E, 0x6B, 0x21, x2_extraTitleText);
    x2_menuDrawPlayTime(extraPanelTrack.current_pair.x + 0x75, 0x14E);
    if (x2_menuExtraPageIndex != 0) {
        x2_textDrawGlyphString(extraPanelTrack.current_pair.x + 0x16, 0x15D, x2_menuMainTxdEntry(x2_menuExtraPageIndex + 0xB),
                            (((u64)0x3F800000 << 0x10) | 0x8054) << 0x10 | 0x200B);
    }
    /* PORT: the standby room's box and its members sit over the extra page's panel: at the same edge of a wider
     * picture. */
    if ((unsigned int)(mainMenuBlock.layout - 5) < 2U) {
        /* the word at 0x14 is scaled_pair.y of the track; the menu reads it as the border step */
        step = extraPanelTrack.scaled_pair.y;
        x2_menuDrawBorder((-(step * 0x29) >> 0xC) + 0x143, ((step * 4) >> 0xC) + 0x114, ((step * 0x29) >> 0xC) + 0xAE,
                       ((step * 0x31) >> 0xC) + 0x27, (((u64)0x3F800000 << 0x10) | 0x8038) << 0x10 | 0x1A1A);
        x2_menuDrawCell(0x13F, 0x190, ((step * 4) >> 0xC) + 0x104, 1);
        x2_menuDrawCell(0x140, 0x1C4, ((step * 4) >> 0xC) + 0x104, 1);
    }
    if (mainMenuBlock.layout == 5) {
        rosterCount = 0;
        for (i = 0; i < 4; i++) {
            if (x2_ptState.roster[6 + i] != 0) {
                rosterCount += 1;
            }
        }
        step = -(rosterCount * 12);
        y = step + 0x19A;
        for (i = 0; i < 4; i++) {
            member = x2_ptState.roster[6 + i];
            if (member != 0) {
                x2_menuDrawLitIcon(y, 0x11B, member->status->memberIndex);
                y += 0x18;
            }
        }
    }
    x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
}

/* Runs the slot's callback (its first word) when the slot's category is nonzero, flushes the font, then fades the
   screen by the slot's flag and value when the category is 2. */
/* The page category of a slot (0 none, 1 drawn, 2 drawn through the work page), from its state. */
static unsigned int menuSlotCategory(u8 flags, u8 flag, unsigned short value) {
    if ((flags & CONTROL_SLOT_FLAG_ACTIVE) == 0) {
        return 0;
    }
    switch (flag) {
    case 1:
    case 2: return value < 129 ? 2 : 0;
    case 3:
    case 4: return value < 129 ? 2 : 1;
    default: return 1;
    }
}

/* Runs a page's code as the logic frame's pass: the code decides by the slots, so they hold the logic frame's own
 * values while it runs, and the picture's values again after it (main/step_loop.h). */
static void menuSlotRunLogical(int index) {
    int i;

    if (x2_StepDrawRun || !x2_StepShownIn()) {
        menuSlots[index].callback(&menuSlots[index]);
        return;
    }
    for (i = 0; i < 11; i++) {
        x2_StepShownLogical(&menuSlots[i].value);
        x2_StepShownLogical(&menuSlots[i].flag);
        x2_StepShownLogical(&menuSlots[i].flags);
    }
    menuSlots[index].callback(&menuSlots[index]);
    for (i = 0; i < 11; i++) {
        x2_StepShownAgain(&menuSlots[i].value);
        x2_StepShownAgain(&menuSlots[i].flag);
        x2_StepShownAgain(&menuSlots[i].flags);
    }
}

void x2_menuSlotDraw(int index) {
    unsigned int category;
    unsigned int logical;
    int value;
    int fade;
    u8 flagsL, flagL;
    unsigned short valueL;

    if (menuSlots[index].callback == 0) {
        return;
    }
    category = menuSlotCategory(menuSlots[index].flags, menuSlots[index].flag, menuSlots[index].value);
    /* PORT: the page's code draws and advances its own state as it draws. The picture's draws go by
     * the slot as the picture shows it, the page's state by the slot as the logic frame left it
     * (main/step_loop.h): a page that the logic frame runs and the picture does not show yet (or no
     * more) runs without drawing, and a page that the picture still shows and the logic frame no
     * longer runs draws without changing anything. */
    x2_StepShownLogicalRead(&menuSlots[index].flags, X2_STEP_SHOWN_BYTE_HELD, &flagsL);
    x2_StepShownLogicalRead(&menuSlots[index].flag, X2_STEP_SHOWN_BYTE_HELD, &flagL);
    x2_StepShownLogicalRead(&menuSlots[index].value, X2_STEP_SHOWN_USHORT, &valueL);
    logical = x2_StepDrawRun ? category : menuSlotCategory(flagsL, flagL, valueL);
    if (category == 0) {
        if (logical != 0) {
            x2_frame_mute(1);
            menuSlotRunLogical(index);
            x2_xglFontFlush();
            x2_frame_mute(0);
        }
        return;
    }
    if (category == 2) {
        x2_grSetFrameBase();
        x2_grResetRenderState();
    }
    x2_fontObjResetAndBuild();
    if (logical != 0) {
        menuSlotRunLogical(index);
    } else {
        {
            const int run = x2_StepDrawRun;

            x2_StepDrawRun = 1;
            menuSlots[index].callback(&menuSlots[index]);
            x2_StepDrawRun = run;
        }
    }
    x2_xglFontFlush();
    if (category != 2) {
        return;
    }
    fade = 0;
    x2_grSetRenderFrame();
    switch (menuSlots[index].flag) {
    case 1: fade = menuSlots[index].value; break;
    case 2: fade = 0 - menuSlots[index].value; break;
    case 3:
        fade = menuSlots[index].value;
        fade = 128 - (fade * fade) / 128;
        break;
    case 4:
        fade = menuSlots[index].value;
        fade = (fade * fade) / 128 - 128;
        break;
    }
    x2_grDrawScreenFade(fade);
}

extern u8 x2_menuLayoutMode;
extern int x2_menuTutorialIndex;
extern FontTrack menuBandTrack[];

/* Runs the eleven slot callbacks and the overlays, then the tutorial block when menuTutorialActive is set. */
void x2_menuSceneDraw(void) {
    int i;

    for (i = 0; i < 11; i++) {
        x2_menuSlotDraw(i);
    }
    x2_menuSceneDrawOverlays();
    if (x2_menuTutorialActive != 0) {
        ControlSlot *slot = &menuSlots[0];
        u8 *slot0Flags = &slot->flags;
        u8 *slot3Flags = &slot[3].flags;

        *slot0Flags |= 4;
        x2_menuSlotDraw(0);
        *slot0Flags &= 0xfb;
        *slot3Flags |= 4;
        x2_menuSlotDraw(3);
        *slot3Flags &= 0xfb;
        x2_fontObjResetAndBuild();
        {
            switch (x2_menuLayoutMode) {
            case 1:
            case 2: x2_choiceDraw(); break;
            case 3:
            case 4: x2_countdownDraw(); break;
            }
        }
        if (x2_menuTutorialStage != 0) {
            x2_fontTrackEase(menuBandTrack);
            x2_menuDrawAnimatedBand(menuBandTrack[0].current_pair.x,
                                 menuBandTrack[0].current_pair.y + mainMenuBlock.position.current_pair.y);
            if (x2_menuTutorialStage >= 2) {
                x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_MENU_TEXT_INIT_MARKUP), 0);
                x2_textDrawSegment(48, 382, x2_menuTutorialTxdEntry(x2_menuTutorialIndex + 1), 0);
                x2_textDrawSegment(48, 402, x2_menuTutorialTxdEntry(x2_menuTutorialIndex + 2), 0);
            }
        }
        x2_xglFontFlush();
    }
}

extern SelectionRecord x2_selectionRecordTable[];

void x2_menuPlaceKey(PartyMember *context, int key, int count) {
    SelectionRecord *record;
    int index;

    index = x2_selectionFindIndex(context, key);
    if (index != -1) {
        context->buffer->entries[index] = context->buffer->entries[count];
        record = &x2_selectionRecordTable[context->buffer->entries[count]];
        x2_calcSkillEquipOrg(context->id, index, record->dispatch_value);
    }
    context->buffer->entries[count] = key;
    record = &x2_selectionRecordTable[key];
    x2_calcSkillEquipOrg(context->id, count, record->dispatch_value);
}

void x2_menuTakePlainEntry(PartyMember *context, int plainIndex, int row) {
    context->buffer->entries[row] = x2_selectionAccessoryList[plainIndex];
    x2_calcAccEquipOrg(context->id, row, x2_selectionAccessoryList[plainIndex]);
    x2_selectionListDropAt(plainIndex);
    x2_cursorBufferSetCapacity(equipItemCursor, x2_selectionPlainCount);
}

/* Advances the back or front slot cursor of ptState until the chosen slot is filled, and starts voice 0x01000001 when
 * the cursor moved. */
void x2_menuAdvanceSlotCursor(void) {
    unsigned char previous;

    if (x2_menuCopilotModeFlag != 0) {
        previous = x2_ptState.backIndex;
        do {
            x2_ptState.backIndex++;
            x2_ptState.backIndex %= 2;
        } while (x2_ptState.slots[7 + x2_ptState.backIndex] == 0);
        if (previous != x2_ptState.backIndex) {
            x2_seVoiceStartDefault(0x01000001);
        }
    } else {
        previous = x2_ptState.frontIndex;
        do {
            x2_ptState.frontIndex++;
            x2_ptState.frontIndex %= 3;
        } while (x2_ptState.slots[x2_ptState.frontIndex] == 0);
        if (previous != x2_ptState.frontIndex) {
            x2_seVoiceStartDefault(0x01000001);
        }
    }
}

extern u8 x2_menuNewlineText[];

/* Loads the two message buffers, starts the voice cue 0x01000003 and sets countdownActive (countdownActive). */
void x2_menuCountdownStart(void) {
    void *firstBuffer;
    void *secondBuffer;

    firstBuffer = x2_menuMainTxdEntry(0x49);
    x2_countdownInit(firstBuffer, 0x12C);
    x2_msgBufferAppend(x2_menuNewlineText);
    secondBuffer = x2_menuMainTxdEntry(0x4A);
    x2_msgBufferAppend(secondBuffer);
    x2_seVoiceStartDefault(0x01000003);
    x2_countdownActive = 1;
}

extern u8 x2_fiveDigitNumberFormat[];

/* Formats value as "%5d" into a shared buffer and returns that buffer. */
char *x2_menuFormatNumber5(int value) {
    sprintf(menuNumberBuffer, x2_fiveDigitNumberFormat, value);
    return menuNumberBuffer;
}

void x2_menuLinkSetCurrent(ListCursor *link);
void x2_menuPromptSet(u32 mode);

/* Selects one of the five menu layouts by mode and appends the matching message strings. */
void x2_menuPromptSet(u32 mode) {
    switch (mode) {
    case 0:
        x2_choiceInit((void *)0, 0);
        x2_countdownInit((void *)0, 0);
        break;
    case 1: {
        ListCursor *links = skillBoardCursorTable;

        x2_choiceInit(x2_menuMainTxdEntry(links[0].cursor + 0x36), -1);
        x2_msgBufferAppend(" ");
        x2_msgBufferAppend(x2_menuMainTxdEntry(links[1].cursor + 0x3A));
        x2_msgBufferAppend(x2_menuNewlineText);
        x2_msgBufferAppend(x2_menuMainTxdEntry(0x42));
        x2_msgBufferAppend(x2_menuFormatNumber5(x2_selectionSlotOpenCostTable[links[1].cursor]));
        x2_msgBufferAppend(x2_menuNewlineText);
        x2_msgBufferAppend(x2_menuMainTxdEntry(0x44));
        break;
    }
    case 2: {
        ListCursor *links = skillBoardCursorTable;

        x2_choiceInit(x2_selectionSubTextGet(links[0].cursor, links[1].cursor, links[2].cursor, 0), -1);
        x2_msgBufferAppend(x2_menuNewlineText);
        x2_msgBufferAppend(x2_menuMainTxdEntry(0x43));
        x2_msgBufferAppend(x2_menuFormatNumber5(x2_selectionSubCostGet(links[0].cursor, links[1].cursor, links[2].cursor)));
        x2_msgBufferAppend(x2_menuNewlineText);
        x2_msgBufferAppend(x2_menuMainTxdEntry(0x44));
        break;
    }
    case 3: {
        ListCursor *links = skillBoardCursorTable;

        x2_countdownInit(x2_menuMainTxdEntry(links[0].cursor + 0x36), -2);
        x2_msgBufferAppend(" ");
        x2_msgBufferAppend(x2_menuMainTxdEntry(links[1].cursor + 0x3A));
        x2_msgBufferAppend(" ");
        x2_msgBufferAppend(x2_menuMainTxdEntry(0x47));
        x2_msgBufferAppend(x2_menuNewlineText);
        x2_msgBufferAppend(x2_menuMainTxdEntry(0x4B));
        x2_msgBufferAppend(x2_menuFormatNumber5(x2_selectionSlotRewardTable[links[0].cursor * 8 + links[1].cursor]));
        x2_msgBufferAppend(" ");
        x2_msgBufferAppend(x2_menuMainTxdEntry(0x4C));
        break;
    }
    case 4: {
        ListCursor *links = skillBoardCursorTable;

        x2_countdownInit(x2_menuMainTxdEntry(links[0].cursor + 0x36), -2);
        x2_msgBufferAppend(" ");
        x2_msgBufferAppend(x2_menuMainTxdEntry(links[1].cursor + 0x3A));
        x2_msgBufferAppend(" ");
        x2_msgBufferAppend(x2_menuMainTxdEntry(0x47));
        x2_msgBufferAppend(x2_menuNewlineText);
        x2_msgBufferAppend(x2_menuMainTxdEntry(links[0].cursor + 0x37));
        x2_msgBufferAppend(" ");
        x2_msgBufferAppend(x2_menuMainTxdEntry(0x48));
        break;
    }
    }
    x2_menuLayoutMode = (signed char)mode;
}

extern u8 x2_menuTutorialRestartCount;
/* Scene-change handler (menuState is the menu state id): clears the current slot, refreshes the cursors, then switches
 * on menuState to set the menu mode and the cursor buffers. */
void x2_menuSceneSetState(int menuState);
extern unsigned char menuTutorialSavedCells[];

/* Resets the cursor state and link table, saves the kind bytes of links 0 to 2 when menuCurrentSlot is 3, and copies
 * the cursor buffer's header, cells, flags and limits into the saved globals (clearing them in the buffer). */
void x2_menuTutorialSaveState(void) {
    u8 *savedHeader;
    u8 *savedCells;
    int index;

    x2_cursorBufferSetOffset(mainCommandCursors, 2);
    x2_menuPendingSelection = 0;
    if (x2_menuCurrentSlot == 3) {
        /* The low byte of each cursor of the three skill board cursors. */
        menuTutorialSavedCursors[0] = (u8)skillBoardCursorTable[0].cursor;
        menuTutorialSavedCursors[1] = (u8)skillBoardCursorTable[1].cursor;
        menuTutorialSavedCursors[2] = (u8)skillBoardCursorTable[2].cursor;
        menuTutorialSavedLicenseState = menuSlots[3].state;
    } else {
        menuTutorialSavedLicenseState = 0;
    }
    index = 0;
    x2_menuSceneSetState(3);
    savedHeader = menuTutorialSavedHeader;
    x2_menuPlaceCursor(0, 0, 0, 0);
    menuSlots[3].state = 4;
    x2_menuLinkSetCurrent(skillBoardCursorTable);
    x2_cursorBufferSetOffset(menuTabCursor, 1);
    x2_menuTutorialIndex = 0;
    x2_menuTutorialToggleFlags = 0;
    x2_menuPromptSet(0);
    x2_menuTutorialRestartCount = 0;
    x2_menuTutorialStage = 0;
    x2_menuTutorialActive = 1;
    x2_menuTutorialLine = 0;
    x2_menuTutorialHintFlags = 0;
    do {
        *savedHeader = x2_ptGetMenuMember()->buffer->header[index];
        x2_ptGetMenuMember()->buffer->header[index] = 0;
        savedHeader += 1;
        index += 1;
    } while (index < 4);
    savedCells = menuTutorialSavedCells;
    index = 0;
    do {
        savedCells[0] = x2_ptGetMenuMember()->buffer->cells[0][index];
        savedCells[8] = x2_ptGetMenuMember()->buffer->cells[1][index];
        savedCells[16] = x2_ptGetMenuMember()->buffer->cells[2][index];
        savedCells[24] = x2_ptGetMenuMember()->buffer->cells[3][index];
        savedCells += 1;
        x2_ptGetMenuMember()->buffer->cells[0][index] = 0;
        x2_ptGetMenuMember()->buffer->cells[1][index] = 0;
        x2_ptGetMenuMember()->buffer->cells[2][index] = 0;
        x2_ptGetMenuMember()->buffer->cells[3][index] = 0;
        index += 1;
    } while (index < 8);
    menuTutorialSavedFlags0 = x2_ptGetMenuMember()->buffer->openGroup;
    x2_ptGetMenuMember()->buffer->openGroup = 0;
    menuTutorialSavedFlags1 = x2_ptGetMenuMember()->buffer->takenCount;
    x2_ptGetMenuMember()->buffer->takenCount = 0;
    menuTutorialSavedSkillPoints = x2_ptGetMenuMember()->limits->skillPoints;
    x2_ptGetMenuMember()->limits->skillPoints = 1000;
    menuTutorialSavedClassPoints = x2_ptGetMenuMember()->limits->classPoints;
    x2_ptGetMenuMember()->limits->classPoints = 1000;
    x2_menuTutorialPanelFlag = 1;
    x2_cursorBufferSetOffset(skillBoardCursorTable, 0);
    x2_cursorBufferSetOffset(&skillBoardCursorTable[1], 0);
    x2_cursorBufferSetOffset(&skillBoardCursorTable[2], 0);
}

void x2_menuTutorialRestoreState(void) {
    int i;
    x2_seVoiceStartDefault(MENU_SE_CANCEL);
    x2_menuTutorialActive = 0;
    x2_menuTutorialStage = 0;
    x2_menuTutorialPanelFlag = 0;
    x2_menuTutorialHintFlags = 0;
    x2_menuPlaceCursor(0, 0, 0, 0);
    for (i = 0; i < 4; i++) {
        x2_ptGetMenuMember()->buffer->header[i] = menuTutorialSavedHeader[i];
    }
    for (i = 0; i < 8; i++) {
        x2_ptGetMenuMember()->buffer->cells[0][i] = menuTutorialSavedCells[i];
        x2_ptGetMenuMember()->buffer->cells[1][i] = menuTutorialSavedCells[i + 8];
        x2_ptGetMenuMember()->buffer->cells[2][i] = menuTutorialSavedCells[i + 16];
        x2_ptGetMenuMember()->buffer->cells[3][i] = menuTutorialSavedCells[i + 24];
    }
    x2_ptGetMenuMember()->buffer->openGroup = menuTutorialSavedFlags0;
    x2_ptGetMenuMember()->buffer->takenCount = menuTutorialSavedFlags1;
    x2_ptGetMenuMember()->limits->skillPoints = menuTutorialSavedSkillPoints;
    x2_ptGetMenuMember()->limits->classPoints = menuTutorialSavedClassPoints;
    if (menuTutorialSavedLicenseState != 0) {
        ListCursor *records = skillBoardCursorTable;

        records[0].cursor = menuTutorialSavedCursors[0];
        records[1].cursor = menuTutorialSavedCursors[1];
        if (menuTutorialSavedCursors[0] == 3) {
            records[1].capacity = 4;
        } else {
            records[1].capacity = 8;
        }
        {
            ListCursor *tail = skillBoardCursorTable;

            tail[2].cursor = menuTutorialSavedCursors[2];
        }
        menuSlots[3].state = 7;
        if ((unsigned char)(menuTutorialSavedLicenseState - 4) < 3) {
            x2_menuLicenseState = menuTutorialSavedLicenseState;
        }
        x2_cursorBufferSetOffset(menuTabCursor, 1);
        x2_menuLinkSetCurrent(menuSlots[3].link + (menuSlots[3].state - 4));
    }
}

void x2_menuTutorialRewind(void) {
    int found;
    u8 *entry;

    found = 0;
    while (x2_menuTutorialIndex > 0) {
        entry = x2_menuTutorialTxdEntry(x2_menuTutorialIndex);
        if (*entry == '*') {
            if (found != 0) {
                break;
            }
            found = 1;
            if ((x2_menuTutorialHintFlags & 1) == 0) {
                break;
            }
        }
        x2_menuTutorialIndex -= 1;
    }
    if (x2_menuTutorialIndex == 0) {
        x2_menuTutorialRestoreState();
    }
}

void x2_menuTutorialPageReset(void) {
    int i;

    i = 0;
    x2_menuTutorialToggleFlags = 0;
    x2_menuPromptSet(0);
    x2_menuTutorialStage = 0;
    x2_menuTutorialHintFlags = 0;
    do {
        x2_ptGetMenuMember()->buffer->header[i] = 0;
        i += 1;
    } while (i < 4);
    i = 0;
    do {
        x2_ptGetMenuMember()->buffer->cells[0][i] = 0;
        x2_ptGetMenuMember()->buffer->cells[1][i] = 0;
        x2_ptGetMenuMember()->buffer->cells[2][i] = 0;
        x2_ptGetMenuMember()->buffer->cells[3][i] = 0;
        i += 1;
    } while (i < 8);
    x2_ptGetMenuMember()->buffer->openGroup = 0;
    x2_ptGetMenuMember()->buffer->takenCount = 0;
    x2_ptGetMenuMember()->limits->skillPoints = 1000;
    x2_ptGetMenuMember()->limits->classPoints = 1000;
    x2_cursorBufferSetOffset(skillBoardCursorTable, 0);
    x2_cursorBufferSetOffset(&skillBoardCursorTable[1], 0);
    x2_cursorBufferSetOffset(&skillBoardCursorTable[2], 0);
    menuSlots[3].state = 4;
    x2_menuLinkSetCurrent(skillBoardCursorTable);
}


/* One step of the menu tutorial script at menuTutorialIndex: a "%" code runs a command (%e ends the tutorial, %r
 * restarts it, %k/%p/%P/%w/%s wait for a press or a revealed line, %c, %f, %l, %a, %g, %m, %t, %j act on the cursor,
 * font track, toggles, timers and jumps), "*" and 0 skip, other bytes are shown text. */
void x2_menuTutorialStep(void) {
    u8 *text;
    int arg;
    int count;
    int trackX;
    int trackY;
    int index;
    ListCursor *links;
    PartyMember *ctx;

    index = x2_menuTutorialIndex;
    if (index < 0) {
        index = 0;
    }
    x2_menuTutorialIndex = index;
    text = x2_menuTutorialTxdEntry(index);
    switch (text[0]) {
    case '%':
        switch (text[1]) {
        case 'e': x2_menuTutorialRestoreState(); break;
        case 'r':
            x2_menuTutorialIndex = 0;
            x2_menuTutorialLine = 0;
            x2_menuTutorialPageReset();
            x2_menuTutorialRestartCount += 1;
            break;
        case 'k':
            if (x2_padCirclePressedAlone()) {
                x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                index = x2_menuTutorialIndex + 1;
                x2_menuTutorialIndex = index;
                x2_menuTutorialHintFlags &= 0xFC;
            } else if (x2_padCrossPressedAlone()) {
                x2_menuTutorialRewind();
                if (x2_menuTutorialActive != 0) {
                    x2_seVoiceStartDefault(MENU_SE_CANCEL);
                }
                x2_menuTutorialHintFlags &= 0xFD;
            } else {
                x2_menuTutorialHintFlags |= 2;
            }
            break;
        case 'w':
            if (x2_msgRangeIsRevealed(menuMessageRangeState)) {
                index = x2_menuTutorialIndex + 1;
                x2_menuTutorialIndex = index;
            }
            break;
        case 'p':
            if (x2_msgRangeIsRevealed(menuMessageRangeState)) {
                if (x2_padCirclePressedAlone()) {
                    x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                    index = x2_menuTutorialIndex + 1;
                    x2_menuTutorialIndex = index;
                    x2_menuTutorialHintFlags &= 0xFC;
                } else if (x2_padCrossPressedAlone()) {
                    x2_menuTutorialRewind();
                    if (x2_menuTutorialActive != 0) {
                        x2_seVoiceStartDefault(MENU_SE_CANCEL);
                    }
                    x2_menuTutorialHintFlags &= 0xFD;
                } else {
                    x2_menuTutorialHintFlags |= 2;
                }
            } else if (x2_menuFastTextOn() && x2_padCirclePressedAlone()) {
                x2_msgRangeRevealAll(menuMessageRangeState);
            }
            break;
        case 'P':
            if (x2_msgRangeIsRevealed(menuMessageRangeState)) {
                if (x2_padCirclePressedAlone()) {
                    x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                    index = x2_menuTutorialIndex + 1;
                    x2_menuTutorialIndex = index;
                    x2_menuTutorialHintFlags &= 0xFA;
                } else {
                    x2_menuTutorialHintFlags |= 4;
                }
            } else if (x2_menuFastTextOn() && x2_padCirclePressedAlone()) {
                x2_msgRangeRevealAll(menuMessageRangeState);
            }
            break;
        case 't':
            count = text[2] * 10 + text[3] - 0x210;
            menuTutorialTimer += 1;
            if (menuTutorialTimer >= count) {
                menuTutorialTimer = 0;
                index = x2_menuTutorialIndex + 1;
                x2_menuTutorialIndex = index;
            }
            break;
        case 'c':
            arg = text[2];
            switch (arg) {
            case '+':
                if (x2_menuCurrentLink != 0) {
                    x2_cursorBufferMoveBy(x2_menuCurrentLink, 1);
                }
                break;
            case '-':
                if (x2_menuCurrentLink != 0) {
                    x2_cursorBufferMoveBy(x2_menuCurrentLink, -1);
                }
                break;
            default:
                if (x2_menuCurrentLink != 0) {
                    x2_cursorBufferSetOffset(x2_menuCurrentLink, arg - '0');
                }
                break;
            }
            index = x2_menuTutorialIndex + 1;
            x2_menuTutorialIndex = index;
            break;
        case 'f':
            arg = text[2];
            switch (arg) {
            case '0':
                x2_seVoiceStartDefault(MENU_SE_CURSOR);
                x2_menuLinkSetCurrent(skillBoardCursorTable);
                menuSlots[3].state = 4;
                break;
            case '1':
                if (skillBoardCursorTable[0].cursor == 3) {
                    x2_cursorBufferSetCapacity(&skillBoardCursorTable[1], 4);
                } else {
                    x2_cursorBufferSetCapacity(&skillBoardCursorTable[1], 8);
                }
                x2_menuLinkSetCurrent(&skillBoardCursorTable[1]);
                menuSlots[3].state = 5;
                x2_seVoiceStartDefault(MENU_SE_CURSOR);
                break;
            case '2':
                x2_seVoiceStartDefault(MENU_SE_CURSOR);
                x2_menuLinkSetCurrent(&skillBoardCursorTable[2]);
                menuSlots[3].state = 6;
                break;
            }
            index = x2_menuTutorialIndex + 1;
            x2_menuTutorialIndex = index;
            break;
        case 'l':
            arg = text[2];
            switch (arg) {
            case '0': x2_menuTutorialToggleFlags ^= 1; break;
            case '1': x2_menuTutorialToggleFlags ^= 2; break;
            case '2': x2_menuTutorialToggleFlags ^= 4; break;
            }
            index = x2_menuTutorialIndex + 1;
            x2_menuTutorialIndex = index;
            break;
        case 'a':
            trackX = 0;
            trackY = 0;
            switch (text[2] - '0') {
            case 0:
                trackX = 99999;
                trackY = 99999;
                break;
            case 1:
                trackX = 11;
                trackY = 341;
                break;
            case 2:
                trackX = 11;
                trackY = 360;
                break;
            case 3:
                trackX = 135;
                trackY = 341;
                break;
            case 4:
                trackX = 135;
                trackY = 360;
                break;
            case 5:
                trackX = 160;
                trackY = 296;
                break;
            case 6:
                trackX = 280;
                trackY = 296;
                break;
            }
            if (trackX == 99999 && trackY == 99999) {
                x2_menuTutorialStage = 0;
            } else if (x2_menuTutorialStage != 0) {
                x2_fontTrackSetTarget(menuBandTrack, trackX, trackY);
            } else {
                x2_fontTrackSetBoth(menuBandTrack, trackX, trackY);
                x2_menuTutorialStage = 1;
            }
            index = x2_menuTutorialIndex + 1;
            x2_menuTutorialIndex = index;
            break;
        case 'j':
            count = text[2] * 10 + text[3] - 0x210;
            if (count < 1) {
                count = 1;
            }
            index = x2_menuTutorialIndex + count;
            x2_menuTutorialIndex = index;
            break;
        case 'b':
            if (x2_menuTutorialRestartCount >= 2) {
                index = x2_menuTutorialIndex + 1;
                x2_menuTutorialIndex = index;
            }
            index = x2_menuTutorialIndex + 1;
            x2_menuTutorialIndex = index;
            break;
        case 's':
            if (x2_msgRangeIsRevealed(menuMessageRangeState)) {
                if (x2_menuTutorialStage < 2) {
                    x2_fontTrackSetBoth(menuBandTrack, 0x1C, 0x1B0);
                    x2_menuTutorialStage = 2;
                }
                if (x2_PadData[0].directionRepeated & (PAD_UP | PAD_DOWN)) {
                    x2_seVoiceStartDefault(MENU_SE_CURSOR);
                    x2_menuTutorialStage = ((x2_menuTutorialStage - 2) ^ 1) + 2;
                    x2_fontTrackSetTarget(menuBandTrack, 0x1C, x2_menuTutorialStage * 20 + 0x188);
                }
                if (x2_padCirclePressedAlone()) {
                    x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                    if (x2_menuTutorialStage == 2) {
                        index = x2_menuTutorialIndex + 3;
                        x2_menuTutorialIndex = index;
                    } else {
                        index = x2_menuTutorialIndex + 4;
                        x2_menuTutorialIndex = index;
                    }
                    x2_menuTutorialStage = 0;
                }
            } else if (x2_menuFastTextOn() && x2_padCirclePressedAlone()) {
                x2_msgRangeRevealAll(menuMessageRangeState);
            }
            break;
        case 'g':
            if (text[2] == '0') {
                switch (menuSlots[3].state) {
                case 5:
                    ctx = x2_ptGetMenuMember();
                    x2_selectionSlotOpen(ctx, skillBoardCursorTable[0].cursor, skillBoardCursorTable[1].cursor);
                    break;
                case 6:
                    ctx = x2_ptGetMenuMember();
                    links = skillBoardCursorTable;
                    if (x2_selectionTakeSub(ctx, links[0].cursor, links[1].cursor, links[2].cursor)) {
                        ctx = x2_ptGetMenuMember();
                        ctx->limits->classPoints += x2_selectionSlotRewardTable[links[0].cursor * 8 + links[1].cursor];
                    }
                    break;
                }
                index = x2_menuTutorialIndex + 1;
                x2_menuTutorialIndex = index;
            } else {
                menuTutorialTimer += 1;
                if (menuTutorialTimer == 1) {
                    switch (menuSlots[3].state) {
                    case 5: x2_menuPromptSet(1); break;
                    case 6: x2_menuPromptSet(2); break;
                    }
                    x2_fontTrackSetBoth(menuBandTrack, 280, 296);
                    x2_menuTutorialStage = 1;
                } else if (menuTutorialTimer == 21) {
                    x2_fontTrackSetTarget(menuBandTrack, 160, 296);
                } else if (menuTutorialTimer == 41) {
                    x2_menuPromptSet(0);
                    x2_menuTutorialStage = 0;
                    switch (menuSlots[3].state) {
                    case 5:
                        ctx = x2_ptGetMenuMember();
                        x2_selectionSlotOpen(ctx, skillBoardCursorTable[0].cursor, skillBoardCursorTable[1].cursor);
                        break;
                    case 6:
                        ctx = x2_ptGetMenuMember();
                        links = skillBoardCursorTable;
                        if (x2_selectionTakeSub(ctx, links[0].cursor, links[1].cursor, links[2].cursor)) {
                            x2_menuPromptSet(3);
                            ctx = x2_ptGetMenuMember();
                            ctx->limits->classPoints += x2_selectionSlotRewardTable[links[0].cursor * 8 + links[1].cursor];
                        }
                        break;
                    }
                    if (x2_menuLayoutMode == 0) {
                        menuTutorialTimer = 0;
                        index = x2_menuTutorialIndex + 1;
                        x2_menuTutorialIndex = index;
                    }
                } else if (menuTutorialTimer == 101) {
                    x2_menuPromptSet(4);
                } else if (menuTutorialTimer == 161) {
                    x2_menuPromptSet(0);
                    menuTutorialTimer = 0;
                    index = x2_menuTutorialIndex + 1;
                    x2_menuTutorialIndex = index;
                }
            }
            break;
        case 'm':
            x2_menuPromptSet(text[2] - '0');
            index = x2_menuTutorialIndex + 1;
            x2_menuTutorialIndex = index;
            break;
        default:
            index = x2_menuTutorialIndex + 1;
            x2_menuTutorialIndex = index;
            break;
        }
        break;
    case 0:
    case '#':
        index = x2_menuTutorialIndex + 1;
        x2_menuTutorialIndex = index;
        break;
    case '*':
        x2_menuTutorialPageReset();
        index = x2_menuTutorialIndex + 1;
        x2_menuTutorialIndex = index;
        x2_menuTutorialHintFlags |= 1;
        break;
    default:
        x2_menuTutorialLine = text;
        index = x2_menuTutorialIndex + 1;
        x2_menuTutorialIndex = index;
        break;
    }
    if (x2_menuTutorialActive != 0) {
        if ((u8)((u8)menuSlots[3].state - 4) < 3) {
            x2_menuLicenseState = (u8)menuSlots[3].state;
        }
    }
}

int x2_menuMainCommandStep(ControlSlot *slot) {
    int activeState;
    int result;

    if ((slot->flags & 1) == 0) {
        return 0;
    }
    if (x2_menuKeyCheckPending) {
        if (x2_xglCdServiceIfPending() == 0) {
            if (mapChoiceCursor[0].capacity != 0) {
                x2_menuSceneSetState(10);
            }
            x2_menuKeyCheckPending = 0;
        }
        return 0;
    }
    if ((x2_PadData[0].directionRepeated & (PAD_LEFT | PAD_L2)) != 0) {
        x2_cursorBufferMoveBy(slot->link + slot->state, -1);
    }
    if ((x2_PadData[0].directionRepeated & (PAD_RIGHT | PAD_R2)) != 0) {
        x2_cursorBufferMoveBy(slot->link + slot->state, 1);
    }
    if ((x2_PadData[0].directionPressed & PAD_START) != 0) {
        x2_menuAdvanceSlotCursor();
    }
    result = x2_padCrossPressedAlone() ? 1 : 0;
    activeState = 1;
    if (slot->state == 0) {
        if (x2_padCirclePressedAlone()) {
            x2_menuSceneSetState(slot->link->cursor + 1);
        } else if (x2_PadData[0].directionPressed & PAD_DOWN) {
            ListCursor *links = slot->link;

            x2_cursorBufferSetOffset(links + 1, ((u32)(links[0].cursor * links[1].capacity)) / 6);
            slot->state = activeState;
            x2_seVoiceStartDefault(MENU_SE_CURSOR);
        }
    } else if (x2_menuChoiceOpenFlag) {
        if (!x2_choiceGetResult()) {
            result = activeState;
            x2_menuChoiceAction = 2;
        } else {
            x2_menuChoiceOpenFlag = 0;
        }
    } else if (x2_padCirclePressedAlone() != 0 && x2_xglCdServiceIfPending() == 0) {
        switch (mainCommandKindTable[mainCommandCursors[1].cursor]) {
        case 0:
            if (mapChoiceCursor[0].capacity) {
                if (x2_ptState.progress->mapId != -1) {
                    x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                    x2_choiceInit(x2_menuMainTxdEntry(0x1BE), 1);
                    x2_choiceSetRow(0xF0);
                    x2_menuChoiceOpenFlag = activeState;
                } else {
                    x2_menuSceneSetState(10);
                    x2_seVoiceStartDefault(0x01000006);
                }
            } else {
                x2_seVoiceStartDefault(MENU_SE_REFUSE);
            }
            break;
        case 1:
            result = 2;
            x2_seVoiceStartDefault(0x01000006);
            break;
        case 2:
            result = 3;
            x2_seVoiceStartDefault(0x01000006);
            break;
        case 3:
            x2_menuSceneSetState(9);
            x2_seVoiceStartDefault(0x01000006);
            break;
        case MENU_KIND_SAVE:
            x2_menuSaveChosen = 1;
            result = 1;
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            break;
        }
    } else if ((x2_PadData[0].directionPressed & PAD_UP) != 0) {
        ListCursor *links = slot->link;

        if (links[1].capacity) {
            u32 scaled = (u32)(6 * links[1].cursor);
            u32 offset = scaled / links[1].capacity;
            u32 last = (6 + scaled) / links[1].capacity - 1;
            if (links[0].cursor < (int)offset || links[0].cursor > (int)last) {
                x2_cursorBufferSetOffset(links, offset);
            }
        }
        slot->state = 0;
        x2_seVoiceStartDefault(MENU_SE_CURSOR);
    }
    return result;
}

int x2_menuItemListStep(ControlSlot *slot) {
    PartyMember *entry;
    MenuBlock *sel;
    int i;

    if (!(slot->flags & 1)) {
        return 0;
    }
    switch (slot->state) {
    case 0:
        if (!x2_menuCursorMemoryAlt) {
            goto resetState1; /* goto kept: one shared reset block; a second copy of it grows the function by two
                                 instructions */
        }
    case 7: slot->state = 4; break;
    case 1:
        if (x2_PadData[0].directionRepeated & PAD_LEFT) {
            x2_cursorBufferMoveBy(menuTabCursor, -1);
        }
        if (x2_PadData[0].directionRepeated & PAD_RIGHT) {
            x2_cursorBufferMoveBy(menuTabCursor, 1);
        }
        if (x2_padCrossPressedAlone() != 0) {
            x2_seVoiceStartDefault(MENU_SE_BACK);
            x2_menuFocusRootSlot();
            break;
        }
        if (!x2_padCirclePressedAlone()) {
            break;
        }
        switch (menuTabCursor[0].cursor) {
        case 0:
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            slot->state = 4;
            x2_menuLinkSetCurrent(slot->link);
            return 0;
        case 1: x2_menuSceneSetState(8); break;
        default: break;
        }
        return 0;
    case 4:
        if (x2_countdownActive) {
            x2_countdownActive = 0;
            return 0;
        }
        if (x2_padCrossPressedAlone()) {
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
        resetState1:
            x2_menuLinkSetCurrent(0);
            slot->state = 1;
            return 0;
        }
        if (x2_padCirclePressedAlone() != 0 && x2_selectionWindowCount != 0) {
            if (!x2_selectionEntryIsEligible(slot->link->cursor)) {
                goto soundFail; /* goto kept: the three refusals share one block; inlined copies are not cross-jumped */
            }
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            if (x2_selectionUsableItemList[slot->link->cursor] >= 0x25) {
                signed char map[4] = {0x08, 0x07, 0x10, 0x0C};

                x2_countdownInit(x2_menuMainTxdEntry(x2_selectionUsableItemList[slot->link->cursor] + 0x193), 0x12C);
                x2_countdownActive = 1;
                entry = x2_menuItemMemberEntry(&itemMenuBlock.items[itemMenuBlock.cursor]);
                x2_calcUseItemMenu(entry->id, x2_selectionUsableItemList[slot->link->cursor]);
                x2_slotPairSet(map[x2_selectionUsableItemList[slot->link->cursor] - 0x25]);
                if (!x2_menuCopilotModeFlag) {
                    x2_menuPartnerMask = 1;
                    for (i = 0; i < 16; i++) {
                        if (x2_slotPairTest(i + 1) != 0) {
                            x2_menuPartnerMask |= 1 << i;
                        }
                    }
                }
                if (x2_selectionWindowListDropAt(slot->link->cursor) >= 1) {
                    return 0;
                }
                x2_cursorBufferSetCapacity(slot->link, x2_selectionWindowCount);
                return 0;
            }
            if (x2_selectionWindowEntryMarkedFlags(slot->link->cursor) != 0) {
                x2_menuSetValuesMode(&itemMenuBlock, 1);
            }
            if (x2_selectionWindowEntryTargetsParty(slot->link->cursor) != 0) {
                itemMenuBlock.flags |= 4;
            }
            slot->state = 2;
            itemMenuBlock.flags |= 1;
            x2_menuLinkSetCurrent(0);
            return 0;
        }
        if ((x2_PadData[0].directionState & (((u64)PAD_LEFT << 32) | PAD_UP | PAD_DOWN)) == ((u64)PAD_LEFT << 32)) {
            x2_cursorBufferMoveUnits(slot->link, -1);
        }
        if ((x2_PadData[0].directionState & (((u64)PAD_RIGHT << 32) | PAD_UP | PAD_DOWN)) == ((u64)PAD_RIGHT << 32)) {
            x2_cursorBufferMoveUnits(slot->link, 1);
        }
        return 0;
    case 2:
        if (x2_padCrossPressedAlone() != 0) {
            MenuBlock *menu = &itemMenuBlock;

            x2_menuSetValuesMode(menu, 0);
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
            menu->flags &= ~1;
            slot->state = 4;
            x2_menuLinkSetCurrent(slot->link);
            menu->flags &= ~4;
            break;
        }
        if (x2_padCirclePressedAlone()) {
            if (x2_selectionWindowEntryTargetsParty(slot->link->cursor)) {
                if (!x2_selectionCountedMemberNeedsHpEp()) {
                    goto soundFail;
                }
                x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                entry = x2_menuItemMemberEntry(&itemMenuBlock.items[itemMenuBlock.cursor]);
                x2_calcUseItemMenu(entry->id, x2_selectionUsableItemList[slot->link->cursor]);
                if (x2_selectionWindowListDropAt(slot->link->cursor) > 0) {
                    return 0;
                }
                x2_cursorBufferSetCapacity(slot->link, x2_selectionWindowCount);
                sel = &itemMenuBlock;
                sel->flags &= ~1;
                slot->state = 4;
                x2_menuLinkSetCurrent(slot->link);
                sel->flags &= ~4;
                break;
            }
            entry = x2_menuItemMemberEntry(&itemMenuBlock.items[itemMenuBlock.cursor]);
            if (!x2_selectionEntryIsUseful(slot->link->cursor, entry)) {
                goto soundFail;
            }
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            entry = x2_menuItemMemberEntry(&itemMenuBlock.items[itemMenuBlock.cursor]);
            x2_calcUseItemMenu(entry->id, x2_selectionUsableItemList[slot->link->cursor]);
            if (x2_selectionWindowListDropAt(slot->link->cursor) > 0) {
                return 0;
            }
            x2_cursorBufferSetCapacity(slot->link, x2_selectionWindowCount);
            itemMenuBlock.flags &= ~1;
            slot->state = 4;
            x2_menuLinkSetCurrent(slot->link);
            break;
        soundFail:
            x2_seVoiceStartDefault(MENU_SE_REFUSE);
            break;
        }
        if (x2_PadData[0].directionRepeated & PAD_DOWN) {
            x2_menuMoveCursor(&itemMenuBlock, 1);
        } else if (x2_PadData[0].directionRepeated & PAD_UP) {
            x2_menuMoveCursor(&itemMenuBlock, -1);
        }
        return 0;
    case 3:
    case 5:
    case 6:
    default: break;
    }
    return 0;
}

/* Clears the mark bit of the current slot, then sets menuPendingSelection to -1 before the tail call. */
void x2_menuCancelToMainSlot(void);

int x2_menuEtherPlaceStep(ControlSlot *slot) {
    unsigned char state;
    PartyMember *ctx;
    PartyMember *ctx2;
    PartyMember *ctx3;
    int t16;

    if ((slot->flags & 1) == 0) {
        return 0;
    }
    state = slot->state;
    switch (state) {
    case 0: slot->state = 4; break;
    case 4:
        if (x2_padCrossPressedAlone()) {
            x2_seVoiceStartDefault(MENU_SE_BACK);
            if (x2_menuCursorMemoryAlt) {
                x2_menuFocusRootSlot();
            } else {
                x2_menuCancelToMainSlot();
            }
        } else if (x2_padCirclePressedAlone()) {
            if (learnedEtherList[slot->link->cursor] != 0) {
                PartyMember *ctxS4;
                int limit;
                int index = slot->link->cursor;
                limit = (int)x2_ptGetMenuMemberState()->ep;
                ctxS4 = x2_ptGetMenuMember();
                if (!x2_cheat_infinite_ep() &&
                    x2_calcTakeEpGetMenu(ctxS4->id, learnedEtherList[slot->link->cursor]) > limit) {
                    x2_seVoiceStartDefault(MENU_SE_REFUSE);
                } else {
                    x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                    x2_menuSceneFlags &= ~1;
                    slot->state = 2;
                    itemMenuBlock.flags = itemMenuBlock.flags | 1;
                    x2_menuLinkSetCurrent(0);
                    if (learnedEtherList[slot->link->cursor] == 3) {
                        itemMenuBlock.flags = itemMenuBlock.flags | 4;
                    }
                }
            }
        } else if (x2_menuCursorMemoryAlt != 0 && (x2_PadData[0].directionRepeated & (PAD_LEFT | PAD_RIGHT))) {
            if (x2_PadData[0].directionRepeated & PAD_LEFT) {
                x2_menuMoveCursor(&mainMenuBlock, -1);
            } else {
                x2_menuMoveCursor(&mainMenuBlock, 1);
            }
            x2_menuRebuildCursorBuffers();
        }
        break;
    case 2:
        if (x2_padCrossPressedAlone() != 0) {
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
            x2_menuSceneFlags = x2_menuSceneFlags | 1;
            itemMenuBlock.flags = itemMenuBlock.flags & ~1;
            slot->state = 4;
            x2_menuLinkSetCurrent(slot->link);
            itemMenuBlock.flags = itemMenuBlock.flags & ~4;
        } else if (x2_padCirclePressedAlone()) {
            MenuBlock *menu;
            int id20;
            StatBlock *rec16;
            StatBlock *rec2;
            x2_ptState.menuSlot = itemMenuBlock.cursor;
            ctx = x2_ptGetMenuMember();
            id20 = ctx->id;
            x2_ptState.menuSlot = mainMenuBlock.cursorByte;
            rec16 = x2_calcTotalParaMenu(ctx->id);
            rec2 = x2_calcTotalParaMenu(ctx->id);
            menu = &itemMenuBlock;
            if (rec16->hp != rec2->maxHp ||
                (learnedEtherList[slot->link->cursor] == 3 && x2_selectionActiveMemberNeedsHp() != 0)) {
                x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                ctx = x2_ptGetMenuMember();
                x2_calcUseEtherMenu(ctx->id, id20, learnedEtherList[slot->link->cursor]);
                t16 = (short)x2_ptGetMenuMemberState()->ep;
                ctx = x2_ptGetMenuMember();
                if (!x2_cheat_infinite_ep() &&
                    !(t16 >= x2_calcTakeEpGetMenu(ctx->id, learnedEtherList[slot->link->cursor]))) {
                    x2_menuSceneFlags = x2_menuSceneFlags | 1;
                    menu->flags = menu->flags & ~1;
                    slot->state = 4;
                    x2_menuLinkSetCurrent(slot->link);
                    menu->flags = menu->flags & ~4;
                }
            } else {
                x2_seVoiceStartDefault(MENU_SE_REFUSE);
            }
        } else {
            unsigned short pad = x2_PadData[0].directionRepeated;
            if ((pad & PAD_DOWN) != 0) {
                x2_menuMoveCursor(&itemMenuBlock, 1);
            } else if ((pad & PAD_UP) != 0) {
                x2_menuMoveCursor(&itemMenuBlock, -1);
            }
        }
        break;
    }
    return 0;
}

/* The menu-slot state machine: idle, cursor, confirm and selection states, one step per call. */
int x2_menuSkillChargeStep(ControlSlot *slot) {
    unsigned char state;
    PartyMember *ctx;
    PartyMemberExpPoints *limits;
    unsigned char flagsBefore;

    if ((slot->flags & 1) == 0) {
        return 0;
    }
    if (slot->state == 0) {
        if (x2_menuCursorMemoryAlt != 0) {
            slot->state = 4;
        } else {
            x2_menuLinkSetCurrent(0);
            slot->state = 1;
        }
        x2_menuLicenseState = 4;
        return 0;
    }
    if (slot->state == 7) {
        slot->state = 1;
        return 0;
    }
    if (x2_menuChoiceOpenFlag == 0 && x2_padCrossPressedAlone() != 0) {
        if (slot->state == 1) {
            x2_seVoiceStartDefault(MENU_SE_BACK);
            if (x2_menuCursorMemoryAlt != 0) {
                x2_menuFocusRootSlot();
            } else {
                x2_menuCancelToMainSlot();
            }
        } else {
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
            x2_menuLicenseState = slot->state;
            slot->state = 1;
            x2_menuLinkSetCurrent(0);
        }
        return 0;
    }
    switch (slot->state) {
    case 1:
        if (x2_PadData[0].directionRepeated & PAD_LEFT) {
            x2_cursorBufferMoveBy(menuTabCursor, -1);
        }
        if (x2_PadData[0].directionRepeated & PAD_RIGHT) {
            x2_cursorBufferMoveBy(menuTabCursor, 1);
        }
        if (x2_padCirclePressedAlone() != 0) {
            switch (menuTabCursor[0].cursor) {
            case 0:
                x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                slot->state = x2_menuLicenseState;
                x2_menuLinkSetCurrent(slot->link + (x2_menuLicenseState - 4));
                break;
            case 1:
                slot->state = x2_menuLicenseState;
                x2_menuLinkSetCurrent(slot->link + (x2_menuLicenseState - 4));
                x2_menuTutorialSaveState();
                break;
            }
        }
        break;
    case 4:
        if ((x2_PadData[0].directionState & 0x200000005000ULL) == 0x200000000000ULL) {
            if (skillBoardCursorTable[0].cursor == 3) {
                x2_cursorBufferSetCapacity(&skillBoardCursorTable[1], 4);
            } else {
                x2_cursorBufferSetCapacity(&skillBoardCursorTable[1], 8);
            }
            x2_menuLinkSetCurrent(&skillBoardCursorTable[1]);
            slot->state = 5;
            x2_seVoiceStartDefault(MENU_SE_CURSOR);
        }
        break;
    case 5:
        if (x2_menuChoiceOpenFlag != 0) {
            if (x2_choiceGetResult() == 0) {
                x2_selectionSlotOpen(x2_ptGetMenuMember(), skillBoardCursorTable[0].cursor, skillBoardCursorTable[1].cursor);
            }
            x2_menuChoiceOpenFlag = 0;
        } else if ((x2_PadData[0].directionState & 0x200000005000ULL) == 0x200000000000ULL) {
            x2_seVoiceStartDefault(MENU_SE_CURSOR);
            x2_menuLinkSetCurrent(&skillBoardCursorTable[2]);
            slot->state = 6;
        } else if ((x2_PadData[0].directionState & 0x800000005000ULL) == 0x800000000000ULL) {
            x2_seVoiceStartDefault(MENU_SE_CURSOR);
            x2_menuLinkSetCurrent(skillBoardCursorTable);
            slot->state = 4;
        } else if (x2_padCirclePressedAlone() != 0) {
            int found = x2_selectionCanOpenSlot(x2_ptGetMenuMember(), skillBoardCursorTable[0].cursor,
                                             skillBoardCursorTable[1].cursor);
            if (found != 0) {
                x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                x2_choiceInit(x2_menuMainTxdEntry(skillBoardCursorTable[0].cursor + 0x36), 1);
                x2_msgBufferAppend(" ");
                x2_msgBufferAppend(x2_menuMainTxdEntry(skillBoardCursorTable[1].cursor + 0x3A));
                x2_msgBufferAppend(x2_menuNewlineText);
                x2_msgBufferAppend(x2_menuMainTxdEntry(0x42));
                x2_msgBufferAppend(x2_menuFormatNumber5(
                    x2_selectionSlotOpenCostTable[skillBoardCursorTable[0].cursor * 8 + skillBoardCursorTable[1].cursor]));
                x2_msgBufferAppend(x2_menuNewlineText);
                x2_msgBufferAppend(x2_menuMainTxdEntry(0x44));
                x2_menuChoiceOpenFlag = 1;
            } else {
                x2_seVoiceStartDefault(MENU_SE_REFUSE);
            }
        }
        break;
    case 6:
        if (x2_menuChoiceOpenFlag != 0) {
            if (x2_choiceGetResult() == 0) {
                flagsBefore = x2_ptGetMenuMember()->buffer->openGroup;
                ctx = x2_ptGetMenuMember();
                if (x2_selectionApplyEntry(ctx, skillBoardCursorTable[0].cursor, skillBoardCursorTable[1].cursor,
                                        skillBoardCursorTable[2].cursor) != 0) {
                    x2_countdownInit(x2_menuMainTxdEntry(skillBoardCursorTable[0].cursor + 0x36), 300);
                    x2_msgBufferAppend(" ");
                    x2_msgBufferAppend(x2_menuMainTxdEntry(skillBoardCursorTable[1].cursor + 0x3A));
                    x2_msgBufferAppend(" ");
                    x2_msgBufferAppend(x2_menuMainTxdEntry(0x47));
                    x2_msgBufferAppend(x2_menuNewlineText);
                    x2_msgBufferAppend(x2_menuMainTxdEntry(0x4B));
                    x2_msgBufferAppend(x2_menuFormatNumber5(x2_selectionSlotRewardTable[skillBoardCursorTable[0].cursor * 8 +
                                                                               skillBoardCursorTable[1].cursor]));
                    x2_msgBufferAppend(" ");
                    x2_msgBufferAppend(x2_menuMainTxdEntry(0x4C));
                    if (flagsBefore != x2_ptGetMenuMember()->buffer->openGroup) {
                        x2_countdownActive = 3;
                    } else {
                        x2_countdownActive = 2;
                    }
                    limits = x2_ptGetMenuMember()->limits;
                    limits->classPoints +=
                        x2_selectionSlotRewardTable[skillBoardCursorTable[0].cursor * 8 + skillBoardCursorTable[1].cursor];
                    if (x2_ptGetMenuMember()->limits->classPoints > 99999) {
                        x2_ptGetMenuMember()->limits->classPoints = 99999;
                    }
                }
            }
            x2_menuChoiceOpenFlag = 0;
        } else if ((x2_PadData[0].directionState & 0x800000005000ULL) == 0x800000000000ULL) {
            x2_seVoiceStartDefault(MENU_SE_CURSOR);
            x2_menuLinkSetCurrent(&skillBoardCursorTable[1]);
            slot->state = 5;
        } else if (x2_padCirclePressedAlone() != 0) {
            if (x2_selectionEntryBitOutsideMask(skillBoardCursorTable[0].cursor, skillBoardCursorTable[1].cursor,
                                             skillBoardCursorTable[2].cursor, x2_menuItemCategoryMask) == 0 &&
                x2_selectionCanTakeSub(x2_ptGetMenuMember(), skillBoardCursorTable[0].cursor, skillBoardCursorTable[1].cursor,
                                    skillBoardCursorTable[2].cursor) != 0) {
                int value;

                x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                x2_choiceInit(x2_selectionSubTextGet(skillBoardCursorTable[0].cursor, skillBoardCursorTable[1].cursor,
                                               skillBoardCursorTable[2].cursor, 0),
                           1);
                x2_msgBufferAppend(x2_menuNewlineText);
                x2_msgBufferAppend(x2_menuMainTxdEntry(0x43));
                value = x2_selectionSubCostGet(skillBoardCursorTable[0].cursor, skillBoardCursorTable[1].cursor,
                                            skillBoardCursorTable[2].cursor);
                x2_msgBufferAppend(x2_menuFormatNumber5(value));
                x2_msgBufferAppend(x2_menuNewlineText);
                x2_msgBufferAppend(x2_menuMainTxdEntry(0x44));
                x2_menuChoiceOpenFlag = 1;
            } else {
                x2_seVoiceStartDefault(MENU_SE_REFUSE);
            }
        }
        break;
    }
    if (slot->state >= 4 && slot->state <= 6) {
        x2_menuLicenseState = slot->state;
    }
    return 0;
}

/* Per-slot step of a ControlSlot: once its flag bit 0 is set, the state moves 0 -> 4 -> 5 and the cursor offset
   is set for a left or right press; always returns 0. */
int x2_menuTechPageStep(ControlSlot *slot) {
    PadRecord *pad;

    if ((slot->flags & 1) == 0) {
        return 0;
    }
    if ((u8)slot->state == 0) {
        slot->state = 4;
        return 0;
    }
    if (x2_padCrossPressedAlone() != 0) {
        x2_seVoiceStartDefault(MENU_SE_BACK);
        if (x2_menuCursorMemoryAlt != 0) {
            x2_menuFocusRootSlot();
        } else {
            x2_menuCancelToMainSlot();
        }
        return 0;
    }
    pad = x2_PadData;
    if ((pad->directionRepeated & (PAD_LEFT | PAD_RIGHT)) != 0 && (pad->directionHeld & (PAD_UP | PAD_DOWN)) == 0) {
        if ((u8)slot->state == 4) {
            slot->state = 5;
            x2_cursorBufferSetOffset(menuTabCursor, 1);
            x2_menuRebuildCursorBuffers();
        } else {
            slot->state = 4;
            x2_cursorBufferSetOffset(menuTabCursor, 0);
            x2_menuRebuildCursorBuffers();
        }
        x2_seVoiceStartDefault(MENU_SE_CURSOR);
    }
    return 0;
}

void x2_menuTakePlainEntry(PartyMember *context, int index, int n);
void x2_menuPlaceKey(PartyMember *context, int value, int count);

int x2_menuEquipAssignStep(ControlSlot *slot) {
    PadRecord *pad;
    ListCursor *cursor;
    ListCursor *selection;
    int i;

    if ((slot->flags & 1) == 0) {
        return 0;
    }
    switch ((u8)slot->state) {
    case 0:
        if (x2_menuCursorMemoryAlt == 0 && x2_menuCopilotModeFlag == 0) {
            x2_menuLinkSetCurrent(0);
            slot->state = 1;
        } else {
            slot->state = 4;
        }
        break;
    case 1:
        pad = x2_PadData;
        if (pad->directionRepeated & PAD_LEFT) {
            x2_cursorBufferMoveBy(menuTabCursor, -1);
            x2_menuRebuildCursorBuffers();
        }
        if (pad->directionRepeated & PAD_RIGHT) {
            x2_cursorBufferMoveBy(menuTabCursor, 1);
            x2_menuRebuildCursorBuffers();
        }
        if (x2_padCrossPressedAlone() == 0) {
            if (x2_padCirclePressedAlone() == 0) {
                break;
            }
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            x2_menuLinkSetCurrent(equipItemCursor);
            slot->state = 4;
            break;
        }
        x2_seVoiceStartDefault(MENU_SE_BACK);
        if (x2_menuCursorMemoryAlt != 0) {
            x2_menuFocusRootSlot();
        } else {
            x2_menuCancelToMainSlot();
        }
        break;
    case 4:
        if (x2_padCrossPressedAlone() != 0) {
            if (x2_menuCopilotModeFlag != 0) {
                x2_seVoiceStartDefault(MENU_SE_BACK);
                if (x2_menuCursorMemoryAlt != 0) {
                    x2_menuFocusRootSlot();
                } else {
                    x2_menuCancelToMainSlot();
                }
                break;
            }
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
            x2_menuLinkSetCurrent(0);
            slot->state = 1;
            break;
        }
        if (x2_padCirclePressedAlone() != 0) {
            if (equipItemCursor[0].capacity == 0) {
                break;
            }
            if (menuTabCursor[0].cursor != 0) {
                break;
            }
            if (x2_ptGetMenuMember()->buffer->entry_count < x2_menuEquipRowCount) {
                if (x2_menuCopilotModeFlag != 0) {
                    if (x2_selectionFindIndex(x2_ptGetMenuMember(), x2_selectionAccessoryList[equipItemCursor[0].cursor]) ==
                        -1) {
                        x2_menuTakePlainEntry(x2_ptGetMenuMember(), equipItemCursor[0].cursor,
                                           x2_ptGetMenuMember()->buffer->entry_count);
                        x2_ptGetMenuMember()->buffer->entry_count++;
                        equipSlotCursor[0].capacity++;
                        x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                        break;
                    } else {
                        x2_seVoiceStartDefault(MENU_SE_REFUSE);
                        break;
                    }
                } else {
                    if (x2_selectionFindIndex(x2_ptGetMenuMember(), equipItemList[equipItemCursor[0].cursor]) == -1) {
                        x2_menuPlaceKey(x2_ptGetMenuMember(), equipItemList[equipItemCursor[0].cursor],
                                     x2_ptGetMenuMember()->buffer->entry_count);
                        x2_ptGetMenuMember()->buffer->entry_count++;
                        equipSlotCursor[0].capacity++;
                        x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                        break;
                    } else {
                        x2_seVoiceStartDefault(MENU_SE_REFUSE);
                        break;
                    }
                }
            }
            if (x2_menuCopilotModeFlag != 0 &&
                x2_selectionFindIndex(x2_ptGetMenuMember(), x2_selectionAccessoryList[equipItemCursor[0].cursor]) != -1) {
                x2_seVoiceStartDefault(MENU_SE_REFUSE);
                break;
            }
            x2_menuSceneFlags &= ~1;
            slot->state = 5;
            x2_menuLinkSetCurrent(equipSlotCursor);
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            break;
        }
        {
            PadRecord *held = x2_PadData;
            if ((held->directionState & 0x80F00FLL) == 0x800000LL) {
                if (menuTabCursor[0].cursor == 0) {
                    if (x2_ptGetMenuMember()->buffer->entry_count != 0) {
                        x2_menuSceneFlags &= ~1;
                        slot->state = 6;
                        x2_menuLinkSetCurrent(equipSlotCursor);
                        x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                        break;
                    }
                    x2_seVoiceStartDefault(MENU_SE_REFUSE);
                    break;
                }
            }
        }
        {
            PadRecord *pad4 = x2_PadData;
            if ((pad4->directionState & 0x800000005000ULL) == 0x800000000000ULL) {
                x2_cursorBufferMoveUnits(equipItemCursor, -1);
            }
            if ((pad4->directionState & 0x200000005000ULL) == 0x200000000000ULL) {
                x2_cursorBufferMoveUnits(equipItemCursor, 1);
            }
        }
        break;
    case 5:
        if (x2_padCrossPressedAlone() != 0) {
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
            x2_menuSceneFlags |= 1;
            slot->state = 4;
            x2_menuLinkSetCurrent(equipItemCursor);
            break;
        }
        if (x2_padCirclePressedAlone() == 0) {
            break;
        }
        if (x2_menuCopilotModeFlag != 0) {
            int item;

            item = x2_ptGetMenuMember()->buffer->entries[equipSlotCursor[0].cursor];
            x2_menuTakePlainEntry(x2_ptGetMenuMember(), equipItemCursor[0].cursor, equipSlotCursor[0].cursor);
            x2_dataBoxIncCategory2(item);
            x2_selectionRebuildList();
            x2_cursorBufferSetCapacity(equipItemCursor, x2_selectionPlainCount);
        } else {
            x2_menuPlaceKey(x2_ptGetMenuMember(), equipItemList[equipItemCursor[0].cursor], equipSlotCursor[0].cursor);
        }
        x2_menuSceneFlags |= 1;
        slot->state = 4;
        x2_menuLinkSetCurrent(equipItemCursor);
        x2_seVoiceStartDefault(MENU_SE_CONFIRM);
        break;
    case 6:
        if (x2_padCrossPressedAlone() != 0) {
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
            x2_menuSceneFlags |= 1;
            slot->state = 4;
            x2_menuLinkSetCurrent(equipItemCursor);
            break;
        }
        if ((x2_PadData[0].directionState & 0x80F00FLL) == 0x800000LL) {
            if (x2_menuCopilotModeFlag != 0) {
                int i;
                for (i = 0; i < x2_ptGetMenuMember()->buffer->entry_count; i++) {
                    x2_dataBoxIncCategory2(x2_ptGetMenuMember()->buffer->entries[i]);
                }
                x2_selectionRebuildList();
                x2_cursorBufferSetCapacity(equipItemCursor, x2_selectionPlainCount);
                x2_calcAccEquipOrg(x2_ptGetMenuMember()->id, 0, 0);
                x2_calcAccEquipOrg(x2_ptGetMenuMember()->id, 1, 0);
                x2_calcAccEquipOrg(x2_ptGetMenuMember()->id, 2, 0);
            } else {
                x2_calcSkillEquipOrg(x2_ptGetMenuMember()->id, 0, 0);
                x2_calcSkillEquipOrg(x2_ptGetMenuMember()->id, 1, 0);
                x2_calcSkillEquipOrg(x2_ptGetMenuMember()->id, 2, 0);
                x2_calcSkillEquipOrg(x2_ptGetMenuMember()->id, 3, 0);
            }
            x2_ptGetMenuMember()->buffer->entry_count = 0;
            x2_cursorBufferSetCapacity(equipSlotCursor, 0);
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            x2_menuSceneFlags |= 1;
            slot->state = 4;
            x2_menuLinkSetCurrent(equipItemCursor);
            break;
        }
        if (x2_padCirclePressedAlone() == 0) {
            break;
        }
        x2_seVoiceStartDefault(MENU_SE_CONFIRM);
        if (x2_ptGetMenuMember()->buffer->entry_count == 0) {
            break;
        }
        if (x2_menuCopilotModeFlag != 0) {
            x2_dataBoxIncCategory2(x2_ptGetMenuMember()->buffer->entries[equipSlotCursor[0].cursor]);
            x2_selectionRebuildList();
            x2_cursorBufferSetCapacity(equipItemCursor, x2_selectionPlainCount);
            x2_calcAccEquipOrg(x2_ptGetMenuMember()->id, equipSlotCursor[0].cursor, 0);
            x2_ptGetMenuMember()->buffer->entries[equipSlotCursor[0].cursor] = 0;
            if (equipSlotCursor[0].cursor < x2_ptGetMenuMember()->buffer->entry_count - 1) {
                for (i = equipSlotCursor[0].cursor + 1; i < x2_ptGetMenuMember()->buffer->entry_count; i++) {
                    x2_calcAccEquipOrg(x2_ptGetMenuMember()->id, i - 1, x2_ptGetMenuMember()->buffer->entries[i]);
                    x2_ptGetMenuMember()->buffer->entries[i - 1] = x2_ptGetMenuMember()->buffer->entries[i];
                }
                x2_calcAccEquipOrg(x2_ptGetMenuMember()->id, i - 1, 0);
                x2_ptGetMenuMember()->buffer->entries[i - 1] = 0;
            }
        } else {
            x2_calcSkillEquipOrg(x2_ptGetMenuMember()->id, equipSlotCursor[0].cursor, 0);
            x2_ptGetMenuMember()->buffer->entries[equipSlotCursor[0].cursor] = 0;
            if (equipSlotCursor[0].cursor < x2_ptGetMenuMember()->buffer->entry_count - 1) {
                for (i = equipSlotCursor[0].cursor + 1; i < x2_ptGetMenuMember()->buffer->entry_count; i++) {
                    x2_calcSkillEquipOrg(x2_ptGetMenuMember()->id, i - 1,
                                      x2_selectionRecordTable[x2_ptGetMenuMember()->buffer->entries[i]].dispatch_value);
                    x2_ptGetMenuMember()->buffer->entries[i - 1] = x2_ptGetMenuMember()->buffer->entries[i];
                }
                x2_calcSkillEquipOrg(x2_ptGetMenuMember()->id, i - 1, 0);
                x2_ptGetMenuMember()->buffer->entries[i - 1] = 0;
            }
        }
        x2_ptGetMenuMember()->buffer->entry_count--;
        x2_cursorBufferSetCapacity(equipSlotCursor, x2_ptGetMenuMember()->buffer->entry_count);
        if (x2_ptGetMenuMember()->buffer->entry_count != 0) {
            break;
        }
        x2_menuSceneFlags |= 1;
        slot->state = 4;
        x2_menuLinkSetCurrent(equipItemCursor);
        break;
    default: break;
    }
    return 0;
}

/* Advances the back or front slot cursor of ptState until the chosen slot is filled, and starts voice 0x01000001 when
 * the cursor moved. */
void x2_menuAdvanceSlotCursor(void);
extern int x2_partyFormationSourceIndex;

int x2_menuPartyFormationStep(ControlSlot *slot) {
    if ((slot->flags & CONTROL_SLOT_FLAG_MARK) == 0) {
        return 0;
    }
    switch ((u8)slot->state) {
    case CONTROL_STATE_IDLE:
        if (x2_menuCursorMemoryAlt != 0) {
            mainMenuBlock.flags |= 1;
            slot->state = CONTROL_STATE_RUNNING;
            x2_menuSceneFlags |= 1;
        } else {
            slot->state = CONTROL_STATE_BROWSE;
        }
        break;
    case CONTROL_STATE_BROWSE: {
        PadRecord *pad = x2_PadData;
        if (pad->directionRepeated & PAD_LEFT) {
            x2_cursorBufferMoveBy(menuTabCursor, -1);
        }
        if (pad->directionRepeated & PAD_RIGHT) {
            x2_cursorBufferMoveBy(menuTabCursor, 1);
        }
        if (x2_padCrossPressedAlone() != 0) {
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
            x2_menuFocusRootSlot();
            break;
        }
        if (x2_padCirclePressedAlone() != 0) {
            switch (menuTabCursor[0].cursor) {
            case 0:
                x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                mainMenuBlock.flags |= 1;
                x2_menuSceneFlags |= 1;
                slot->state = CONTROL_STATE_RUNNING;
                break;
            case 1:
                slot->state = CONTROL_STATE_CHOICE;
                mainMenuBlock.flags |= 1;
                x2_menuSceneFlags |= 1;
                if (x2_menuCopilotModeFlag != 0) {
                    x2_menuSetCursor(&mainMenuBlock, x2_ptState.backIndex);
                } else {
                    x2_menuSetCursor(&mainMenuBlock, x2_ptState.frontIndex);
                }
                x2_menuSetMode(&mainMenuBlock, mainMenuBlock.layout);
                x2_menuEnableItems(&mainMenuBlock, 0x500);
                x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                break;
            default: break;
            }
            break;
        }
        if (pad->directionPressed & PAD_START) {
            x2_menuAdvanceSlotCursor();
        }
        break;
    }
    case CONTROL_STATE_RUNNING: {
        PadRecord *pad = x2_PadData;
        if (pad->directionRepeated & PAD_UP) {
            x2_menuNavigate(&mainMenuBlock, 0);
        }
        if (pad->directionRepeated & PAD_RIGHT) {
            x2_menuNavigate(&mainMenuBlock, 1);
        }
        if (pad->directionRepeated & PAD_DOWN) {
            x2_menuNavigate(&mainMenuBlock, 2);
        }
        if (pad->directionRepeated & PAD_LEFT) {
            x2_menuNavigate(&mainMenuBlock, 3);
        }
        x2_ptState.menuSlot = mainMenuBlock.cursor;
        if (x2_padCrossPressedAlone() != 0) {
            if (x2_menuCopilotModeFlag != 0 && x2_ptAllCopilotsAssigned() == 0) {
                x2_menuCountdownStart();
            } else {
                slot->state = CONTROL_STATE_BROWSE;
                mainMenuBlock.flags &= ~1;
                x2_menuSceneFlags &= ~1;
                x2_seVoiceStartDefault(MENU_SE_CANCEL);
            }
            break;
        }
        if (x2_padCirclePressedAlone() != 0) {
            x2_menuSetSelected(&mainMenuBlock, mainMenuBlock.cursor);
            slot->state = 2;
            x2_partyFormationSourceIndex = mainMenuBlock.cursor;
            if (x2_menuCopilotModeFlag != 0) {
                if (mainMenuBlock.cursor < 3) {
                    x2_menuEnableItems(&mainMenuBlock, 0x401);
                } else if (mainMenuBlock.cursor < 6) {
                    x2_menuEnableItems(&mainMenuBlock, 0xC02);
                } else {
                    x2_menuEnableItems(&mainMenuBlock, 0x80C);
                }
            }
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            break;
        }
        if ((pad->directionState & 0x80F00FLL) == 0x800000LL) {
            if (x2_menuCopilotModeFlag != 0) {
                x2_seVoiceStartDefault(MENU_SE_CANCEL);
                x2_ptResetSplitReserve();
                x2_menuEnableItems(&mainMenuBlock, 0xF0F);
                x2_menuSetCursor(&mainMenuBlock, mainMenuBlock.cursor);
            }
            break;
        }
        if (pad->directionPressed & PAD_START) {
            x2_menuAdvanceSlotCursor();
        }
        break;
    }
    case 2: {
        PadRecord *pad = x2_PadData;
        if (pad->directionRepeated & PAD_UP) {
            x2_menuNavigate(&mainMenuBlock, 0);
        }
        if (pad->directionRepeated & PAD_RIGHT) {
            x2_menuNavigate(&mainMenuBlock, 1);
        }
        if (pad->directionRepeated & PAD_DOWN) {
            x2_menuNavigate(&mainMenuBlock, 2);
        }
        if (pad->directionRepeated & PAD_LEFT) {
            x2_menuNavigate(&mainMenuBlock, 3);
        }
        x2_ptState.menuSlot = mainMenuBlock.cursor;
        if (x2_padCrossPressedAlone() != 0) {
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
            x2_menuSetSelected(&mainMenuBlock, -1);
            slot->state = CONTROL_STATE_RUNNING;
            if (x2_menuCopilotModeFlag != 0) {
                x2_menuEnableItems(&mainMenuBlock, 0xF0F);
            }
            break;
        }
        if (x2_padCirclePressedAlone() != 0) {
            {
                int sourceIndex = x2_partyFormationSourceIndex;
                unsigned int sourceSlot;
                unsigned int targetSlot;
                if (mainMenuBlock.items[sourceIndex].flags & 0x100) {
                    sourceSlot = mainMenuBlock.items[sourceIndex].member;
                    if (sourceSlot < 3) {
                        targetSlot = mainMenuBlock.items[mainMenuBlock.cursor].member;
                        x2_ptSwapSlots(sourceSlot + 7, targetSlot + 7);
                    } else {
                        targetSlot = mainMenuBlock.items[mainMenuBlock.cursor].member;
                        x2_ptSwapRosterEntries(sourceSlot, targetSlot);
                    }
                } else {
                    sourceSlot = mainMenuBlock.items[sourceIndex].member;
                    targetSlot = mainMenuBlock.items[mainMenuBlock.cursor].member;
                    x2_ptSwapSlots(sourceSlot, targetSlot);
                }
            }
            x2_menuSetSelected(&mainMenuBlock, -1);
            slot->state = CONTROL_STATE_RUNNING;
            if (x2_menuCopilotModeFlag != 0) {
                x2_menuEnableItems(&mainMenuBlock, 0xF0F);
            }
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            x2_ptLoadPartyModels();
            break;
        }
        if (pad->directionPressed & PAD_START) {
            x2_menuAdvanceSlotCursor();
        }
        break;
    }
    case 3: break;
    case CONTROL_STATE_CHOICE: {
        PadRecord *pad = x2_PadData;
        if (pad->directionRepeated & PAD_UP) {
            x2_menuNavigate(&mainMenuBlock, 0);
        }
        if (pad->directionRepeated & PAD_RIGHT) {
            x2_menuNavigate(&mainMenuBlock, 1);
        }
        if (pad->directionRepeated & PAD_DOWN) {
            x2_menuNavigate(&mainMenuBlock, 2);
        }
        if (pad->directionRepeated & PAD_LEFT) {
            x2_menuNavigate(&mainMenuBlock, 3);
        }
        x2_ptState.menuSlot = mainMenuBlock.cursor;
        if (x2_padCrossPressedAlone() != 0) {
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
            x2_menuSetSelected(&mainMenuBlock, -1);
            slot->state = CONTROL_STATE_BROWSE;
            mainMenuBlock.flags &= ~1;
            x2_menuSceneFlags &= ~1;
            x2_menuEnableItems(&mainMenuBlock, 0xF0F);
            break;
        }
        if (x2_padCirclePressedAlone() != 0) {
            if (x2_menuCopilotModeFlag != 0) {
                x2_ptSetCurrentSlot(mainMenuBlock.cursor + 7);
            } else {
                x2_ptSetCurrentSlot(mainMenuBlock.cursor);
            }
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            break;
        }
        if (pad->directionPressed & PAD_START) {
            x2_menuAdvanceSlotCursor();
        }
        break;
    }
    default: break;
    }
    return 0;
}

/* Steps one ControlSlot in state 0, 1 or 4; returns 0 on every path. */
int x2_menuKeyItemStep(ControlSlot *slot) {
    unsigned long long padBits;

    if (!(slot->flags & CONTROL_SLOT_FLAG_MARK)) {
        return 0;
    }
    switch ((u8)slot->state) {
    case CONTROL_STATE_IDLE: slot->state = CONTROL_STATE_RUNNING; break;
    case CONTROL_STATE_BROWSE:
        if ((x2_PadData[0].directionRepeated & PAD_LEFT) != 0) {
            x2_cursorBufferMoveBy(menuTabCursor, -1);
        }
        if ((x2_PadData[0].directionRepeated & PAD_RIGHT) != 0) {
            x2_cursorBufferMoveBy(menuTabCursor, 1);
        }
        if (x2_padCrossPressedAlone()) {
            x2_seVoiceStartDefault(MENU_SE_BACK);
            x2_menuFocusRootSlot();
            return 0;
        }
        if (x2_padCirclePressedAlone() == 0) {
            return 0;
        }
        switch (menuTabCursor[0].cursor) {
        case 0: x2_menuSceneSetState(1); break;
        case 1:
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            slot->state = CONTROL_STATE_RUNNING;
            x2_menuLinkSetCurrent(slot->link);
            break;
        }
        break;
    case CONTROL_STATE_RUNNING:
        if (x2_padCrossPressedAlone()) {
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
            x2_menuLinkSetCurrent(0);
            slot->state = CONTROL_STATE_BROWSE;
            return 0;
        }
        padBits = x2_PadData[0].directionState;
        if ((padBits & 0x800000005000ULL) == 0x800000000000ULL) {
            x2_cursorBufferMoveBy(recordItemCursor, -9);
            padBits = x2_PadData[0].directionState;
        }
        if ((padBits & 0x200000005000ULL) == 0x200000000000ULL) {
            x2_cursorBufferMoveBy(recordItemCursor, 9);
            padBits = x2_PadData[0].directionState;
        }
        if ((padBits & 0x400005000ULL) == 0x400000000ULL) {
            x2_cursorBufferMoveUnits(recordItemCursor, -1);
            padBits = x2_PadData[0].directionState;
        }
        if ((padBits & 0x800005000ULL) == 0x800000000ULL) {
            x2_cursorBufferMoveUnits(recordItemCursor, 1);
        }
        break;
    }
    return 0;
}

void x2_menuSkillModelTailLoad(void);

/* One step of a ControlSlot in state 0, 4 or 7; returns 0 on every path. */
/* PORT: the tabs of the options page (menuConfigTab above). */

extern const unsigned char x2_msgStyleInit[];

/* The program's settings the tabs show. */
static ZcfgRegistry *menuConfigRegistry(void) {
    const ZGameRunArgs *session = x2_session();

    return session != 0 ? session->config : 0;
}

/* The width the help bar draws a character with (msgRangeDrawRevealed). */
static int menuConfigGlyphWidth(unsigned char c) {
    char measure[5] = {0x19, 0x03, 0, 0, 0};

    if (c == ' ') {
        return 8;
    }
    measure[2] = (char)c;
    return (x2_xglFontGetStringWidth(measure) * 13 >> 4) + 1;
}

/* Puts newlines in text so that no line of the help bar passes width pixels: at the last space that fits, or inside a
 * word longer than a line. */
static void menuConfigWrap(char *text, int width) {
    char *line = text;
    char *space = 0;
    int used = 0;
    char *p;

    for (p = text; *p != 0; p++) {
        if (*p == '\n') {
            line = p + 1;
            space = 0;
            used = 0;
            continue;
        }
        if (*p == ' ') {
            space = p;
        }
        used += menuConfigGlyphWidth((unsigned char)*p);
        if (used > width && p > line) {
            if (space != 0 && space > line) {
                *space = '\n';
                p = space;
            } else {
                /* A word longer than a line breaks before this character. */
                if (strlen(text) >= MENU_CONFIG_HELP - 2) {
                    break;
                }
                memmove(p + 1, p, strlen(p) + 1);
                *p = '\n';
            }
            line = p + 1;
            space = 0;
            used = 0;
        }
    }
}

/* The page of the help that the bar shows, in a buffer other than the one it shows now. */
static void menuConfigHelpShow(void) {
    const char *p = menuConfigHelp;
    unsigned char *out;
    int line = 0;
    int first = menuConfigHelpPage * MENU_CONFIG_HELP_LINES;
    int n = 0;

    menuConfigHelpBuffer ^= 1;
    out = menuConfigHelpShown[menuConfigHelpBuffer];
    for (; *p != 0 && line < first + MENU_CONFIG_HELP_LINES; p++) {
        if (*p == '\n') {
            line++;
            if (line > first && line < first + MENU_CONFIG_HELP_LINES && n < MENU_CONFIG_HELP - 1) {
                out[n++] = '\n';
            }
            continue;
        }
        if (line >= first && n < MENU_CONFIG_HELP - 1) {
            out[n++] = (unsigned char)*p;
        }
    }
    out[n] = 0;
}

/* The help of the row under the cursor, from its first page. */
static void menuConfigHelpSet(void) {
    const char *p;
    int lines = 1;

    menuConfigHelp[0] = 0;
    if (menuConfigTabCount > 0) {
        zsettings_page_help(menuConfigTabOptions[menuConfigTabCursor], menuConfigHelp, sizeof(menuConfigHelp) - 64);
        /* The bar spans a wider picture, and its help runs as much wider. */
        menuConfigHelpWiden = x2_frame_span_widening();
        menuConfigWrap(menuConfigHelp, MENU_CONFIG_HELP_WIDTH + menuConfigHelpWiden);
    }
    for (p = menuConfigHelp; *p != 0; p++) {
        if (*p == '\n') {
            lines++;
        }
    }
    menuConfigHelpPages = (lines + MENU_CONFIG_HELP_LINES - 1) / MENU_CONFIG_HELP_LINES;
    menuConfigHelpPage = 0;
    menuConfigHelpShow();
}

/* The width of a text in the page's font. */
static int menuConfigTextWidth(const char *text) {
    int width = 0;

    for (; *text != 0; text++) {
        width += menuConfigGlyphWidth((unsigned char)*text);
    }
    return width;
}

/* A text as wide as room at most: without the words in brackets that explain a choice (the Selection window shows
 * them), then cut short with two dots. */
static void menuConfigFitText(char *text, int room) {
    char *bracket;
    int n;

    if (menuConfigTextWidth(text) <= room) {
        return;
    }
    bracket = strstr(text, " (");
    if (bracket != 0) {
        *bracket = 0;
    }
    if (menuConfigTextWidth(text) <= room) {
        return;
    }
    n = (int)strlen(text);
    while (n > 0 && menuConfigTextWidth(text) + menuConfigTextWidth("..") > room) {
        text[--n] = 0;
    }
    strcat(text, "..");
}

/* The rows of the tab and their texts, as the settings hold them now with the changes not yet in them. The cursor
 * stays on its option while that is a row. */
static void menuConfigTabRefresh(void) {
    ZcfgOption *at = menuConfigTabCursor < menuConfigTabCount ? menuConfigTabOptions[menuConfigTabCursor] : 0;
    int i;

    menuConfigTabCount =
        zsettings_page_rows(menuConfigRegistry(), menuConfigTab, menuConfigTabOptions, MENU_CONFIG_TAB_OPTIONS);
    for (i = 0; i < menuConfigTabCount; i++) {
        if (menuConfigTabOptions[i] == at) {
            menuConfigTabCursor = i;
            break;
        }
    }
    if (menuConfigTabCursor >= menuConfigTabCount) {
        menuConfigTabCursor = menuConfigTabCount > 0 ? menuConfigTabCount - 1 : 0;
    }
    /* The values in one column after the longest label, but never so far right that a short value has no room. */
    menuConfigTabValueX = 0xA4;
    for (i = 0; i < menuConfigTabCount; i++) {
        zsettings_page_label(menuConfigTabOptions[i], menuConfigTabLabel[i], MENU_CONFIG_TEXT);
        zsettings_page_value(menuConfigTabOptions[i], menuConfigTabValue[i], MENU_CONFIG_TEXT);
        if (menuConfigTextWidth(menuConfigTabLabel[i]) + 12 > menuConfigTabValueX) {
            menuConfigTabValueX = menuConfigTextWidth(menuConfigTabLabel[i]) + 12;
        }
    }
    /* The values keep some room: a label longer than that is cut short. A value longer than its room loses the
     * words in brackets that explain it, as the Selection window shows them. */
    if (menuConfigTabValueX > MENU_CONFIG_ROW_WIDTH - MENU_CONFIG_VALUE_ROOM) {
        menuConfigTabValueX = MENU_CONFIG_ROW_WIDTH - MENU_CONFIG_VALUE_ROOM;
    }
    for (i = 0; i < menuConfigTabCount; i++) {
        menuConfigFitText(menuConfigTabLabel[i], menuConfigTabValueX - 8);
        menuConfigFitText(menuConfigTabValue[i], MENU_CONFIG_ROW_WIDTH - menuConfigTabValueX);
    }
}

/* Each frame of a program tab: the rows as the settings are now, since a change waits for the program's turn to be
 * in them (zsettings_page_main_turn) and the overlay's settings page changes them as well. The help starts again only
 * for another option. */
static void menuConfigTabSync(void) {
    ZcfgOption *at = menuConfigTabCursor < menuConfigTabCount ? menuConfigTabOptions[menuConfigTabCursor] : 0;
    ZcfgOption *now;

    menuConfigTabRefresh();
    now = menuConfigTabCursor < menuConfigTabCount ? menuConfigTabOptions[menuConfigTabCursor] : 0;
    if (now != at || menuConfigTabCount <= 0) {
        menuConfigChoiceOpen = 0;
    }
    /* The help is laid out again for another option, or when the picture's shape changed the bar's width. */
    if (now != at || menuConfigHelpWiden != x2_frame_span_widening()) {
        menuConfigHelpSet();
    }
}

/* The text of the help bar on the options page: the game's own for its options, the help page of a program tab. */
static unsigned char *menuConfigMessageText(void) {
    if (menuConfigTab != 0) {
        return menuConfigHelpShown[menuConfigHelpBuffer];
    }
    return x2_menuMainTxdEntry(x2_menuConfigRowKindTable[menuConfigCursor[0].cursor] + 378);
}

/* Opens the tab: the game's options for 0, with their cursor. */
static void menuConfigTabOpen(int tab) {
    menuConfigTab = tab;
    menuConfigTabCursor = 0;
    menuConfigChoiceOpen = 0;
    if (tab == 0) {
        x2_menuLinkSetCurrent(menuConfigCursor);
        return;
    }
    x2_menuLinkSetCurrent(0);
    menuConfigTabRefresh();
    menuConfigHelpSet();
}

/* Opens the Selection window of the option under the cursor, at its present choice. */
static void menuConfigChoiceOpenAt(ZcfgOption *option) {
    int current = zsettings_page_current(option);
    int i;

    menuConfigChoiceCount = zsettings_page_choices(option, menuConfigChoiceValues, MENU_CONFIG_CHOICES);
    menuConfigChoiceCursor = 0;
    menuConfigChoiceWidth = 0x80;
    for (i = 0; i < menuConfigChoiceCount; i++) {
        const char *p;
        int width = 0x2C;

        zsettings_page_choice_text(option, menuConfigChoiceValues[i], menuConfigChoiceText[i], MENU_CONFIG_TEXT);
        for (p = menuConfigChoiceText[i]; *p != 0; p++) {
            width += menuConfigGlyphWidth((unsigned char)*p);
        }
        if (width > menuConfigChoiceWidth) {
            menuConfigChoiceWidth = width;
        }
        if (menuConfigChoiceValues[i] == current) {
            menuConfigChoiceCursor = i;
        }
    }
    menuConfigChoiceOpen = 1;
}

/* Moves a cursor of count rows one step, around the ends. */
static int menuConfigMove(int cursor, int count, int step) {
    if (count <= 0) {
        return 0;
    }
    return (cursor + step + count) % count;
}

/* One step of a program tab while the page runs. */
static void menuConfigTabStep(void) {
    unsigned int repeated = x2_PadData[0].directionRepeated;
    ZcfgOption *option;
    int step = 0;

    menuConfigTabSync();
    if (menuConfigChoiceOpen) {
        if (x2_padCrossPressedAlone()) {
            x2_seVoiceStartDefault(MENU_SE_BACK);
            menuConfigChoiceOpen = 0;
            return;
        }
        if (x2_padCirclePressedAlone()) {
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            zsettings_page_set(menuConfigTabOptions[menuConfigTabCursor], menuConfigChoiceValues[menuConfigChoiceCursor]);
            menuConfigChoiceOpen = 0;
            menuConfigTabRefresh();
            menuConfigHelpSet();
            return;
        }
        if ((repeated & PAD_UP) != 0) {
            step = -1;
        } else if ((repeated & PAD_DOWN) != 0) {
            step = 1;
        }
        if (step != 0 && menuConfigChoiceCount > 1) {
            x2_seVoiceStartDefault(MENU_SE_CURSOR);
            menuConfigChoiceCursor = menuConfigMove(menuConfigChoiceCursor, menuConfigChoiceCount, step);
        }
        return;
    }
    if (menuConfigTabCount <= 0) {
        return;
    }
    option = menuConfigTabOptions[menuConfigTabCursor];
    if ((repeated & PAD_UP) != 0) {
        step = -1;
    } else if ((repeated & PAD_DOWN) != 0) {
        step = 1;
    }
    if (step != 0) {
        if (menuConfigTabCount > 1) {
            x2_seVoiceStartDefault(MENU_SE_CURSOR);
            menuConfigTabCursor = menuConfigMove(menuConfigTabCursor, menuConfigTabCount, step);
            menuConfigHelpSet();
        }
        return;
    }
    if ((repeated & (PAD_LEFT | PAD_RIGHT)) != 0) {
        if (zsettings_page_step(option, (repeated & PAD_LEFT) != 0 ? -1 : 1)) {
            x2_seVoiceStartDefault(MENU_SE_CURSOR);
            menuConfigTabRefresh();
            menuConfigHelpSet();
        }
        return;
    }
    if (x2_padCirclePressedAlone()) {
        if (zcfg_type(option) == ZCFG_BOOL) {
            x2_seVoiceStartDefault(MENU_SE_CURSOR);
            zsettings_page_step(option, 1);
            menuConfigTabRefresh();
            menuConfigHelpSet();
        } else if (zsettings_page_choices(option, 0, 0) > 0) {
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            menuConfigChoiceOpenAt(option);
        }
        return;
    }
    if ((x2_PadData[0].directionPressed & PAD_R2) != 0 && menuConfigHelpPages > 1) {
        x2_seVoiceStartDefault(MENU_SE_CURSOR);
        menuConfigHelpPage = (menuConfigHelpPage + 1) % menuConfigHelpPages;
        menuConfigHelpShow();
    }
}

/* The bar of the page's labels with the tabs' names, the open one larger between the moving arrows, as the main
 * cards' draw names the parts of a page. */
static void menuConfigTabsDraw(int originY) {
    int i;
    int centerX;
    int width;
    int scaled;
    u8 *markup = x2_menuMainCardLabelMarkup;

    x2_frame_anchor_set(ZR_ANCHOR_SPAN);
    x2_menuDrawLabelBarFrame(originY + 57);
    x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
    x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_MENU_TEXT_INIT_MARKUP), 0);
    for (i = 0; i < ZSETTINGS_PAGE_TAB_COUNT; i++) {
        centerX = 612 * (i + 1) / (ZSETTINGS_PAGE_TAB_COUNT + 1) - 50;
        strcpy(x2_menuMainCardLabelBuffer + 2, zsettings_page_tab_name(i));
        width = x2_xglFontGetStringWidth(x2_menuMainCardLabelBuffer);
        if (i == menuConfigTab) {
            scaled = width * 13;
            markup[1] = markup[2] = 0x0D;
            markup[4] = 0x6D;
            markup[5] = 0x72;
            markup[6] = 0x7F;
            markup[10] = 0x0B;
            markup[11] = 0x20;
            markup[12] = 0x54;
            x2_textDrawSegment(0, 0, markup, 0);
            x2_textDrawSegment(centerX - (scaled >> 5), originY + 61, x2_menuMainCardLabelBuffer, 0);
            x2_menuDrawSelectArrows(centerX - (((scaled >> 4) + 16) >> 1), (scaled >> 4) + 16, originY);
        } else {
            scaled = width * 12;
            markup[1] = markup[2] = 12;
            markup[4] = 0x38;
            markup[5] = 0x37;
            markup[6] = 0x6A;
            markup[10] = 0;
            markup[11] = 1;
            markup[12] = 0x4E;
            x2_textDrawSegment(0, 0, markup, 0);
            x2_textDrawSegment(centerX - (scaled >> 5), originY + 62, x2_menuMainCardLabelBuffer, 0);
        }
    }
}

/* A program tab in the options window: one panel over the place of the game's two, its settings by pages of the
 * list with the page marks of the list windows, and the Selection window over the values when it is open. */
static void menuConfigDrawTab(int x, int y) {
    char title[48];
    int first = menuConfigTabCursor / MENU_CONFIG_TAB_ROWS * MENU_CONFIG_TAB_ROWS;
    int pages = (menuConfigTabCount + MENU_CONFIG_TAB_ROWS - 1) / MENU_CONFIG_TAB_ROWS;
    int rowY;
    int i;
    int choiceRows = 0;
    int choicePages = 0;
    int windowY = 0;
    int windowHeight = 0;

    x2_panelDrawNineSlice(x2_menuPanelFrame, x - 0x28, y, 0x15E, 0x104);
    snprintf(title, sizeof(title), "  %s", zsettings_page_tab_name(menuConfigTab));
    x2_menuDrawTitledFrame(x - 0x24, y + 5, 0x156, 0xFA, title);
    if (pages >= 2) {
        x2_menuDrawPageCells(x - 0x18, y + 0xDF, first / MENU_CONFIG_TAB_ROWS, pages, 8);
        x2_menuDrawCell(0x1C, x + 0xDA, y + 0xEA, 0x40);
        x2_textDrawDigits(x + 0x106, y + 0xEA, first / MENU_CONFIG_TAB_ROWS + 1, 2);
    }
    /* The Selection window, on the side of the row with more room in the window of the page, with as many choices
     * as fit there and page marks when they do not all fit. */
    if (menuConfigChoiceOpen) {
        int rowTop = y + 0x16 + (menuConfigTabCursor - first) * 0x14;
        int below = y + 0x104 - (rowTop + 0x12);
        int above = rowTop - 4 - y;
        int room = below >= above ? below : above;

        choiceRows = (room - 0x1C) / 0x14;
        if (choiceRows > MENU_CONFIG_CHOICE_ROWS) {
            choiceRows = MENU_CONFIG_CHOICE_ROWS;
        }
        if (choiceRows < menuConfigChoiceCount) {
            choiceRows = (room - 0x1C - 0x14) / 0x14;
            if (choiceRows > MENU_CONFIG_CHOICE_ROWS) {
                choiceRows = MENU_CONFIG_CHOICE_ROWS;
            }
        } else {
            choiceRows = menuConfigChoiceCount;
        }
        if (choiceRows < 1) {
            choiceRows = 1;
        }
        choicePages = (menuConfigChoiceCount + choiceRows - 1) / choiceRows;
        windowHeight = choiceRows * 0x14 + 0x1C + (choicePages >= 2 ? 0x14 : 0);
        windowY = below >= above ? rowTop + 0x12 : rowTop - 4 - windowHeight;
    }
    x2_textDrawSegment(0, 0, x2_msgStyleInit, 0);
    for (i = 0; i < MENU_CONFIG_TAB_ROWS && first + i < menuConfigTabCount; i++) {
        int selected = first + i == menuConfigTabCursor;

        rowY = y + 0x16 + i * 0x14;
        /* The panels let the text through: the rows the Selection window covers are not drawn under it. */
        if (menuConfigChoiceOpen && rowY + 0x10 > windowY && rowY < windowY + windowHeight) {
            continue;
        }
        x2_textDrawSegment(x - 0x10, rowY, menuConfigTabLabel[first + i], selected);
        if (!menuConfigChoiceOpen) {
            x2_textDrawSegment(x - 0x10 + menuConfigTabValueX, rowY, menuConfigTabValue[first + i], selected);
        }
    }
    if (!menuConfigChoiceOpen) {
        if (menuConfigTabCount > 0) {
            x2_menuPlaceCursor(x - 0x22, y + 0x16 + (menuConfigTabCursor - first) * 0x14, 0x152, 1);
            x2_menuDrawCursor();
        }
        return;
    }
    {
        int choiceFirst = menuConfigChoiceCursor / choiceRows * choiceRows;
        /* Over the values, inside the page's window while it fits. */
        int windowX = x + 0x74;

        if (windowX + menuConfigChoiceWidth > x - 0x28 + 0x15E) {
            windowX = x - 0x28 + 0x15E - menuConfigChoiceWidth;
        }
        x2_panelDrawNineSlice(x2_menuPanelFrame, windowX, windowY, menuConfigChoiceWidth, windowHeight);
        x2_menuDrawTitledFrame(windowX + 4, windowY + 5, menuConfigChoiceWidth - 8, windowHeight - 10,
                               x2_text(X2_TEXT_MAIN_MENU_SCENE_SELECTION));
        if (choicePages >= 2) {
            x2_menuDrawPageCells(windowX + 0x10, windowY + windowHeight - 0x22, choiceFirst / choiceRows, choicePages,
                                 8);
        }
        x2_textDrawSegment(0, 0, x2_msgStyleInit, 0);
        for (i = 0; i < choiceRows && choiceFirst + i < menuConfigChoiceCount; i++) {
            x2_textDrawSegment(windowX + 0x1C, windowY + 0x16 + i * 0x14, menuConfigChoiceText[choiceFirst + i],
                               choiceFirst + i == menuConfigChoiceCursor);
        }
        x2_menuPlaceCursor(windowX + 0xA, windowY + 0x16 + (menuConfigChoiceCursor - choiceFirst) * 0x14,
                           menuConfigChoiceWidth - 0x14, 1);
        x2_menuDrawCursor();
    }
}

/* The mark of a help of several pages at the right end of the help bar: the moving arrow of the parts of a page. */
static void menuConfigHelpMarkDraw(void) {
    if (menuConfigTab != 0 && menuConfigHelpPages > 1) {
        x2_menuDrawCell(0x165, 476 + ((x2_xglTickGet() & 0xF) >> 1), 414, 1);
    }
}

int x2_menuConfigSlotStep(ControlSlot *slot) {
    if (!(slot->flags & CONTROL_SLOT_FLAG_MARK)) {
        return 0;
    }
    switch (slot->state) {
    case CONTROL_STATE_IDLE:
        slot->state = CONTROL_STATE_RUNNING;
        /* PORT: the page opens on the game's options. */
        menuConfigTab = 0;
        menuConfigChoiceOpen = 0;
        break;
    case CONTROL_STATE_RUNNING:
        /* PORT: L1 and R1 change the tab (menuConfigTab), which runs on its own. */
        if (!menuConfigChoiceOpen && (x2_PadData[0].directionPressed & (PAD_L1 | PAD_R1)) != 0) {
            x2_seVoiceStartDefault(MENU_SE_CURSOR);
            menuConfigTabOpen(menuConfigMove(menuConfigTab, ZSETTINGS_PAGE_TAB_COUNT,
                                             (x2_PadData[0].directionPressed & PAD_L1) != 0 ? -1 : 1));
            return 0;
        }
        if (menuConfigChoiceOpen) {
            menuConfigTabStep();
            return 0;
        }
        if (x2_padCrossPressedAlone() && menuConfigFromTitle) {
            /* PORT: the page opened from the title closes back to it. */
            x2_seVoiceStartDefault(MENU_SE_BACK);
            menuConfigTitleDone = 1;
            return 0;
        }
        if (menuConfigTab != 0 && !x2_padCrossPressedAlone()) {
            menuConfigTabStep();
            return 0;
        }
        if (x2_padCrossPressedAlone()) {
            x2_seVoiceStartDefault(MENU_SE_BACK);
            x2_xglCdBufferRewind();
            x2_menuSkillModelTailLoad();
            x2_menuFocusRootSlot();
            return 0;
        }
        if ((x2_PadData[0].directionPressed & (PAD_LEFT | PAD_RIGHT)) != 0) {
            int optionIndex = menuConfigCursor[0].cursor;
            switch (x2_menuConfigRowKindTable[optionIndex]) {
            case 0:
                x2_seVoiceStartDefault(MENU_SE_CURSOR);
                x2_SaveData.cursor_memory ^= 1;
                x2_menuCursorMemory = x2_SaveData.cursor_memory;
                break;
            case 1:
                x2_seVoiceStartDefault(MENU_SE_CURSOR);
                x2_SaveData.cursor_memory_alt ^= 1;
                x2_menuCursorMemoryAlt = x2_SaveData.cursor_memory_alt;
                break;
            case 2:
                x2_seVoiceStartDefault(MENU_SE_CURSOR);
                /* PORT: omits Dolby Pro Logic II (PS2-only); switches between Mono (0) and Stereo (1). */
                x2_SaveData.soundMode = x2_SaveData.soundMode == 0 ? 1 : 0;
                x2_soundStereoSet(x2_SaveData.soundMode > 0);
                break;
            case 3:
                x2_seVoiceStartDefault(MENU_SE_CURSOR);
                x2_SaveData.actuatorMode ^= 1;
                x2_PadData[1].actuatorMode = x2_SaveData.actuatorMode;
                x2_PadData[0].actuatorMode = x2_SaveData.actuatorMode;
                if (!x2_SaveData.actuatorMode) {
                    x2_Vibration_Set_Weak(15);
                    x2_Vibration_Set_Strong(200, 60, 30);
                } else {
                    x2_Vibration_Stop();
                }
                break;
            case 4: {
                signed char captionValues[2] = {0, x2_release_is_japanese() ? 1 : 2};
                int tableIndex;
                for (tableIndex = 0; tableIndex < 2; tableIndex++) {
                    if (captionValues[tableIndex] != x2_SaveData.caption_all) {
                        continue;
                    }
                    tableIndex = (x2_PadData[0].directionPressed & PAD_LEFT) != 0 ? tableIndex - 1 : tableIndex + 1;
                    tableIndex += 2;
                    tableIndex %= 2;
                    x2_SaveData.caption_all = captionValues[tableIndex];
                    tableIndex = -1;
                    break;
                }
                if (tableIndex == 2) {
                    x2_SaveData.caption_all = 0;
                }
                x2_seVoiceStartDefault(MENU_SE_CURSOR);
                break;
            }
            }
            /* PORT: the options are settings of the program (x2_options.h). */
            x2_saveDataStoreOptions();
            return 0;
        }
        if (x2_padCirclePressedAlone() == 0) {
            return 0;
        }
        switch (x2_menuConfigRowKindTable[menuConfigCursor[0].cursor]) {
        case 6:
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            x2_saveDataSetDefaults();
            x2_PadData[1].actuatorMode = x2_SaveData.actuatorMode;
            x2_PadData[0].actuatorMode = x2_SaveData.actuatorMode;
            x2_soundStereoSet(x2_SaveData.soundMode != 0);
            x2_tyaSetDisplayOffset(x2_SaveData.displayOffsetX, x2_SaveData.displayOffsetY);
            x2_menuCursorMemory = x2_SaveData.cursor_memory;
            x2_menuCursorMemoryAlt = x2_SaveData.cursor_memory_alt;
            /* PORT: the defaults become the settings of the program (x2_options.h). */
            x2_saveDataStoreOptions();
            break;
        case 8:
            slot->state = CONTROL_STATE_WAIT;
            x2_menuLinkSetCurrent(0);
            x2_seVoiceStartDefault(0x01000006);
            break;
        }
        return 0;
    case CONTROL_STATE_WAIT:
        if (x2_padCirclePressedAlone() != 0 || x2_padCrossPressedAlone() != 0) {
            slot->state = CONTROL_STATE_RUNNING;
            x2_menuLinkSetCurrent(menuConfigCursor);
            x2_seVoiceStartDefault(MENU_SE_BACK);
            x2_menuPlaceCursor(0, 0, 0, 0);
        }
        return 0;
    }
    return 0;
}

/* PORT: the options page opened from the title (title.c): the page of the main menu alone, over the menus' backdrop,
 * as the setup screen of a new game shows its options (configScreenRun). Cross closes it. */
static ControlSlot menuConfigTitleSlot;

static void menuConfigTitleDraw(void) {
    x2_fontObjResetAndBuild();
    x2_frame_anchor_set(ZR_ANCHOR_SPAN);
    x2_menuDrawScrollFrame(4);
    x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
    menuConfigTabsDraw(0);
    x2_menuDrawConfigPage(&menuConfigTitleSlot);
    x2_frame_anchor_set(ZR_ANCHOR_LEFT);
    x2_msgRangeDrawRevealed(menuMessageRangeState, 24, 392);
    x2_frame_anchor_set(ZR_ANCHOR_RIGHT);
    menuConfigHelpMarkDraw();
    x2_frame_anchor_set(ZR_ANCHOR_CENTRE);
    x2_xglFontFlush();
}

void x2_menuConfigTitleRun(void) {
    int countdown;
    unsigned char *text;
    signed char vsyncInterval;

    x2_gameWork.control |= 0x04000000;
    x2_ClearEnv.value.color_r = 0;
    x2_ClearEnv.value.color_g = 0;
    x2_ClearEnv.value.color_b = 0;
    x2_ClearEnv.value.color_a = 0;
    x2_xglRenderClearFrame();
    x2_xglCdArenaOpen(x2_GameResourceArea(), 0x200000);
    x2_xglCdBufferAlloc(0x140000);
    x2_fontObjLoadTexture(0);
    x2_fontObjLoadTexture(3);
    x2_bgLayerLoadAll();
    x2_xglCdWaitIdle();
    x2_fontObjLoadTexture(2);
    x2_bgLayerCameraSetup();
    /* The page runs as it does in the menu: a logic frame of two fields, not the 60 Hz mode of the setup screen
     * (configScreenRun) that this start is modelled on. The title's own rate comes back after it. */
    vsyncInterval = x2_xglRenderVSyncInterval;
    x2_xglRenderVSyncInterval = 2;
    while (x2_xglCdServiceIfPending() != 0) {
        x2_pxyRequestOverlayPass();
        x2_XenoActorSetFlagAll(2);
        x2_bgLayerClearFlags(0);
        x2_bgLayerClearFlags(1);
        x2_bgLayerClearFlags(2);
        x2_XenoActorDoit();
        x2_XenoActorDisp();
        x2_xglTickAdvance();
        x2_xglSleep();
    }

    /* The options as the settings hold them, in the save data the page shows and changes. */
    x2_padApplySaveSettings();
    x2_menuCursorMemory = x2_SaveData.cursor_memory;
    x2_menuCursorMemoryAlt = x2_SaveData.cursor_memory_alt;
    menuConfigFromTitle = 1;
    menuConfigTitleDone = 0;
    x2_cursorBufferSetOrInit(menuConfigCursor, 7, 8, 0);
    memset(&menuConfigTitleSlot, 0, sizeof(menuConfigTitleSlot));
    menuConfigTitleSlot.step = x2_menuConfigSlotStep;
    menuConfigTitleSlot.callback = x2_menuDrawConfigPage;
    menuConfigTitleSlot.link = menuConfigCursor;
    menuConfigTitleSlot.flags = CONTROL_SLOT_FLAG_MARK;
    x2_menuPlaceCursor(0, 0, 0, 0);
    x2_menuLinkSetCurrent(menuConfigCursor);
    x2_menuResetState(menuMessageRangeState);
    x2_xglPadSetRepeat(0, 0xF00C, 6, 2);
    for (;;) {
        if (!x2_StepLoopFrameBegin()) {
            x2_StepLoopDrawRun(menuConfigTitleDraw);
            continue;
        }
        if (((x2_PadData[0].directionPressed & PAD_START) != 0 &&
             (x2_PadData[0].held & PAD_SOFT_RESET_HELD) == PAD_SOFT_RESET_HELD) ||
            (x2_gameWork.control & CONTROL_SOFT_RESET) != 0) {
            x2_gameWork.control |= CONTROL_SOFT_RESET;
            break;
        }
        if (menuConfigTitleDone) {
            break;
        }
        /* The cursor of the current list moves as the menu's loop moves it (menuSceneRunLoop). */
        if (x2_menuCurrentLink != 0) {
            if ((x2_PadData[0].directionRepeated & PAD_UP) != 0) {
                x2_cursorBufferMoveBy(x2_menuCurrentLink, -1);
            }
            if ((x2_PadData[0].directionRepeated & PAD_DOWN) != 0) {
                x2_cursorBufferMoveBy(x2_menuCurrentLink, 1);
            }
        }
        x2_menuConfigSlotStep(&menuConfigTitleSlot);
        text = menuConfigMessageText();
        if (menuConfigTitleSlot.state != CONTROL_STATE_WAIT && menuMessageRangeState[0].text != text) {
            x2_msgRangeSetText(menuMessageRangeState, text);
        }
        x2_XenoActorSetFlagAll(2);
        x2_bgLayerClearAllFlags();
        x2_xglCallbackQueueAdd(menuConfigTitleDraw);
        x2_XenoActorDoit();
        x2_XenoActorDisp();
        x2_xglTickAdvance();
        x2_StepLoopShownForPicture();
        x2_StepLoopFrameEnd();
    }
    x2_StepLoopLeave();
    menuConfigFromTitle = 0;
    menuConfigTab = 0;
    x2_menuLinkSetCurrent(0);
    x2_bgLayerResetState();
    x2_bgLayerRelease();
    x2_xglCdBufferClear();
    x2_xglCdArenaClose();
    if ((x2_gameWork.control & 0x10000000) == 0) {
        x2_grCopyFrame(x2_sRender.vram.work_buffer_base, x2_sRender.draw_buffer_base);
        countdown = 15;
        do {
            x2_grDarkenFrameBegin();
            countdown = countdown - 1;
            x2_grFillFrame();
            x2_grCopyFrame(x2_sRender.display_buffer_base, x2_sRender.vram.work_buffer_base);
            x2_xglTickAdvance();
            x2_StepLoopFrameEnd();
        } while (countdown >= 0);
        x2_grDarkenLoopFinish();
        x2_xglTickAdvance();
        x2_xglSleep();
        x2_xglTickAdvance();
        x2_xglSleep();
        x2_xglSleep();
        x2_fadeReset();
        x2_fadeStartIn(30);
    }
    x2_gameWork.control &= 0xFBFFFFFF;
    x2_xglPadSetRepeat(0, PAD_L1 | PAD_R1 | PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT, 8, 1);
    x2_xglRenderVSyncInterval = vsyncInterval;
}

extern unsigned char x2_menuParagraphBreakText[];
extern unsigned char x2_menuNewlineIndentText[];

int x2_menuMapChoiceStep(ControlSlot *slot) {
    int slotState;
    int changed;

    changed = 0;
    if ((slot->flags & CONTROL_SLOT_FLAG_MARK) == 0) {
        return 0;
    }
    slotState = (u8)slot->state;
    switch (slotState) {
    case CONTROL_STATE_IDLE: slot->state = CONTROL_STATE_RUNNING; break;
    case CONTROL_STATE_CHOICE:
        if (x2_menuChoiceOpenFlag != 0) {
            if (x2_choiceGetResult() == 2) {
                x2_menuChoiceOpenFlag = 0;
                slot->state = CONTROL_STATE_RUNNING;
            } else {
                int choice;
                choice = x2_choiceGetResult();
                x2_menuChoiceOpenFlag = 0;
                x2_menuMapChoice = choice;
                slot->state = CONTROL_STATE_CHOICE_APPLY;
            }
        } else {
            x2_choiceInit(x2_menuMainTxdEntry(slot->link->cursor + 0x1D6), x2_menuCopilotModeFlag);
            x2_msgBufferAppend(x2_menuParagraphBreakText);
            x2_msgBufferAppend(x2_menuMainTxdEntry(0x1EA));
            x2_choiceSetFirstOptionText(x2_menuMainTxdEntry(0x1EB));
            x2_choiceSetSecondOptionText(x2_menuMainTxdEntry(0x1EC));
            x2_menuChoiceOpenFlag = 1;
        }
        break;
    case CONTROL_STATE_CHOICE_APPLY:
        if (x2_menuChoiceOpenFlag != 0) {
            if (x2_choiceGetResult() == 0) {
                x2_menuChoiceAction = 1;
                changed = 1;
            } else {
                x2_menuChoiceOpenFlag = 0;
                slot->state = CONTROL_STATE_RUNNING;
            }
        } else {
            x2_choiceInit(x2_menuMainTxdEntry(slot->link->cursor + 0x1D6), 0);
            x2_msgBufferAppend(x2_menuNewlineText);
            x2_msgBufferAppend(x2_menuMainTxdEntry(x2_menuMapChoice + 0x1EF));
            x2_msgBufferAppend(x2_menuNewlineIndentText);
            x2_choiceSetFirstOptionText(x2_menuMainTxdEntry(0x1EE - x2_menuMapChoice));
            x2_choiceSetSecondOptionText(x2_menuMainTxdEntry(0x1C3));
            x2_choiceSetRow(0xF0);
            x2_menuChoiceOpenFlag = 1;
        }
        break;
    case CONTROL_STATE_RUNNING:
        if (x2_padCrossPressedAlone() != 0) {
            x2_seVoiceStartDefault(MENU_SE_BACK);
            x2_xglCdBufferRewind();
            x2_menuSkillModelTailLoad();
            x2_menuFocusRootSlot();
        } else if (x2_padCirclePressedAlone() != 0 && slot->flag == 0) {
            int kind;
            x2_seVoiceStartDefault(MENU_SE_CONFIRM);
            kind = slot->link->cursor;
            if (x2_menuMapChoiceDefaultTable[kind] == 2) {
                slot->state = CONTROL_STATE_CHOICE;
            } else {
                x2_menuMapChoice = x2_menuMapChoiceDefaultTable[kind];
                slot->state = CONTROL_STATE_CHOICE_APPLY;
            }
        }
        break;
    }
    return changed;
}

/* Runs while flags bit 0 is set; state is a countdown that is reset to 3 when it reads zero. */
int x2_menuPartyChoiceStep(ControlSlot *slot) {
    if ((slot->flags & 1) == 0) {
        return 0;
    }
    if (slot->state == 0) {
        slot->state = 3;
        return 0;
    }
    if (x2_PadData[0].directionRepeated & PAD_UP) {
        x2_menuNavigate(&mainMenuBlock, 0);
    }
    if (x2_PadData[0].directionRepeated & PAD_RIGHT) {
        x2_menuNavigate(&mainMenuBlock, 1);
    }
    if (x2_PadData[0].directionRepeated & PAD_DOWN) {
        x2_menuNavigate(&mainMenuBlock, 2);
    }
    if (x2_PadData[0].directionRepeated & PAD_LEFT) {
        x2_menuNavigate(&mainMenuBlock, 3);
    }
    if (x2_padCrossPressedAlone() != 0) {
        x2_menuFocusRootSlot();
        x2_seVoiceStartDefault(MENU_SE_CANCEL);
        return 0;
    }
    if (x2_padCirclePressedAlone() != 0) {
        unsigned int cursor;
        unsigned int value;

        cursor = mainCommandCursors[0].cursor;
        value = (unsigned int)mainMenuBlock.cursor;
        x2_menuPendingSelection = value;
        x2_menuSceneSetState(cursor + 1);
        return 0;
    }
    if (x2_PadData[0].directionPressed & PAD_START) {
        x2_menuAdvanceSlotCursor();
    }
    return 0;
}

void x2_menuSceneCameraSetup(void);
void x2_menuSelectionRingDraw(int mode);

/* PORT: a frame of the enter wait without the start of a logic frame: the rings and the backdrop's layers as the
 * logic frame left them. */
static void menuSceneEnterDrawRun(void) {
    x2_StepLoopDrawRunBegin();
    x2_menuSelectionRingDraw(0);
    x2_XenoActorDrawAgainBegin();
    x2_XenoActorDisp();
    x2_StepLoopDrawRunEnd();
}

/* Scene start: waits until the three background layers are ready and CD reads are idle, sets the camera and the GS
 * clear colour, then plays every control entry once (menuSkillModelLoadOnce 0..10). */
void x2_menuSceneEnter(void) {
    do {
        /* The original waited for the vertical blank here first; the frame is paced by xglSleep.
         * PORT: the darkening steps are shown on their way between two logic frames. */
        x2_grDarkenFrameBegin();
        x2_grFillFrame();
        x2_grCopyFrame(x2_sRender.display_buffer_base, x2_sRender.vram.work_buffer_base);
        x2_xglTickAdvance();
        x2_StepLoopFrameEnd();
    } while (!(x2_bgLayerReady(0) && x2_bgLayerReady(1) && x2_bgLayerReady(2)));
    x2_grDarkenLoopFinish();

    x2_menuSceneCameraSetup();
    x2_bgLayerCameraSetup();
    x2_ClearEnv.value.color_r = 0;
    x2_ClearEnv.value.color_g = 0;
    x2_ClearEnv.value.color_b = 0;
    x2_ClearEnv.value.color_a = 0;
    x2_xglRenderClearFrame();
    /* PORT: a loop of pieces: the frames without the start of a logic frame draw the rings and the backdrop's
     * layers again (main/step_loop.h); the frame that holds the start of the logic frame after the reads goes on
     * with the menu. */
    for (;;) {
        if (!x2_StepLoopFrameBegin()) {
            menuSceneEnterDrawRun();
            continue;
        }
        if (x2_xglCdServiceIfPending() == 0) {
            break;
        }
        x2_pxyRequestOverlayPass();
        x2_XenoActorSetFlagAll(2);
        x2_bgLayerClearFlags(0);
        x2_bgLayerClearFlags(1);
        x2_bgLayerClearFlags(2);
        x2_menuSelectionRingDraw(0);
        x2_XenoActorDoit();
        x2_XenoActorDisp();
        x2_xglTickAdvance();
        x2_StepLoopFrameEnd();
    }
    x2_xglCdWaitIdle();
    x2_menuSkillModelLoadOnce(0);
    x2_menuSkillModelLoadOnce(1);
    x2_menuSkillModelLoadOnce(2);
    x2_menuSkillModelLoadOnce(3);
    x2_menuSkillModelLoadOnce(4);
    x2_menuSkillModelLoadOnce(5);
    x2_menuSkillModelLoadOnce(6);
    x2_menuSkillModelLoadOnce(7);
    x2_menuSkillModelLoadOnce(8);
    x2_menuSkillModelLoadOnce(9);
    x2_menuSkillModelLoadOnce(10);
}

/* Resets the pad repeat, releases the scene assets, then copies the first control slot's state into menuSavedSlotState
 * and clears menuKeyCheckPending. */
void x2_menuSceneExit(void) {
    unsigned char firstSlotState;

    x2_xglPadSetRepeat(0, PAD_UP | PAD_RIGHT | PAD_DOWN | PAD_LEFT | PAD_L1 | PAD_R1, 8, 1);
    x2_ptRefresh();
    x2_menuSceneUnloadAssets();
    x2_bgLayerRelease();
    x2_Vibration_Stop();
    firstSlotState = menuSlots[0].state;
    x2_menuKeyCheckPending = 0;
    menuSavedSlotState = firstSlotState;
}

/*
 * PORT: the menu between two logic frames (main/step_loop.h). The draws of the rings and of the pages change state as
 * they draw (the eases of the panels and cursors, the reveal of the help text, the turns of the rings): the logic
 * frame's picture runs them for real with the values that the picture shows in, the code that decides reading the
 * logic frame's values, and the draw runs between logic frames draw with them again and change nothing
 * (x2_StepDrawRun).
 */
/* A frame of the menu without the start of a logic frame: the menu's draws as the logic frame left them: the skill
 * board's rings, the pages and the backdrop's layers from the copies that the logic frame's draw of them kept. */
static void menuSceneDrawRun(void) {
    x2_StepLoopDrawRunBegin();
    x2_menuSelectionRingDraw(x2_menuTutorialToggleFlags & 1);
    if ((x2_gameWork.control & 0x10000000) == 0) {
        x2_xglCallbackQueueAdd(x2_menuSceneDraw);
        x2_XenoActorDrawAgainBegin();
        x2_XenoActorDisp();
    }
    x2_StepLoopDrawRunEnd();
}

/* Scene loop: steps the control slots and the menu each frame until a result is set (1 leaves, 2 and 3 reload a
 * sub-scene), then runs menuSceneExit. */
int x2_menuSceneRunLoop(void) {
    int opening;
    int sceneResult = 0;
    int i;
    int decrement;
    int remaining;
    int stepResult;
    ControlSlot *slot;
    PadRecord *padPort0;
    PadRecord *padNow;
    XglRenderState *renderBases;

    opening = 1;
    if (x2_ptState.counts[0] == 0) {
        return 0;
    }
    if (x2_ptState.splitMode == 0) {
        if (x2_ptState.counts[1] == 0) {
            return 0;
        }
        x2_menuCopilotModeFlag = 0;
    } else {
        if (x2_ptState.counts[2] == 0) {
            return 0;
        }
        x2_menuCopilotModeFlag = 1;
    }
    x2_XenoActorDoit();
    x2_XenoActorDisp();
    /* PORT: the picture that the menu takes shows the field's whole logic frame. */
    x2_pxyFrameSettingsKeep();
    x2_xglSleepFinish(x2_GameFieldDrawAgain);
    {
        XglRenderState *frame = &x2_sRender;

        x2_grCopyFrame(frame->vram.work_buffer_base, frame->draw_buffer_base);
    }
    /* PORT: capture the clean field frame before the menu draws so the Save card can open the save screen
     * directly from black without flashing the field back on screen. Skip when Save Anywhere is off. */
    if (x2_save_anywhere_on()) {
        x2_savePreCaptureFieldThumbnail();
    }
    x2_pxySkipOverlayDraw();
    x2_gameWork.control |= 0x04000000;
    padPort0 = x2_PadData;
    x2_seVoiceStartDefault(0x02000001);
    x2_menuSceneInit();
    x2_menuSceneEnter();

    for (;;) {
        /* PORT: a frame without the start of a logic frame draws the menu again (main/step_loop.h). */
        if (!x2_StepLoopFrameBegin()) {
            menuSceneDrawRun();
            continue;
        }
        if (x2_menuTutorialActive == 0 && (padPort0->directionState & 0x10F00F) == 0x100000) {
            if (x2_menuCopilotModeFlag != 0 && x2_menuCurrentSlot == 6) {
                if (x2_ptAllCopilotsAssigned() != 0) {
                    sceneResult = 1;
                } else {
                    x2_menuCountdownStart();
                }
            } else {
                sceneResult = 1;
            }
        }
        padNow = x2_PadData;
        if (((padNow->directionPressed & PAD_START) != 0 && (padNow->held & PAD_SOFT_RESET_HELD) == 0x10F) ||
            (x2_gameWork.control & 0x10000000) != 0) {
            sceneResult = 1;
            x2_gameWork.control |= 0x10000000;
        }

        if (sceneResult != 0) {
            if (sceneResult == 1) {
                goto finish; /* goto kept: a break here changes the loop rotation and the register allocation of the
                                loop */
            }
            switch (sceneResult) {
            case 2:
                x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                x2_xglCdBufferRewind();
                x2_fontObjLoadTexture(4);
                x2_fontObjLoadTexture(5);
                x2_yg2PathRun();
                x2_menuSkillModelTailLoad();
                x2_selectionRingOpacity = 0;
                x2_menuSlotSetDirection(menuSlots, 1, 128);
                x2_menuSlotSetDirection(&menuSlots[7], 1, 128);
                break;
            case 3:
                x2_seVoiceStartDefault(MENU_SE_CONFIRM);
                x2_xglCdBufferRewind();
                x2_fontObjLoadTexture(6);
                x2_ysegfRunMenu();
                x2_menuSkillModelTailLoad();
                x2_selectionRingOpacity = 0;
                x2_menuSlotSetDirection(menuSlots, 1, 128);
                x2_menuSlotSetDirection(&menuSlots[7], 1, 128);
                break;
            }
            x2_menuSceneCameraSetup();
            sceneResult = 0;
        }

        if ((x2_menuSceneFlags & 2) != 0) {
            if (x2_menuPreviousCardCursor != mainCommandCursors[0].cursor) {
                if (x2_menuCursorMemoryAlt == 0) {
                    x2_menuPendingSelection = -1;
                }
                x2_menuSceneSetState(mainCommandCursors[0].cursor + 1);
            } else if (x2_menuCurrentLink != 0) {
                x2_menuCurrentLink->mode_flags |= 1;
            }
            x2_menuSceneFlags &= ~2;
            x2_menuSceneFlags |= 4;
        } else if (x2_menuTutorialActive == 0) {
            if (x2_menuCurrentSlot > 0) {
                if (x2_menuCurrentSlot < 8 && (padPort0->directionRepeated & 3) != 0 && x2_ptGetMenuMember() != 0 &&
                    x2_countdownActive == 0 && x2_menuChoiceOpenFlag == 0) {
                    if (x2_menuCopilotModeFlag != 0 && x2_menuCurrentSlot == 6 && x2_ptAllCopilotsAssigned() == 0) {
                        x2_menuCountdownStart();
                    } else {
                        x2_menuPreviousCardCursor = mainCommandCursors[0].cursor;
                        if ((padPort0->directionRepeated & 1) != 0) {
                            x2_cursorBufferMoveBy(mainCommandCursors, -1);
                        } else {
                            x2_cursorBufferMoveBy(mainCommandCursors, 1);
                        }
                        if (x2_menuCurrentLink != 0) {
                            x2_menuCurrentLink->mode_flags &= ~1;
                        }
                        x2_menuSceneFlags |= 2;
                    }
                }
            }
        }

        for (i = 0; i < 11; i++) {
            if (menuSlots[i].value != 0) {
                /* PORT: the page's fade or slide is shown on its way between two logic frames, and the
                 * page as it was until the picture of the logic frame that ends it (main/step_loop.h). */
                const unsigned short valueBefore = menuSlots[i].value;
                const u8 flagBefore = menuSlots[i].flag;
                const u8 flagsBefore = menuSlots[i].flags;

                if (opening != 0) {
                    decrement = 32;
                } else if (x2_menuCursorMemoryAlt != 0) {
                    decrement = 128;
                } else if (menuSlots[i].flag == 1 || menuSlots[i].flag == 2) {
                    decrement = 12;
                } else {
                    decrement = 8;
                }
                remaining = menuSlots[i].value - decrement;
                if (remaining > 0) {
                    menuSlots[i].value = remaining;
                } else {
                    menuSlots[i].value = 0;
                }
                if (menuSlots[i].value == 0) {
                    /* Kinds 1 and 2 keep their own empty case: the original
                       case tree tests "< 1" first, which combine later turns
                       into the beqz on zero. */
                    switch (menuSlots[i].flag) {
                    case 1:
                    case 2: break;
                    case 3:
                    case 4: menuSlots[i].flags &= ~CONTROL_SLOT_FLAG_ACTIVE; break;
                    }
                    menuSlots[i].flag = 0;
                    opening = 0;
                }
                x2_StepShownMoved(&menuSlots[i].value, X2_STEP_SHOWN_USHORT, &valueBefore);
                x2_StepShownMoved(&menuSlots[i].flag, X2_STEP_SHOWN_BYTE_HELD, &flagBefore);
                x2_StepShownMoved(&menuSlots[i].flags, X2_STEP_SHOWN_BYTE_HELD, &flagsBefore);
            }
        }

        if (x2_countdownActive != 0) {
            if (x2_countdownTick() == 0) {
                if (x2_countdownActive == 3) {
                    x2_countdownInit(x2_menuMainTxdEntry(skillBoardCursorTable[0].cursor + 54), 300);
                    x2_msgBufferAppend(" ");
                    x2_msgBufferAppend(x2_menuMainTxdEntry(skillBoardCursorTable[1].cursor + 58));
                    x2_msgBufferAppend(" ");
                    x2_msgBufferAppend(x2_menuMainTxdEntry(71));
                    x2_msgBufferAppend(x2_menuNewlineText);
                    x2_msgBufferAppend(x2_menuMainTxdEntry(skillBoardCursorTable[0].cursor + 55));
                    x2_msgBufferAppend(" ");
                    x2_msgBufferAppend(x2_menuMainTxdEntry(72));
                    x2_countdownActive = 4;
                } else {
                    x2_countdownActive = 0;
                }
            }
        } else if (x2_menuChoiceOpenFlag == 1) {
            if (x2_choiceUpdate() != 0) {
                x2_menuChoiceOpenFlag = 2;
            }
        } else {
            if (x2_menuTutorialActive != 0) {
                x2_menuTutorialStep();
                if ((padPort0->directionPressed & 0x10) != 0) {
                    x2_menuTutorialRestoreState();
                }
            } else {
                if ((x2_menuSceneFlags & 1) != 0) {
                    ControlSlot *activeSlot = &menuSlots[x2_menuCurrentSlot];
                    if (activeSlot->flag == 0 && (padPort0->directionRepeated & 0xc) != 0) {
                        if ((padPort0->directionRepeated & 4) != 0) {
                            x2_menuMoveCursor(&mainMenuBlock, -1);
                        } else {
                            x2_menuMoveCursor(&mainMenuBlock, 1);
                        }
                        x2_menuRebuildCursorBuffers();
                    }
                }
                if (x2_menuCurrentLink != 0) {
                    PadRecord *cursorPad = x2_PadData;

                    if ((cursorPad->directionRepeated & PAD_UP) != 0) {
                        x2_cursorBufferMoveBy(x2_menuCurrentLink, -1);
                    }
                    if ((cursorPad->directionRepeated & PAD_DOWN) != 0) {
                        x2_cursorBufferMoveBy(x2_menuCurrentLink, 1);
                    }
                }
            }

            for (i = 0; i < 11; i++) {
                ControlStep step = menuSlots[i].step;
                if (step != 0 && (x2_menuSceneFlags & 6) == 0 && x2_menuTutorialActive == 0) {
                    slot = &menuSlots[i];
                    stepResult = step(slot);
                    if (stepResult != 0) {
                        sceneResult = stepResult;
                    }
                }
            }
        }

        if ((x2_menuSceneFlags & 4) != 0) {
            x2_menuSceneFlags &= ~4;
        }
        x2_fontTrackEase(equipPanelTrack);
        x2_menuMessageTextUpdate();
        x2_menuDrawObject(&mainMenuBlock);
        x2_menuDrawObject(&itemMenuBlock);
        x2_pxyRequestOverlayPass();
        x2_XenoActorSetFlagAll(2);
        x2_bgLayerClearAllFlags();
        if (x2_StepShownNoting()) {
            /* PORT: the rings' draw runs for real with the values that the picture shows in (main/step_loop.h). */
            x2_StepShownPut(x2_StepShown);
        }
        x2_menuSelectionRingDraw(x2_menuTutorialToggleFlags & 1);
        if ((x2_gameWork.control & 0x10000000) == 0) {
            x2_xglCallbackQueueAdd(x2_menuSceneDraw);
            x2_XenoActorDoit();
            x2_XenoActorDisp();
        }
        x2_xglTickAdvance();
        if ((x2_gameWork.control & 0x10000000) == 0) {
            /* PORT: the pages' draws run in the render step with the values that the picture shows in, and decide
             * by the logic frame's (main/step_loop.h). */
            x2_StepLoopShownForPicture();
        }
        x2_StepLoopFrameEnd();
    }

finish:
    x2_StepLoopLeave();
    x2_menuSceneExit();
    if ((x2_gameWork.control & 0x10000000) == 0) {
        if (x2_menuChoiceAction == 0 && x2_menuSaveChosen == 0) {
            x2_seVoiceStartDefault(MENU_SE_CANCEL);
        }
        renderBases = &x2_sRender;
        x2_grCopyFrame(renderBases->vram.work_buffer_base, renderBases->draw_buffer_base);
        for (i = 15; i >= 0; i--) {
            /* Re-taken every step: the original copies the loop-invariant
               address into its own register. */
            XglRenderState *frame = &x2_sRender;

            /* The original waited for the vertical blank here first; the frame is paced by xglSleep.
             * PORT: the darkening steps are shown on their way between two logic frames. */
            x2_grDarkenFrameBegin();
            x2_grFillFrame();
            x2_grCopyFrame(frame->display_buffer_base, frame->vram.work_buffer_base);
            x2_xglTickAdvance();
            x2_StepLoopFrameEnd();
        }
        x2_grDarkenLoopFinish();
        x2_xglTickAdvance();
        x2_xglSleep();
        x2_xglTickAdvance();
        x2_xglSleep();
        x2_ptRefreshCurrent();
        x2_xglSleep();
        if (x2_menuChoiceAction == 1) {
            x2_uwamonoAttachCurrent(mapChoiceCursor[0].cursor, x2_menuMapChoice);
        } else if (x2_menuChoiceAction == 2) {
            x2_uwamonoDetachCurrent();
        } else {
            x2_fadeReset();
            if (x2_menuSaveChosen == 0) {
                x2_fadeStartIn(30);
            }
        }
    } else {
        x2_menuSaveChosen = 0;
    }
    if (x2_menuSaveChosen == 0) {
        x2_saveDiscardPreCapture();
    }
    x2_gameWork.control &= ~0x04000000;
    return 0;
}

/* Sets menuKeyCheckPending when the first state object's key is -1, then runs the scene loop menuSceneRunLoop. */
void x2_menuSceneRunKeyCheck(void) {
    if (x2_ptState.progress->mapId == -1) {
        x2_menuKeyCheckPending = 1;
    }
    x2_menuSceneRunLoop();
}

/* Runs the scene loop menuSceneRunLoop inside the split that ptEnterSplit opens (roster compaction), unless
 * ptState.splitMode is 1. */
int x2_menuSceneRunSplit(void) {
    int result;

    if (x2_ptState.splitMode == 1) {
        result = x2_menuSceneRunLoop();
    } else {
        x2_ptEnterSplit();
        result = x2_menuSceneRunLoop();
        x2_ptLeaveSplit();
    }
    return result;
}

/* Strings read by the menu draw and message code (.sdata 0x0069D548..0x0069D580); defined after the functions so their
 * code keeps the extern form. */
u8 x2_extraTitleText[8] = X2_TEXT_ARRAY(X2_TEXT_MAIN_EXTRA_TITLE_TEXT);
u8 x2_menuNewlineText[8] = "\n";
u8 x2_fiveDigitNumberFormat[8] = "%5d";
int x2_partyFormationSourceIndex = 0;
u8 x2_menuParagraphBreakText[8] = "\n\n ";
u8 x2_menuNewlineIndentText[8] = "\n ";

/* Float constants of menuModelDraw (.lit4 0x0069B20C..0x0069B218): the three values the function reads by name. */
const float x2_menuModelRowHeight = 0.32f;
const float x2_menuModelRowStep = 0.020833f;
const float x2_menuModelBaseY = -0.1f;
int x2_menuPendingSelection = -1;

/* CD file names are string literals of the tables below (menuSkillModelFileNames, menuUmnImageFileNames). */

/* .data of this file (0x3EB040-0x3EB210), address order. */
/* PORT: omits Optical Digital Output (7) and Screen Adjustment (5), both PS2-hardware-only. */
unsigned char x2_menuConfigRowKindTable[16] = {2, 4, 3, 1, 0, 6, 8, 9, 0, 0, 0, 0, 0, 0, 0, 0};

short x2_menuMainCardLabelIdTable[20] = {180, 181, 182, 183, 184, 185, 186, 187, 188, 189,
                                      190, 191, 192, 193, 194, 195, 196, 0,   0,   0};

signed char x2_menuMainCardLabelRangeTable[32] = {0, 2, 0,  2, 16, 1, 16, 1, 13, 2, 13, 2, 8, 2, 10, 2,
                                               2, 4, 12, 1, 6,  2, 6,  2, 15, 1, 0,  0, 0, 0, 0,  0};

const char *x2_menuSkillModelFileNames[22] = {"yosikawa\134model\134atk.pxy",
                                           "yosikawa\134model\134atk.txy",
                                           "yosikawa\134model\134rsv.pxy",
                                           "yosikawa\134model\134rsv.txy",
                                           "yosikawa\134skillmdl\134skilplate01.pxy",
                                           "yosikawa\134skillmdl\134skilplate01.txy",
                                           "yosikawa\134skillmdl\134skilball01.pxy",
                                           "yosikawa\134skillmdl\134skilball01.txy",
                                           "yosikawa\134skillmdl\134skilball02.pxy",
                                           "yosikawa\134skillmdl\134skilball02.txy",
                                           "yosikawa\134skillmdl\134skilball03.pxy",
                                           "yosikawa\134skillmdl\134skilball03.txy",
                                           "yosikawa\134skillmdl\134skilball04.pxy",
                                           "yosikawa\134skillmdl\134skilball04.txy",
                                           "yosikawa\134skillmdl\134skilplate02.pxy",
                                           "yosikawa\134skillmdl\134skilplate02.txy",
                                           "yosikawa\134skillmdl\134skilplate03.pxy",
                                           "yosikawa\134skillmdl\134skilplate03.txy",
                                           "yosikawa\134skillmdl\134skilplate04.pxy",
                                           "yosikawa\134skillmdl\134skilplate04.txy",
                                           "yosikawa\134skillmdl\134skilplate05.pxy",
                                           "yosikawa\134skillmdl\134skilplate05.txy"};

/* Size pairs of the model sets: each pair is the .pxy and the .txy buffer size of one model. Models 0 and 1 are the
 * party models atk and rsv, not skill models. */
unsigned int x2_menuSkillModelSizes[22] = {0x4800, 0x8800,  0x4800, 0x8800,  0xd800, 0x9000, 0x1000, 0x1000,
                                        0x1000, 0x1000,  0x1000, 0x1000,  0x1000, 0x1000, 0x1000, 0x11000,
                                        0x1000, 0x11000, 0x1000, 0x11000, 0x1000, 0x11000};

const char *x2_menuUmnImageFileNames[10] = {"yosikawa\134umn1.jpg",
                                         "yosikawa\134umn2.jpg",
                                         "yosikawa\134umn3.jpg",
                                         "yosikawa\134umn4.jpg",
                                         "yosikawa\134umn5.jpg",
                                         "yosikawa\134umn6.jpg",
                                         "yosikawa\134umn7.jpg",
                                         "yosikawa\134umn8.jpg",
                                         0,
                                         0};


unsigned char x2_menuMainCardLabelMarkup[24] = {18, 16, 16, 12, 128, 128, 128, 14, 1, 1, 0, 0,
                                             0,  13, 3,  15, 72,  0,   128, 0,  0, 0, 0, 0};

/* The first two bytes are a markup header; the label text is copied in from +2. */
char x2_menuMainCardLabelBuffer[24] = {0x19, 0x03};

/* TEXT: cells of the tables of this file that x2_text_mount fills. */
static const X2TextCell x2_text_cells[] = {
    X2_TEXT_ARRAY_CELL(x2_mapListTitleText, X2_TEXT_MAIN_MAP_LIST_TITLE_TEXT),
    X2_TEXT_ARRAY_CELL(x2_extraTitleText, X2_TEXT_MAIN_EXTRA_TITLE_TEXT),
};
X2_TEXT_CELLS(x2_text_cells)
