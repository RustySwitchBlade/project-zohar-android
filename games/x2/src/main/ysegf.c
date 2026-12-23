#include "common.h"
#include "main/xenoActor.h"
#include "shared.h"
#include "main/assert_fail.h"
#include "main/xgl_cd_arena.h"
#include "main/font_obj.h"
#include "main/text_window.h"
#include "main/se_bank_load.h"
#include "main/menu_draw.h"
#include "main/xgl_cd.h"
#include "main/yg2path.h"
#include "main/ysegf.h"
#include "main/cfeFileControl.h"
#include "main/game_camera.h"
#include "main/game_data.h"
#include "ov01/data_box.h"
#include "main/xgl_font.h"
#include "main/fade_ctrl.h"
#include "main/xgl_packet.h"
#include "main/render_sprite.h"
#include "main/bg_layer.h"
#include "main/nml_model_set.h"
#include "main/res_get_path.h"
#include "main/step_loop.h"
#include "main/xgl_render.h"
#include "x2_frame.h"
#include "main/xgl_thread.h"
#include "x2_picture.h"
#include "x2_text.h"

/* Scene states: the rows of ysegfStateTable (0 = list page, 1 = detail page). */
enum YsegfScene { YSEGF_SCENE_LIST = 0, YSEGF_SCENE_DETAIL = 1 };

/* Sound effects started by the page scripts. */
enum YsegfSound {
    YSEGF_SE_CURSOR_MOVE = 0x1000001, /* up/down or left/right moves the selection */
    YSEGF_SE_DECIDE = 0x1000002,      /* circle opens an entry that has its flag set */
    YSEGF_SE_DENIED = 0x1000003,      /* circle on an entry whose flag is not set */
    YSEGF_SE_CANCEL = 0x1000008       /* cross or triangle leaves the page */
};

#define YSEGF_ENTRY_COUNT 18       /* entries: treasures, entry positions and segment addresses */
#define YSEGF_ENTRY_LAST 17        /* YSEGF_ENTRY_COUNT - 1 */
#define YSEGF_ENTRY_START_POS 0xC8 /* entry position that ysegfInit and ysegfResetEntryPos set */
#define YSEGF_FLAG_BASE 0x1C1      /* xglFlagsGet bit of entry i is YSEGF_FLAG_BASE + i */
#define YSEGF_ROW_HEIGHT 101       /* vertical distance between two list rows */
#define YSEGF_TREASURE_TABLE_SIZE (YSEGF_ENTRY_COUNT * sizeof(YsegfTreasure))

typedef struct YsegfTarget {
    u8 unmodeled_00[0x48];
    int flag;
} YsegfTarget;

void x2_ysegfSetTargetFlagOnMode(int mode, int unused_arg1, YsegfTarget *target) {
    switch (mode) {
    case -2:
    case -1:
    case 0: break;
    case 1: target->flag = 1; break;
    case 2:
    case 3:
    case 4: break;
    }
}

/* One row of ysegfStateTable (the current scene state is ysegfState): a one-time start hook,
   a draw callback queued with xglCallbackQueueAdd on every run, a finish hook called last, and hook_end
   run when the state is left. */
typedef struct YsegfSceneState {
    int initialized;      /* +0x00: 0 until the start hook has run */
    void (*start)(void);  /* +0x04 */
    void (*draw)(void);   /* +0x08: queued with xglCallbackQueueAdd on every run */
    void (*finish)(void); /* +0x0C */
    void (*hook_end)();   /* +0x10: called with the state slot (ysegfState) */
} YsegfSceneState;

/* Runs one frame of a scene state: start hook once, then the queued handle, then the finish hook. */
void x2_ysegfRunState(YsegfSceneState *record) {
    void (*draw)(void);

    if (record->initialized == 0) {
        record->start();
        record->initialized = 1;
    }
    draw = record->draw;
    if (draw != 0) {
        x2_xglCallbackQueueAdd(draw);
    }
    record->finish();
}

/* Leaves the current scene state (its hook_end runs with the slot), then makes nextState the current one with
 * initialized cleared. */
void x2_ysegfSwitchState(YsegfSceneState **stateSlot, YsegfSceneState *nextState) {
    (*stateSlot)->hook_end(stateSlot);
    *stateSlot = nextState;
    nextState->initialized = 0;
}

void x2_segAddrOnClearAll(void);

void x2_yg2PathResetAll(void) {
    x2_yg2PathClearProgress();
    x2_segAddrOnClearAll();
}

/* Eighteen signed-char flags, one per segment address (index = address number - 1): written by the
   seg.addrOn native (segSetAddrOn), read by seg.getAddrOn (segGetAddrOn), and cleared by yg2PathResetAll. */
extern signed char x2_segAddrOnFlags[YSEGF_ENTRY_COUNT];

void x2_segSetAddrOn(u32 index, int value) {
    if (index < YSEGF_ENTRY_COUNT) {
        x2_segAddrOnFlags[index] = value;
    }
}

int x2_segGetAddrOn(u32 index) {
    if (index >= YSEGF_ENTRY_COUNT) {
        return 0;
    }
    return x2_segAddrOnFlags[index];
}

void x2_segAddrOnClearAll(void) {
    signed char *cursor;
    int i;

    cursor = x2_segAddrOnFlags;
    cursor += YSEGF_ENTRY_LAST;
    for (i = 0; i < YSEGF_ENTRY_COUNT; i++) {
        *cursor = 0;
        cursor--;
    }
}

extern const unsigned char x2_ysegfSourceName[];
extern unsigned char x2_ysegfSizeAssertText[];

/* Allocates a buffer sized for the named CD file. The size comes from the
 * directory lookup xglCdGetFileSize; a zero size asserts "size" in ../ysegf.euc.c. */
void *x2_ysegfAllocFileBuffer(const char *name) {
    int fileSize;

    fileSize = x2_xglCdGetFileSize(name);
    if (fileSize == 0) {
        x2_assertFailed(x2_ysegfSizeAssertText, x2_ysegfSourceName, 0x123);
    }
    return x2_xglCdBufferReserve(fileSize);
}

/* Reads a CD file into *buffer, allocating the buffer first when allocate is set. */
void x2_ysegfReadFile(void **buffer, const char *name, int allocate, int mode) {
    if (allocate != 0) {
        *buffer = x2_ysegfAllocFileBuffer(name);
    }
    x2_xglCdReadFile(name, *buffer, mode, CD_NOTIFY_CURRENT);
}

#include "main/pad.h"
#include "main/xgl_flags.h"
#include "main/xgl_thread.h"
#include "main/txd_table_entry.h"

/* One 169-byte treasure record: the three tagged texts that ysegfLoadTreasure reads (offsets from the record start). */
typedef struct YsegfTreasure {
    unsigned char item[21];         /* +0x00: item name (tagItem) */
    unsigned char location[27];     /* +0x15: location text (tagLocate) */
    unsigned char explanation[121]; /* +0x30: explanation text (tagExplanation) */
} YsegfTreasure;

static YsegfSceneState *ysegfState;
static YsegfTreasure *ysegfTreasureTable;
static signed char ysegfSelectedIndex;
static signed char ysegfScrollTop;
static int ysegfExitFlag;
static YsegfSceneState ysegfStateTable[2];
static int ysegfEntryPos[YSEGF_ENTRY_COUNT];
static struct FontTrack ysegfListTrack;
static MsgRange ysegfMenu;
/* PORT: size of iwase\img\door\doorimg.dat and mask of door member twins registered via
 * x2_picture_set_load, released when the scene leaves. */
static int ysegfDoorImageSize;
static unsigned int ysegfDoorLoadedMask;

static TextWindow textWindow;
extern const unsigned char x2_ysegfItemTagFormat[];
extern const unsigned char x2_ysegfLocateTagFormat[];
extern const unsigned char x2_ysegfExplanationTagFormat[];
extern const unsigned char x2_ysegfTreasureFilePath[];
extern unsigned char x2_ysegfTextBufferAssertText[];

/* Loads the treasure table: clears the 3042-byte buffer, reads the tag file, then reads
 * three tagged texts into each of the eighteen 169-byte records. */
void x2_ysegfLoadTreasure(void) {
    void *textCursor;
    int index;
    const unsigned char *tagItem = x2_ysegfItemTagFormat;
    const unsigned char *tagLocate = x2_ysegfLocateTagFormat;
    const unsigned char *tagExplanation = x2_ysegfExplanationTagFormat;

    textCursor = 0;
    ysegfTreasureTable = x2_xglCdBufferReserve(YSEGF_TREASURE_TABLE_SIZE);
    memset(ysegfTreasureTable, 0, YSEGF_TREASURE_TABLE_SIZE);
    while (x2_xglCdServiceIfPending() != 0) {
    }
    x2_ysegfReadFile(&textCursor, x2_ysegfTreasureFilePath, 1, 0);
    if (textCursor == 0) {
        x2_assertFailed(x2_ysegfTextBufferAssertText, x2_ysegfSourceName, 328);
    }
    for (index = 0; index < YSEGF_ENTRY_COUNT; index++) {
        textCursor = x2_yg2PathReadTaggedText(textCursor, tagItem, ysegfTreasureTable[index].item);
        textCursor = x2_yg2PathReadTaggedText(textCursor, tagLocate, ysegfTreasureTable[index].location);
        textCursor = x2_yg2PathReadTaggedText(textCursor, tagExplanation, ysegfTreasureTable[index].explanation);
    }
}

/* Clears the two signed cursor bytes of the item page. */
void x2_ysegfResetSelection(void) {
    ysegfSelectedIndex = 0;
    ysegfScrollTop = 0;
}

void x2_ysegfResetEntryPos(void);
void x2_ysegfDrawList(void);
void x2_ysegfUpdatePage(void);
void x2_ysegfStartFadeIn(void);
void x2_ysegfDrawDetail(void);
void x2_ysegfUpdateDetail(void);
void x2_ysegfListLeaveNoop(void);
extern unsigned char x2_ysegfScrollHelpText[];
extern const unsigned char x2_ysegfItemImageName[];
extern const unsigned char x2_ysegfItemAlphaImageName[];
extern const unsigned char x2_ysegfDoorImageName[];
extern const unsigned char x2_ysegfDoorAlphaImageName[];
extern const unsigned char x2_ysegfItemAlphaAssertText[];
extern const unsigned char x2_ysegfDoorAlphaAssertText[];
extern unsigned char x2_ysegfItemFadeAlpha;
extern unsigned char x2_ysegfItemImageAssertText[];
extern unsigned char x2_ysegfDoorImageAssertText[];
extern void *x2_ysegfDoorImage;
extern void *x2_ysegfItemImage;
extern void *x2_ysegfDoorAlpha;
extern void *x2_ysegfItemAlpha;

/* Scene init: resets the menu and font state, loads the treasure data and the item and door images. */
void x2_ysegfInit(void) {
    int index;
    int *slot;
    YsegfSceneState *scene;

    x2_menuResetState(&ysegfMenu);
    x2_msgRangeSetText(&ysegfMenu, x2_ysegfScrollHelpText);
    slot = &ysegfEntryPos[YSEGF_ENTRY_LAST];
    for (index = 0; index < YSEGF_ENTRY_COUNT; index++) {
        *slot = YSEGF_ENTRY_START_POS;
        slot--;
    }
    x2_fontTrackSetBoth(&ysegfListTrack, 0x200, -ysegfScrollTop * YSEGF_ROW_HEIGHT);
    ysegfListTrack.target_pair.x = 0;
    do {
    } while (x2_xglCdServiceIfPending() != 0);
    x2_cfeFileTempInit(x2_xglCdBufferReserve(0x60000), 0x60000);
    x2_ysegfLoadTreasure();
    scene = ysegfStateTable;
    scene[YSEGF_SCENE_LIST].start = x2_ysegfResetEntryPos;
    scene[YSEGF_SCENE_LIST].draw = x2_ysegfDrawList;
    scene[YSEGF_SCENE_LIST].finish = x2_ysegfUpdatePage;
    scene[YSEGF_SCENE_LIST].hook_end = x2_ysegfListLeaveNoop;
    scene[YSEGF_SCENE_DETAIL].start = x2_ysegfStartFadeIn;
    scene[YSEGF_SCENE_DETAIL].draw = x2_ysegfDrawDetail;
    scene[YSEGF_SCENE_DETAIL].finish = x2_ysegfUpdateDetail;
    scene[YSEGF_SCENE_DETAIL].hook_end = x2_ysegfDetailLeaveNoop;
    scene[YSEGF_SCENE_DETAIL].initialized = 0;
    ysegfState = scene;
    scene[YSEGF_SCENE_LIST].initialized = 0;
    x2_ysegfItemFadeAlpha = 0;
    x2_ysegfItemImage = 0;
    x2_ysegfItemAlpha = 0;
    x2_ysegfDoorImage = 0;
    x2_ysegfDoorAlpha = 0;
    ysegfDoorImageSize = 0;
    ysegfDoorLoadedMask = 0;
    x2_ysegfItemImage = x2_ysegfAllocFileBuffer(x2_ysegfItemImageName);
    x2_ysegfReadFile(&x2_ysegfItemAlpha, x2_ysegfItemAlphaImageName, 1, 0);
    x2_ysegfReadFile(&x2_ysegfDoorImage, x2_ysegfDoorImageName, 1, 0);
    x2_ysegfReadFile(&x2_ysegfDoorAlpha, x2_ysegfDoorAlphaImageName, 1, 0);
    if (x2_ysegfItemImage == 0) {
        x2_assertFailed(x2_ysegfItemImageAssertText, x2_ysegfSourceName, 403);
    }
    if (x2_ysegfItemAlpha == 0) {
        x2_assertFailed(x2_ysegfItemAlphaAssertText, x2_ysegfSourceName, 404);
    }
    if (x2_ysegfDoorImage == 0) {
        x2_assertFailed(x2_ysegfDoorImageAssertText, x2_ysegfSourceName, 405);
    }
    if (x2_ysegfDoorAlpha == 0) {
        x2_assertFailed(x2_ysegfDoorAlphaAssertText, x2_ysegfSourceName, 406);
    }
    do {
    } while (x2_xglCdServiceIfPending() != 0);
    ysegfDoorImageSize = x2_xglCdGetFileSize((const char *)x2_ysegfDoorImageName);
}

/* Releases the scene buffers and clears the four image pointers. */
void x2_ysegfReleaseBuffers(void) {
    /* PORT: release packed door member twins and scene texture sets before rewinding the CD buffer. */
    if (x2_ysegfDoorImage != 0) {
        if (ysegfDoorImageSize > 0) {
            x2_picture_set_release_range(x2_ysegfDoorImage, (size_t)ysegfDoorImageSize);
        } else if (ysegfDoorLoadedMask != 0) {
            int i;
            for (i = 0; i < YSEGF_ENTRY_COUNT; i++) {
                if ((ysegfDoorLoadedMask & (1u << i)) != 0) {
                    int *entry = (int *)x2_ysegfDoorImage + i;
                    x2_picture_set_release((unsigned char *)x2_ysegfDoorImage + entry[1]);
                }
            }
        }
    }
    if (x2_ysegfItemImage != 0) {
        x2_picture_set_release(x2_ysegfItemImage);
    }
    if (x2_ysegfItemAlpha != 0) {
        x2_picture_set_release(x2_ysegfItemAlpha);
    }
    if (x2_ysegfDoorAlpha != 0) {
        x2_picture_set_release(x2_ysegfDoorAlpha);
    }
    ysegfDoorLoadedMask = 0;
    ysegfDoorImageSize = 0;
    x2_xglCdBufferRewind();
    x2_ysegfItemImage = 0;
    x2_ysegfItemAlpha = 0;
    x2_ysegfDoorImage = 0;
    x2_ysegfDoorAlpha = 0;
}

/* Draws a pair of sprites at (x, y); the second pair is drawn only when flag is set. */
void x2_ysegfDrawFlagIcon(int x, int y, int flag) {
    x2_menuDrawCell(0x253, x, y, 0);
    x2_menuDrawCell(0x256, x, y, 1);
    if (flag != 0) {
        x2_menuDrawCell(0x266, x + 0x17, y + 0x18, 0);
        x2_menuDrawCell(0x267, x + 0x10, y + 0x10, 1);
    }
}

/* Draws a window frame: four corner sprites and two edge strips (sprite 0x236). */
void x2_ysegfDrawWindow(int x, int y, int width, int height) {
    int right;
    int bottom;

    x2_menuDrawCell(0x237, x, y, 0);
    right = (x + width) - 0x10;
    bottom = (y + height) - 0x10;
    x2_menuDrawCell(0x238, right, y, 0);
    x2_menuDrawCell(0x234, x, bottom, 0);
    x2_menuDrawCell(0x235, right, bottom, 0);
    x2_menuDrawCellSized(0x236, x, y + 0x10, width, height - 0x20, 0x100);
    x2_menuDrawCellSized(0x236, x + 0x10, y, width - 0x20, height, 0x100);
}

/* Draws a panel frame of eight pieces (sprites 0x239-0x240) around x, y, width, height. */
void x2_ysegfDrawPanel(int x, int y, int width, int height) {
    int right;
    int bottom;

    x2_menuDrawCell(0x23E, x, y, 1);
    right = (x + width) - 0x10;
    x2_menuDrawCell(0x240, right, y, 1);
    bottom = (y + height) - 0x11;
    x2_menuDrawCell(0x239, x, bottom, 1);
    x2_menuDrawCell(0x23B, right, bottom, 1);
    x2_menuDrawCellSized(0x23F, x + 0x10, y, width - 0x20, 0x10, 1);
    x2_menuDrawCellSized(0x23A, x + 0x10, bottom, width - 0x20, 0x11, 1);
    x2_menuDrawCellSized(0x23C, x, y + 0x10, 0x10, height - 0x21, 1);
    x2_menuDrawCellSized(0x23D, right, y + 0x10, 0x10, height - 0x21, 1);
}

/* Same frame as ysegfDrawPanel with the sprite set 0x272-0x279. */
void x2_ysegfDrawImageFrame(int x, int y, int width, int height) {
    int right;
    int bottom;

    x2_menuDrawCell(0x277, x, y, 1);
    right = (x + width) - 0x10;
    bottom = (y + height) - 0x11;
    x2_menuDrawCell(0x279, right, y, 1);
    x2_menuDrawCell(0x272, x, bottom, 1);
    x2_menuDrawCell(0x274, right, bottom, 1);
    x2_menuDrawCellSized(0x278, x + 0x10, y, width - 0x20, 0x10, 1);
    x2_menuDrawCellSized(0x273, x + 0x10, bottom, width - 0x20, 0x10, 1);
    x2_menuDrawCellSized(0x275, x, y + 0x10, 0x10, height - 0x21, 1);
    x2_menuDrawCellSized(0x276, right, y + 0x10, 0x10, height - 0x21, 1);
}

/* Draws the two footer sprites 0x270 and 0x271 at (0, 0x170). */
void x2_ysegfDrawFooter(void) {
    x2_menuDrawCell(0x271, 0, 0x170, 1);
    x2_menuDrawCell(0x270, 0, 0x170, 1);
}

extern int x2_ysegfTreasureSelectedPanelImage[];
extern int x2_ysegfTreasureRowPanelImage[];
extern unsigned char x2_ysegfNoDataShadowText[];
extern unsigned char x2_ysegfAddressTitleText[];
extern unsigned char x2_ysegfDecoderTitleText[];
/* The "no data" text that follows the font directives in their table entry, 0x38 bytes in. */
#define x2_ysegfNoDataText ((void *)((char *)x2_text(X2_TEXT_MAIN_YSEGF_DETAIL_TEXT_HEADER) + 0x38))

/* Draws one segment card (a row of the list, or the header of the detail page) for the record at index of
 * ysegfTreasureTable. */
void x2_ysegfDrawTreasureCard(int x, int y, int index, int selected, int alpha) {
    int frameX;
    int displayNumber;
    int labelY;
    int addressOn;
    int decoderFlag;
    int treasureFound;
    XglTextureTransSet *doorTexture;
    int *doorEntry;

    if (index == selected) {
        x2_panelDrawNineSlice(x2_ysegfTreasureSelectedPanelImage, x, y, 0x1D0, 0x64);
    } else {
        x2_panelDrawNineSlice(x2_ysegfTreasureRowPanelImage, x, y, 0x1D0, 0x64);
    }
    frameX = x + 0xC;
    displayNumber = index + 1;
    x2_menuDrawCell(0x26A, frameX, y - 1, 1);
    labelY = y + 0x15;
    x2_textDrawDigitsWide(x + 0x36, y, displayNumber, 2);
    x2_menuDrawFixedFrame(x + 0x5D, labelY);
    x2_menuDrawCell(0x252, x + 0x69, y + 0x1F, 0);
    x2_menuDrawCell(0x255, x + 0x69, y + 0x1F, 1);
    x2_menuDrawCell(0x252, x + 0x69, y + 0x3E, 0);
    x2_menuDrawCell(0x255, x + 0x69, y + 0x3E, 1);
    x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_YSEGF_DETAIL_TEXT_HEADER), 0);
    /* addressOn: segAddrOnFlags of this entry; decoderFlag: dataBoxChkCategory3 (second icon);
       treasureFound: entry flag (third icon). */
    addressOn = x2_segAddrOnFlags[index];
    decoderFlag = x2_dataBoxChkCategory3(displayNumber);
    treasureFound = x2_xglFlagsGet(index + YSEGF_FLAG_BASE, 1);
    x2_ysegfDrawFlagIcon(x + 0x101, labelY, addressOn);
    x2_ysegfDrawFlagIcon(x + 0x142, labelY, decoderFlag);
    x2_ysegfDrawFlagIcon(x + 0x183, labelY, treasureFound);

    if (addressOn != 0) {
        x2_textDrawSegment(x + 0x71, y + 0x20, ysegfTreasureTable[index].location, 4);
    } else {
        x2_textDrawSegment(x + 0x71, y + 0x22, x2_ysegfNoDataText, 4);
    }

    if (treasureFound != 0) {
        x2_textDrawSegment(x + 0x71, y + 0x3F, ysegfTreasureTable[index].item, 4);
        x2_menuDrawCell(0x24F, x + 0x120, y + 0x4A, 1);
    } else if (addressOn != 0) {
        x2_textDrawSegment(x + 0x71, y + 0x40, x2_ysegfNoDataText, 4);
        x2_menuDrawCell(0x24E, x + 0x120, y + 0x4A, 1);
    } else if (decoderFlag != 0) {
        x2_textDrawSegment(x + 0x71, y + 0x40, x2_ysegfNoDataText, 4);
        x2_menuDrawCell(0x24E, x + 0x120, y + 0x4A, 1);
    } else {
        x2_textDrawSegment(x + 0x71, y + 0x40, x2_ysegfNoDataText, 4);
        x2_menuDrawCell(0x24D, x + 0x12E, y + 0x4A, 1);
    }

    if (addressOn != 0) {
        doorEntry = (int *)x2_ysegfDoorImage + index;
        doorTexture = (XglTextureTransSet *)((unsigned char *)x2_ysegfDoorImage + doorEntry[1]);
        /* PORT: doorimg.dat packs standalone XTX members at offsets[index]; register each member's
         * twin under iwase\img\door\doorimg.dat#<index> on first draw. */
        if ((unsigned int)index < YSEGF_ENTRY_COUNT && (ysegfDoorLoadedMask & (1u << index)) == 0) {
            char doorPath[64];

            snprintf(doorPath, sizeof(doorPath), "%s#%d", (const char *)x2_ysegfDoorImageName, index);
            if (x2_picture_set_load(doorTexture, doorPath) >= 0) {
                ysegfDoorLoadedMask |= 1u << index;
            }
        }
        x2_xglPacketTextureTrans(x2_ysegfDoorAlpha);
        x2_renderSpriteClutAlpha(frameX, y + 0x17, 0x4C, 0x41, 0x20, alpha);
        x2_xglPacketTextureTrans(doorTexture);
        x2_renderSpriteClut(frameX, y + 0x17, 0x4C, 0x41, 0x20);
        x2_fontObjBuildBaseVifPacket();
        x2_ysegfDrawPanel(frameX, y + 0x17, 0x4C, 0x41);
    } else {
        x2_ysegfDrawWindow(frameX, y + 0x17, 0x4C, 0x41);
        x2_menuDrawCell(0x250, frameX, y + 0x17, 1);
        x2_ysegfDrawPanel(frameX, y + 0x17, 0x4C, 0x41);
        x2_fontObjSetColor(0x3F80000060000000ULL);
        x2_fontObjSetColor(0x3F80000080808080ULL);
        x2_textDrawShadow(x + 0x13, y + 0x30, x2_ysegfNoDataShadowText, 0x3F80000000000000ULL);
        x2_fontObjResetColor();
    }

    x2_textDrawTitle(0, x + 0x6C, labelY, x2_text(X2_TEXT_MAIN_YSEGF_LOCATION_TITLE_TEXT));
    x2_textDrawTitle(0, x + 0x6C, y + 0x34, x2_text(X2_TEXT_MAIN_YSEGF_TREASURE_TITLE_TEXT));
    x2_textDrawTitle(0, x + 0x109, y + 0x16, x2_ysegfAddressTitleText);
    x2_textDrawTitle(0, x + 0x14A, y + 0x16, x2_ysegfDecoderTitleText);
    x2_textDrawTitle(0, x + 0x187, y + 0x16, x2_text(X2_TEXT_MAIN_YSEGF_TREASURE_TITLE_TEXT));
}

/* Draws the treasure list: eighteen detail rows placed from the entry positions,
 * the two count marks, then flushes the font. */
void x2_ysegfDrawTreasureList(void) {
    int row;
    int *entrySlide;
    int rawSlide;
    int x;
    int y;
    int alpha;
    int slideX;
    struct FontPair *listOrigin;
    /* PORT: the list slides in from and out to the right edge of the picture: stretch its travel to the wider
     * picture's edge so cards do not pop in or clip at x = 0x200 (matching save_screen.c). */
    const int extend = x2_frame_picture_extend() > 0 ? x2_frame_picture_extend() : 0;

    x2_menuDrawCell(0x24C, 0x40, 0x22, 1);
    x2_menuDrawCellSized(0x24C, 0x1D3, -0x80, 1, 0x240, 0x81);
    x2_menuDrawCellSized(0x24C, 0x1D2, -0x80, 1, 0x240, 0x81);
    listOrigin = &ysegfListTrack.current_pair;
    entrySlide = ysegfEntryPos;
    for (row = 0; row < YSEGF_ENTRY_COUNT; row++) {
        int slide;
        y = listOrigin->y + row * YSEGF_ROW_HEIGHT + 0x34;
        slideX = entrySlide[row];
        rawSlide = slideX;
        if (slideX >= 31) {
            slideX = 30;
        }
        x = listOrigin->x + slideX;
        slide = x - 30;
        if (extend > 0 && slide > 0) {
            x = 30 + slide * (0x200 + extend - 30) / (0x200 - 30);
        }
        if (x < 0x200 + extend && rawSlide < 0x1F0) {
            alpha = 0x7F - ((rawSlide >> 2) & 0x7F);
            if (rawSlide >= 31) {
                x2_fontObjSetOpacity(alpha);
            }
            x2_ysegfDrawTreasureCard(x, y, row, ysegfSelectedIndex, alpha);
            x2_fontObjResetOpacity();
        }
    }
    if (ysegfScrollTop > 0) {
        x2_menuDrawCell(0x26C, 0x1DD, 0x23, 1);
    }
    if (ysegfScrollTop < 15) {
        x2_menuDrawCell(0x26B, 0x1DD, 0x160, 1);
    }
    x2_xglFontFlush();
    x2_fontObjResetAndBuild();
}

extern struct FontDrawItem x2_ysegfItemNameDraw;

/* Draws the item-name frame: four font cells across the top row, then clears the colour. */
void x2_ysegfDrawItemNameFrame(int x, int y, int width, int height, const unsigned char *labelText) {
    int inner_width;

    x2_menuDrawShortOutlineFrame(x, y, width, height);
    x2_fontObjSetColor(0x3F80000080000080ULL);
    inner_width = width - 16;
    x2_ysegfItemNameDraw.cell_index = 82;
    x2_ysegfItemNameDraw.x = x;
    x2_ysegfItemNameDraw.y = y;
    x2_ysegfItemNameDraw.flags = 5;
    x2_fontObjDraw(&x2_ysegfItemNameDraw);
    x2_ysegfItemNameDraw.cell_index = 83;
    x2_ysegfItemNameDraw.flags = 13;
    x2_ysegfItemNameDraw.x = x2_ysegfItemNameDraw.x + 8;
    x2_ysegfItemNameDraw.size_w = inner_width;
    x2_ysegfItemNameDraw.size_h = 16;
    x2_fontObjDraw(&x2_ysegfItemNameDraw);
    x2_ysegfItemNameDraw.flags = 5;
    x2_ysegfItemNameDraw.cell_index = 84;
    x2_ysegfItemNameDraw.x = x2_ysegfItemNameDraw.x + inner_width;
    x2_fontObjDraw(&x2_ysegfItemNameDraw);
    x2_ysegfItemNameDraw.cell_index = 90;
    x2_ysegfItemNameDraw.flags = 280;
    x2_ysegfItemNameDraw.size_w = width;
    x2_ysegfItemNameDraw.size_h = 16;
    x2_ysegfItemNameDraw.x = x;
    x2_ysegfItemNameDraw.y = y;
    x2_fontObjDraw(&x2_ysegfItemNameDraw);
    x2_fontObjResetColor();
    if (labelText != 0) {
        x2_textDrawTitle(0, x + 12, y - 1, labelText);
    }
}

extern int x2_ysegfItemFramePanelImage[];
extern const unsigned char x2_ysegfItemImagePathPrefix[];
extern unsigned char x2_ysegfItemImageZeroPadFormat[];
extern unsigned char x2_ysegfItemImageNumberFormat[];
extern unsigned char x2_ysegfImageSuffixText[];

/* PORT: item image fade values kept across draw runs so detail-page fades interpolate smoothly
 * without advancing fade state or restarting CD reads on draw runs. */
static unsigned char ysegfItemPrevSprite;
static unsigned char ysegfItemPrevFrame;
static unsigned char ysegfItemSpriteFrom;
static unsigned char ysegfItemSpriteTo;
static unsigned char ysegfItemFrameFrom;
static unsigned char ysegfItemFrameTo;
static unsigned char ysegfItemDrawn;
static void (*ysegfDrawCallback)(void);

/* Draws the item explanation page: the panel and labels, the selected item's
 * text, then the item image, which fades in when it is loaded or loads its file. */
void x2_ysegfDrawItemPage(void) {
    char fileName[64];

    x2_panelDrawNineSlice(x2_ysegfItemFramePanelImage, 47, 120, 417, 243);
    x2_menuDrawCell(0x27F, 72, 0x77, 1);
    x2_menuDrawCell(0x228, 55, 0x8F, 1);
    x2_menuDrawCell(0x232, 0x1B8, 0x8F, 0);
    x2_menuDrawCell(0x22A, 0x1B8, 0x8F, 1);
    x2_menuDrawCellSized(0x229, 71, 0x8F, 0x171, 16, 1);
    x2_menuDrawCellSized(0x227, 55, 0x9F, 16, 0xAE, 1);
    x2_menuDrawCellSized(0x231, 0x1B8, 0x9F, 16, 0xAE, 0);
    x2_menuDrawCell(0x22E, 55, 0x14D, 0);
    x2_menuDrawCell(0x226, 55, 0x14D, 1);
    x2_menuDrawCell(0x230, 0x1B8, 0x14D, 0);
    x2_menuDrawCellSized(0x22F, 71, 0x14D, 0x171, 16, 0);
    x2_ysegfDrawItemNameFrame(75, 163, 206, 165, x2_text(X2_TEXT_MAIN_YSEGF_EXPLANATION_TITLE_TEXT));
    x2_menuDrawOutlineFrame(294, 153, 147, 165);
    x2_menuDrawOutlineFrame(69, 153, 216, 184);
    x2_menuDrawCellSized(0x27A, 73, 0xD1, 0xD2, 5, 1);
    x2_menuDrawCellSized(0x27A, 73, 0xE5, 0xD2, 5, 1);
    x2_menuDrawCellSized(0x27A, 73, 0xF9, 0xD2, 5, 1);
    x2_menuDrawCellSized(0x27A, 73, 0x10D, 0xD2, 5, 1);
    x2_menuDrawCellSized(0x27A, 73, 0x121, 0xD2, 5, 1);
    x2_menuDrawCellSized(0x27A, 73, 0x135, 0xD2, 5, 1);
    x2_menuDrawCell(0x26F, 14, 0xC3, 1);
    x2_menuDrawCell(0x26F, 0x1DA, 0xC3, 1);
    x2_menuDrawCell(0x26D, 14, 0xC3, 1);
    x2_menuDrawCell(0x26E, 0x1DA, 0xC3, 1);
    x2_menuDrawCell(0x1C, 0x15E, 0x14A, 0x40);
    x2_textDrawDigitsPair(390, 330, ysegfSelectedIndex + 1, 18, 2);
    x2_textDrawSegment(0, 0, x2_text(X2_TEXT_MAIN_YSEGF_ITEM_PAGE_TEXT_HEADER), 0);
    x2_textDrawSegment(80, 190, ysegfTreasureTable[ysegfSelectedIndex].explanation, 4);

    if (!x2_StepDrawRun) {
        ysegfItemDrawn = 0;
        if (x2_ysegfItemFadeAlpha != 0 && x2_xglCdServiceIfPending() == 0) {
            ysegfItemSpriteFrom = ysegfItemPrevSprite;
            ysegfItemSpriteTo = x2_ysegfItemFadeAlpha;
            x2_ysegfItemFadeAlpha = x2_ysegfItemFadeAlpha + 16;
            if (x2_ysegfItemFadeAlpha >= 129) {
                x2_ysegfItemFadeAlpha = 0x80;
            }
            ysegfItemFrameFrom = ysegfItemPrevFrame;
            ysegfItemFrameTo = x2_ysegfItemFadeAlpha;
            ysegfItemPrevSprite = ysegfItemSpriteTo;
            ysegfItemPrevFrame = ysegfItemFrameTo;
            ysegfItemDrawn = 1;
        } else if (x2_xglCdServiceIfPending() == 0) {
            int selected = ysegfSelectedIndex;
            if (selected < 10) {
                sprintf(fileName, x2_ysegfItemImageZeroPadFormat, x2_ysegfItemImagePathPrefix, selected);
            } else {
                sprintf(fileName, x2_ysegfItemImageNumberFormat, x2_ysegfItemImagePathPrefix, selected);
            }
            strcat(fileName, x2_ysegfImageSuffixText);
            x2_ysegfReadFile(&x2_ysegfItemImage, fileName, 0, 1);
            x2_ysegfItemFadeAlpha = 16;
            ysegfItemPrevSprite = 0;
            ysegfItemPrevFrame = 0;
        }
    }
    if (ysegfItemDrawn != 0) {
        const int spriteAlpha = x2_StepShownBetween(ysegfItemSpriteFrom, ysegfItemSpriteTo, x2_StepShown);
        const int frameAlpha = x2_StepShownBetween(ysegfItemFrameFrom, ysegfItemFrameTo, x2_StepShown);

        x2_xglPacketTextureTrans(x2_ysegfItemAlpha);
        x2_renderSpriteClutAlpha(0x130, 0xA4, 0x80, 0x8F, 0x20, spriteAlpha);
        x2_xglPacketTextureTrans(x2_ysegfItemImage);
        x2_renderSpriteClut(0x130, 0xA4, 0x80, 0x8F, 0x20);
        x2_fontObjSetOpacity(frameAlpha);
        x2_ysegfDrawImageFrame(0x130, 0xA4, 0x80, 0x8F);
        x2_fontObjResetOpacity();
    }
    x2_fontObjBuildBaseVifPacket();
}

extern const unsigned char x2_ysegfBgmName[];

/* Scene loop of the segment address screen (its music is 201_menu): init, poll pad, run frames until the exit flag is
 * set. */
void x2_ysegfRunMenu(void) {
    int exitFrames;
    int pressed;
    PadRecord *pad;
    int held;
    GameWork *work; /* a local pointer to gameWork: the soft-reset store goes through it */

    ysegfExitFlag = 0;
    work = &x2_gameWork;
    x2_soundRestart();
    x2_seBgmPlay(1, x2_ysegfBgmName, 0x19000);
    x2_ysegfInit();
    ysegfDrawCallback = 0;
    ysegfItemPrevSprite = 0;
    ysegfItemPrevFrame = 0;
    ysegfItemDrawn = 0;
    pad = &x2_PadData[0];
    do {
        if (!x2_StepLoopFrameBegin()) {
            x2_xglRenderFontAgain = 1;
            x2_StepLoopDrawRun(ysegfDrawCallback);
            x2_xglRenderFontAgain = 0;
            continue;
        }
        pressed = pad->pressed;
        if ((pressed & PAD_START) != 0) {
            held = pad->held;
            if ((held & PAD_SOFT_RESET_HELD) == PAD_SOFT_RESET_HELD) {
                ysegfExitFlag = 1;
                work->control |= CONTROL_SOFT_RESET;
            }
        }
        if ((pad->pressed & PAD_TRIANGLE) != 0) {
            x2_seVoiceStartDefault(YSEGF_SE_CANCEL);
            ysegfExitFlag = 1;
        }
        if (ysegfExitFlag != 0) {
            break;
        }
        ysegfDrawCallback = ysegfState->draw;
        x2_ysegfRunState(ysegfState);
        x2_pxyRequestOverlayPass();
        x2_XenoActorSetFlagAll(2);
        x2_bgLayerClearAllFlags();
        x2_XenoActorDoit();
        x2_XenoActorDisp();
        x2_StepLoopShownForPicture();
        x2_StepLoopFrameEnd();
    } while (1);
    x2_StepLoopLeave();
    x2_ysegfReleaseBuffers();
    if ((x2_gameWork.control & CONTROL_SOFT_RESET) == 0) {
        for (exitFrames = 9; exitFrames >= 0; exitFrames--) {
            while (!x2_StepLoopFrameBegin()) {
                x2_StepLoopDrawRun(0);
            }
            x2_pxyRequestOverlayPass();
            x2_XenoActorSetFlagAll(2);
            x2_bgLayerClearAllFlags();
            x2_XenoActorDoit();
            x2_XenoActorDisp();
            x2_StepLoopFrameEnd();
        }
        x2_StepLoopLeave();
        x2_seStateRestoreDefault();
    }
}

/* Resets the eighteen entry positions to 0xC8. */
void x2_ysegfResetEntryPos(void) {
    int *slot;
    int index;

    slot = &ysegfEntryPos[YSEGF_ENTRY_LAST];
    for (index = 0; index < YSEGF_ENTRY_COUNT; index++) {
        *slot = YSEGF_ENTRY_START_POS;
        slot--;
    }
}

/* Draws the header row of eleven sprites (0x241-0x24B). */
void x2_ysegfDrawListHeader(void) {
    x2_menuDrawCell(0x241, 0x3B, 0xD, 1);
    x2_menuDrawCell(0x242, 0x5E, 0xD, 1);
    x2_menuDrawCell(0x243, 0x81, 0xD, 1);
    x2_menuDrawCell(0x244, 0xA4, 0xD, 1);
    x2_menuDrawCell(0x245, 0xC7, 0xD, 1);
    x2_menuDrawCell(0x246, 0xEA, 0xD, 1);
    x2_menuDrawCell(0x247, 0x10D, 0xD, 1);
    x2_menuDrawCell(0x248, 0x14F, 0xD, 1);
    x2_menuDrawCell(0x249, 0x172, 0xD, 1);
    x2_menuDrawCell(0x24A, 0x195, 0xD, 1);
    x2_menuDrawCell(0x24B, 0x1B8, 0xD, 1);
}

/* List page enter/draw: header, treasure list, footer, then the list object. */
void x2_ysegfDrawList(void) {
    x2_fontObjResetAndBuild();
    x2_ysegfDrawListHeader();
    x2_ysegfDrawTreasureList();
    x2_ysegfDrawFooter();
    x2_msgRangeDrawRevealed(&ysegfMenu, 0x18, 0x175);
}

/* Update of the list page (scene 0): eases the entry positions toward their targets, UP/DOWN moves
   the selection, cross leaves the menu, circle opens the detail page when the entry flag is set. */
extern const float x2_ysegfEntryEaseRate;
extern unsigned char x2_ysegfPageSwitchHelpText[];

void x2_ysegfUpdatePage(void) {
    int index;
    int *entry;
    signed char selected;

    entry = ysegfEntryPos;
    selected = ysegfSelectedIndex;
    for (index = 0; index <= YSEGF_ENTRY_LAST; index++) {
        const int before = *entry;

        if (selected == index) {
            *entry += (int)((16.0f - (float)*entry) * x2_ysegfEntryEaseRate);
        } else if (index >= (signed char)ysegfScrollTop && index < (signed char)ysegfScrollTop + 3) {
            *entry += (int)((30.0f - (float)*entry) * x2_ysegfEntryEaseRate);
        } else {
            *entry += (int)((512.0f - (float)*entry) * x2_ysegfEntryEaseRate);
        }
        x2_StepShownMoved(entry, X2_STEP_SHOWN_INT, &before);
        entry++;
    }
    ysegfListTrack.target_pair.y = -(signed char)ysegfScrollTop * YSEGF_ROW_HEIGHT;
    x2_fontTrackEase(&ysegfListTrack);

    if ((x2_PadData[0].pressed & PAD_CROSS) != 0) {
        ysegfExitFlag = 1;
        x2_seVoiceStartDefault(YSEGF_SE_CANCEL);
    } else if ((x2_PadData[0].pressed & PAD_CIRCLE) != 0) {
        if (x2_xglFlagsGet(ysegfSelectedIndex + YSEGF_FLAG_BASE, 1) != 0) {
            x2_msgRangeSetText(&ysegfMenu, x2_ysegfPageSwitchHelpText);
            x2_ysegfSwitchState(&ysegfState, &ysegfStateTable[YSEGF_SCENE_DETAIL]);
            x2_ysegfItemFadeAlpha = 0;
            x2_seVoiceStartDefault(YSEGF_SE_DECIDE);
            return;
        }
        x2_seVoiceStartDefault(YSEGF_SE_DENIED);
        return;
    }

    if ((x2_PadData[0].directionRepeated & PAD_UP) != 0) {
        int nextIndex = (unsigned char)ysegfSelectedIndex - 1;
        if ((signed char)nextIndex < 0) {
            ysegfSelectedIndex = 0;
        } else {
            ysegfSelectedIndex = nextIndex;
            x2_seVoiceStartDefault(YSEGF_SE_CURSOR_MOVE);
        }
    }
    if ((x2_PadData[0].directionRepeated & PAD_DOWN) != 0) {
        int nextIndex = (unsigned char)ysegfSelectedIndex + 1;
        if ((signed char)nextIndex >= YSEGF_ENTRY_COUNT) {
            ysegfSelectedIndex = YSEGF_ENTRY_LAST;
        } else {
            ysegfSelectedIndex = nextIndex;
            x2_seVoiceStartDefault(YSEGF_SE_CURSOR_MOVE);
        }
    }

    while (ysegfSelectedIndex < (signed char)ysegfScrollTop) {
        ysegfScrollTop = (signed char)ysegfScrollTop - 1;
    }
    while ((signed char)ysegfScrollTop + 2 < ysegfSelectedIndex) {
        ysegfScrollTop = (signed char)ysegfScrollTop + 1;
    }
}

void x2_ysegfListLeaveNoop(void) {}

void x2_ysegfStartFadeIn(void) {
    x2_fadeStartIn(0xA);
}

/* Detail page draw: treasure detail, item explanation, footer, list object. */
void x2_ysegfDrawDetail(void) {
    x2_fontObjResetAndBuild();
    x2_ysegfDrawTreasureCard(0xC, 0xF, ysegfSelectedIndex, ysegfSelectedIndex, 0x80);
    x2_ysegfDrawItemPage();
    x2_ysegfDrawFooter();
    x2_msgRangeDrawRevealed(&ysegfMenu, 0x18, 0x175);
}

/* Returns the previous entry (the next lower index) whose flag (0x1C1 + i) is set, wrapping. */
int x2_ysegfFindPrevEntry(signed char index) {
    signed char candidate = index;

    /* The gotos are kept: the original loop is not rotated (entry branch to the bottom test, found-return block above
       the body); while/for forms compile rotated (bltz entry test, bgez back edge). */
    candidate--;
    goto test1;
found1:
    return (signed char)candidate;
loop1:
    if (x2_xglFlagsGet(YSEGF_FLAG_BASE + candidate, 1) == 0) {
        candidate--;
    } else {
        goto found1;
    }
test1:
    if (candidate >= 0) {
        goto loop1;
    }
    candidate = YSEGF_ENTRY_LAST;
    while (1) {
        if (index == candidate) {
            return (signed char)candidate;
        }
        if (x2_xglFlagsGet(YSEGF_FLAG_BASE + candidate, 1) != 0) {
            return (signed char)candidate;
        }
        candidate--;
    }
}

/* Returns the next entry (the next higher index) whose flag (0x1C1 + i) is set, wrapping. */
int x2_ysegfFindNextEntry(int index) {
    int candidate;
    int startIndex;

    candidate = (signed char)index;
    startIndex = candidate;
    candidate = (signed char)(startIndex + 1);
    if (candidate >= YSEGF_ENTRY_COUNT) {
        candidate = 0;
    } else {
        do {
            if (x2_xglFlagsGet(candidate + YSEGF_FLAG_BASE, 1) != 0) {
                return candidate;
            }
            candidate = (signed char)(candidate + 1);
        } while (candidate < YSEGF_ENTRY_COUNT);
        candidate = 0;
    }
    for (;;) {
        if (startIndex == candidate) {
            return candidate;
        }
        if (x2_xglFlagsGet(candidate + YSEGF_FLAG_BASE, 1) != 0) {
            return candidate;
        }
        candidate = (signed char)(candidate + 1);
    }
}

/* Update of the detail page (scene 1): cross returns to the list page, L1/LEFT and R1/RIGHT step to the
   previous and next entry. */
void x2_ysegfUpdateDetail(void) {
    signed char previous;

    if ((x2_PadData[0].pressed & PAD_CROSS) != 0) {
        x2_msgRangeSetText(&ysegfMenu, x2_ysegfScrollHelpText);
        x2_ysegfSwitchState(&ysegfState, ysegfStateTable);
        x2_seVoiceStartDefault(YSEGF_SE_CANCEL);
        return;
    }
    if ((x2_PadData[0].directionRepeated & (PAD_LEFT | PAD_L1)) != 0) {
        previous = ysegfSelectedIndex;
        ysegfSelectedIndex = x2_ysegfFindPrevEntry(previous);
        if (previous != ysegfSelectedIndex) {
            x2_ysegfItemFadeAlpha = 0;
        }
        x2_seVoiceStartDefault(YSEGF_SE_CURSOR_MOVE);
    }
    if ((x2_PadData[0].directionRepeated & (PAD_RIGHT | PAD_R1)) != 0) {
        previous = ysegfSelectedIndex;
        ysegfSelectedIndex = x2_ysegfFindNextEntry(previous);
        if (previous != ysegfSelectedIndex) {
            x2_ysegfItemFadeAlpha = 0;
        }
        x2_seVoiceStartDefault(YSEGF_SE_CURSOR_MOVE);
    }
}

const unsigned char x2_ysegfSourceName[16] = "../ysegf.euc.c";
const unsigned char x2_ysegfItemTagFormat[16] = "Item:%s\n";
const unsigned char x2_ysegfLocateTagFormat[16] = "Locate:%s\n";
const unsigned char x2_ysegfExplanationTagFormat[16] = "Expl:%s\n";
const unsigned char x2_ysegfTreasureFilePath[24] = "iwase\\Treasure.txt";
/* The two help texts are not const: msgRangeSetText takes a writable text pointer. */
unsigned char x2_ysegfScrollHelpText[112] = X2_TEXT_ARRAY(X2_TEXT_MAIN_YSEGF_SCROLL_HELP_TEXT);
const unsigned char x2_ysegfItemImageName[32] = "iwase\\img\\item\\item00.xtx";
const unsigned char x2_ysegfItemAlphaImageName[32] = "iwase\\img\\item\\item_alpha.xtx";
const unsigned char x2_ysegfDoorImageName[32] = "iwase\\img\\door\\doorimg.dat";
const unsigned char x2_ysegfDoorAlphaImageName[32] = "iwase\\img\\door\\door_alpha.xtx";
const unsigned char x2_ysegfItemAlphaAssertText[16] = "imgItemAlpha";
const unsigned char x2_ysegfDoorAlphaAssertText[16] = "imgDoorAlpha";
const unsigned char x2_ysegfItemImagePathPrefix[24] = "iwase\\img\\item\\item";
const unsigned char x2_ysegfBgmName[16] = "201_menu";
unsigned char x2_ysegfPageSwitchHelpText[72] = X2_TEXT_ARRAY(X2_TEXT_MAIN_YSEGF_PAGE_SWITCH_HELP_TEXT);

void *x2_ysegfDoorImage = 0;
void *x2_ysegfItemImage = 0;
void *x2_ysegfDoorAlpha = 0;
void *x2_ysegfItemAlpha = 0;
unsigned char x2_ysegfItemFadeAlpha = 0;
unsigned char x2_ysegfSizeAssertText[8] = "size";
unsigned char x2_ysegfTextBufferAssertText[8] = "pBuf";
unsigned char x2_ysegfItemImageAssertText[8] = "imgItem";
unsigned char x2_ysegfDoorImageAssertText[8] = "imgDoor";
unsigned char x2_ysegfNoDataShadowText[8] = X2_TEXT_ARRAY(X2_TEXT_MAIN_YSEGF_NO_DATA_SHADOW_TEXT);
unsigned char x2_ysegfAddressTitleText[8] = X2_TEXT_ARRAY(X2_TEXT_MAIN_YSEGF_ADDRESS_TITLE_TEXT);
unsigned char x2_ysegfDecoderTitleText[8] = X2_TEXT_ARRAY(X2_TEXT_MAIN_YSEGF_DECODER_TITLE_TEXT);
unsigned char x2_ysegfItemImageZeroPadFormat[8] = "%s0%d";
unsigned char x2_ysegfItemImageNumberFormat[8] = "%s%d";
unsigned char x2_ysegfImageSuffixText[8] = ".xtx";

int x2_ysegfTreasureRowPanelImage[10] = {0x25e, 0x25f, 0x260, 0x261, 0x21a, 0x262, 0x263, 0x264, 0x265, 0x0};
int x2_ysegfTreasureSelectedPanelImage[10] = {0x258, 0x259, 0x25a, 0x219, 0x21a, 0x21b, 0x25b, 0x25c, 0x25d, 0x0};
int x2_ysegfItemFramePanelImage[10] = {0x21f, 0x220, 0x221, 0x219, 0x21a, 0x21b, 0x27c, 0x27d, 0x27e, 0x0};
struct FontDrawItem x2_ysegfItemNameDraw = {
    .cell_index = 0, .x = 0, .y = 0, .offset_x = 0, .offset_y = 0, .size_w = 0, .size_h = 0, .flags = 0};
signed char x2_segAddrOnFlags[YSEGF_ENTRY_COUNT] = {0};

const float x2_ysegfEntryEaseRate = 0.300000012f;

/* TEXT: cells of the tables of this file that x2_text_mount fills. */
static const X2TextCell x2_text_cells[] = {
    X2_TEXT_ARRAY_CELL(x2_ysegfScrollHelpText, X2_TEXT_MAIN_YSEGF_SCROLL_HELP_TEXT),
    X2_TEXT_ARRAY_CELL(x2_ysegfPageSwitchHelpText, X2_TEXT_MAIN_YSEGF_PAGE_SWITCH_HELP_TEXT),
    X2_TEXT_ARRAY_CELL(x2_ysegfNoDataShadowText, X2_TEXT_MAIN_YSEGF_NO_DATA_SHADOW_TEXT),
    X2_TEXT_ARRAY_CELL(x2_ysegfAddressTitleText, X2_TEXT_MAIN_YSEGF_ADDRESS_TITLE_TEXT),
    X2_TEXT_ARRAY_CELL(x2_ysegfDecoderTitleText, X2_TEXT_MAIN_YSEGF_DECODER_TITLE_TEXT),
};
X2_TEXT_CELLS(x2_text_cells)
