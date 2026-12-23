#include "common.h"
#include "shared.h"
#include "main/xgl_cd.h"
#include "xgl_mc.h"
#include "main/xgl_mc.h"
#include "main/xgl_2.h"
#include "x1_detectors.h"
#include "x1_save_picture.h"
#include "x1_saves.h"
#include "engine/zgs_card.h"
#include "zohar/zdbg_problems.h"
#include "zohar/zsv.h"

/* McRequestState.phase: what the next completed card call belongs to. */
#define MC_PHASE_IDLE 0
#define MC_PHASE_POLL_INFO 1  /* information of the polled card */
#define MC_PHASE_OPEN_CLOSE 2 /* open, then close, a file */
#define MC_PHASE_WRITE 3
#define MC_PHASE_READ 4
#define MC_PHASE_CREATE 5    /* create_sub2 steps */
#define MC_PHASE_DIRECTORY 6 /* directory listing */

/* Pending requests: a ring of eight entries. */
#define MC_QUEUE_SIZE 8
#define MC_QUEUE_MASK (MC_QUEUE_SIZE - 1)

/* Longest request path copied into a queue entry. */
#define MC_PATH_MAX 108

/* Size of the buffer the full path of a card file is built in. */
#define MC_FULL_PATH_SIZE 0x60

/* Map names are 16 double-byte characters plus a double-byte terminator. */
#define MC_MAP_NAME_CHARS 16

/* Entry limit for the save directory scan. */
#define MC_DIRECTORY_MAX_ENTRIES 100

/* Modes a card file is opened in. */
#define MC_OPEN_READ 1
#define MC_OPEN_WRITE_CREATE 0x202

/* x1_xglMcSetFullPath selectors. */
#define MC_PATH_FOLDER (-1)
#define MC_PATH_SAVE_DATA 0
#define MC_PATH_ICON_SYS 1
#define MC_PATH_ICON 2

/* The state machine uses both a word and per-card halfwords for the status. */
typedef struct McRequestState {
    unsigned char phase;
    unsigned char subphase;
    unsigned char next_card;
    union {
        int combined;
        short slots[2];
    } status;
    int descriptor;
    int card_type;
    int formatted;
} McRequestState;

/* The state and the buffer of the full path are stored together. */
typedef struct McRequestStorage {
    McRequestState state;
    char fullPath[MC_FULL_PATH_SIZE];
} McRequestStorage;

/* One queued memory-card request. The request routine fills the queue slot. */
typedef struct McRequestEntry {
    short card;
    short operation;
    int *result;
    int slot;
    void *buffer;
    int size;
    char path[MC_PATH_MAX + 1];
} McRequestEntry;

/* One entry of a directory listing: the time of the last write, the size and the name of a save folder. */
typedef ZgsCardEntry McDirectoryEntry;

static void execute(McRequestEntry *request);
static int create_sub2(int result);

/* The complete save-data image, MC_SAVE_DATA_SIZE bytes, shared with the game's save code. */
_Alignas(16) unsigned char x1_SaveData[MC_SAVE_DATA_SIZE] = {0};

/* Every save folder is named with this text and the two digits of its slot. */
static char base_0_00491770[18] = "/BASLUS-20469Xeno";

static char n_1[10] = "/icon.sys";

/* The icon file's name on the card carries the game's title, which may not sit in the
 * program, so it is put together at start. */
static char n_2[14];
static void mc_icon_name_init(void) {
    /* Each letter is stored one step up the alphabet, and marked volatile so that the compiler
     * does not work the name out and put it into the program after all. */
    static const volatile char shifted[] = {'y', 'f', 'o', 'p', 't', 'b', 'h', 'b', 0};

    if (n_2[0] == 0) {
        char stem[sizeof(shifted)];
        int i;

        for (i = 0; shifted[i]; i++)
            stem[i] = shifted[i] - 1;
        stem[i] = 0;
        snprintf(n_2, sizeof(n_2), "/%s.ico", stem);
    }
}

static McRequestStorage mw;

static unsigned char queue_top;

static unsigned char queue_end;

static unsigned char mapNameBuffer[(MC_MAP_NAME_CHARS + 1) * 2];

static McRequestEntry queue[MC_QUEUE_SIZE];

/* The request in progress. */
static McRequestEntry savedMcRequest;

/* The listing of the directory request in progress. */
static McDirectoryEntry directoryEntries[MC_DIRECTORY_MAX_ENTRIES];

/*
 * The card.
 *
 * The card the game sees is the save store (engine/zgs_card.h): one formatted card with free
 * space in port 0, whose save folders are the valid slots of the store, and an empty port 1.
 * A card function does its work at once and holds the result, and zgs_card_sync hands it
 * over when the state machine asks, which is on the next x1_xglMcMain call. The game tests
 * the sign of a result, and ZGS_CARD_NOT_FOUND where a missing entry is not an error.
 */

/* Free space reported, in kilobytes. A save takes 165 and there are 99 slots, so every
 * empty slot shows as free. */
#define CARD_FREE_KILOBYTES 0x10000

static void card_read_failed(int slot, int size) {
    x1_detect_save_read_failed(slot, size);
}

static void card_write_failed(int slot, int size) {
    zdbg_report_save_failed("the save of slot %d (%d bytes) cannot be written", slot, size);
}

/* The two icon files of a folder were for the console's own browser. */
static const ZgsCardSideFile cardSideFiles[2] = {{n_1, MC_ICON_SYS_SIZE}, {n_2, 0}};
static const ZgsCardFamily cardFamilies[1] = {{base_0_00491770, x1_saves_store, cardSideFiles, 2, 0}};
/* PORT: a save block is written with the sharper picture taken with its thumbnail (x1_save_picture.h). The
 * reference is weak: a test that links the card module without the save screen writes no picture. */
__attribute__((weak)) const ZgsSavePictureGame *x1_save_picture_game(void);

static int card_sections(int slot, const void *block, uint32_t size, ZsvSection *out, int max) {
    (void)slot;
    if (x1_save_picture_game == 0)
        return 0;
    return zgs_save_picture_sections(x1_save_picture_game(), block, size, out, max);
}

static const ZgsCardConfig cardConfig = {cardFamilies, 1, CARD_FREE_KILOBYTES, card_read_failed, card_write_failed,
                                         card_sections};

/*
 * Queues a memory-card request for card in the next free slot and copies its
 * arguments there. result receives the outcome. Paths are copied up to
 * MC_PATH_MAX bytes.
 */
int x1_xglMcRequest(int card, int operation, const McRequestArguments *arguments, int *result) {
    int entry_index = queue_end;
    McRequestEntry *entry;
    int copied;

    *result = 0;
    entry = &queue[entry_index];
    entry->card = card;
    entry->result = result;
    entry->operation = operation;
    switch (operation) {
    case MC_REQUEST_FREE_SPACE:
    case MC_REQUEST_FORMAT:
    case MC_REQUEST_UNFORMAT: break;
    case MC_REQUEST_DIRECTORY:
    case MC_REQUEST_LOAD:
    case MC_REQUEST_SAVE:
    case MC_REQUEST_CREATE:
        entry->slot = arguments->slot;
        entry->buffer = arguments->buffer;
        entry->size = arguments->size;
        break;
    case MC_REQUEST_PATH_EXISTS:
    case MC_REQUEST_LOAD_PATH:
    case MC_REQUEST_SAVE_PATH:
        entry->slot = arguments->slot;
        entry->buffer = arguments->buffer;
        entry->size = arguments->size;
        copied = 0;
        if (arguments->path != 0) {
            while (copied < MC_PATH_MAX && arguments->path[copied] != 0) {
                entry->path[copied] = arguments->path[copied];
                copied++;
            }
        }
        entry->path[copied] = 0;
        break;
    }
    queue_end = (entry_index + 1) & MC_QUEUE_MASK;
    return 0;
}

int x1_xglMcGetState(void) {
    return mw.state.status.combined;
}

/* Clears the request queue and the request phase, and resets the map name. */
void x1_xglMcReset(void) {
    queue_top = 0;
    queue_end = 0;
    x1_xglMcSetMapName(0, 0);
    mw.state.phase = MC_PHASE_IDLE;
}

/*
 * Converts one EUC-JP double-byte character to Shift-JIS in place: hi and
 * lo hold the character's lead and trail byte, EUC-encoded on entry and
 * Shift-JIS on return. Called from xglMcSetMapName while building a memory
 * card map name.
 */
static void xglMcEUC2SJIS(u8 *hi, u8 *lo) {
    u32 hi_byte;
    int lo_byte;
    u8 sjis_hi;
    u8 sjis_lo;

    hi_byte = ((*hi) + 0x80) & 0xFF;
    lo_byte = ((*lo) + 0x80) & 0xFF;
    sjis_hi = hi_byte;
    if (sjis_hi & 1) {
        lo_byte = lo_byte + 0x1F;
        sjis_hi = (sjis_hi >> 1) + 0x71;
    } else {
        lo_byte = lo_byte + 0x7D;
        sjis_hi = (sjis_hi >> 1) + 0x70;
    }
    sjis_lo = lo_byte & 0xFF;
    if (sjis_hi >= 0xA0U) {
        sjis_hi = (sjis_hi + 0x40) & 0xFF;
    }
    if (sjis_lo >= 0x7FU) {
        sjis_lo = (sjis_lo + 1) & 0xFF;
    }
    if ((sjis_hi == 0x87) && (sjis_lo == 0x54)) {
        sjis_hi = 0x82;
        sjis_lo = 0x50;
    }
    *hi = sjis_hi;
    *lo = sjis_lo;
}

/*
 * Fills mapNameBuffer with the Shift-JIS map name made from the two EUC-JP names:
 * the primary name, a 0x8145 separator when the secondary name also fits, the
 * secondary name, then zero characters up to MC_MAP_NAME_CHARS + 1 entries.
 */
void x1_xglMcSetMapName(const unsigned char *primary_euc_name, const unsigned char *secondary_euc_name) {
    const unsigned char *primary;
    unsigned char *destination;
    int character_count;
    unsigned char lead;
    unsigned char trail;

    primary = primary_euc_name;
    destination = mapNameBuffer;
    character_count = 0;

    /* Primary name, converted up to the character limit. */
    if (primary != 0) {
        lead = primary[0];
        if (lead != 0) {
            do {
                trail = primary[1];
                primary += 2;
                xglMcEUC2SJIS(&lead, &trail);
                character_count++;
                destination[0] = lead;
                destination[1] = trail;
                destination += 2;
                if (character_count >= MC_MAP_NAME_CHARS) {
                    break;
                }
                lead = ((const volatile unsigned char *)primary)[0];
            } while (lead != 0);
        }

        if ((character_count < MC_MAP_NAME_CHARS) && (secondary_euc_name != 0) &&
            (((const signed char *)secondary_euc_name)[0] != 0)) {
            destination[0] = 0x81;
            destination[1] = 0x45;
            destination += 2;
            character_count++;
        }
    }

    /* Secondary name, converted into the room left. */
    if ((secondary_euc_name != 0) && (character_count < MC_MAP_NAME_CHARS)) {
        lead = secondary_euc_name[0];
        if (lead != 0) {
            do {
                trail = secondary_euc_name[1];
                secondary_euc_name += 2;
                xglMcEUC2SJIS(&lead, &trail);
                character_count++;
                destination[0] = lead;
                destination[1] = trail;
                destination += 2;
                if (character_count >= MC_MAP_NAME_CHARS) {
                    break;
                }
                lead = secondary_euc_name[0];
            } while (lead != 0);
        }
    }

    /* Zero-fill the rest of the buffer. */
    while (character_count < MC_MAP_NAME_CHARS + 1) {
        destination[0] = 0;
        destination[1] = 0;
        destination += 2;
        character_count++;
    }
}

/* Writes the slot number (slot + 1) as two digit codes starting at 'O', at buffer[227] and buffer[229]. */
void x1_xglMcWriteMapName(char *buffer, int slot) {
    int value = slot + 1;
    int digit = value % 10;

    buffer[229] = digit + 'O';
    value /= 10;
    buffer[227] = value % 10 + 'O';
}

/*
 * Builds the path in mw.fullPath from the base name and card (two digits, or '*'
 * when card is negative). selector 0 repeats the prefix, 1 appends /icon.sys,
 * 2 appends /xenosaga.ico and -1 ends the path. With a name, selector is not used:
 * '/' and the name are appended, cut at the end of the buffer. Returns mw.fullPath.
 */
static char *set_full_path(int card, int selector, const char *name) {
    char *dest;
    const char *source;
    const char *prefix_end;
    const char *limit;

    dest = mw.fullPath;
    source = base_0_00491770;
    while ((*dest = *source) != 0) {
        dest++;
        source++;
    }

    if (card < 0) {
        *dest = '*';
        dest++;
    } else {
        dest[1] = '0' + card % 10;
        dest[0] = '0' + (card / 10) % 10;
        dest += 2;
    }

    if (name != 0) {
        limit = mw.fullPath + MC_FULL_PATH_SIZE - 1;
        *dest = '/';
        dest++;
        while (dest < limit && *name != 0) {
            *dest = *name;
            dest++;
            name++;
        }
        *dest = 0;
        return mw.fullPath;
    }

    switch (selector) {
    case MC_PATH_SAVE_DATA:
        prefix_end = dest;
        for (source = mw.fullPath; source != prefix_end; source++) {
            *dest = *source;
            dest++;
        }
        *dest = 0;
        break;
    case MC_PATH_ICON_SYS:
        source = n_1;
        while ((*dest = *source) != 0) {
            dest++;
            source++;
        }
        break;
    case MC_PATH_ICON:
        source = n_2;
        while ((*dest = *source) != 0) {
            dest++;
            source++;
        }
        break;
    default: *dest = 0; break;
    }
    return mw.fullPath;
}

char *x1_xglMcSetFullPath(int card, int selector) {
    return set_full_path(card, selector, 0);
}

/* Starts a queued request: issues the first memory-card call for it and sets the phase its completion is handled in. */
static void execute(McRequestEntry *request) {
    int command = request->operation;

    /* Each case issues one card call and sets the phase its completion uses. */
    switch (command) {
    case MC_REQUEST_FREE_SPACE: zgs_card_get_info(request->card, 0, request->result, 0); return;
    case MC_REQUEST_DIRECTORY:
        if (request->slot == -1) {
            x1_xglMcSetFullPath(-1, MC_PATH_FOLDER);
            zgs_card_get_dir(request->card, mw.fullPath, MC_DIRECTORY_MAX_ENTRIES, directoryEntries);
            mw.state.phase = MC_PHASE_DIRECTORY;
            return;
        }
        x1_xglMcSetFullPath(request->slot, MC_PATH_SAVE_DATA);
        zgs_card_open(request->card, mw.fullPath, MC_OPEN_READ);
        mw.state.phase = MC_PHASE_OPEN_CLOSE;
        return;
    case MC_REQUEST_PATH_EXISTS:
        set_full_path(0, 0, request->path);
        zgs_card_open(request->card, mw.fullPath, MC_OPEN_READ);
        mw.state.phase = MC_PHASE_OPEN_CLOSE;
        return;
    case MC_REQUEST_LOAD_PATH:
    case MC_REQUEST_SAVE_PATH:
        set_full_path(0, 0, request->path);
        if (request->operation == MC_REQUEST_SAVE_PATH) {
            zgs_card_open(request->card, mw.fullPath, MC_OPEN_WRITE_CREATE);
            mw.state.phase = MC_PHASE_WRITE;
        } else {
            zgs_card_open(request->card, mw.fullPath, MC_OPEN_READ);
            mw.state.phase = MC_PHASE_READ;
        }
        mw.state.subphase = 0;
        return;
    case MC_REQUEST_CREATE:
        x1_xglMcSetFullPath(request->slot, MC_PATH_FOLDER);
        zgs_card_mkdir(request->card, mw.fullPath);
        mw.state.subphase = 0;
        mw.state.phase = MC_PHASE_CREATE;
        return;
    case MC_REQUEST_SAVE:
        x1_xglMcSetFullPath(request->slot, MC_PATH_SAVE_DATA);
        zgs_card_open(request->card, mw.fullPath, MC_OPEN_WRITE_CREATE);
        mw.state.subphase = 0;
        mw.state.phase = MC_PHASE_WRITE;
        return;
    case MC_REQUEST_LOAD:
        x1_xglMcSetFullPath(request->slot, MC_PATH_SAVE_DATA);
        zgs_card_open(request->card, mw.fullPath, MC_OPEN_READ);
        mw.state.subphase = 0;
        mw.state.phase = MC_PHASE_READ;
        return;
    case MC_REQUEST_FORMAT: zgs_card_format(request->card); return;
    case MC_REQUEST_UNFORMAT: zgs_card_unformat(request->card); return;
    default: return;
    }
}

/*
 * Steps the save-folder creation: delete the old save data, then open, write and close the
 * two icon files. Returns 1 when the sequence is finished, -1 on error and 0 while steps
 * remain. The caller's result counts the steps done, which the save screen shows as a gauge.
 *
 * The icon files described the save to the console's own browser and were written from the
 * template in the request's buffer. The card accepts and drops them, so the template is not
 * read here and the request needs no buffer.
 */
static int create_sub2(int result) {
    int slot = savedMcRequest.slot;

    if (mw.state.subphase < 2 && (result >= 0 || result == ZGS_CARD_NOT_FOUND)) {
        if (mw.state.subphase == 0) {
            x1_xglMcSetFullPath(slot, MC_PATH_SAVE_DATA);
            zgs_card_delete(savedMcRequest.card, mw.fullPath);
        } else {
            x1_xglMcSetFullPath(slot, MC_PATH_ICON_SYS);
            zgs_card_open(savedMcRequest.card, mw.fullPath, MC_OPEN_WRITE_CREATE);
        }
    } else {
        /* Subphases: 2 writes the system icon file, 3 closes it, 4 opens the icon file, 5 writes it, 6 closes it. */
        if (result < 0)
            goto store_error;
        switch (mw.state.subphase) {
        case 0:
        case 1:
        case 2:
            mw.state.descriptor = result;
            zgs_card_write(mw.state.descriptor, 0, MC_ICON_SYS_SIZE);
            break;
        case 3: zgs_card_close(mw.state.descriptor); break;
        case 4:
            x1_xglMcSetFullPath(slot, MC_PATH_ICON);
            zgs_card_open(savedMcRequest.card, mw.fullPath, MC_OPEN_WRITE_CREATE);
            break;
        case 5:
            mw.state.descriptor = result;
            /* Each save folder animated its icon at a random speed. The speed is not needed, but the draw
             * from the game's random sequence is kept so that the sequence stays the original's. */
            (void)x1_xglFRand();
            zgs_card_write(mw.state.descriptor, 0, 0);
            break;
        case 6: zgs_card_close(mw.state.descriptor); return 1;
        default: break;
        }
    }
    mw.state.subphase++;
    *savedMcRequest.result = mw.state.subphase;
    return 0;

store_error:
    *savedMcRequest.result = result;
    return -1;
}

/*
 * Advances the memory-card state machine once per call: completes the current
 * phase from the result of its card call, then starts the next queued request or
 * polls the next card. Returns the card status.
 *
 * A request never completes inside x1_xglMcRequest. Each card call of a request ends
 * on the call of this function after the one that started it, so a request takes as
 * many calls as it has card calls and the callers see MC_STATUS_BUSY_BOTH in between,
 * as they did on the console. No call waits.
 */
int x1_xglMcMain(void) {
    XglClock clock;
    int result;
    short *status;
    unsigned char *slots;
    McDirectoryEntry *directory;
    unsigned int latest;
    unsigned int timestamp;
    int latest_slot;
    int digits_at;
    int index;
    int slot;
    int created;
    int card_type;
    unsigned char card;
    McRequestEntry *request;

    if (zgs_card_sync(&result) == -1) {
        result = 0;
    }
    /* Each phase handles the completion of the call it started. */
    switch (mw.state.phase) {
    case MC_PHASE_POLL_INFO:
        if (queue_end == queue_top) {
            status = &mw.state.status.slots[mw.state.descriptor];
            switch (mw.state.card_type) {
            case MC_TYPE_PS1: *status = MC_STATUS_PS1_CARD; break;
            case MC_TYPE_PS2: *status = MC_STATUS_READY; break;
            case MC_TYPE_POCKETSTATION: *status = MC_STATUS_POCKETSTATION; break;
            default: *status = MC_STATUS_NONE; break;
            }
            /* These two results told that the card had been exchanged. The store's card never is. */
            if (result == -1 || result == -2) {
                *status = MC_STATUS_ERROR;
            } else {
                card_type = mw.state.card_type;
                if (card_type == MC_TYPE_PS2 && result == 0 && mw.state.formatted == 0)
                    *status = MC_STATUS_UNFORMATTED;
            }
        }
        mw.state.phase = MC_PHASE_IDLE;
    /* Idle, also reached after a finished info poll. Start a queued request or poll the next card. */
    case MC_PHASE_IDLE:
        if (queue_end != queue_top) {
            request = &queue[queue_top];
            savedMcRequest = *request;
            execute(&savedMcRequest);
            queue_top = (queue_top + 1) & MC_QUEUE_MASK;
            return MC_STATUS_BUSY_BOTH;
        }
        card = mw.state.next_card & 1;
        mw.state.descriptor = card;
        zgs_card_get_info(card, &mw.state.card_type, 0, &mw.state.formatted);
        mw.state.phase = MC_PHASE_POLL_INFO;
        mw.state.next_card ^= 1;
        break;
    case MC_PHASE_OPEN_CLOSE:
        *savedMcRequest.result = result;
        mw.state.phase = MC_PHASE_IDLE;
        if (result < 0)
            break;
        zgs_card_close(result);
        return MC_STATUS_BUSY_BOTH;
    case MC_PHASE_DIRECTORY:
        /* Clear the slot table, then mark each listed save's slot and record the latest save. */
        *savedMcRequest.result = result;
        slots = savedMcRequest.buffer;
        for (index = MC_LATEST_SLOT_INDEX; index >= 0; index--) {
            slots[index] = 0;
        }
        if (result > 0) {
            latest = 0;
            index = 0;
            latest_slot = 0;
            directory = directoryEntries;
            /* The slot is the two digits that end the folder name: '0' * 11 is 528. */
            digits_at = (int)strlen(base_0_00491770) - 1;
            while (index < result) {
                slot = directory->name[digits_at] * 10 + directory->name[digits_at + 1] - 528;
                slots[slot] = 1;
                clock.year = directory->year;
                clock.month = directory->month;
                clock.day = directory->day;
                clock.hour = directory->hour;
                clock.minute = directory->minute;
                clock.second = directory->second;
                clock.status = 0;
                timestamp = x1_xglClockDayTime2UInt(&clock);
                if (latest < timestamp) {
                    latest = timestamp;
                    latest_slot = slot;
                }
                index++;
                directory++;
            }
            slots[MC_LATEST_SLOT_INDEX] = latest_slot;
        }
        mw.state.phase = MC_PHASE_IDLE;
        break;
    case MC_PHASE_CREATE:
        created = create_sub2(result);
        if (created == 0)
            return MC_STATUS_BUSY_BOTH;
        mw.state.phase = MC_PHASE_IDLE;
        if (created < 0)
            mw.state.status.combined = MC_STATUS_BUSY_BOTH;
        break;
    case MC_PHASE_WRITE:
    case MC_PHASE_READ:
        if (result >= 0) {
            if (mw.state.subphase == 0) {
                int rw_result = 0;

                mw.state.descriptor = result;
                switch (mw.state.phase) {
                case MC_PHASE_WRITE: zgs_card_write(result, savedMcRequest.buffer, savedMcRequest.size); break;
                case MC_PHASE_READ: zgs_card_read(result, savedMcRequest.buffer, savedMcRequest.size); break;
                }
                /* On the host save store, read/write finishes immediately; finish and close
                 * in the same transition instead of idling an extra frame in subphase 1. */
                if (zgs_card_sync(&rw_result) == 1) {
                    zgs_card_close(mw.state.descriptor);
                    if (rw_result < 0) {
                        *savedMcRequest.result = rw_result;
                        mw.state.status.combined = MC_STATUS_BUSY_BOTH;
                    }
                    mw.state.phase = MC_PHASE_IDLE;
                    break;
                }
                mw.state.subphase = 1;
                return MC_STATUS_BUSY_BOTH;
            }
            zgs_card_close(mw.state.descriptor);
        } else {
            /* The open, or the read or write, failed. */
            *savedMcRequest.result = result;
            if (mw.state.subphase != 0)
                zgs_card_close(mw.state.descriptor);
            mw.state.status.combined = MC_STATUS_BUSY_BOTH;
        }
        mw.state.phase = MC_PHASE_IDLE;
        break;
    }
    /* The status of the request that ended, even with requests still queued: the next call
     * starts the next one. A save shows READY for one call between its SAVE and FREE_SPACE
     * requests, which file.c's save step expects (its second substate). */
    return mw.state.status.combined;
}

int x1_xglMcQueued(void) {
    return queue_end != queue_top;
}

/*
 * Loads size bytes of the file at path into buffer, waiting for each card call.
 * Returns the bytes read, or a negative error.
 */
int x1_xglMcEasyLoad(const char *path, void *buffer, int size) {
    int formatted = 0;
    int result = 0;
    int descriptor;
    int read_result;

    zgs_card_get_info(ZGS_CARD_PORT, 0, 0, &formatted);
    zgs_card_sync(&result);
    if (formatted == 0) {
        return -1;
    }
    if (result < -1) {
        return result;
    }

    zgs_card_open(ZGS_CARD_PORT, path, MC_OPEN_READ);
    zgs_card_sync(&result);
    descriptor = result;
    if (descriptor < 0) {
        return descriptor;
    }

    zgs_card_read(descriptor, buffer, size);
    zgs_card_sync(&result);
    read_result = result;
    if (read_result < 0) {
        zgs_card_close(descriptor);
        zgs_card_sync(&result);
        return read_result;
    }

    zgs_card_close(descriptor);
    zgs_card_sync(&result);
    if (result < 0) {
        return result;
    }
    return read_result;
}

/* Writes size bytes from buffer to a file at path, waiting for each card call. Returns 0, or -1 on failure. */
int x1_xglMcEasySave(const char *path, const void *buffer, int size) {
    int formatted = 0;
    int result = 0;
    int descriptor;
    int write_result;

    zgs_card_get_info(ZGS_CARD_PORT, 0, 0, &formatted);
    zgs_card_sync(&result);
    if (result < -1 || formatted == 0) {
        return -1;
    }

    zgs_card_open(ZGS_CARD_PORT, path, MC_OPEN_WRITE_CREATE);
    zgs_card_sync(&result);
    descriptor = result;
    if (descriptor < 0) {
        return -1;
    }

    zgs_card_write(descriptor, buffer, size);
    zgs_card_sync(&result);
    write_result = result;

    zgs_card_close(descriptor);
    zgs_card_sync(&result);
    return write_result >= 0 && result >= 0 ? 0 : -1;
}

/* Resets the card layer and the request queue. */
void x1_xglMcInitial(void) {
    mc_icon_name_init();
    zgs_card_init(&cardConfig);
    x1_xglMcReset();
}
