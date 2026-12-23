#include "common.h"
#include "main/runtime.h"
#include "shared.h"
#include "main/xglDebugFile.h"
#include "main/xgl_cd.h"
#include "main/xgl_font.h"
#include "main/gameLoop.h"
#include "main/sound_driver.h"
#include "main/mcSaveImage.h"
#include "main/poolBlock.h"
#include "main/gameLoopRuntime.h"
#include "main/xgl_jpeg.h"
#include "main/moviePlayer.h"
#include "main/optionsSceneReturn.h"
#include "main/Packet.h"
#include "main/xgl_render.h"
#include "main/step_loop.h"
#include "main/xgl_thread.h"
#include "main/xgl_pad.h"
#include "main/control_entry.h"
#include "main/messageRuntime.h"
#include "main/screenMonitor.h"
#include "x3_text.h"
#include "x3_draw.h"
#include "x3_frame.h"
#include "x3_freecam.h"
#include "x3_memory.h"
#include "x3_page.h"
#include "x3_picture.h"
#include "x3_png.h"
#include "zohar/zfs.h"

/* The movies with their captions, and the full-screen pictures of the game over, intermission, disc change and
 * synopsis screens.
 *
 * Port: the original sent its pictures to picture memory with transfer packets and drew its sprites, fades and copies
 * with packets of its own. Here a decoded picture goes into a runtime image (x3_picture.h) and the sprites are draws
 * of x3_draw.h with the same blends, tests and corners. The page copies go through the pages of x3_page.h. The
 * caption cues and the name table of a "mono" script keep places in the caption picture buffer where the original
 * kept 32-bit addresses. The text tables of the screens (.txd) keep their word offsets in the file and their strings
 * are found through a table of pointers beside them. The fixed places of the original (the PNG work area at 0x980000,
 * the overlay pixels at 0xA40000, the synopsis table at 0x1F00000 and the disc change work at 0xE00000) are the
 * places of x3_memory.h that stand for them. */

/* Callees no header declares for this TU. */
void x3_soundSlotPlayPlaylist(int soundSlotNumber, const char *fileName, ...);
int x3_saveScreenRun(int mode);
int x3_seVoiceStartDriver(int voice);
int x3_soundSlotStatus(int soundSlotNumber);
void x3_soundSlotStartMemory(s32 soundSlotNumber, const void *adx);
void *x3_soundWorkSource(s32 soundSlotNumber, void *workBuffer, s32 workBufferSize);
void x3_xglRenderClearDepth(void);
int x3_xglCdServiceIfPending(void);
void x3_soundSlotStop(int soundSlotNumber);

/* Buffers and offsets of the screen images this file loads. */
#define SCREEN_BUFFER_SIZE 0x140000       /* decoded 512x448 picture plus the file read area */
#define SCREEN_JPEG_OFFSET 0xE0000        /* game over screen: the jpeg file is read here */
#define INTERMISSION_FILE_OFFSET 0x100000 /* intermission: the jpeg file, then the caption table */
#define CAPTION_SLICE_BYTES 0x28000 /* one of the four transfers of a caption image */
#define CAPTION_IMAGE_BYTES (4 * CAPTION_SLICE_BYTES)
#define CAPTION_IMAGE_WIDTH 512
#define CAPTION_IMAGE_HEIGHT 320
#define SYNOPSIS_BLEND_PIXELS 0x10000

#define CAPTION_MAGIC_MONO 0x6F6E6F6D    /* "mono" read as a little-endian word */
#define CAPTION_MODE_MONO 1              /* captionPlayMode.scriptFormat of a "mono" script */

#define SYNOPSIS_IMAGE_OFFSET 0x1FE00 /* decoded background */
#define SYNOPSIS_BLEND_OFFSET 0xA0000 /* from the image: where the overlay png is blended */

#define SYNOPSIS_PANEL_OFFSET 0xC0000 /* from the image: the overlay panel */

#define SYNOPSIS_TEXT_OFFSET 0xFFF00         /* the two 0x100-byte text blocks end here */
/* Disc change screen work area. */
#define DISC_CHANGE_FIXED_WORK_ADDRESS 0x00E00000u
#define MOVIE_CLEAR_BYTES 0x40000

#define DISC_CHANGE_NAMES_BYTES 0x400   /* the text table loaded by screenTextTableLoad */
#define DISC_CHANGE_TABLE_BYTES 0x3FC00 /* diskchg.bin */
/* xglCdDiskCheck results the screen tests, and the one it substitutes while a disc is being removed. */
#define DISC_CHECK_RETRY (-2)
#define DISC_CHECK_REMOVED (-3)
/* Synopsis story progress: from this value on, with the skip limit set, the picture is chosen for the fallback value.
 */
#define SYNOPSIS_PROGRESS_LIMIT 0x186
#define SYNOPSIS_PROGRESS_FALLBACK 0x16E
/* The saved inventory count (category 8, item 0x31) that is the skip limit. */
#define SYNOPSIS_SKIP_ITEM_CATEGORY 8
#define SYNOPSIS_SKIP_ITEM_ID 0x31
/* The overlay panel image of the synopsis screen. */
#define SYNOPSIS_PANEL_WIDTH 512
#define SYNOPSIS_PANEL_HEIGHT 64
#define SYNOPSIS_PANEL_PIXELS (SYNOPSIS_PANEL_WIDTH * SYNOPSIS_PANEL_HEIGHT)
#define MOVIE_ICON_RGB 0x80

/* The pictures of these screens: 512 x 448, 32-bit RGBA. */
#define SCREEN_PICTURE_WIDTH 512
#define SCREEN_PICTURE_HEIGHT 448
/* The corners of the sprites over the whole picture in the original's drawing space (sixteenths of a pixel, the
 * drawing origin added). */
#define SCREEN_SPRITE_X0 0x6FF8
#define SCREEN_SPRITE_Y0 0x71F7
#define SCREEN_SPRITE_X1 0x8FF8
#define SCREEN_SPRITE_Y1 0x8DF7
#define SCREEN_COLOR_NEUTRAL 0x80808080u

/* The texts of a screen text table (.txd): the first word of the file is the size of its table of word offsets. */
#define SCREEN_TEXT_MAX 0x400

/* The room the caption file of a movie has in the movie's work buffer. The original loaded it at the start of the
 * work area of its movie library, which was several MiB. Here the player takes no work memory. */
#define MOVIE_CAPTION_ROOM 0x40000

char *x3_caption_nextline(char *cursor);
void x3_DrawImage(u8 *framebuffer);
void x3_redraw_frame(void *framebuffer);

/* The pause backdrop: black at half the full alpha 0x80, over the whole picture. */
#define PAUSE_SHADE_RGBA 0x40000000u

/* Dims the picture for the pause: one untextured black sprite at alpha 0x40 over the whole picture, mixed as
 * (Cs - Cd) * As + Cd, so the picture keeps half its brightness. The alpha test never passes and a failing pixel still
 * writes its colour (not its depth), the depth test always passes. The original limited it to x 0..511, y 0..511.
 * The shade covers the whole of a wider picture. */
void x3_pauseRefBackdrop(void) {
    ZrState state;
    X3DrawVertex corners[2];

    x3_draw_state(&state);
    x3_draw_blend(&state, 0, 1, 0, 1, 0);
    x3_draw_test(&state, 1, 0, 0, 1, 0, 0, 1, 1);
    state.anchor = ZR_ANCHOR_FILL;
    state.area_scaled = 1;
    memset(corners, 0, sizeof(corners));
    corners[0].x = X3_DRAW_X(SCREEN_SPRITE_X0);
    corners[0].y = X3_DRAW_Y(SCREEN_SPRITE_Y0);
    corners[0].rgba = PAUSE_SHADE_RGBA;
    corners[1].x = X3_DRAW_X(SCREEN_SPRITE_X1);
    corners[1].y = X3_DRAW_Y(SCREEN_SPRITE_Y1);
    corners[1].rgba = PAUSE_SHADE_RGBA;
    x3_frame_layer_begin(ZR_LAYER_INTERFACE);
    x3_draw_primitives(&state, X3_DRAW_SPRITES, corners, 2, 0, 0);
    x3_frame_layer_end();
}


/* Returns the cursor of the caption line after the one at cursor: a leading ';' or a line break moves past the
 * line and the CR, LF and ';' separators that follow it. Any other character is returned unchanged. */
char *x3_caption_nextline(char *cursor) {
    char character;

    do {
        if (*cursor != '\r' && *cursor != '\n') {
            if (*cursor != ';') {
                break;
            }
            cursor++;
        }
        for (;;) {
            character = *cursor++;
            if (character == '\r' || character == '\n') {
                if (*cursor != '\r' && *cursor != '\n' && *cursor != ';') {
                    break;
                }
            }
        }
    } while (0);
    return cursor;
}

/*
 * Parses a caption time argument at cursor: an optional '+' (relative to
 * *frames), then digit groups separated by ':' (the first colon scales the
 * running total by 60, later ones by 30), ended by ',', a space, tab, CR or LF.
 * Trailing spaces and tabs are skipped. Stores the frame count in *frames and
 * returns the cursor after the argument.
 */
char *x3_captionParseTime(char *cursor, int *frames) {
    int relative;
    int frameTotal;
    int colons;
    int digitValue;

    relative = 0;
    colons = 0;
    frameTotal = 0;
    if (*cursor == '+') {
        relative = 1;
        cursor++;
    }
    while (1) {
        digitValue = 0;
        while ((unsigned char)(*cursor - '0') < 10) {
            digitValue = digitValue * 10 + *cursor - '0';
            cursor++;
        }
        frameTotal += digitValue;
        if (*cursor == ':') {
            colons++;
            frameTotal = frameTotal * 15 * (colons != 1 ? 2 : 4);
            cursor++;
        }
        if (*cursor == ',') {
            cursor++;
        } else if (*cursor != ' ' && *cursor != '\t' && *cursor != '\r' && *cursor != '\n') {
            continue;
        }
        break;
    }
    while (*cursor == ' ' || *cursor == '\t') {
        cursor++;
    }
    if (relative) {
        frameTotal += *frames;
    }
    *frames = frameTotal;
    return cursor;
}

typedef struct GameSynopsisPanel {
    void *image;
    int width;
    int height;
    int qwc;
} GameSynopsisPanel;

typedef struct GameSynopsisWaitState {
    u8 *imageAddress;     /* the background picture; 0 when the synopsis screen is not loaded */
    char *outTextAddress; /* the two 0x100-byte text blocks */
    char *inTextAddress;
    GameSynopsisPanel panel;
} GameSynopsisWaitState;

/* Reads one frame argument of a caption record: an empty ',' argument is skipped, anything else goes to
 * captionParseTime. Returns the cursor after the argument. */
char *x3_caption_parseFrameArg(char *cursor, s32 *frames) {
    if (*cursor != ',') {
        return x3_captionParseTime(cursor, frames);
    }
    return cursor + 1;
}

extern PadRecord x3_PadData[2];
static GameSynopsisWaitState synopsisCrossfadeState;
/* The texts of the synopsis table (synopsisLoad). */
static char *synopsisStrings[SCREEN_TEXT_MAX];
static int sGameMovieScreenRunning;

int x3_gameMovieScreenIsRunning(void) {
    return sGameMovieScreenRunning;
}

/* Parses one caption text line at cursor into outCursor: its time argument (captionParseTime) goes to
 * *captionFrames (-1 without one). The text is copied with each '[' ruby run expanded to the $rubyb;, $rubys;
 * and $rubye; tags, every segment preceded by a 2-byte header (1, negated half width). A '\' continues the text
 * on the next line. Returns the cursor of the next caption line. */
char *x3_caption_getparam(char *cursor, int *captionFrames, char *outCursor) {
    int frames;
    char character;
    char *textStart;
    char *afterFrameArg;
    int width;

    if ((*cursor >= '0' && *cursor <= '9') || *cursor == '+') {
        frames = *captionFrames;
        afterFrameArg = x3_captionParseTime(cursor, &frames);
        cursor = afterFrameArg;
        for (;;) {
            character = *cursor++;
            outCursor += 2;
            textStart = outCursor;
            while (character != '\\' && character != '\r' && character != '\n') {
                if (character == '[') {
                    /* kept: __builtin_memcpy: under -fno-builtin a memcpy call would be emitted, and the original
                     * copies the tags inline. */
                    __builtin_memcpy(outCursor, "$rubyb;", 8);
                    while (*outCursor != 0) {
                        outCursor++;
                    }
                    character = *cursor++;
                    while (character != '/') {
                        *outCursor++ = character;
                        character = *cursor++;
                    }
                    __builtin_memcpy(outCursor, "$rubys;", 8);
                    while (*outCursor != 0) {
                        outCursor++;
                    }
                    character = *cursor++;
                    while (character != ']') {
                        *outCursor++ = character;
                        character = *cursor++;
                    }
                    __builtin_memcpy(outCursor, "$rubye;", 8);
                    while (*outCursor != 0) {
                        outCursor++;
                    }
                } else {
                    *outCursor++ = character;
                }
                character = *cursor++;
            }
            *outCursor = 0;
            width = x3_xglFontGetStringWidth(textStart);
            textStart[-2] = 1;
            textStart[-1] = ~(width / 2);
            if (character != '\\') {
                break;
            }
            *outCursor++ = '\n';
            cursor++;
        }
    } else {
        frames = -1;
    }
    *captionFrames = frames;
    *outCursor = 0;
    return x3_caption_nextline(cursor);
}

/* Caption playback state (0x20 bytes). Fields after +0x03 are used by the caption file loader. */
typedef struct CaptionPlayState {
    unsigned char scriptFormat; /* +0x00: CAPTION_MODE_MONO for a "mono" script, 0 for a text one */
    unsigned char unmodeled_01[2];
    unsigned char imageCount; /* +0x03 */
    s32 frameArgs[3];         /* +0x04: the three frame arguments of the record being parsed */
    char *name;               /* +0x10 */
    char *nameTable;          /* +0x14 */
    char *textWritePos;       /* +0x18 */
    u8 *imageBuffer;          /* +0x1C: the caption pictures, then the texts of the cues */
} CaptionPlayState;

static CaptionPlayState captionPlayMode;

/* Converts a text caption script in place into timed records (frame, then text) for the caption readers.
 * Returns the number of bytes written. */
int x3_caption_convert(char *text) {
    char *writeCursor;
    char *readCursor;
    char *nextLine;
    int captionFrames;

    writeCursor = text;
    captionPlayMode.scriptFormat = 0;
    x3_xglFontGetStringWidth("$bg3;$prop1;$han1;$xx0,24;$xx1,8;$xx2,0;$xx6,1;$alpha0,2,0,2,0,0x80;$shadow+1,+1,01000000;");
    readCursor = x3_caption_nextline(text);
    captionFrames = 0;
    nextLine = x3_caption_getparam(readCursor, &captionFrames, text);
    if (captionFrames == 0) {
        while (*writeCursor++ != 0) {
        }
        readCursor = nextLine;
    } else {
        *text = 0;
        writeCursor = text + 1;
    }
    captionFrames = 0;
    do {
        readCursor = x3_caption_getparam(readCursor, &captionFrames, writeCursor + 2);
        writeCursor[0] = captionFrames;
        writeCursor[1] = captionFrames >> 8;
        writeCursor += 4;
        while (*writeCursor++ != 0) {
        }
    } while (captionFrames >= 0);
    return writeCursor - text;
}

/* Puts a decoded caption picture (512 x 320, RGBA with alpha on the original scale) into its image. */
static void captionImageFill(const u8 *pixels) {
    ZrImage *image = x3_picture_image(pixels, CAPTION_IMAGE_WIDTH, CAPTION_IMAGE_HEIGHT);

    if (image != 0) {
        zr_image_update(image, pixels);
    }
}

/* Destroys the images of the caption pictures of a "mono" script (slot 0 of the buffer holds the texts). */
static void captionImagesRelease(void) {
    int slot;

    if (captionPlayMode.imageBuffer == 0) {
        return;
    }
    for (slot = 1; slot < captionPlayMode.imageCount; slot++) {
        x3_picture_release(captionPlayMode.imageBuffer + slot * CAPTION_IMAGE_BYTES);
    }
}


/*
 * Parses one caption record line at `cursor`: three time arguments (frames,
 * *frames is the base of a '+' relative one), three frame arguments kept in
 * captionPlayMode, then either an image name (registered once in the table at
 * captionPlayMode.nameTable and decoded from "<name><image>.png") or caption text. The last field of a record and
 * the value of a name in the table are places in captionPlayMode.imageBuffer.
 * With `recordOut` set, the record is written there as little-endian values (a
 * counting pass passes NULL). Returns the cursor of the next line, or 0 for a
 * line that is not a record.
 */
char *x3_captionParseRecord(char *cursor, int *frames, char *captionWriteAt) {
    char path[0x100];
    X3PngContext pngDecode;
    u8 *pngWork;
    int times[3];
    char *nameStart;
    char *nameTable;
    char *nameEntry;
    char *nameCursor;
    char *textSrc;
    char *appendedName;
    char *text;
    int nameIndex;

    if ((u8)(*cursor - '0') < 10 || *cursor == '+') {
        times[0] = *frames;
        cursor = x3_captionParseTime(cursor, &times[0]);
        if (captionWriteAt != 0) {
            captionWriteAt[0] = times[0];
            captionWriteAt[1] = times[0] >> 8;
            captionWriteAt += 2;
        }
        *frames = times[0];
        /* times[1] and times[2] are not initialised: a '+' field adds to the stale value, as in the original. */
        cursor = x3_captionParseTime(cursor, &times[1]);
        if (captionWriteAt != 0) {
            captionWriteAt[0] = times[1];
            captionWriteAt[1] = times[1] >> 8;
            captionWriteAt += 2;
        }
        cursor = x3_captionParseTime(cursor, &times[2]);
        if (captionWriteAt != 0) {
            captionWriteAt[0] = times[2];
            captionWriteAt[1] = times[2] >> 8;
            captionWriteAt += 2;
        }
        cursor = x3_caption_parseFrameArg(cursor, &captionPlayMode.frameArgs[0]);
        times[0] = captionPlayMode.frameArgs[0];
        if (captionWriteAt != 0) {
            captionWriteAt[1] = times[0] >> 8;
            captionWriteAt[0] = times[0];
            captionWriteAt += 2;
        }
        cursor = x3_caption_parseFrameArg(cursor, &captionPlayMode.frameArgs[1]);
        times[0] = captionPlayMode.frameArgs[1];
        if (captionWriteAt != 0) {
            captionWriteAt[1] = times[0] >> 8;
            captionWriteAt[0] = times[0];
            captionWriteAt += 2;
        }
        cursor = x3_caption_parseFrameArg(cursor, &captionPlayMode.frameArgs[2]);
        times[0] = captionPlayMode.frameArgs[2];
        if (captionWriteAt != 0) {
            captionWriteAt[1] = times[0] >> 8;
            captionWriteAt[0] = times[0];
            captionWriteAt += 2;
        }
        if (times[1] == 0 && times[2] == 0) {
            /* Image record: find the end of the name table (entries are a name and 4 value bytes),
             * append the name and look it up. */
            nameTable = captionPlayMode.nameTable;
            nameStart = nameTable;
            while (*nameStart != 0) {
                while (*nameStart++ != 0) {
                }
                nameStart += 4;
            }
            appendedName = nameStart;
            while (*cursor >= 0x20) {
                *appendedName++ = *cursor++;
            }
            *appendedName = 0;
            cursor++;
            nameIndex = 1;
            nameEntry = captionPlayMode.nameTable;
            while (*nameEntry != 0) {
                nameCursor = nameStart;
                while (*nameCursor == *nameEntry && *nameCursor != 0) {
                    nameCursor++;
                    nameEntry++;
                }
                if (*nameCursor == 0 && *nameEntry == 0) {
                    break;
                }
                while (*nameEntry++ != 0) {
                }
                nameEntry += 4;
                nameIndex++;
            }
            if (nameEntry != appendedName) {
                /* Known name: take the value stored after it and drop the appended copy. */
                *nameStart = 0;
                times[0] =
                    ((u8)nameEntry[4] << 24) + ((u8)nameEntry[3] << 16) + ((u8)nameEntry[2] << 8) + (u8)nameEntry[1];
            } else {
                appendedName = path;
                for (nameCursor = captionPlayMode.name; *nameCursor != 0; nameCursor++) {
                    *appendedName++ = *nameCursor;
                }
                for (nameCursor = nameStart; *nameCursor != 0; nameCursor++) {
                    *appendedName++ = *nameCursor;
                }
                appendedName[0] = '.';
                appendedName[1] = 'p';
                appendedName[2] = 'n';
                appendedName[3] = 'g';
                appendedName[4] = 0;
                times[0] = 0;
                if (captionWriteAt != 0) {
                    pngWork = x3_memWindowAt(X3_WIN_CAPTION_PNG_WORK);
                    pngDecode.source = pngWork;
                    pngDecode.pixels = captionPlayMode.imageBuffer + nameIndex * CAPTION_IMAGE_BYTES;
                    x3_pngContextInit(&pngDecode, pngWork);
                    pngDecode.source += SYNOPSIS_BLEND_PIXELS;
                    x3_xglCdReadFile(path, pngDecode.source, 0, CD_NOTIFY_CURRENT);
                    x3_pngContextReadInfo(&pngDecode, CAPTION_IMAGE_BYTES);
                    x3_pngContextReadImage(&pngDecode, pngDecode.pixels);
                    captionImageFill(pngDecode.pixels);
                    /* The place of the picture in the picture buffer (the original stored its address). */
                    times[0] = nameIndex * CAPTION_IMAGE_BYTES;
                }
                nameEntry[1] = times[0];
                nameEntry[2] = times[0] >> 8;
                nameEntry[3] = times[0] >> 16;
                nameEntry[4] = times[0] >> 24;
                nameEntry[5] = 0;
                captionPlayMode.imageCount++;
            }
        } else {
            /* Text record: copy the text into the caption text area when writing. kept: src is a cursor of its own;
             * sharing nameStart changes the code of the lookup. */
            times[0] = 0;
            textSrc = cursor;
            if (captionWriteAt != 0) {
                text = captionPlayMode.textWritePos;
                /* The place of the text in the picture buffer (the original stored its address). */
                times[0] = (int)(text - (char *)captionPlayMode.imageBuffer);
                while ((u8)*textSrc >= 0x20) {
                    *text++ = *textSrc++;
                }
                *text++ = 0;
                captionPlayMode.textWritePos = text;
            } else {
                while ((u8)*textSrc >= 0x20) {
                    textSrc++;
                }
            }
            cursor = textSrc;
        }
        if (captionWriteAt != 0) {
            captionWriteAt[0] = times[0];
            captionWriteAt[1] = times[0] >> 8;
            captionWriteAt[2] = times[0] >> 16;
            captionWriteAt[3] = times[0] >> 24;
        }
    } else {
        times[0] = -1;
        if (captionWriteAt != 0) {
            captionWriteAt[0] = times[0];
            /* Same 0xFF byte as `times[0] >> 8`; the conditional keeps cse from folding the -1
             * marker into its own register (the original keeps it in the times[0] register). */
            captionWriteAt[1] = times[0] == -1 ? 0xFF : times[0] >> 8;
        }
        return 0;
    }
    return x3_caption_nextline(cursor);
}

/* Converts a "mono" caption script in place: a first pass over the lines sizes the caption images (counted in
 * captionPlayMode.imageCount), a second one writes a 16-byte record per line over the text. Returns the bytes written.
 */
int x3_captionConvertMono(char *name, char *scriptBuf) {
    char *nameTableEnd;
    char *firstLine;
    char *captionWriteAt;
    int frames;

    captionPlayMode.scriptFormat = CAPTION_MODE_MONO;
    captionPlayMode.name = name;
    nameTableEnd = scriptBuf;
    while (*nameTableEnd++ != 0) {
    }
    *nameTableEnd = 0;
    captionPlayMode.nameTable = nameTableEnd;
    captionPlayMode.imageCount = 1;
    firstLine = scriptBuf + 4;
    nameTableEnd = x3_caption_nextline(firstLine);
    frames = 0;
    do {
        nameTableEnd = x3_captionParseRecord(nameTableEnd, &frames, 0);
    } while (nameTableEnd != 0);
    captionPlayMode.imageBuffer = x3_poolBlockAlloc(captionPlayMode.imageCount * CAPTION_IMAGE_BYTES);
    nameTableEnd = scriptBuf;
    while (*nameTableEnd++ != 0) {
    }
    *nameTableEnd = 0;
    captionPlayMode.nameTable = nameTableEnd;
    captionPlayMode.imageCount = 1;
    captionPlayMode.textWritePos = (char *)captionPlayMode.imageBuffer;
    nameTableEnd = x3_caption_nextline(firstLine);
    frames = 0;
    captionWriteAt = scriptBuf;
    do {
        nameTableEnd = x3_captionParseRecord(nameTableEnd, &frames, captionWriteAt);
        captionWriteAt += 0x10;
    } while (nameTableEnd != 0);
    return captionWriteAt - scriptBuf;
}

/* Each caption text pointer is a one-member struct object: its stores carry the member's alias
   set instead of the alias set 0 of a scalar global, so they do not pin the caption header load
   of captionLoadFile (original schedule: lui of the magic before the header lw). */
typedef struct CaptionTextPointer {
    char *text;
} CaptionTextPointer;

static CaptionTextPointer captionTextBegin;
static CaptionTextPointer captionTextCursor;

/* Loads the caption file "<prefix><language>/<name without extension>.txt" to loadBuffer and converts it. Returns the
 * first address after the converted data, rounded up to 0x40; loadBuffer when an argument is 0. */
char *x3_captionLoadFile(char *captionFileBuffer, const char *prefix, const char *name) {
    char path[0x40];
    char *pathWrite;
    char *afterDir;
    const char *src;
    int fileSize;
    unsigned int magic;

    pathWrite = path;

    captionTextBegin.text = 0;
    captionTextCursor.text = 0;
    if (captionFileBuffer == 0 || prefix == 0 || name == 0) {
        return captionFileBuffer;
    }
    src = prefix;
    while (*src != 0) {
        *pathWrite++ = *src++;
    }
    /* xglGetLanguageCode fills in the language directory characters; with the '/' they take 3 bytes. */
    afterDir = pathWrite + 3;
    x3_xglGetLanguageCode(pathWrite);
    pathWrite[2] = '/';
    pathWrite = afterDir;
    src = name;
    while (*src != 0 && *src != '.') {
        *pathWrite++ = *src++;
    }
    pathWrite[0] = '.';
    pathWrite[1] = 't';
    pathWrite[2] = 'x';
    pathWrite[3] = 't';
    pathWrite[4] = 0;
    fileSize = x3_xglCdReadFile(path, captionFileBuffer, 0, CD_NOTIFY_CURRENT);
    if (fileSize < 0) {
        captionTextBegin.text = 0;
        captionTextCursor.text = 0;
        fileSize = 0;
    } else {
        memcpy(&magic, captionFileBuffer, sizeof(magic));
        captionTextBegin.text = captionFileBuffer;
        captionTextCursor.text = captionFileBuffer;
        if (magic == CAPTION_MAGIC_MONO) {
            afterDir[0] = 0;
            fileSize = x3_captionConvertMono(path, captionFileBuffer);
        } else {
            fileSize = x3_caption_convert(captionFileBuffer);
        }
    }
    return captionFileBuffer + ((fileSize + 0x3F) & ~0x3F);
}

/* Starts a caption script: the begin and the cursor pointers both go to text, which caption_convert converts
 * in place. A null text does nothing. */
void x3_caption_begin(char *text) {
    if (text != 0) {
        captionTextBegin.text = text;
        captionTextCursor.text = text;
        x3_caption_convert(text);
    }
}

/* Moves the caption text cursor back to the start of the script (captionTextBegin). */
void x3_caption_rewind(void) {
    captionTextCursor.text = captionTextBegin.text;
}

/* Steps the caption text cursor to the record that frame reaches. With drawText set it then prints the script
 * start and the cursor text with the caption font. A null cursor does nothing. */
void x3_captionStepText(int frame, unsigned char drawText) {
    char *cursor;
    char *scriptStart;
    unsigned char *cueFields;
    int startFrame;

    scriptStart = captionTextBegin.text;
    cursor = captionTextCursor.text;
    if (cursor == 0) {
        return;
    }
    /* PORT: a draw run between two logic frames (x3_StepDrawRun) redraws the current cue without
     * advancing the cursor. */
    if (!x3_StepDrawRun) {
        cueFields = (unsigned char *)cursor;
        while (*cueFields++ != 0) {
        }
        startFrame = cueFields[0] + (cueFields[1] << 8);
        if (startFrame >= 0 && frame >= startFrame) {
            cursor = (char *)(cueFields + 2);
        }
        captionTextCursor.text = cursor;
    }
    if (drawText == 0) {
        return;
    }
    if (cursor[2] == '.' || cursor[2] == ' ') {
        cursor[2] = ' ';
    } else if (x3_gSaveImage.subtitlesOn == 0) {
        return;
    }
    x3_xglFontPrint(0, 0x13D, 0xFFFFFF,
                 "$bg3;$prop1;$han1;$xx0,24;$xx1,8;$xx2,0;$xx6,1;$alpha0,2,0,2,0,0x80;$shadow+1,+1,01000000;");
    x3_xglFontPrintDirect(scriptStart);
    /* Dead store: keeps the last call out of tail position, as in the original epilogue. */
    x3_xglFontPrintDirect(cursor);
    cursor = 0;
}

/*
 * Draws a full-screen caption picture of 512 x 320 at line 55 with the given alpha: blended as (Cs - Cd) * As + Cd,
 * texels with alpha 0 left out by the alpha test (greater than 0), the depth test always passing. The original sent
 * the picture in four slices of 80 lines, each a transfer and a sprite of its own. Here it is one sprite of its image.
 */
void x3_captionDrawImage(u8 *image, int alpha) {
    ZrImage *picture;
    ZrState state;
    X3DrawVertex corners[2];
    uint32_t rgba;

    picture = x3_picture_image(image, CAPTION_IMAGE_WIDTH, CAPTION_IMAGE_HEIGHT);
    if (picture == 0) {
        return;
    }
    x3_draw_state(&state);
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = picture;
    state.texture_function = ZR_TFX_MODULATE;
    state.texture_alpha = 1;
    x3_draw_blend(&state, 0, 1, 0, 1, 0);
    x3_draw_test(&state, 1, 6, 0, 0, 0, 0, 1, 1);
    rgba = 0x808080u | ((uint32_t)(alpha & 0xFF) << 24);
    memset(corners, 0, sizeof(corners));
    corners[0].x = X3_DRAW_X(0x6FF8);
    corners[0].y = X3_DRAW_Y(0x7567);
    corners[0].rgba = rgba;
    corners[1].x = X3_DRAW_X(0x8FF8);
    corners[1].y = X3_DRAW_Y(0x7567 + (CAPTION_IMAGE_HEIGHT << 4));
    corners[1].u = CAPTION_IMAGE_WIDTH << 4;
    corners[1].v = CAPTION_IMAGE_HEIGHT << 4;
    corners[1].rgba = rgba;
    x3_draw_primitives(&state, X3_DRAW_SPRITES, corners, 2, CAPTION_IMAGE_WIDTH, CAPTION_IMAGE_HEIGHT);
}

/*
 * Caption cue records are 16 bytes of little-endian fields read byte by byte:
 * +0 start frame, +2 x, +4 y, +6 fade-in, +8 hold, +10 fade-out, +12 the place of the text or picture in
 * captionPlayMode.imageBuffer.
 */
#define CUE_U16(p, o) ((p)[o] + ((p)[(o) + 1] << 8))

const char x3_gCaptionAlphaTagTemplate[48] = "$bg3;$prop1;$han1;\000\000\000\000\000\000$alpha0,1,0,1,0,0xXX;\000\000\000";
const char x3_gHexDigitChars[24] = "0123456789abcdef\000\000\000\000\000\000\000\000";
char x3_gCaptionAlphaTag[24] = "$alpha0,1,0,1,0,0xXX;";

/*
 * Draws the caption cues active at the given frame: each cue fades in, holds
 * and fades out; cues at (0, 0) are full-screen images (captionDrawImage), the
 * others are text drawn with an alpha prefix when the caption option is on.
 */
void x3_captionDrawCues(s32 frame) {
    u8 *cue;
    s16 cueStart;
    u16 fadeIn;
    u16 hold;
    u16 fadeOut;
    int x;
    int y;
    u32 place;
    s32 alpha;

    cue = (u8 *)captionTextBegin.text;
    x3_xglFontPrintDirect(x3_gCaptionAlphaTagTemplate);
    while (1) {
        cueStart = CUE_U16(cue, 0);
        fadeIn = CUE_U16(cue, 6);
        hold = CUE_U16(cue, 8);
        fadeOut = CUE_U16(cue, 10);
        if (cueStart < 0 || frame < cueStart) {
            return;
        }
        if (frame < cueStart + (fadeOut + (hold + fadeIn))) {
            alpha = frame - cueStart;
            if (alpha < fadeIn) {
                alpha = (alpha << 7) / fadeIn;
            } else {
                alpha -= fadeIn;
                if (alpha < hold) {
                    alpha = 0x80;
                } else {
                    alpha -= hold;
                    if (alpha < fadeOut) {
                        alpha = 0x80 - (alpha << 7) / fadeOut;
                    }
                }
            }
            x = (cue[3] << 8) + cue[2];
            y = (cue[5] << 8) + cue[4];
            place = ((u32)cue[15] << 24) + ((u32)cue[14] << 16) + ((u32)cue[13] << 8) + cue[12];
            if (x == 0 && y == 0) {
                x3_captionDrawImage(captionPlayMode.imageBuffer + place, alpha);
            } else if (x3_gSaveImage.subtitlesOn != 0) {
                x3_gCaptionAlphaTag[0x12] = x3_gHexDigitChars[alpha >> 4];
                x3_gCaptionAlphaTag[0x13] = x3_gHexDigitChars[alpha & 0xF];
                x3_xglFontPrintDirect(x3_gCaptionAlphaTag);
                x3_xglFontPrint(x, y + 0x37, 0xFFFFFFFF, (const char *)captionPlayMode.imageBuffer + place);
            }
        }
        cue += 0x10;
    }
}

/* Caption step for one frame: a mono script draws its image cues (captionDrawCues), any other one steps its
 * text (captionStepText) with drawing on. */
void x3_captionPlayIndex(s32 frame) {
    if (captionPlayMode.scriptFormat == CAPTION_MODE_MONO) {
        x3_captionDrawCues(frame);
        return;
    }
    x3_captionStepText(frame, 1);
}

const u8 x3_gMovieErrorMessage[96] = {0x0B, 0x15, 0x02, 0x01, 0x10, 0x0D, 0x03, 0x41, 0x20, 0x73, 0x65, 0x65, 0x6B, 0x20,
                                   0x65, 0x72, 0x72, 0x6F, 0x72, 0x20, 0x68, 0x61, 0x73, 0x20, 0x6F, 0x63, 0x63, 0x75,
                                   0x72, 0x65, 0x64, 0x2E, 0x0A, 0x0A, 0x0A, 0x0C, 0x80, 0x20, 0x20, 0xA1, 0xFB, 0x0C,
                                   0x80, 0x80, 0x80, 0x42, 0x75, 0x74, 0x74, 0x6F, 0x6E, 0x3A, 0x20, 0x52, 0x65, 0x70,
                                   0x6C, 0x61, 0x79, 0x0A, 0x0A, 0x0C, 0x20, 0x80, 0x20, 0xA2, 0xA4, 0x0C, 0x80, 0x80,
                                   0x80, 0x42, 0x75, 0x74, 0x74, 0x6F, 0x6E, 0x3A, 0x20, 0x53, 0x6B, 0x69, 0x70, 0x00,
                                   0x00, 0x00, 0x00, 0x00, 0x2E, 0x73, 0x66, 0x64, 0x00, 0x00, 0x00, 0x00};

/* What the original drew below a picture shorter than the window (frame height below 0x141): depth 0 written without
 * colour over the window from line 55 to 375 (the alpha test never passes and a failing pixel writes its depth only),
 * then opaque black over the bands above and below it. */
static void moviePlayerFillShortFrame(void) {
    ZrState state;

    x3_draw_state(&state);
    state.anchor = ZR_ANCHOR_FILL;
    x3_draw_test(&state, 1, 0, 0, 2, 0, 0, 1, 1);
    x3_draw_fill(&state, 0, 55, 512, 375, 0, 0);
    x3_draw_state(&state);
    state.anchor = ZR_ANCHOR_FILL;
    x3_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
    x3_draw_fill(&state, 0, 0, 512, 55, 0, 0);
    x3_draw_fill(&state, 0, 375, 512, 448, 0, 0);
}

/*
 * Per-frame movie update: advances the player, refreshes the caption overlay,
 * and returns whether playback is still running. When the player reports an
 * error it shows the error message for two frames and waits for the pad:
 * CIRCLE stores 1 in *outChoice, TRIANGLE just continues.
 */
int x3_moviePlayerFrameStep(MoviePlayerRecord *player, int *outChoice) {
    int i;
    int status;

    status = x3_moviePlayerUpdate(player);
    if (player->frame_held != 0) {
        if (player->frame_height < 0x141) {
            moviePlayerFillShortFrame();
        }
        x3_captionPlayIndex(player->frame_stamp);
    }
    if (status >= 0) {
        return status > 0;
    }
    for (i = 0; i < 2; i++) {
        x3_xglFontPrint(0x60, 0xC8, 0xFFFFFF, (const char *)x3_gMovieErrorMessage);
        x3_pauseRefBackdrop();
        x3_xglSleep();
    }
    x3_xglClockSampleDayTime();
    while (!(x3_PadData[0].pressed & PAD_TRIANGLE)) {
        if (x3_PadData[0].pressed & PAD_CIRCLE) {
            *outChoice = 1;
            break;
        }
        x3_xglSleep();
    }
    x3_xglClockShiftStartTime();
    x3_seVoiceStartDriver(0x1A);
    return 1;
}

/* Opaque black over the whole picture, the sides of a wider one too. */
static void movieBlackScreen(void) {
    int extend = x3_frame_picture_extend();

    x3_picture_black(-extend, 0, SCREEN_PICTURE_WIDTH + extend, SCREEN_PICTURE_HEIGHT);
}

/*
 * Starts a movie on black. The original cleared all of its picture memory: it zeroed a 256 KiB buffer, sent it to
 * the first block and copied that block over the 15 others. Here the frame is blacked, the only picture memory the
 * movie shows.
 */
void x3_movieClearGsMemory(void) {
    x3_xglSleep();
    movieBlackScreen();
    x3_xglSleep();
}

extern u8 *x3_gameMovieSuffix;
extern s32 x3_gStudioEntrySkip;
void x3_xglFontSelectFinalCallback(int mode);
void x3_gameClearRuntimeFlag(void);

/*
 * Plays a movie file (the name plus the suffix at gameMovieSuffix) with its caption script: drives
 * moviePlayerFrameStep until the movie ends, or until START pauses it and the pad skips it or soft-resets.
 * The display environment is switched for the movie and restored on exit.
 */
void x3_moviePlayWithCaptions(char *movieName) {
    char fullName[64];
    MoviePlayerRecord player;
    GsDispEnv savedEnv;
    int choice;
    char *workCursor;
    u8 *movieWorkBuffer;
    char *srcCursor;
    char *dstCursor;
    unsigned short padPressed;

    captionPlayMode.imageBuffer = 0;
    if ((GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_ABORT) != 0) {
        return;
    }
    x3_freecam_movie(); /* PORT: no world for the free camera (x3_freecam.h) */
    do {
    } while (x3_xglCdServiceIfPending() != 0);
    x3_xglFontLoad(0, 0);
    x3_moviePlayerSetDimensions(512, 320);
    movieWorkBuffer = x3_poolBlockAlloc(x3_movieRenderBufferBaseSize() + MOVIE_CAPTION_ROOM + 0x4000);
    workCursor = (char *)movieWorkBuffer;
    x3_xglRenderClearDepth();
    x3_xglRenderLockSet();
    x3_movieClearGsMemory();
    x3_gRenderStateBlock.stretchFullColor = 1;
    x3_soundSlotSetPause(0, 1);

    srcCursor = movieName;
    dstCursor = fullName;
    while ((*dstCursor = *srcCursor) != 0) {
        srcCursor++;
        dstCursor++;
    }
    srcCursor = (char *)x3_gameMovieSuffix;
    while ((*dstCursor = *srcCursor) != 0) {
        srcCursor++;
        dstCursor++;
    }

    do {
        choice = 0;
        workCursor = x3_captionLoadFile(workCursor, "mov/", fullName);
        x3_moviePlayerSetupObject(&player, (unsigned char *)workCursor, x3_gSaveImage.unmodeled_0029[0]);
        player.origin_x = 0;
        player.origin_y = 55;
        if (x3_moviePlayerStartFile(&player, fullName) >= 0) {
            savedEnv = x3_xglRenderDispEnvBlock;
            x3_gRenderStateBlock.dispfb_base = 0x150; /* movie frame buffer and texture base words */
            x3_gRenderStateBlock.texture_base = 0xC0;
            x3_xglRenderSetDefDispEnv(&x3_xglRenderDispEnvBlock, 0, 0x280, 0x1C0, 0, 0);
            x3_monitorSetupRun(0);
            x3_xglRenderDispEnvBlock.secondDispfb.packed = x3_xglRenderDispEnvBlock.firstDispfb.packed;
            x3_xglRenderDispEnvBlock.secondDisplay.packed = x3_xglRenderDispEnvBlock.firstDisplay.packed;
            player.waitFrames = 32;
            x3_gVsyncsPerFrame = x3_gStudioEntrySkip = 1;
            /* The original called a packet that drew opaque black over the whole picture. */
            movieBlackScreen();

            while (x3_moviePlayerFrameStep(&player, &choice) == 0) {
                if (player.frame_stamp >= 0) {
                    if (player.waitFrames > 0) {
                        player.waitFrames--;
                    } else if ((x3_PadData[0].pressed & PAD_START) != 0) {
                        x3_moviePlayerPause(&player, 1);
                        player.waitFrames = 32;
                        if ((x3_PadData[0].heldAndPressed & PAD_SOFT_RESET) == PAD_SOFT_RESET) {
                            x3_gameAbortRequest();
                            break;
                        }
                        x3_xglClockSampleDayTime();
                        x3_seVoiceStartDriver(0x1A);
                        x3_xglFontSelectFinalCallback(1);
                        x3_xglSleep();
                        x3_gameClearRuntimeFlag();
                        for (;;) {
                            if (player.waitFrames > 0) {
                                player.waitFrames--;
                            } else {
                                padPressed = x3_PadData[0].pressed;
                                if ((padPressed & PAD_TRIANGLE) != 0) {
                                    break;
                                }
                                if ((padPressed & PAD_START) != 0) {
                                    break;
                                }
                            }
                            x3_xglSleep();
                        }
                        if ((x3_PadData[0].heldAndPressed & PAD_SOFT_RESET) == PAD_SOFT_RESET) {
                            x3_gameAbortRequest();
                            break;
                        }
                        x3_xglClockShiftStartTime();
                        if ((x3_PadData[0].pressed & PAD_TRIANGLE) != 0) {
                            x3_seVoiceStartDriver(2);
                            player.waitFrames = 64;
                            break;
                        }
                        x3_seVoiceStartDriver(0x1A);
                        player.waitFrames = 32;
                        x3_moviePlayerPause(&player, 0);
                        x3_captionPlayIndex(player.frame_stamp);
                    }
                }
                x3_xglSleep();
            }
            x3_xglSleep();
            x3_moviePlayerReleaseHandle(&player);
            x3_gVsyncsPerFrame = 2;
            x3_gStudioEntrySkip = 0;
            x3_gRenderStateBlock.dispfb_base = 0x70;
            x3_gRenderStateBlock.texture_base = 0x1C0;
            x3_xglRenderDispEnvBlock = savedEnv;
        } else {
            x3_moviePlayerReleaseHandle(&player);
        }
    } while (choice != 0);

    x3_gRenderStateBlock.stretchFullColor = 0;
    x3_xglRenderSwapBase();
    x3_xglRenderLockClear();
    x3_xglSleep();
    x3_xglFontLoad(1, 0);
    x3_xglFontPrintDirect("$init;");
    if (captionPlayMode.imageBuffer != 0) {
        captionImagesRelease();
        x3_poolBlockFree(captionPlayMode.imageBuffer);
    }
    x3_poolBlockFree(movieWorkBuffer);
    x3_soundSlotSetPause(0, 0);
}


/* Keeps the picture on show for the fades of the screens below: the original drew the page shown into the work page
 * (work_buffer_base), which DrawBack reads, and a half-size copy into the 256-wide page at 0xC0, each a plain sprite
 * of the texels. */
void x3_movieCopyDisplayPage(void) {
    X3PageDraw draw;
    ZrState state;
    int reducedPage;

    x3_pageDrawValues(&draw, X3_PAGE_WORK, X3_PAGE_LAST, 1, 0);
    draw.test = 0;
    if (x3_pageDrawBegin(&draw, &state)) {
        x3_pageDrawSprite(&draw, SCREEN_SPRITE_X0, SCREEN_SPRITE_Y0, SCREEN_SPRITE_X1, SCREEN_SPRITE_Y1, 0, 0,
                          SCREEN_PICTURE_WIDTH << 4, SCREEN_PICTURE_HEIGHT << 4, 0, SCREEN_COLOR_NEUTRAL);
    }
    reducedPage = x3_pageOfBase(0xC0);
    if (reducedPage >= 0) {
        x3_pageDrawValues(&draw, reducedPage, X3_PAGE_LAST, 1, 0);
        draw.test = 0;
        if (x3_pageDrawBegin(&draw, &state)) {
            x3_pageDrawSprite(&draw, SCREEN_SPRITE_X0, SCREEN_SPRITE_Y0, 0x7FF8, 0x7FF7, 0, 0, SCREEN_PICTURE_WIDTH << 4,
                              SCREEN_PICTURE_HEIGHT << 4, 0, SCREEN_COLOR_NEUTRAL);
        }
    }
    x3_pageDone();
}

/* The image the decoded picture is shown with, and what it was filled from: the buffer and its
 * XXH3 content key. The screens draw the same buffer on every frame, and the image is filled again
 * only when the buffer is another one or its pixels changed (a new picture was decoded into it). */
static const char screenPictureKey = 0;
static ZrImage *screenPictureImage;
static uint64_t screenPictureGen;
static const void *screenPictureSource;
static unsigned char screenPictureHash[16];
static int screenPictureHashValid;

/* Puts the 512 x 448 picture at framebuffer into the frame as the original's transfer into the page shown did: the
 * pixels as they are, no blending, no tests, no depth written. On a wider picture it stays in the middle with black
 * sides. A null framebuffer draws nothing. */
void x3_DrawImage(u8 *framebuffer) {
    ZrImage *image;
    uint64_t gen;
    unsigned char hash[16];

    if (framebuffer == 0) {
        return;
    }
    image = x3_picture_image(&screenPictureKey, SCREEN_PICTURE_WIDTH, SCREEN_PICTURE_HEIGHT);
    if (image == 0) {
        return;
    }
    gen = x3_picture_image_generation(&screenPictureKey);
    zfs_content_key(framebuffer, (size_t)SCREEN_PICTURE_WIDTH * SCREEN_PICTURE_HEIGHT * 4, hash);
    if (!screenPictureHashValid || image != screenPictureImage || gen == 0 || gen != screenPictureGen ||
        (const void *)framebuffer != screenPictureSource || memcmp(hash, screenPictureHash, sizeof(hash)) != 0) {
        zr_image_update(image, framebuffer);
        screenPictureImage = image;
        screenPictureGen = gen;
        screenPictureSource = framebuffer;
        memcpy(screenPictureHash, hash, sizeof(hash));
        screenPictureHashValid = 1;
    }
    x3_frame_layer_begin(ZR_LAYER_INTERFACE);
    x3_picture_black_sides();
    x3_picture_draw(image, 0, 0, SCREEN_PICTURE_WIDTH, SCREEN_PICTURE_HEIGHT, 0, 0);
    x3_frame_layer_end();
}

/* The panel the synopsis screen shows and what its image was filled from. */
static ZrImage *synopsisPanelImage;
static uint64_t synopsisPanelGen;
static const void *synopsisPanelSource;
static int synopsisPanelWidth;
static int synopsisPanelHeight;
static unsigned char synopsisPanelHash[16];
static int synopsisPanelHashValid;

/* Draws the synopsis panel: its picture as one sprite at (x, y) in pixels, colour (0x80, 0x80, 0x80, alpha)
 * modulating the picture with its alpha, blended as (Cs - Cd) * As + Cd, the depth test always passing. 0x6FF8 and
 * 0x71F7 are the corners of the screen origin in sixteenths of a pixel. The original sent the picture into texture
 * memory first. */
void x3_GameSynopsisDrawPanel(GameSynopsisPanel *panel, int x, int y, int alpha) {
    ZrState state;
    X3DrawVertex corners[2];
    ZrImage *picture;
    uint64_t gen;
    unsigned char hash[16];
    int origin_x;
    int origin_y;

    if (panel->image == 0) {
        return;
    }
    if (alpha == 0) {
        return;
    }
    if (panel->width <= 0 || panel->height <= 0) {
        return;
    }
    picture = x3_picture_image(&synopsisPanelSource, panel->width, panel->height);
    if (picture == 0) {
        return;
    }
    gen = x3_picture_image_generation(&synopsisPanelSource);
    zfs_content_key(panel->image, (size_t)panel->width * (size_t)panel->height * 4, hash);
    if (!synopsisPanelHashValid || picture != synopsisPanelImage || gen == 0 || gen != synopsisPanelGen ||
        panel->image != synopsisPanelSource || panel->width != synopsisPanelWidth ||
        panel->height != synopsisPanelHeight || memcmp(hash, synopsisPanelHash, sizeof(hash)) != 0) {
        zr_image_update(picture, panel->image);
        synopsisPanelImage = picture;
        synopsisPanelGen = gen;
        synopsisPanelSource = panel->image;
        synopsisPanelWidth = panel->width;
        synopsisPanelHeight = panel->height;
        memcpy(synopsisPanelHash, hash, sizeof(hash));
        synopsisPanelHashValid = 1;
    }
    origin_x = 0x6FF8;
    origin_y = 0x71F7;
    x3_draw_state(&state);
    x3_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
    x3_draw_blend(&state, 0, 1, 0, 1, 0);
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = picture;
    state.texture_function = ZR_TFX_MODULATE;
    state.texture_alpha = 1;
    memset(corners, 0, sizeof(corners));
    corners[0].x = X3_DRAW_X(x * 16 + origin_x);
    corners[0].y = X3_DRAW_Y(y * 16 + origin_y);
    corners[1].x = X3_DRAW_X((x + panel->width) * 16 + origin_x);
    corners[1].y = X3_DRAW_Y((y + panel->height) * 16 + origin_y);
    corners[1].u = panel->width * 16;
    corners[1].v = panel->height * 16;
    corners[1].rgba = 0x808080u | ((u32)(alpha & 0xFF) << 24);
    corners[0].rgba = corners[1].rgba;
    x3_frame_layer_begin(ZR_LAYER_INTERFACE);
    x3_draw_primitives(&state, X3_DRAW_SPRITES, corners, 2, panel->width, panel->height);
    x3_frame_layer_end();
}

/* Draws the work page (the picture kept by movieCopyDisplayPage) over the whole picture with the given strength:
 * (Cs - Cd) * FIX + Cd, 128 shows the kept picture only, 0 leaves the frame. The texels are 24-bit, the depth test
 * always passes. */
void x3_DrawBack(int alpha) {
    X3PageDraw draw;
    ZrState state;
    int nonnegative_alpha;

    nonnegative_alpha = alpha < 0 ? 0 : alpha;
    x3_pageDrawValues(&draw, X3_PAGE_FRAME, X3_PAGE_WORK, 0, 0);
    x3_pageDrawBlend(&draw, 0, 1, 2, 1, nonnegative_alpha);
    draw.test = 0x30000;
    if (x3_pageDrawBegin(&draw, &state)) {
        x3_pageDrawSprite(&draw, SCREEN_SPRITE_X0, 0x71F8, SCREEN_SPRITE_X1, 0x8DF8, 0, 0, SCREEN_PICTURE_WIDTH << 4,
                          SCREEN_PICTURE_HEIGHT << 4, 0, SCREEN_COLOR_NEUTRAL);
    }
    x3_pageDone();
}

/* Darkens the whole picture: a grey sprite taken off it as Cd - Cs * FIX (at 0xFF the picture is black). */
static void gameOverDrawFade(int fix) {
    ZrState state;

    x3_draw_state(&state);
    x3_draw_test(&state, 0, 0, 0, 0, 0, 0, 1, 1);
    x3_draw_blend(&state, 2, 0, 2, 1, fix);
    state.anchor = ZR_ANCHOR_FILL;
    x3_draw_fill(&state, 0, 0, SCREEN_PICTURE_WIDTH, SCREEN_PICTURE_HEIGHT, 0, SCREEN_COLOR_NEUTRAL);
}

/* Draws framebuffer with DrawImage on two frames, with xglSleep before, between and after the draws. */
void x3_redraw_frame(void *framebuffer) {
    x3_xglSleep();
    x3_DrawImage(framebuffer);
    x3_xglSleep();
    x3_DrawImage(framebuffer);
    x3_xglSleep();
}

#define MOVIE_ICON_TEX0 0x2007668629343800ULL /* the menu atlas, 8-bit indexed, 1024 x 256 */
#define MOVIE_ICON_WIDTH 18
#define MOVIE_ICON_HEIGHT 17
#define MOVIE_ICON_V 151        /* texel row of the icon strip */
#define MOVIE_ICON_STEP 20      /* x advance per icon */
#define MOVIE_ICON_SUBPIXEL_X 8 /* added to the 12.4 corner positions */
#define MOVIE_ICON_SUBPIXEL_Y 0x27

extern u8 x3_gMenuAtlasBuffer[];

/*
 * The font's inline icon callback (the \b escape of the screen texts): a textured 18 x 17 sprite of the icon
 * iconIndex of the menu atlas at the cursor, blended as (Cs - Cd) * As + Cd with the cursor's alpha, then the cursor
 * moves 20 pixels right. The original closed the font's open direct block, sent the atlas to texture memory and added
 * the sprite to the font's packet.
 */
void x3_movieFontIconDraw(FontDrawCursor *rec, unsigned int iconIndex) {
    ZrState state;
    X3DrawVertex corners[2];
    int texWidth;
    int texHeight;
    int iconU;
    int iconLeft;
    int iconTop;
    uint32_t rgba;
    /* First texel column of each mode's icon. */
    static const u8 iconColumn[4] = {0x01, 0x12, 0x24, 0x36};

    x3_xglPacketTextureTrans(x3_gMenuAtlasBuffer);
    iconLeft = ((s16)rec->offset_x + (s16)rec->x) << 4;
    iconU = iconColumn[iconIndex & 3] << 4;
    iconTop = ((s16)rec->offset_y + (s16)rec->y) << 4;
    rec->x += MOVIE_ICON_STEP;
    x3_draw_state(&state);
    if (!x3_draw_texture_word(&state, MOVIE_ICON_TEX0, &texWidth, &texHeight)) {
        return;
    }
    x3_draw_blend(&state, 0, 1, 0, 1, 0);
    rgba = MOVIE_ICON_RGB | (MOVIE_ICON_RGB << 8) | (MOVIE_ICON_RGB << 16) | ((uint32_t)rec->alpha << 24);
    memset(corners, 0, sizeof(corners));
    corners[0].x = X3_DRAW_X(iconLeft + MOVIE_ICON_SUBPIXEL_X);
    corners[0].y = X3_DRAW_Y(iconTop + MOVIE_ICON_SUBPIXEL_Y);
    corners[0].z = (u32)rec->depth;
    corners[0].u = iconU;
    corners[0].v = MOVIE_ICON_V << 4;
    corners[0].rgba = rgba;
    corners[1].x = X3_DRAW_X(iconLeft + MOVIE_ICON_SUBPIXEL_X + (MOVIE_ICON_WIDTH << 4));
    corners[1].y = X3_DRAW_Y(iconTop + MOVIE_ICON_SUBPIXEL_Y + (MOVIE_ICON_HEIGHT << 4));
    corners[1].z = (u32)rec->depth;
    corners[1].u = iconU + (MOVIE_ICON_WIDTH << 4);
    corners[1].v = (MOVIE_ICON_V + MOVIE_ICON_HEIGHT) << 4;
    corners[1].rgba = rgba;
    x3_draw_primitives(&state, X3_DRAW_SPRITES, corners, 2, texWidth, texHeight);
}

/* Finds the texts of a screen text table (.txd) at textTableBase and expands their escape codes in place. The table
 * is a list of 32-bit offsets from the start of the file, the first of which is also the size of the table. The
 * original added the address of the file to each word in place. Here the strings go into texts (at most maxTexts).
 * Returns the number of texts. */
int x3_captionTableRelocate(u8 *textTableBase, s32 tag, char **texts, int maxTexts) {
    u32 tableBytes;
    u32 offset;
    int count;
    int entry;
    int callback;
    u8 *stringDst;
    u8 *stringSrc;
    s16 escapeCode; /* 16-bit character code: the original does its arithmetic in HImode */

    memcpy(&tableBytes, textTableBase, sizeof(tableBytes));
    count = (int)(tableBytes / sizeof(u32));
    if (count > maxTexts) {
        count = maxTexts;
    }
    for (entry = 0; entry < count; entry++) {
        memcpy(&offset, textTableBase + entry * sizeof(u32), sizeof(offset));
        texts[entry] = (char *)textTableBase + offset;
    }
    callback = x3_xglFontRegisterExtFunc(x3_movieFontIconDraw);

    /* Rewrite each text string in place, expanding escape codes. */
    for (entry = 0; entry < count; entry++) {
        stringSrc = (u8 *)texts[entry];
        stringDst = stringSrc;
        do {
            escapeCode = (s8)*stringSrc++;
            if (escapeCode == '\\') {
                escapeCode = (s8)*stringSrc++;
                if (escapeCode == 'n') {
                    escapeCode = 0xA;
                } else if (escapeCode == 'b') {
                    /* The number of the registered callback in place of its address. */
                    stringDst[0] = 0x17;
                    stringDst[1] = (u32)callback >> 16;
                    stringDst[2] = (u32)callback >> 8;
                    stringDst[3] = (u32)callback;
                    stringDst[4] = 0;
                    stringDst[5] = 0;
                    stringDst[6] = 0;
                    stringDst += 7;
                    escapeCode = (s8)stringSrc[5] + 0xD0;
                    stringSrc += 6;
                } else if ((u16)(escapeCode - '0') < 8) {
                    u32 octal = 0;
                    do {
                        octal = octal * 8 + (escapeCode & 7);
                        escapeCode = (s8)*stringSrc++;
                    } while ((u32)(escapeCode - '0') < 8);
                    stringSrc--;
                    escapeCode = (s16)(octal + 0x100);
                }
            } else if (escapeCode == '$') {
                do {
                    *stringDst++ = escapeCode;
                    escapeCode = (s8)*stringSrc++;
                } while (escapeCode != ';');
            } else if ((s8)escapeCode < 0) {
                *stringDst++ = escapeCode;
                escapeCode = (s8)*stringSrc++;
            } else if (tag > 0) {
                if ((escapeCode & 0xF8) == '0') {
                    escapeCode = tag + '0';
                }
            }
            *stringDst++ = escapeCode;
        } while (escapeCode != 0);
    }
    return count;
}

/* The disc change text path; its "xx" (+4) is where the language code goes. */
extern u8 x3_gDiscChangeTxdPath[];

/* Loads the text table of the screens (mnu\xx\discchg.txd, which holds the texts of the intermission and the disc
 * change screens) to location and finds its texts with captionTableRelocate, textTag as the digit tag. */
int x3_screenTextTableLoad(u8 *location, s32 textTag, char **texts, int maxTexts) {
    x3_xglGetLanguageCode((char *)x3_gDiscChangeTxdPath + 4);
    x3_xglCdReadFile((const char *)x3_gDiscChangeTxdPath, location, 0, CD_NOTIFY_CURRENT);
    return x3_captionTableRelocate(location, textTag, texts, maxTexts);
}

/* The texts of the screen text table of the intermission and the disc change screens. */
static char *screenTexts[SCREEN_TEXT_MAX];

/* PORT: the fades of these screens in a loop that advances by pieces (main/step_loop.h). The level steps once per logic
 * frame; a picture between two logic frames draws it on its way from the level that the logic frame before drew, and
 * a frame without a logic frame's start draws the image and the fade again. */
static void gameOverFadeDraw(u8 *framebuffer, int from, int to, int back) {
    const int shown = x3_StepShownBetween(from, to, x3_StepShown);

    x3_DrawImage(framebuffer);
    if (back) {
        x3_DrawBack(shown);
    } else {
        gameOverDrawFade(shown);
    }
}

static void gameOverFadeDrawRun(u8 *framebuffer, int from, int to, int back) {
    x3_StepLoopDrawRunBegin();
    gameOverFadeDraw(framebuffer, from, to, back);
    x3_StepLoopDrawRunEnd();
}

/* Game over screen: decodes its picture, fades it in from the previous frame, waits at least 121 frames for START or
 * CIRCLE, then fades it out (Cd - Cs * FIX, FIX rising to 0xFF). */
void x3_gameOverScreen(void) {
    extern u8 x3_gGameOverPicturePath[];
    u8 *screenBuffer;
    JpegDecodeControl jpegRequest;
    int fade;
    int idleFrames;
    int shownFrom;
    int drawn;

    x3_soundChannelsReset();
    x3_soundSlotsReset();
    x3_movieCopyDisplayPage();
    x3_xglSleep();
    x3_xglRenderClearDepth();
    screenBuffer = (u8 *)x3_poolBlockAlloc(SCREEN_BUFFER_SIZE);
    x3_xglGetLanguageCode((char *)x3_gGameOverPicturePath + 4);
    x3_xglCdReadFile((const char *)x3_gGameOverPicturePath, screenBuffer + SCREEN_JPEG_OFFSET, 0, CD_NOTIFY_DUMMY);
    memset(&jpegRequest, 0, sizeof(jpegRequest));
    jpegRequest.jpegBytes = screenBuffer + SCREEN_JPEG_OFFSET;
    jpegRequest.decodedBuffer = screenBuffer;
    x3_xglJpegDecode(&jpegRequest);
    fade = 0x80;
    idleFrames = 0;
    shownFrom = fade;
    for (;;) {
        /* PORT: a frame without a logic frame's start draws the fade again (gameOverFadeDraw). */
        if (!x3_StepLoopFrameBegin()) {
            gameOverFadeDrawRun(screenBuffer, shownFrom, fade, 1);
            continue;
        }
        shownFrom = fade;
        if (fade > 0) {
            fade -= 2;
        } else {
            idleFrames++;
            if (idleFrames >= 0x79 && (x3_PadData[0].pressed & (PAD_START | PAD_CIRCLE)) != 0) {
                break;
            }
        }
        gameOverFadeDraw(screenBuffer, shownFrom, fade, 1);
        x3_StepLoopFrameEnd();
    }
    x3_StepLoopLeave();
    x3_xglSleep();
    fade = 4;
    drawn = fade;
    shownFrom = fade;
    do {
        /* PORT: as the fade-in above; the level drawn is the one before its step. */
        if (!x3_StepLoopFrameBegin()) {
            gameOverFadeDrawRun(screenBuffer, shownFrom, drawn, 0);
            continue;
        }
        shownFrom = drawn;
        drawn = fade;
        gameOverFadeDraw(screenBuffer, shownFrom, drawn, 0);
        x3_StepLoopFrameEnd();
        if (fade >= 0xFF) {
            break;
        }
        fade += 4;
        if (fade >= 0x100) {
            fade = 0xFF;
        }
    } while (1);
    x3_StepLoopLeave();
    x3_soundSlotsReset();
    x3_xglSleep();
    x3_xglSleep();
    x3_picture_release(&screenPictureKey);
    screenPictureSource = 0;
    screenPictureHashValid = 0;
    screenPictureImage = 0;
    screenPictureGen = 0;
    x3_poolBlockFree(screenBuffer);
}

/* Prints text 10 of the screen text table (the style of the texts) and then text textIndex, at full alpha. */
void x3_screenTextPrintEntry(char **textTable, s32 textIndex) {
    x3_xglFontPrintDirect("$alpha0,1,0,1,0,0x80;");
    x3_xglFontPrintDirect(textTable[10]);
    x3_xglFontPrintDirect(textTable[textIndex]);
}

int x3_discChangeScreenRun(int mode);

const char x3_gIntermissionSoundName[16] = "sys\\system08\000\000\000\000";
const char x3_gIntermissionPlaylistStartName[16] = "sys\\system09\000\000\000\000";
const char x3_gIntermissionPlaylistNextName[16] = "sys\\system10\000\000\000\000";

/* Intermission screen queued in gGameLoopRuntimeStorage.pendingMovie: shows the numbered picture with its text
 * entries, offers the save screen (saveScreenRun) on CIRCLE and a confirmation on CROSS, and asks for disc 2 through
 * the disc change screen (discChangeScreenRun) when the save state index is 0xF0. */
void x3_intermissionScreenRun(void) {
    extern u8 x3_gIntermissionPicturePath[];
    s32 pendingCount;
    u8 *screenBuffer;
    u8 *movieDst;
    JpegDecodeControl jpegRequest;
    int fade;
    int holdFrames;
    int quit;
    int shownFrom;

    quit = 0;
    if ((GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_ABORT) != 0) {
        return;
    }
    pendingCount = GAME_LOOP_BLOCK->pendingMovie;
    if (pendingCount == 0 || x3_gGameBootMode == 2) {
        return;
    }
    GAME_LOOP_BLOCK->pendingMovie = 0;
    /* PORT: keep Cue 2 (cutscene/FMV skip chime) playing across fast PC ZPK loads into intermission. */
    x3_soundChannelsResetKeepCue(2);
    x3_soundSlotSetVolume(0, 0, 8);
    x3_soundSlotSetVolume(1, 0, 8);
    while (x3_xglCdServiceIfPending() != 0) {
    }
    screenBuffer = (u8 *)x3_poolBlockAlloc(SCREEN_BUFFER_SIZE);
    movieDst = screenBuffer + INTERMISSION_FILE_OFFSET;
    x3_gIntermissionPicturePath[9] = pendingCount / 10 + '0';
    x3_gIntermissionPicturePath[10] = pendingCount % 10 + '0';
    if (x3_xglCdReadFile((const char *)x3_gIntermissionPicturePath, movieDst, 0, CD_NOTIFY_DUMMY) < 0) {
        return;
    }
    sGameMovieScreenRunning = 1;
    memset(&jpegRequest, 0, sizeof(jpegRequest));
    jpegRequest.jpegBytes = movieDst;
    jpegRequest.decodedBuffer = screenBuffer;
    x3_xglJpegDecode(&jpegRequest);
    x3_screenTextTableLoad(movieDst, 0, screenTexts, SCREEN_TEXT_MAX);
    x3_movieCopyDisplayPage();
    x3_xglSleep();
    fade = 0x80;
    holdFrames = 0;
    shownFrom = fade;
    for (;;) {
        /* PORT: a frame without a logic frame's start draws the fade again (gameOverFadeDraw). */
        if (!x3_StepLoopFrameBegin()) {
            gameOverFadeDrawRun(screenBuffer, shownFrom, fade, 1);
            continue;
        }
        shownFrom = fade;
        if (fade > 0) {
            fade -= 2;
        } else {
            holdFrames++;
            if (holdFrames >= 6) {
                break;
            }
        }
        gameOverFadeDraw(screenBuffer, shownFrom, fade, 1);
        x3_StepLoopFrameEnd();
    }
    x3_StepLoopLeave();
    x3_soundSlotStop(1);
    x3_soundSlotSetVolume(1, -1, 0);
    x3_soundSlotStartNumbered(1, x3_gIntermissionSoundName);
    for (;;) {
        x3_DrawImage(screenBuffer);
        if ((x3_PadData[0].pressed & PAD_CIRCLE) != 0) {
            x3_seVoiceStartDefault(2);
            x3_soundSlotSetVolume(1, 0, 8);
            x3_xglSleep();
            x3_DrawImage(screenBuffer);
            if (x3_saveScreenRun(4) != 0) {
                x3_picture_release(&screenPictureKey);
                screenPictureSource = 0;
                screenPictureHashValid = 0;
                screenPictureImage = 0;
                screenPictureGen = 0;
                x3_poolBlockFree(screenBuffer);
                screenBuffer = 0;
                break;
            }
            x3_soundSlotStop(1);
            x3_soundSlotSetVolume(1, -1, 0);
            x3_soundSlotStartNumbered(1, x3_gIntermissionSoundName);
        }
        x3_screenTextPrintEntry(screenTexts, 0xB);
        if ((x3_PadData[0].pressed & PAD_CROSS) != 0) {
            x3_seVoiceStartDefault(8);
            x3_soundSlotPlayPlaylist(1, x3_gIntermissionPlaylistStartName, x3_gIntermissionPlaylistNextName, 0);
            do {
                x3_xglSleep();
                x3_DrawImage(screenBuffer);
                x3_screenTextPrintEntry(screenTexts, 0xC);
            } while ((x3_PadData[0].pressed & (PAD_CIRCLE | PAD_CROSS)) == 0);
            if ((x3_PadData[0].pressed & PAD_CIRCLE) != 0) {
                x3_seVoiceStartDefault(2);
                x3_soundSlotSetVolume(1, 0, 8);
                x3_redraw_frame(screenBuffer);
                break;
            }
            x3_seVoiceStartDefault(8);
            x3_soundSlotStartNumbered(1, x3_gIntermissionSoundName);
        }
        if ((x3_PadData[0].heldAndPressed & PAD_SOFT_RESET) == PAD_SOFT_RESET) {
            x3_gameAbortRequest();
            quit = 1;
            break;
        }
        x3_xglSleep();
    }
    x3_xglSleep();
    if (screenBuffer != 0) {
        x3_picture_release(&screenPictureKey);
        screenPictureSource = 0;
        screenPictureHashValid = 0;
        screenPictureImage = 0;
        screenPictureGen = 0;
        x3_poolBlockFree(screenBuffer);
    }
    sGameMovieScreenRunning = 0;
    if (quit == 0 && x3_storyProgressGet() == 0xF0) {
        x3_discChangeScreenRun(2);
    }
}

const char x3_gDiscChangeTablePath[16] = "mnu\\diskchg.bin\000";

/* Word index of the table of diskchg.bin, entry 0 taken as offset 0. */
static u32 discChangeTableWord(const u8 *table, int index) {
    u32 word;

    if (index == 0) {
        return 0;
    }
    memcpy(&word, table + index * sizeof(u32), sizeof(word));
    return word;
}

/*
 * Disc change screen: discMode & 0xF is the disc wanted (1 or 2; anything else returns -1). Loads the
 * diskchg.bin text and sound tables and the JPEG background, then waits until that disc is in the drive,
 * showing a status text (and its sound) for the drive state. With discMode > 0x10 the work area is the fixed
 * 0xE00000 buffer, otherwise it is allocated. Returns 1 when the player quits with the pad, else 0.
 */
s32 x3_discChangeScreenRun(s32 discMode) {
    extern const char x3_gDiscChangeTablePath[];
    extern u8 x3_gDiscChangeSoundIndexTable[];
    JpegDecodeControl jpegRequest;
    void *soundCheck; /* the work buffer of sound slot 1, as soundWorkSource stores it */
    u8 *discWork;
    s32 soundWorkBytes;
    s32 disc;
    s32 diskMask;
    s32 fade;
    s32 quitResult;
    s32 diskStatus;
    s32 selected;
    u8 *soundTable;
    u8 *soundData;
    s32 shownSound;
    u8 *workCursor;
    s32 pending;
    char **discTexts = screenTexts;
    s32 hadError;
    s32 readyText;
    s32 wrongDiscText;

    disc = discMode & 0xF;
    diskMask = 1 << (disc - 1);
    quitResult = 0;
    if ((unsigned)(disc - 1) >= 2) {
        return -1;
    }
    fade = x3_xglRenderGlobalFadeValueGet();
    x3_xglRenderGlobalFadeValueSet(0);
    x3_soundWorkSource(1, &soundCheck, 0);
    soundWorkBytes = soundCheck != 0 ? 0 : MOVIE_CLEAR_BYTES;
    /* discMode == 0x10 allocates and is never freed below; not reachable, disc 0 has returned. */
    if (discMode > 0x10) {
        discWork = x3_memUpperAt(DISC_CHANGE_FIXED_WORK_ADDRESS);
    } else {
        discWork = x3_poolBlockAlloc(SCREEN_BUFFER_SIZE + soundWorkBytes);
    }
    workCursor = discWork;
    if (soundWorkBytes > 0) {
        x3_soundWorkSource(1, workCursor, soundWorkBytes);
        workCursor += soundWorkBytes;
    }
    /* do ... while (0) is only a break target: the screen is skipped when the wanted disc is already in. */
    do {
        pending = 0;
        diskStatus = x3_xglCdDiskCheck();
        if (diskStatus == DISC_CHECK_RETRY) {
            pending = 1;
            diskStatus = x3_xglCdDiskCheck();
        }
        if (diskStatus > 0 && (diskStatus & diskMask) != 0) {
            if (pending != 0) {
                x3_xglCdArcReset();
            }
            break;
        }
        x3_screenTextTableLoad(workCursor, disc, discTexts, SCREEN_TEXT_MAX);
        /* PORT: word the disc-wait prompts for converting the disc in the launcher. */
        {
            char *waitText = (char *)x3_text(disc == 2 ? X3_TEXT_MAIN_DISC_PC_WAIT_2 : X3_TEXT_MAIN_DISC_PC_WAIT_1);

            discTexts[1] = waitText;
            discTexts[2] = waitText;
            discTexts[3] = waitText;
            discTexts[4] = (char *)x3_text(X3_TEXT_MAIN_DISC_PC_CHECKING);
        }
        workCursor += DISC_CHANGE_NAMES_BYTES;
        /* diskchg.bin: the size of its table of word offsets, then the other offsets, all from the 64-byte aligned end
         * of the table. Entry 0 (the size) stands for offset 0, the JPEG picture. The original turned the words into
         * addresses in place. Here the data is found through discChangeTableEntry. */
        soundTable = workCursor;
        workCursor += DISC_CHANGE_TABLE_BYTES;
        x3_xglCdReadFile(x3_gDiscChangeTablePath, soundTable, 4, CD_NOTIFY_DUMMY);
        soundData = soundTable + ((discChangeTableWord(soundTable, 0) + 0x3F) & ~0x3Fu);
        memset(&jpegRequest, 0, sizeof(jpegRequest));
        hadError = 0;
        jpegRequest.jpegBytes = soundData;
        jpegRequest.decodedBuffer = workCursor;
        x3_xglJpegDecode(&jpegRequest);
        x3_soundSlotStop(1);
        pending = 0;
        x3_soundSlotSetVolume(1, -1, 0);
        shownSound = 0;
        /* Text indices held in locals, as the original does: readyText lives in a saved register and
         * wrongDiscText is rematerialized at its use (li a0,2), like the -3 status constant. */
        readyText = 4;
        wrongDiscText = 2;
        sGameMovieScreenRunning = 1;
        for (;;) {
            x3_DrawImage(workCursor);
            diskStatus = x3_xglCdDiskCheck();
            if (diskStatus == DISC_CHECK_RETRY) {
                hadError = 1;
            }
            if (diskStatus > 0 && (diskStatus & diskMask) != 0) {
                if (pending == 1) {
                    break;
                }
                x3_xglCdArcReset();
                pending = 1;
            } else {
                if (pending != 0) {
                    diskStatus = DISC_CHECK_REMOVED;
                }
                pending = 0;
            }
            selected = 1;
            x3_xglFontPrintDirect(discTexts[0]);
            x3_xglFontPrintDirect("$alpha0,1,0,1,0,0x80;");
            if (hadError != 0) {
                if (diskStatus <= 0) {
                    selected = diskStatus != DISC_CHECK_REMOVED ? diskStatus + 3 : readyText;
                } else {
                    selected = (diskStatus & diskMask) != 0 ? readyText : wrongDiscText;
                }
            }
            x3_xglFontPrintDirect(discTexts[selected]);
            /* gDiscChangeSoundIndexTable holds one byte per status text row (from 1) and disc (1 or 2): two sound table
             * indices, one per nibble. The low nibble is started when the byte changes; `shown` keeps that byte, and
             * gets 0x100 added once the high nibble's sound has been started after the first one ends. */
            {
                u8 want = x3_gDiscChangeSoundIndexTable[selected * 2 + disc - 3];
                if (want != (shownSound & 0xFF)) {
                    x3_soundSlotStartMemory(1, soundData + discChangeTableWord(soundTable, want & 0xF));
                    shownSound = want;
                } else if (shownSound < 0x100 && (shownSound & 0xF0) != 0) {
                    if (x3_soundSlotStatus(1) == 5) {
                        x3_soundSlotStartMemory(1, soundData + discChangeTableWord(soundTable, (shownSound >> 4) & 0xF));
                        shownSound += 0x100;
                    }
                }
            }
            if (selected != readyText && (x3_PadData[0].heldAndPressed & PAD_SOFT_RESET) == PAD_SOFT_RESET) {
                x3_gameAbortRequest();
                quitResult = 1;
                break;
            }
            x3_xglSleep();
        }
        sGameMovieScreenRunning = 0;
    } while (0);
    x3_xglRenderGlobalFadeValueSet(fade);
    x3_xglSleep();
    x3_xglSleep();
    if (soundWorkBytes > 0) {
        x3_soundWorkSource(1, 0, 0);
    }
    x3_picture_release(&screenPictureKey);
    screenPictureSource = 0;
    screenPictureHashValid = 0;
    screenPictureImage = 0;
    screenPictureGen = 0;
    if (discMode < 0x10) {
        x3_poolBlockFree(discWork);
    }
    return quitResult;
}

/* Prints prefix, text and suffix with xglFontPrintDirect, in that order; a null argument is skipped. */
void x3_fontPrintOptionalTriple(char *prefix, char *text, char *suffix) {
    if (prefix != 0) {
        x3_xglFontPrintDirect(prefix);
    }
    if (text != 0) {
        x3_xglFontPrintDirect(text);
    }
    if (suffix != 0) {
        x3_xglFontPrintDirect(suffix);
    }
}

/* Prints the fixed tags $init, $az1, $prop1 and $han1, then labelText and labelValue (a null argument is skipped). */
void x3_fontPrintLabelValue(char *labelText, char *labelValue) {
    x3_fontPrintOptionalTriple("$init;$az1;$prop1;$han1;", labelText, labelValue);
}

/* Prints statusRowValue with prefix: four copies offset one pixel left, right, up and down ($rx and $ry tags)
 * and a grey copy on top, which draws the outline. */
void x3_fontPrintOutlined(char *prefix, char *statusRowValue) {
    x3_fontPrintLabelValue("$alpha0,1,0,1,0,128;$bg0;", 0);
    x3_fontPrintOptionalTriple(prefix, "$rx-1;", statusRowValue);
    x3_fontPrintOptionalTriple(prefix, "$ry-1;", statusRowValue);
    x3_fontPrintOptionalTriple(prefix, "$ry+1;", statusRowValue);
    x3_fontPrintOptionalTriple(prefix, "$rx+1;", statusRowValue);
    x3_fontPrintOptionalTriple(prefix, "$colc0c0c0;", statusRowValue);
}

/* progress < threshold selects the synopsis image number of the step. */
typedef struct SynopsisStep {
    s16 threshold;
    s16 image;
} SynopsisStep;

typedef struct Rgba8 {
    u8 r;
    u8 g;
    u8 b;
    u8 a;
} Rgba8;

typedef struct SynopsisText {
    char text[0x100];
} SynopsisText;

/* The synopsis step table, copied into the frame by synopsisLoad. */
typedef struct SynopsisStepTable {
    SynopsisStep rows[79];
} SynopsisStepTable;

SynopsisStepTable x3_gSynopsisStepTable = {
    {{1, 5},     {8, 10},    {13, 20},   {22, 30},   {27, 40},   {28, 50},   {33, 50},   {34, 60},   {35, 70},
     {38, 70},   {39, 80},   {41, 90},   {53, 100},  {57, 100},  {60, 110},  {71, 120},  {74, 120},  {82, 130},
     {84, 140},  {88, 150},  {90, 160},  {97, 160},  {102, 170}, {105, 180}, {108, 190}, {109, 200}, {115, 210},
     {119, 220}, {120, 230}, {121, 240}, {122, 250}, {125, 260}, {126, 270}, {130, 280}, {131, 290}, {132, 300},
     {135, 310}, {137, 310}, {141, 320}, {144, 330}, {145, 340}, {147, 350}, {148, 360}, {149, 370}, {151, 380},
     {152, 390}, {153, 391}, {156, 400}, {162, 410}, {165, 420}, {177, 430}, {178, 440}, {187, 450}, {193, 460},
     {199, 470}, {205, 480}, {209, 490}, {211, 500}, {220, 510}, {222, 520}, {223, 530}, {240, 540}, {257, 550},
     {262, 560}, {269, 570}, {271, 580}, {284, 590}, {286, 600}, {289, 610}, {309, 620}, {314, 630}, {325, 640},
     {332, 641}, {336, 642}, {344, 643}, {353, 643}, {366, 650}, {390, 660}, {393, 670}}};
/* The letters of the language are written over the xx, so the path is not const. */
char x3_gSynopsisOverlayPath[16] = "mnu\\xx\\syno.png";

/*
 * Loads the synopsis screen for the current story progress to loadAddress:
 * picks the image number from a threshold table, reads and decodes the
 * "mnu\\syno\\NNN.jpg" background, blends the overlay png into it, loads
 * the text table and copies the two text blocks next to it. Returns the
 * table step index, or -1 when the image file is missing.
 */
int x3_synopsisLoad(u8 *synopsisLoadAddress) {
    extern u8 x3_gSynopsisPicturePath[];
    extern u8 x3_gSynopsisTextPath[];
    extern char *x3_gSynopsisOverlayPathPtr;
    s32 progress = x3_gSaveImage.savedState.storyProgress;
    SynopsisStepTable table = x3_gSynopsisStepTable;
    JpegDecodeControl jpegRequest;
    X3PngContext pngDecode;
    u8 *synopsisBytes;
    u8 *pngWorkBuffer;
    s32 rowIndex;
    s32 number;
    Rgba8 *blendSrc;
    Rgba8 *blendDst;
    u8 weight;
    u8 inverse;
    s32 blendCount;
    Rgba8 *pixel;
    s32 i;

    synopsisBytes = synopsisLoadAddress;
    /* A negative progress selects table row -progress - 1 directly; otherwise the row is searched by threshold. */
    rowIndex = -progress;
    if (progress >= 0) {
        if (progress >= SYNOPSIS_PROGRESS_LIMIT &&
            x3_gSaveImage.savedState.inventoryTable[SYNOPSIS_SKIP_ITEM_CATEGORY * INVENTORY_CATEGORY_CAPACITY +
                                                 SYNOPSIS_SKIP_ITEM_ID] != 0) {
            progress = SYNOPSIS_PROGRESS_FALLBACK;
        }
        for (rowIndex = 0; progress >= table.rows[rowIndex].threshold; rowIndex++) {
        }
        rowIndex++;
    }
    number = table.rows[rowIndex - 1].image;
    x3_gSynopsisPicturePath[9] = number / 100 + '0';
    x3_gSynopsisPicturePath[10] = number / 10 % 10 + '0';
    x3_gSynopsisPicturePath[11] = number % 10 + '0';
    if (x3_xglCdReadFile((const char *)x3_gSynopsisPicturePath, synopsisBytes, 0, CD_NOTIFY_DUMMY) < 0) {
        return -1;
    }
    memset(&jpegRequest, 0, sizeof(jpegRequest));
    jpegRequest.jpegBytes = synopsisBytes;
    synopsisCrossfadeState.imageAddress = synopsisBytes + SYNOPSIS_IMAGE_OFFSET;
    jpegRequest.decodedBuffer = synopsisBytes + SYNOPSIS_IMAGE_OFFSET;
    x3_xglJpegDecode(&jpegRequest);
    synopsisCrossfadeState.panel.width = SYNOPSIS_PANEL_WIDTH;
    synopsisCrossfadeState.panel.height = SYNOPSIS_PANEL_HEIGHT;
    synopsisCrossfadeState.panel.image = synopsisCrossfadeState.imageAddress + SYNOPSIS_PANEL_OFFSET;
    synopsisCrossfadeState.panel.qwc = SYNOPSIS_PANEL_PIXELS * 4 / 16;
    /* Opaque alpha for the overlay panel. */
    pixel = (Rgba8 *)synopsisCrossfadeState.panel.image;
    for (i = 0; i < SYNOPSIS_PANEL_PIXELS; i++) {
        pixel->a = MOVIE_ICON_RGB;
        pixel++;
    }
    pngWorkBuffer = synopsisBytes + SYNOPSIS_BLEND_PIXELS;
    x3_xglGetLanguageCode(x3_gSynopsisOverlayPathPtr + 4);
    pngDecode.pixels = x3_memWindowAt(X3_WIN_SYNOPSIS_PIXELS);
    pngDecode.source = synopsisBytes;
    x3_xglCdReadFile(x3_gSynopsisOverlayPathPtr, synopsisBytes, 0, CD_NOTIFY_DUMMY);
    x3_pngContextInit(&pngDecode, pngWorkBuffer);
    x3_pngContextReadInfo(&pngDecode, SYNOPSIS_BLEND_PIXELS * sizeof(Rgba8));
    /* Blend the decoded overlay into the background (weights out of 0x80). */
    blendSrc = pngDecode.pixels;
    blendDst = (Rgba8 *)(synopsisCrossfadeState.imageAddress + SYNOPSIS_BLEND_OFFSET);
    for (blendCount = 0; blendCount < SYNOPSIS_BLEND_PIXELS; blendCount++) {
        if (blendSrc->a != 0) {
            weight = (blendSrc->a + 1) >> 1;
            inverse = 0x80 - weight;
            blendDst->r = (blendDst->r * inverse + blendSrc->r * weight) >> 7;
            blendDst->g = (blendDst->g * inverse + blendSrc->g * weight) >> 7;
            blendDst->b = (blendDst->b * inverse + blendSrc->b * weight) >> 7;
        }
        blendSrc++;
        blendDst++;
    }
    /* The language code goes 4 bytes into the path string (past its directory prefix). */
    x3_xglGetLanguageCode((char *)x3_gSynopsisTextPath + 4);
    x3_xglCdReadFile((const char *)x3_gSynopsisTextPath, synopsisBytes, 0, CD_NOTIFY_DUMMY);
    x3_captionTableRelocate(synopsisBytes, 0, synopsisStrings, SCREEN_TEXT_MAX);
    synopsisCrossfadeState.outTextAddress = (char *)synopsisBytes + SYNOPSIS_TEXT_OFFSET;
    /* 0x100 bytes of each of the first two texts, whatever their length, as the original copied them. */
    memcpy(synopsisCrossfadeState.outTextAddress, synopsisStrings[0], 0x100);
    synopsisCrossfadeState.inTextAddress = synopsisCrossfadeState.outTextAddress - 0x100;
    memcpy(synopsisCrossfadeState.inTextAddress, synopsisStrings[1], 0x100);
    return rowIndex;
}

/* The texts of the synopsis table: header strings (indexed by SYNOPSIS_STRING_*), then from text 6 one text/label pair
 * per row. Rows start at 1, so the pairs read as rows follow the header strings. */
#define SYNOPSIS_STRING_TITLE 2
#define SYNOPSIS_STRING_TEXT_PREFIX 3
#define SYNOPSIS_STRING_LABEL_PREFIX 4
#define SYNOPSIS_STRING_TEXT_HEADING 5
#define SYNOPSIS_STRING_LABEL_HEADING 6
#define SYNOPSIS_STRING_LINE_PREFIX 7
#define SYNOPSIS_ROW_TEXT(row) (6 + (row) * 2)
#define SYNOPSIS_ROW_LABEL(row) (7 + (row) * 2)

/*
 * Shows the synopsis text/label pair of the selected table row for two frames. It first runs the disc change
 * screen when a save state exists, then, when the synopsis menu flag gGameBootMode is set, loads the table at
 * the synopsis place of upper memory with synopsisLoad.
 */
void x3_synopsisShow(void) {
    unsigned short menuFlag;
    char **strings;
    char *text;
    char *label;
    int bootMode;
    int loadResult;
    int row;
    int frame;

    strings = synopsisStrings;
    /* Read twice, as in the original: mode is range-checked, menuFlag is refreshed after discChangeScreenRun below. */
    bootMode = x3_gGameBootMode;
    menuFlag = x3_gGameBootMode;
    synopsisCrossfadeState.imageAddress = 0;
    if (bootMode >= 2) {
        return;
    }
    if (bootMode < 0) {
        return;
    }
    if (x3_gSaveImage.savedState.storyProgress >= 0) {
        if (x3_gSaveImage.savedState.storyProgress < 0xF0) {
            loadResult = x3_discChangeScreenRun(0x11);
        } else {
            loadResult = x3_discChangeScreenRun(0x12);
        }
        menuFlag = x3_gGameBootMode;
        if (loadResult == 1) {
            return;
        }
    }
    if (menuFlag == 0) {
        return;
    }
    x3_xglRenderClearDepth();
    row = x3_synopsisLoad(x3_memUpperAt(X3_UPPER_MASTER_BANK));
    if (row < 0) {
        return;
    }
    x3_xglSleep();
    text = strings[SYNOPSIS_ROW_TEXT(row)];
    label = strings[SYNOPSIS_ROW_LABEL(row)];
    for (frame = 0; frame < 2; frame++) {
        x3_DrawImage(synopsisCrossfadeState.imageAddress);
        x3_fontPrintLabelValue(synopsisCrossfadeState.outTextAddress, 0);
        if (*text != '-') {
            x3_fontPrintOutlined(strings[SYNOPSIS_STRING_TEXT_PREFIX], strings[SYNOPSIS_STRING_TEXT_HEADING]);
            x3_fontPrintLabelValue(strings[SYNOPSIS_STRING_LINE_PREFIX], text);
            if (*label != '-') {
                x3_fontPrintOutlined(strings[SYNOPSIS_STRING_LABEL_PREFIX], strings[SYNOPSIS_STRING_LABEL_HEADING]);
                x3_fontPrintLabelValue(strings[SYNOPSIS_STRING_LINE_PREFIX], label);
            }
        } else {
            x3_fontPrintOutlined(strings[SYNOPSIS_STRING_TEXT_PREFIX], label);
            x3_fontPrintLabelValue(strings[SYNOPSIS_STRING_LINE_PREFIX], text + 1);
        }
        x3_xglSleep();
    }
}

/* PORT: draws the synopsis crossfade at the interpolated alpha for a picture between two logic frames. */
static void synopsisCrossfadeDraw(int from, int to) {
    char labelBuffer[256];
    const int shown = x3_StepShownBetween(from, to, x3_StepShown);

    x3_frame_layer_begin(ZR_LAYER_INTERFACE);
    x3_picture_black_sides();
    x3_frame_layer_end();
    x3_GameSynopsisDrawPanel(&synopsisCrossfadeState.panel, 512 - synopsisCrossfadeState.panel.width,
                             448 - synopsisCrossfadeState.panel.height, 128);
    sprintf(labelBuffer, "$alpha0,1,0,1,0,%d;", 128 - shown);
    x3_fontPrintLabelValue(labelBuffer, synopsisCrossfadeState.outTextAddress);
    sprintf(labelBuffer, "$alpha0,1,0,1,0,%d;", shown);
    x3_fontPrintLabelValue(labelBuffer, synopsisCrossfadeState.inTextAddress);
}

/* Crossfades the out and in synopsis text blocks over the panel, four alpha steps per frame, until CIRCLE or
 * CROSS is pressed (returns 0). SOFT_RESET sets the bit-26 flag and returns 1. Returns 0 at once while no
 * synopsis image is loaded. */
int x3_GameSynopsisCrossfadeWait(void) {
    int alpha;
    int shownFrom;

    alpha = 0;
    if (synopsisCrossfadeState.imageAddress == 0) {
        return 0;
    }
    synopsisCrossfadeState.imageAddress = 0;
    x3_seVoiceStartDefault(4);
    shownFrom = alpha;
    sGameMovieScreenRunning = 1;
    for (;;) {
        if (!x3_StepLoopFrameBegin()) {
            x3_StepLoopDrawRunBegin();
            synopsisCrossfadeDraw(shownFrom, alpha);
            x3_xglRenderFontAgain = 1;
            x3_StepLoopDrawRunEnd();
            x3_xglRenderFontAgain = 0;
            continue;
        }
        shownFrom = alpha;
        alpha += 4;
        if (alpha > 128) {
            alpha = 128;
        }
        synopsisCrossfadeDraw(shownFrom, alpha);
        if ((x3_PadData[0].heldAndPressed & PAD_SOFT_RESET) == PAD_SOFT_RESET) {
            sGameMovieScreenRunning = 0;
            x3_StepLoopLeave();
            x3_gameAbortRequest();
            return 1;
        }
        if ((x3_PadData[0].pressed & (PAD_CIRCLE | PAD_CROSS)) == 0) {
            x3_StepLoopFrameEnd();
        } else {
            break;
        }
    }
    sGameMovieScreenRunning = 0;
    x3_StepLoopLeave();
    x3_seVoiceStartDefault(2);
    x3_frame_layer_begin(ZR_LAYER_INTERFACE);
    x3_picture_black_sides();
    x3_frame_layer_end();
    x3_GameSynopsisDrawPanel(&synopsisCrossfadeState.panel, 512 - synopsisCrossfadeState.panel.width,
                             448 - synopsisCrossfadeState.panel.height, 128);
    x3_xglSleep();
    x3_frame_layer_begin(ZR_LAYER_INTERFACE);
    x3_picture_black_sides();
    x3_frame_layer_end();
    x3_GameSynopsisDrawPanel(&synopsisCrossfadeState.panel, 512 - synopsisCrossfadeState.panel.width,
                             448 - synopsisCrossfadeState.panel.height, 128);
    x3_xglSleep();
    return 0;
}

/*
 * Synopsis text viewer: draws the synopsis panel and the selected text/label pair of the table loaded to
 * suppliedTable (or to a freshly allocated buffer when it is NULL) until PAD_SOFT_RESET, CIRCLE or CROSS
 * is pressed.
 */
void x3_synopsisViewer(void *suppliedTable) {
    u8 *synopsisBuffer;
    char **strings;
    char *text;
    char *label;
    int row;

    x3_xglRenderClearDepth();
    if (suppliedTable != 0) {
        synopsisBuffer = suppliedTable;
    } else {
        synopsisBuffer = x3_poolBlockAlloc(INTERMISSION_FILE_OFFSET);
        x3_seVoiceStartDefault(4);
    }
    row = x3_synopsisLoad(synopsisBuffer);
    strings = synopsisStrings;
    while (1) {
        text = strings[SYNOPSIS_ROW_TEXT(row)];
        label = strings[SYNOPSIS_ROW_LABEL(row)];
        x3_DrawImage(synopsisCrossfadeState.imageAddress);
        if (suppliedTable != 0) {
            x3_fontPrintLabelValue(strings[1], 0);
        } else {
            x3_fontPrintLabelValue(strings[SYNOPSIS_STRING_TITLE], 0);
        }
        if (*text != '-') {
            x3_fontPrintOutlined(strings[SYNOPSIS_STRING_TEXT_PREFIX], strings[SYNOPSIS_STRING_TEXT_HEADING]);
            x3_fontPrintLabelValue(strings[SYNOPSIS_STRING_LINE_PREFIX], text);
            if (*label != '-') {
                x3_fontPrintOutlined(strings[SYNOPSIS_STRING_LABEL_PREFIX], strings[SYNOPSIS_STRING_LABEL_HEADING]);
                x3_fontPrintLabelValue(strings[SYNOPSIS_STRING_LINE_PREFIX], label);
            }
        } else {
            x3_fontPrintOutlined(strings[SYNOPSIS_STRING_TEXT_PREFIX], label);
            x3_fontPrintLabelValue(strings[SYNOPSIS_STRING_LINE_PREFIX], text + 1);
        }
        if ((x3_PadData[0].heldAndPressed & PAD_SOFT_RESET) == PAD_SOFT_RESET) {
            x3_gameAbortRequest();
            break;
        }
        if ((x3_PadData[0].pressed & (PAD_CIRCLE | PAD_CROSS)) != 0) {
            x3_seVoiceStartDefault(2);
            break;
        }
        x3_xglSleep();
    }
    x3_xglSleep();
    synopsisCrossfadeState.imageAddress = 0;
    x3_picture_release(&screenPictureKey);
    screenPictureSource = 0;
    screenPictureHashValid = 0;
    screenPictureImage = 0;
    screenPictureGen = 0;
    if (suppliedTable == 0) {
        x3_poolBlockFree(synopsisBuffer);
    }
}

/* The disc change texture path: its "xx" (+4) is where the language code goes. */
u8 x3_gDiscChangeTxdPath[] = "mnu\\xx\\discchg.txd";

/* The game over picture path: its "xx" (+4) is where the language code goes. */
u8 x3_gGameOverPicturePath[] = "mnu\\xx\\gameov1.jpg";

u8 x3_gIntermissionPicturePath[16] = "mnu\\intm\\00.jpg\000";

u8 x3_gDiscChangeSoundIndexTable[8] = {0x01, 0x02, 0x43, 0x53, 0x46, 0x56, 0x07, 0x07};

u8 x3_gSynopsisPicturePath[] = "mnu\\syno\\000.jpg";

/* The synopsis text path: its "xx" (+4) is where the language code goes. */
u8 x3_gSynopsisTextPath[32] = "mnu\\xx\\synopsis.txd";

u8 *x3_gameMovieSuffix = (u8 *)(x3_gMovieErrorMessage + 0x58);
/* An empty pointer slot after the suffix; nothing reads it. */
char *x3_gameMovieSpareSuffixPtr = 0;
char *x3_gSynopsisOverlayPathPtr = x3_gSynopsisOverlayPath;
