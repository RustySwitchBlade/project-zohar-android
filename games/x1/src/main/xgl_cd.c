/* The game's file layer on the virtual file system: lookups, synchronous and queued reads
 * with their callbacks, streams with ring buffers, the clock, overlays and the disc checks.
 *
 * The original read a DVD, a development host or the hard disk. It walked the archive
 * directories it kept in memory, read whole 2048-byte sectors and expanded packed files in
 * place. Here a game path is a key of the mounted packs, which hold every file expanded.
 * The functions keep their return values, their sector-rounded sizes and their callback
 * events, because the rest of the game relies on them. */
#include "common.h"
#include "shared.h"
#include "main/xgl_cd.h"
#include "main/xgl_thread.h"
#include "engine/zgs_loaded.h"
#include "x1_files.h"
#include "x1_frame.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zrt.h"

#include <limits.h>

/* StrList holds a single global stream slot. The control thread's stream case,
 * xglCdStreamOpen and xglCdStreamClose walk it as a one-entry list. */
#define STR_LIST_LAST_INDEX 0

/* The reader's control block (the single LW instance). */
#define CD_READ_CONTROL (&LW)

/* Reads and sizes are counted in sectors of 2048 bytes, as on the disc (see also
 * xglCdStreamReadRing's own sector rounding later in this file). */
#define CD_SECTOR_BYTES 2048
#define CD_SECTOR_SHIFT 11

/* CdReadControl.dispatch_state: what the control thread is doing. */
#define CD_STATE_IDLE 0
#define CD_STATE_SYNC_READ 1
#define CD_STATE_ASYNC_READ 2
#define CD_STATE_STREAM 3

/* The request queue is a 32-entry ring. */
#define CD_QUEUE_SIZE 32
#define CD_QUEUE_MASK (CD_QUEUE_SIZE - 1)
#define CD_REQUEST_NAME_BYTES 0x70

/* Sectors a stream may take from its file in one turn of the control thread. The original
 * asked the drive how many sectors it had buffered, and used this fixed count for files on
 * the host and on the hard disk. */
#define CD_STREAM_FILE_SECTORS 32
#define CD_STREAM_XSS_SECTORS 0x4000
#define CD_STREAM_DEFAULT_SECTORS 64
#define CD_STREAM_DEFAULT_BLOCKS 16
/* Streams that can be open at once. The game opens one at a time. */
#define CD_STREAM_HANDLES 4
#define CD_CLOCK_READ_INTERVAL 10
#define CD_PATH_MAX 256

/* Calendar arithmetic of xglClockDayTime2UInt()/xglClockUInt2DayTime(). */
#define CLOCK_BASE_YEAR 2000
#define CLOCK_SECONDS_PER_MINUTE 60
#define CLOCK_SECONDS_PER_HOUR 3600
#define CLOCK_SECONDS_PER_DAY 86400
#define CLOCK_SECONDS_PER_COMMON_YEAR 31536000

/*
 * A queued request. xglCdReadFilePart stores its arguments here and queue_next hands them
 * back to it when the request's turn comes.
 */
typedef struct CdRequestPartial {
    void *buffer;
    int offset;
    int length;
    CdCompletionCallback *completion_callback;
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
    u8 disk_state;
    u8 disk_flags;
    signed char dispatch_state;
    u8 dual_layer_disc;
    u8 power_off_pending;
    u8 queue_cursor;
    u8 queue_tail;
    CdRequestPartial requests[CD_QUEUE_SIZE];
} CdReadControl;

/* An open stream's file and the position of its next sector. CdStreamParam.descriptor is
 * the index of one of these. */
typedef struct CdStreamFile {
    ZfsFile *file;
    x1_s64 position;
} CdStreamFile;

/* FileSelect reads the first pad record at +0x2a and +0x2c. */
typedef struct CdSelectPad {
    unsigned char unmodeled_00[0x28];
    unsigned short held;
    unsigned short pressed;
    unsigned short repeated;
    unsigned char unmodeled_2e[0x3a];
} CdSelectPad;

extern CdSelectPad x1_PadData;

static void StreamReadRingCoreNormal(CdStreamParam *stream);
static void StreamReadRingCoreXss(CdStreamParam *stream);

const char x1_fileSelectPathFormat[16] = "PATH:/%s";

/* Twelve month lengths followed by twelve cumulative month offsets. */
static unsigned short monthday[24] = {
    31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31, 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334,
};

static char listname_7[] = ".filelist";

const char x1_fileSelectUpArrowText[8] = "^";

const char x1_fileSelectCursorText[8] = ">";

const char x1_fileSelectParentText[8] = "..";

const char x1_fileSelectDownArrowText[8] = "v";

static CdCompletionCallback *callback;

static CdReadControl LW;

static signed char ReadClockInterval;

/* The last reading of the clock, kept between the readings that xglClockRead takes. */
static XglClock PresentTime;

static CdStreamParam *StrList;

static CdStreamFile StreamFiles[CD_STREAM_HANDLES];

static unsigned char loaded_overlay;

/* The name of the last lookup, with the separators the lookup used. */
static char LookupName[CD_PATH_MAX];

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x1.cd");
    return channel;
}

static int round_to_sector(int bytes) {
    return (bytes + CD_SECTOR_BYTES - 1) & -CD_SECTOR_BYTES;
}

/* The console's power button calls this. The original control thread then closed the hard
 * disk and switched the console off. The port only records the request. */
void x1_xglCdPowerOffCB(void) {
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
    CD_READ_CONTROL->dispatch_state = CD_STATE_IDLE;
    if (CD_READ_CONTROL->queue_tail == CD_READ_CONTROL->queue_cursor)
        return 1;
    CdRequestPartial *request = &CD_READ_CONTROL->requests[CD_READ_CONTROL->queue_cursor];
    x1_xglCdReadFilePart(request->name, request->buffer, 1, request->completion_callback, request->offset,
                         request->length);
    CD_READ_CONTROL->queue_cursor = (CD_READ_CONTROL->queue_cursor + 1) & CD_QUEUE_MASK;
    return 0;
}

/*
 * Reports the finished request to the completion callback, then starts the
 * next queued request. Returns 1 when the queue is empty.
 */
static int queue_next(void) {
    CD_READ_CONTROL->completion_callback(CD_EVENT_DONE,
                                         (CD_READ_CONTROL->queue_tail - CD_READ_CONTROL->queue_cursor) & CD_QUEUE_MASK);
    return queue_start_next();
}

/*
 * Control thread loop: services the active read according to dispatch_state and refills
 * the open stream. It yields once per pass and never waits for a read: an asynchronous
 * read runs on the file system's workers and is only polled here.
 */
void x1_xglCdControlThread(void *argument) {
    (void)argument;
    for (;;) {
        x1_s64 bytes_done;
        int status;

        x1_xglYield();
        /* The reads advance once per logic frame, as the game's loads expect. */
        if (!x1_xglStepRoundTick())
            continue;
        if (ReadClockInterval > 0)
            ReadClockInterval--;

        switch (CD_READ_CONTROL->dispatch_state) {
        case CD_STATE_ASYNC_READ: {
            /* In interactive sessions (non-step mode), drain multiple completed/small queued
             * reads within a 3 ms per-tick budget in strict FIFO order so multi-file queues
             * do not waste a full 33 ms logic frame per file. In --step mode or unit tests
             * without a session, complete at most one read per tick for exact determinism. */
            const int drain_multi = (zrt_clock_mode() != ZRT_CLOCK_STEP && x1_frame_session() != 0);
            const uint64_t deadline = drain_multi ? zp_time_ns() + 3000000ull : 0;
            int completed = 0;

            for (;;) {
                ZfsJob *polled_job = CD_READ_CONTROL->active_job;
                ZfsFile *polled_file = CD_READ_CONTROL->active_file;

                /* The progress is reported before the read is tested for its end, so a read
                 * that is already complete still reports once. */
                bytes_done = CD_READ_CONTROL->valid_bytes;
                status = 1;
                if (polled_job != 0) {
                    status = zfs_job_poll(polled_job, &bytes_done);
                    if (status == 0 && drain_multi && completed > 0 && CD_READ_CONTROL->valid_bytes <= 256 * 1024 &&
                        zp_time_ns() < deadline) {
                        zfs_job_wait(polled_job);
                        status = zfs_job_poll(polled_job, &bytes_done);
                    }
                }
                CD_READ_CONTROL->completion_callback(CD_EVENT_PROGRESS_ASYNC, (int)bytes_done);
                /* The callback may have cancelled or replaced the active read. */
                if (CD_READ_CONTROL->dispatch_state != CD_STATE_ASYNC_READ ||
                    CD_READ_CONTROL->active_job != polled_job || CD_READ_CONTROL->active_file != polled_file ||
                    status == 0)
                    break;
                abandon_active_read();
                if (status < 0) {
                    /* The original had no failure here: the drive retried without end. A pack
                     * that cannot be read is reported and the queue goes on. */
                    zlog_write(log_channel(), ZLOG_ERROR, "asynchronous read failed with error %d", status);
                    memset(CD_READ_CONTROL->destination, 0, (size_t)CD_READ_CONTROL->sector_bytes);
                    CD_READ_CONTROL->completion_callback(CD_EVENT_READ_ERROR, status);
                    queue_start_next();
                } else {
                    clear_sector_tail();
                    queue_next();
                }
                completed++;
                if (!drain_multi || completed >= CD_QUEUE_SIZE ||
                    CD_READ_CONTROL->dispatch_state != CD_STATE_ASYNC_READ || zp_time_ns() >= deadline)
                    break;
            }
            continue;
        }
        /* Refill each registered stream. */
        case CD_STATE_STREAM: {
            CdStreamParam **stream_cursor;
            int stream_index;
            for (stream_cursor = &StrList, stream_index = 0; stream_index <= STR_LIST_LAST_INDEX;
                 stream_index++, stream_cursor++) {
                if (*stream_cursor != 0)
                    x1_xglCdStreamReadRingCore(*stream_cursor);
            }
            break;
        }
        case CD_STATE_IDLE:
        case CD_STATE_SYNC_READ: break;
        default: CD_READ_CONTROL->dispatch_state = CD_STATE_IDLE;
        }
    }
}

/*
 * Fills clock from the host's local date and time. The host is asked again once every
 * CD_CLOCK_READ_INTERVAL turns of the control thread, as the original asked its clock
 * chip. That chip gave binary-coded decimal digits and a year counted from 2000, which
 * the original converted: the fields of clock are plain numbers with the full year.
 */
void x1_xglClockRead(XglClock *clock) {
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
 * Converts a calendar record to the number of seconds elapsed since
 * 2000-01-01 00:00:00.  monthday[12..23] holds the cumulative day offset of
 * each month. The leap day of the current year counts from March onwards,
 * and ((year - 1997) >> 2) counts the leap days of the whole years before it.
 */
unsigned int x1_xglClockDayTime2UInt(XglClock *clock_time) {
    unsigned int seconds;
    unsigned int year;
    unsigned char month;

    month = clock_time->month;
    seconds = (monthday[month + 11] + clock_time->day - 1) * CLOCK_SECONDS_PER_DAY +
              clock_time->hour * CLOCK_SECONDS_PER_HOUR + clock_time->minute * CLOCK_SECONDS_PER_MINUTE +
              clock_time->second;
    year = clock_time->year;
    if (((year - CLOCK_BASE_YEAR) & 3) == 0 && month >= 3) {
        seconds += CLOCK_SECONDS_PER_DAY;
    }
    return seconds +
           ((year - CLOCK_BASE_YEAR) * CLOCK_SECONDS_PER_COMMON_YEAR + ((year - 1997) >> 2) * CLOCK_SECONDS_PER_DAY);
}

/* Splits elapsed seconds since 2000-01-01 00:00:00 into clock_time's date and time. */
void x1_xglClockUInt2DayTime(XglClock *clock_time, unsigned int elapsed) {
    XglClock *clock;
    unsigned int year_length = 366;
    unsigned int year = 0;
    unsigned int common_year_length = 365;
    unsigned int leap_year_length = 366;
    unsigned int days;
    unsigned int remainder;
    unsigned int month;
    unsigned int month_length;

    clock = clock_time;
    days = elapsed / CLOCK_SECONDS_PER_DAY;
    remainder = elapsed % CLOCK_SECONDS_PER_DAY;
    clock->hour = remainder / CLOCK_SECONDS_PER_HOUR;
    remainder -= clock->hour * CLOCK_SECONDS_PER_HOUR;
    clock->minute = remainder / CLOCK_SECONDS_PER_MINUTE;
    remainder -= clock->minute * CLOCK_SECONDS_PER_MINUTE;
    clock->second = remainder;

    while (days >= year_length) {
        year += 1;
        days -= year_length;
        year_length = (year & 3) == 0 ? leap_year_length : common_year_length;
    }
    clock->year = year + CLOCK_BASE_YEAR;

    for (month = 0;; month += 1) {
        month_length = monthday[month];
        if (month == 1 && (clock->year & 3) == 0)
            month_length += 1;
        if (days < month_length)
            break;
        days -= month_length;
    }
    clock->month = month + 1;
    clock->day = days + 1;
}

/*
 * Reports the disc in the drive. The original returned a CD_CHECK_* code while no usable
 * disc was ready, 0 without a disc, or the CD_DISC_FLAG_* bits of the archives it found.
 * The packs hold the data of every disc, so the answer is always the dual-layer disc and
 * the tray never opens.
 */
int x1_xglCdDiskCheck(void) {
    CD_READ_CONTROL->disk_state = 1;
    CD_READ_CONTROL->disk_flags = CD_DISC_FLAGS_DUAL_LAYER;
    return CD_READ_CONTROL->disk_flags;
}

static void xglCdDefaultCallback(int event, int value) {
    (void)event;
    (void)value;
}

static void xglCdDummyCallback(int event, int value) {
    (void)event;
    (void)value;
}

/* A completion callback that does nothing, for callers that want no events. */
void x1_xglCdNoCallback(int event, int value) {
    (void)event;
    (void)value;
}

void x1_xglCdReset(void) {
    CdReadControl *control = CD_READ_CONTROL;

    abandon_active_read();
    callback = xglCdDefaultCallback;
    control->queue_cursor = 0;
    control->queue_tail = 0;
    control->dispatch_state = 0;
    StrList = 0;
}

/*
 * Sets the global callback, which reads use when they name none, and returns the previous
 * one. Null selects the built-in callback that does nothing.
 *
 * The original took the address as an integer and also gave meaning to the values 1 (a
 * second built-in callback that does nothing) and -1 (change nothing). No caller passes
 * those. x1_xglCdNoCallback stands for the first, x1_xglCdGetCallback for the second.
 */
CdCompletionCallback *x1_xglCdSetCallback(CdCompletionCallback *new_callback) {
    CdCompletionCallback *old_callback = callback;

    callback = new_callback != 0 ? new_callback : xglCdDefaultCallback;
    return old_callback;
}

CdCompletionCallback *x1_xglCdGetCallback(void) {
    return callback;
}

/* The name of the last lookup. A callback reads it on CD_EVENT_LOOKUP, where the original
 * passed the address of the name as the event's value. */
const char *x1_xglCdLookupName(void) {
    return LookupName;
}

/*
 * Resolves name to a file of the virtual file system and stores its size. Returns null
 * when the file does not exist.
 *
 * The original changed every '/' of a name into '\' unless the name began with '\', and
 * then compared it with the archive directory byte by byte, so the case must match. Both
 * rules stay. It changed the caller's string in place. Here the caller's string is left
 * alone and the lookup works on a copy. A name that begins with '\' named a file of the
 * development host: the rest of it is looked up as it is.
 */
static ZfsFile *xglCdOpenFile(const char *name, CdCompletionCallback *notify, int *size_bytes) {
    ZfsSystem *files = x1_files_system();
    ZfsFile *file;
    const char *key = LookupName;
    x1_s64 size;
    size_t length = strlen(name);
    size_t index;

    if (length >= CD_PATH_MAX) {
        zlog_write(log_channel(), ZLOG_WARN, "file name of %u bytes is too long", (unsigned int)length);
        LookupName[0] = 0;
        notify(CD_EVENT_LOOKUP, 0);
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
    notify(CD_EVENT_LOOKUP, 0);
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
 * Fills file_position for path without reading. Returns 0, or -1 when the file does not
 * exist. The record described a place on the disc. Here it carries the sizes, the disc as
 * the source and no packing.
 */
int x1_xglCdGetFileData(const char *path, CdFilePosition *file_position) {
    ZfsFile *file;
    int size;

    file = xglCdOpenFile(path, xglCdDummyCallback, &size);
    if (file == 0)
        return -1;
    zfs_close(file);
    memset(file_position, 0, sizeof(*file_position));
    file_position->source = CD_SOURCE_DISC;
    file_position->stored_bytes = size;
    file_position->size_bytes = size;
    file_position->descriptor = -1;
    return 0;
}

/* Returns the size of path in bytes, or -1 when it cannot be found. For a file that was
 * packed on the disc this was the expanded size, which is the size the pack stores. */
int x1_xglCdGetFileSize(const char *path) {
    ZfsFile *file;
    int size;

    file = xglCdOpenFile(path, xglCdDummyCallback, &size);
    if (file == 0)
        return -1;
    zfs_close(file);
    return size;
}

/*
 * Reads length bytes of name, starting offset bytes into the file, into
 * buffer. Bit 0 of mode makes the read asynchronous: while another read is
 * active, asynchronous requests are queued. Returns 0 when queued, a negative
 * value when the read cannot start, or the file size otherwise: the exact size for an
 * asynchronous read that started, the size rounded up to sectors for a finished
 * synchronous read.
 *
 * A null notify selects the global callback. The offset counts whole sectors, and a
 * length of 0 or less reads to the end of the file. The buffer is written up to the next
 * sector boundary, as the original did by reading whole sectors.
 *
 * Bit 1 of mode asked for a packed file as it was stored, without expanding it. The packs
 * hold every file expanded, so this bit has no effect: the read delivers the expanded
 * data. A caller that expands the data itself finds no packed header and must take the
 * data as it is.
 *
 * The events are those of the original: CD_EVENT_LOOKUP, CD_EVENT_SIZE with the size of
 * the read in whole sectors, the progress events and CD_EVENT_DONE. A synchronous read
 * reports its progress once, with all bytes read, where the original reported it as often
 * as it could poll the drive. The original repeated a failed disc read without end. A
 * failed read of a pack reports CD_EVENT_READ_ERROR once and returns -2.
 */
int x1_xglCdReadFilePart(const char *name, void *buffer, int mode, CdCompletionCallback *notify, int offset,
                         int length) {
    CdRequestPartial *request;
    ZfsFile *file;
    x1_s64 start;
    int asynchronous;
    int size_bytes;
    int read_bytes;
    int valid_bytes;
    int result;

    if (notify == 0)
        notify = callback;
    asynchronous = mode & 1;
    if (asynchronous != 0) {
        if (CD_READ_CONTROL->dispatch_state != CD_STATE_IDLE) {
            if (CD_READ_CONTROL->dispatch_state != CD_STATE_STREAM) {
                request = &CD_READ_CONTROL->requests[CD_READ_CONTROL->queue_tail];
                strncpy(request->name, name, CD_REQUEST_NAME_BYTES - 1);
                request->name[CD_REQUEST_NAME_BYTES - 1] = 0;
                request->buffer = buffer;
                request->offset = offset;
                request->length = length;
                request->completion_callback = notify;
                CD_READ_CONTROL->queue_tail = (CD_READ_CONTROL->queue_tail + 1) & CD_QUEUE_MASK;
                return 0;
            }
        }
    }
    if (CD_READ_CONTROL->dispatch_state != CD_STATE_IDLE)
        return -3;
    file = xglCdOpenFile(name, notify, &size_bytes);
    if (file == 0)
        return -1;
    start = (x1_s64)(offset >> CD_SECTOR_SHIFT) << CD_SECTOR_SHIFT;
    read_bytes = round_to_sector(length > 0 ? length : size_bytes);
    /* The original read the sectors that followed on the disc when a read went past the
     * end of the file. Here the file ends the data and the rest of the read is cleared. */
    valid_bytes = read_bytes;
    if (start >= size_bytes || start < 0)
        valid_bytes = 0;
    else if (valid_bytes > size_bytes - start)
        valid_bytes = (int)(size_bytes - start);
    /* The bytes of a read from the file's start carry its path for the code that meets them later by
     * address (engine/zgs_loaded.h). */
    if (start == 0)
        zgs_loaded_note(buffer, (size_t)valid_bytes, LookupName[0] == '\\' ? LookupName + 1 : LookupName);
    notify(CD_EVENT_SIZE, read_bytes);
    CD_READ_CONTROL->completion_callback = notify;
    CD_READ_CONTROL->destination = buffer;
    CD_READ_CONTROL->sector_bytes = read_bytes;
    CD_READ_CONTROL->valid_bytes = valid_bytes;
    if (asynchronous != 0) {
        CD_READ_CONTROL->active_file = file;
        CD_READ_CONTROL->active_job = valid_bytes > 0 ? zfs_read_async(file, start, buffer, valid_bytes) : 0;
        CD_READ_CONTROL->dispatch_state = CD_STATE_ASYNC_READ;
        return size_bytes;
    }
    CD_READ_CONTROL->dispatch_state = CD_STATE_SYNC_READ;
    result = valid_bytes > 0 ? zfs_read(file, start, buffer, valid_bytes) : Z_OK;
    zfs_close(file);
    if (result != Z_OK) {
        zlog_write(log_channel(), ZLOG_ERROR, "read of %s failed with error %d", LookupName, result);
        notify(CD_EVENT_READ_ERROR, result);
        CD_READ_CONTROL->dispatch_state = CD_STATE_IDLE;
        return -2;
    }
    clear_sector_tail();
    notify(CD_EVENT_PROGRESS, valid_bytes);
    notify(CD_EVENT_DONE, 0);
    CD_READ_CONTROL->dispatch_state = CD_STATE_IDLE;
    return round_to_sector(size_bytes);
}

/*
 * Reads a whole file. notify selects the callback: 0 the global callback, 1 and 2 the two
 * built-in callbacks that do nothing. The original took any other value as the address of
 * a callback. An address does not fit this parameter, so a caller with its own callback
 * uses x1_xglCdReadFileCallback.
 */
int x1_xglCdReadFile(const char *name, void *buffer, int mode, int notify) {
    CdCompletionCallback *selected = 0;

    switch (notify) {
    case 0: break;
    case 1: selected = xglCdDummyCallback; break;
    case 2: selected = xglCdDefaultCallback; break;
    default:
        zlog_write(log_channel(), ZLOG_ERROR, "callback selector %d of the read of %s is not a selector", notify, name);
        break;
    }
    return x1_xglCdReadFilePart(name, buffer, mode, selected, 0, -1);
}

/* Reads a whole file and reports to notify. Null selects the global callback. */
int x1_xglCdReadFileCallback(const char *name, void *buffer, int mode, CdCompletionCallback *notify) {
    return x1_xglCdReadFilePart(name, buffer, mode, notify, 0, -1);
}

/* Cancels the active read and empties the request queue. The cancelled read's callback
 * gets no further event. */
void x1_xglCdReadCancel(void) {
    LW.queue_tail = LW.queue_cursor;
    abandon_active_read();
    LW.dispatch_state = CD_STATE_IDLE;
}

int x1_xglCdSync(void) {
    return LW.dispatch_state != CD_STATE_IDLE;
}

int x1_xglCdReading(void) {
    return LW.dispatch_state == CD_STATE_ASYNC_READ || LW.dispatch_state == CD_STATE_SYNC_READ;
}

/*
 * Opens path as the source of stream. The stream is registered in StrList when it has a
 * ring buffer. Returns 0, or -1 when the path cannot be found.
 *
 * The original started the drive's streaming mode with a buffer in the sound processor's
 * memory. iop_buffer stays in the record and is not used.
 */
int x1_xglCdStreamOpen(CdStreamParam *stream, const char *path) {
    CdStreamParam **slot;
    ZfsFile *file;
    int size;
    int handle;
    int index;

    /* A stream takes the reader over. A read that was in progress is dropped. */
    abandon_active_read();
    LW.dispatch_state = CD_STATE_STREAM;
    file = xglCdOpenFile(path, xglCdDummyCallback, &size);
    for (handle = 0; handle < CD_STREAM_HANDLES; handle++) {
        if (StreamFiles[handle].file == 0)
            break;
    }
    if (file != 0 && handle == CD_STREAM_HANDLES) {
        zlog_write(log_channel(), ZLOG_ERROR, "too many open streams, cannot open %s", path);
        zfs_close(file);
        file = 0;
    }
    if (file == 0) {
        LW.dispatch_state = CD_STATE_IDLE;
        return -1;
    }
    StreamFiles[handle].file = file;
    StreamFiles[handle].position = 0;
    stream->mode = CD_SOURCE_DISC;
    stream->file_byte_count = size;
    stream->descriptor = handle;
    stream->remaining = stream->file_byte_count;
    stream->ring_size = CD_SECTOR_BYTES;
    stream->state = 0;
    if (stream->ring.buffer != 0) {
        stream->ring.read_position = 0;
        stream->ring.write_position = 0;
        for (slot = &StrList, index = 0; index <= STR_LIST_LAST_INDEX; index++, slot++) {
            if (*slot == 0) {
                *slot = stream;
                break;
            }
        }
    }
    return 0;
}

/*
 * Reads sectors whole sectors at the stream's position into buffer and advances the
 * position. Returns the byte count, which is always that of the sectors asked for, as
 * the drive's streaming read returned it. Past the end of the file the sectors are zero.
 */
static int StreamReadRingCoreSub(CdStreamParam *stream, void *buffer, int sectors) {
    CdStreamFile *source;
    x1_s64 size;
    x1_s64 available;
    int bytes = sectors << CD_SECTOR_SHIFT;
    int valid;

    if (sectors <= 0)
        return 0;
    if (stream->descriptor < 0 || stream->descriptor >= CD_STREAM_HANDLES ||
        StreamFiles[stream->descriptor].file == 0) {
        memset(buffer, 0, (size_t)bytes);
        return bytes;
    }
    source = &StreamFiles[stream->descriptor];
    size = zfs_size(source->file);
    available = size > source->position ? size - source->position : 0;
    valid = available < bytes ? (int)available : bytes;
    if (valid > 0 && zfs_read(source->file, source->position, buffer, valid) != Z_OK) {
        zlog_write(log_channel(), ZLOG_ERROR, "stream read failed at byte %lld", (long long)source->position);
        valid = 0;
    }
    if (valid < bytes)
        memset((u8 *)buffer + valid, 0, (size_t)(bytes - valid));
    source->position += bytes;
    return bytes;
}

/*
 * Copies up to bytes of stream data into buffer, in whole sectors. Bytes up to
 * the next ring_size boundary are zero-filled. Returns the byte count,
 * including that padding.
 */
int x1_xglCdStreamRead(CdStreamParam *stream, unsigned char *buffer, int bytes) {
    int bytes_read;
    int remaining;
    int pad;

    /* bytes is a byte count. StreamReadRingCoreSub takes a sector count. */
    bytes_read = StreamReadRingCoreSub(stream, buffer, bytes >> CD_SECTOR_SHIFT);
    remaining = stream->remaining - bytes_read;
    if (remaining <= 0) {
        remaining = 0;
        stream->state = 1;
    }
    /* ring_size is a power of two. pad is the read's own tail within the ring,
     * zero-filled below and folded into the returned byte count. Whole sectors leave
     * no tail. */
    pad = bytes_read & (stream->ring_size - 1);
    stream->remaining = remaining;
    if (pad > 0) {
        buffer += bytes_read;
        bytes_read += pad;
        do {
            pad--;
            *buffer++ = 0;
        } while (pad > 0);
    }
    return bytes_read;
}

/*
 * Moves stream data from the source into the ring buffer, up to the wrap
 * point. When the stream ends inside a sector, the rest of that ring block is
 * zero-filled.
 */
static void StreamReadRingCoreNormal(CdStreamParam *stream) {
    /* Sectors to read: [0] up to the first boundary, [1] after the wrap. */
    int sectors[2];
    int available;
    int bytes;
    int end_offset;
    int padding;
    int remaining;

    u8 *x1_cursor;
    u8 *end;

    if (stream->remaining > 0) {
        if (stream->ring.write_position <= stream->ring.read_position) {
            sectors[1] = 0;
            sectors[0] = (stream->ring.read_position - stream->ring.write_position) / CD_SECTOR_BYTES;
        } else {
            sectors[0] = (stream->ring.capacity - stream->ring.write_position) / CD_SECTOR_BYTES;
            sectors[1] = stream->ring.read_position / CD_SECTOR_BYTES;
        }
        available = CD_STREAM_FILE_SECTORS;
        /* Clamp the sector counts to what the source delivers in one turn. */
        if (available < sectors[0]) {
            sectors[0] = available;
            sectors[1] = 0;
        } else if (available - sectors[0] < sectors[1]) {
            sectors[1] = available - sectors[0];
        }
        if (sectors[0] > 0) {
            x1_cursor = stream->ring.buffer + stream->ring.write_position;
            bytes = StreamReadRingCoreSub(stream, x1_cursor, sectors[0]);
            if (sectors[1] > 0) {
                x1_cursor = stream->ring.buffer;
                bytes = StreamReadRingCoreSub(stream, x1_cursor, sectors[1]);
            }
            remaining = stream->remaining - ((sectors[0] + sectors[1]) << CD_SECTOR_SHIFT);
            if (remaining <= 0) {
                end = x1_cursor + bytes;
                stream->state = 1;
                end_offset = (end - stream->ring.buffer) & (stream->ring_size - 1);
                remaining = 0;
                if (end_offset > 0) {
                    padding = stream->ring_size - end_offset;
                    x1_cursor = end;
                    if (padding > 0) {
                        do {
                            padding--;
                            *x1_cursor++ = 0;
                        } while (padding > 0);
                    }
                }
            }
            stream->remaining = remaining;
            stream->ring.write_position =
                (stream->ring.write_position + ((sectors[0] + sectors[1]) << CD_SECTOR_SHIFT)) % stream->ring.capacity;
        }
    }
}

/*
 * Moves XSS stream data into the main or alternate ring one sector at a time.
 * Each bit of the source flag bytes selects which ring receives the next sector.
 */
static void StreamReadRingCoreXss(CdStreamParam *stream) {
    StreamXssBuffer *xss;
    StreamRing *ring;
    int available;

    if (stream->remaining > 0) {
        available = CD_STREAM_FILE_SECTORS;
        xss = stream->xss;
        while (available > 0 && stream->remaining > 0) {
            if (xss->sectors <= 0) {
                StreamReadRingCoreSub(stream, xss->source, 1);
                xss->position = xss->source;
                xss->value = 0;
                xss->mode = 0;
                xss->sectors = CD_STREAM_XSS_SECTORS;
            } else {
                if (xss->mode == 0) {
                    xss->value = *xss->position;
                    xss->position += 1;
                    xss->mode = 8;
                }
                ring = ((xss->value >> (8 - xss->mode)) & 1) == 0 ? &stream->ring : &stream->alternate_ring;
                if (ring->write_position == ring->read_position)
                    break;
                xss->mode--;
                xss->sectors--;
                StreamReadRingCoreSub(stream, ring->buffer + ring->write_position, 1);
                ring->write_position = (ring->write_position + CD_SECTOR_BYTES) % ring->capacity;
            }
            available--;
            stream->remaining -= CD_SECTOR_BYTES;
        }
        if (stream->remaining <= 0) {
            stream->remaining = 0;
            stream->state = 1;
        }
    }
}

void x1_xglCdStreamReadRingCore(CdStreamParam *stream) {
    if (stream->xss)
        StreamReadRingCoreXss(stream);
    else
        StreamReadRingCoreNormal(stream);
}

/*
 * Advances the ring read position by bytes, rounded up to whole sectors, and
 * refills the ring until the stream ends or the ring is full.
 */
int x1_xglCdStreamReadRing(CdStreamParam *stream, int bytes) {
    int aligned;

    /* A stream without a ring has nothing to fill. The sound module gives its stream the
     * ring in xglSoundInitial, and a stream opened before that had a ring of 0 bytes, by
     * which the original divided. */
    if (stream->ring.buffer == 0 || stream->ring.capacity <= 0)
        return 0;
    aligned = (bytes + CD_SECTOR_BYTES - 1) & -CD_SECTOR_BYTES;
    stream->ring.read_position = (stream->ring.read_position + aligned) % stream->ring.capacity;
    do {
        x1_xglCdStreamReadRingCore(stream);
    } while (stream->remaining != 0 && stream->ring.write_position != stream->ring.read_position);
    return 0;
}

/* Starts the stream again from the beginning of its file. */
int x1_xglCdStreamRewind(CdStreamParam *stream) {
    stream->state = 0;
    stream->remaining = stream->file_byte_count;
    if (stream->descriptor >= 0 && stream->descriptor < CD_STREAM_HANDLES)
        StreamFiles[stream->descriptor].position = 0;
    return 0;
}

/*
 * Removes stream from StrList and closes its file.
 */
int x1_xglCdStreamClose(CdStreamParam *stream) {
    CdStreamParam **slot;
    int index;

    slot = &StrList;
    for (index = 0; index < 1; ++index, ++slot) {
        if (*slot == stream) {
            *slot = 0;
            break;
        }
    }

    if (stream->descriptor == -1)
        return 0;

    if (stream->descriptor >= 0 && stream->descriptor < CD_STREAM_HANDLES) {
        zfs_close(StreamFiles[stream->descriptor].file);
        StreamFiles[stream->descriptor].file = 0;
    }
    stream->descriptor = -1;
    LW.dispatch_state = CD_STATE_IDLE;
    return 0;
}

void x1_xglCdStreamParamInit(CdStreamParam *param) {
    param->sector_count = CD_STREAM_DEFAULT_SECTORS;
    param->block_count = CD_STREAM_DEFAULT_BLOCKS;
    param->descriptor = -1;
    param->iop_buffer = 0;
    param->state = 0;
    param->xss = 0;
    param->ring.buffer = 0;
}

/*
 * Reloads the file list for the directory of select from its .filelist file.
 * Each newline in the file becomes a NUL terminator, so the list holds one
 * entry per string. The original read the file from the development host. Here it
 * is a file of the virtual file system, named as the file layer names every file, and the
 * list stays empty without it.
 */
static void FileSelectListReload(CdFileSelect *select) {
    char path[CD_PATH_MAX];
    unsigned int index;
    char *list;
    char *line;
    ZfsFile *file;
    int file_size;
    x1_s64 size;
    unsigned char character;

    list = select->list;
    for (index = 0; index < select->list_size; index++)
        *list++ = 0;
    if (select->list_size == 0)
        return;
    snprintf(path, sizeof(path), "%s%s", select->directory, listname_7);
    file = xglCdOpenFile(path, xglCdDummyCallback, &file_size);
    if (file != 0) {
        size = file_size;
        if (size > select->list_size - 1)
            size = select->list_size - 1;
        if (size > 0 && zfs_read(file, 0, select->list, size) != Z_OK)
            select->list[0] = 0;
        zfs_close(file);
    }
    line = select->list;
    character = *line;
    if (character != 0) {
        do {
            if (character == '\n')
                *line = 0;
            line++;
            character = *line;
        } while (character != 0);
    }
}

/*
 * Advances the file selector state machine. State 0 loads the list, state 1
 * builds the prefix for the current path and counts the entries under it, and
 * state 3 steps back to the parent directory.
 */
static void FileSelectSub(CdFileSelect *select) {
    char prefix[CD_PATH_MAX];
    char *src;
    char *dst;
    char *name;
    char *probe;
    char *part;
    char *x1_cursor;
    char *last;
    char first;
    int prefix_start;
    unsigned char character;
    char expected;
    int mismatch;

    switch (select->state) {
    case 0:
    default:
        FileSelectListReload(select);
        select->path[0] = 0;
        select->list_index = 0;
        select->list_position = select->list;
        select->entry_count = 1;
        select->first_row = 0;
        select->state = 1;
    case 1:
        /* Build the prefix of the current path, then find the first list entry under it. */
        src = select->path;
        dst = prefix;
        character = *src;
        if (*src == 0) {
            prefix[0] = '.';
            prefix[1] = ':';
            prefix[2] = 0;
        } else {
            do {
                *dst++ = character;
                src++;
                character = *src;
            } while (*src != 0);
            *dst = 0;
            dst[-1] = ':';
        }
        name = select->list;
        prefix_start = 0;
        while (*name != 0) {
            first = *name;
            if (first == '.')
                name += 2;
            mismatch = 0;
            part = prefix + prefix_start;
            if (*part != 0) {
                if (*name != 0 && *name == *part) {
                    for (;;) {
                        name++;
                        expected = *++part;
                        if (expected == 0)
                            break;
                        if (*name == 0 || *name != expected) {
                            mismatch = 1;
                            break;
                        }
                    }
                } else {
                    mismatch = 1;
                }
            }
            if (!mismatch) {
                do {
                    select->list_position = name + 1;
                } while (0);
                break;
            }
            {
                unsigned char character;

                while ((character = *name++) != 0) {
                    do {
                        character = *name++;
                    } while (character != 0);
                }
            }
        }
        probe = select->list_position;
        select->entry_count = 0;
        if (select->path[0] != 0)
            select->entry_count = 1;
        if (*probe != 0) {
            unsigned char character;

            probe++;
            for (;;) {
                character = *probe++;
                if (character != 0)
                    continue;
                select->entry_count++;
                character = *probe;
                if (character == 0)
                    break;
            }
        }
        select->state = 2;
        break;
    case 2: return;
    case 3:
        last = select->path;
        for (x1_cursor = last; *x1_cursor != 0; x1_cursor++) {
            if (*x1_cursor == '/') {
                if (x1_cursor[1] == 0) {
                    *last = 0;
                    break;
                }
                last = x1_cursor + 1;
            }
        }
        *last = 0;
        select->state = 1;
        break;
    }
}

/*
 * Runs one frame of the file selector: applies pad input to the cursor and
 * visible rows, and draws the entries. Returns 2 when Cross is pressed.
 */
int x1_xglCdFileSelect(CdFileSelect *select) {
    int index;
    int skipped;
    int end_row;
    int rows;
    int count;
    int x;
    int y;
    unsigned char *list;
    char *last;
    char *path;
    char *tail;
    unsigned char *entry;

    FileSelectSub(select);
    if ((x1_PadData.pressed & PAD_CROSS) != 0)
        return 2;
    if (x1_PadData.repeated & PAD_UP)
        select->x1_cursor--;
    if (select->x1_cursor < 0)
        select->x1_cursor = select->entry_count - 1;
    if (select->x1_cursor - select->first_row <= 0)
        select->first_row = select->x1_cursor - 1;
    if (select->first_row < 0)
        select->first_row = 0;
    if (x1_PadData.repeated & PAD_DOWN)
        select->x1_cursor++;
    if (select->entry_count - 1 < select->x1_cursor)
        select->x1_cursor = 0;
    if (select->x1_cursor - select->first_row > select->rows - 2)
        select->first_row = select->x1_cursor - select->rows + 2;
    if ((unsigned int)(select->entry_count - select->rows) < (unsigned int)select->first_row)
        select->first_row = select->entry_count - select->rows;
    /* Circle enters the entry under the cursor, or steps up when the cursor is on the parent row. */
    if (x1_PadData.pressed & PAD_CIRCLE) {
        entry = (unsigned char *)select->list_position;
        if (select->path[0] != 0)
            select->x1_cursor--;
        if (select->x1_cursor < 0) {
            path = select->path;
            select->x1_cursor = 0;
            select->state = 3;
            select->first_row = 0;
        } else {
            for (skipped = 0; skipped < select->x1_cursor; skipped++) {
                while (*entry++ != 0)
                    ;
            }
            last = (char *)entry;
            while (last[1] != 0)
                last++;
            path = select->path;
            tail = path;
            while (*tail != 0)
                tail++;
            do {
                *tail++ = *entry;
            } while (*entry++ != 0);
            if (*last == '/') {
                select->x1_cursor = 0;
                select->state = 1;
                select->first_row = 0;
            } else {
                select->x1_cursor = 0;
                select->state = 3;
                select->first_row = 0;
                return 1;
            }
        }
    } else {
        path = select->path;
    }
    x = select->x;
    y = select->y;
    list = (unsigned char *)select->list_position;
    select->print(x, y, x1_fileSelectPathFormat, path);
    count = select->entry_count;
    rows = select->rows;
    if (rows < count)
        end_row = rows;
    else
        end_row = count;
    end_row += select->first_row;
    index = select->path[0] != 0;
    y += 12;
    if (select->first_row > 0)
        select->print(x, y, x1_fileSelectUpArrowText);
    for (; index < select->first_row; index++) {
        while (*list++ != 0)
            ;
    }
    for (index = select->first_row; index < end_row; index++) {
        if (index == select->x1_cursor)
            select->print(x + 8, y, x1_fileSelectCursorText);
        if (index == 0 && select->path[0] != 0) {
            select->print(x + 16, y, x1_fileSelectParentText);
        } else {
            select->print(x + 16, y, list);
            while (*list++ != 0)
                ;
            if (*list == 0)
                return 0;
        }
        y += 8;
    }
    if (*list != 0)
        select->print(x, y - 8, x1_fileSelectDownArrowText);
    return 0;
}

/*
 * Loaded a program module of the sound processor from the disc. The port has no such
 * processor and no modules, so the request is only logged. args was a list of arguments,
 * each ended by a zero byte, with one more zero byte at the end.
 */
void x1_xglCdSifLoadModule(const char *path, const char *args) {
    (void)args;
    zlog_write(log_channel(), ZLOG_DEBUG, "module %s is not loaded: the port has no modules", path);
}

/*
 * Makes overlay number overlay current, unless it already is. The original loaded the
 * program file OVnn.OVL from the disc over the overlay's address range.
 */
void x1_xglCdLoadOverlay(int overlay) {
    if (overlay != loaded_overlay) {
        loaded_overlay = overlay;
        x1_overlay_load(overlay);
    }
}

/* Read the archive directories again, after a disc change or a change of the hard disk's
 * state. The packs need no directory in the game's memory, so nothing is left to do. */
void x1_xglCdArcCheck(void) {}

/*
 * Resets the reader's state. The original also started the drive, copied SYSTEM.CNF for
 * the hard disk layer, mounted the hard disk and read the archive directories. Overlay 2
 * counts as loaded, because it is part of the program from the start.
 */
void x1_xglCdInitial(void) {
    LW.dual_layer_disc = 1;
    LW.power_off_pending = 0;
    LW.disk_state = 0;
    LW.disk_flags = 0;
    x1_xglCdReset();
    loaded_overlay = 2;
}
