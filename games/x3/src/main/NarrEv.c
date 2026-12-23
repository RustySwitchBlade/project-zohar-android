#include "common.h"
#include "main/sound_driver.h"
#include "main/xgl_render.h"
#include "main/step_loop.h"
#include "main/xgl_thread.h"
#include "main/xgl_pad.h"
#include "main/xgl_cd.h"
#include "main/xgl_font.h"
#include "main/xgl_jpeg.h"
#include "main/xglDebugFile.h"
#include "main/pxyProfile.h"
#include "main/poolBlock.h"
#include "x3_draw.h"
#include "x3_memory.h"
#include "x3_picture.h"

/* The narrated picture shows of the Data mode (the summaries of the earlier episodes) and the cat picture test of the
 * developer menu: JPEG pictures that fade over the screen while the text of the cut appears line by line.
 *
 * Port: the original sent each decoded picture to the work page of picture memory with a transfer packet and drew it
 * with a sprite packet of its own. Here the decoded pixels go into a runtime image (x3_picture.h) and the sprites are
 * draws of x3_draw.h with the same blend, tests and corners. The episode state, which the original kept in a table
 * and the six words after it, is one struct. The pictures of a cut are records with real pointers. The fixed places
 * of the original (the read pages at 0xEE0000 and 0xFC0000 and the decode page at 0xE00000 of the test, the line
 * work area in the scratchpad) are the places of x3_memory.h that stand for them. */

#pragma STDC FP_CONTRACT OFF

/* The picture size of the shows: every decoded picture is drawn as 512 x 448 texels. */
#define NARR_EV_PICTURE_WIDTH 512
#define NARR_EV_PICTURE_HEIGHT 448
/* The bytes of one decoded picture (512 x 448 at 32 bits). */
#define NARR_EV_DECODE_BYTES 0xE0000
/* The size of one text block of a cut and the number of pictures of a cut. */
#define NARR_EV_TEXT_STRIDE 0x7EC
#define NARR_EV_PICTURES 4
/* The logo, a TIM2 picture of 136 x 90 at 32 bits, as the original's transfer took it. */
#define NARR_EV_LOGO_WIDTH 136
#define NARR_EV_LOGO_HEIGHT 90
/* The depth of the sprites (the whole 24 bits). */
#define NARR_EV_DEPTH 0xFFFFFF
/* The final packet callback the show installs: the slot at +0x44 of the render state block. */
#define NARR_EV_FRAME_CALLBACK_SLOT ((0x44 - 0x1C) / 4)

/* The places of the cat picture test in upper memory. */
#define NARR_EV_TEST_DECODE_ADDRESS 0x00E00000u
#define NARR_EV_TEST_PAGE_0_ADDRESS 0x00EE0000u
#define NARR_EV_TEST_PAGE_1_ADDRESS 0x00FC0000u

/* One picture of a cut (0x90 bytes in the original): the JPEG file, its decode request and the decoded pixels, the
 * rectangle it is drawn to, the start of its fade, the fade step and the current alpha, and its file name. */
typedef struct NarrEvPicture {
    u8 *image;                /* +0x00: the JPEG file */
    JpegDecodeControl decode; /* +0x04 */
    u8 *decoded;              /* +0x24: the decoded pixels, 512 x 448 */
    u8 unk_28[8];
    f32 x0; /* +0x30: the corners in pixels of the picture */
    f32 y0;
    f32 x1;
    f32 y1;
    s32 startTime;          /* +0x40: the cut time the fade starts at */
    f32 rate;               /* +0x44: alpha added per frame */
    f32 level;              /* +0x48: the alpha, up to 128 */
    char fileName[0x44];    /* +0x4C */
    unsigned char uploaded; /* port: the image holds the decoded pixels */
} NarrEvPicture;

/* One cut (0x290 bytes in the original): its pictures and the name of its narration track. */
typedef struct NarrEvCut {
    u32 pictureCount; /* the #IMG_READ lines of the cut */
    u8 unk_04[0xC];
    NarrEvPicture pictures[NARR_EV_PICTURES];
    char adxName[0x40]; /* +0x250: "NULL" for none */
} NarrEvCut;

/* The episode state (g_sEpisode): the table and the six words that follow it in the original. */
typedef struct NarrEvEpisode {
    s32 elapsedTicks;       /* +0x00: the cut timer, advanced by narrEvIncrementCounter */
    u32 cutCount;           /* +0x04: #MAXCUT */
    u32 cutIndex;           /* +0x08: the current cut */
    NarrEvCut *cuts;        /* +0x0C */
    char *scriptBuffer;     /* +0x10 */
    char mesFile[0x40];     /* +0x14: #MESFILE */
    s32 messageCount;       /* +0x54 */
    char *messages;         /* +0x58: one text block of NARR_EV_TEXT_STRIDE bytes per cut */
    char *textWork;         /* +0x5C: the 0x1000-byte text of the lines shown */
    s32 timer;              /* +0x60: frames of the newest line */
    u8 *soundBuffer;        /* +0x64 */
    s32 waitAfterNarration; /* +0x68 */
    s32 paused;             /* +0x6C */
    u8 *logo;               /* +0x70: the logo file (TIM2) */
    void *pendingCall;      /* +0x74 */
} NarrEvEpisode;

static NarrEvEpisode sNarrEvEpisode;
static int sNarrEvRunning;

int x3_narrEvIsRunning(void) {
    return sNarrEvRunning;
}

extern s8 x3_gNarrEvPictureAlpha;
extern s32 x3_gNarrEvOriginX;
extern s32 x3_gNarrEvOriginY;
extern s32 x3_gNarrEvSpriteOffsetX;
extern s32 x3_gNarrEvSpriteOffsetY;
extern s32 x3_gNarrEvPictureWidth;
extern s32 x3_gNarrEvPictureHeight;
extern s32 x3_gNarrEvVisibleLines;
extern PadRecord x3_PadData[2];

void x3_xglSleep(void);
void x3_xglRenderClearDepth(void);
s32 x3_xglCdServiceIfPending(void);
void x3_assertFailed(const char *message, const char *file, int line);
void *x3_soundWorkSource(s32 soundSlotNumber, void *workBuffer, s32 workBufferSize);
unsigned int x3_soundWorkBufferSize(unsigned int entryCount);
int x3_soundSlotStatus(int soundSlotNumber);

/* Stores alpha in gNarrEvPictureAlpha, the fade alpha of the test picture. */
void x3_narrEvSetPictureAlpha(s8 alpha) {
    x3_gNarrEvPictureAlpha = alpha;
}

/* Draws the 512 x 448 picture at pixels as one sprite from (x0, y0) to (x1, y1), corners in sixteenths of a pixel with
 * the drawing origin added, as the original's sprite took them. The blend is (source - destination) * fix / 128 +
 * destination, the depth test always passes and nothing is written to depth. image_key names the image, and
 * *uploaded says whether it already holds the pixels. */
static void narrEvDrawPicture(const void *image_key, const u8 *pixels, unsigned char *uploaded, s32 x0, s32 y0, s32 x1,
                              s32 y1, int fix) {
    ZrImage *image;
    ZrState state;
    X3DrawVertex corners[2];

    image = x3_picture_image(image_key, NARR_EV_PICTURE_WIDTH, NARR_EV_PICTURE_HEIGHT);
    if (image == 0 || pixels == 0) {
        return;
    }
    if (*uploaded == 0) {
        zr_image_update(image, pixels);
        *uploaded = 1;
    }
    x3_draw_state(&state);
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = image;
    state.texture_function = ZR_TFX_MODULATE;
    state.texture_alpha = 1;
    state.clamp_u = 1;
    state.clamp_v = 1;
    x3_draw_blend(&state, 0, 1, 2, 1, fix);
    x3_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
    x3_draw_depth_write(&state, 0);
    memset(corners, 0, sizeof(corners));
    corners[0].x = X3_DRAW_X(x0);
    corners[0].y = X3_DRAW_Y(y0);
    corners[0].z = NARR_EV_DEPTH;
    corners[0].rgba = 0x80808080;
    corners[1].x = X3_DRAW_X(x1);
    corners[1].y = X3_DRAW_Y(y1);
    corners[1].z = NARR_EV_DEPTH;
    corners[1].rgba = 0x80808080;
    corners[1].u = NARR_EV_PICTURE_WIDTH * 16;
    corners[1].v = NARR_EV_PICTURE_HEIGHT * 16;
    x3_draw_primitives(&state, X3_DRAW_SPRITES, corners, 2, NARR_EV_PICTURE_WIDTH, NARR_EV_PICTURE_HEIGHT);
}

/* The read-and-decode job of the test pictures: the decode request, the two pages the files are read into, the page
 * the next read goes to and the flags (bit 0: a read has finished). */
typedef struct NarrEvReadJob {
    JpegDecodeControl request; /* +0x00: jpegBytes is the page read, decodedBuffer the decode page */
    u8 *pageBufferAddress[2];  /* +0x20 */
    u8 *loadTarget;            /* +0x28 */
    u8 unk_2C[4];
    s32 pageBufferIndex;    /* +0x30: toggled after every decode */
    s32 completionFlags;    /* +0x34 */
    unsigned char uploaded; /* port: the image holds the decoded pixels */
} NarrEvReadJob;

static NarrEvReadJob sNarrEvReadJob;

/* Draws the decoded test picture at imageAddress with the alpha in gNarrEvPictureAlpha, then advances that alpha by 3,
 * wrapping to -128 once it passes 128. */
void x3_narrEvPushPictureGif(u8 *imageAddress) {
    s32 nextAlpha;

    narrEvDrawPicture(&sNarrEvReadJob, imageAddress, &sNarrEvReadJob.uploaded,
                      ((x3_gNarrEvOriginX + x3_gNarrEvSpriteOffsetX) << 4) - 8,
                      ((x3_gNarrEvOriginY + x3_gNarrEvSpriteOffsetY) << 4) - 9,
                      ((x3_gNarrEvOriginX + x3_gNarrEvPictureWidth) << 4) - 8,
                      ((x3_gNarrEvOriginY + x3_gNarrEvPictureHeight) << 4) - 9, (u8)x3_gNarrEvPictureAlpha);
    nextAlpha = (u8)x3_gNarrEvPictureAlpha + 3;
    if ((u8)nextAlpha >= 129) {
        x3_gNarrEvPictureAlpha = -128;
    } else {
        x3_gNarrEvPictureAlpha = nextAlpha;
    }
}

/* Resets the read job and points it at the two page buffers (0xEE0000, 0xFC0000) and the decode page (0xE00000). */
void x3_narrEvReadJobReset(void) {
    memset(&sNarrEvReadJob, 0, sizeof(sNarrEvReadJob));
    sNarrEvReadJob.pageBufferAddress[0] = x3_memUpperAt(NARR_EV_TEST_PAGE_0_ADDRESS);
    sNarrEvReadJob.pageBufferAddress[1] = x3_memUpperAt(NARR_EV_TEST_PAGE_1_ADDRESS);
    sNarrEvReadJob.request.decodedBuffer = x3_memUpperAt(NARR_EV_TEST_DECODE_ADDRESS);
    sNarrEvReadJob.loadTarget = sNarrEvReadJob.pageBufferAddress[0];
    sNarrEvReadJob.pageBufferIndex = 0;
    sNarrEvReadJob.completionFlags = 0;
}

/* Waits until the CD service is idle, starts the read of name into the load page and marks the read done. */
void x3_narrEvReadFileBlocking(const char *name) {
    while (x3_xglCdServiceIfPending() != 0) {
    }
    x3_xglCdReadFile(name, sNarrEvReadJob.loadTarget, 1, 0);
    sNarrEvReadJob.completionFlags |= 1;
}

/* Once the CD read is done, decodes the JPEG it loaded, flips the page buffer and points the next read at it. */
void x3_narrEvReadJobDecodeNext(void) {
    s32 pageBufferIndex;
    u8 *nextPage;
    NarrEvReadJob *job;

    if (x3_xglCdServiceIfPending() == 0 && (sNarrEvReadJob.completionFlags & 1) != 0) {
        sNarrEvReadJob.request.jpegBytes = sNarrEvReadJob.loadTarget;
        x3_pxyProfileBegin("DecodeJpeg");
        x3_xglJpegDecode(&sNarrEvReadJob.request);
        x3_pxyProfileEnd("DecodeJpeg");
        sNarrEvReadJob.uploaded = 0;
        if (sNarrEvReadJob.pageBufferIndex != 0) {
            sNarrEvReadJob.pageBufferIndex = 0;
        } else {
            sNarrEvReadJob.pageBufferIndex = 1;
        }
        job = &sNarrEvReadJob;
        pageBufferIndex = job->pageBufferIndex;
        nextPage = job->pageBufferAddress[pageBufferIndex];
        job->completionFlags &= ~1;
        job->loadTarget = nextPage;
        x3_narrEvSetPictureAlpha(0);
    }
}

/* Draws the decoded picture of the read job. */
void x3_narrEvPushJobPicture(void) {
    x3_narrEvPushPictureGif(sNarrEvReadJob.request.decodedBuffer);
}

extern s32 x3_gNarrEvTypeCount;
extern s32 x3_gNarrEvUseAlternateText;
extern const char x3_gNarrEvTestTextDefault[];
extern const char x3_gNarrEvTestTextAlternate[];
extern const char x3_gNarrEvTextStyle[];
extern char x3_gNarrEvTestTextBuffer[];

/* An untextured sprite over the 512 x 448 picture from the drawing origin (corners -8 and -9 sixteenths off, as the
 * original's), with the state given. */
static void narrEvFillScreen(const ZrState *state, uint32_t rgba) {
    ZrState fillState = *state;
    X3DrawVertex corners[2];

    fillState.anchor = ZR_ANCHOR_FILL;
    fillState.area_scaled = 1;
    memset(corners, 0, sizeof(corners));
    corners[0].x = X3_DRAW_X((x3_gNarrEvOriginX * 16) - 8);
    corners[0].y = X3_DRAW_Y((x3_gNarrEvOriginY * 16) - 9);
    corners[0].z = NARR_EV_DEPTH;
    corners[0].rgba = rgba;
    corners[1].x = X3_DRAW_X((x3_gNarrEvOriginX * 16) + 0x1FF8);
    corners[1].y = X3_DRAW_Y((x3_gNarrEvOriginY * 16) + 0x1BF7);
    corners[1].z = NARR_EV_DEPTH;
    corners[1].rgba = rgba;
    x3_draw_primitives(&fillState, X3_DRAW_SPRITES, corners, 2, 0, 0);
}

/* Test loop of the cat pictures (_prog/iwase): clears the screen, then streams cat.jpg and cat2.jpg while it types
 * the test text (gNarrEvTestTextDefault or gNarrEvTestTextAlternate) into gNarrEvTestTextBuffer, until SELECT is held
 * and START pressed (0x08000100). */
void x3_narrEvCatPictureTest(void) {
    ZrState state;
    s32 frameCounter;
    s32 i;
    const char *sourceText;
    char *visibleText;
    const char *defaultText;
    const char *alternateText;

    defaultText = x3_gNarrEvTestTextDefault;
    alternateText = x3_gNarrEvTestTextAlternate;
    frameCounter = 0;
    /* The original cleared the picture with one black sprite in a packet of its own. */
    x3_draw_state(&state);
    narrEvFillScreen(&state, 0);
    x3_xglSleep();
    x3_xglRenderClearDepth();
    x3_narrEvReadJobReset();
    x3_narrEvReadFileBlocking("_prog/iwase/cat.jpg");
    if ((x3_PadData[0].heldAndPressed & 0x08000100) != 0x08000100) {
        do {
            if (frameCounter == 60) {
                x3_narrEvReadFileBlocking("_prog/iwase/cat2.jpg");
            } else if (frameCounter == 0) {
                x3_narrEvReadFileBlocking("_prog/iwase/cat.jpg");
            }
            frameCounter += 1;
            if (frameCounter >= 121) {
                frameCounter = 0;
            }
            if (x3_PadData[0].pressed & 0x10) {
                x3_narrEvReadFileBlocking("_prog/iwase/cat.jpg");
            }
            if (x3_PadData[0].pressed & 0x40) {
                x3_narrEvReadFileBlocking("_prog/iwase/cat2.jpg");
            }
            visibleText = x3_gNarrEvTestTextBuffer;
            x3_narrEvReadJobDecodeNext();
            x3_narrEvPushJobPicture();
            sourceText = alternateText;
            if (x3_gNarrEvUseAlternateText == 0) {
                sourceText = defaultText;
            }
            memset(visibleText, 0, 256);
            for (i = 0; i < x3_gNarrEvTypeCount; i++) {
                if (*sourceText == 0) {
                    *visibleText = *sourceText;
                    break;
                }
                if (*sourceText == '\n') {
                    *visibleText++ = *sourceText++;
                } else {
                    *visibleText++ = *sourceText++;
                    *visibleText++ = *sourceText++;
                }
            }
            x3_xglFontPrint(20, 30, 0xFFFFFF, x3_gNarrEvTextStyle);
            x3_xglFontPrintDirect(x3_gNarrEvTestTextBuffer);
            x3_gNarrEvTypeCount++;
            if (x3_gNarrEvTypeCount >= 64) {
                x3_gNarrEvTypeCount = 0;
                if (x3_gNarrEvUseAlternateText != 0) {
                    x3_gNarrEvUseAlternateText = 0;
                } else {
                    x3_gNarrEvUseAlternateText = 1;
                }
            }
            x3_xglSleep();
        } while ((x3_PadData[0].heldAndPressed & 0x08000100) != 0x08000100);
    }
}

const char x3_gNarrEvTestTextDefault[40] = {186, 199, 182, 175, 164, 206, 192, 239, 187, 206, 164, 203, 161, 162,
                                            10,  186, 199, 182, 175, 164, 206, 165, 181, 165, 208, 165, 164, 165,
                                            208, 165, 235, 165, 213, 161, 188, 165, 201, 161, 163, 0};
const char x3_gNarrEvTestTextAlternate[72] = {165, 171, 165, 237, 165, 234, 161, 188, 165, 225, 165, 164, 165, 200, 10,
                                              192, 184, 164, 173, 200, 180, 164, 173, 164, 191, 164, 164, 164, 202, 164,
                                              233, 161, 162, 191, 169, 164, 217, 164, 235, 164, 179, 164, 200, 164, 192,
                                              161, 163, 10,  10,  165, 202, 165, 236, 164, 206, 165, 198, 165, 185, 165,
                                              200, 164, 199, 164, 185, 161, 163, 0,   0,   0,   0,   0};
const char x3_gNarrEvTextStyle[48] = "$bg3;$prop1;$han1;$xx0,36;$xx1,8;$xx2,0;";

/* Returns the number of CR LF line ends in the zero-terminated script text. */
s32 x3_narrEvCountLineEnds(const char *text) {
    s32 lineEndCount;

    lineEndCount = 0;
    while (*text != 0) {
        if (*text == 13) {
            if (text[1] == 10) {
                lineEndCount++;
            }
        }
        text++;
    }
    return lineEndCount;
}

extern const char x3_gNarrEvEmptyString[];

/* Resets the pictures of a cut: no picture, the whole 512 x 448 rectangle, fade step 25.6, alpha 0, start time 0 and an
 * empty file name. */
void x3_narrEvResetEnvelopeTable(NarrEvCut *cut) {
    s32 recordNumber;
    f32 pictureWidth = 512.0f;
    f32 pictureHeight = 448.0f;
    f32 defaultRate = 25.6f;

    cut->pictureCount = 0;
    for (recordNumber = 0; recordNumber < NARR_EV_PICTURES; recordNumber++) {
        cut->pictures[recordNumber].image = 0;
        cut->pictures[recordNumber].y0 = 0;
        cut->pictures[recordNumber].x1 = pictureWidth;
        cut->pictures[recordNumber].y1 = pictureHeight;
        cut->pictures[recordNumber].x0 = 0;
        cut->pictures[recordNumber].rate = defaultRate;
        cut->pictures[recordNumber].level = 0;
        cut->pictures[recordNumber].startTime = 0;
        cut->pictures[recordNumber].fileName[0] = x3_gNarrEvEmptyString[0];
        cut->pictures[recordNumber].decoded = 0;
        cut->pictures[recordNumber].uploaded = 0;
    }
}

/* Resets the episode state to its start (the message file name comes from gNarrEvEmptyString). */
void x3_narrEvResetEntryTable(NarrEvEpisode *episode) {
    episode->elapsedTicks = 0;
    episode->cutCount = 0;
    episode->cutIndex = 0;
    episode->cuts = 0;
    episode->timer = 0;
    episode->waitAfterNarration = 0;
    episode->paused = 0;
    episode->logo = 0;
    episode->mesFile[0] = x3_gNarrEvEmptyString[0];
}

/* Draws the logo, a TIM2 file at pictureHeader: the 136 x 90 pixels behind the picture header (its size is the u16 at
 * +0x1C of the file) as a sprite at the bottom left of the picture, blended by the logo's own alpha. The original sent
 * the pixels to the work page with a transfer packet first. */
void x3_narrEvUploadPicture(u8 *pictureHeader) {
    static const u8 *uploadedLogo;
    ZrImage *image;
    ZrState state;
    X3DrawVertex corners[2];
    u8 *pictureData;
    u16 headerSize;

    pictureData = pictureHeader + 16;
    memcpy(&headerSize, pictureData + 12, sizeof(headerSize));
    pictureData += headerSize;
    image = x3_picture_image(pictureHeader, NARR_EV_LOGO_WIDTH, NARR_EV_LOGO_HEIGHT);
    if (image == 0) {
        return;
    }
    if (uploadedLogo != pictureHeader) {
        zr_image_update(image, pictureData);
        uploadedLogo = pictureHeader;
    }
    x3_draw_state(&state);
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = image;
    state.texture_function = ZR_TFX_MODULATE;
    state.texture_alpha = 1;
    state.clamp_u = 1;
    state.clamp_v = 1;
    x3_draw_blend(&state, 0, 1, 0, 1, 0x80);
    x3_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
    x3_draw_depth_write(&state, 0);
    memset(corners, 0, sizeof(corners));
    corners[0].x = X3_DRAW_X((x3_gNarrEvOriginX << 4) + 72);
    corners[0].y = X3_DRAW_Y((x3_gNarrEvOriginY << 4) + 5735);
    corners[0].z = NARR_EV_DEPTH;
    corners[0].rgba = 0x80808080;
    corners[1].x = X3_DRAW_X((x3_gNarrEvOriginX << 4) + 2248);
    corners[1].y = X3_DRAW_Y((x3_gNarrEvOriginY << 4) + 7175);
    corners[1].z = NARR_EV_DEPTH;
    corners[1].rgba = 0x80808080;
    corners[1].u = 0x880;
    corners[1].v = 0x5A0;
    x3_draw_primitives(&state, X3_DRAW_SPRITES, corners, 2, NARR_EV_LOGO_WIDTH, NARR_EV_LOGO_HEIGHT);
}

/* The sixteenths of a corner as the original computed them: (origin + offset) * 16 + bias in floats, converted
 * to an unsigned 64-bit value. */
static s32 narrEvCorner(s32 origin, f32 offset, f32 bias) {
    return (s32)zgs_console_to_ulong(((f32)origin + offset) * 16.0f + bias);
}

/* Draws one picture of a cut: its decoded pixels as a sprite over its rectangle with the alpha of its fade. */
void x3_narrEvDrawEnvelopeSprite(NarrEvPicture *picture) {
    /* B52: a cut whose #IMG_READ slots leave a gap drew a picture that was never read (from address 0).
     * Here such a picture is not drawn. */
    if (picture->decoded == 0) {
        return;
    }
    narrEvDrawPicture(
        picture->decoded, picture->decoded, &picture->uploaded, narrEvCorner(x3_gNarrEvOriginX, picture->x0, -8.0f),
        narrEvCorner(x3_gNarrEvOriginY, picture->y0, -9.0f), narrEvCorner(x3_gNarrEvOriginX, picture->x1, -8.0f),
        narrEvCorner(x3_gNarrEvOriginY, picture->y1, -9.0f), (s32)picture->level);
}

/* Steps the pictures of a cut at time: each picture whose start time has been reached is drawn and its alpha rises by
 * its fade step, up to 128. */
void x3_narrEvEnvelopeTableUpdate(NarrEvCut *cut, s32 time) {
    f32 level;
    u32 pictureIndex;
    NarrEvPicture *picture;

    for (pictureIndex = 0; pictureIndex < cut->pictureCount && pictureIndex < NARR_EV_PICTURES; pictureIndex++) {
        picture = &cut->pictures[pictureIndex];
        if (time >= picture->startTime) {
            if (!x3_StepShownNoting()) {
                x3_narrEvDrawEnvelopeSprite(picture);
                level = picture->level + picture->rate;
                picture->level = level;
                if (level > 128.0f) {
                    picture->level = 128.0f;
                }
            } else {
                if (!x3_StepDrawRun) {
                    f32 levelBefore;

                    x3_StepShownLogical(&picture->level);
                    levelBefore = picture->level;
                    level = levelBefore + picture->rate;
                    picture->level = level;
                    if (level > 128.0f) {
                        picture->level = 128.0f;
                    }
                    x3_StepShownMoved(&picture->level, X3_STEP_SHOWN_FLOAT, &levelBefore);
                } else {
                    x3_StepShownAgain(&picture->level);
                }
                x3_narrEvDrawEnvelopeSprite(picture);
            }
        }
    }
}

/* Frees the file and the decoded pixels of every loaded picture of a cut and clears the picture. */
void x3_narrEvReleaseSlots(NarrEvCut *cut) {
    int i;

    for (i = 0; i < NARR_EV_PICTURES; i++) {
        NarrEvPicture *picture = &cut->pictures[i];
        if (picture->image != 0) {
            x3_poolBlockFree(picture->image);
            picture->image = 0;
            x3_picture_release(picture->decoded);
            x3_poolBlockFree(picture->decoded);
            picture->decoded = 0;
            picture->level = 0;
            picture->uploaded = 0;
        }
    }
}

/* Allocates a buffer for the file (rounded up to 2 KiB), stores its address in *outLoadedAddr and reads the file in. */
void x3_narrEvLoadFile(u8 **outLoadedAddr, const char *name) {
    u8 *loadedAddr;
    s32 fileSize;

    fileSize = x3_xglCdGetFileSize(name);
    loadedAddr = x3_poolBlockAlloc((fileSize + 0x800) & ~0x7FF);
    *outLoadedAddr = loadedAddr;
    if (loadedAddr == 0) {
        x3_assertFailed("(*ppLogoImage)", "NarrEv.euc.c", 0x260);
    }
    x3_xglCdReadFile(name, *outLoadedAddr, 0, 0);
}

/* Builds the decode request of a loaded picture and runs the JPEG decoder on it. */
void x3_narrEvDecodeSlot(NarrEvPicture *picture) {
    if (picture->image != 0) {
        memset(&picture->decode, 0, sizeof(picture->decode));
        picture->decode.jpegBytes = picture->image;
        picture->decode.decodedBuffer = picture->decoded;
        x3_xglJpegDecode(&picture->decode);
        picture->uploaded = 0;
    }
}

/* Decodes every picture of the cut whose file name is not empty. */
void x3_narrEvDecodeSlots(NarrEvCut *cut) {
    unsigned int slotNumber;

    for (slotNumber = 0; slotNumber < cut->pictureCount && slotNumber < NARR_EV_PICTURES; slotNumber++) {
        if (strcmp(cut->pictures[slotNumber].fileName, x3_gNarrEvEmptyString) != 0) {
            x3_narrEvDecodeSlot(&cut->pictures[slotNumber]);
        }
    }
}

/* Frees the picture's buffers, allocates the file and decode buffers and starts the read of the picture's file. */
void x3_narrEvLoadSlotFile(NarrEvPicture *picture) {
    s32 fileSize;

    if (picture->image != 0) {
        x3_poolBlockFree(picture->image);
        x3_picture_release(picture->decoded);
        x3_poolBlockFree(picture->decoded);
        picture->image = 0;
        picture->decoded = 0;
    }
    fileSize = x3_xglCdGetFileSize(picture->fileName);
    picture->image = x3_poolBlockAlloc((fileSize + 0x800) & ~0x7FF);
    picture->decoded = x3_poolBlockAlloc(NARR_EV_DECODE_BYTES);
    picture->uploaded = 0;
    if (picture->image == 0 || picture->decoded == 0) {
        x3_assertFailed("pData->pImage!=NULL && pData->pDecodeBuf!=NULL", "NarrEv.euc.c", 662);
    }
    x3_xglCdReadFile(picture->fileName, picture->image, 1, 0);
}

/* Loads every picture of the cut whose file name is not empty (narrEvLoadSlotFile per picture). */
void x3_narrEvLoadMatchingSlots(NarrEvCut *cut) {
    unsigned int slotNumber;

    for (slotNumber = 0; slotNumber < cut->pictureCount && slotNumber < NARR_EV_PICTURES; slotNumber++) {
        if (strcmp(cut->pictures[slotNumber].fileName, x3_gNarrEvEmptyString) != 0) {
            x3_narrEvLoadSlotFile(&cut->pictures[slotNumber]);
        }
    }
}

/* Preloads the cut after the current one (wrapping at the cut count): frees its pictures and loads their files. */
void x3_narrEvAdvanceEntry(NarrEvEpisode *episode) {
    unsigned int nextEntryNumber;

    nextEntryNumber = episode->cutIndex + 1;
    if (nextEntryNumber >= episode->cutCount) {
        nextEntryNumber = 0;
    }
    x3_narrEvReleaseSlots(&episode->cuts[nextEntryNumber]);
    x3_narrEvLoadMatchingSlots(&episode->cuts[nextEntryNumber]);
}

extern const char x3_gNarrEvStringPool[];

/* When the narration name of the current cut is not the "NULL" sentinel (the first string of gNarrEvStringPool), sets
 * the line timer to 0x3C and shows the first text line only. */
void x3_narrEvStartNamedEntry(NarrEvEpisode *episode) {
    if (strcmp(episode->cuts[episode->cutIndex].adxName, x3_gNarrEvStringPool) != 0) {
        episode->timer = 0x3C;
        x3_gNarrEvVisibleLines = 1;
    }
}

/* Advances the cut timer by one unless the show is paused (nothing sets the pause). */
void x3_narrEvIncrementCounter(NarrEvEpisode *episode) {
    if (episode->paused == 0) {
        episode->elapsedTicks += 1;
    }
}

signed char x3_xglCdGetServicePending(void);

/* Waits for the CD service, releases the pictures of the current cut and moves to the next one: decodes its pictures,
 * applies narrEvStartNamedEntry and preloads the cut after it. Returns 1 when the cuts are used up, else 0. */
s32 x3_narrEvAdvanceWhenIdle(NarrEvEpisode *episode) {
    unsigned int nextEntryNumber;

    while (x3_xglCdGetServicePending() != 0) {
    }
    x3_narrEvReleaseSlots(&episode->cuts[episode->cutIndex]);
    nextEntryNumber = episode->cutIndex + 1;
    episode->cutIndex = nextEntryNumber;
    if (nextEntryNumber >= episode->cutCount) {
        return 1;
    }
    x3_narrEvDecodeSlots(&episode->cuts[nextEntryNumber]);
    x3_narrEvStartNamedEntry(episode);
    x3_narrEvAdvanceEntry(episode);
    episode->elapsedTicks = 0;
    x3_gNarrEvVisibleLines = 1;
    return 0;
}

/* Returns 0 when text starts with pattern (a line starting with # is skipped), else 1. */
s32 x3_narrEvTextStartsWith(const char *text, const char *pattern) {
    s32 patternLength;
    s32 charIndex;

    patternLength = strlen(pattern);
    for (charIndex = 0; charIndex < patternLength; charIndex++) {
        if (text[charIndex] == ' ' || text[charIndex] == '\t') {
            if (text[0] == '#') {
                return 0;
            }
        }
        if (text[charIndex] != pattern[charIndex]) {
            return 1;
        }
    }
    return 0;
}

/* Finds the next line that starts with pattern within limit bytes and returns it, or 0. */
const char *x3_narrEvFindText(const char *text, s32 limit, const char *pattern) {
    s32 scanCount;

    scanCount = 0;
    do {
        while (*text != *pattern) {
            scanCount++;
            text++;
            if (scanCount >= limit) {
                return 0;
            }
        }
        if (x3_narrEvTextStartsWith(text, pattern) == 0) {
            return text;
        }
        scanCount++;
        text++;
    } while (scanCount < limit);
    return 0;
}

/* Returns the start of the line after the CR LF that ends text. */
const char *x3_narrEvSkipLine(const char *text) {
    while (*text != 13 || text[1] != 10) {
        text++;
    }
    return text + 2;
}

const char x3_gNarrEvStringPool[192] = {
    78,  85, 76,  76,  0,   0,  0,   0,   99, 97, 110, 39,  116, 32,  102, 105, 110, 100, 32, 115, 116, 114, 32, 37,
    115, 10, 0,   0,   0,   0,  0,   0,   35, 77, 65,  88,  67,  85,  84,  32,  37,  100, 10, 0,   0,   0,   0,  0,
    35,  77, 69,  83,  70,  73, 76,  69,  32, 37, 115, 10,  0,   0,   0,   0,   35,  77,  69, 83,  83,  65,  71, 69,
    32,  37, 100, 10,  0,   0,  0,   0,   35, 67, 85,  84,  32,  37,  100, 10,  0,   0,   0,  0,   0,   0,   0,  0,
    35,  65, 68,  88,  32,  37, 115, 10,  0,  0,  0,   0,   0,   0,   0,   0,   35,  73,  77, 71,  95,  82,  69, 65,
    68,  32, 37,  100, 32,  37, 115, 10,  0,  0,  0,   0,   0,   0,   0,   0,   35,  73,  77, 71,  95,  70,  82, 65,
    77,  69, 32,  37,  100, 32, 37,  100, 32, 37, 100, 32,  37,  100, 32,  37,  100, 10,  0,  0,   0,   0,   0,  0,
    35,  73, 77,  71,  95,  65, 78,  73,  77, 32, 37,  100, 32,  37,  100, 10,  0,   0,   0,  0,   0,   0,   0,  0};

/* Appends the message block at text to entryText: each CR LF line becomes a header that centres it by its width
 * followed by its text. FRAME:n$ commands are printed and skipped. */
void x3_narrEvCopyEntryText(char *entryText, const char *text) {
    char *lineBuffer;
    char *lineStart;
    /* B53: the original appended its 4-byte line header with strcat without a terminator, so the bytes of
     * the stack after it were appended too, up to the first zero. Here the header has its terminator. */
    char lineHeader[5];
    s32 frameNumber;
    s32 lineWidth;
    char currentChar;
    char nextChar;

    x3_xglFontGetStringWidth(
        "$bg0;$prop1;$han1;$xx0,24;$xx1,8;$xx2,0;$xx6,1;$alpha0,2,0,2,0,0x80;$shadow+1,+1,01000000;");
    *entryText = x3_gNarrEvEmptyString[0];
    lineStart = x3_memScratchpadAt(0);
    lineBuffer = lineStart;
    while (*text != 0 && *text != '#') {
        if (*text == 'F' && text[1] == 'R' && text[2] == 'A' && text[3] == 'M' && text[4] == 'E') {
            sscanf(text, "FRAME:%d$", &frameNumber);
            printf("frame %d\n", frameNumber);
            if (*text != '$') {
                do {
                    text++;
                } while (*text != '$');
                text++;
            } else {
                text++;
            }
        } else {
            currentChar = *text;
            if (currentChar == '\r' && text[1] == '\n') {
                nextChar = text[1];
                *lineBuffer = 0;
                lineBuffer = lineStart;
                text += 2;
                lineWidth = x3_xglFontGetStringWidth(lineBuffer);
                if (lineWidth >= 501) {
                    lineWidth = 500;
                }
                lineHeader[0] = 1;
                lineHeader[2] = currentChar;
                lineHeader[3] = nextChar;
                lineHeader[4] = 0;
                lineHeader[1] = ~(lineWidth / 2);
                strcat(entryText, lineHeader);
                strcat(entryText, lineBuffer);
            } else {
                *lineBuffer++ = *text;
                text++;
            }
        }
    }
}

extern char *x3_gNarrEvMessageFormat;

/* Reads the message file, counts its #MESSAGE blocks and copies each into a text block of NARR_EV_TEXT_STRIDE bytes
 * (narrEvCopyEntryText). Returns 0 when the file has no block. */
s32 x3_narrEvLoadEntryText(const char *name, char *fileBuffer, NarrEvEpisode *episode) {
    const char *cursor;
    s32 fileBytes;
    s32 entriesFound;
    s32 entryNumber;

    fileBytes = x3_xglCdReadFile(name, fileBuffer, 0, 0);
    cursor = fileBuffer;
    episode->messageCount = 0;
    episode->scriptBuffer = fileBuffer;
    entriesFound = 0;
    while ((cursor = x3_narrEvFindText(cursor, fileBytes - (cursor - fileBuffer), x3_gNarrEvMessageFormat)) != 0) {
        cursor = x3_narrEvSkipLine(cursor);
        entriesFound++;
    }
    if (entriesFound == 0) {
        return 0;
    }
    episode->messageCount = entriesFound;
    episode->messages = x3_poolBlockAlloc(episode->messageCount * NARR_EV_TEXT_STRIDE);
    if (episode->messages == 0) {
        x3_assertFailed("pInfo->pMes", "NarrEv.euc.c", 0x37E);
    }
    cursor = fileBuffer;
    entryNumber = 0;
    while ((cursor = x3_narrEvFindText(cursor, fileBytes - (cursor - fileBuffer), x3_gNarrEvMessageFormat)) != 0) {
        cursor = x3_narrEvSkipLine(cursor);
        x3_narrEvCopyEntryText(episode->messages + entryNumber * NARR_EV_TEXT_STRIDE, cursor);
        entryNumber++;
    }
    return 1;
}

extern char *x3_gNarrEvMactFormat;
extern char *x3_gNarrEvMesfileFormat;
extern char *x3_gNarrEvCutFormat;
extern char *x3_gNarrEvAdxFormat;
extern char *x3_gNarrEvImgReadFormat;
extern char *x3_gNarrEvImgFrameFormat;
extern char *x3_gNarrEvImgAnimFormat;

const char x3_gNarrEvEmptyString[] = "";
char *x3_gNarrEvNotFoundFormat = (char *)x3_gNarrEvStringPool + 8;
char *x3_gNarrEvMactFormat = (char *)x3_gNarrEvStringPool + 32;
char *x3_gNarrEvMesfileFormat = (char *)x3_gNarrEvStringPool + 48;
char *x3_gNarrEvMessageFormat = (char *)x3_gNarrEvStringPool + 64;
char *x3_gNarrEvCutFormat = (char *)x3_gNarrEvStringPool + 80;
char *x3_gNarrEvAdxFormat = (char *)x3_gNarrEvStringPool + 96;
char *x3_gNarrEvImgReadFormat = (char *)x3_gNarrEvStringPool + 112;
char *x3_gNarrEvImgFrameFormat = (char *)x3_gNarrEvStringPool + 136;
char *x3_gNarrEvImgAnimFormat = (char *)x3_gNarrEvStringPool + 168;

/* Parses the episode script: the cut count, the message file, and for each cut its narration track and the
 * #IMG_READ, #IMG_FRAME and #IMG_ANIM lines of its pictures. Returns 0 when the file is malformed. */
s32 x3_narrEvParseScript(const char *name, char *fileBuffer) {
    char textBuf[64];
    s32 entryNumber;
    s32 labelSlot;
    s32 positionSlot;
    s32 positionUnk;
    s32 originX;
    s32 originY;
    s32 scaleSource;
    s32 scaleSlot;
    s32 scaleValue;
    const char *cursor;
    const char *matchPos;
    NarrEvCut *cut;
    NarrEvPicture *picture;
    s32 fileSize;
    u32 entriesDone;
    float fractionDivisor;

    fileSize = x3_xglCdReadFile(name, fileBuffer, 0, 0);
    if (fileSize == 0) {
        return 0;
    }
    cursor = x3_narrEvFindText(fileBuffer, fileSize, x3_gNarrEvMactFormat);
    if (cursor == 0) {
        x3_assertFailed("0", "NarrEv.euc.c", 927);
    }
    sscanf(cursor, x3_gNarrEvMactFormat, &sNarrEvEpisode.cutCount);
    cursor = x3_narrEvFindText(fileBuffer, fileSize, x3_gNarrEvMesfileFormat);
    if (cursor == 0) {
        return 0;
    }
    sscanf(cursor, x3_gNarrEvMesfileFormat, sNarrEvEpisode.mesFile);
    sNarrEvEpisode.cuts = x3_poolBlockAlloc(sNarrEvEpisode.cutCount * sizeof(NarrEvCut));
    if (sNarrEvEpisode.cuts == 0) {
        x3_assertFailed("g_sEpisode.pCut!=NULL", "NarrEv.euc.c", 944);
    }
    for (entriesDone = 0; entriesDone < sNarrEvEpisode.cutCount; entriesDone++) {
        x3_narrEvResetEnvelopeTable(&sNarrEvEpisode.cuts[entriesDone]);
    }
    cursor = fileBuffer;
    entriesDone = 0;
    if (sNarrEvEpisode.cutCount != 0) {
        do {
            if (!((cursor - fileBuffer) < fileSize)) {
                return 0;
            }
            matchPos = x3_narrEvFindText(cursor, fileSize - (cursor - fileBuffer), x3_gNarrEvCutFormat);
            if (matchPos == 0) {
                return 0;
            }
            sscanf(matchPos, x3_gNarrEvCutFormat, &entryNumber);
            cursor = x3_narrEvSkipLine(matchPos);
            if (!((u32)entryNumber < sNarrEvEpisode.cutCount)) {
                return 0;
            }
            cut = &sNarrEvEpisode.cuts[entryNumber];
            matchPos = x3_narrEvFindText(cursor, fileSize - (cursor - fileBuffer), x3_gNarrEvAdxFormat);
            if (matchPos == 0) {
                return 0;
            }
            sscanf(matchPos, x3_gNarrEvAdxFormat, cut->adxName);
            fractionDivisor = 100.0f;
            cursor = x3_narrEvSkipLine(matchPos);
            do {
                if (x3_narrEvTextStartsWith(cursor, x3_gNarrEvImgReadFormat) == 0) {
                    memset(textBuf, 0, 64);
                    sscanf(cursor, x3_gNarrEvImgReadFormat, &labelSlot, textBuf);
                    if (!(labelSlot < NARR_EV_PICTURES)) {
                        return 0;
                    }
                    picture = &cut->pictures[labelSlot];
                    memcpy(picture->fileName, "mnu/pse/", 9);
                    strcat(picture->fileName, textBuf);
                    cut->pictureCount = cut->pictureCount + 1;
                    cursor = x3_narrEvSkipLine(cursor);
                } else if (x3_narrEvTextStartsWith(cursor, x3_gNarrEvImgFrameFormat) == 0) {
                    sscanf(cursor, x3_gNarrEvImgFrameFormat, &positionSlot, &positionUnk, &originX, &originY,
                           &scaleSource);
                    if (!(positionSlot < NARR_EV_PICTURES)) {
                        return 0;
                    }
                    picture = &cut->pictures[positionSlot];
                    picture->startTime = positionUnk;
                    picture->x0 = (float)originX;
                    picture->y0 = (float)originY;
                    picture->x1 = (zgs_console_div((float)scaleSource, fractionDivisor)) * 512.0f + (float)originX;
                    picture->y1 = (zgs_console_div((float)scaleSource, fractionDivisor)) * 448.0f + (float)originY;
                    cursor = x3_narrEvSkipLine(cursor);
                } else if (x3_narrEvTextStartsWith(cursor, x3_gNarrEvImgAnimFormat) == 0) {
                    sscanf(cursor, x3_gNarrEvImgAnimFormat, &scaleSlot, &scaleValue);
                    if (!(scaleSlot < NARR_EV_PICTURES)) {
                        return 0;
                    }
                    cut->pictures[scaleSlot].rate = zgs_console_div(128.0f, (float)scaleValue);
                    cursor = x3_narrEvSkipLine(cursor);
                } else {
                    if (x3_narrEvTextStartsWith(cursor, x3_gNarrEvCutFormat) == 0) {
                        break;
                    }
                    cursor++;
                }
            } while ((cursor - fileBuffer) < fileSize);
            entriesDone++;
        } while (entriesDone < sNarrEvEpisode.cutCount);
    }
    return 1;
}

/* Returns the byte `back` positions before textEnd (back 1 is the byte just before it). */
static inline char NarrEvPrevChar(const char *textEnd, s32 back) {
    return textEnd[-back];
}

/* Frame callback of the show: draws the pictures of the cut by their fades, prints the lines of the current cut (the
 * centred block when gNarrEvVisibleLines is 2 or more, the newest line fading in), advances the line timer, darkens the
 * picture with a black sprite at half strength, flushes the fonts and draws the logo. */
void x3_narrEvDrawHud(XglPacket *packet) {
    char hudText[0x100];
    s32 lineCount;
    char *textOut;
    const char *textSrc;
    s32 lineX;
    s32 lineY;
    ZrState state;
    NarrEvEpisode *episode = &sNarrEvEpisode;

    (void)packet;
    x3_narrEvEnvelopeTableUpdate(&episode->cuts[episode->cutIndex], episode->elapsedTicks);
    /* PORT: in a step loop, advance the line fade timer once per logic frame before drawing so draw runs
     * interpolate smoothly and never double-step. At 30/60 fps the original post-draw order runs unchanged. */
    if (x3_StepShownNoting()) {
        if (!x3_StepDrawRun) {
            if (episode->paused == 0) {
                s32 timerBefore;

                x3_StepShownLogical(&episode->timer);
                timerBefore = episode->timer;
                if (episode->timer < 0x3C) {
                    episode->timer = episode->timer + 1;
                    x3_StepShownMoved(&episode->timer, X3_STEP_SHOWN_INT, &timerBefore);
                } else if (x3_gNarrEvVisibleLines <
                           x3_narrEvCountLineEnds(episode->messages + episode->cutIndex * NARR_EV_TEXT_STRIDE)) {
                    episode->timer = 0;
                    x3_gNarrEvVisibleLines = x3_gNarrEvVisibleLines + 1;
                }
            }
        } else {
            x3_StepShownAgain(&episode->timer);
        }
    }
    x3_picture_black_sides();
    textSrc = episode->messages + episode->cutIndex * NARR_EV_TEXT_STRIDE;
    memset(episode->textWork, 0, 0x1000);
    textOut = episode->textWork;
    lineCount = 0;
    while (lineCount < x3_gNarrEvVisibleLines) {
        *textOut++ = *textSrc++;
        if (textOut[-1] == 0) {
            break;
        }
        *textOut++ = *textSrc++;
        if (textOut[-1] == 0) {
            break;
        }
        while (textOut[-2] != 0xD || NarrEvPrevChar(textOut, 1) != 0xA) {
            *textOut++ = *textSrc++;
        }
        lineCount++;
    }
    *textOut = 0;
    if (x3_gNarrEvVisibleLines == 1) {
        sprintf(hudText, "%s%s%d;",
                "$bg0;$prop1;$han1;$xx0,24;$xx1,8;$xx2,0;$xx6,1;$alpha0,2,0,2,0,0x80;$shadow+1,+1,01000000;",
                "$rubyy2;$xx0,36;$alpha0,1,0,1,0,", (s32)((f32)episode->timer * 2.1333334f));
        x3_xglFontPrint(0x14, 0x28, 0xFFFFF0, hudText);
        x3_xglFontPrintDirect(episode->textWork);
    } else if (x3_gNarrEvVisibleLines >= 2) {
        textOut -= 2;
        lineY = (s32)((f32)episode->timer * 2.1333334f);
        lineX =
            (s32)(224.0f - ((f32)x3_narrEvCountLineEnds(episode->messages + episode->cutIndex * NARR_EV_TEXT_STRIDE) *
                            36.0f * 0.5f));
        for (;;) {
            textOut--;
            if (textOut[0] != 0xD) {
                continue;
            }
            if (textOut[1] != 0xA) {
                continue;
            }
            if (textOut[-4] != textOut[0] || textOut[-3] != textOut[1]) {
                textOut[0] = 0;
                break;
            }
        }
        sprintf(hudText, "%s%s%d;",
                "$bg0;$prop1;$han1;$xx0,24;$xx1,8;$xx2,0;$xx6,1;$alpha0,2,0,2,0,0x80;$shadow+1,+1,01000000;",
                "$rubyy2;$xx0,36;$alpha0,1,0,1,0,", 0x80);
        x3_xglFontPrint(0x14, lineX, 0xFFFFFF, hudText);
        x3_xglFontPrintDirect(episode->textWork);
        textOut[0] = 0xD;
        sprintf(hudText, "%s%s%d;",
                "$bg0;$prop1;$han1;$xx0,24;$xx1,8;$xx2,0;$xx6,1;$alpha0,2,0,2,0,0x80;$shadow+1,+1,01000000;",
                "$rubyy2;$xx0,36;$alpha0,1,0,1,0,", lineY);
        x3_xglFontPrint(0x14, lineX, 0xFFFFF0, hudText);
        x3_xglFontPrintDirect(episode->textWork);
    }
    if (!x3_StepShownNoting() && episode->paused == 0) {
        if (episode->timer < 0x3C) {
            episode->timer = episode->timer + 1;
        } else if (x3_gNarrEvVisibleLines <
                   x3_narrEvCountLineEnds(episode->messages + episode->cutIndex * NARR_EV_TEXT_STRIDE)) {
            episode->timer = 0;
            x3_gNarrEvVisibleLines = x3_gNarrEvVisibleLines + 1;
        }
    }
    /* The original's packet: no depth write, clamped texels, depth test always, blend (0 - destination) * 0x40 / 128
     * + destination, an untextured black sprite over the picture. */
    x3_draw_state(&state);
    x3_draw_depth_write(&state, 0);
    x3_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
    x3_draw_blend(&state, 0, 1, 2, 1, 0x40);
    narrEvFillScreen(&state, 0);
    x3_xglFontFlush();
    if (episode->logo != 0) {
        x3_narrEvUploadPicture(episode->logo);
    }
}

typedef struct NarrEvFileList {
    const char *names[5];
} NarrEvFileList;

extern const NarrEvFileList x3_gNarrEvScriptList;
extern const NarrEvFileList x3_gNarrEvLogoList;
extern const char x3_gNarrEvStrWorkName[];
extern char x3_gNarrEvPathFormats[];
extern char *x3_gNarrEvScriptPathFormat;
extern char *x3_gNarrEvLogoPathFormat;
extern signed char x3_gVsyncsPerFrame;

/* Plays one episode (0 to 4): loads its script, messages, the pictures of the first cut and the logo, runs the show
 * with narrEvDrawHud as the frame callback until CROSS is pressed or the last cut is done, then frees everything. */
void x3_narrEvPlayEpisode(s32 episodeNumber) {
    NarrEvFileList episodeFiles;
    char scriptPath[0x40];
    NarrEvFileList logoFiles;
    char logoPath[0x20];
    s32 soundWorkSize;
    char *scriptBuffer;
    s32 scriptDone = 0;
    s32 lineCount;
    unsigned int entryNumber;
    NarrEvEpisode *episode = &sNarrEvEpisode;

    x3_gNarrEvVisibleLines = 1;
    x3_poolBlockWalkReport();
    x3_xglRenderLockClear();
    while (x3_xglCdGetServicePending() != 0) {
        x3_xglSleep();
    }
    x3_xglFontLoad(0, 0);
    x3_gVsyncsPerFrame = 1;
    soundWorkSize = x3_soundWorkBufferSize(12);
    episode->soundBuffer = x3_poolBlockAlloc(soundWorkSize);
    if (episode->soundBuffer == 0) {
        x3_assertFailed("g_sEpisode.pSoundBuf", "NarrEv.euc.c", 1241);
    }
    x3_soundWorkSource(0, episode->soundBuffer, soundWorkSize);
    episode->textWork = x3_poolBlockAlloc(0x1000);
    if (episode->textWork == 0) {
        x3_assertFailed(x3_gNarrEvStrWorkName, "NarrEv.euc.c", 1246);
    }
    while (x3_xglCdGetServicePending() != 0) {
        x3_xglSleep();
    }
    x3_narrEvResetEntryTable(episode);
    episodeFiles = x3_gNarrEvScriptList;
    scriptBuffer = x3_poolBlockAlloc(0x19000);
    if (x3_narrEvParseScript(episodeFiles.names[episodeNumber], scriptBuffer) == 0) {
        x3_assertFailed(x3_gNarrEvPathFormats, "NarrEv.euc.c", 1267);
    }
    x3_xglGetLanguageCode(x3_gNarrEvScriptPathFormat + 8);
    sprintf(scriptPath, x3_gNarrEvScriptPathFormat, episode->mesFile);
    x3_narrEvLoadEntryText(scriptPath, scriptBuffer, episode);
    x3_narrEvLoadMatchingSlots(&episode->cuts[episode->cutIndex]);
    while (x3_xglCdGetServicePending() != 0) {
        x3_xglSleep();
    }
    x3_narrEvDecodeSlots(&episode->cuts[episode->cutIndex]);
    logoFiles = x3_gNarrEvLogoList;
    x3_xglGetLanguageCode(x3_gNarrEvLogoPathFormat + 8);
    sprintf(logoPath, x3_gNarrEvLogoPathFormat, logoFiles.names[episodeNumber]);
    x3_narrEvLoadFile(&episode->logo, logoPath);
    x3_narrEvStartNamedEntry(episode);
    x3_narrEvAdvanceEntry(episode);
    x3_gRenderStateBlock.finalPacketCallbacks[NARR_EV_FRAME_CALLBACK_SLOT] = x3_narrEvDrawHud;
    sNarrEvRunning = 1;
    if ((x3_PadData[0].pressed & 0x40) == 0) {
        for (;;) {
            /* PORT: a frame without the start of a logic frame draws the narration cut again (main/step_loop.h). */
            if (!x3_StepLoopFrameBegin()) {
                x3_StepLoopDrawRunBegin();
                x3_StepLoopDrawRunEnd();
                continue;
            }
            if ((x3_PadData[0].pressed & 0x40) != 0) {
                break;
            }
            x3_narrEvIncrementCounter(episode);
            if (x3_soundSlotStatus(0) == 5) {
                episode->waitAfterNarration += 1;
            }
            if (x3_PadData[0].pressed & 0x20) {
                lineCount = x3_narrEvCountLineEnds(episode->messages + episode->cutIndex * NARR_EV_TEXT_STRIDE);
                if (x3_gNarrEvVisibleLines < lineCount) {
                    x3_gNarrEvVisibleLines = lineCount;
                } else {
                    episode->waitAfterNarration = 30;
                }
            }
            if (x3_xglCdServiceIfPending() == 0 && episode->waitAfterNarration >= 30 &&
                x3_gNarrEvVisibleLines >=
                    x3_narrEvCountLineEnds(episode->messages + episode->cutIndex * NARR_EV_TEXT_STRIDE)) {
                scriptDone = x3_narrEvAdvanceWhenIdle(episode);
                x3_gNarrEvVisibleLines = 1;
                episode->waitAfterNarration = 0;
            }
            if (scriptDone != 0) {
                break;
            }
            x3_StepLoopShownForPicture();
            x3_StepLoopFrameEnd();
        }
        x3_StepLoopLeave();
    }
    sNarrEvRunning = 0;
    x3_gRenderStateBlock.finalPacketCallbacks[NARR_EV_FRAME_CALLBACK_SLOT] = 0;
    x3_soundSlotStop(0);
    entryNumber = 0;
    while (entryNumber < episode->cutCount) {
        x3_narrEvReleaseSlots(&episode->cuts[entryNumber]);
        entryNumber++;
    }
    x3_poolBlockFree(episode->scriptBuffer);
    x3_poolBlockFree(episode->messages);
    x3_poolBlockFree(episode->cuts);
    x3_poolBlockFree(episode->textWork);
    x3_poolBlockFree(episode->soundBuffer);
    x3_picture_release(episode->logo);
    x3_poolBlockFree(episode->logo);
    x3_poolBlockWalkReport();
    while (x3_xglCdGetServicePending() != 0) {
        x3_xglSleep();
    }
    x3_xglFontLoad(1, 0);
    x3_gVsyncsPerFrame = 1;
}

/* Sleeps until the CD service is no longer pending. */
void x3_xglCdWaitForService(void) {
    while (x3_xglCdGetServicePending() != 0) {
        x3_xglSleep();
    }
}

s32 x3_gNarrEvOriginX = 1792;
s32 x3_gNarrEvOriginY = 1824;
s8 x3_gNarrEvPictureAlpha = -128;
s32 x3_gNarrEvSpriteOffsetX = 0;
s32 x3_gNarrEvSpriteOffsetY = 0;
s32 x3_gNarrEvPictureWidth = 512;
s32 x3_gNarrEvPictureHeight = 448;
s32 x3_gNarrEvTypeCount = 0;
s32 x3_gNarrEvUseAlternateText = 0;
s32 x3_gNarrEvVisibleLines = 1;
char x3_gNarrEvTestTextBuffer[256];

const char x3_gNarrEvStrWorkName[24] = "g_sEpisode.pszStrWork";
const char x3_gNarrEvEpisodeOneScriptPath[24] = "mnu/pse/episode1.txt";
const char x3_gNarrEvEpisodeTwoScriptPath[24] = "mnu/pse/episode2.txt";
const char x3_gNarrEvScriptActionPath[24] = "mnu/pse/ep_action.txt";
const char x3_gNarrEvScriptPpPath[24] = "mnu/pse/ep_pp.txt";
const char x3_gNarrEvScriptTestPath[24] = "mnu/pse/test.txt";
const NarrEvFileList x3_gNarrEvScriptList = {
    {x3_gNarrEvEpisodeOneScriptPath, x3_gNarrEvEpisodeTwoScriptPath, x3_gNarrEvScriptActionPath, x3_gNarrEvScriptPpPath,
     x3_gNarrEvScriptTestPath},
};
/* The assert text, then the path format whose "xx" xglGetLanguageCode replaces: written at run time, so not const. */
char x3_gNarrEvPathFormats[64] = "psEpReadScript(pszEpisode[nEpisode], pWork)\0\0\0\0\0mnu/pse/xx/%s";
const char x3_gNarrEvLogoEpisodeOneFile[16] = "logo_ep1.tm2";
const char x3_gNarrEvLogoEpisodeTwoFile[16] = "logo_ep2.tm2";
const char x3_gNarrEvLogoActName[16] = "logo_act.tm2";
const char x3_gNarrEvLogoPpName[16] = "logo_pp.tm2";
const char x3_gNarrEvLogoTestName[16] = "logo_test.tm2";
const NarrEvFileList x3_gNarrEvLogoList = {
    {x3_gNarrEvLogoEpisodeOneFile, x3_gNarrEvLogoEpisodeTwoFile, x3_gNarrEvLogoActName, x3_gNarrEvLogoPpName,
     x3_gNarrEvLogoTestName},
};
char *x3_gNarrEvScriptPathFormat = x3_gNarrEvPathFormats + 48;
char *x3_gNarrEvLogoPathFormat = x3_gNarrEvPathFormats + 48;
s32 x3_gNarrEvSpareWordA = 0;
s32 x3_gNarrEvSpareWordB = 0;
s32 x3_gNarrEvSpareWordC = 0;
