/* The game's file layer on the virtual file system: lookups, synchronous and queued reads with
 * their callbacks, the read delay, the clock, overlays and the disc check.
 *
 * The original read the two DVDs or a development host through the console's drive and the file
 * layer of the audio middleware. It kept the directories of its archive groups in memory, walked
 * them for every lookup and read whole 2048-byte sectors. Here a game path is a key of the mounted
 * packs. The functions keep their return values, their sector-rounded sizes and their callback
 * events, because the rest of the game relies on them.
 *
 * Left out for the port: the archive slots and the walk of their directories (xglCdArcInit and its
 * helpers, xglCdArcFileFind, xglCdArcDirectoryWalk, xglCdArcNameExpand, xglCdDirectoryCacheInit),
 * which live in the converter, the reads of host files, the copy step extract, which did nothing in
 * this game because its source and destination were always the same buffer, and the conversion of
 * the clock chip's binary-coded digits (BCD2INT). No archive record of the released discs is stored
 * packed, so the size of a file in the packs is the size the game asked for. */
#include "common.h"
#include "shared.h"
#include "main/xgl_cd.h"
#include "engine/zgs_loaded.h"
#include "x3_files.h"
#include "x3_models.h"
#include "x3_overlay.h"
#include "x3_picture.h"
#include "x3_sb_ref.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zrt.h"

#include <limits.h>

#define CD_SECTOR_BYTES 2048

/* Events passed to a completion callback (event, value, tag). */
#define CD_EVENT_LOOKUP 0 /* the name is x3_xglCdLookupName() */
#define CD_EVENT_SIZE 1
#define CD_EVENT_PROGRESS 2
#define CD_EVENT_PROGRESS_ASYNC 3 /* the progress of an asynchronous read: the bytes read */
#define CD_EVENT_DONE 4
#define CD_EVENT_READ_ERROR (-2)

/* xglCdSetCallback arguments that are not a callback. */
#define CD_CALLBACK_KEEP ((CdCompletionCallback *)-1)

/* xglCdReadFilePart result while another read is active. */
#define CD_READ_BUSY (-3)

/* CdReadControl.dispatch_state: what the file service is doing. The original also knew a stream
 * state, which nothing in this game set and which the service turned back to idle. */
#define CD_STATE_IDLE 0
#define CD_STATE_SYNC_READ 1
#define CD_STATE_ASYNC_READ 2

/* The original's work area had room for 128 requests of 0x80 bytes, of which it named 32, and
 * wrapped its indices with 0x7F. The port keeps all 128. */
#define CD_QUEUE_SIZE 128
#define CD_QUEUE_INDEX_MASK 0x7f
#define CD_REQUEST_NAME_BYTES 0x6c

/* The clock is read again after this many ticks of the file service. */
#define CD_CLOCK_READ_INTERVAL 10
#define CLOCK_READ_ATTEMPTS 20
#define CD_PATH_MAX 256

/* Calendar arithmetic of xglClockDayTime2UInt()/xglClockUInt2DayTime(). */
#define CLOCK_BASE_YEAR 2000
/* The year whose leap days ((year - CLOCK_LEAP_REFERENCE_YEAR) >> 2) counts from. */
#define CLOCK_LEAP_REFERENCE_YEAR 1997
#define CLOCK_SECONDS_PER_MINUTE 60
#define CLOCK_SECONDS_PER_HOUR 3600
#define CLOCK_SECONDS_PER_DAY 86400
#define CLOCK_SECONDS_PER_COMMON_YEAR 31536000

/* CdReadControl.disk_state. */
#define CD_DISK_STATE_UNKNOWN 0
#define CD_DISK_STATE_IDENTIFIED 1

/* A queued request. xglCdReadFilePart stores its arguments here and xglCdStartQueuedRead hands
 * them back to it when the request's turn comes. */
typedef struct CdRequestPartial {
    void *transferBuffer;
    int file_offset;
    int length;
    CdCompletionCallback *completion_callback;
    int tag; /* handed to xglCdSetReadTag before the read starts */
    char name[CD_REQUEST_NAME_BYTES];
} CdRequestPartial;

/* The state of the reader: the read in progress and the queue behind it. */
typedef struct CdReadControl {
    ZfsFile *active_file;                      /* file of the read in progress, or null */
    ZfsJob *active_job;                        /* its asynchronous read, or null */
    u8 *destination;                           /* the caller's buffer */
    int valid_bytes;                           /* bytes the file provides for this read */
    int sector_bytes;                          /* size of the read, rounded up to sectors */
    CdCompletionCallback *completion_callback; /* callback of the read in progress */
    int callback_argument;                     /* its read tag */
    u8 disk_state;
    u8 disk_flags;
    signed char dispatch_state;
    signed char queuedReadDelay; /* ticks until the queued reads may start again */
    u8 queue_cursor;
    u8 queue_tail;
    CdRequestPartial readQueue[CD_QUEUE_SIZE];
} CdReadControl;

/* Twelve month lengths followed by twelve cumulative month offsets. */
static const unsigned short monthday[24] = {
    31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31, 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334,
};

static CdCompletionCallback *xglCdNotifyCallback;
static int xglCdReadTag;
static signed char xglClockRefreshCountdown;
/* The last reading of the clock, kept between the readings that xglClockReadBcd takes. */
static XglClock PresentTime;
/* Set by one step of the read service and cleared at the end of the frame's file service: while
 * it is set, a further step in the same frame does not report progress. */
static unsigned char xglCdServiceActive;
static unsigned char xglCdLoadedOverlay;
static CdReadControl LW;
/* The name of the last lookup, with the separators the lookup used. */
static char LookupName[CD_PATH_MAX];

/* The first 80 bytes held the boot configuration of the disc, which nothing in the game reads:
 * the port has none and leaves them empty. Four save folder names of the earlier games follow,
 * which the memory card code reads at +0x50, +0x68, +0x80 and +0x90 (xgl_mc_request.c). */
unsigned char x3_xglCdSystemCnfAndMcFolders[168] = {
    0,   0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,   0,   0,   0,  0,  0,  0,  0,  0,   0,
    0,   0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,   0,   0,   0,  0,  0,  0,  0,  0,   0,
    0,   0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,   0,   0,   0,  0,  0,  0,  0,  0,   0,
    0,   0,  0,  0,  0,  0,  0,  0,  47, 66, 73, 83, 76, 80, 83,  45,  50,  57, 48, 48, 50, 88, 101, 110,
    111, 0,  0,  0,  0,  0,  0,  0,  47, 66, 73, 83, 76, 80, 83,  45,  50,  57, 48, 48, 53, 88, 101, 110,
    111, 0,  0,  0,  0,  0,  0,  0,  47, 66, 73, 83, 76, 80, 83,  45,  50,  53, 51, 53, 51, 0,  0,   0,
    47,  66, 65, 83, 76, 85, 83, 45, 50, 48, 56, 57, 50, 88, 101, 110, 111, 50, 0,  0,  0,  0,  0,   0};

/* The head the original put in front of a host path (empty) and a zero word after it. Nothing calls
 * the two functions that return them. */
static char xglCdHddPathHeadText[4] = {0};
static s32 xglCdHddPathTail[1] = {0};

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x3.cd");
    return channel;
}

static int round_to_sector(int bytes) {
    return (bytes + CD_SECTOR_BYTES - 1) & -CD_SECTOR_BYTES;
}

/*
 * Drops the read in progress without telling its callback. A read still running on the file
 * system's workers is read to its end first: the original stopped the drive wherever it was, and
 * the bytes it left in the buffer depended on the timing. Here a dropped read leaves the same
 * bytes on every run.
 */
static void abandon_active_read(void) {
    if (LW.active_job != 0) {
        zfs_job_wait(LW.active_job);
        zfs_job_release(LW.active_job);
        LW.active_job = 0;
    }
    if (LW.active_file != 0) {
        zfs_close(LW.active_file);
        LW.active_file = 0;
    }
}

/* Clears the part of the last sector that the file does not fill. The original read whole
 * sectors of the archive, so callers may look at the bytes up to the sector boundary. */
static void clear_sector_tail(void) {
    if (LW.sector_bytes > LW.valid_bytes)
        memset(LW.destination + LW.valid_bytes, 0, (size_t)(LW.sector_bytes - LW.valid_bytes));
}

/* Starts the oldest queued read: sets its tag, starts it and advances the queue cursor. Returns 0
 * when a read was started, 1 when the queue is empty. */
s32 x3_xglCdStartQueuedRead(void) {
    CdRequestPartial *queuedRead;

    if (LW.queue_tail != LW.queue_cursor) {
        queuedRead = &LW.readQueue[LW.queue_cursor];
        x3_xglCdSetReadTag(queuedRead->tag);
        x3_xglCdReadFilePart(queuedRead->name, queuedRead->transferBuffer, CD_READ_ASYNC,
                             queuedRead->completion_callback, queuedRead->file_offset, queuedRead->length);
        LW.queue_cursor = (LW.queue_cursor + 1) & CD_QUEUE_INDEX_MASK;
        return 0;
    }
    return 1;
}

/* Reports the end of the current queued read to its callback (CD_EVENT_DONE with the number of
 * requests still queued), marks the reader idle and starts the next queued read. */
int x3_queue_next(void) {
    LW.completion_callback(CD_EVENT_DONE, (LW.queue_tail - LW.queue_cursor) & CD_QUEUE_INDEX_MASK,
                           LW.callback_argument);
    LW.dispatch_state = CD_STATE_IDLE;
    return x3_xglCdStartQueuedRead();
}

/* Per-tick multi-completion time budgets (nanoseconds): 3 ms during gameplay, up to 10 ms during loading drains. */
#define CD_GAMEPLAY_BUDGET_NS 3000000ULL
#define CD_MAX_RETIRE_PER_TICK 64

static uint64_t xglCdDrainBudgetNs = CD_GAMEPLAY_BUDGET_NS;
static unsigned char xglCdLoadingDrain;
static unsigned char xglCdServicing;

/*
 * Services the active asynchronous read and retires completed FIFO queued reads within the per-tick
 * time budget. Preserves strict FIFO callback order, re-entrancy, and single-step --step determinism.
 */
void x3_xglCdServiceRead(void) {
    int stepMode = zrt_clock_mode() == ZRT_CLOCK_STEP;
    int allowLoop = !stepMode && !xglCdServicing;
    uint64_t deadline = allowLoop ? zp_time_ns() + xglCdDrainBudgetNs : 0;
    int iter = 0;

    if (allowLoop)
        xglCdServicing = 1;
    for (;;) {
        x3_s64 bytes_done;
        int status;

        if (LW.dispatch_state != CD_STATE_ASYNC_READ) {
            xglCdServiceActive = 1;
            break;
        }
        bytes_done = LW.valid_bytes;
        status = 1;
        if (LW.active_job != 0) {
            status = zfs_job_poll(LW.active_job, &bytes_done);
            if (status == 0) {
                if ((iter == 0 && xglCdServiceActive != 0) ||
                    (allowLoop && xglCdLoadingDrain && zp_time_ns() < deadline)) {
                    status = zfs_job_wait(LW.active_job) == Z_OK ? 1 : -1;
                    bytes_done = LW.valid_bytes;
                }
            }
        }
        if (xglCdServiceActive == 0 || iter > 0)
            LW.completion_callback(CD_EVENT_PROGRESS_ASYNC, (int)bytes_done, LW.callback_argument);
        xglCdServiceActive = 1;
        /* The callback may have cancelled the read. */
        if (LW.dispatch_state != CD_STATE_ASYNC_READ || status == 0)
            break;
        if (LW.active_job != 0) {
            zfs_job_release(LW.active_job);
            LW.active_job = 0;
        }
        if (LW.active_file != 0) {
            zfs_close(LW.active_file);
            LW.active_file = 0;
        }
        if (status < 0) {
            /* The original had no failure here: the drive retried without end. A pack that cannot be
             * read is reported, the buffer is cleared and the read ends as done, so that the read queue
             * of the channels, which waits for that event, goes on. */
            zlog_write(log_channel(), ZLOG_ERROR, "asynchronous read failed with error %d", status);
            memset(LW.destination, 0, (size_t)LW.sector_bytes);
            LW.completion_callback(CD_EVENT_READ_ERROR, status, LW.callback_argument);
        } else {
            clear_sector_tail();
        }
        x3_queue_next();
        iter++;
        if (!allowLoop || iter >= CD_MAX_RETIRE_PER_TICK || LW.queuedReadDelay > 0 || zp_time_ns() >= deadline)
            break;
    }
    if (allowLoop)
        xglCdServicing = 0;
}

/* The original opened the disc through the file layer of the audio middleware here. The port
 * reads through the virtual file system and has no device. */
void x3_xglCdOpenDevice(void) {
    xglCdServiceActive = 0;
}

/* One tick of the file service: counts the clock refresh down, starts the queued reads when the
 * read delay runs out, serves an asynchronous read, and resets an unknown state to idle. */
void x3_xglCdControlThread(void) {
    if (xglClockRefreshCountdown > 0)
        xglClockRefreshCountdown--;
    if (LW.queuedReadDelay > 0) {
        LW.queuedReadDelay--;
        if (LW.queuedReadDelay <= 0)
            x3_xglCdStartQueuedRead();
    }
    switch (LW.dispatch_state) {
    case CD_STATE_IDLE:
    case CD_STATE_SYNC_READ: break;
    case CD_STATE_ASYNC_READ: x3_xglCdServiceRead(); break;
    default: LW.dispatch_state = CD_STATE_IDLE; break;
    }
    xglCdServiceActive = 0;
}

void x3_xglCdDrainControlThread(unsigned int budget_us) {
    uint64_t prevBudget = xglCdDrainBudgetNs;
    unsigned char prevLoading = xglCdLoadingDrain;

    xglCdDrainBudgetNs = (uint64_t)budget_us * 1000ULL;
    xglCdLoadingDrain = 1;
    x3_xglCdControlThread();
    xglCdLoadingDrain = prevLoading;
    xglCdDrainBudgetNs = prevBudget;
}

/*
 * Fills clock_time from the host's local date and time. The host is asked again once the refresh
 * countdown has run out, and the countdown restarts at CD_CLOCK_READ_INTERVAL ticks of the file
 * service, as the original asked its clock chip. That chip gave binary-coded decimal digits and a
 * year counted from 2000, which the original converted: the fields are plain numbers with the full
 * year. The host's clock does not fail, so the result is always 0.
 */
int x3_xglClockReadBcd(XglClock *clock_time) {
    if (xglClockRefreshCountdown <= 0) {
        ZpDateTime now;

        xglClockRefreshCountdown = CD_CLOCK_READ_INTERVAL;
        zp_wall_clock(&now);
        /* The game's calendar starts in 2000 and the chip counted two digits of the year. */
        if (now.year < CLOCK_BASE_YEAR)
            now.year = CLOCK_BASE_YEAR;
        if (now.year > CLOCK_BASE_YEAR + 99)
            now.year = CLOCK_BASE_YEAR + 99;
        PresentTime.year = now.year;
        PresentTime.month = now.month;
        PresentTime.day = now.day;
        PresentTime.hour = now.hour;
        PresentTime.minute = now.minute;
        PresentTime.second = now.second > 59 ? 59 : now.second;
    }
    clock_time->year = PresentTime.year;
    clock_time->month = PresentTime.month;
    clock_time->day = PresentTime.day;
    clock_time->hour = PresentTime.hour;
    clock_time->minute = PresentTime.minute;
    clock_time->status = 0;
    clock_time->second = PresentTime.second;
    return 0;
}

/* Reads the clock, trying up to CLOCK_READ_ATTEMPTS times while xglClockReadBcd fails. The original
 * waited for a vertical blank between two tries. The host's clock answers on the first. */
void x3_xglClockRead(XglClock *clock_time) {
    int attempt;

    for (attempt = 0; attempt < CLOCK_READ_ATTEMPTS; attempt++) {
        if (x3_xglClockReadBcd(clock_time) == 0)
            break;
    }
}

/*
 * Converts a calendar record to the number of seconds elapsed since 2000-01-01 00:00:00.
 * monthday[12..23] holds the cumulative day offset of each month. The leap day of the current year
 * counts from March onwards, and ((year - CLOCK_LEAP_REFERENCE_YEAR) >> 2) counts the leap days of
 * the whole years before it.
 */
unsigned int x3_xglClockDayTime2UInt(XglClock *clock_time) {
    unsigned int seconds;
    unsigned int year;
    unsigned char month;

    month = clock_time->month;
    seconds = (monthday[month + 11] + clock_time->day - 1) * CLOCK_SECONDS_PER_DAY +
              clock_time->hour * CLOCK_SECONDS_PER_HOUR + clock_time->minute * CLOCK_SECONDS_PER_MINUTE +
              clock_time->second;
    year = clock_time->year;
    if (((year - CLOCK_BASE_YEAR) & 3) == 0 && month >= 3)
        seconds += CLOCK_SECONDS_PER_DAY;
    return seconds + ((year - CLOCK_BASE_YEAR) * CLOCK_SECONDS_PER_COMMON_YEAR +
                      ((year - CLOCK_LEAP_REFERENCE_YEAR) >> 2) * CLOCK_SECONDS_PER_DAY);
}

/* Splits elapsed seconds since 2000-01-01 00:00:00 into clock_time's date and time (the inverse
 * of xglClockDayTime2UInt). */
void x3_xglClockUInt2DayTime(XglClock *clock_time, unsigned int elapsed) {
    unsigned int year_length = 366;
    unsigned int year = 0;
    unsigned int days;
    unsigned int remainder;
    unsigned int month;
    unsigned int month_length;

    days = elapsed / CLOCK_SECONDS_PER_DAY;
    remainder = elapsed % CLOCK_SECONDS_PER_DAY;
    clock_time->hour = remainder / CLOCK_SECONDS_PER_HOUR;
    remainder -= clock_time->hour * CLOCK_SECONDS_PER_HOUR;
    clock_time->minute = remainder / CLOCK_SECONDS_PER_MINUTE;
    remainder -= clock_time->minute * CLOCK_SECONDS_PER_MINUTE;
    clock_time->second = remainder;

    while (days >= year_length) {
        year += 1;
        days -= year_length;
        year_length = (year & 3) == 0 ? 366 : 365;
    }
    clock_time->year = year + CLOCK_BASE_YEAR;

    for (month = 0;; month += 1) {
        month_length = monthday[month];
        if (month == 1 && (clock_time->year & 3) == 0)
            month_length += 1;
        if (days < month_length)
            break;
        days -= month_length;
    }
    clock_time->month = month + 1;
    clock_time->day = days + 1;
}

/*
 * Reports the disc in the drive: the flags of the story groups it holds (CD_DISC_FLAG_ARC10 for
 * disc 1, CD_DISC_FLAG_ARC20 for disc 2), 0 without a disc, or a CD_CHECK_* code while no usable
 * disc is ready. The original found the flags from the sizes of the two story directories, so a
 * disc that held both would have given both flags. The port answers from the converted discs:
 * both give CD_DISC_FLAGS_BOTH, which every screen that tests a flag accepts, one gives that
 * disc's flag, and the tray never opens. The original's region test of the boot file is not
 * repeated: the converter only converts the release whose program this code follows.
 */
int x3_xglCdDiskCheck(void) {
    int discs = x3_files_discs();

    LW.disk_flags = 0;
    if (discs & 1)
        LW.disk_flags |= CD_DISC_FLAG_ARC10;
    if (discs & 2)
        LW.disk_flags |= CD_DISC_FLAG_ARC20;
    if (LW.disk_flags == 0) {
        LW.disk_state = CD_DISK_STATE_UNKNOWN;
        return CD_CHECK_UNSUPPORTED;
    }
    LW.disk_state = CD_DISK_STATE_IDENTIFIED;
    return LW.disk_flags;
}

/* The default and the dummy completion callbacks: both ignore every event. */
void x3_xglCdDefaultCallback(int event, int eventValue, int tag) {
    (void)event;
    (void)eventValue;
    (void)tag;
}

void x3_xglCdDummyCallback(int event, int eventValue, int tag) {
    (void)event;
    (void)eventValue;
    (void)tag;
}

/* Resets the request queue and the callback. The original also cleared its stream list and paused
 * the drive. */
void x3_xglCdReset(void) {
    abandon_active_read();
    LW.queue_cursor = 0;
    LW.queue_tail = 0;
    LW.dispatch_state = CD_STATE_IDLE;
    xglCdNotifyCallback = x3_xglCdDefaultCallback;
}

/*
 * Sets the callback that CD_NOTIFY_CURRENT selects and returns the previous one: null selects
 * xglCdDefaultCallback, CD_NOTIFY_DUMMY xglCdDummyCallback, CD_CALLBACK_KEEP leaves it, any other
 * value is the callback. The original took the value as an integer. Nothing calls it.
 */
CdCompletionCallback *x3_xglCdSetCallback(CdCompletionCallback *notify) {
    CdCompletionCallback *old_callback = xglCdNotifyCallback;

    if (notify == 0)
        xglCdNotifyCallback = x3_xglCdDefaultCallback;
    else if (notify == CD_NOTIFY_DUMMY)
        xglCdNotifyCallback = x3_xglCdDummyCallback;
    else if (notify != CD_CALLBACK_KEEP)
        xglCdNotifyCallback = notify;
    return old_callback;
}

/* Sets the current read tag, which every callback of a read receives. */
void x3_xglCdSetReadTag(int readTag) {
    xglCdReadTag = readTag;
}

/* The name of the last lookup. A callback reads it on CD_EVENT_LOOKUP, where the original passed
 * the address of the name as the event's value. */
const char *x3_xglCdLookupName(void) {
    return LookupName;
}

/*
 * Resolves name to a file of the virtual file system and stores its size. Returns null when the
 * file does not exist.
 *
 * The original dropped a leading "data\" of a name, changed every '/' into '\' unless the name
 * began with '\', and then compared it with the archive directories byte by byte, so the case must
 * match. These rules stay. It changed the caller's string in place. Here the caller's string is
 * left alone and the lookup works on a copy. A name that begins with '\' named a file of the
 * development host: the rest of it is looked up as it is.
 */
static ZfsFile *xglCdOpenFile(const char *name, CdCompletionCallback *notify, int *size_bytes) {
    ZfsSystem *files = x3_files_system();
    ZfsFile *file;
    const char *key = LookupName;
    x3_s64 size;
    size_t length;
    size_t index;

    if (strncmp(name, "data\\", 5) == 0)
        name += 5;
    length = strlen(name);
    if (length >= CD_PATH_MAX) {
        zlog_write(log_channel(), ZLOG_WARN, "file name of %u bytes is too long", (unsigned int)length);
        LookupName[0] = 0;
        notify(CD_EVENT_LOOKUP, 0, xglCdReadTag);
        return 0;
    }
    /* A queued request hands back the name it copied, which may be this buffer. */
    memmove(LookupName, name, length + 1);
    if (LookupName[0] != '\\') {
        for (index = 0; index < length; index++) {
            if (LookupName[index] == '/')
                LookupName[index] = '\\';
        }
    } else {
        key = LookupName + 1;
    }
    notify(CD_EVENT_LOOKUP, 0, xglCdReadTag);
    if (files == 0) {
        zlog_write(log_channel(), ZLOG_ERROR, "no file system is set, cannot open %s", key);
        return 0;
    }
    file = zfs_open(files, key);
    if (file == 0)
        return 0;
    size = zfs_size(file);
    if (size < 0 || size > INT_MAX - CD_SECTOR_BYTES) {
        zlog_write(log_channel(), ZLOG_ERROR, "%s is too large for the game's file layer", key);
        zfs_close(file);
        return 0;
    }
    *size_bytes = (int)size;
    return file;
}

/* Resolves a callback selector of a read to the callback. */
static CdCompletionCallback *resolve_notify(CdCompletionCallback *notify) {
    if (notify == CD_NOTIFY_CURRENT)
        return xglCdNotifyCallback;
    if (notify == CD_NOTIFY_DUMMY)
        return x3_xglCdDummyCallback;
    if (notify == CD_NOTIFY_DEFAULT)
        return x3_xglCdDefaultCallback;
    return notify;
}

/*
 * Fills the record for path without reading: 0, or -1 when the file does not exist. The record
 * described a place on the disc. Here it carries the sizes, the disc as the medium, no packing and
 * no start sector. Code that handed the sector of a file to the movie or the sound driver opens the
 * file by its path instead (x3_xglCdOpenStream).
 */
int x3_xglCdCheckFile(const char *path, void *positionRecord) {
    CdFilePosition *position = positionRecord;
    ZfsFile *file;
    int size;

    file = xglCdOpenFile(path, x3_xglCdDummyCallback, &size);
    if (file == 0)
        return -1;
    zfs_close(file);
    memset(position, 0, sizeof(*position));
    position->readMedium = CD_SOURCE_DISC;
    position->stored_bytes = (unsigned int)size;
    position->file_size = size;
    position->fileDescriptor = -1;
    return 0;
}

/* Opens path for a reader of its own (a movie, a sound stream): the caller closes the file. Null
 * when it does not exist. */
ZfsFile *x3_xglCdOpenStream(const char *path) {
    int size;

    return xglCdOpenFile(path, x3_xglCdDummyCallback, &size);
}

/* Returns the size of path in bytes, or -1 when it cannot be found. */
int x3_xglCdGetFileSize(const char *path) {
    ZfsFile *file;
    int size;

    file = xglCdOpenFile(path, x3_xglCdDummyCallback, &size);
    if (file == 0)
        return -1;
    zfs_close(file);
    return size;
}

/*
 * Reads length bytes of name (the whole file when length is 0 or less), starting offset bytes into
 * the file, into buffer. With CD_READ_ASYNC the read is queued while another read is active or
 * while the read delay runs, and started otherwise, and the call returns at once. Returns 0 when
 * queued, -1 when the file is missing, CD_READ_BUSY while another read is active, or the file size
 * otherwise: the exact size for an asynchronous read that started, the size rounded up to sectors
 * for a finished synchronous read.
 *
 * The offset counts whole sectors. The buffer is written up to the next sector boundary, as the
 * original did by reading whole sectors. CD_READ_NO_EXTRACT skipped a copy step that did nothing
 * in this game. CD_READ_WHILE_BUSY, as the whole mode, starts a synchronous read although the reader
 * is not idle, as in the original.
 *
 * The events are those of the original: CD_EVENT_LOOKUP, CD_EVENT_SIZE with the size of the read
 * in whole sectors, the progress events and CD_EVENT_DONE. A synchronous read reports its progress
 * once, with all bytes read. The original repeated a failed read without end. A failed read of a
 * pack reports CD_EVENT_READ_ERROR once and returns -2.
 */
int x3_xglCdReadFilePart(const char *name, void *transferBuffer, int readOptions, CdCompletionCallback *notify,
                         int offset, int length) {
    CdRequestPartial *request;
    ZfsFile *file;
    x3_s64 start;
    int asynchronous;
    int size_bytes;
    int read_bytes;
    int valid_bytes;
    int result;

    notify = resolve_notify(notify);
    asynchronous = readOptions & CD_READ_ASYNC;
    if (asynchronous != 0) {
        if (LW.dispatch_state == CD_STATE_SYNC_READ || LW.dispatch_state == CD_STATE_ASYNC_READ ||
            LW.queuedReadDelay > 0) {
            request = &LW.readQueue[LW.queue_tail];
            if (strlen(name) >= CD_REQUEST_NAME_BYTES)
                zlog_write(log_channel(), ZLOG_ERROR, "queued file name is cut: %s", name);
            strncpy(request->name, name, CD_REQUEST_NAME_BYTES - 1);
            request->name[CD_REQUEST_NAME_BYTES - 1] = 0;
            request->transferBuffer = transferBuffer;
            request->file_offset = offset;
            request->length = length;
            request->completion_callback = notify;
            request->tag = xglCdReadTag;
            LW.queue_tail = (LW.queue_tail + 1) & CD_QUEUE_INDEX_MASK;
            return 0;
        }
    }
    if (LW.dispatch_state != CD_STATE_IDLE && readOptions != CD_READ_WHILE_BUSY)
        return CD_READ_BUSY;
    file = xglCdOpenFile(name, notify, &size_bytes);
    if (file == 0) {
        zlog_write(log_channel(), ZLOG_DEBUG, "read of a missing file: %s", LookupName);
        return -1;
    }
    start = (x3_s64)(offset >> CD_SECTOR_SHIFT) << CD_SECTOR_SHIFT;
    read_bytes = round_to_sector(length > 0 ? length : size_bytes);
    if (start == 0) {
        /* The buffer gets a new file: the pictures of a texture set it held go, and those of a
         * texture set read now come with it (x3_picture.h). */
        size_t name_length = strlen(LookupName);

        x3_picture_set_release_range(transferBuffer, (size_t)read_bytes);
        x3_models_release_range(transferBuffer, (size_t)read_bytes);
        x3_sb_ref_release_range(transferBuffer, (size_t)read_bytes);
        if (name_length > 4 && strcmp(LookupName + name_length - 4, ".xtx") == 0)
            x3_picture_set_load(transferBuffer, LookupName[0] == '\\' ? LookupName + 1 : LookupName);
    }
    /* The original read the sectors that followed in the archive when a read went past the end of
     * the file. Here the file ends the data and the rest of the read is cleared. */
    valid_bytes = read_bytes;
    if (start >= size_bytes || start < 0)
        valid_bytes = 0;
    else if (valid_bytes > size_bytes - start)
        valid_bytes = (int)(size_bytes - start);
    /* The bytes of a read from the file's start carry its path for the code that meets them later
     * by address (engine/zgs_loaded.h). */
    if (start == 0)
        zgs_loaded_note(transferBuffer, (size_t)valid_bytes, LookupName[0] == '\\' ? LookupName + 1 : LookupName);
    notify(CD_EVENT_SIZE, read_bytes, xglCdReadTag);
    if (asynchronous != 0) {
        LW.completion_callback = notify;
        LW.callback_argument = xglCdReadTag;
        LW.destination = transferBuffer;
        LW.sector_bytes = read_bytes;
        LW.valid_bytes = valid_bytes;
        LW.active_file = file;
        LW.active_job = valid_bytes > 0 ? zfs_read_async(file, start, transferBuffer, valid_bytes) : 0;
        LW.dispatch_state = CD_STATE_ASYNC_READ;
        return size_bytes;
    }
    if (readOptions == CD_READ_WHILE_BUSY && LW.dispatch_state != CD_STATE_IDLE) {
        /* The read in progress keeps its state. This one is complete when the call returns. */
        result = valid_bytes > 0 ? zfs_read(file, start, transferBuffer, valid_bytes) : Z_OK;
        zfs_close(file);
        if (result != Z_OK) {
            zlog_write(log_channel(), ZLOG_ERROR, "read of %s failed with error %d", LookupName, result);
            notify(CD_EVENT_READ_ERROR, result, xglCdReadTag);
            return -2;
        }
        if (read_bytes > valid_bytes)
            memset((u8 *)transferBuffer + valid_bytes, 0, (size_t)(read_bytes - valid_bytes));
        notify(CD_EVENT_PROGRESS, valid_bytes, xglCdReadTag);
        notify(CD_EVENT_DONE, 0, xglCdReadTag);
        return round_to_sector(size_bytes);
    }
    LW.completion_callback = notify;
    LW.callback_argument = xglCdReadTag;
    LW.destination = transferBuffer;
    LW.sector_bytes = read_bytes;
    LW.valid_bytes = valid_bytes;
    LW.dispatch_state = CD_STATE_SYNC_READ;
    result = valid_bytes > 0 ? zfs_read(file, start, transferBuffer, valid_bytes) : Z_OK;
    zfs_close(file);
    if (result != Z_OK) {
        zlog_write(log_channel(), ZLOG_ERROR, "read of %s failed with error %d", LookupName, result);
        notify(CD_EVENT_READ_ERROR, result, xglCdReadTag);
        LW.dispatch_state = CD_STATE_IDLE;
        return -2;
    }
    clear_sector_tail();
    notify(CD_EVENT_PROGRESS, valid_bytes, xglCdReadTag);
    notify(CD_EVENT_DONE, 0, xglCdReadTag);
    LW.dispatch_state = CD_STATE_IDLE;
    return round_to_sector(size_bytes);
}

/* Reads the whole file: xglCdReadFilePart from offset 0 with length -1. */
int x3_xglCdReadFile(const char *name, void *transferBuffer, int readOptions, CdCompletionCallback *notify) {
    return x3_xglCdReadFilePart(name, transferBuffer, readOptions, notify, 0, -1);
}

/* Cancels the active read and empties the request queue. The cancelled read's callback gets no
 * further event. The original could stop the drive at once or after the transfer in progress:
 * both are the same here, and the read is completed first (abandon_active_read). */
void x3_xglCdReadCancel(int immediate) {
    (void)immediate;
    LW.queue_tail = LW.queue_cursor;
    abandon_active_read();
    LW.dispatch_state = CD_STATE_IDLE;
}

/* Gives the active read one step when the reader is not idle. Returns 1 when it did. */
int x3_xglCdServiceIfPending(void) {
    if (LW.dispatch_state == CD_STATE_IDLE)
        return 0;
    x3_xglCdServiceRead();
    return 1;
}

/* Nonzero while the reader is not idle. */
signed char x3_xglCdGetServicePending(void) {
    return LW.dispatch_state;
}

/* Raises the read delay (ticks of the file service before queued reads start again) to candidate
 * when that is larger. The script native waitRead calls it. */
void x3_xglCdSetReadDelay(s32 candidate) {
    if (LW.queuedReadDelay < candidate)
        LW.queuedReadDelay = candidate;
}

/* The head the original put in front of a host path: an empty string. */
char *x3_xglCdGetHddPathHead(void) {
    return xglCdHddPathHeadText;
}

/* The zero word after the host path head. */
s32 *x3_xglCdGetHddPathTail(void) {
    return xglCdHddPathTail;
}

/* Empty hook that the system start-up calls before the first module load. */
void x3_xglCdInitHookNoop(void) {}

/*
 * Loaded a program module of the second processor from the disc. The port has no such processor
 * and no modules, so the request is only logged. moduleArgs was a list of arguments, each ended by
 * a zero byte, with one more zero byte at the end.
 */
int x3_xglCdSifLoadModule(const char *path, const char *moduleArgs) {
    (void)moduleArgs;
    zlog_write(log_channel(), ZLOG_DEBUG, "module %s is not loaded: the port has no modules", path);
    return 0;
}

/*
 * Makes overlay number overlay current, unless it already is. The original loaded the program file
 * OVnn.OVL from the disc over the overlay's address range, which it cleared first. Here every
 * overlay is part of the program and the load restores its data (x3_overlay.h).
 */
void x3_xglCdLoadOverlay(int overlay) {
    if (overlay == xglCdLoadedOverlay)
        return;
    xglCdLoadedOverlay = overlay;
    x3_overlay_load(overlay);
}

/* Read the archive directories again, after a disc change. The packs need no directory in the
 * game's memory. What is left is to look again for the converted discs. */
void x3_xglCdArcReset(void) {
    x3_files_refresh_discs();
}

/*
 * Resets the reader's state. The original also started the drive, set up the buffers of the
 * second processor, read the boot configuration of the disc and the archive directories. Overlay 1
 * counts as loaded, because it is part of the program from the start.
 */
void x3_xglCdInitial(void) {
    LW.queuedReadDelay = 0;
    LW.disk_state = CD_DISK_STATE_UNKNOWN;
    LW.disk_flags = 0;
    x3_xglCdReset();
    xglCdLoadedOverlay = OVERLAY_TITLE;
    x3_files_refresh_discs();
}
