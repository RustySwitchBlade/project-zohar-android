/* The game's file layer on the virtual file system: lookups, synchronous and queued reads
 * with their callbacks, streams with ring buffers, the clock, overlays and the disc check.
 *
 * The original read two DVDs, a development host or the hard disk, through the console's
 * drive or a file library of the movie middleware. It walked the archive directories it
 * kept in memory, read whole 2048-byte sectors and expanded packed files in place. Here a
 * game path is a key of the mounted packs, which hold every file expanded. The functions
 * keep their return values, their sector-rounded sizes and their callback events, because
 * the rest of the game relies on them.
 *
 * The debug file selector of the original (xglCdFileSelect, which no code called) and the
 * archive directory walk are not part of this file. The walk lives in the converter. */
#include "common.h"
#include "shared.h"
#include "main/xgl_cd.h"
#include "main/xgl_timer0.h"
#include "engine/zgs_loaded.h"
#include "x2_models.h"
#include "x2_picture.h"
#include "x2_sb_ref.h"
#include "x2_detectors.h"
#include "main/control_entry.h"
#include "x2_files.h"
#include "x2_overlay.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zrt.h"

#include <limits.h>

/* The reader's control block (the single LW instance). */
#define CD_READ_CONTROL (&LW)

#define CD_SECTOR_BYTES 2048
#define CD_SECTOR_MASK (CD_SECTOR_BYTES - 1)

/* Events passed to a completion callback (event, value, tag). */
#define CD_EVENT_LOOKUP 0 /* the name is x2_xglCdLookupName() */
#define CD_EVENT_SIZE 1
#define CD_EVENT_PROGRESS 2
/* The progress of an asynchronous read: value is the number of bytes read. */
#define CD_EVENT_PROGRESS_ASYNC 3
#define CD_EVENT_DONE 4
#define CD_EVENT_READ_ERROR (-2)

/* xglCdReadFilePart result while another read is active. */
#define CD_READ_BUSY (-3)

/* CdReadControl.dispatch_state: what the file service is doing. */
#define CD_STATE_IDLE 0
#define CD_STATE_SYNC_READ 1
#define CD_STATE_ASYNC_READ 2
#define CD_STATE_STREAM 3

/* The original kept room for 32 queued requests and wrapped its indices with 0x7F, as if
 * there were 128: the 33rd request of a burst wrote past the queue. The port keeps all 128. */
#define CD_QUEUE_SIZE 128
#define CD_QUEUE_INDEX_MASK 0x7f
#define CD_REQUEST_NAME_BYTES 0x6c

/* Sectors a stream may take from its file in one step of the service. The original asked the
 * drive how many sectors it had buffered, and used this fixed count for files on the host
 * and on the hard disk. */
#define CD_STREAM_FILE_SECTORS 32
#define CD_STREAM_XSS_SECTORS 0x4000
#define CD_STREAM_LIST_SIZE 2
#define CD_STREAM_TURN_PERIOD 0x40
/* Streams that can be open at once: the two of the service list and two without a ring. */
#define CD_STREAM_HANDLES 4
#define CD_CLOCK_READ_INTERVAL 10
#define CD_PATH_MAX 256

/* Calendar arithmetic of xglClockDayTime2UInt()/xglClockUInt2DayTime(). */
#define CLOCK_BASE_YEAR 2000
#define CLOCK_SECONDS_PER_MINUTE 60
#define CLOCK_SECONDS_PER_HOUR 3600
#define CLOCK_SECONDS_PER_DAY 86400
#define CLOCK_SECONDS_PER_COMMON_YEAR 31536000

/* xglCdDiskCheck: the archive groups of the story a disc holds, and the value of a disc that
 * holds everything. */
#define CD_DISK_STATE_UNKNOWN 0
#define CD_DISK_STATE_IDENTIFIED 1

/*
 * A queued request. xglCdReadFilePart stores its arguments here and queue_next hands them
 * back to it when the request's turn comes.
 */
typedef struct CdRequestPartial {
    void *buffer;
    int offset;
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
    u8 dual_layer_disc;
    u8 power_off_pending;
    u8 queue_cursor;
    u8 queue_tail;
    CdRequestPartial requests[CD_QUEUE_SIZE];
} CdReadControl;

typedef struct CdStreamService {
    unsigned short turn_countdown;
    unsigned short turn_period;
    unsigned char current;
    CdStreamParam *list[CD_STREAM_LIST_SIZE];
} CdStreamService;

/* An open stream's file. CdStreamParam.descriptor is the index of one of these. */
typedef struct CdStreamFile {
    ZfsFile *file;
} CdStreamFile;

/* Twelve month lengths followed by twelve cumulative month offsets. */
static unsigned short monthday[24] = {
    31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31, 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334,
};

static CdCompletionCallback *callback;
static int xglCdReadTag;
static signed char ReadClockInterval;
/* The last reading of the clock, kept between the readings that xglClockRead takes. */
static XglClock PresentTime;
static CdReadControl LW;
static CdStreamService xglCdStreamService;
static CdStreamFile StreamFiles[CD_STREAM_HANDLES];
/* The name of the last lookup, with the separators the lookup used. */
static char LookupName[CD_PATH_MAX];

/* Set by one step of the read service and cleared at the end of the frame's file service:
 * while it is set, a further step in the same frame does not report progress. The memory
 * card screens read it. */
unsigned char xglCdServiceActive;
/* The overlay loaded last. */
unsigned char loaded_overlay;
/* The boot configuration file of the disc, which the hard disk layer compared with the
 * installed copy. The port has neither, so it stays empty. */
unsigned char x2_system_cnf[80] = {0};

/* Directory names of the save data folders of the earlier games (used by xglMcBasePaths). */
char x2_xglMcSaveDirBaslus20469[24] = "/BASLUS-20469Xeno";
char x2_xglMcSaveDirBislps29005[24] = "/BISLPS-29005Xeno";
char x2_xglMcSaveDirBislps25353[16] = "/BISLPS-25353";

static void StreamReadRingCoreNormal(CdStreamParam *stream);
static void StreamReadRingCoreXss(CdStreamParam *stream);

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x2.cd");
    return channel;
}

static int round_to_sector(int bytes) {
    return (bytes + CD_SECTOR_BYTES - 1) & -CD_SECTOR_BYTES;
}

/* The console's power button calls this. The original file service then closed the hard
 * disk and switched the console off. The port only records the request. */
void x2_xglCdPowerOffCB(void) {
    LW.power_off_pending = 1;
}

/* Drops the read in progress without telling its callback. */
static void abandon_active_read(void) {
    if (LW.active_job != 0) {
        zfs_job_cancel(LW.active_job);
        zfs_job_release(LW.active_job);
        LW.active_job = 0;
    }
    if (LW.active_file != 0) {
        zfs_close(LW.active_file);
        LW.active_file = 0;
    }
}

/* Clears the part of the last sector that the file does not fill. The original read whole
 * sectors, so callers may look at the bytes up to the sector boundary. */
static void clear_sector_tail(void) {
    if (LW.sector_bytes > LW.valid_bytes)
        memset(LW.destination + LW.valid_bytes, 0, (size_t)(LW.sector_bytes - LW.valid_bytes));
}

/* Makes the reader idle and starts the next queued request. Returns 1 when the queue is empty. */
static int queue_start_next(void) {
    CdRequestPartial *request;

    CD_READ_CONTROL->dispatch_state = CD_STATE_IDLE;
    if (CD_READ_CONTROL->queue_tail != CD_READ_CONTROL->queue_cursor) {
        request = &CD_READ_CONTROL->requests[CD_READ_CONTROL->queue_cursor];
        x2_xglCdSetReadTag(request->tag);
        x2_xglCdReadFilePart(request->name, request->buffer, CD_READ_ASYNC, request->completion_callback,
                             request->offset, request->length);
        CD_READ_CONTROL->queue_cursor = (CD_READ_CONTROL->queue_cursor + 1) & CD_QUEUE_INDEX_MASK;
        return 0;
    }
    return 1;
}

/* Reports CD_EVENT_DONE with the count of pending requests, then starts the request at the
 * queue's cursor. Returns 1 when the queue is empty. */
static int queue_next(void) {
    CD_READ_CONTROL->completion_callback(
        CD_EVENT_DONE, (CD_READ_CONTROL->queue_tail - CD_READ_CONTROL->queue_cursor) & CD_QUEUE_INDEX_MASK,
        CD_READ_CONTROL->callback_argument);
    return queue_start_next();
}

/*
 * One step of the active asynchronous read: reports its progress and, once the read is
 * complete, clears the sector tail and starts the next queued request. The progress
 * callback is skipped while xglCdServiceActive is set, and the function sets it on return.
 *
 * The read runs on the file system's workers and is only polled here. Code that waits for
 * the reader in a loop of its own calls this until the reader is idle. Such a loop would
 * spin, so a step that finds the read still running waits for it.
 */
/* Time budgets for draining multiple completed/small queued async reads per tick in
 * interactive mode (in nanoseconds). Deterministic --step runs retire at most one read per step. */
#define CD_DRAIN_BUDGET_GAMEPLAY_NS 3000000ull
#define CD_DRAIN_BUDGET_LOADING_NS 10000000ull
#define CD_DRAIN_SMALL_READ_BYTES (256 * 1024)
#define CD_DRAIN_MAX_PER_TICK 64

static void xglCdServiceRead(void) {
    static int in_service_loop;
    const int deterministic = zrt_clock_mode() == ZRT_CLOCK_STEP;
    const int reentrant = in_service_loop;
    const int initial_active = xglCdServiceActive;
    uint64_t start_ns = 0;
    uint64_t budget_ns = CD_DRAIN_BUDGET_GAMEPLAY_NS;
    int retired = 0;

    if (CD_READ_CONTROL->dispatch_state != CD_STATE_ASYNC_READ) {
        xglCdServiceActive = 1;
        return;
    }
    if (!deterministic && !reentrant) {
        unsigned int queued = (CD_READ_CONTROL->queue_tail - CD_READ_CONTROL->queue_cursor) & CD_QUEUE_INDEX_MASK;

        start_ns = zp_time_ns();
        if (initial_active != 0 || queued >= 4)
            budget_ns = CD_DRAIN_BUDGET_LOADING_NS;
    }
    in_service_loop++;
    for (;;) {
        x2_s64 bytes_done;
        int status;

        if (CD_READ_CONTROL->dispatch_state != CD_STATE_ASYNC_READ)
            break;
        if (retired > 0) {
            unsigned int queued;

            if (deterministic || reentrant || retired >= CD_DRAIN_MAX_PER_TICK)
                break;
            queued = (CD_READ_CONTROL->queue_tail - CD_READ_CONTROL->queue_cursor) & CD_QUEUE_INDEX_MASK;
            if (queued >= 4)
                budget_ns = CD_DRAIN_BUDGET_LOADING_NS;
            if (zp_time_ns() - start_ns >= budget_ns)
                break;
        }
        bytes_done = CD_READ_CONTROL->valid_bytes;
        status = 1;
        if (CD_READ_CONTROL->active_job != 0) {
            status = zfs_job_poll(CD_READ_CONTROL->active_job, &bytes_done);
            if (status == 0) {
                if (retired == 0 && xglCdServiceActive != 0) {
                    status = zfs_job_wait(CD_READ_CONTROL->active_job) == Z_OK ? 1 : -1;
                    bytes_done = CD_READ_CONTROL->valid_bytes;
                } else if (retired > 0 && !deterministic &&
                           (initial_active != 0 || CD_READ_CONTROL->valid_bytes <= CD_DRAIN_SMALL_READ_BYTES)) {
                    status = zfs_job_wait(CD_READ_CONTROL->active_job) == Z_OK ? 1 : -1;
                    bytes_done = CD_READ_CONTROL->valid_bytes;
                }
            }
        }
        if (retired == 0) {
            if (xglCdServiceActive == 0)
                CD_READ_CONTROL->completion_callback(CD_EVENT_PROGRESS_ASYNC, (int)bytes_done,
                                                     CD_READ_CONTROL->callback_argument);
            xglCdServiceActive = 1;
            /* The callback may have cancelled the read. */
            if (CD_READ_CONTROL->dispatch_state != CD_STATE_ASYNC_READ || status == 0)
                break;
        } else {
            if (status == 0)
                break;
            CD_READ_CONTROL->completion_callback(CD_EVENT_PROGRESS_ASYNC, (int)bytes_done,
                                                 CD_READ_CONTROL->callback_argument);
            if (CD_READ_CONTROL->dispatch_state != CD_STATE_ASYNC_READ)
                break;
        }
        abandon_active_read();
        if (status < 0) {
            /* The original had no failure here: the drive retried without end. A pack that cannot
             * be read is reported and the queue goes on. */
            zlog_write(log_channel(), ZLOG_ERROR, "asynchronous read failed with error %d", status);
            memset(CD_READ_CONTROL->destination, 0, (size_t)CD_READ_CONTROL->sector_bytes);
            CD_READ_CONTROL->completion_callback(CD_EVENT_READ_ERROR, status, CD_READ_CONTROL->callback_argument);
            queue_start_next();
            retired++;
            if (deterministic || reentrant)
                break;
            continue;
        }
        clear_sector_tail();
        queue_next();
        retired++;
        if (deterministic || reentrant)
            break;
    }
    in_service_loop--;
}

/* The original opened the disc device of the middleware's file library here. The port reads
 * through the virtual file system and has no device. */
void x2_xglCdOpenDevice(void) {
    xglCdServiceActive = 0;
}

/* One tick of the file service: counts the clock interval down, then serves the current
 * state: an asynchronous read, or the streams, each for turn_period ticks before the next
 * open one gets its turn. */
void x2_xglCdControlThread(void) {
    CdStreamParam *stream;
    unsigned char previous;

    if (ReadClockInterval > 0)
        ReadClockInterval--;
    switch (LW.dispatch_state) {
    case CD_STATE_ASYNC_READ: xglCdServiceRead(); break;
    case CD_STATE_STREAM:
        stream = xglCdStreamService.list[xglCdStreamService.current];
        if (stream != 0)
            x2_xglCdStreamReadRingCore(stream);
        else
            xglCdStreamService.turn_countdown = 0;
        if (xglCdStreamService.turn_countdown != 0) {
            xglCdStreamService.turn_countdown--;
            break;
        }
        previous = xglCdStreamService.current;
        xglCdStreamService.turn_countdown = xglCdStreamService.turn_period;
        do {
            xglCdStreamService.current++;
            if (xglCdStreamService.current >= CD_STREAM_LIST_SIZE) {
                xglCdStreamService.current = 0;
                break;
            }
        } while (xglCdStreamService.list[xglCdStreamService.current] == 0);
        if (xglCdStreamService.current != previous) {
            stream = xglCdStreamService.list[xglCdStreamService.current];
            if (stream != 0)
                x2_xglCdStreamSeek(stream, stream->sector_position);
        }
        break;
    case CD_STATE_IDLE:
    case CD_STATE_SYNC_READ: break;
    default: LW.dispatch_state = CD_STATE_IDLE; break;
    }
    xglCdServiceActive = 0;
}

/*
 * Fills clock from the host's local date and time. The host is asked again once every
 * CD_CLOCK_READ_INTERVAL ticks of the file service, as the original asked its clock chip.
 * That chip gave binary-coded decimal digits and a year counted from 2000, which the
 * original converted: the fields of clock are plain numbers with the full year.
 */
void x2_xglClockRead(XglClock *clock) {
    if (ReadClockInterval == 0) {
        ZpDateTime now;

        ReadClockInterval = CD_CLOCK_READ_INTERVAL;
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
    clock->year = PresentTime.year;
    clock->month = PresentTime.month;
    clock->day = PresentTime.day;
    clock->hour = PresentTime.hour;
    clock->minute = PresentTime.minute;
    clock->second = PresentTime.second;
    clock->status = 0;
}

/*
 * Converts a calendar record to the number of seconds elapsed since 2000-01-01 00:00:00.
 * monthday[12..23] holds the cumulative day offset of each month. The leap day of the
 * current year counts from March onwards, and ((year - 1997) >> 2) counts the leap days of
 * the whole years before it.
 */
unsigned int x2_xglClockDayTime2UInt(XglClock *clock_time) {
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
    return seconds +
           ((year - CLOCK_BASE_YEAR) * CLOCK_SECONDS_PER_COMMON_YEAR + ((year - 1997) >> 2) * CLOCK_SECONDS_PER_DAY);
}

/* Splits elapsed seconds since 2000-01-01 00:00:00 into clock_time's date and time. */
void x2_xglClockUInt2DayTime(XglClock *clock_time, unsigned int elapsed) {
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
 * Reports the disc in the drive. The original returned a CD_CHECK_* code while no usable
 * disc was ready, 0 without a disc, or the flags of the story archives it found: one flag
 * for a retail disc, and one value for a disc that holds everything, which the developers
 * had. The port answers from the converted discs: both give the disc that holds
 * everything, one gives that disc's flag, and the tray never opens.
 */
int x2_xglCdDiskCheck(void) {
    int discs = x2_files_discs();

    LW.disk_state = CD_DISK_STATE_IDENTIFIED;
    if ((discs & 3) == 3)
        LW.disk_flags = CD_DISC_FLAGS_DUAL_LAYER;
    else if (discs & 1)
        LW.disk_flags = CD_DISC_FLAG_ARC10;
    else if (discs & 2)
        LW.disk_flags = CD_DISC_FLAG_ARC20;
    else
        return CD_CHECK_UNSUPPORTED;
    return LW.disk_flags;
}

/* The default and the dummy completion callbacks: both ignore every event. */
void x2_xglCdDefaultCallback(int event, int value, int tag) {
    (void)event;
    (void)value;
    (void)tag;
}

void x2_xglCdDummyCallback(int event, int value, int tag) {
    (void)event;
    (void)value;
    (void)tag;
}

/* Resets the request queue, the stream service and the callback. */
void x2_xglCdReset(void) {
    int i;

    abandon_active_read();
    LW.queue_cursor = 0;
    LW.queue_tail = 0;
    xglCdStreamService.turn_period = CD_STREAM_TURN_PERIOD;
    xglCdStreamService.turn_countdown = CD_STREAM_TURN_PERIOD;
    xglCdStreamService.current = 0;
    for (i = 0; i < CD_STREAM_LIST_SIZE; i++)
        xglCdStreamService.list[i] = 0;
    LW.dispatch_state = CD_STATE_IDLE;
    callback = x2_xglCdDefaultCallback;
}

/*
 * Sets the global callback, which reads use when they name none, and returns the previous
 * one. Null selects the built-in callback that does nothing. The original took the address
 * as an integer. No code outside this file calls it.
 */
CdCompletionCallback *x2_xglCdSetCallback(CdCompletionCallback *new_callback) {
    CdCompletionCallback *old_callback = callback;

    callback = new_callback != 0 ? new_callback : x2_xglCdDefaultCallback;
    return old_callback;
}

/* Sets the current read tag, which every callback of a read receives. */
void x2_xglCdSetReadTag(int value) {
    xglCdReadTag = value;
}

/* The name of the last lookup. A callback reads it on CD_EVENT_LOOKUP, where the original
 * passed the address of the name as the event's value. */
const char *x2_xglCdLookupName(void) {
    return LookupName;
}

/*
 * Resolves name to a file of the virtual file system and stores its size. Returns null
 * when the file does not exist.
 *
 * The original dropped a leading "data\" of a name, changed every '/' into '\' unless the
 * name began with '\', and then compared it with the archive directories byte by byte, so
 * the case must match. These rules stay. It changed the caller's string in place. Here the
 * caller's string is left alone and the lookup works on a copy. A name that begins with '\'
 * named a file of the development host: the rest of it is looked up as it is.
 */
static ZfsFile *xglCdOpenFile(const char *name, CdCompletionCallback *notify, int *size_bytes) {
    ZfsSystem *files = x2_files_system();
    ZfsFile *file;
    const char *key = LookupName;
    x2_s64 size;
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

/*
 * Fills the record for path without reading. Returns 0, or -1 when the file does not
 * exist. The record described a place on the disc. Here it carries the sizes, the disc as
 * the source and no packing. Code that handed the sector number of a file to a sound or
 * movie driver opens the file by its path instead.
 */
int x2_xglCdGetFileData(const char *path, CdFilePosition *position) {
    ZfsFile *file;
    int size;

    file = xglCdOpenFile(path, x2_xglCdDummyCallback, &size);
    if (file == 0)
        return -1;
    zfs_close(file);
    memset(position, 0, sizeof(*position));
    position->source = CD_SOURCE_DISC;
    position->stored_bytes = size;
    position->size_bytes = size;
    position->descriptor = -1;
    return 0;
}

/* Opens path for a reader of its own (a movie): the caller closes the file. Null when it does not exist. */
ZfsFile *x2_xglCdOpenStream(const char *path) {
    int size;

    return xglCdOpenFile(path, x2_xglCdDummyCallback, &size);
}

/* Returns the size of path in bytes, or -1 when it cannot be found. For a file that was
 * packed on the disc this was the expanded size, which is the size the pack stores. */
int x2_xglCdGetFileSize(const char *path) {
    ZfsFile *file;
    int size;

    file = xglCdOpenFile(path, x2_xglCdDummyCallback, &size);
    if (file == 0)
        return -1;
    zfs_close(file);
    return size;
}

/*
 * Reads length bytes of name (the whole file when length is 0 or less), starting offset
 * bytes into the file, into buffer. With CD_READ_ASYNC the read is queued behind an active
 * one or started, and the call returns at once. Returns 0 when queued, -1 when the file is
 * missing, CD_READ_BUSY while another read is active, or the file size otherwise: the
 * exact size for an asynchronous read that started, the size rounded up to sectors for a
 * finished synchronous read.
 *
 * A null notify selects the global callback. The offset counts whole sectors. The buffer is
 * written up to the next sector boundary, as the original did by reading whole sectors.
 *
 * CD_READ_NO_EXTRACT asked for a packed file as it was stored. The packs hold every file
 * expanded, so the bit has no effect: a caller that expands the data itself finds no packed
 * header and takes the data as it is (xglArxExtract). CD_READ_WHILE_BUSY, as the whole
 * mode, starts a synchronous read although the reader is not idle, as in the original.
 *
 * The events are those of the original: CD_EVENT_LOOKUP, CD_EVENT_SIZE with the size of the
 * read in whole sectors, the progress events and CD_EVENT_DONE. A synchronous read reports
 * its progress once, with all bytes read. The original repeated a failed disc read without
 * end. A failed read of a pack reports CD_EVENT_READ_ERROR once and returns -2.
 */
int x2_xglCdReadFilePart(const char *name, void *buffer, int mode, CdCompletionCallback *notify, int offset,
                         int length) {
    CdRequestPartial *request;
    ZfsFile *file;
    x2_s64 start;
    int asynchronous;
    int size_bytes;
    int read_bytes;
    int valid_bytes;
    int result;

    if (notify == CD_NOTIFY_CURRENT)
        notify = callback;
    asynchronous = mode & CD_READ_ASYNC;
    if (asynchronous != 0) {
        if (CD_READ_CONTROL->dispatch_state != CD_STATE_IDLE) {
            if (CD_READ_CONTROL->dispatch_state != CD_STATE_STREAM) {
                request = &CD_READ_CONTROL->requests[CD_READ_CONTROL->queue_tail];
                if (strlen(name) >= CD_REQUEST_NAME_BYTES)
                    zlog_write(log_channel(), ZLOG_ERROR, "queued file name is cut: %s", name);
                strncpy(request->name, name, CD_REQUEST_NAME_BYTES - 1);
                request->name[CD_REQUEST_NAME_BYTES - 1] = 0;
                request->buffer = buffer;
                request->offset = offset;
                request->length = length;
                request->completion_callback = notify;
                request->tag = xglCdReadTag;
                CD_READ_CONTROL->queue_tail = (CD_READ_CONTROL->queue_tail + 1) & CD_QUEUE_INDEX_MASK;
                return 0;
            }
        }
    }
    if (CD_READ_CONTROL->dispatch_state != CD_STATE_IDLE && mode != CD_READ_WHILE_BUSY)
        return CD_READ_BUSY;
    file = xglCdOpenFile(name, notify, &size_bytes);
    if (file == 0) {
        /* Detector hook: a read of a file that is not there. */
        x2_detect_file_missing(name);
        return -1;
    }
    start = (x2_s64)(offset >> CD_SECTOR_SHIFT) << CD_SECTOR_SHIFT;
    read_bytes = round_to_sector(length > 0 ? length : size_bytes);
    if (start == 0) {
        /* The buffer gets a new file: the pictures of a texture set it held go, and those of a texture set read
         * now come with it (x2_picture.h). */
        size_t name_length = strlen(LookupName);

        x2_picture_set_release_range(buffer, (size_t)read_bytes);
        x2_models_release_range(buffer, (size_t)read_bytes);
        x2_sb_ref_release_range(buffer, (size_t)read_bytes);
        if (name_length > 4 && strcmp(LookupName + name_length - 4, ".xtx") == 0)
            x2_picture_set_load(buffer, LookupName[0] == '\\' ? LookupName + 1 : LookupName);
    }
    /* The original read the sectors that followed on the disc when a read went past the end
     * of the file. Here the file ends the data and the rest of the read is cleared. */
    valid_bytes = read_bytes;
    if (start >= size_bytes || start < 0)
        valid_bytes = 0;
    else if (valid_bytes > size_bytes - start)
        valid_bytes = (int)(size_bytes - start);
    /* The bytes of a read from the file's start carry its path for the code that meets them later by
     * address (engine/zgs_loaded.h). */
    if (start == 0)
        zgs_loaded_note(buffer, (size_t)valid_bytes, LookupName[0] == '\\' ? LookupName + 1 : LookupName);
    notify(CD_EVENT_SIZE, read_bytes, xglCdReadTag);
    if (asynchronous != 0) {
        CD_READ_CONTROL->completion_callback = notify;
        CD_READ_CONTROL->callback_argument = xglCdReadTag;
        CD_READ_CONTROL->destination = buffer;
        CD_READ_CONTROL->sector_bytes = read_bytes;
        CD_READ_CONTROL->valid_bytes = valid_bytes;
        CD_READ_CONTROL->active_file = file;
        CD_READ_CONTROL->active_job = valid_bytes > 0 ? zfs_read_async(file, start, buffer, valid_bytes) : 0;
        CD_READ_CONTROL->dispatch_state = CD_STATE_ASYNC_READ;
        return size_bytes;
    }
    if (mode == CD_READ_WHILE_BUSY && CD_READ_CONTROL->dispatch_state != CD_STATE_IDLE) {
        /* The read in progress keeps its state. This one is complete when the call returns. */
        result = valid_bytes > 0 ? zfs_read(file, start, buffer, valid_bytes) : Z_OK;
        zfs_close(file);
        if (result != Z_OK) {
            zlog_write(log_channel(), ZLOG_ERROR, "read of %s failed with error %d", LookupName, result);
            notify(CD_EVENT_READ_ERROR, result, xglCdReadTag);
            return -2;
        }
        if (read_bytes > valid_bytes)
            memset((u8 *)buffer + valid_bytes, 0, (size_t)(read_bytes - valid_bytes));
        notify(CD_EVENT_PROGRESS, valid_bytes, xglCdReadTag);
        notify(CD_EVENT_DONE, 0, xglCdReadTag);
        return round_to_sector(size_bytes);
    }
    CD_READ_CONTROL->completion_callback = notify;
    CD_READ_CONTROL->callback_argument = xglCdReadTag;
    CD_READ_CONTROL->destination = buffer;
    CD_READ_CONTROL->sector_bytes = read_bytes;
    CD_READ_CONTROL->valid_bytes = valid_bytes;
    CD_READ_CONTROL->dispatch_state = CD_STATE_SYNC_READ;
    result = valid_bytes > 0 ? zfs_read(file, start, buffer, valid_bytes) : Z_OK;
    zfs_close(file);
    if (result != Z_OK) {
        zlog_write(log_channel(), ZLOG_ERROR, "read of %s failed with error %d", LookupName, result);
        notify(CD_EVENT_READ_ERROR, result, xglCdReadTag);
        CD_READ_CONTROL->dispatch_state = CD_STATE_IDLE;
        return -2;
    }
    clear_sector_tail();
    notify(CD_EVENT_PROGRESS, valid_bytes, xglCdReadTag);
    notify(CD_EVENT_DONE, 0, xglCdReadTag);
    CD_READ_CONTROL->dispatch_state = CD_STATE_IDLE;
    return round_to_sector(size_bytes);
}

int x2_xglCdReadFile(const char *name, void *buffer, int mode, CdCompletionCallback *notify) {
    return x2_xglCdReadFilePart(name, buffer, mode, notify, 0, -1);
}

/* Cancels the active read and empties the request queue. The cancelled read's callback gets
 * no further event. The original could stop the drive at once or after the transfer in
 * progress: both are the same here. */
void x2_xglCdReadCancel(int immediate) {
    (void)immediate;
    LW.queue_tail = LW.queue_cursor;
    abandon_active_read();
    LW.dispatch_state = CD_STATE_IDLE;
}

/* Gives the active read one step when the reader is not idle. Returns 1 when it did. */
int x2_xglCdServiceIfPending(void) {
    if (LW.dispatch_state == CD_STATE_IDLE)
        return 0;
    xglCdServiceRead();
    return 1;
}

/* Nonzero while the reader is not idle. */
signed char x2_xglCdGetServicePending(void) {
    return LW.dispatch_state;
}

/* Nonzero when the drive had finished its last transfer: when no asynchronous read is still
 * being read by the file system. */
int x2_xglCdSyncDone(void) {
    x2_s64 bytes_done;

    if (LW.active_job == 0)
        return 1;
    return zfs_job_poll(LW.active_job, &bytes_done) != 0;
}

/* ---- Streams ---- */

static CdStreamFile *stream_file(CdStreamParam *stream) {
    if (stream->descriptor < 0 || stream->descriptor >= CD_STREAM_HANDLES)
        return 0;
    return StreamFiles[stream->descriptor].file != 0 ? &StreamFiles[stream->descriptor] : 0;
}

/*
 * Opens path as the source of stream and puts the stream into the service list when it has
 * a ring buffer. Returns 0, or -1 when the path cannot be found.
 *
 * The original started the drive's streaming mode for the first disc stream. Here every
 * stream has its own file and position.
 */
int x2_xglCdStreamOpen(CdStreamParam *stream, const char *path) {
    CdStreamParam **slot;
    ZfsFile *file;
    int index;
    int size;
    int handle;

    LW.dispatch_state = CD_STATE_STREAM;
    file = xglCdOpenFile(path, x2_xglCdDummyCallback, &size);
    for (handle = 0; handle < CD_STREAM_HANDLES && StreamFiles[handle].file != 0; handle++) {
    }
    if (file != 0 && handle == CD_STREAM_HANDLES) {
        zlog_write(log_channel(), ZLOG_ERROR, "no free stream for %s", path);
        zfs_close(file);
        file = 0;
    }
    if (file == 0) {
        LW.dispatch_state = CD_STATE_IDLE;
        return -1;
    }
    StreamFiles[handle].file = file;
    stream->source = CD_SOURCE_DISC;
    stream->file_byte_count = size;
    stream->remaining = size;
    stream->block_size = CD_SECTOR_BYTES;
    stream->exhausted = 0;
    stream->sector_position = 0;
    stream->descriptor = handle;
    if (stream->ring.buffer != 0) {
        stream->ring.read_position = 0;
        stream->ring.write_position = 0;
        stream->alternate_ring.read_position = 0;
        stream->alternate_ring.write_position = 0;
        for (slot = xglCdStreamService.list, index = 0; index < CD_STREAM_LIST_SIZE; index++, slot++) {
            if (*slot == 0) {
                *slot = stream;
                break;
            }
        }
    }
    return 0;
}

/* Reads whole sectors from the stream's file at its position. Returns the bytes the file
 * gave and advances the sector position by them, rounded up. Past the end of the file the
 * buffer is cleared, where the original read what followed on the disc. */
static int StreamReadRingCoreSub(CdStreamParam *stream, unsigned char *buffer, int sectors) {
    CdStreamFile *source = stream_file(stream);
    x2_s64 position = (x2_s64)stream->sector_position << CD_SECTOR_SHIFT;
    int wanted = sectors << CD_SECTOR_SHIFT;
    int valid = wanted;

    if (source == 0 || sectors <= 0)
        return 0;
    if (position >= stream->file_byte_count)
        valid = 0;
    else if (valid > stream->file_byte_count - position)
        valid = (int)(stream->file_byte_count - position);
    if (valid > 0 && zfs_read(source->file, position, buffer, valid) != Z_OK) {
        zlog_write(log_channel(), ZLOG_ERROR, "stream read failed at sector %d", stream->sector_position);
        memset(buffer, 0, (size_t)wanted);
    } else if (valid < wanted) {
        memset(buffer + valid, 0, (size_t)(wanted - valid));
    }
    stream->sector_position += sectors;
    return wanted;
}

/* The sectors a stream can take in one step. */
int x2_xglCdStreamStat(CdStreamParam *stream) {
    (void)stream;
    return CD_STREAM_FILE_SECTORS;
}

/* Fills the stream ring from the file: up to the read position, wrapping once, limited by
 * the sectors of one step. At the end of the file the last block is zero-padded and the
 * stream marked exhausted. */
static void StreamReadRingCoreNormal(CdStreamParam *stream) {
    /* Sectors to read: [0] up to the first boundary, [1] after the wrap. */
    int sectors[2];
    int available;
    int bytes;
    int tail;
    int remaining;
    u8 *cursor;

    if (stream->remaining > 0) {
        if (stream->ring.write_position <= stream->ring.read_position) {
            sectors[1] = 0;
            sectors[0] = (stream->ring.read_position - stream->ring.write_position) / CD_SECTOR_BYTES;
        } else {
            sectors[0] = (stream->ring.capacity - stream->ring.write_position) / CD_SECTOR_BYTES;
            sectors[1] = stream->ring.read_position / CD_SECTOR_BYTES;
        }
        available = x2_xglCdStreamStat(stream);
        if (available < sectors[0]) {
            sectors[0] = available;
            sectors[1] = 0;
        } else if (available - sectors[0] < sectors[1]) {
            sectors[1] = available - sectors[0];
        }
        if (sectors[0] > 0) {
            cursor = stream->ring.buffer + stream->ring.write_position;
            bytes = StreamReadRingCoreSub(stream, cursor, sectors[0]);
            if (sectors[1] > 0) {
                cursor = stream->ring.buffer;
                bytes = StreamReadRingCoreSub(stream, cursor, sectors[1]);
            }
            remaining = stream->remaining - ((sectors[0] + sectors[1]) << CD_SECTOR_SHIFT);
            if (remaining <= 0) {
                int block_size = stream->block_size;

                stream->exhausted = 1;
                tail = bytes & (block_size - 1);
                remaining = 0;
                if (tail > 0) {
                    cursor += bytes;
                    while (tail < block_size) {
                        *cursor++ = 0;
                        tail++;
                    }
                }
            }
            stream->remaining = remaining;
            stream->ring.write_position =
                (stream->ring.write_position + ((sectors[0] + sectors[1]) << CD_SECTOR_SHIFT)) % stream->ring.capacity;
        }
    }
}

/* Like StreamReadRingCoreNormal for an interleaved stream: one sector at a time, each
 * routed to ring or alternate_ring by the next bit of the interleave map, a map sector
 * being read whenever the current one is used up. */
static void StreamReadRingCoreXss(CdStreamParam *stream) {
    StreamXssBuffer *xss;
    StreamRing *ring;
    int available;

    if (stream->remaining > 0) {
        xss = stream->xss;
        available = x2_xglCdStreamStat(stream);
        while (available > 0 && stream->remaining > 0) {
            if (xss->sectors <= 0) {
                StreamReadRingCoreSub(stream, xss->source, 1);
                xss->position = xss->source;
                xss->map_byte = 0;
                xss->bits_left = 0;
                xss->sectors = CD_STREAM_XSS_SECTORS;
            } else {
                if (xss->bits_left == 0) {
                    xss->map_byte = *xss->position;
                    xss->position += 1;
                    xss->bits_left = 8;
                }
                ring = ((xss->map_byte >> (8 - xss->bits_left)) & 1) == 0 ? &stream->ring : &stream->alternate_ring;
                if (ring->write_position == ring->read_position)
                    break;
                xss->bits_left--;
                xss->sectors--;
                StreamReadRingCoreSub(stream, ring->buffer + ring->write_position, 1);
                ring->write_position = (ring->write_position + CD_SECTOR_BYTES) % ring->capacity;
            }
            available--;
            stream->remaining -= CD_SECTOR_BYTES;
        }
        if (stream->remaining <= 0) {
            stream->remaining = 0;
            stream->exhausted = 1;
        }
    }
}

/* Refills a stream's rings: interleaved streams through the map, others directly. */
void x2_xglCdStreamReadRingCore(CdStreamParam *stream) {
    if (stream->xss != 0) {
        StreamReadRingCoreXss(stream);
        return;
    }
    StreamReadRingCoreNormal(stream);
}

/* Advances the ring's read position by bytes, rounded up to whole sectors, and refills the
 * ring until the stream ends or the ring is full. */
int x2_xglCdStreamReadRing(CdStreamParam *stream, int bytes) {
    int aligned;

    aligned = (bytes + CD_SECTOR_BYTES - 1) & -CD_SECTOR_BYTES;
    stream->ring.read_position = (stream->ring.read_position + aligned) % stream->ring.capacity;
    do {
        x2_xglCdStreamReadRingCore(stream);
    } while (stream->remaining != 0 && stream->ring.write_position != stream->ring.read_position);
    return 0;
}

/*
 * Reads byte_count bytes (in whole sectors, rounded down) into buffer, then zero-fills the
 * tail of the last partial block so the read ends on a block boundary. Returns the bytes
 * covered, padding included.
 */
int x2_xglCdStreamRead(CdStreamParam *stream, unsigned char *buffer, int byte_count) {
    int transferred;
    int remaining;
    int block_size;
    int tail;

    transferred = StreamReadRingCoreSub(stream, buffer, byte_count >> CD_SECTOR_SHIFT);
    remaining = stream->remaining - transferred;
    if (remaining <= 0) {
        remaining = 0;
        stream->exhausted = 1;
    }
    block_size = stream->block_size;
    tail = transferred & (block_size - 1);
    stream->remaining = remaining;
    if (tail > 0) {
        buffer = &buffer[transferred];
        transferred += block_size - tail;
        while (tail < block_size) {
            *buffer++ = 0;
            tail++;
        }
    }
    return transferred;
}

/* Moves a stream to a sector: clears the exhausted mark and sets what remains from there. */
int x2_xglCdStreamSeek(CdStreamParam *stream, int sector) {
    stream->exhausted = 0;
    stream->remaining = stream->file_byte_count - sector * CD_SECTOR_BYTES;
    stream->sector_position = sector;
    return 0;
}

/* Moves a stream to its first sector. */
void x2_xglCdStreamRewind(CdStreamParam *stream) {
    x2_xglCdStreamSeek(stream, 0);
}

/* Closes a stream and drops it from the service list. The reader goes idle when it was the
 * last stream of the list. */
int x2_xglCdStreamClose(CdStreamParam *stream) {
    CdStreamParam **slot = xglCdStreamService.list;
    CdStreamFile *source;
    int last = 1;
    int index;

    for (index = 0; index < CD_STREAM_LIST_SIZE; index++, slot++) {
        if (*slot == stream)
            *slot = 0;
        else if (*slot != 0)
            last = 0;
    }
    if (stream->descriptor == -1)
        return 0;
    source = stream_file(stream);
    if (source != 0) {
        zfs_close(source->file);
        source->file = 0;
    }
    stream->descriptor = -1;
    if (last)
        LW.dispatch_state = CD_STATE_IDLE;
    return 0;
}

/* Resets a stream record to idle: no file, no buffers. */
void x2_xglCdStreamParamInit(CdStreamParam *stream) {
    stream->alternate_ring.buffer = 0;
    stream->descriptor = -1;
    stream->exhausted = 0;
    stream->xss = 0;
    stream->ring.buffer = 0;
}

/*
 * Loaded a program module of the sound processor from the disc. The port has no such
 * processor and no modules, so the request is only logged. args was a list of arguments,
 * each ended by a zero byte, with one more zero byte at the end.
 */
int x2_xglCdSifLoadModule(const char *path, const char *args) {
    (void)args;
    zlog_write(log_channel(), ZLOG_DEBUG, "module %s is not loaded: the port has no modules", path);
    return 0;
}

/*
 * Makes overlay number overlay current, unless it already is. The original loaded the
 * program file OVnn.OVL from the disc over the overlay's address range, which it cleared
 * first.
 */
void x2_xglCdLoadOverlay(int overlay) {
    if (overlay != loaded_overlay) {
        loaded_overlay = overlay;
        x2_sb_ref_reset();
        x2_models_release_all();
        x2_overlay_load(overlay);
    }
}

/* Read the archive directories again, after a disc change. The packs need no directory in
 * the game's memory. What is left is to look again for the converted discs. */
void x2_xglCdArcCheck(void) {
    x2_files_refresh_discs();
}

/*
 * Resets the reader's state. The original also started the drive, mounted the hard disk
 * and read the archive directories. Overlay 2 counts as loaded, because it is part of the
 * program from the start.
 */
void x2_xglCdInitial(void) {
    LW.dual_layer_disc = 0;
    LW.power_off_pending = 0;
    LW.disk_state = CD_DISK_STATE_UNKNOWN;
    LW.disk_flags = 0;
    x2_xglCdReset();
    x2_sb_ref_reset();
    x2_models_release_all();
    loaded_overlay = OVERLAY_TITLE;
    x2_files_refresh_discs();
}
