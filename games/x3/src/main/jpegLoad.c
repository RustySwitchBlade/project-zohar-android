#include "common.h"

#include <stdlib.h>
#include <string.h>

#include "main/xglCdReadQueue.h"
#include "main/xgl_jpeg.h"
#include "main/xglDirectQueueRecords.h"
#include "main/jpegLoad.h"
typedef int s32;

void *x3_memPoolAlloc(s32);
void x3_memPoolFree(void *);

/* Picture size at gJpegImageSizeStorage: width, then height. */
typedef struct JpegImageSize {
    s32 width;
    s32 height;
} JpegImageSize;


/* Decode state at gJpegDecodeStateStorage: the two picture buffers, the decode stage and the last poll result. */
typedef struct JpegDecodeState {
    void *wideBuffer;  /* 4 bytes per pixel */
    void *pixelBuffer; /* 1 byte per pixel */
    s32 decodeStage;   /* 2 once decoded */
    s32 pollResult;
} JpegDecodeState;

/* The picture size (212 x 144) that the functions below read, and the decode state. The original kept the stage in a
 * separate array that overlapped the state's third word. It is one record here. */
static JpegImageSize gJpegImageSize = {212, 144};
static JpegDecodeState gJpegDecodeState;

/* 48-slot LRU decoded RGBA cache keyed by path and image dimensions so Database / Event Theater
 * revisits avoid redundant CD reads and JPEG decodes. Freed cleanly in x3_jpegBuffersFree(). */
#define JPEG_LRU_SLOTS 48
#define JPEG_LRU_PATH_MAX 128

typedef struct JpegLruSlot {
    char path[JPEG_LRU_PATH_MAX];
    s32 width;
    s32 height;
    u32 byteSize;
    u64 usedTick;
    u8 *rgba;
} JpegLruSlot;

static JpegLruSlot gJpegLruCache[JPEG_LRU_SLOTS];
static u64 gJpegLruTick;

static s32 jpegWideBufferBytes(void) {
    s32 wideBytes = (gJpegImageSize.width * gJpegImageSize.height) << 2;
    s32 biased = wideBytes + 0x7FF;
    s32 rounded = biased < 0 ? wideBytes + 0xFFE : biased;

    return (rounded >> 0xB) << 0xB;
}

static int jpegLruLookup(const char *path, void *outBuffer, s32 byteSize) {
    int i;

    if (path == 0 || path[0] == '\0' || outBuffer == 0 || byteSize <= 0) {
        return 0;
    }
    for (i = 0; i < JPEG_LRU_SLOTS; i++) {
        JpegLruSlot *slot = &gJpegLruCache[i];

        if (slot->rgba != 0 && slot->width == gJpegImageSize.width && slot->height == gJpegImageSize.height &&
            slot->byteSize == (u32)byteSize && strcmp(slot->path, path) == 0) {
            memcpy(outBuffer, slot->rgba, (size_t)byteSize);
            slot->usedTick = ++gJpegLruTick;
            return 1;
        }
    }
    return 0;
}

static void jpegLruStore(const char *path, const void *rgbaBuffer, s32 byteSize) {
    int i;
    int target = -1;
    u64 oldestTick = (u64)-1;
    JpegLruSlot *slot;
    size_t pathLen;

    if (path == 0 || path[0] == '\0' || rgbaBuffer == 0 || byteSize <= 0) {
        return;
    }
    pathLen = strlen(path);
    if (pathLen >= JPEG_LRU_PATH_MAX) {
        return;
    }
    for (i = 0; i < JPEG_LRU_SLOTS; i++) {
        if (gJpegLruCache[i].rgba != 0 && gJpegLruCache[i].width == gJpegImageSize.width &&
            gJpegLruCache[i].height == gJpegImageSize.height && strcmp(gJpegLruCache[i].path, path) == 0) {
            target = i;
            break;
        }
        if (gJpegLruCache[i].rgba == 0) {
            if (target < 0) {
                target = i;
            }
        } else if (gJpegLruCache[i].usedTick < oldestTick) {
            oldestTick = gJpegLruCache[i].usedTick;
            if (target < 0 || gJpegLruCache[target].rgba != 0) {
                target = i;
            }
        }
    }
    if (target < 0) {
        target = 0;
    }
    slot = &gJpegLruCache[target];
    if (slot->rgba == 0 || slot->byteSize != (u32)byteSize) {
        free(slot->rgba);
        slot->rgba = malloc((size_t)byteSize);
        if (slot->rgba == 0) {
            slot->path[0] = '\0';
            slot->byteSize = 0;
            return;
        }
        slot->byteSize = (u32)byteSize;
    }
    memcpy(slot->path, path, pathLen + 1);
    slot->width = gJpegImageSize.width;
    slot->height = gJpegImageSize.height;
    slot->usedTick = ++gJpegLruTick;
    memcpy(slot->rgba, rgbaBuffer, (size_t)byteSize);
}

static void jpegLruClear(void) {
    int i;

    for (i = 0; i < JPEG_LRU_SLOTS; i++) {
        free(gJpegLruCache[i].rgba);
        gJpegLruCache[i].rgba = 0;
        gJpegLruCache[i].path[0] = '\0';
        gJpegLruCache[i].byteSize = 0;
        gJpegLruCache[i].usedTick = 0;
    }
}

/* Allocates the two decode buffers for the image size, each rounded up to 0x800 bytes. */
void x3_jpegBuffersAlloc(void) {
    JpegImageSize *imageSize = &gJpegImageSize;
    JpegDecodeState *decodeState = &gJpegDecodeState;
    s32 pixelCount;
    s32 wideBufferBytes;
    s32 height;
    s32 biased;
    s32 rounded;

    jpegLruClear();
    pixelCount = imageSize->width * imageSize->height;
    biased = pixelCount + 0x7FF;
    rounded = biased;
    if (biased < 0) {
        rounded = pixelCount + 0xFFE;
    }
    decodeState->pixelBuffer = x3_memPoolAlloc((rounded >> 0xB) << 0xB);
    height = imageSize->height;
    wideBufferBytes = (imageSize->width * height) * 4;
    biased = wideBufferBytes + 0x7FF;
    rounded = biased;
    if (biased < 0) {
        rounded = wideBufferBytes + 0xFFE;
    }
    decodeState->wideBuffer = x3_memPoolAlloc((rounded >> 0xB) << 0xB);
}

/* Loads a jpeg synchronously: clears both decode buffers, reads the file into the pixel
 * buffer and, when the read returns nonzero, decodes it with xglJpegDecode. Returns the read result. */
s32 x3_jpegLoadSync(const char *path) {
    JpegDecodeControl decodeArgs;
    CdFileRequest request;
    s32 pixelCount;
    s32 biased;
    s32 rounded;
    s32 wideBytes = jpegWideBufferBytes();
    s32 readResult;

    if (jpegLruLookup(path, gJpegDecodeState.wideBuffer, wideBytes)) {
        return 1;
    }
    pixelCount = gJpegImageSize.width * gJpegImageSize.height;
    biased = pixelCount + 0x7FF;
    rounded = biased;
    if (biased < 0) {
        rounded = pixelCount + 0xFFE;
    }
    memset(gJpegDecodeState.pixelBuffer, 0, (rounded >> 0xB) << 0xB);
    memset(gJpegDecodeState.wideBuffer, 0, wideBytes);
    x3_xglCdFileRequestClear(&request);
    request.path = path;
    request.fileBuffer = gJpegDecodeState.pixelBuffer;
    request.callback = 0;
    request.channel = 0;
    readResult = x3_xglCdReadRecordPrepare(&request);
    x3_xglCdWaitQueueDrain(0, 0, 0);
    if (readResult == 0) {
        return 0;
    }
    memset(&decodeArgs, 0, sizeof(decodeArgs));
    decodeArgs.jpegBytes = (u8 *)gJpegDecodeState.pixelBuffer;
    decodeArgs.decodedBuffer = (u8 *)gJpegDecodeState.wideBuffer;
    x3_xglJpegDecode(&decodeArgs);
    if (readResult != 0) {
        jpegLruStore(path, gJpegDecodeState.wideBuffer, wideBytes);
    }
    return readResult;
}

/* Returns 1 when JpegDecodeState.decodeStage is 2, that is the picture is decoded, 0 otherwise. */
s32 x3_jpegDecodeIsDone(void) {
    return gJpegDecodeState.decodeStage == 2;
}

s32 x3_xglCdReadQueuedCount(s32 mode);

/* Decodes the image once xglCdReadQueuedCount reports 1: the decoder gets the pixel buffer and the wide buffer. The read
 * queue calls it with the request's callbackParam, which this function does not use. */
void x3_jpegDecodeOnce(void *callbackParam) {
    JpegDecodeState *decodeState;
    JpegDecodeControl decodeArgs;
    s32 pollResult;

    (void)callbackParam;
    pollResult = x3_xglCdReadQueuedCount(0);
    decodeState = &gJpegDecodeState;
    decodeState->pollResult = pollResult;
    if (pollResult == 1) {
        memset(&decodeArgs, 0, sizeof(decodeArgs));
        decodeArgs.jpegBytes = (u8 *)decodeState->pixelBuffer;
        decodeArgs.decodedBuffer = (u8 *)decodeState->wideBuffer;
        x3_xglJpegDecode(&decodeArgs);
        decodeState->decodeStage = 2;
    }
}

/* Starts an asynchronous jpeg load: clears both decode buffers, sets decodeStage to 0 and
 * reads the file with jpegDecodeOnce as the completion callback. Returns the read result. */
s32 x3_jpegLoadAsync(const char *path) {
    CdFileRequest request;
    s32 pixelCount;
    s32 biased;
    s32 rounded;
    s32 wideBytes = jpegWideBufferBytes();
    s32 readResult;

    if (jpegLruLookup(path, gJpegDecodeState.wideBuffer, wideBytes)) {
        gJpegDecodeState.pollResult = 1;
        gJpegDecodeState.decodeStage = 2;
        return 1;
    }
    pixelCount = gJpegImageSize.width * gJpegImageSize.height;
    biased = pixelCount + 0x7FF;
    rounded = biased;
    if (biased < 0) {
        rounded = pixelCount + 0xFFE;
    }
    memset(gJpegDecodeState.pixelBuffer, 0, (rounded >> 0xB) << 0xB);
    memset(gJpegDecodeState.wideBuffer, 0, wideBytes);
    gJpegDecodeState.decodeStage = 0;
    x3_xglCdFileRequestClear(&request);
    request.path = path;
    /* The original stored the address of the decode state here. The callback never reads it. */
    request.callbackParam = 0;
    request.fileBuffer = gJpegDecodeState.pixelBuffer;
    request.callback = x3_jpegDecodeOnce;
    request.channel = 0;
    readResult = x3_xglCdReadRecordPrepare(&request);
    x3_xglCdWaitQueueDrain(0, 0, 0);
    if (readResult != 0 && gJpegDecodeState.decodeStage == 2) {
        jpegLruStore(path, gJpegDecodeState.wideBuffer, wideBytes);
    }
    return readResult;
}

/* Frees the two decode buffers and releases cached decoded images. */
void x3_jpegBuffersFree(void) {
    JpegDecodeState *decodeState = &gJpegDecodeState;

    jpegLruClear();
    x3_memPoolFree(decodeState->pixelBuffer);
    x3_memPoolFree(decodeState->wideBuffer);
}


/* Queues the decoded picture (the wide buffer) for drawing with the fixed arguments 0xD3 and 0x86 (their meaning is
   not proven). Called by the Database picture panel. */
void x3_jpegDrawDecoded(void) {
    x3_xglDirectQueueLoadImage(gJpegDecodeState.wideBuffer, 0xD3, 0x86);
}

/* Queues the decoded picture (the wide buffer) for drawing with the stored image size as arguments. No caller. */
void x3_jpegDrawDecodedAtImageSize(void) {
    x3_xglDirectQueueLoadImage(gJpegDecodeState.wideBuffer, gJpegImageSize.width, gJpegImageSize.height);
}

/* The 512 Database entry flags (byte 0 holds the completion bits) that the save image keeps. */
unsigned char x3_gDatabaseEntryFlags[512] = {0};
