/* header_harvest: hand-maintained (X3 express integration; tools/header_harvest.py leaves it alone). */
#ifndef INCLUDE_MAIN_XGL_CD_H
#define INCLUDE_MAIN_XGL_CD_H

/* Types and functions of src/main/xgl_cd.c, the game's file layer, that other files use. */

#include "shared.h"

typedef struct XglTaskPrefix XglTaskPrefix;

typedef struct XglTaskScheduler XglTaskScheduler;

/* The clock reading xglClockRead fills and xglClockDayTime2UInt / xglClockUInt2DayTime convert. */
typedef struct XglClock {
    unsigned char status;
    unsigned char second;
    unsigned char minute;
    unsigned char hour;
    unsigned char day;
    unsigned char month;
    unsigned short year;
} XglClock;

/* Only the link/callback prefix of a task record; real tasks are 0x80 bytes and callers add payload after it. */
struct XglTaskPrefix {
    struct XglTaskScheduler *scheduler;
    XglTaskPrefix *next;
    XglTaskPrefix *previous;
    int (*callback)(XglTaskPrefix *task);
};

struct XglTaskScheduler {
    XglTaskPrefix *free_tasks;
    XglTaskPrefix *active_head;
    XglTaskPrefix *active_tail;
    XglTaskPrefix *next_to_visit;
};

/* The record xglCdCheckFile fills. The original gave the start sector of the file on the disc and
 * the sizes. The port has no sectors: lbn is 0, the sizes are those of the file in the packs, and
 * the medium is the disc. */
typedef struct CdFilePosition {
    unsigned int lbn;
    unsigned int stored_bytes;
    unsigned char unmodeled_08[0x1c];
    unsigned char readMedium; /* CD_SOURCE_* */
    unsigned char unmodeled_25;
    unsigned char packed;
    unsigned char unmodeled_27;
    int fileDescriptor;
    int file_size;
} CdFilePosition;

/* Where a file was read from (CdFilePosition.readMedium). */
#define CD_SOURCE_DISC 0
#define CD_SOURCE_HOST 1
#define CD_SOURCE_HDD 2

/* A CD sector is 2048 bytes (1 << CD_SECTOR_SHIFT). */
#define CD_SECTOR_SHIFT 11

/* A callback gets the event, its value and the read tag that was current when the read was asked for. */
typedef void CdCompletionCallback(int event, int eventValue, int tag);

/* What a read may name in place of a callback of its own: the current global callback, or one of
 * the two built-in ones. The values are those of the original, which some callers pass as numbers. */
#define CD_NOTIFY_CURRENT ((CdCompletionCallback *)0)
#define CD_NOTIFY_DUMMY ((CdCompletionCallback *)1)
#define CD_NOTIFY_DEFAULT ((CdCompletionCallback *)2)
/* xglCdReadFilePart option bits: queue or start the read and return at once; skip the copy step
 * after the read (it did nothing in this game); read even while another read is active (only as
 * the whole option). */
#define CD_READ_SYNC 0
#define CD_READ_ASYNC 1
#define CD_READ_NO_EXTRACT 2
#define CD_READ_WHILE_BUSY 4

/* What xglCdDiskCheck returns: the story groups the disc holds, one flag for each disc, both flags
 * when both discs are converted, 0 with no disc, or a negative code while no usable disc is ready. */
#define CD_DISC_FLAG_ARC10 1
#define CD_DISC_FLAG_ARC20 2
#define CD_DISC_FLAGS_BOTH (CD_DISC_FLAG_ARC10 | CD_DISC_FLAG_ARC20)
#define CD_CHECK_UNSUPPORTED (-1)
#define CD_CHECK_SHELL_OPEN (-2)
#define CD_CHECK_NOT_READY (-3)

/* Overlay numbers for xglCdLoadOverlay: the logo and the title (part of the program from the
 * start), the battle, and the minigame. */
#define OVERLAY_TITLE 1
#define OVERLAY_BATTLE 2
#define OVERLAY_MINIGAME 4

int x3_xglCdReadFilePart(const char *name, void *transferBuffer, int readOptions, CdCompletionCallback *notify,
                         int offset, int length);
int x3_xglCdReadFile(const char *name, void *transferBuffer, int readOptions, CdCompletionCallback *notify);
void x3_xglCdReadCancel(int immediate);
int x3_xglCdServiceIfPending(void);
/* Nonzero while a read is active. */
signed char x3_xglCdGetServicePending(void);
void x3_xglCdSetReadTag(int readTag);
void x3_xglCdSetReadDelay(s32 candidate);
CdCompletionCallback *x3_xglCdSetCallback(CdCompletionCallback *notify);
/* The two built-in callbacks, which ignore every event. */
void x3_xglCdDefaultCallback(int event, int eventValue, int tag);
void x3_xglCdDummyCallback(int event, int eventValue, int tag);
/* The name of the lookup that a callback is told about with its first event. */
const char *x3_xglCdLookupName(void);

/* Fills the CdFilePosition at positionRecord for path: 0, or -1 when the file is missing. */
int x3_xglCdCheckFile(const char *path, void *positionRecord);
/* The size of path in bytes, or -1 when it is missing. */
int x3_xglCdGetFileSize(const char *path);
/* Opens path for a reader of its own (a movie, a sound stream): the caller closes the file. Null when it does not
 * exist. */
struct ZfsFile;
struct ZfsFile *x3_xglCdOpenStream(const char *path);

void x3_xglCdInitial(void);
void x3_xglCdInitHookNoop(void);
void x3_xglCdOpenDevice(void);
void x3_xglCdReset(void);
void x3_xglCdControlThread(void);
/* Runs one tick of the CD control thread with an explicit loading drain time budget in microseconds. */
void x3_xglCdDrainControlThread(unsigned int budget_us);
void x3_xglCdLoadOverlay(int overlay);
int x3_xglCdSifLoadModule(const char *path, const char *moduleArgs);
void x3_xglCdArcReset(void);
int x3_xglCdDiskCheck(void);
char *x3_xglCdGetHddPathHead(void);
s32 *x3_xglCdGetHddPathTail(void);

int x3_xglClockReadBcd(XglClock *clock_time);
void x3_xglClockRead(XglClock *clock_time);
unsigned int x3_xglClockDayTime2UInt(XglClock *clock_time);
void x3_xglClockUInt2DayTime(XglClock *clock_time, unsigned int elapsed);

/* The boot configuration copy (empty in the port) and the four save folder names of the earlier
 * games that the memory card code reads (xgl_mc_request.c). */
extern unsigned char x3_xglCdSystemCnfAndMcFolders[168];

#endif
