#include "common.h"
#include "main/menuStatusWindows.h"
#include "main/partyRoster.h"
#include "main/padStatus.h"
#include "main/pagedTable.h"
#include "main/helpLine.h"
#include "main/keyGuide.h"
#include "main/optionsSceneReturn.h"
#include "main/systemMessageTable.h"
#include "main/xglFontDraw.h"
#include "main/xgl_cd.h"
#include "main/xgl_jpeg.h"
#include "x3_draw.h"
#include "x3_picture.h"
#include "x3_memory.h"
#include "main/memPool.h"
#include "main/fontQueue.h"
#include "main/fontSprite.h"
#include "main/shardField.h"
#include "main/xglFontEscape.h"
#include "main/xgl_font.h"
#include "main/xgl_pad.h"
#include "main/step_loop.h"
#include "main/xgl_thread.h"

extern char *x3_gFontEscapeBuffer;

char *x3_previewPathBuild(s32 entry);

/* Formats the preview picture path of an entry, mnu\umn\<entry + 1>.jpg, into gFontEscapeBuffer and returns that
 * buffer. */
char *x3_previewPathBuild(s32 entry) {
    char pathFormat[15] = "mnu\\umn\\%d.jpg";

    sprintf(x3_gFontEscapeBuffer, pathFormat, entry + 1);
    return x3_gFontEscapeBuffer;
}

/* Decodes a JPEG image: builds a zeroed request for xglJpegDecode with the input and the output buffer. */
void x3_jpegDecode(void *previewPicture, void *jpegInput) {
    JpegDecodeControl jpegRequest;

    memset(&jpegRequest, 0, sizeof(jpegRequest));
    jpegRequest.jpegBytes = jpegInput;
    jpegRequest.decodedBuffer = previewPicture;
    x3_xglJpegDecode(&jpegRequest);
}

/* A preview picture is 128 x 112 pixels of 32 bits, 0xE000 bytes. */
#define SCENE_PREVIEW_WIDTH 128
#define SCENE_PREVIEW_HEIGHT 112

typedef struct SceneList {
    u8 previewPicture[8][0xE000];   /* +0x000: one decoded preview picture per entry, written by jpegDecode */
    u8 previewFileBuffer[0xE000];   /* +0x70000: receives one whole preview file (the read has no size limit) */
    ShardFieldBlock backgroundFieldBlock; /* +0x7E000: the block of the background field, whose address shardFieldInit takes
                                     */
    PagedTable pagedTable;          /* +0x7E340: the list of entries; its cursor is the entry under the cursor */
    ChoicePrompt prompt;            /* +0x7E37C: the Yes/No prompt that sceneListPromptSet opens */
    u8 unmodeled_7E388[8];
    s32 scrollPosition;   /* +0x7E390 */
    s32 scrollTarget;     /* +0x7E394 */
    s32 scrollPrevious;   /* +0x7E398 */
    s8 cursorFrame;       /* +0x7E39C */
    s8 chosenEntry;       /* +0x7E39D: the entry the player picked */
    u8 frameFade[3];      /* +0x7E39E: brightness of each of the three highlight frames */
    u8 entryCount;        /* +0x7E3A1: number of listed entries (the ring length when it is 3 or more) */
    s8 previewState[8];   /* +0x7E3A2: per entry, 0 not started, 1 reading, 2 decoded; set by previewReadStart and the
                             read callback */
    s16 fadeInTimer;      /* +0x7E3AA */
    s16 slideStartOffset; /* +0x7E3AC */
    s8 promptOpen;        /* +0x7E3AE: 1 while the confirmation prompt is open */
    s8 slideState;        /* +0x7E3AF: 0 idle, 1 the chosen panel slides up, 2 it slides back */
    s8 slideProgress;     /* +0x7E3B0: progress of that slide, 0x80 at the start and 0 at the end */
    s8 lockedWindowOpen;  /* +0x7E3B1: 1 while the locked window is open */
    s8 exitPhase;         /* +0x7E3B2: set to 2 by a soft reset and 1 on back; the loop ends when nonzero */
    u8 unmodeled_7e3b3[0x7E3C0 - 0x7E3B3];
} SceneList;
/* The offsets in the comments above are the original's. The grown PagedTable and ChoicePrompt move what follows them. */

static SceneList *gSceneListBlock;

#define gSceneList (*gSceneListBlock)

void x3_previewReadStart(s32 entry);
void x3_previewReadCallback(s32 cdReadEvent, s32 unusedArg, s32 entry);

/* CD read callback: a finished read (status 4) decodes its JPEG and marks the entry ready; the next entry's read then
 * starts while entries remain. */
void x3_previewReadCallback(s32 cdReadEvent, s32 unusedArg, s32 entry) {
    switch (cdReadEvent) {
    case -2:
    case -1: break;
    case 4:
        x3_jpegDecode(gSceneList.previewPicture[entry], gSceneList.previewFileBuffer);
        {
            /* The decoded picture goes to the image of the render services that the buffer names, which
               x3_previewPictureSubmit draws. */
            ZrImage *image = x3_picture_image(gSceneList.previewPicture[entry], SCENE_PREVIEW_WIDTH,
                                              SCENE_PREVIEW_HEIGHT);

            if (image != 0) {
                zr_image_update(image, gSceneList.previewPicture[entry]);
            }
        }
        gSceneList.previewState[entry] = 2;
        break;
    case 0:
    case 1:
    case 2:
    case 3:
    default: return;
    }
    entry++;
    if (entry < gSceneList.entryCount) {
        x3_previewReadStart(entry);
    }
}

void x3_xglCdSetReadTag(s32 slot);

/* Starts the read of the preview picture of an entry: marks it as reading, sets the CD read tag, builds the path and
 * reads the whole file into the shared preview file buffer. */
void x3_previewReadStart(s32 entry) {
    const char *previewPath;
    gSceneList.previewState[entry] = 1;
    x3_xglCdSetReadTag(entry);
    previewPath = x3_previewPathBuild(entry);
    x3_xglCdReadFile(previewPath, &gSceneList.previewFileBuffer, 1, x3_previewReadCallback);
}

extern s32 x3_xglFontGetDepthIndex(void);
extern int x3_fontColorModulateRgba(int mask);

/* Draws one decoded preview picture: the black frame behind it, then the 128 x 112 picture shown as a sprite of
 * 80 x 70 pixels at (x, y), one picture buffer a sprite, linear filter and clamped at its edges. The colour is
 * (0x80, 0x80, 0x80) with the given alpha, mixed by that alpha over what lies there ((Cs - Cd) * As + Cd), and the
 * texture's own alpha is not used. The original sent the picture to texture memory and queued the register writes of
 * that sprite. */
void x3_previewPictureSubmit(s32 x, s32 y, const void *picture, s32 colour) {
    u8 alpha;
    ZrImage *image;
    ZrState state;
    X2DrawVertex corners[2];
    s32 depth;

    alpha = colour;
    x3_fontQueueColorState(alpha << 24);
    x3_fontQueueSprite(CELL_GS_X_SNAPPED(x - 2), CELL_GS_Y_SNAPPED(y - 2), CELL_GS_X_SNAPPED(x + 0x52),
                    CELL_GS_Y_SNAPPED(y + 0x48));
    x3_fontQueueColorState((x3_u64)alpha << 24 | 0x808080);
    image = x3_picture_image(picture, SCENE_PREVIEW_WIDTH, SCENE_PREVIEW_HEIGHT);
    if (image == 0) {
        return;
    }
    depth = x3_xglFontGetDepthIndex();
    x3_draw_state(&state);
    x3_draw_blend(&state, 0, 1, 0, 1, 0x80);
    x3_draw_filter(&state, 1);
    state.clamp_u = 1;
    state.clamp_v = 1;
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = image;
    state.texture_alpha = 0;
    state.texture_function = ZR_TFX_MODULATE;
    memset(corners, 0, sizeof(corners));
    corners[0].x = X3_DRAW_X((x + 0x700) << 4);
    corners[0].y = X3_DRAW_Y((y + 0x720) << 4);
    corners[1].x = X3_DRAW_X((x + 0x750) << 4);
    corners[1].y = X3_DRAW_Y((y + 0x766) << 4);
    corners[1].u = SCENE_PREVIEW_WIDTH << 4;
    corners[1].v = SCENE_PREVIEW_HEIGHT << 4;
    corners[0].z = corners[1].z = (uint32_t)depth;
    corners[0].rgba = corners[1].rgba = (uint32_t)x3_fontColorModulateRgba(x3_xglFontGetStateMask());
    x3_draw_primitives(&state, X3_DRAW_SPRITES, corners, 2, SCENE_PREVIEW_WIDTH, SCENE_PREVIEW_HEIGHT);
}

/* Opens (openPrompt != 0) or closes the confirmation prompt of the chosen entry. Open: sets the help sheet and the
 * prompt, marks it open, starts the slide of the chosen panel and its start offset. Close: clears the open flag and
 * sends a sliding panel back (slideState 2) when it has finished sliding up, otherwise stops it. */
void x3_sceneListPromptSet(s32 openPrompt) {
    const char *playSheetText;
    const char *promptText;
    const char *stopSheetText;
    if (openPrompt != 0) {
        x3_keyGuideSetStandard(6, 0);
        playSheetText = x3_messageTextGet(0x30F);
        x3_helpLineSetText(playSheetText);
        promptText = x3_messageTextGet(0x30D);
        x3_choicePromptInit(&gSceneList.prompt, promptText, 1, 0);
        gSceneList.promptOpen = 1;
        gSceneList.slideState = 1;
        gSceneList.slideProgress = -0x80;
        gSceneList.slideStartOffset = (gSceneList.chosenEntry * 0x670) - gSceneList.scrollTarget;
        return;
    }
    x3_keyGuideSetStandard(7, 0);
    stopSheetText = x3_messageTextGet(0x30E);
    x3_helpLineSetText(stopSheetText);
    gSceneList.promptOpen = 0;
    if ((gSceneList.slideProgress >= 0) && (gSceneList.slideState == 1)) {
        gSceneList.slideState = 2;
        return;
    }
    gSceneList.slideState = 0;
}


/* Allocates and zeroes the scene list state at gSceneListBlock. Always returns 1. */
s32 x3_sceneListAlloc(void) {
    SceneList *newList;

    x3_menuDrawListInit();
    x3_pagedTablePoolInit();
    newList = x3_memPoolAlloc(sizeof(SceneList));
    gSceneListBlock = newList;
    memset(newList, 0, sizeof(SceneList));
    x3_systemMessageTableEnable();
    return 1;
}

void x3_xglPadSetDefaults(void);
s32 x3_xglCdServiceIfPending(void);
void x3_menuFrameStep(void);
void x3_memPoolFree(void *block);
void x3_sceneListShutdown(void);

/* Scene list shutdown: waits for pending CD reads, ends the background field, frees the state and clears
 * gSceneListBlock. */
void x3_sceneListShutdown(void) {
    x3_xglPadSetDefaults();
    while (x3_xglCdServiceIfPending() != 0) {
        x3_menuFrameStep();
    }
    x3_shardFieldRelease(&gSceneList.backgroundFieldBlock);
    x3_memPoolFree(gSceneListBlock);
    gSceneListBlock = 0;
}

s32 x3_storyProgressGet(void);
void x3_sceneListPromptSet(s32 openPrompt);
extern u16 x3_gSceneListEntries[][4];
void x3_sceneListSetup(void);

/* Scene list setup after the state allocation: lists the entries whose progress threshold is reached (greyed when the
 * first party has fewer than 3 members, the fourth one until progress 199), sets the scroll origin and starts the first
 * preview read. */
void x3_sceneListSetup(void) {
    PagedTable *pagedTable;
    u16 *keyFlags;
    SceneList *list;
    s32 scrollOrigin;
    s32 i;

    gSceneList.fadeInTimer = 0;
    x3_choicePromptInit(&gSceneList.prompt, 0, 0, 0);
    x3_keyGuideReset();
    x3_helpLineReset();
    pagedTable = &gSceneList.pagedTable;
    x3_pagedTableInit(pagedTable, 8);
    x3_pagedTableSetPageSizes(pagedTable, 3, 0);
    for (i = 0; i < 8; i++) {
        if (x3_storyProgressGet() >= x3_gSceneListEntries[i][2]) {
            if (x3_battleRosterEntryIdCountGet(0) < 3) {
                x3_pagedTableAppend(pagedTable, PAGED_TABLE_VALUE(i), 258);
            } else {
                x3_pagedTableAppend(pagedTable, PAGED_TABLE_VALUE(i), 2);
            }
        }
    }
    if (x3_storyProgressGet() < 199 && (x3_pagedTableGetKeyAt(pagedTable, 3) & 0x100) == 0) {
        if (pagedTable->capacity != 0) {
            keyFlags = &pagedTable->entryKeys[3].flags;
            *keyFlags |= 0x8100;
        }
    }
    gSceneList.entryCount = pagedTable->filledEntryCount;
    list = gSceneListBlock;
    pagedTable->flags |= 0x16;
    list->cursorFrame = 0;
    gSceneList.frameFade[0] = -128;
    gSceneList.frameFade[1] = 0;
    gSceneList.frameFade[2] = 0;
    scrollOrigin = gSceneList.pagedTable.cursor * 1648 - 1008;
    gSceneList.scrollPrevious = scrollOrigin;
    gSceneList.scrollTarget = scrollOrigin;
    gSceneList.scrollPosition = scrollOrigin;
    x3_sceneListPromptSet(0);
    x3_previewReadStart(0);
    x3_xglPadSetRepeat(0, 0xF000, 10, 3);
}

/* Draws the placeholder box of an entry at a row, with messageLineCount message lines starting at messageBase. */
void x3_scenePlaceholderDraw(s32 row, s32 messageBase, s32 messageLineCount, s32 colour) {
    s32 i;
    u8 alpha;

    alpha = colour >> 24;
    x3_fontQueueColorState(alpha << 24);
    x3_fontQueueSprite(0x87B8, CELL_GS_Y_SNAPPED(row + 0x19), 0x8CF8, CELL_GS_Y_SNAPPED(row + 0x63));
    x3_fontQueueColorState((x3_u64)alpha << 24 | 0x404040);
    x3_fontQueueSprite(0x87D8, CELL_GS_Y_SNAPPED(row + 0x1B), 0x8CD8, CELL_GS_Y_SNAPPED(row + 0x61));
    x3_fontQueueColorState(colour);
    row = row - messageLineCount * 8 + 64;
    for (i = 0; i < messageLineCount; i++) {
        x3_xglFontDrawRightAlignedHalfCell(0x8A58, (u16)CELL_GS_Y(row + i * 16), x3_messageTextGet(messageBase + i), 12);
    }
}

void x3_xglFontPrintTitle(void);
void x3_xglFontPrintAlphaCommand(s32 a, s32 b, s32 c);
void x3_xglFontPrintShadowEffect(s32 a, s32 b, s32 c);
void x3_xglFontPrintScaleEscape(s32 a);
void x3_xglFontSetColor(s32 r, s32 g, s32 b);

/* Fixed-point product (left * right) >> 7 as an unsigned 64-bit value. */
static inline unsigned long long alphaMul(s32 left, s32 right) {
    return (unsigned long long)(left * right) >> 7;
}

/* Draws the panel of an entry at a row: backgrounds, number, title and text lines, then its preview picture when ready
 * or the placeholder messages. */
void x3_sceneEntryPanelDraw(s32 entry, s32 row, u8 alpha) {
    FontRect rect;
    unsigned long long shade;
    s32 colour;
    u16 y;
    s32 column;

    shade = (unsigned long long)alphaMul(alpha, 0x73) << 24;
    y = CELL_GS_Y(row);
    rect.left = 0x7288;
    rect.right = 0x8D78;
    rect.top = y;
    rect.bottom = y + 0x670;
    x3_fontQueueColorState(shade | 0x221E1D);
    x3_xglFontDrawBoxBlend(&rect, 2, 0, 0);
    rect.left = 0x72C8;
    rect.top = y + 0x40;
    rect.right = rect.left + 0x1A80;
    rect.bottom = rect.top + 0x120;
    x3_fontQueueRectTwoColors(&rect, ((unsigned long long)alpha << 24) | 0x3A2827, 0x3A2827, 0x101);
    x3_fontQueueColorState(((unsigned long long)alpha << 24) | 0x804443);
    x3_xglFontDrawCharScaled(0x7348, y + 0x60, 0x2A, 0x10);
    colour = ((unsigned long long)alpha << 24) | 0x562E2D;
    x3_fontQueueColorState(colour);
    column = x3_xglFontDrawStringScaled(0x7448, y + 0x60, x3_messageTextGet(0x30C), 0x10) + 4;
    column += x3_xglFontDrawUnsignedNumber(((column << 4) + 0x7448) & 0xFFF8, y + 0x50, 0, 0xF);
    x3_xglFontDrawUnsignedNumber(((column << 4) + 0x7448) & 0xFFF8, y + 0x50, entry + 1, 0xF);
    x3_fontQueueColorState(shade | 0x423732);
    x3_fontQueueLine(0x73C8, y + 0x310, 0x86C8, y + 0x310);
    x3_fontQueueLine(0x73C8, y + 0x470, 0x86C8, y + 0x470);
    x3_fontQueueLine(0x73C8, y + 0x5D0, 0x86C8, y + 0x5D0);
    x3_xglFontPrintTitle();
    x3_xglFontPrintAlphaCommand(0x44, 0, alpha);
    x3_xglFontPrintShadowEffect(0, 0, 0);
    x3_xglFontPrintScaleEscape(0x10);
    x3_xglFontSetColor(0x80, 0x80, 0x80);
    x3_xglFontPrintIndexed(0x3F, row + 0x31, x3_messageTextGet(entry * 2 + 0x320));
    x3_xglFontPrintIndexed(0x3F, row + 0x47, x3_messageTextGet(entry * 2 + 0x321));
    if ((u8)gSceneListBlock->previewState[entry] == 2) {
        x3_previewPictureSubmit(0x17E, row + 0x1B, gSceneListBlock->previewPicture[entry], alpha);
        x3_xglFontBindAtlas();
    } else {
        x3_scenePlaceholderDraw(row, 0x264, 2, colour);
    }
}

void x3_fontQueueSpriteReset(void);
void x3_keyGuideDrawAt(s32);
void x3_fontDrawRotatedSpriteU143(ScreenPoint *pos, s32, s32, s32);

/* Returns the scene list state block. */
static inline SceneList *sceneList(void) {
    return gSceneListBlock;
}

/* Same product as alphaMul with the operands in the other order (alpha * scale >> 7). Kept separate: the operand order
 * decides the emitted code. */
static inline unsigned long long alphaMulView(s32 scale, s32 alpha) {
    return (unsigned long long)(alpha * scale) >> 7;
}

/* Draws the scene list: background field, scrolling panels, highlight frames, scroll arrows, sliding panel, prompt,
 * locked window, help window and key guide. */
void x3_sceneListDraw(void) {
    PagedTable *pagedTableView = &sceneList()->pagedTable;
    ScreenPoint sprite;
    s32 alpha;
    s32 i;
    s32 pos;
    u32 nextPos;
    s32 entry;
    s32 smoothed;
    s32 colour;
    u32 level;
    u8 levelFlagByte;
    const char *headerText;
    const char *messageText;
    u16 key;

    x3_xglFontFlush();
    x3_xglFontSetDigitStep(10);
    x3_xglFontSetAlphaScale(0x80);
    x3_fontQueueSpriteReset();
    x3_xglFontSetAlphaScale(sceneList()->fadeInTimer < 16 ? ((u8)sceneList()->fadeInTimer * 8) & 0xFF : 0x80);
    x3_shardFieldUpdate((ShardField *)&sceneList()->backgroundFieldBlock);
    x3_xglFontBindAtlas();
    x3_xglFontSetAlphaScale((0x80 - x3_colorModulateByte((u8)sceneList()->prompt.fadeIn, sceneList()->prompt.fadeOut)) &
                         0xFF);

    /* PORT: a draw run between two logic frames (x3_StepDrawRun) keeps scrollPosition at its shown value. */
    if (!x3_StepDrawRun) {
        s32 scrollBefore;

        x3_StepShownLogical(&sceneList()->scrollPosition);
        scrollBefore = sceneList()->scrollPosition;
        smoothed = scrollBefore +
                   ((scrollBefore - sceneList()->scrollPrevious) +
                    ((sceneList()->scrollTarget - scrollBefore) >> 3));
        sceneList()->scrollPosition = smoothed;
        sceneList()->scrollPrevious = smoothed;
        x3_StepShownMoved(&sceneList()->scrollPosition, X3_STEP_SHOWN_INT, &scrollBefore);
    } else {
        x3_StepShownAgain(&sceneList()->scrollPosition);
    }

    if ((u32)sceneList()->entryCount < 3) {
        pos = 0x3F0;
        for (i = 0; i < sceneList()->entryCount; i++) {
            nextPos = pos + 0x670;
            if (nextPos < 0x2270U) {
                if (pos < 0x3F0) {
                    alpha = 0x80 - ((0x3F0 - pos) >> 3);
                } else if (pos > 0x10D0) {
                    alpha = 0x80 - ((pos - 0x10D0) >> 3);
                } else {
                    alpha = 0x80;
                }
                entry = (i + sceneList()->entryCount) % sceneList()->entryCount;
                level = x3_pagedTableGetSlotByte(pagedTableView, entry);
                level >>= 1;
                level += 0x60;
                level &= 0xFF;
                levelFlagByte = x3_pagedTableGetFlagByte(pagedTableView, entry);
                colour = x3_colorModulateByte(level, levelFlagByte);
                x3_xglFontSetColorScale((colour >> sceneList()->lockedWindowOpen) & 0xFF);
                if (alpha > 0 && (sceneList()->slideState == 0 || entry != sceneList()->chosenEntry)) {
                    x3_sceneEntryPanelDraw(entry, pos >> 4, alpha);
                }
            }
            pos = nextPos;
        }
    } else {
        pos = -sceneList()->scrollPosition - sceneList()->entryCount * 0x670;
        for (i = -sceneList()->entryCount; i < sceneList()->entryCount * 2; i++) {
            nextPos = pos + 0x670;
            if (nextPos < 0x2270U) {
                if (pos < 0x3F0) {
                    alpha = 0x80 - ((0x3F0 - pos) >> 3);
                } else if (pos > 0x10D0) {
                    alpha = 0x80 - ((pos - 0x10D0) >> 3);
                } else {
                    alpha = 0x80;
                }
                entry = (i + sceneList()->entryCount) % sceneList()->entryCount;
                level = x3_pagedTableGetSlotByte(pagedTableView, entry);
                level >>= 1;
                level += 0x60;
                level &= 0xFF;
                levelFlagByte = x3_pagedTableGetFlagByte(pagedTableView, entry);
                colour = x3_colorModulateByte(level, levelFlagByte);
                x3_xglFontSetColorScale((colour >> sceneList()->lockedWindowOpen) & 0xFF);
                if (alpha > 0 && (sceneList()->slideState == 0 || entry != sceneList()->chosenEntry)) {
                    x3_sceneEntryPanelDraw(entry, pos >> 4, alpha);
                }
            }
            pos = nextPos;
        }
    }

    x3_xglFontSetColorScale(sceneList()->lockedWindowOpen != 0 ? 0x40 : 0x80);
    x3_xglFontResetState();
    sprite.x = 0x7288;
    sprite.y = 0x75E8;
    for (i = 0; i < 3; i++) {
        x3_fontQueueColorState((alphaMulView(x3_menuPulseFastGet() / 2 + 0x40, sceneList()->frameFade[i]) << 24) | 0x71802F);
        x3_fontDrawPanelFrame(&sprite, 0x1AF0, 0x670);
        sprite.y += 0x670;
    }

    if (sceneList()->entryCount >= 3) {
        x3_xglFontSetColorScale((x3_menuPulseMidGet() + 0x40) & 0xFF);
        x3_fontQueueColorState(0x80562E2D);
        sprite.x = 0x7F78;
        sprite.y = 0x74C8;
        x3_fontDrawRotatedSpriteU143(&sprite, 0, 0x110, 0x110);
        sprite.y = -0x76B8;
        x3_fontDrawRotatedSpriteU143(&sprite, 2, 0x110, 0x110);
        x3_xglFontSetColorScale(0x80);
    }

    x3_xglFontSetAlphaScale(0x80);
    if (sceneList()->slideState != 0) {
        pos = ((((sceneList()->slideStartOffset - 0x3F0) * (u8)sceneList()->slideProgress) >> 7) + 0x3F0);
        x3_sceneEntryPanelDraw(sceneList()->chosenEntry, pos >> 4, 0x80);
    }
    x3_choicePromptDraw(&sceneList()->prompt, 0, 0xAE);
    x3_xglFontSetColorScale(0x80);

    if (sceneList()->lockedWindowOpen != 0) {
        headerText = x3_messageTextGet(0x313);
        key = x3_pagedTableGetKeyAt(&sceneList()->pagedTable, sceneList()->pagedTable.cursor);
        if (key & 0x8000) {
            messageText = x3_messageTextGet(0x314);
        } else {
            messageText = x3_messageTextGet(0x312);
        }
        x3_centeredTextWindowDraw(0x100, 0xA0, headerText, messageText);
    }

    x3_xglFontSetAlphaScale(sceneList()->fadeInTimer < 16 ? ((u8)sceneList()->fadeInTimer * 8) & 0xFF : 0x80);
    x3_helpLineDrawRow(0x19F);
    x3_xglFontSetAlphaScale(0x80);
    x3_xglFontSetAlphaScale(sceneList()->fadeInTimer < 16 ? ((u8)sceneList()->fadeInTimer * 8) & 0xFF : 0x80);
    x3_keyGuideDrawAt(0x18E - x3_helpLineGetOffset());
    messageText = x3_messageTextGet(9);
    x3_helpBarDraw(0, 0xB, messageText, 0);
    x3_xglFontSetAlphaScale(0x80);
}

extern u8 x3_gSceneListChoice;
extern s8 x3_gVsyncsPerFrame;
void x3_seVoiceStartDefault(unsigned int handle);
s32 x3_menuPadConfirmPressed(void);
s32 x3_menuPadCancelPressed(void);

/* Per-frame update of the scene list: fade timer, cursor movement from the pad, highlight fades, the prompt, the locked
 * window and the slide of the chosen panel. */
void x3_sceneListUpdate(void) {
    PagedTable *cursor;
    s32 i;

    if (sceneList()->fadeInTimer < 255) {
        s16 fadeBefore = sceneList()->fadeInTimer;

        sceneList()->fadeInTimer += x3_gVsyncsPerFrame << 1;
        x3_StepShownMoved(&sceneList()->fadeInTimer, X3_STEP_SHOWN_SHORT, &fadeBefore);
    }
    cursor = &sceneList()->pagedTable;
    x3_pagedTableAnimateSlots(cursor);
    if (sceneList()->promptOpen == 0 && sceneList()->lockedWindowOpen == 0) {
        if (sceneList()->entryCount < 3) {
            if ((x3_menuPadStatusGet()->pressed & 0x1000) || (x3_menuPadStatusGet()->pressed & 0x4000)) {
                if (sceneList()->entryCount >= 2) {
                    x3_pagedTableMoveCursor(cursor, 1);
                    sceneList()->cursorFrame ^= 1;
                    x3_seVoiceStartDefault(1);
                }
            }
        } else {
            if ((x3_menuPadStatusGet()->repeated & 0x1000) && !(x3_menuPadStatusGet()->held & 0x4000) &&
                (cursor->cursor != 0 || (x3_menuPadStatusGet()->pressed & 0x1000))) {
                x3_pagedTableMoveCursor(cursor, -1);
                if (sceneList()->cursorFrame > 0) {
                    sceneList()->cursorFrame -= 1;
                } else {
                    sceneList()->scrollTarget -= 0x670;
                }
                cursor->firstVisible =
                    (cursor->cursor - sceneList()->cursorFrame + sceneList()->entryCount) % sceneList()->entryCount;
                if (cursor->cursor == sceneList()->entryCount - 1) {
                    sceneList()->scrollPosition += sceneList()->entryCount * 0x670;
                    sceneList()->scrollPrevious += sceneList()->entryCount * 0x670;
                    sceneList()->scrollTarget += sceneList()->entryCount * 0x670;
                }
                x3_seVoiceStartDefault(1);
            }
            if ((x3_menuPadStatusGet()->repeated & 0x4000) && !(x3_menuPadStatusGet()->held & 0x1000) &&
                (cursor->cursor != sceneList()->entryCount - 1 || (x3_menuPadStatusGet()->pressed & 0x4000))) {
                x3_pagedTableMoveCursor(cursor, 1);
                if (sceneList()->cursorFrame < 2) {
                    sceneList()->cursorFrame += 1;
                } else {
                    sceneList()->scrollTarget += 0x670;
                }
                cursor->firstVisible =
                    (cursor->cursor - sceneList()->cursorFrame + sceneList()->entryCount) % sceneList()->entryCount;
                if (cursor->cursor == 0) {
                    sceneList()->scrollPosition -= sceneList()->entryCount * 0x670;
                    sceneList()->scrollPrevious -= sceneList()->entryCount * 0x670;
                    sceneList()->scrollTarget -= sceneList()->entryCount * 0x670;
                }
                x3_seVoiceStartDefault(1);
            }
        }
    }
    for (i = 0; i < 3; i++) {
        u8 fadeBefore = sceneList()->frameFade[i];

        if (sceneList()->cursorFrame == i) {
            if ((s8)sceneList()->frameFade[i] >= 0) {
                sceneList()->frameFade[i] = (u8)(sceneList()->frameFade[i] + (u8)x3_gVsyncsPerFrame * 0x10);
            }
        } else if ((u8)sceneList()->frameFade[i] != 0) {
            sceneList()->frameFade[i] = (u8)(sceneList()->frameFade[i] - (u8)x3_gVsyncsPerFrame * 0x10);
        }
        x3_StepShownMoved(&sceneList()->frameFade[i], X3_STEP_SHOWN_BYTE, &fadeBefore);
    }
    if (sceneList()->lockedWindowOpen != 0) {
        if (x3_menuPadConfirmPressed() != 0 || x3_menuPadCancelPressed() != 0) {
            sceneList()->lockedWindowOpen = 0;
            x3_sceneListPromptSet(0);
            x3_seVoiceStartDefault(8);
        } else if (x3_menuPadStatusGet()->pressed & 0x10) {
            sceneList()->exitPhase = 1;
            x3_seVoiceStartDefault(7);
        }
    } else if (sceneList()->promptOpen != 0) {
        if (x3_choicePromptUpdate(&sceneList()->prompt, 1) != 0) {
            if (sceneList()->prompt.state == 0) {
                x3_gSceneListChoice = sceneList()->chosenEntry;
                sceneList()->exitPhase = 2;
                x3_seVoiceStartDefault(2);
            } else {
                x3_seVoiceStartDefault(8);
            }
            x3_sceneListPromptSet(0);
        }
    } else {
        x3_choicePromptUpdate(&sceneList()->prompt, 0);
        if (x3_menuPadConfirmPressed() != 0) {
            if (x3_pagedTableGetKeyAt(&sceneList()->pagedTable, sceneList()->pagedTable.cursor) & 0x100) {
                sceneList()->lockedWindowOpen = 1;
                x3_keyGuideSetStandard(7, 0);
                x3_seVoiceStartDefault(3);
            } else {
                sceneList()->chosenEntry = sceneList()->pagedTable.cursor;
                x3_sceneListPromptSet(1);
                x3_seVoiceStartDefault(2);
            }
        } else if (x3_menuPadCancelPressed() != 0 || (x3_menuPadStatusGet()->pressed & 0x10)) {
            sceneList()->exitPhase = 1;
            x3_seVoiceStartDefault(7);
        }
    }
    if (sceneList()->slideState == 1 && (u8)sceneList()->slideProgress != 0) {
        u8 slideBefore = (u8)sceneList()->slideProgress;

        sceneList()->slideProgress = (s8)((u8)sceneList()->slideProgress - (u8)x3_gVsyncsPerFrame * 0x10);
        x3_StepShownMoved(&sceneList()->slideProgress, X3_STEP_SHOWN_BYTE, &slideBefore);
    } else if (sceneList()->slideState == 2) {
        if (sceneList()->slideProgress >= 0) {
            u8 slideBefore = (u8)sceneList()->slideProgress;

            sceneList()->slideProgress = (s8)((u8)sceneList()->slideProgress + (u8)x3_gVsyncsPerFrame * 0x10);
            x3_StepShownMoved(&sceneList()->slideProgress, X3_STEP_SHOWN_BYTE, &slideBefore);
        } else {
            u8 stateBefore = (u8)sceneList()->slideState;

            sceneList()->slideState = 0;
            x3_StepShownMoved(&sceneList()->slideState, X3_STEP_SHOWN_BYTE_HELD, &stateBefore);
        }
    }
    x3_keyGuideUpdate();
    x3_helpLineUpdate();
}

s32 x3_menuPadSoftReset(void);
void x3_gameAbortRequest(void);
void x3_menuTransitionBegin(s32 command);
void x3_menuTransitionEnd(void);
void x3_pxyEnableFlag8(void);
s32 x3_sceneListRunLoop();

/* Scene list main loop: runs sceneListUpdate until the exit phase is set, sending the swap-word commands; returns 0. */
s32 x3_sceneListRunLoop(void) {
    for (;;) {
        /* PORT: a frame without the start of a logic frame draws the scene list again (main/step_loop.h). */
        if (!x3_menuStepLoopFrameBegin()) {
            x3_menuStepLoopDrawRun(x3_sceneListDraw);
            continue;
        }
        x3_sceneListUpdate();
        if (x3_menuPadSoftReset()) {
            x3_gameAbortRequest();
            gSceneList.exitPhase = 2;
        }
        if (gSceneList.exitPhase != 0) {
            x3_menuTransitionBegin((gSceneList.exitPhase == 2) ? 30 : 5);
        }
        x3_pxyEnableFlag8();
        x3_menuDrawListAdd(x3_sceneListDraw);
        if (gSceneList.exitPhase != 0) {
            x3_menuStepLoopLeave();
            x3_menuFrameStep();
            break;
        }
        x3_menuStepLoopFrameEnd();
    }
    x3_menuTransitionEnd();
    return 0;
}

s32 x3_sceneListPipeline();

/* Runs the scene list: opens the screen with one vsync per frame and a private pool, then enters the place of the entry
 * picked in gSceneListChoice (0xFF when none). Returns the loop result. */
s32 x3_sceneListRun(void) {
    s32 loopResult;
    s32 savedVsyncs;
    u32 entryWord;
    const u16 *entryRecord;

    savedVsyncs = x3_gVsyncsPerFrame;
    x3_gVsyncsPerFrame = 1;
    x3_memPoolInit(x3_memWindowAt(X3_WIN_MENU_POOL), 0x100000);
    x3_gSceneListChoice = -1;
    loopResult = x3_sceneListPipeline();
    x3_pagedTablePoolShutdown();
    x3_memPoolReset();
    x3_gVsyncsPerFrame = savedVsyncs;
    if (x3_gSceneListChoice != 0xFF) {
        /* A record is four 16-bit words: [0] place (bits 0..13) and roster selector (bits 14..15),
         * [1] entry marker, [2] story progress threshold, [3] unused. */
        entryRecord = x3_gSceneListEntries[x3_gSceneListChoice];
        entryWord = entryRecord[0] | ((u32)entryRecord[1] << 16);
        x3_sceneEnterWithReturn(entryWord & 0x3FFF, (s16)entryRecord[1], (entryWord >> 0xE) & 3);
    }
    return loopResult;
}

s32 x3_sceneListAlloc();

/* Runs the scene list screen: allocates the state (-1 when that fails), starts the background field and sound 0xB, runs
 * setup and the loop and shuts down. Returns the loop result. */
s32 x3_sceneListPipeline(void) {
    s32 loopResult;

    if (x3_sceneListAlloc() == 0) {
        return -1;
    }
    x3_shardFieldInit(&gSceneList.backgroundFieldBlock);
    x3_seVoiceStartDefault(0xB);
    x3_sceneListSetup();
    loopResult = x3_sceneListRunLoop();
    x3_sceneListShutdown();
    return loopResult;
}

u16 x3_gSceneListEntries[][4] = {{1010, 1, 0, 0},     {1150, 101, 102, 0},  {1810, 100, 102, 0}, {18494, 3, 116, 0},
                              {2670, 101, 257, 0}, {20094, 101, 269, 0}, {3830, 100, 284, 0}, {20394, 100, 314, 0}};

u8 x3_gSceneListChoice = 0xFF;
s32 x3_gSceneListUnusedWord = 0;
