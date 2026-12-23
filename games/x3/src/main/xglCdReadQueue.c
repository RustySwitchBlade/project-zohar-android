/* The read queue of three channels on top of the file layer (main/xgl_cd.c). The port changed the buffer of a request
 * that the key loaders keep (ownerBuffer) into a pointer and gave the functions their prototypes. */
#include "common.h"
#include "main/xglCdReadQueue.h"
#include "main/control_entry.h"
#include "main/xgl_font.h"
#include "main/poolBlock.h"
#include "main/runtime.h"
#include "main/xgl_cd.h"
#include "zohar/zp.h"
#include "zohar/zrt.h"

#define CD_READ_QUEUE_SIZE 64  /* entries per channel in gXglCdReadQueue */
#define CD_READ_ALL_CHANNELS 3 /* unit value meaning "search channels 0..2" */
#define CD_SECTOR_SIZE 0x800   /* file sizes are rounded up to whole sectors */

static struct CdFileRequest gXglCdReadQueue[3][64];
static int gXglCdReadQueueTail[4];
static int gXglCdReadQueueHead[4];
static int gXglCdReadQueuedCount[4];

/* Empties the read queues of all three channels: entries, head, tail and count. */
void x3_xglCdReadQueueClear(void) {
    memset(gXglCdReadQueue, 0, sizeof(gXglCdReadQueue));
    memset(gXglCdReadQueueTail, 0, CD_READ_ALL_CHANNELS * sizeof(int));
    memset(gXglCdReadQueueHead, 0, CD_READ_ALL_CHANNELS * sizeof(int));
    memset(gXglCdReadQueuedCount, 0, CD_READ_ALL_CHANNELS * sizeof(int));
}

/* Zeroes one CD read request. */
void x3_xglCdFileRequestClear(struct CdFileRequest *fileRequest) {
    memset(fileRequest, 0, sizeof(CdFileRequest));
}

/* Copies the request path into its name buffer (NUL-terminated), checks that the file has a size, and queues the read.
 */
s32 x3_xglCdReadRecordPrepare(struct CdFileRequest *fileRequest) {
    strncpy(fileRequest->name, fileRequest->path, sizeof(fileRequest->name));
    fileRequest->name[sizeof(fileRequest->name) - 1] = 0;
    if (x3_xglCdGetAlignedFileSize(fileRequest->name) < 0) {
        return 0;
    }
    return x3_xglCdReadQueueAdd(fileRequest);
}

/* Allocates a pool block for the aligned file size, stores it as the request buffer and queues the read; the block is
 * freed when queueing fails. Returns the buffer, or 0. */
void *x3_xglCdReadRecordAllocate(struct CdFileRequest *fileRequest) {
    s32 fileSize;
    void *fileBuffer;

    fileSize = x3_xglCdGetAlignedFileSize(fileRequest->path);
    if (fileSize < 0) {
        return 0;
    }
    fileBuffer = x3_poolBlockAlloc(fileSize);
    if (fileBuffer == 0) {
        return 0;
    }
    fileRequest->fileBuffer = fileBuffer;
    if (x3_xglCdReadRecordPrepare(fileRequest) != 0) {
        return fileBuffer;
    }
    x3_poolBlockFree(fileBuffer);
    return 0;
}

/* Pumps the CD control loop while xglCdReadQueuedCount(channel) reports queued requests; debugPrint selects the
   on-screen debug line and sleep, otherwise the CD control thread runs. callback, if set, is called first. */
void x3_xglCdWaitQueueDrain(s32 channel, s32 debugPrint, void (*callback)(s32)) {
    s32 remaining;

    for (;;) {
        remaining = x3_xglCdReadQueuedCount(channel);
        if (remaining == 0) {
            break;
        }
        if (callback != 0) {
            callback(remaining);
        }
        if (debugPrint != 0) {
            if (zrt_clock_mode() != ZRT_CLOCK_STEP) {
                uint64_t deadline = zp_time_ns() + 10000000ULL;

                while (x3_xglCdReadQueuedCount(channel) != 0) {
                    uint64_t now = zp_time_ns();
                    if (now >= deadline) {
                        break;
                    }
                    x3_xglCdDrainControlThread((unsigned int)((deadline - now) / 1000ULL));
                }
                remaining = x3_xglCdReadQueuedCount(channel);
                if (remaining == 0) {
                    break;
                }
            }
            x3_xglFontDebugPrintf(0xF0, 0x20, "%2d", remaining);
            x3_xglSleep();
        } else {
            x3_xglCdDrainControlThread(10000);
        }
    }
}

/* Size of the file at path rounded up to CD_SECTOR_SIZE, or the negative value from xglCdGetFileSizeForward. */
s32 x3_xglCdGetAlignedFileSize(const char *path) {
    s32 fileSize;

    fileSize = x3_xglCdGetFileSizeForward(path);
    if (fileSize >= 0) {
        fileSize = (fileSize + (CD_SECTOR_SIZE - 1)) & ~(CD_SECTOR_SIZE - 1);
    }
    return fileSize;
}

/* Size of the file at path as xglCdGetFileSize reports it. */
s32 x3_xglCdGetFileSizeForward(const char *path) {
    return x3_xglCdGetFileSize(path);
}

/* Drops the queued requests of one channel (slot 0..2) or of all three (slot 3), then cancels the read in
   progress; returns the number of requests dropped. */
s32 x3_xglCdReadQueueDrop(s32 queueSelector) {
    s32 droppedCount;
    switch ((unsigned int)queueSelector) {
    case 0:
    case 1:
    case 2:
        droppedCount = gXglCdReadQueuedCount[queueSelector];
        gXglCdReadQueueHead[queueSelector] = gXglCdReadQueueTail[queueSelector];
        gXglCdReadQueuedCount[queueSelector] = 0;
        break;
    case 3:
        droppedCount = x3_xglCdReadQueueDrop(0);
        droppedCount += x3_xglCdReadQueueDrop(1);
        droppedCount += x3_xglCdReadQueueDrop(2);
        break;
    default: return 0;
    }
    x3_xglCdReadCancel(1);
    return droppedCount;
}

/* Sum of the queued-request counts: one channel for slot 0..2, all three channels for any other slot. */
s32 x3_xglCdReadQueuedCount(s32 channel) {
    s32 queuedTotal;
    s32 i;

    if ((unsigned int)channel < 3) {
        return gXglCdReadQueuedCount[channel];
    }
    queuedTotal = 0;
    for (i = 0; i < 3; i++) {
        queuedTotal += gXglCdReadQueuedCount[i];
    }
    return queuedTotal;
}

/* Returns 1 when a queued request (after the one currently being read) carries
 * the nonzero key, searching one channel or, for CD_READ_ALL_CHANNELS, all three. */
int x3_xglCdReadQueueContains(int channel, int key) {
    int remaining;
    int head;
    struct CdFileRequest *fileRequest;

    switch ((unsigned int)channel) {
    case 0:
    case 1:
    case 2:
        remaining = gXglCdReadQueuedCount[channel];
        head = gXglCdReadQueueHead[channel];
        for (remaining--; remaining > 0; remaining--) {
            fileRequest = &gXglCdReadQueue[channel][head];
            head++;
            head &= CD_READ_QUEUE_SIZE - 1;
            if (fileRequest->requestKey != 0 && fileRequest->requestKey == key) {
                return 1;
            }
        }
        break;
    case CD_READ_ALL_CHANNELS:
        if (x3_xglCdReadQueueContains(0, key) || x3_xglCdReadQueueContains(1, key) || x3_xglCdReadQueueContains(2, key)) {
            return 1;
        }
        break;
    }
    return 0;
}

/* Appends a request to its channel queue, refused (0) when the channel already holds CD_READ_QUEUE_SIZE requests;
   services the queue once fewer than two requests are queued in total. */
s32 x3_xglCdReadQueueAdd(struct CdFileRequest *fileRequest) {
    s32 *queuedCountPtr;
    s32 *tailPtr;
    s32 nextTail;
    s32 channel;
    s32 nextQueuedCount;
    s32 tailSlot;

    if (x3_xglCdReadQueuedCount(fileRequest->channel) == CD_READ_QUEUE_SIZE) {
        return 0;
    }
    channel = fileRequest->channel;
    tailSlot = gXglCdReadQueueTail[channel];
    memcpy(&gXglCdReadQueue[channel][tailSlot], fileRequest, sizeof(CdFileRequest));
    tailPtr = &gXglCdReadQueueTail[fileRequest->channel];
    queuedCountPtr = &gXglCdReadQueuedCount[fileRequest->channel];
    nextTail = (*tailPtr + 1) & (CD_READ_QUEUE_SIZE - 1);
    nextQueuedCount = *queuedCountPtr + 1;
    *tailPtr = nextTail;
    *queuedCountPtr = nextQueuedCount;
    if (x3_xglCdReadQueuedCount(3) < 2) {
        x3_xglCdReadQueueService();
    }
    return 1;
}

/* Starts the first queued read found in the channel order 2, 0, 1; returns 1 when one started. */
s32 x3_xglCdReadQueueService(void) {
    s32 started;

    started = x3_xglCdReadChannelNext(2);
    if (started == 0) {
        started = x3_xglCdReadChannelNext(0);
        if (started == 0) {
            started = x3_xglCdReadChannelNext(1);
        }
    }
    return started;
}

/* Starts the next queued read of one channel: sets the read tag (channel, queue slot), issues xglCdReadFile and
   advances the head. Returns 0 when the channel is empty. */
int x3_xglCdReadChannelNext(int channel) {
    int *head;
    struct CdFileRequest *fileRequest;

    if (x3_xglCdReadQueuedCount(channel) == 0) {
        return 0;
    }
    head = &gXglCdReadQueueHead[channel];
    fileRequest = &gXglCdReadQueue[channel][*head];
    x3_xglCdSetReadTag((channel << 16) | *head);
    x3_xglCdReadFile(fileRequest->name, fileRequest->fileBuffer, CD_READ_ASYNC, x3_xglCdReadQueueComplete);
    *head = (*head + 1) & (CD_READ_QUEUE_SIZE - 1);
    return 1;
}

/* CD read completion handler: for event 4 (read done) runs the request's callback, drops one queued request
   of its channel and starts the next one. tag packs the channel (high half) and the queue slot (low half). */
void x3_xglCdReadQueueComplete(int event, int eventValue, int tag) {
    if (event == 3) {
        return;
    }
    if (event < 4) {
        return;
    }
    if (event == 4) {
        int channel = tag >> 16;
        int queueSlot = tag & 0xFFFF;

        if (gXglCdReadQueuedCount[channel] > 0) {
            struct CdFileRequest *fileRequest = &gXglCdReadQueue[channel][queueSlot];

            if (fileRequest->callback != 0) {
                fileRequest->callback(fileRequest);
            }
            gXglCdReadQueuedCount[channel]--;
        }
        x3_xglCdReadQueueService();
    }
}

