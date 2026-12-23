/* Resource keys, loading by key and the decoders of the packed XC blocks.
 *
 * Port: the key functions that returned the address of a path or a suffix as a number return a pointer, the buffer a
 * request keeps for the key loaders (CdFileRequest.ownerBuffer) is a pointer, and the two completion handlers take the
 * request as the read queue passes it. The original called the caller's completion callback of xcRunCompletionCallback
 * without arguments, and the request was still in the first argument register, where the callbacks read it
 * (memPool.c's completionRequestClearFlag takes its done flag from it): the port passes the request. */
#include "common.h"
#include "main/xglDebugFile.h"
#include "main/runtime.h"
#include "main/poolBlock.h"
#include "main/xglCdReadQueue.h"
#include "main/xc_decode.h"
#include "main/assert_fail.h"
#include "engine/zgs_loaded.h"
#include "shared.h"
#include "x3_files.h"
#include "x3_original_defect.h"


#define XC_HEADER_MAGIC 0x6358

/* One 0x14-byte entry of the key table at gXcKeyRecords: a masked key, a string table indexed by the low 16 bits of a
 * key, and the largest valid index. */
typedef struct XcKeyRecord {
    u32 key;                       /* +0x00: key bits selected by XC_KEY_ID_MASK */
    const char **indexedTable;     /* +0x04: string table; entry 0 is the key's prefix */
    const char *suffix;            /* +0x08: appended after the name; returned by xcKeyRecordSuffix */
    s16 maxIndex;                  /* +0x0C: xcKeyRecordName accepts it, xcKeyFindByName's search stops before it */
    unsigned char unmodeled_0E[2]; /* +0x0E */
    s32 appendText;                /* +0x10: nonzero appends the packed text in xcKeyRecordBaseName */
    s32 tableEntries;              /* the port's: the number of entries of indexedTable, for the guard below */
} XcKeyRecord;

#define XC_TABLE_ENTRIES(table) ((s32)(sizeof(table) / sizeof((table)[0])))

extern XcKeyRecord x3_gXcKeyRecords[];

#define XC_KEY_RECORD_COUNT 0x26
#define XC_KEY_ID_MASK 0x7FFF0000
#define XC_KEY_INDEX_MASK 0xFFFF

extern const char *x3_gXcMdlMapCfNames[];
extern const char *x3_gXcMdlMapCfTstNames[];
extern const char *x3_gXcMdlMapCfChkNames[];

#define XC_TABLE_END 284
/* The key table of the common effect packages (ef\esp\default.esp and ef\esp\cfdef.esp). */
#define XC_KEY_TABLE_EF_ESP 0x04000000u
/* The key table of the minigame files (mg1\). */
#define XC_KEY_TABLE_MINIGAME 0x10000000u

static char sXcLabelBuffer[64];
extern const char x3_gXcEmptyText[];

/* The entry index of the record's table, which the callers already checked against maxIndex. Fifteen tables hold
 * exactly maxIndex entries, so the index maxIndex, which the original accepted, read the word after the table, and
 * the tables of the test and check folders hold no names until xcLoadTablesReset fills them. Such an entry is
 * reported and gives no name.
 * Register entry B3. */
static const char *xcKeyEntry(const XcKeyRecord *record, s32 index) {
    if (index >= record->tableEntries || record->indexedTable[index] == 0) {
        X3_ORIGINAL_DEFECT(B3, "a resource key names no entry of its table");
        return 0;
    }
    return record->indexedTable[index];
}

const char x3_gXcEmptyText[4] = "";
const char x3_gXcTSuffixText[4] = ".t";

/* Copies the table at gXcMdlMapCfNames into gXcMdlMapCfTstNames and gXcMdlMapCfChkNames, skipping entry 0. */
void x3_xcLoadTablesReset(void) {
    u32 i;

    for (i = 1; i < XC_TABLE_END; i++) {
        x3_gXcMdlMapCfTstNames[i] = x3_gXcMdlMapCfNames[i];
        x3_gXcMdlMapCfChkNames[i] = x3_gXcMdlMapCfNames[i];
    }
}

/* Prints the debug label of a key (any key, not only movies: a yellow "$XXXXXXXX[name suffix]") into sXcLabelBuffer via
 * sprintf (the table string at the key and the suffix, with defaults for missing entries) and returns the buffer. */
char *x3_xcFormatKeyLabel(u32 key) {
    const char *name = x3_xcKeyRecordName(key);
    const char *suffixText = x3_xcKeyRecordSuffix(key);

    sprintf(sXcLabelBuffer, "\033[33m$%08X[%s%s]\033[m", key, name ? name : "Unknown",
            suffixText ? suffixText : x3_gXcEmptyText);
    return sXcLabelBuffer;
}

/* Searches the key-table records (every record when key is 0, else the one whose key matches) for a table string at
 * index 1 or later equal to name, and returns that record key plus the index; 0 when none is found or the "NULL" check
 * fails. */
int x3_xcKeyFindByName(const char *name, unsigned int key) {
    XcKeyRecord *record;
    s32 i;
    u32 recordIndex;

    if (name == 0) {
        return 0;
    }
    if (strcasecmp(name, "NULL") == 0) {
        return 0;
    }
    for (recordIndex = 0; recordIndex < XC_KEY_RECORD_COUNT; recordIndex++) {
        record = &x3_gXcKeyRecords[recordIndex];
        if (key == 0 || record->key == key) {
            for (i = 1; i < record->maxIndex; i++) {
                /* The tables of the test and check folders hold no names until xcLoadTablesReset fills them, and the
                 * original compared the name with the bytes at address 0 then. An empty entry matches no name here.
                 * Register entry B3. */
                if (record->indexedTable[i] == 0) {
                    X3_ORIGINAL_DEFECT(B3, "a key search met an empty entry of a name table");
                    continue;
                }
                if (strcmp(record->indexedTable[i], name) == 0) {
                    return record->key + i;
                }
            }
        }
    }
    return 0;
}

/* Looks up the record whose key matches the id bits of key and returns its table string at the index in the low 16
 * bits; 0 when key is 0, unmatched or past maxIndex. */
char *x3_xcKeyRecordName(int key) {
    u32 recordId = key & XC_KEY_ID_MASK;
    s32 index = key & XC_KEY_INDEX_MASK;
    u32 i;
    XcKeyRecord *record;

    if (key == 0) {
        return 0;
    }
    for (i = 0; i < XC_KEY_RECORD_COUNT; i++) {
        record = &x3_gXcKeyRecords[i];
        if (record->key == recordId) {
            if (record->maxIndex < index) {
                return 0;
            }
            return (char *)xcKeyEntry(record, index);
        }
    }
    return 0;
}

/* PORT: returns the entry count of the key table whose id matches the id bits of tableKey, or 0 when unmatched. */
s32 x3_xcKeyTableEntryCount(u32 tableKey) {
    u32 recordId = tableKey & XC_KEY_ID_MASK;
    u32 i;

    for (i = 0; i < XC_KEY_RECORD_COUNT; i++) {
        if (x3_gXcKeyRecords[i].key == recordId) {
            return x3_gXcKeyRecords[i].tableEntries;
        }
    }
    return 0;
}

static char sXcNameBuffer[64];

/* Copies the first string of the key record's table into sXcNameBuffer and appends the packed text when the record flag
 * at +0x10 is set; returns the buffer, or 0 when key is 0 or unmatched. */
char *x3_xcKeyRecordBaseName(unsigned int key) {
    u32 recordId = key & XC_KEY_ID_MASK;
    u32 i;
    XcKeyRecord *record = x3_gXcKeyRecords;
    char *result = 0;
    char *nameBuffer;

    if (key == 0) {
        return result;
    }
    for (i = 0; i < XC_KEY_RECORD_COUNT; i++) {
        if (record->key == recordId) {
            nameBuffer = sXcNameBuffer;
            strcpy(nameBuffer, record->indexedTable[0]);
            if (record->appendText != 0) {
                strcat(nameBuffer, x3_xcLanguageFolder());
            }
            return nameBuffer;
        }
        record++;
    }
    return result;
}

/* Returns the suffix word of the key-table record whose key matches the id bits of key; 0 when key is 0 or unmatched.
 */
const char *x3_xcKeyRecordSuffix(unsigned int key) {
    u32 recordId = key & XC_KEY_ID_MASK;
    u32 i;
    XcKeyRecord *record;

    if (key == 0) {
        return 0;
    }
    record = x3_gXcKeyRecords;
    for (i = 0; i < XC_KEY_RECORD_COUNT; i++) {
        if (record->key == recordId) {
            return record->suffix;
        }
        record++;
    }
    return 0;
}

/* Writes the name for key into buffer: the record's first string, the packed text when its flag at +0x10 is set, the
 * table string at the key's low 16 bits, then the record's suffix string. Returns buffer, or 0 when key is 0, unmatched
 * or past maxIndex. */
char *x3_xcKeyBuildFilePath(char *buffer, s32 key) {
    s32 index = key & XC_KEY_INDEX_MASK;
    u32 i;
    XcKeyRecord *record;

    buffer[0] = 0;
    if (key == 0) {
        return 0;
    }
    record = x3_gXcKeyRecords;
    for (i = 0; i < XC_KEY_RECORD_COUNT; i++) {
        if (record->key == (key & XC_KEY_ID_MASK)) {
            if (record->maxIndex < index) {
                return 0;
            }
            if (xcKeyEntry(record, index) == 0) {
                return 0;
            }
            strcpy(buffer, record->indexedTable[0]);
            if (record->appendText != 0) {
                strcat(buffer, x3_xcLanguageFolder());
            }
            strcat(buffer, record->indexedTable[index]);
            strcat(buffer, record->suffix);
            return buffer;
        }
        record++;
    }
    return 0;
}

/* Writes the name for key into buffer: the record's first string, the packed text when its flag at +0x10 is set, then
 * suffix and the record's suffix string. Returns buffer, or 0 when key is 0 or unmatched or past maxIndex. */
char *x3_xcKeyBuildNamedPath(char *buffer, int key, const char *suffix) {
    u32 recordId = key & XC_KEY_ID_MASK;
    s32 index = key & XC_KEY_INDEX_MASK;
    u32 i;
    XcKeyRecord *record;

    buffer[0] = 0;
    if (key == 0) {
        return 0;
    }
    record = x3_gXcKeyRecords;
    for (i = 0; i < XC_KEY_RECORD_COUNT; i++) {
        if (record->key == recordId) {
            if (record->maxIndex < index) {
                return 0;
            }
            strcpy(buffer, record->indexedTable[0]);
            if (record->appendText != 0) {
                strcat(buffer, x3_xcLanguageFolder());
            }
            strcat(buffer, suffix);
            strcat(buffer, record->suffix);
            return buffer;
        }
        record++;
    }
    return 0;
}

/* Clears the command block at clearedBlock (0x18 bytes on the console). */
void x3_xcBlockClear(void *clearedBlock) {
    memset(clearedBlock, 0, sizeof(XcLoadCommand));
}

/* Builds the path for key without the language folder (e.g. "ef\esp\cfdef.esp"), for releases such as
 * SLPS-25640 that keep a common effect package directly under ef\esp\ rather than ef\esp\<lang>\.
 * Returns buffer when key belongs to a localized table and resolves to an entry, else 0. */
static char *xcKeyBuildUnlocalizedPath(char *buffer, s32 key) {
    s32 index = key & XC_KEY_INDEX_MASK;
    u32 i;
    XcKeyRecord *record = x3_gXcKeyRecords;

    buffer[0] = 0;
    for (i = 0; i < XC_KEY_RECORD_COUNT; i++, record++) {
        if (record->key == (u32)(key & XC_KEY_ID_MASK)) {
            if (record->appendText == 0 || record->maxIndex < index || xcKeyEntry(record, index) == 0) {
                return 0;
            }
            strcpy(buffer, record->indexedTable[0]);
            strcat(buffer, record->indexedTable[index]);
            strcat(buffer, record->suffix);
            return buffer;
        }
    }
    return 0;
}

/* Resolves the load path of key: the standard path from xcKeyBuildFilePath first, falling back to
 * the unlocalized ef\esp\<name> path for common effect packages when the language subfolder copy is
 * not present in the mounted packs. */
static char *xcResolveLoadPath(char *buffer, s32 key) {
    if (x3_xcKeyBuildFilePath(buffer, key) == 0) {
        return 0;
    }
    if ((u32)(key & XC_KEY_ID_MASK) == XC_KEY_TABLE_EF_ESP && x3_xglCdGetAlignedFileSize(buffer) < 0) {
        char fallback[0x80];

        if (xcKeyBuildUnlocalizedPath(fallback, key) != 0 && x3_xglCdGetAlignedFileSize(fallback) >= 0) {
            strcpy(buffer, fallback);
        }
    }
    return buffer;
}

/* Queues a read of the file named by command->key into command->buffer. Returns 0 when the key has no name, else the
 * result of xglCdReadRecordPrepare. */
int x3_xcLoadFile(XcLoadCommand *command) {
    char name[0x80];
    CdFileRequest fileRequest;

    if (xcResolveLoadPath(name, command->key) == 0) {
        return 0;
    }
    x3_xglCdFileRequestClear(&fileRequest);
    fileRequest.channel = command->channel;
    fileRequest.path = name;
    fileRequest.fileBuffer = command->buffer;
    fileRequest.callback = (command->flags & XC_LOAD_FLAG_TAG_BLOCK) ? x3_xcTagBlockAndNotify : x3_xcRunCompletionCallback;
    fileRequest.callbackParam = command->callbackParam;
    fileRequest.requestFlags = command->flags;
    fileRequest.requestKey = command->key;
    fileRequest.ownerBuffer = command->buffer;
    fileRequest.completionCallback = command->completionCallback;
    return x3_xglCdReadRecordPrepare(&fileRequest);
}

/* Like xcLoadFile, but into a pool block allocated for the file. Returns the block, or 0 when the name, size,
 * allocation or queueing fails. */
void *x3_xcLoadToPool(XcLoadCommand *command) {
    char name[0x80];
    CdFileRequest fileRequest;
    void *fileBuffer;
    s32 fileSize;

    if (xcResolveLoadPath(name, command->key) == 0) {
        return 0;
    }
    fileSize = x3_xglCdGetAlignedFileSize(name);
    if (fileSize < 0) {
        return 0;
    }
    fileBuffer = x3_poolBlockAlloc(fileSize);
    if (fileBuffer == 0) {
        return 0;
    }
    x3_xglCdFileRequestClear(&fileRequest);
    fileRequest.channel = command->channel;
    fileRequest.path = name;
    fileRequest.fileBuffer = fileBuffer;
    fileRequest.callback = x3_xcTagBlockAndNotify;
    fileRequest.callbackParam = command->callbackParam;
    fileRequest.requestFlags = command->flags;
    fileRequest.requestKey = command->key;
    fileRequest.ownerBuffer = fileBuffer;
    fileRequest.completionCallback = command->completionCallback;
    if (x3_xglCdReadRecordPrepare(&fileRequest) == 0) {
        x3_poolBlockFree(fileBuffer);
        return 0;
    }
    return fileBuffer;
}

static char gXcLanguageFolderText[8];

/* Formats the language folder (e.g. "us\") of a file name into gXcLanguageFolderText: the two code bytes of
 * xglGetLanguageCode(0), then a backslash. Returns the buffer. */
char *x3_xcLanguageFolder(void) {
    u32 packed;

    packed = x3_xglGetLanguageCode(0);
    sprintf(gXcLanguageFolderText, "%c%c\\", packed, (packed >> 8) & 0xFFFF);
    return gXcLanguageFolderText;
}

/* Read-completion handler: calls the request's completion callback, when one is set, with the request (see the head
 * of the file). requestRecord is the CdFileRequest the read queue completed. */
void x3_xcRunCompletionCallback(void *requestRecord) {
    CdFileRequest *request = requestRecord;
    void (*completionCallback)(void *);

    completionCallback = request->completionCallback;
    if (completionCallback != 0) {
        completionCallback(request);
    }
}

/* Read-completion handler for pool-backed loads: tags the owner pool block with the request key (tag word 0; it
 * releases nothing), then calls the completion callback with the request. */
void x3_xcTagBlockAndNotify(void *requestRecord) {
    CdFileRequest *request = requestRecord;
    void (*completionCallback)(void *);

    x3_poolBlockTagWordSet(request->ownerBuffer, 0, request->requestKey);
    completionCallback = request->completionCallback;
    if (completionCallback != 0) {
        completionCallback(request);
    }
}

s32 x3_xcDecodeLzShortStream(XcStream *stream);

s32 x3_xcStreamCopy(XcStream *stream);
s32 x3_xcDecodeLz12BitB(XcStream *stream);
s32 x3_xcDecodeLzLongStream(XcStream *stream);
s32 x3_xcDecodeLzTwoBitStream(XcStream *stream);

#define XC_VERSION_COPY 0x0001
#define XC_VERSION_LZ_12BIT 0x0101
#define XC_VERSION_LZ_12BIT_B 0x0201
#define XC_VERSION_LZ_16BIT 0x0301
#define XC_VERSION_LZ_TWO_BIT 0x0401
#define XC_LZ_LITERAL_FLAG 0x80 /* flag-byte bit (MSB first) that marks a literal byte; also selects a short form */

static u32 xcReadU32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

/* PORT: notes the game paths of named txy and esp sections of a top-level Xc container so the
 * texture set and effect loaders resolve them as <base>|txy and <base>|esp (or <base>|esp#<n>)
 * rather than <base>@<offset>, matching games/x3/convert/x3_convert.cpp. */
static void xc_note_sections(const void *envelope, const void *payload, unsigned int payload_size) {
    const u8 *hdr = (const u8 *)envelope;
    const u8 *p = (const u8 *)payload;
    s16 section_count;
    char base[ZGS_LOADED_PATH_BYTES];
    char section_path[ZGS_LOADED_PATH_BYTES + 24];
    size_t name_at = 0x10;
    int esp_count = 0;
    s16 i;

    if (!hdr || !p || payload_size == 0) {
        return;
    }
    if (hdr[0] != 'X' || hdr[1] != 'c' || hdr[0x0E] != 'X' || hdr[0x0F] != 'p') {
        return;
    }
    section_count = (s16)((u16)hdr[0x0C] | ((u16)hdr[0x0D] << 8));
    if (section_count <= 0 || (size_t)section_count * 8u > (size_t)payload_size) {
        return;
    }
    if (zgs_loaded_path(x3_files_system(), envelope, 0x40, base, sizeof(base)) != 0 || strchr(base, '@') != 0) {
        return;
    }
    for (i = 0; i < section_count; i++) {
        size_t length = 0;
        const char *sec_name;
        u32 off, sz;

        while (name_at + length < 0x40 && hdr[name_at + length] != 0) {
            length++;
        }
        if (name_at + length >= 0x40 || length == 0) {
            return;
        }
        sec_name = (const char *)(hdr + name_at);
        name_at += length + 1;

        off = xcReadU32(p + (size_t)i * 8u);
        sz = xcReadU32(p + (size_t)i * 8u + 4u);
        if (sz == 0 || off > payload_size || sz > payload_size - off) {
            continue;
        }
        if (strcmp(sec_name, "txy") == 0) {
            snprintf(section_path, sizeof(section_path), "%s|txy", base);
            zgs_loaded_note(p + off, (size_t)sz, section_path);
        } else if (strcmp(sec_name, "esp") == 0) {
            if (esp_count == 0) {
                snprintf(section_path, sizeof(section_path), "%s|esp", base);
            } else {
                snprintf(section_path, sizeof(section_path), "%s|esp#%d", base, esp_count);
            }
            esp_count++;
            zgs_loaded_note(p + off, (size_t)sz, section_path);
        }
    }
}

/* XC header dispatcher: validates the envelope at request->sourceAddress, builds a local stream (payload, length,
 * destination) and runs the decoder selected by the envelope version; the copied count goes to request->copied and the
 * decoder's result is returned (0 for a bad header or unknown version). */
s32 x3_xcBlockDecode(XcStream *request) {
    XcBlockEnvelope *envelope;
    XcStream stream;
    s32 result;

    envelope = (XcBlockEnvelope *)request->sourceAddress;
    if (envelope->magic != XC_HEADER_MAGIC) {
        return 0;
    }
    x3_xcLocatePayload(&stream.sourceAddress, envelope);
    stream.copyLength = envelope->copyLength;
    stream.destinationAddress = request->destinationAddress;
    stream.unk_0C = request->unk_0C;
    stream.copied = 0;
    switch (envelope->version) {
    case XC_VERSION_COPY: result = x3_xcStreamCopy(&stream); break;
    case XC_VERSION_LZ_12BIT: result = x3_xcDecodeLzShortStream(&stream); break;
    case XC_VERSION_LZ_12BIT_B: result = x3_xcDecodeLz12BitB(&stream); break;
    case XC_VERSION_LZ_16BIT: result = x3_xcDecodeLzLongStream(&stream); break;
    case XC_VERSION_LZ_TWO_BIT: result = x3_xcDecodeLzTwoBitStream(&stream); break;
    default: return 0;
    }
    request->copied = stream.copied;
    if (result != 0 && stream.copied > 0) {
        xc_note_sections(envelope, request->destinationAddress, (unsigned int)stream.copied);
    }
    return result;
}

/* Version-1 block: copies stream->copyLength bytes from the source to the destination and sets stream->copied to that
 * count. Returns 1. */
s32 x3_xcStreamCopy(XcStream *stream) {
    s32 copyLength;
    s32 bytesRemaining;
    u8 *destinationCursor;
    u8 *sourceCursor;
    s32 copiedByte;

    copyLength = stream->copyLength;
    sourceCursor = stream->sourceAddress;
    destinationCursor = stream->destinationAddress;
    bytesRemaining = copyLength - 1;
    if (copyLength != 0) {
        do {
            copiedByte = *sourceCursor;
            sourceCursor += 1;
            bytesRemaining -= 1;
            *destinationCursor = copiedByte;
            destinationCursor += 1;
        } while (bytesRemaining != -1);
    }
    stream->copied = stream->copyLength;
    return 1;
}

/* Fast bit-exact LZSS back-reference copy: uses memcpy when non-overlapping, memset for RLE
 * (offset == 1), 8-byte chunks for offset >= 8, and byte-by-byte fallback for 2..7 byte overlap. */
static inline u8 *xcLzCopy(u8 *destination, u32 offset, s32 length) {
    u8 *backSource = destination - offset;

    if (offset >= (u32)length) {
        memcpy(destination, backSource, (size_t)length);
        return destination + length;
    }
    if (offset == 1) {
        memset(destination, backSource[0], (size_t)length);
        return destination + length;
    }
    if (offset >= 8) {
        while (length >= 8) {
            memcpy(destination, backSource, 8);
            destination += 8;
            backSource += 8;
            length -= 8;
        }
        if (length > 0) {
            memcpy(destination, backSource, (size_t)length);
            destination += length;
        }
        return destination;
    }
    while (length-- != 0) {
        *destination++ = *backSource++;
    }
    return destination;
}

/* LZ-style stream decoder with 12-bit back offsets: each flag byte gives eight items (MSB first). A set bit copies one
 * literal byte; a clear bit reads two bytes holding a 4-bit length (high nibble, plus 3) and a 12-bit offset (0 ends
 * the stream), then copies that many bytes from offset bytes back. The number of bytes written is stored at
 * stream->copied. */
s32 x3_xcDecodeLzShortStream(XcStream *stream) {
    u8 *source = stream->sourceAddress;
    u8 *destination = stream->destinationAddress;
    u32 flags;
    s32 offset;
    s32 written = 0;
    s32 bit;
    s32 length;

    for (;;) {
        flags = *source++;
        for (bit = 7; bit != -1; bit--) {
            if ((flags & XC_LZ_LITERAL_FLAG) != 0) {
                *destination++ = *source++;
                written++;
            } else {
                /* The first byte holds the length (high nibble) and the top four offset bits. */
                offset = *source++;
                length = (offset >> 4) + 3;
                offset = ((offset & 0xF) << 8) | *source++;
                if (offset == 0) {
                    stream->copied = written;
                    return 1;
                }
                written += length;
                destination = xcLzCopy(destination, (u32)offset, length);
            }
            flags <<= 1;
        }
    }
}

/* Version 0x0201 block: the same 12-bit LZ decoder as version 0x0101 (xcDecodeLzShortStream). */
s32 x3_xcDecodeLz12BitB(XcStream *stream) {
    return x3_xcDecodeLzShortStream(stream);
}

/* LZ-style stream decoder with 16-bit back offsets: each flag byte gives eight items (MSB first). A set bit copies one
 * literal byte; a clear bit reads a count byte (0 ends the stream, otherwise length - 1) and a little-endian 16-bit
 * offset, then copies count + 1 bytes from offset + 1 bytes back. The number of bytes written is stored at
 * stream->copied. */
s32 x3_xcDecodeLzLongStream(XcStream *stream) {
    u8 *source = stream->sourceAddress;
    u8 *destination = stream->destinationAddress;
    u32 flags;
    u32 offset;
    s32 written = 0;
    s32 bit;
    s32 length;

    for (;;) {
        flags = *source++;
        for (bit = 7; bit != -1; bit--) {
            if ((flags & XC_LZ_LITERAL_FLAG) != 0) {
                *destination++ = *source++;
                written++;
            } else {
                length = *source++;
                if (length == 0) {
                    stream->copied = written;
                    return 1;
                }
                offset = *source++;
                offset |= *source++ << 8;
                offset += 1;
                length++;
                written += length;
                destination = xcLzCopy(destination, offset, length);
            }
            flags <<= 1;
        }
    }
}

/* LZ-style stream decoder with two-bit codes: each flag byte gives eight bits (MSB first). A set bit copies one literal
 * byte. A clear bit is followed by a type bit: a set type bit reads two bytes whose high nibble plus 3 is the copy
 * length and whose low 12 bits are the offset; a clear type bit reads a count byte (0 ends the stream, otherwise length
 * - 1) and a little-endian 16-bit offset. The copy source is offset + 1 bytes back. The number of bytes written is
 * stored at stream->copied. */
s32 x3_xcDecodeLzTwoBitStream(XcStream *stream) {
    u8 *source = stream->sourceAddress;
    u8 *destination = stream->destinationAddress;
    u32 flags;
    s32 offset;
    s32 written = 0;
    s32 bit;
    s32 length;

    for (;;) {
        flags = *source++;
        for (bit = 7; bit != -1; bit--) {
            if ((flags & XC_LZ_LITERAL_FLAG) != 0) {
                *destination++ = *source++;
                written++;
            } else {
                /* The next flag bit selects the short (12-bit offset) form. */
                flags <<= 1;
                bit--;
                if ((flags & XC_LZ_LITERAL_FLAG) != 0) {
                    /* The first byte holds the length (high nibble) and the top four offset bits. */
                    offset = *source++;
                    length = offset >> 4;
                    offset = (offset & 0xF) << 8;
                    offset |= *source++;
                    length += 3;
                } else {
                    length = *source++;
                    if (length == 0) {
                        stream->copied = written;
                        return 1;
                    }
                    offset = *source++;
                    offset |= *source++ << 8;
                    length++;
                }
                offset += 1;
                written += length;
                destination = xcLzCopy(destination, (u32)offset, length);
            }
            flags <<= 1;
        }
    }
}

/* Selects the payload of an XC block envelope: the long form when useLongForm is set, else the short form. Returns 1
 * when the version word is 1. A bad magic clears the payload and returns 0; a null envelope asserts. */
s32 x3_xcLocatePayload(void *payloadOut, void *block) {
    void **selectedPayload = (void **)payloadOut;
    XcBlockEnvelope *envelope = (XcBlockEnvelope *)block;

    if (envelope == 0) {
        x3_assertFailed("h", "xc_decode.euc.c", 0x17F);
    }
    if (envelope->magic != XC_HEADER_MAGIC) {
        *selectedPayload = 0;
        return 0;
    }
    *selectedPayload = (envelope->useLongForm != 0) ? envelope->longFormPayload : envelope->shortFormPayload;
    if (envelope->version == 1) {
        if (envelope->copyLength > 0) {
            xc_note_sections(envelope, *selectedPayload, (unsigned int)envelope->copyLength);
        }
        return 1;
    }
    return 0;
}


/* .data: the name tables (pointers into the string pool of the other TUs) and the key records (XcKeyRecord). */
extern const char x3_gXcNameMdlMapCf[];
extern const char x3_gXcNameE3CIT01[];
extern const char x3_gXcNameE3CIT02[];
extern const char x3_gXcNameE3CIT03[];
extern const char x3_gXcNameE3CIT04[];
extern const char x3_gXcNameE3CIT05[];
extern const char x3_gXcNameE3CIT06[];
extern const char x3_gXcNameE3CIT07[];
extern const char x3_gXcNameE3CIT08[];
extern const char x3_gXcNameE3CIT09[];
extern const char x3_gXcNameE3CIT10[];
extern const char x3_gXcNameE3CIT11[];
extern const char x3_gXcNameE3DOU01[];
extern const char x3_gXcNameE3DOU02[];
extern const char x3_gXcNameE3DOU03[];
extern const char x3_gXcNameE3DOU04[];
extern const char x3_gXcNameE3DOU05[];
extern const char x3_gXcNameE3DOU06[];
extern const char x3_gXcNameE3DOU07[];
extern const char x3_gXcNameE3DOU08[];
extern const char x3_gXcNameE3DOU09[];
extern const char x3_gXcNameE3DOU10[];
extern const char x3_gXcNameE3DOU11[];
extern const char x3_gXcNameE3DOU12[];
extern const char x3_gXcNameE3DYU01[];
extern const char x3_gXcNameE3DYU02[];
extern const char x3_gXcNameE3DYU03[];
extern const char x3_gXcNameE3DYU04[];
extern const char x3_gXcNameE3DYU05[];
extern const char x3_gXcNameE3DYU06[];
extern const char x3_gXcNameE3DYU07[];
extern const char x3_gXcNameE3DYU08[];
extern const char x3_gXcNameE3DYU09[];
extern const char x3_gXcNameE3DYU10[];
extern const char x3_gXcNameE3DYU11[];
extern const char x3_gXcNameE3DYU12[];
extern const char x3_gXcNameE3DYU13[];
extern const char x3_gXcNameE3ELS01[];
extern const char x3_gXcNameE3ELS02[];
extern const char x3_gXcNameE3ELS03[];
extern const char x3_gXcNameE3ELS04[];
extern const char x3_gXcNameE3ELS05[];
extern const char x3_gXcNameE3ELS06[];
extern const char x3_gXcNameE3ELS07[];
extern const char x3_gXcNameE3ELS08[];
extern const char x3_gXcNameE3ELS09[];
extern const char x3_gXcNameE3ELS10[];
extern const char x3_gXcNameE3HAK01[];
extern const char x3_gXcNameE3HAK02[];
extern const char x3_gXcNameE3HAK03[];
extern const char x3_gXcNameE3HAK04[];
extern const char x3_gXcNameE3HAK05[];
extern const char x3_gXcNameE3HAK06[];
extern const char x3_gXcNameE3HAK07[];
extern const char x3_gXcNameE3HAK08[];
extern const char x3_gXcNameE3HAK09[];
extern const char x3_gXcNameE3HAK10[];
extern const char x3_gXcNameE3HAK11[];
extern const char x3_gXcNameE3HAK12[];
extern const char x3_gXcNameE3HAK13[];
extern const char x3_gXcNameE3HAK14[];
extern const char x3_gXcNameE3HAK15[];
extern const char x3_gXcNameE3HAK16[];
extern const char x3_gXcNameE3HAK17[];
extern const char x3_gXcNameE3HAK18[];
extern const char x3_gXcNameE3HAK19[];
extern const char x3_gXcNameE3HAK20[];
extern const char x3_gXcNameE3HAK21[];
extern const char x3_gXcNameE3HAK22[];
extern const char x3_gXcNameE3HOS01[];
extern const char x3_gXcNameE3HOS02[];
extern const char x3_gXcNameE3HOS03[];
extern const char x3_gXcNameE3HOS04[];
extern const char x3_gXcNameE3HOS05[];
extern const char x3_gXcNameE3HOS06[];
extern const char x3_gXcNameE3HOS07[];
extern const char x3_gXcNameE3HOS08[];
extern const char x3_gXcNameE3HOS09[];
extern const char x3_gXcNameE3HOS10[];
extern const char x3_gXcNameE3HOS11[];
extern const char x3_gXcNameE3HOS12[];
extern const char x3_gXcNameE3HOS13[];
extern const char x3_gXcNameE3HOS14[];
extern const char x3_gXcNameE3HOS15[];
extern const char x3_gXcNameE3HOS16[];
extern const char x3_gXcNameE3HOS17[];
extern const char x3_gXcNameE3HOS18[];
extern const char x3_gXcNameE3HOS19[];
extern const char x3_gXcNameE3HOS20[];
extern const char x3_gXcNameE3HOS21[];
extern const char x3_gXcNameE3HOS22[];
extern const char x3_gXcNameE3HOS23[];
extern const char x3_gXcNameE3HOS24[];
extern const char x3_gXcNameE3HOS25[];
extern const char x3_gXcNameE3KYM01[];
extern const char x3_gXcNameE3KYM02[];
extern const char x3_gXcNameE3KYO01[];
extern const char x3_gXcNameE3KYO02[];
extern const char x3_gXcNameE3KYO03[];
extern const char x3_gXcNameE3KYO04[];
extern const char x3_gXcNameE3KYO05[];
extern const char x3_gXcNameE3KYO06[];
extern const char x3_gXcNameE3KYO07[];
extern const char x3_gXcNameE3MER01[];
extern const char x3_gXcNameE3MER02[];
extern const char x3_gXcNameE3MER03[];
extern const char x3_gXcNameE3MER04[];
extern const char x3_gXcNameE3MER05[];
extern const char x3_gXcNameE3MER06[];
extern const char x3_gXcNameE3MER07[];
extern const char x3_gXcNameE3MIK01[];
extern const char x3_gXcNameE3MIK02[];
extern const char x3_gXcNameE3MIK03[];
extern const char x3_gXcNameE3MIK04[];
extern const char x3_gXcNameE3MIK05[];
extern const char x3_gXcNameE3MIK06[];
extern const char x3_gXcNameE3MIK07[];
extern const char x3_gXcNameE3MIK08[];
extern const char x3_gXcNameE3MIK09[];
extern const char x3_gXcNameE3MIK10[];
extern const char x3_gXcNameE3MIK11[];
extern const char x3_gXcNameE3MIK12[];
extern const char x3_gXcNameE3MIK13[];
extern const char x3_gXcNameE3MIK14[];
extern const char x3_gXcNameE3MIK15[];
extern const char x3_gXcNameE3MIK16[];
extern const char x3_gXcNameE3MIK17[];
extern const char x3_gXcNameE3MIK18[];
extern const char x3_gXcNameE3MIK19[];
extern const char x3_gXcNameE3MIK20[];
extern const char x3_gXcNameE3MIK21[];
extern const char x3_gXcNameE3MIK22[];
extern const char x3_gXcNameE3MIK23[];
extern const char x3_gXcNameE3MIK24[];
extern const char x3_gXcNameE3MIK25[];
extern const char x3_gXcNameE3MOR01[];
extern const char x3_gXcNameE3MOR02[];
extern const char x3_gXcNameE3MOR03[];
extern const char x3_gXcNameE3MOR04[];
extern const char x3_gXcNameE3MOR05[];
extern const char x3_gXcNameE3MOR06[];
extern const char x3_gXcNameE3MOR07[];
extern const char x3_gXcNameE3MOR08[];
extern const char x3_gXcNameE3MOR09[];
extern const char x3_gXcNameE3MOR10[];
extern const char x3_gXcNameE3MOR11[];
extern const char x3_gXcNameE3MOR12[];
extern const char x3_gXcNameE3MOR13[];
extern const char x3_gXcNameE3MOR14[];
extern const char x3_gXcNameE3MOR15[];
extern const char x3_gXcNameE3MOR16[];
extern const char x3_gXcNameE3MOR17[];
extern const char x3_gXcNameE3MUJ01[];
extern const char x3_gXcNameE3MUJ02[];
extern const char x3_gXcNameE3MUJ03[];
extern const char x3_gXcNameE3MUJ04[];
extern const char x3_gXcNameE3MUJ05[];
extern const char x3_gXcNameE3RAV01[];
extern const char x3_gXcNameE3RAV02[];
extern const char x3_gXcNameE3RAV03[];
extern const char x3_gXcNameE3RAV04[];
extern const char x3_gXcNameE3RAV05[];
extern const char x3_gXcNameE3RAV06[];
extern const char x3_gXcNameE3RAV07[];
extern const char x3_gXcNameE3RAV08[];
extern const char x3_gXcNameE3RAV09[];
extern const char x3_gXcNameE3RAV10[];
extern const char x3_gXcNameE3RAV11[];
extern const char x3_gXcNameE3RAV12[];
extern const char x3_gXcNameE3RAV13[];
extern const char x3_gXcNameE3RAV14[];
extern const char x3_gXcNameE3RAV15[];
extern const char x3_gXcNameE3RAV16[];
extern const char x3_gXcNameE3RAV17[];
extern const char x3_gXcNameE3RAV18[];
extern const char x3_gXcNameE3RAV19[];
extern const char x3_gXcNameE3RAV20[];
extern const char x3_gXcNameE3RAV21[];
extern const char x3_gXcNameE3RAV22[];
extern const char x3_gXcNameE3RAV23[];
extern const char x3_gXcNameE3REN01[];
extern const char x3_gXcNameE3REN02[];
extern const char x3_gXcNameE3REN03[];
extern const char x3_gXcNameE3REN04[];
extern const char x3_gXcNameE3REN05[];
extern const char x3_gXcNameE3REN06[];
extern const char x3_gXcNameE3REN07[];
extern const char x3_gXcNameE3REN08[];
extern const char x3_gXcNameE3REN09[];
extern const char x3_gXcNameE3REN10[];
extern const char x3_gXcNameE3REN11[];
extern const char x3_gXcNameE3REN12[];
extern const char x3_gXcNameE3REN13[];
extern const char x3_gXcNameE3REN14[];
extern const char x3_gXcNameE3REN15[];
extern const char x3_gXcNameE3REN16[];
extern const char x3_gXcNameE3REN17[];
extern const char x3_gXcNameE3REN18[];
extern const char x3_gXcNameE3SYU01[];
extern const char x3_gXcNameE3SYU02[];
extern const char x3_gXcNameE3SYU03[];
extern const char x3_gXcNameE3SYU04[];
extern const char x3_gXcNameE3SYU05[];
extern const char x3_gXcNameE3SYU06[];
extern const char x3_gXcNameE3SYU07[];
extern const char x3_gXcNameE3SYU08[];
extern const char x3_gXcNameE3SYU09[];
extern const char x3_gXcNameE3SYU10[];
extern const char x3_gXcNameE3SYU11[];
extern const char x3_gXcNameE3SYU12[];
extern const char x3_gXcNameE3SYU13[];
extern const char x3_gXcNameE3SYU14[];
extern const char x3_gXcNameE3SYU15[];
extern const char x3_gXcNameE3UMD01[];
extern const char x3_gXcNameE3UMD02[];
extern const char x3_gXcNameE3UMD03[];
extern const char x3_gXcNameE3UMD04[];
extern const char x3_gXcNameE3UMD05[];
extern const char x3_gXcNameE3UMD06[];
extern const char x3_gXcNameE3UMD07[];
extern const char x3_gXcNameE3UMD08[];
extern const char x3_gXcNameE3UMD09[];
extern const char x3_gXcNameE3UMD10[];
extern const char x3_gXcNameE3ZCF01[];
extern const char x3_gXcNameE3ZCF02[];
extern const char x3_gXcNameE3ZCF03[];
extern const char x3_gXcNameE3ZCF04[];
extern const char x3_gXcNameE3ZCF05[];
extern const char x3_gXcNameE3ZCF06[];
extern const char x3_gXcNameE3ZCF07[];
extern const char x3_gXcNameE3ZCF08[];
extern const char x3_gXcNameE3ZCF09[];
extern const char x3_gXcNameE3ZCF10[];
extern const char x3_gXcNameE3ZCF11[];
extern const char x3_gXcNameE3ZCF12[];
extern const char x3_gXcNameE3ZCF13[];
extern const char x3_gXcNameE3ZCF14[];
extern const char x3_gXcNameE3ZCF15[];
extern const char x3_gXcNameE3ZCF16[];
extern const char x3_gXcNameE3ZDA01[];
extern const char x3_gXcNameE3ZDA02[];
extern const char x3_gXcNameE3ZDA03[];
extern const char x3_gXcNameE3ZDA04[];
extern const char x3_gXcNameE3ZDA05[];
extern const char x3_gXcNameE3ZDA06[];
extern const char x3_gXcNameE3ZDA07[];
extern const char x3_gXcNameE3ZDA08[];
extern const char x3_gXcNameE3ZDA09[];
extern const char x3_gXcNameE3ZDA10[];
extern const char x3_gXcNameE3ZDA11[];
extern const char x3_gXcNameE3ZDA12[];
extern const char x3_gXcNameE3ZDA13[];
extern const char x3_gXcNameE3ZDA14[];
extern const char x3_gXcNameE3ZDA15[];
extern const char x3_gXcNameE3ZDA16[];
extern const char x3_gXcNameE3ZDA17[];
extern const char x3_gXcNameE3ZDA18[];
extern const char x3_gXcNameE3ZDA19[];
extern const char x3_gXcNameE3ZDA20[];
extern const char x3_gXcNameE3ZDA21[];
extern const char x3_gXcNameE3ZDA22[];
extern const char x3_gXcNameE3MEV01[];
extern const char x3_gXcNameE3MEV02[];
extern const char x3_gXcNameE3MEV03[];
extern const char x3_gXcNameE3MEV04[];
extern const char x3_gXcNameE3MEV05[];
extern const char x3_gXcNameE3MEV06[];
extern const char x3_gXcNameE3MEV07[];
extern const char x3_gXcNameE3MEV08[];
extern const char x3_gXcNameE3MEV09[];
extern const char x3_gXcNameE3MEV10[];
extern const char x3_gXcNameE3MEV11[];
extern const char x3_gXcNameE3MEV12[];
extern const char x3_gXcNameE3MEV13[];
extern const char x3_gXcNameE3MEV14[];
extern const char x3_gXcNameE3MEV15[];
extern const char x3_gXcNameE3MEV16[];
extern const char x3_gXcNameE3MEV17[];
extern const char x3_gXcNameE3MEV18[];
extern const char x3_gXcNameE3MEV19[];
extern const char x3_gXcNameE3MEV20[];
extern const char x3_gXcNameE3MEV21[];
extern const char x3_gXcNameE3MEV22[];
extern const char x3_gXcNameE3MEV23[];
extern const char x3_gXcNameMdlMapBat[];
extern const char x3_gXcNameBatleBg[];
extern const char x3_gXcNameUMDB01[];
extern const char x3_gXcNameUMDB02[];
extern const char x3_gXcNameUMDB03[];
extern const char x3_gXcNameUMDB04[];
extern const char x3_gXcNameSPCB01[];
extern const char x3_gXcNameMUJB01[];
extern const char x3_gXcNameELSB01[];
extern const char x3_gXcNameZDAB01[];
extern const char x3_gXcNameZDAB02[];
extern const char x3_gXcNameZDAB03[];
extern const char x3_gXcNameZDAB04[];
extern const char x3_gXcNameZDAB05[];
extern const char x3_gXcNameRENB01[];
extern const char x3_gXcNameRENB02[];
extern const char x3_gXcNameRENB03[];
extern const char x3_gXcNameMORB01[];
extern const char x3_gXcNameMORB02[];
extern const char x3_gXcNameMORB03[];
extern const char x3_gXcNameKYOB01[];
extern const char x3_gXcNameKYOB02[];
extern const char x3_gXcNameDOUB01[];
extern const char x3_gXcNameDOUB02[];
extern const char x3_gXcNameCITB01[];
extern const char x3_gXcNameHOSB01[];
extern const char x3_gXcNameHOSB02[];
extern const char x3_gXcNameHOSB03[];
extern const char x3_gXcNameHOSB04[];
extern const char x3_gXcNameHOSB05[];
extern const char x3_gXcNameHOSB06[];
extern const char x3_gXcNameHOSB07[];
extern const char x3_gXcNameHOSB08[];
extern const char x3_gXcNameRAVB01[];
extern const char x3_gXcNameRAVB02[];
extern const char x3_gXcNameRAVB03[];
extern const char x3_gXcNameRAVB04[];
extern const char x3_gXcNameMERB01[];
extern const char x3_gXcNameMERB02[];
extern const char x3_gXcNameMERB03[];
extern const char x3_gXcNameDYUB01[];
extern const char x3_gXcNameDYUB02[];
extern const char x3_gXcNameDYUB03[];
extern const char x3_gXcNameHAKB01[];
extern const char x3_gXcNameHAKB02[];
extern const char x3_gXcNameHAKB03[];
extern const char x3_gXcNameHAKB04[];
extern const char x3_gXcNameHAKB05[];
extern const char x3_gXcNameHAKB06[];
extern const char x3_gXcNameHAKB07[];
extern const char x3_gXcNameHAKB08[];
extern const char x3_gXcNameHAKB09[];
extern const char x3_gXcNameHAKB10[];
extern const char x3_gXcNameHAKB11[];
extern const char x3_gXcNameHAKB12[];
extern const char x3_gXcNameHAKB13[];
extern const char x3_gXcNameMIKB01[];
extern const char x3_gXcNameMIKB02[];
extern const char x3_gXcNameMIKB03[];
extern const char x3_gXcNameMIKB04[];
extern const char x3_gXcNameMIKB05[];
extern const char x3_gXcNameMIKB06[];
extern const char x3_gXcNameMIKB07[];
extern const char x3_gXcNameMIKB08[];
extern const char x3_gXcNameMIKB09[];
extern const char x3_gXcNameMIKB10[];
extern const char x3_gXcNameMIKB11[];
extern const char x3_gXcNameMIKB12[];
extern const char x3_gXcNameMIKB13[];
extern const char x3_gXcNameBSPB01[];
extern const char x3_gCfPathPrefixText[];
extern const char x3_gXcNameMdlMapCfTst[];
extern const char x3_gXcNameMdlMapCfChk[];
extern const char x3_gXcNameMdlChrPc[];
extern const char x3_gXcNameC3shion00[];
extern const char x3_gXcNameC3shion01[];
extern const char x3_gXcNameC3shion02[];
extern const char x3_gXcNameC3shion03[];
extern const char x3_gXcNameC3shion04[];
extern const char x3_gXcNameC3shion05[];
extern const char x3_gXcNameC3shion06[];
extern const char x3_gXcNameC3shion07[];
extern const char x3_gXcNameC3shion08[];
extern const char x3_gXcNameC3shion09[];
extern const char x3_gXcNameC3shion10[];
extern const char x3_gXcNameC3shion11[];
extern const char x3_gXcNameC3shion12[];
extern const char x3_gXcNameC3shion13[];
extern const char x3_gXcNameC3shion99[];
extern const char x3_gXcNameC3kosmos00[];
extern const char x3_gXcNameC3kosmos01[];
extern const char x3_gXcNameC3kosmos02[];
extern const char x3_gXcNameC3kosmos03[];
extern const char x3_gXcNameC3kosmos04[];
extern const char x3_gXcNameC3kosmos05[];
extern const char x3_gXcNameC3kosmos06[];
extern const char x3_gXcNameC3kosmos07[];
extern const char x3_gXcNameC3momo00[];
extern const char x3_gXcNameC3momo01[];
extern const char x3_gXcNameC3jr00[];
extern const char x3_gXcNameC3jr01[];
extern const char x3_gXcNameC3jr02[];
extern const char x3_gXcNameC3jr99[];
extern const char x3_gXcNameC3jin00[];
extern const char x3_gXcNameC3jin01[];
extern const char x3_gXcNameC3jin02[];
extern const char x3_gXcNameC3chaos00[];
extern const char x3_gXcNameC3chaos01[];
extern const char x3_gXcNameC3chaos02[];
extern const char x3_gXcNameC3ziggy00[];
extern const char x3_gXcNameC3ziggy01[];
extern const char x3_gXcNameC3allen00[];
extern const char x3_gXcNameC3allen01[];
extern const char x3_gXcNameC3allen02[];
extern const char x3_gXcNameC3canan00[];
extern const char x3_gXcNameC3miyuki00[];
extern const char x3_gXcNameC3miyuki01[];
extern const char x3_gXcNameC3shionH00[];
extern const char x3_gXcNameC3shionH04[];
extern const char x3_gXcNameC3shionH05[];
extern const char x3_gXcNameC3shionH06[];
extern const char x3_gXcNameC3shionH09[];
extern const char x3_gXcNameC3kosmosH00[];
extern const char x3_gXcNameC3kosmosH01[];
extern const char x3_gXcNameC3kosmosH04[];
extern const char x3_gXcNameC3kosmosH05[];
extern const char x3_gXcNameC3kosmosH06[];
extern const char x3_gXcNameC3kosmosH07[];
extern const char x3_gXcNameC3jrH00[];
extern const char x3_gXcNameC3jrH01[];
extern const char x3_gXcNameC3jrH02[];
extern const char x3_gXcNameC3jinH00[];
extern const char x3_gXcNameC3jinH01[];
extern const char x3_gXcNameC3jinH02[];
extern const char x3_gXcNameC3chaosH00[];
extern const char x3_gXcNameC3chaosH01[];
extern const char x3_gXcNameC3chaosH02[];
extern const char x3_gXcNameC3ziggyH00[];
extern const char x3_gXcNameC3ziggyH01[];
extern const char x3_gXcNameC3allenH00[];
extern const char x3_gXcNameC3allenH01[];
extern const char x3_gXcNameC3allenH03[];
extern const char x3_gXcNameC3allen03[];
extern const char x3_gXcNameC3momoH00[];
extern const char x3_gXcNameC3momoH01[];
extern const char x3_gXcNameC3kosmos17[];
extern const char x3_gXcNameMdlChrNpc[];
extern const char x3_gXcNameC3kebin00[];
extern const char x3_gXcNameC3kebin01[];
extern const char x3_gXcNameC3kebin02[];
extern const char x3_gXcNameC3kebin03[];
extern const char x3_gXcNameC3kebin04[];
extern const char x3_gXcNameC3kebin05[];
extern const char x3_gXcNameC3kebin06[];
extern const char x3_gXcNameC3kebin07[];
extern const char x3_gXcNameC3kemam00[];
extern const char x3_gXcNameC3kemam01[];
extern const char x3_gXcNameC3voyager00[];
extern const char x3_gXcNameC3voyager01[];
extern const char x3_gXcNameC3albelt00[];
extern const char x3_gXcNameC3albelt01[];
extern const char x3_gXcNameC3virgil00[];
extern const char x3_gXcNameC3virgil01[];
extern const char x3_gXcNameC3virgil04[];
extern const char x3_gXcNameC3virgil02[];
extern const char x3_gXcNameC3virgil03[];
extern const char x3_gXcNameC3teros00[];
extern const char x3_gXcNameC3virhelm00[];
extern const char x3_gXcNameC3virhelm01[];
extern const char x3_gXcNameC3doctus00[];
extern const char x3_gXcNameC3nephilim00[];
extern const char x3_gXcNameC3nephilim01[];
extern const char x3_gXcNameC3abel00[];
extern const char x3_gXcNameC3abel01[];
extern const char x3_gXcNameC3abel02[];
extern const char x3_gXcNameC3marglis00[];
extern const char x3_gXcNameC3marglis01[];
extern const char x3_gXcNameC3pelegri00[];
extern const char x3_gXcNameC3pelegri01[];
extern const char x3_gXcNameC3richard00[];
extern const char x3_gXcNameC3hermann00[];
extern const char x3_gXcNameC3sellers00[];
extern const char x3_gXcNameC3hynlin00[];
extern const char x3_gXcNameC3sergius00[];
extern const char x3_gXcNameC3togashi00[];
extern const char x3_gXcNameC3yuri00[];
extern const char x3_gXcNameC3joachim00[];
extern const char x3_gXcNameC3joachim01[];
extern const char x3_gXcNameC3gaignun00[];
extern const char x3_gXcNameC3gaignun01[];
extern const char x3_gXcNameC3gaignun02[];
extern const char x3_gXcNameC3gaignun03[];
extern const char x3_gXcNameC3yuriev00[];
extern const char x3_gXcNameC3yuriev01[];
extern const char x3_gXcNameC3mary00[];
extern const char x3_gXcNameC3shelley00[];
extern const char x3_gXcNameC3citren00[];
extern const char x3_gXcNameC3sakura00[];
extern const char x3_gXcNameC3tonny00[];
extern const char x3_gXcNameC3hammer00[];
extern const char x3_gXcNameC3mathews00[];
extern const char x3_gXcNameC3febronia00[];
extern const char x3_gXcNameC3febronia01[];
extern const char x3_gXcNameC3maria00[];
extern const char x3_gXcNameC3hakase00[];
extern const char x3_gXcNameC3scott00[];
extern const char x3_gXcNameC3shidad00[];
extern const char x3_gXcNameC3shimam00[];
extern const char x3_gXcNameC3helmer00[];
extern const char x3_gXcNameC3mai00[];
extern const char x3_gXcNameC3aizen00[];
extern const char x3_gXcNameC3virhelmH00[];
extern const char x3_gXcNameC3voyagerH01[];
extern const char x3_gXcNameC3albeltH00[];
extern const char x3_gXcNameC3gaignunH00[];
extern const char x3_gXcNameC3gaignunH01[];
extern const char x3_gXcNameC3gaignunH02[];
extern const char x3_gXcNameC3kebinH01[];
extern const char x3_gXcNameC3kebinH02[];
extern const char x3_gXcNameC3kebinH03[];
extern const char x3_gXcNameC3kebinH07[];
extern const char x3_gXcNameC3yurievH00[];
extern const char x3_gXcNameC3yurievH01[];
extern const char x3_gXcNameC3terosH00[];
extern const char x3_gXcNameC3febroniaH00[];
extern const char x3_gXcNameC3marglisH00[];
extern const char x3_gXcNameC3virgilH01[];
extern const char x3_gXcNameC3virgilH02[];
extern const char x3_gXcNameC3virgilH03[];
extern const char x3_gXcNameC3virgilH04[];
extern const char x3_gXcNameMdlChrCfn[];
extern const char x3_gXcNameC3kereal00[];
extern const char x3_gXcNameC3gfgsol00[];
extern const char x3_gXcNameC3gfgsol01[];
extern const char x3_gXcNameC3zoharm00[];
extern const char x3_gXcNameC3zoharm01[];
extern const char x3_gXcNameC3zoharm02[];
extern const char x3_gXcNameC3zoharm03[];
extern const char x3_gXcNameC3zoharf00[];
extern const char x3_gXcNameC3zoharf01[];
extern const char x3_gXcNameC3zoharf02[];
extern const char x3_gXcNameC3uticrem00[];
extern const char x3_gXcNameC3uticrem01[];
extern const char x3_gXcNameC3uticrem02[];
extern const char x3_gXcNameC3uticref00[];
extern const char x3_gXcNameC3uticref01[];
extern const char x3_gXcNameC3uticref02[];
extern const char x3_gXcNameC3vecm00[];
extern const char x3_gXcNameC3vecm01[];
extern const char x3_gXcNameC3vecm02[];
extern const char x3_gXcNameC3vecm03[];
extern const char x3_gXcNameC3vecm04[];
extern const char x3_gXcNameC3vecf00[];
extern const char x3_gXcNameC3vecf01[];
extern const char x3_gXcNameC3vecf02[];
extern const char x3_gXcNameC3vecf03[];
extern const char x3_gXcNameC3vecf04[];
extern const char x3_gXcNameC3gfgm00[];
extern const char x3_gXcNameC3gfgm01[];
extern const char x3_gXcNameC3gfgm02[];
extern const char x3_gXcNameC3gfgm03[];
extern const char x3_gXcNameC3gfgm04[];
extern const char x3_gXcNameC3gfgf00[];
extern const char x3_gXcNameC3gfgf01[];
extern const char x3_gXcNameC3gfgf02[];
extern const char x3_gXcNameC3gfgf03[];
extern const char x3_gXcNameC3gfgf04[];
extern const char x3_gXcNameC3urtvm00[];
extern const char x3_gXcNameC3uticm00[];
extern const char x3_gXcNameC3uticm01[];
extern const char x3_gXcNameC3uticm02[];
extern const char x3_gXcNameC3hyaku00[];
extern const char x3_gXcNameC3gfgass00[];
extern const char x3_gXcNameC3gfgass01[];
extern const char x3_gXcNameC3gfgass02[];
extern const char x3_gXcNameC3dum00[];
extern const char x3_gXcNameC3dum01[];
extern const char x3_gXcNameC3dum02[];
extern const char x3_gXcNameC3dum03[];
extern const char x3_gXcNameC3duf00[];
extern const char x3_gXcNameC3duf01[];
extern const char x3_gXcNameC3duf02[];
extern const char x3_gXcNameC3realm00[];
extern const char x3_gXcNameC3realf00[];
extern const char x3_gXcNameC3brealm00[];
extern const char x3_gXcNameC3brealm01[];
extern const char x3_gXcNameC3brealm02[];
extern const char x3_gXcNameC3brealm03[];
extern const char x3_gXcNameC3engm00[];
extern const char x3_gXcNameC3engm01[];
extern const char x3_gXcNameC3engm02[];
extern const char x3_gXcNameC3yurim00[];
extern const char x3_gXcNameC3yurim01[];
extern const char x3_gXcNameC3yurim02[];
extern const char x3_gXcNameC3pelesol00[];
extern const char x3_gXcNameC3pelesol01[];
extern const char x3_gXcNameC3pelesol02[];
extern const char x3_gXcNameC3pelesol03[];
extern const char x3_gXcNameC3pelesol04[];
extern const char x3_gXcNameC3pelesol05[];
extern const char x3_gXcNameMdlChrCit[];
extern const char x3_gXcNameC3rekidm100[];
extern const char x3_gXcNameC3rekidf100[];
extern const char x3_gXcNameC3reboy100[];
extern const char x3_gXcNameC3reboy200[];
extern const char x3_gXcNameC3regirl100[];
extern const char x3_gXcNameC3regirl200[];
extern const char x3_gXcNameC3reman100[];
extern const char x3_gXcNameC3rewoman100[];
extern const char x3_gXcNameC3reoldm100[];
extern const char x3_gXcNameC3reoldf100[];
extern const char x3_gXcNameC3mikidm100[];
extern const char x3_gXcNameC3mikidf100[];
extern const char x3_gXcNameC3miboy100[];
extern const char x3_gXcNameC3miboy200[];
extern const char x3_gXcNameC3migirl100[];
extern const char x3_gXcNameC3migirl200[];
extern const char x3_gXcNameC3miman100[];
extern const char x3_gXcNameC3miwoman100[];
extern const char x3_gXcNameC3mioldm100[];
extern const char x3_gXcNameC3mioldf100[];
extern const char x3_gXcNameC3kidm100[];
extern const char x3_gXcNameC3kidm101[];
extern const char x3_gXcNameC3kidm200[];
extern const char x3_gXcNameC3kidm201[];
extern const char x3_gXcNameC3kidm300[];
extern const char x3_gXcNameC3kidf100[];
extern const char x3_gXcNameC3kidf101[];
extern const char x3_gXcNameC3kidf200[];
extern const char x3_gXcNameC3kidf201[];
extern const char x3_gXcNameC3kidf300[];
extern const char x3_gXcNameC3boy100[];
extern const char x3_gXcNameC3boy101[];
extern const char x3_gXcNameC3boy200[];
extern const char x3_gXcNameC3boy201[];
extern const char x3_gXcNameC3boy300[];
extern const char x3_gXcNameC3boy301[];
extern const char x3_gXcNameC3boy400[];
extern const char x3_gXcNameC3boy401[];
extern const char x3_gXcNameC3boy500[];
extern const char x3_gXcNameC3boy501[];
extern const char x3_gXcNameC3boy600[];
extern const char x3_gXcNameC3boy601[];
extern const char x3_gXcNameC3girl100[];
extern const char x3_gXcNameC3girl101[];
extern const char x3_gXcNameC3girl200[];
extern const char x3_gXcNameC3girl201[];
extern const char x3_gXcNameC3girl300[];
extern const char x3_gXcNameC3girl301[];
extern const char x3_gXcNameC3girl400[];
extern const char x3_gXcNameC3girl401[];
extern const char x3_gXcNameC3girl500[];
extern const char x3_gXcNameC3girl501[];
extern const char x3_gXcNameC3man100[];
extern const char x3_gXcNameC3man101[];
extern const char x3_gXcNameC3man200[];
extern const char x3_gXcNameC3man201[];
extern const char x3_gXcNameC3man300[];
extern const char x3_gXcNameC3man301[];
extern const char x3_gXcNameC3man400[];
extern const char x3_gXcNameC3man401[];
extern const char x3_gXcNameC3woman100[];
extern const char x3_gXcNameC3woman101[];
extern const char x3_gXcNameC3woman200[];
extern const char x3_gXcNameC3woman201[];
extern const char x3_gXcNameC3woman300[];
extern const char x3_gXcNameC3woman301[];
extern const char x3_gXcNameC3woman400[];
extern const char x3_gXcNameC3woman401[];
extern const char x3_gXcNameC3oldm100[];
extern const char x3_gXcNameC3oldm101[];
extern const char x3_gXcNameC3oldm200[];
extern const char x3_gXcNameC3oldm201[];
extern const char x3_gXcNameC3oldf100[];
extern const char x3_gXcNameC3oldf101[];
extern const char x3_gXcNameC3oldf200[];
extern const char x3_gXcNameC3oldf201[];
extern const char x3_gXcNameC3rorbo00[];
extern const char x3_gXcNameC3rorbo01[];
extern const char x3_gXcNameC3rorbo02[];
extern const char x3_gXcNameC3ukun00[];
extern const char x3_gXcNameC3kitten00[];
extern const char x3_gXcNameC3cat00[];
extern const char x3_gXcNameC3dog00[];
extern const char x3_gXcNameC3rat00[];
extern const char x3_gXcNameC3abby00[];
extern const char x3_gXcNameC3saru00[];
extern const char x3_gXcNameC3egirl00[];
extern const char x3_gXcNameMdlObj[];
extern const char x3_gXcNameE3obj000[];
extern const char x3_gXcNameE3obj001[];
extern const char x3_gXcNameE3obj002[];
extern const char x3_gXcNameE3obj003[];
extern const char x3_gXcNameE3obj004[];
extern const char x3_gXcNameE3obj005[];
extern const char x3_gXcNameE3obj006[];
extern const char x3_gXcNameE3obj007[];
extern const char x3_gXcNameE3obj008[];
extern const char x3_gXcNameE3obj009[];
extern const char x3_gXcNameE3obj010[];
extern const char x3_gXcNameE3obj011[];
extern const char x3_gXcNameE3obj012[];
extern const char x3_gXcNameE3obj013[];
extern const char x3_gXcNameE3obj014[];
extern const char x3_gXcNameE3obj015[];
extern const char x3_gXcNameE3obj016[];
extern const char x3_gXcNameE3obj017[];
extern const char x3_gXcNameE3obj018[];
extern const char x3_gXcNameE3obj019[];
extern const char x3_gXcNameE3obj020[];
extern const char x3_gXcNameE3obj020a[];
extern const char x3_gXcNameE3obj020b[];
extern const char x3_gXcNameE3obj020c[];
extern const char x3_gXcNameE3obj020d[];
extern const char x3_gXcNameE3obj021[];
extern const char x3_gXcNameE3obj022[];
extern const char x3_gXcNameE3obj023[];
extern const char x3_gXcNameE3obj024[];
extern const char x3_gXcNameE3obj025[];
extern const char x3_gXcNameE3obj026[];
extern const char x3_gXcNameE3obj027[];
extern const char x3_gXcNameE3obj028[];
extern const char x3_gXcNameE3obj029[];
extern const char x3_gXcNameE3obj030[];
extern const char x3_gXcNameE3obj031[];
extern const char x3_gXcNameE3obj032[];
extern const char x3_gXcNameE3obj033[];
extern const char x3_gXcNameE3obj034[];
extern const char x3_gXcNameE3obj035[];
extern const char x3_gXcNameE3obj036[];
extern const char x3_gXcNameE3obj037[];
extern const char x3_gXcNameE3obj038[];
extern const char x3_gXcNameE3obj039[];
extern const char x3_gXcNameE3obj040[];
extern const char x3_gXcNameE3obj041[];
extern const char x3_gXcNameE3obj042[];
extern const char x3_gXcNameE3obj043[];
extern const char x3_gXcNameE3obj044[];
extern const char x3_gXcNameE3obj045[];
extern const char x3_gXcNameE3obj046[];
extern const char x3_gXcNameE3obj047[];
extern const char x3_gXcNameE3obj048[];
extern const char x3_gXcNameE3obj049[];
extern const char x3_gXcNameE3obj050[];
extern const char x3_gXcNameE3obj051[];
extern const char x3_gXcNameE3obj052[];
extern const char x3_gXcNameE3obj053[];
extern const char x3_gXcNameE3obj054[];
extern const char x3_gXcNameE3obj055[];
extern const char x3_gXcNameE3obj056[];
extern const char x3_gXcNameE3obj057[];
extern const char x3_gXcNameE3obj058[];
extern const char x3_gXcNameE3obj059[];
extern const char x3_gXcNameE3obj060[];
extern const char x3_gXcNameE3obj061[];
extern const char x3_gXcNameE3obj062[];
extern const char x3_gXcNameE3obj063[];
extern const char x3_gXcNameE3obj064[];
extern const char x3_gXcNameE3obj065[];
extern const char x3_gXcNameE3obj066[];
extern const char x3_gXcNameE3obj067[];
extern const char x3_gXcNameE3obj068a[];
extern const char x3_gXcNameE3obj068ab[];
extern const char x3_gXcNameE3obj068b[];
extern const char x3_gXcNameE3obj068bb[];
extern const char x3_gXcNameE3obj068c[];
extern const char x3_gXcNameE3obj068cb[];
extern const char x3_gXcNameE3obj068d[];
extern const char x3_gXcNameE3obj068e[];
extern const char x3_gXcNameE3obj068eb[];
extern const char x3_gXcNameE3obj068f[];
extern const char x3_gXcNameE3obj068fb[];
extern const char x3_gXcNameE3obj069a[];
extern const char x3_gXcNameE3obj069ab[];
extern const char x3_gXcNameE3obj069b[];
extern const char x3_gXcNameE3obj069c[];
extern const char x3_gXcNameE3obj069d[];
extern const char x3_gXcNameE3obj069db[];
extern const char x3_gXcNameE3obj069e[];
extern const char x3_gXcNameE3obj069eb[];
extern const char x3_gXcNameE3obj069f[];
extern const char x3_gXcNameE3obj069fb[];
extern const char x3_gXcNameE3obj070a[];
extern const char x3_gXcNameE3obj070ab[];
extern const char x3_gXcNameE3obj070b[];
extern const char x3_gXcNameE3obj070c[];
extern const char x3_gXcNameE3obj070d[];
extern const char x3_gXcNameE3obj070db[];
extern const char x3_gXcNameE3obj070e[];
extern const char x3_gXcNameE3obj070f[];
extern const char x3_gXcNameE3obj070fb[];
extern const char x3_gXcNameE3obj071a[];
extern const char x3_gXcNameE3obj071b[];
extern const char x3_gXcNameE3obj072[];
extern const char x3_gXcNameE3obj073[];
extern const char x3_gXcNameE3obj074[];
extern const char x3_gXcNameE3obj075[];
extern const char x3_gXcNameE3obj076[];
extern const char x3_gXcNameE3obj077[];
extern const char x3_gXcNameE3obj078[];
extern const char x3_gXcNameE3obj079[];
extern const char x3_gXcNameE3obj080[];
extern const char x3_gXcNameE3obj081[];
extern const char x3_gXcNameE3obj082[];
extern const char x3_gXcNameE3obj083[];
extern const char x3_gXcNameE3obj084[];
extern const char x3_gXcNameE3obj085[];
extern const char x3_gXcNameE3obj086[];
extern const char x3_gXcNameE3obj087[];
extern const char x3_gXcNameE3obj088[];
extern const char x3_gXcNameE3obj089[];
extern const char x3_gXcNameE3obj090[];
extern const char x3_gXcNameE3obj091[];
extern const char x3_gXcNameE3obj092[];
extern const char x3_gXcNameE3obj093[];
extern const char x3_gXcNameE3obj094[];
extern const char x3_gXcNameE3obj095[];
extern const char x3_gXcNameE3obj096[];
extern const char x3_gXcNameE3obj097[];
extern const char x3_gXcNameE3obj098[];
extern const char x3_gXcNameE3obj099[];
extern const char x3_gXcNameE3obj100[];
extern const char x3_gXcNameE3obj101[];
extern const char x3_gXcNameE3obj102[];
extern const char x3_gXcNameE3obj103[];
extern const char x3_gXcNameE3obj104[];
extern const char x3_gXcNameE3obj105[];
extern const char x3_gXcNameE3obj106[];
extern const char x3_gXcNameE3obj107[];
extern const char x3_gXcNameE3obj108[];
extern const char x3_gXcNameE3obj109[];
extern const char x3_gXcNameE3obj110[];
extern const char x3_gXcNameE3obj111[];
extern const char x3_gXcNameE3obj112[];
extern const char x3_gXcNameE3obj113[];
extern const char x3_gXcNameE3obj114[];
extern const char x3_gXcNameE3obj115[];
extern const char x3_gXcNameE3obj116[];
extern const char x3_gXcNameE3obj117[];
extern const char x3_gXcNameE3obj118[];
extern const char x3_gXcNameE3obj119[];
extern const char x3_gXcNameE3obj120[];
extern const char x3_gXcNameE3obj121[];
extern const char x3_gXcNameE3obj122[];
extern const char x3_gXcNameE3obj123[];
extern const char x3_gXcNameE3obj124[];
extern const char x3_gXcNameE3obj125[];
extern const char x3_gXcNameE3obj125b[];
extern const char x3_gXcNameE3obj126[];
extern const char x3_gXcNameE3obj127[];
extern const char x3_gXcNameE3obj128[];
extern const char x3_gXcNameE3obj129[];
extern const char x3_gXcNameE3obj130[];
extern const char x3_gXcNameE3obj131[];
extern const char x3_gXcNameE3obj132[];
extern const char x3_gXcNameE3obj133[];
extern const char x3_gXcNameE3obj134[];
extern const char x3_gXcNameE3obj135[];
extern const char x3_gXcNameE3obj136[];
extern const char x3_gXcNameE3obj137[];
extern const char x3_gXcNameE3obj138[];
extern const char x3_gXcNameE3obj139[];
extern const char x3_gXcNameE3obj140[];
extern const char x3_gXcNameE3obj141[];
extern const char x3_gXcNameE3obj142[];
extern const char x3_gXcNameE3obj143[];
extern const char x3_gXcNameE3obj144[];
extern const char x3_gXcNameE3obj145[];
extern const char x3_gXcNameE3obj146[];
extern const char x3_gXcNameE3obj147[];
extern const char x3_gXcNameE3obj148[];
extern const char x3_gXcNameE3obj149[];
extern const char x3_gXcNameE3obj150[];
extern const char x3_gXcNameE3obj151[];
extern const char x3_gXcNameE3obj152[];
extern const char x3_gXcNameE3obj153[];
extern const char x3_gXcNameE3obj154[];
extern const char x3_gXcNameE3obj155[];
extern const char x3_gXcNameE3obj156[];
extern const char x3_gXcNameE3obj157[];
extern const char x3_gXcNameE3obj158[];
extern const char x3_gXcNameE3obj159[];
extern const char x3_gXcNameE3obj160[];
extern const char x3_gXcNameE3obj161[];
extern const char x3_gXcNameE3obj162[];
extern const char x3_gXcNameE3obj163[];
extern const char x3_gXcNameE3obj164[];
extern const char x3_gXcNameE3obj165[];
extern const char x3_gXcNameE3obj166[];
extern const char x3_gXcNameE3obj167[];
extern const char x3_gXcNameE3obj168[];
extern const char x3_gXcNameE3obj169[];
extern const char x3_gXcNameE3obj170[];
extern const char x3_gXcNameE3obj171[];
extern const char x3_gXcNameE3obj172[];
extern const char x3_gXcNameE3obj173[];
extern const char x3_gXcNameE3obj174[];
extern const char x3_gXcNameE3obj175[];
extern const char x3_gXcNameE3obj176[];
extern const char x3_gXcNameE3obj177[];
extern const char x3_gXcNameE3obj178[];
extern const char x3_gXcNameE3obj179[];
extern const char x3_gXcNameE3obj180[];
extern const char x3_gXcNameE3obj181[];
extern const char x3_gXcNameE3obj182[];
extern const char x3_gXcNameE3obj183[];
extern const char x3_gXcNameE3obj184[];
extern const char x3_gXcNameE3obj185[];
extern const char x3_gXcNameE3obj186[];
extern const char x3_gXcNameE3obj187[];
extern const char x3_gXcNameE3obj188[];
extern const char x3_gXcNameE3obj189[];
extern const char x3_gXcNameE3obj190[];
extern const char x3_gXcNameE3obj191[];
extern const char x3_gXcNameE3obj192[];
extern const char x3_gXcNameE3obj193[];
extern const char x3_gXcNameE3obj194[];
extern const char x3_gXcNameE3obj195[];
extern const char x3_gXcNameE3obj196[];
extern const char x3_gXcNameE3obj197[];
extern const char x3_gXcNameE3obj198[];
extern const char x3_gXcNameE3obj199[];
extern const char x3_gXcNameE3obj200[];
extern const char x3_gXcNameE3obj201[];
extern const char x3_gXcNameE3obj202[];
extern const char x3_gXcNameE3obj203[];
extern const char x3_gXcNameE3obj204[];
extern const char x3_gXcNameE3obj205[];
extern const char x3_gXcNameE3obj206[];
extern const char x3_gXcNameE3obj207[];
extern const char x3_gXcNameE3obj208[];
extern const char x3_gXcNameE3obj209[];
extern const char x3_gXcNameE3obj210[];
extern const char x3_gXcNameE3obj211[];
extern const char x3_gXcNameE3obj212[];
extern const char x3_gXcNameE3obj213[];
extern const char x3_gXcNameE3obj214[];
extern const char x3_gXcNameE3obj215[];
extern const char x3_gXcNameE3obj216[];
extern const char x3_gXcNameE3obj217[];
extern const char x3_gXcNameE3obj218[];
extern const char x3_gXcNameE3obj219[];
extern const char x3_gXcNameE3obj220[];
extern const char x3_gXcNameE3obj221[];
extern const char x3_gXcNameE3obj222[];
extern const char x3_gXcNameE3obj223[];
extern const char x3_gXcNameE3obj224[];
extern const char x3_gXcNameE3obj225[];
extern const char x3_gXcNameE3obj226[];
extern const char x3_gXcNameE3obj227[];
extern const char x3_gXcNameE3obj228[];
extern const char x3_gXcNameE3obj229[];
extern const char x3_gXcNameE3obj230[];
extern const char x3_gXcNameE3obj231[];
extern const char x3_gXcNameE3obj232[];
extern const char x3_gXcNameE3obj233[];
extern const char x3_gXcNameE3obj234[];
extern const char x3_gXcNameE3obj235[];
extern const char x3_gXcNameE3obj236[];
extern const char x3_gXcNameE3obj237[];
extern const char x3_gXcNameE3obj238[];
extern const char x3_gXcNameE3obj239[];
extern const char x3_gXcNameE3obj240[];
extern const char x3_gXcNameE3obj241[];
extern const char x3_gXcNameE3obj242[];
extern const char x3_gXcNameE3obj243[];
extern const char x3_gXcNameE3obj244[];
extern const char x3_gXcNameE3obj245[];
extern const char x3_gXcNameE3obj245a[];
extern const char x3_gXcNameE3obj245b[];
extern const char x3_gXcNameE3obj245c[];
extern const char x3_gXcNameE3obj245d[];
extern const char x3_gXcNameE3obj246a[];
extern const char x3_gXcNameE3obj246b[];
extern const char x3_gXcNameE3obj247[];
extern const char x3_gXcNameE3obj248[];
extern const char x3_gXcNameE3obj249[];
extern const char x3_gXcNameE3obj250[];
extern const char x3_gXcNameE3obj251[];
extern const char x3_gXcNameE3obj252[];
extern const char x3_gXcNameE3obj253[];
extern const char x3_gXcNameE3obj254[];
extern const char x3_gXcNameE3obj255[];
extern const char x3_gXcNameE3obj256[];
extern const char x3_gXcNameE3obj257[];
extern const char x3_gXcNameE3obj258[];
extern const char x3_gXcNameE3obj259[];
extern const char x3_gXcNameE3obj260[];
extern const char x3_gXcNameE3obj261[];
extern const char x3_gXcNameE3obj262[];
extern const char x3_gXcNameE3obj263[];
extern const char x3_gXcNameE3obj264[];
extern const char x3_gXcNameE3obj265[];
extern const char x3_gXcNameE3obj266[];
extern const char x3_gXcNameE3obj267[];
extern const char x3_gXcNameE3obj268[];
extern const char x3_gXcNameE3obj269[];
extern const char x3_gXcNameE3obj270[];
extern const char x3_gXcNameE3obj271[];
extern const char x3_gXcNameE3obj272[];
extern const char x3_gXcNameE3obj273[];
extern const char x3_gXcNameE3obj274[];
extern const char x3_gXcNameE3obj275[];
extern const char x3_gXcNameE3obj276[];
extern const char x3_gXcNameE3obj277[];
extern const char x3_gXcNameE3obj278[];
extern const char x3_gXcNameE3obj279[];
extern const char x3_gXcNameE3obj280[];
extern const char x3_gXcNameE3obj281[];
extern const char x3_gXcNameE3obj282[];
extern const char x3_gXcNameE3obj283[];
extern const char x3_gXcNameE3obj284[];
extern const char x3_gXcNameE3obj285[];
extern const char x3_gXcNameE3obj286[];
extern const char x3_gXcNameE3obj287[];
extern const char x3_gXcNameE3obj288[];
extern const char x3_gXcNameE3obj289[];
extern const char x3_gXcNameE3obj290[];
extern const char x3_gXcNameE3obj291[];
extern const char x3_gXcNameE3obj292[];
extern const char x3_gXcNameE3obj293[];
extern const char x3_gXcNameE3obj294[];
extern const char x3_gXcNameE3obj295[];
extern const char x3_gXcNameE3obj296[];
extern const char x3_gXcNameE3obj297[];
extern const char x3_gXcNameE3obj298[];
extern const char x3_gXcNameE3obj299[];
extern const char x3_gXcNameE3obj300[];
extern const char x3_gXcNameE3obj301[];
extern const char x3_gXcNameE3obj302[];
extern const char x3_gXcNameE3obj303[];
extern const char x3_gXcNameE3obj304[];
extern const char x3_gXcNameE3obj305[];
extern const char x3_gXcNameE3obj306[];
extern const char x3_gXcNameE3obj307[];
extern const char x3_gXcNameE3obj308[];
extern const char x3_gXcNameE3obj309[];
extern const char x3_gXcNameE3obj310[];
extern const char x3_gXcNameE3obj311[];
extern const char x3_gXcNameE3obj312[];
extern const char x3_gXcNameE3obj313[];
extern const char x3_gXcNameE3obj314[];
extern const char x3_gXcNameE3obj315[];
extern const char x3_gXcNameE3obj316[];
extern const char x3_gXcNameE3obj317[];
extern const char x3_gXcNameE3obj318[];
extern const char x3_gXcNameE3obj319[];
extern const char x3_gXcNameE3obj320[];
extern const char x3_gXcNameE3obj321[];
extern const char x3_gXcNameE3obj322[];
extern const char x3_gXcNameE3obj323[];
extern const char x3_gXcNameE3obj324[];
extern const char x3_gXcNameE3obj325[];
extern const char x3_gXcNameE3obj326[];
extern const char x3_gXcNameE3obj327[];
extern const char x3_gXcNameE3obj328[];
extern const char x3_gXcNameE3obj329[];
extern const char x3_gXcNameE3obj330[];
extern const char x3_gXcNameE3obj331[];
extern const char x3_gXcNameE3obj332[];
extern const char x3_gXcNameE3obj333[];
extern const char x3_gXcNameE3obj334[];
extern const char x3_gXcNameE3obj335[];
extern const char x3_gXcNameE3obj336[];
extern const char x3_gXcNameE3obj337[];
extern const char x3_gXcNameE3obj338[];
extern const char x3_gXcNameE3obj339[];
extern const char x3_gXcNameE3obj340[];
extern const char x3_gXcNameE3obj341[];
extern const char x3_gXcNameE3obj342[];
extern const char x3_gXcNameE3obj343[];
extern const char x3_gXcNameE3obj344[];
extern const char x3_gXcNameE3obj345[];
extern const char x3_gXcNameE3obj346[];
extern const char x3_gXcNameE3obj347[];
extern const char x3_gXcNameE3obj348[];
extern const char x3_gXcNameE3obj349[];
extern const char x3_gXcNameE3obj350[];
extern const char x3_gXcNameTra001[];
extern const char x3_gXcNameTre001[];
extern const char x3_gXcNameTre002[];
extern const char x3_gXcNameSaveP[];
extern const char x3_gXcNameEvsP[];
extern const char x3_gXcNameRetP[];
extern const char x3_gXcNameShopP[];
extern const char x3_gXcNameMdlEne[];
extern const char x3_gXcNameSol001[];
extern const char x3_gXcNameSol002[];
extern const char x3_gXcNameSol003[];
extern const char x3_gXcNameSol004[];
extern const char x3_gXcNameSol005[];
extern const char x3_gXcNameSol006[];
extern const char x3_gXcNameSol007[];
extern const char x3_gXcNameSol008[];
extern const char x3_gXcNameSol009[];
extern const char x3_gXcNameSol010[];
extern const char x3_gXcNameSol011[];
extern const char x3_gXcNameSol012[];
extern const char x3_gXcNameSol013[];
extern const char x3_gXcNameSol014[];
extern const char x3_gXcNameSol015[];
extern const char x3_gXcNameSol016[];
extern const char x3_gXcNameSol017[];
extern const char x3_gXcNameSol018[];
extern const char x3_gXcNameSol019[];
extern const char x3_gXcNameSol020[];
extern const char x3_gXcNameSol021[];
extern const char x3_gXcNameSol022[];
extern const char x3_gXcNameSol023[];
extern const char x3_gXcNameSol024[];
extern const char x3_gXcNameSol025[];
extern const char x3_gXcNameSol026[];
extern const char x3_gXcNameSol027[];
extern const char x3_gXcNameSol028[];
extern const char x3_gXcNameSol029[];
extern const char x3_gXcNameSol030[];
extern const char x3_gXcNameSol031[];
extern const char x3_gXcNameSol032[];
extern const char x3_gXcNameSol033[];
extern const char x3_gXcNameSol034[];
extern const char x3_gXcNameMon001[];
extern const char x3_gXcNameMon002[];
extern const char x3_gXcNameMon003[];
extern const char x3_gXcNameMon004[];
extern const char x3_gXcNameMon005[];
extern const char x3_gXcNameMon006[];
extern const char x3_gXcNameMon007[];
extern const char x3_gXcNameMon008[];
extern const char x3_gXcNameMon009[];
extern const char x3_gXcNameMon010[];
extern const char x3_gXcNameMon011[];
extern const char x3_gXcNameMon012[];
extern const char x3_gXcNameMon013[];
extern const char x3_gXcNameMon014[];
extern const char x3_gXcNameMon015[];
extern const char x3_gXcNameMon016[];
extern const char x3_gXcNameMon017[];
extern const char x3_gXcNameMon018[];
extern const char x3_gXcNameMon019[];
extern const char x3_gXcNameMon020[];
extern const char x3_gXcNameMon021[];
extern const char x3_gXcNameMon022[];
extern const char x3_gXcNameMon023[];
extern const char x3_gXcNameMon024[];
extern const char x3_gXcNameMon025[];
extern const char x3_gXcNameMon026[];
extern const char x3_gXcNameMon027[];
extern const char x3_gXcNameMon028[];
extern const char x3_gXcNameMon029[];
extern const char x3_gXcNameMon030[];
extern const char x3_gXcNameMon031[];
extern const char x3_gXcNameMon032[];
extern const char x3_gXcNameMon033[];
extern const char x3_gXcNameMon034[];
extern const char x3_gXcNameMac001[];
extern const char x3_gXcNameMac002[];
extern const char x3_gXcNameMac003[];
extern const char x3_gXcNameMac004[];
extern const char x3_gXcNameMac005[];
extern const char x3_gXcNameMac006[];
extern const char x3_gXcNameMac007[];
extern const char x3_gXcNameMac008[];
extern const char x3_gXcNameMac009[];
extern const char x3_gXcNameMac010[];
extern const char x3_gXcNameMac011[];
extern const char x3_gXcNameMac012[];
extern const char x3_gXcNameMac013[];
extern const char x3_gXcNameMac014[];
extern const char x3_gXcNameMac015[];
extern const char x3_gXcNameMac016[];
extern const char x3_gXcNameMac017[];
extern const char x3_gXcNameMac018[];
extern const char x3_gXcNameMac019[];
extern const char x3_gXcNameMac020[];
extern const char x3_gXcNameMac021[];
extern const char x3_gXcNameMac022[];
extern const char x3_gXcNameMac023[];
extern const char x3_gXcNameMac024[];
extern const char x3_gXcNameMac025[];
extern const char x3_gXcNameMac026[];
extern const char x3_gXcNameMac027[];
extern const char x3_gXcNameMac028[];
extern const char x3_gXcNameMac029[];
extern const char x3_gXcNameMac030[];
extern const char x3_gXcNameMac031[];
extern const char x3_gXcNameMac032[];
extern const char x3_gXcNameMac033[];
extern const char x3_gXcNameMac034[];
extern const char x3_gXcNameRob001[];
extern const char x3_gXcNameRob002[];
extern const char x3_gXcNameRob003[];
extern const char x3_gXcNameRob004[];
extern const char x3_gXcNameRob005[];
extern const char x3_gXcNameRob006[];
extern const char x3_gXcNameRob007[];
extern const char x3_gXcNameRob008[];
extern const char x3_gXcNameRob009[];
extern const char x3_gXcNameRob010[];
extern const char x3_gXcNameRob011[];
extern const char x3_gXcNameRob012[];
extern const char x3_gXcNameRob013[];
extern const char x3_gXcNameRob014[];
extern const char x3_gXcNameRob015[];
extern const char x3_gXcNameRob016[];
extern const char x3_gXcNameRob017[];
extern const char x3_gXcNameRob018[];
extern const char x3_gXcNameRob019[];
extern const char x3_gXcNameRob020[];
extern const char x3_gXcNameRob021[];
extern const char x3_gXcNameTop001[];
extern const char x3_gXcNameTop002[];
extern const char x3_gXcNameTop003[];
extern const char x3_gXcNameTop004[];
extern const char x3_gXcNameTop005[];
extern const char x3_gXcNameTop006[];
extern const char x3_gXcNameTop007[];
extern const char x3_gXcNameTop008[];
extern const char x3_gXcNameTop009[];
extern const char x3_gXcNameTop010[];
extern const char x3_gXcNameTop011[];
extern const char x3_gXcNameTop012[];
extern const char x3_gXcNameTop013[];
extern const char x3_gXcNameTop014[];
extern const char x3_gXcNameTop015[];
extern const char x3_gXcNameTop016[];
extern const char x3_gXcNameTop017[];
extern const char x3_gXcNameTop018[];
extern const char x3_gXcNameTop019[];
extern const char x3_gXcNameTop020[];
extern const char x3_gXcNameTop021[];
extern const char x3_gXcNameTop022[];
extern const char x3_gXcNameTop023[];
extern const char x3_gXcNameTop024[];
extern const char x3_gXcNameTop025[];
extern const char x3_gXcNameTop026[];
extern const char x3_gXcNameTop027[];
extern const char x3_gXcNameTop028[];
extern const char x3_gXcNameTop029[];
extern const char x3_gXcNameTop030[];
extern const char x3_gXcNameTop031[];
extern const char x3_gXcNameTop032[];
extern const char x3_gXcNameTop033[];
extern const char x3_gXcNameTop034[];
extern const char x3_gXcNameTop035[];
extern const char x3_gXcNameMdlRobPcr[];
extern const char x3_gXcNameM3dinah01[];
extern const char x3_gXcNameM3asher01[];
extern const char x3_gXcNameM3asher05[];
extern const char x3_gXcNameM3zebulun01[];
extern const char x3_gXcNameM3reuben01[];
extern const char x3_gXcNameM3reubenH01[];
extern const char x3_gXcNameMdlRobNpr[];
extern const char x3_gXcNameM3npcr12[];
extern const char x3_gXcNameM3npcr15[];
extern const char x3_gXcNameM3npcr17[];
extern const char x3_gXcNameM3npcr19[];
extern const char x3_gXcNameM3npcr20[];
extern const char x3_gXcNameM3npcr21[];
extern const char x3_gXcNameMdlEtc[];
extern const char x3_gXcNameE3eru01[];
extern const char x3_gXcNameE3eru02[];
extern const char x3_gXcNameE3eru03[];
extern const char x3_gXcNameE3eru04[];
extern const char x3_gXcNameElsa[];
extern const char x3_gXcNameDurandal[];
extern const char x3_gXcNameMdlWpn[];
extern const char x3_gXcNameShionBox01[];
extern const char x3_gXcNameShionBox01T[];
extern const char x3_gXcNameShionBox02[];
extern const char x3_gXcNameShionBox02T[];
extern const char x3_gXcNameShionBox03[];
extern const char x3_gXcNameShionBox03T[];
extern const char x3_gXcNameShionBox04[];
extern const char x3_gXcNameShionBox05[];
extern const char x3_gXcNameJinSw01[];
extern const char x3_gXcNameJinSw01T[];
extern const char x3_gXcNameJinSw02[];
extern const char x3_gXcNameJinSw02T[];
extern const char x3_gXcNameJinSw03[];
extern const char x3_gXcNameJinSw03T[];
extern const char x3_gXcNameJinSaya01[];
extern const char x3_gXcNameJinSaya01T[];
extern const char x3_gXcNameJinSp03a[];
extern const char x3_gXcNameMomoBow01[];
extern const char x3_gXcNameMomoBow01T[];
extern const char x3_gXcNameMomoBow02[];
extern const char x3_gXcNameMomoBow02T[];
extern const char x3_gXcNameMomoBow03[];
extern const char x3_gXcNameMomoBow03T[];
extern const char x3_gXcNameMomoBow04[];
extern const char x3_gXcNameZiggyRkn01[];
extern const char x3_gXcNameZiggyLkn01[];
extern const char x3_gXcNameZiggyRkn01T[];
extern const char x3_gXcNameZiggyLkn01T[];
extern const char x3_gXcNameZiggyRkn02[];
extern const char x3_gXcNameZiggyLkn02[];
extern const char x3_gXcNameZiggyRkn02T[];
extern const char x3_gXcNameZiggyLkn02T[];
extern const char x3_gXcNameZiggyRkn03[];
extern const char x3_gXcNameZiggyLkn03[];
extern const char x3_gXcNameZiggyRkn03T[];
extern const char x3_gXcNameZiggyLkn03T[];
extern const char x3_gXcNameZiggySp01a[];
extern const char x3_gXcNameZiggySp02a[];
extern const char x3_gXcNameZiggySp03a[];
extern const char x3_gXcNameKosmosRb01[];
extern const char x3_gXcNameKosmosLc01[];
extern const char x3_gXcNameKosmosRb01T[];
extern const char x3_gXcNameKosmosLc01T[];
extern const char x3_gXcNameKosmosRb02[];
extern const char x3_gXcNameKosmosLc02[];
extern const char x3_gXcNameKosmosRb02T[];
extern const char x3_gXcNameKosmosLc02T[];
extern const char x3_gXcNameKosmosSp01a[];
extern const char x3_gXcNameChaosRarm01[];
extern const char x3_gXcNameChaosLarm01[];
extern const char x3_gXcNameChaosRarm01T[];
extern const char x3_gXcNameChaosLarm01T[];
extern const char x3_gXcNameChaosRarm02[];
extern const char x3_gXcNameChaosLarm02[];
extern const char x3_gXcNameChaosRarm02T[];
extern const char x3_gXcNameChaosLarm02T[];
extern const char x3_gXcNameChaosRarm03[];
extern const char x3_gXcNameChaosLarm03[];
extern const char x3_gXcNameChaosRarm03T[];
extern const char x3_gXcNameChaosLarm03T[];
extern const char x3_gXcNameChaosRarm04[];
extern const char x3_gXcNameChaosLarm04[];
extern const char x3_gXcNameChaosRarm04T[];
extern const char x3_gXcNameChaosLarm04T[];
extern const char x3_gXcNameJrRgun01[];
extern const char x3_gXcNameJrLgun01[];
extern const char x3_gXcNameJrRgun01T[];
extern const char x3_gXcNameJrLgun01T[];
extern const char x3_gXcNameJrRgun01T2[];
extern const char x3_gXcNameJrLgun01T2[];
extern const char x3_gXcNameJrRgun02[];
extern const char x3_gXcNameJrLgun02[];
extern const char x3_gXcNameJrRgun02T[];
extern const char x3_gXcNameJrLgun02T[];
extern const char x3_gXcNameJrRgun03[];
extern const char x3_gXcNameJrLgun03[];
extern const char x3_gXcNameJrRgun04[];
extern const char x3_gXcNameJrLgun04[];
extern const char x3_gXcNameMiyukiBox01[];
extern const char x3_gXcNameCannanKif01[];
extern const char x3_gXcNameAllenBow01[];
extern const char x3_gXcNameAsherGat01[];
extern const char x3_gXcNameAsherGat01T[];
extern const char x3_gXcNameAsherSld01[];
extern const char x3_gXcNameAsherSld01T[];
extern const char x3_gXcNameAsherSgun01[];
extern const char x3_gXcNameAsherSgun01T[];
extern const char x3_gXcNameAsherBaz01[];
extern const char x3_gXcNameAsherBaz01T[];
extern const char x3_gXcNameAsherGre01[];
extern const char x3_gXcNameAsherGre01T[];
extern const char x3_gXcNameAsherSp01a[];
extern const char x3_gXcNameAsherSp02a[];
extern const char x3_gXcNameAsherSp03a[];
extern const char x3_gXcNameZebulunSld01[];
extern const char x3_gXcNameZebulunSld01T[];
extern const char x3_gXcNameZebulunPod01[];
extern const char x3_gXcNameZebulunPod01T[];
extern const char x3_gXcNameZebulunNet01[];
extern const char x3_gXcNameZebulunNet01T[];
extern const char x3_gXcNameZebulunCut01[];
extern const char x3_gXcNameZebulunCut01T[];
extern const char x3_gXcNameZebulunFun01[];
extern const char x3_gXcNameZebulunFun01T[];
extern const char x3_gXcNameZebulunFun02[];
extern const char x3_gXcNameZebulunFun02T[];
extern const char x3_gXcNameDinahSw01[];
extern const char x3_gXcNameDinahGun01[];
extern const char x3_gXcNameDinahGun01T[];
extern const char x3_gXcNameDinahRif01[];
extern const char x3_gXcNameDinahRif01T[];
extern const char x3_gXcNameDinahGat01[];
extern const char x3_gXcNameDinahGat01T[];
extern const char x3_gXcNameDinahSnp01[];
extern const char x3_gXcNameDinahSnp01T[];
extern const char x3_gXcNameDinahBaz01[];
extern const char x3_gXcNameDinahBaz01T[];
extern const char x3_gXcNameDinahSp01a[];
extern const char x3_gXcNameReubenSw01[];
extern const char x3_gXcNameReubenSw01T[];
extern const char x3_gXcNameReubenSw02[];
extern const char x3_gXcNameReubenSw02T[];
extern const char x3_gXcNameReubenSw03[];
extern const char x3_gXcNameReubenSw03T[];
extern const char x3_gXcNameReubenSw04[];
extern const char x3_gXcNameReubenSw04T[];
extern const char x3_gXcNameReubenTh01[];
extern const char x3_gXcNameReubenTh01T[];
extern const char x3_gXcNameReubenTh02[];
extern const char x3_gXcNameReubenTh02T[];
extern const char x3_gXcNameReubenSp01a[];
extern const char x3_gXcNameReubenSp02a[];
extern const char x3_gXcNameReubenSp03a[];
extern const char x3_gXcNameMdlPac[];
extern const char x3_gXcNameItemsChp[];
extern const char x3_gXcNameKao[];
extern const char x3_gXcNameShion01Nol[];
extern const char x3_gXcNameShion02Nol[];
extern const char x3_gXcNameShion03Nol[];
extern const char x3_gXcNameShion05Nol[];
extern const char x3_gXcNameShion06Nol[];
extern const char x3_gXcNameShion08Nol[];
extern const char x3_gXcNameShion05Anl[];
extern const char x3_gXcNameShion06Anl[];
extern const char x3_gXcNameShion08Anl[];
extern const char x3_gXcNameShion02Sal[];
extern const char x3_gXcNameShion03Sal[];
extern const char x3_gXcNameShion05Sal[];
extern const char x3_gXcNameShion06Sal[];
extern const char x3_gXcNameShion08Sal[];
extern const char x3_gXcNameShion02Jol[];
extern const char x3_gXcNameShion04Jol[];
extern const char x3_gXcNameShion05Jol[];
extern const char x3_gXcNameShion06Jol[];
extern const char x3_gXcNameShion07Jol[];
extern const char x3_gXcNameShion08Jol[];
extern const char x3_gXcNameShion01Sul[];
extern const char x3_gXcNameShion04Sul[];
extern const char x3_gXcNameShion05Sul[];
extern const char x3_gXcNameShion06Sul[];
extern const char x3_gXcNameShion08Sul[];
extern const char x3_gXcNameShion05Awl[];
extern const char x3_gXcNameShion06Awl[];
extern const char x3_gXcNameShion07Awl[];
extern const char x3_gXcNameShion08Awl[];
extern const char x3_gXcNameShion02Thl[];
extern const char x3_gXcNameShion03Thl[];
extern const char x3_gXcNameShion04Thl[];
extern const char x3_gXcNameShion07Thl[];
extern const char x3_gXcNameShion08Thl[];
extern const char x3_gXcNameShion02Arl[];
extern const char x3_gXcNameShion08Arl[];
extern const char x3_gXcNameShion05Apl[];
extern const char x3_gXcNameShion08Apl[];
extern const char x3_gXcNameShion08Fal[];
extern const char x3_gXcNameKosmos01Nol[];
extern const char x3_gXcNameKosmos02Nol[];
extern const char x3_gXcNameKosmos03Nol[];
extern const char x3_gXcNameKosmos03Sal[];
extern const char x3_gXcNameKosmos03Sul[];
extern const char x3_gXcNameKosmos03Awl[];
extern const char x3_gXcNameMomo01Nol[];
extern const char x3_gXcNameMomo01Anl[];
extern const char x3_gXcNameMomo01Sal[];
extern const char x3_gXcNameMomo01Jol[];
extern const char x3_gXcNameMomo01Sul[];
extern const char x3_gXcNameMomo01Awl[];
extern const char x3_gXcNameMomo01Thl[];
extern const char x3_gXcNameJr01Nol[];
extern const char x3_gXcNameJr02Nol[];
extern const char x3_gXcNameJr01Anl[];
extern const char x3_gXcNameJr01Sal[];
extern const char x3_gXcNameJr01Jol[];
extern const char x3_gXcNameJr01Sul[];
extern const char x3_gXcNameJr01Awl[];
extern const char x3_gXcNameJr01Arl[];
extern const char x3_gXcNameJr01Apl[];
extern const char x3_gXcNameJin01Nol[];
extern const char x3_gXcNameJin02Nol[];
extern const char x3_gXcNameJin03Nol[];
extern const char x3_gXcNameJin01Anl[];
extern const char x3_gXcNameJin01Sal[];
extern const char x3_gXcNameJin01Sul[];
extern const char x3_gXcNameJin01Awl[];
extern const char x3_gXcNameJin01Thl[];
extern const char x3_gXcNameJin01Arl[];
extern const char x3_gXcNameChaos01Nol[];
extern const char x3_gXcNameChaos01Sal[];
extern const char x3_gXcNameChaos01Jol[];
extern const char x3_gXcNameChaos01Sul[];
extern const char x3_gXcNameChaos01Awl[];
extern const char x3_gXcNameChaos01Thl[];
extern const char x3_gXcNameZiggy01Nol[];
extern const char x3_gXcNameZiggy01Anl[];
extern const char x3_gXcNameZiggy01Sal[];
extern const char x3_gXcNameZiggy01Sul[];
extern const char x3_gXcNameZiggy01Awl[];
extern const char x3_gXcNameZiggy01Thl[];
extern const char x3_gXcNameKebin01Nol[];
extern const char x3_gXcNameKebin02Nol[];
extern const char x3_gXcNameKebin03Nol[];
extern const char x3_gXcNameKebin04Nol[];
extern const char x3_gXcNameKebin06Nol[];
extern const char x3_gXcNameKebin07Nol[];
extern const char x3_gXcNameKebin03Anl[];
extern const char x3_gXcNameKebin05Anl[];
extern const char x3_gXcNameKebin07Anl[];
extern const char x3_gXcNameKebin02Sal[];
extern const char x3_gXcNameKebin04Sal[];
extern const char x3_gXcNameKebin07Sal[];
extern const char x3_gXcNameKebin02Jol[];
extern const char x3_gXcNameKebin04Jol[];
extern const char x3_gXcNameKebin06Jol[];
extern const char x3_gXcNameKebin07Jol[];
extern const char x3_gXcNameKebin02Sul[];
extern const char x3_gXcNameKebin07Sul[];
extern const char x3_gXcNameKebin03Awl[];
extern const char x3_gXcNameKebin05Awl[];
extern const char x3_gXcNameKebin02Thl[];
extern const char x3_gXcNameKebin06Thl[];
extern const char x3_gXcNameKebin07Thl[];
extern const char x3_gXcNameKebin03Arl[];
extern const char x3_gXcNameKebin04Arl[];
extern const char x3_gXcNameKebin07Arl[];
extern const char x3_gXcNameAlbelt01Nol[];
extern const char x3_gXcNameAlbelt01Anl[];
extern const char x3_gXcNameAlbelt01Jol[];
extern const char x3_gXcNameAlbelt01Arl[];
extern const char x3_gXcNameVirgil01Nol[];
extern const char x3_gXcNameVirgil02Nol[];
extern const char x3_gXcNameVirgil04Nol[];
extern const char x3_gXcNameVirgil02Anl[];
extern const char x3_gXcNameVirgil02Sal[];
extern const char x3_gXcNameVirgil03Sal[];
extern const char x3_gXcNameVirgil02Jol[];
extern const char x3_gXcNameVirgil02Sul[];
extern const char x3_gXcNameVirgil02Thl[];
extern const char x3_gXcNameVirgil04Arl[];
extern const char x3_gXcNameVirhelm01Nol[];
extern const char x3_gXcNameVirhelm01Awl[];
extern const char x3_gXcNameVirhelm01Arl[];
extern const char x3_gXcNameVoyger01Anl[];
extern const char x3_gXcNameVoyger01Arl[];
extern const char x3_gXcNameDoctus01Nol[];
extern const char x3_gXcNameDoctus02Nol[];
extern const char x3_gXcNameDoctus02Jol[];
extern const char x3_gXcNameDoctus01Awl[];
extern const char x3_gXcNameDoctus01Arl[];
extern const char x3_gXcNameNephilim01Nol[];
extern const char x3_gXcNameNephilim01Sal[];
extern const char x3_gXcNameNephilim01Jol[];
extern const char x3_gXcNameNephilim01Thl[];
extern const char x3_gXcNameAbel01Nol[];
extern const char x3_gXcNameMarglis01Nol[];
extern const char x3_gXcNameMarglis02Nol[];
extern const char x3_gXcNameMarglis01Anl[];
extern const char x3_gXcNameMarglis02Anl[];
extern const char x3_gXcNameMarglis01Sal[];
extern const char x3_gXcNameMarglis01Sul[];
extern const char x3_gXcNameMarglis01Awl[];
extern const char x3_gXcNameMarglis01Thl[];
extern const char x3_gXcNameMarglis02Thl[];
extern const char x3_gXcNameMarglis01Arl[];
extern const char x3_gXcNameMarglis02Arl[];
extern const char x3_gXcNamePelegri01Nol[];
extern const char x3_gXcNamePelegri02Nol[];
extern const char x3_gXcNamePelegri01Anl[];
extern const char x3_gXcNamePelegri02Anl[];
extern const char x3_gXcNamePelegri01Sal[];
extern const char x3_gXcNamePelegri01Jol[];
extern const char x3_gXcNamePelegri01Sul[];
extern const char x3_gXcNamePelegri02Sul[];
extern const char x3_gXcNamePelegri01Thl[];
extern const char x3_gXcNamePelegri01Arl[];
extern const char x3_gXcNamePelegri02Arl[];
extern const char x3_gXcNameSellers01Nol[];
extern const char x3_gXcNameSellers01Anl[];
extern const char x3_gXcNameSellers01Sal[];
extern const char x3_gXcNameSellers01Arl[];
extern const char x3_gXcNameCanan01Nol[];
extern const char x3_gXcNameCanan02Nol[];
extern const char x3_gXcNameCanan01Sal[];
extern const char x3_gXcNameCanan01Awl[];
extern const char x3_gXcNameCanan01Arl[];
extern const char x3_gXcNameCanan01Apl[];
extern const char x3_gXcNameAllen01Nol[];
extern const char x3_gXcNameAllen02Nol[];
extern const char x3_gXcNameAllen03Nol[];
extern const char x3_gXcNameAllen01Anl[];
extern const char x3_gXcNameAllen03Anl[];
extern const char x3_gXcNameAllen01Sal[];
extern const char x3_gXcNameAllen02Sal[];
extern const char x3_gXcNameAllen03Sal[];
extern const char x3_gXcNameAllen01Jol[];
extern const char x3_gXcNameAllen01Sul[];
extern const char x3_gXcNameAllen02Sul[];
extern const char x3_gXcNameAllen03Sul[];
extern const char x3_gXcNameAllen01Awl[];
extern const char x3_gXcNameAllen02Awl[];
extern const char x3_gXcNameAllen03Awl[];
extern const char x3_gXcNameAllen01Thl[];
extern const char x3_gXcNameAllen01Arl[];
extern const char x3_gXcNameAllen01Apl[];
extern const char x3_gXcNameTogash01Nol[];
extern const char x3_gXcNameTogash02Nol[];
extern const char x3_gXcNameTogash01Anl[];
extern const char x3_gXcNameTogash01Sal[];
extern const char x3_gXcNameTogash01Jol[];
extern const char x3_gXcNameTogash02Awl[];
extern const char x3_gXcNameTogash01Arl[];
extern const char x3_gXcNameTogash02Arl[];
extern const char x3_gXcNameYuri01Nol[];
extern const char x3_gXcNameYuri01Sal[];
extern const char x3_gXcNameYuri01Jol[];
extern const char x3_gXcNameYuri01Sul[];
extern const char x3_gXcNameYuri01Awl[];
extern const char x3_gXcNameYuri01Thl[];
extern const char x3_gXcNameYuri01Arl[];
extern const char x3_gXcNameJoachim01Nol[];
extern const char x3_gXcNameJoachim01Sal[];
extern const char x3_gXcNameJoachim01Jol[];
extern const char x3_gXcNameJoachim01Thl[];
extern const char x3_gXcNameGaignun01Nol[];
extern const char x3_gXcNameGaignun01Sal[];
extern const char x3_gXcNameGaignun01Jol[];
extern const char x3_gXcNameGaignun01Sul[];
extern const char x3_gXcNameGaignun01Arl[];
extern const char x3_gXcNameYuriev01Nol[];
extern const char x3_gXcNameYuriev01Sal[];
extern const char x3_gXcNameYuriev01Awl[];
extern const char x3_gXcNameYuriev02Awl[];
extern const char x3_gXcNameYuriev01Arl[];
extern const char x3_gXcNameMary01Nol[];
extern const char x3_gXcNameMary01Anl[];
extern const char x3_gXcNameMary01Jol[];
extern const char x3_gXcNameMary01Sul[];
extern const char x3_gXcNameMary01Awl[];
extern const char x3_gXcNameShelley02Nol[];
extern const char x3_gXcNameShelley02Anl[];
extern const char x3_gXcNameShelley02Sal[];
extern const char x3_gXcNameShelley02Jol[];
extern const char x3_gXcNameShelley02Sul[];
extern const char x3_gXcNameShelley02Awl[];
extern const char x3_gXcNameCitren01Nol[];
extern const char x3_gXcNameCitren01Anl[];
extern const char x3_gXcNameCitren01Sal[];
extern const char x3_gXcNameCitren01Arl[];
extern const char x3_gXcNameTonny01Nol[];
extern const char x3_gXcNameTonny01Sal[];
extern const char x3_gXcNameTonny02Jol[];
extern const char x3_gXcNameTonny01Sul[];
extern const char x3_gXcNameHammer01Nol[];
extern const char x3_gXcNameHammer02Jol[];
extern const char x3_gXcNameHammer01Sul[];
extern const char x3_gXcNameMathews01Nol[];
extern const char x3_gXcNameMathews01Anl[];
extern const char x3_gXcNameMathews02Anl[];
extern const char x3_gXcNameMathews01Sal[];
extern const char x3_gXcNameMathews01Jol[];
extern const char x3_gXcNameMathews02Jol[];
extern const char x3_gXcNameMathews01Sul[];
extern const char x3_gXcNameMathews01Awl[];
extern const char x3_gXcNameTeros01Nol[];
extern const char x3_gXcNameFebronia01Nol[];
extern const char x3_gXcNameFebronia01Anl[];
extern const char x3_gXcNameFebronia01Sal[];
extern const char x3_gXcNameFebronia01Jol[];
extern const char x3_gXcNameFebronia01Sul[];
extern const char x3_gXcNameFebronia01Awl[];
extern const char x3_gXcNameFebronia01Thl[];
extern const char x3_gXcNameMai01Anl[];
extern const char x3_gXcNameMai01Sul[];
extern const char x3_gXcNameMai01Thl[];
extern const char x3_gXcNameMai01Apl[];
extern const char x3_gXcNameHakase01Nol[];
extern const char x3_gXcNameHakase01Jol[];
extern const char x3_gXcNameHakase01Arl[];
extern const char x3_gXcNameScott01Nol[];
extern const char x3_gXcNameScott01Sal[];
extern const char x3_gXcNameScott01Jol[];
extern const char x3_gXcNameScott01Arl[];
extern const char x3_gXcNameShidad01Nol[];
extern const char x3_gXcNameShidad01Anl[];
extern const char x3_gXcNameShidad01Sal[];
extern const char x3_gXcNameShidad01Sul[];
extern const char x3_gXcNameShidad01Awl[];
extern const char x3_gXcNameShidad01Thl[];
extern const char x3_gXcNameShidad01Arl[];
extern const char x3_gXcNameMiyuki01Nol[];
extern const char x3_gXcNameMiyuki02Nol[];
extern const char x3_gXcNameMiyuki01Anl[];
extern const char x3_gXcNameMiyuki01Sal[];
extern const char x3_gXcNameMiyuki02Sal[];
extern const char x3_gXcNameMiyuki01Jol[];
extern const char x3_gXcNameMiyuki02Jol[];
extern const char x3_gXcNameMiyuki01Sul[];
extern const char x3_gXcNameMiyuki01Awl[];
extern const char x3_gXcNameMiyuki02Arl[];
extern const char x3_gXcNameHelmer01Nol[];
extern const char x3_gXcNameHyaku01Nol[];
extern const char x3_gXcNameAizen01Nol[];
extern const char x3_gXcNameAizen01Anl[];
extern const char x3_gXcNameAizen01Sal[];
extern const char x3_gXcNameAizen01Sul[];
extern const char x3_gXcNameUticm01Nol[];
extern const char x3_gXcNameOrmm01Nol[];
extern const char x3_gXcNameYurim01Nol[];
extern const char x3_gXcNameUticref01Nol[];
extern const char x3_gXcNameVecm01Nol[];
extern const char x3_gXcNameVecf01Nol[];
extern const char x3_gXcNameVecf02Sul[];
extern const char x3_gXcNameZoharf01Sul[];
extern const char x3_gXcNameRichard01Nol[];
extern const char x3_gXcNameHynlin01Nol[];
extern const char x3_gXcNameUdo01Nol[];
extern const char x3_gXcNameMary01Sal[];
extern const char x3_gXcNameMary01Apl[];
extern const char x3_gXcNameYuriev02Sal[];
extern const char x3_gXcNameMiyuki01Arl[];
extern const char x3_gXcNameKosmos04Nol[];
extern const char x3_gXcNameYuri02Nol[];
extern const char x3_gXcNameChaos02Nol[];
extern const char x3_gXcNameYuriev03Nol[];
extern const char x3_gXcNameYuriev03Arl[];
extern const char x3_gXcNameMiyuki03Nol[];
extern const char x3_gXcNameMiyuki03Anl[];
extern const char x3_gXcNameMiyuki03Sal[];
extern const char x3_gXcNameMiyuki03Sul[];
extern const char x3_gXcNameMiyuki03Awl[];
extern const char x3_gXcNameGaignun02Nol[];
extern const char x3_gXcNameGaignun02Jol[];
extern const char x3_gXcNameKebin08Nol[];
extern const char x3_gXcNameKebin08Anl[];
extern const char x3_gXcNameKebin08Sal[];
extern const char x3_gXcNameKebin08Jol[];
extern const char x3_gXcNameKebin08Sul[];
extern const char x3_gXcNameKebin08Awl[];
extern const char x3_gXcNameKebin08Thl[];
extern const char x3_gXcNameKebin08Arl[];
extern const char x3_gXcNameJin03Sal[];
extern const char x3_gXcNameJr02Anl[];
extern const char x3_gXcNameShion01Anl[];
extern const char x3_gXcNameYuri02Sal[];
extern const char x3_gXcNameYuriev02Arl[];
extern const char x3_gXcNameZoharf01Nol[];
extern const char x3_gXcNameVoyger01Nol[];
extern const char x3_gXcNameMai01Nol[];
extern const char x3_gXcNameCanan02Arl[];
extern const char x3_gXcNameChaos02Sal[];
extern const char x3_gXcNameShion01Sal[];
extern const char x3_gXcNameShion02Anl[];
extern const char x3_gXcNameAllen02Apl[];
extern const char x3_gXcNameDoctus02Arl[];
extern const char x3_gXcNameShion01Jol[];
extern const char x3_gXcNameMiyuki02Sul[];
extern const char x3_gXcNameChaos02Jol[];
extern const char x3_gXcNameAllen04Anl[];
extern const char x3_gXcNameAllen04Sal[];
extern const char x3_gXcNameShion09Nol[];
extern const char x3_gXcNameShion10Nol[];
extern const char x3_gXcNameShion11Nol[];
extern const char x3_gXcNameShion11Sul[];
extern const char x3_gXcNameShion11Awl[];
extern const char x3_gXcNameShion11Thl[];
extern const char x3_gXcNameShion11Jol[];
extern const char x3_gXcNameShion11Sal[];
extern const char x3_gXcNamePacCf[];
extern const char x3_gXcNameC3Childshion[];
extern const char x3_gXcNameM3asher00[];
extern const char x3_gXcNameM3zebulun00[];
extern const char x3_gXcNameM3dinah00[];
extern const char x3_gXcNameM3reuben00[];
extern const char x3_gXcNameC3Abel[];
extern const char x3_gXcNameC3Albelt[];
extern const char x3_gXcNameC3Citren[];
extern const char x3_gXcNameC3Doctus[];
extern const char x3_gXcNameC3Febronia[];
extern const char x3_gXcNameC3Gaignun[];
extern const char x3_gXcNameC3Girl[];
extern const char x3_gXcNameC3Hakase[];
extern const char x3_gXcNameC3Hammer[];
extern const char x3_gXcNameC3Hynlin[];
extern const char x3_gXcNameC3Joachim[];
extern const char x3_gXcNameC3Kebin[];
extern const char x3_gXcNameC3Voyager[];
extern const char x3_gXcNameC3Man[];
extern const char x3_gXcNameC3Marglis[];
extern const char x3_gXcNameC3Maria[];
extern const char x3_gXcNameC3Mary[];
extern const char x3_gXcNameC3Mathews[];
extern const char x3_gXcNameC3Nephilim[];
extern const char x3_gXcNameC3Pelegri[];
extern const char x3_gXcNameC3Sakura[];
extern const char x3_gXcNameC3Scott[];
extern const char x3_gXcNameC3Sellers[];
extern const char x3_gXcNameC3Shelley[];
extern const char x3_gXcNameC3Shidad[];
extern const char x3_gXcNameC3Shimam[];
extern const char x3_gXcNameC3Teros[];
extern const char x3_gXcNameC3Togashi[];
extern const char x3_gXcNameC3Tonny[];
extern const char x3_gXcNameC3Virgil[];
extern const char x3_gXcNameC3Virhelm[];
extern const char x3_gXcNameC3Yuri[];
extern const char x3_gXcNameC3Yuriev[];
extern const char x3_gXcNameC3Helmer[];
extern const char x3_gXcNameC3Mai[];
extern const char x3_gXcNameC3Aizen[];
extern const char x3_gXcNameC3Boy[];
extern const char x3_gXcNameC3Kidf[];
extern const char x3_gXcNameC3Kidm[];
extern const char x3_gXcNameC3Soldf[];
extern const char x3_gXcNameC3Soldm[];
extern const char x3_gXcNameC3Cat[];
extern const char x3_gXcNameC3Dog[];
extern const char x3_gXcNameC3Erobo[];
extern const char x3_gXcNameC3Kitten[];
extern const char x3_gXcNameC3Oldf[];
extern const char x3_gXcNameC3Oldm[];
extern const char x3_gXcNameC3Rat[];
extern const char x3_gXcNameC3Woman[];
extern const char x3_gXcNameC3Woo[];
extern const char x3_gXcNameC3Abby[];
extern const char x3_gXcNameC3Saru[];
extern const char x3_gXcNameEx001[];
extern const char x3_gXcNameEx002[];
extern const char x3_gXcNameEx003[];
extern const char x3_gXcNameEx004[];
extern const char x3_gXcNameEx005[];
extern const char x3_gXcNameEx006[];
extern const char x3_gXcNameEx007[];
extern const char x3_gXcNameEx008[];
extern const char x3_gXcNameEx009[];
extern const char x3_gXcNameEx010[];
extern const char x3_gXcNameEx011[];
extern const char x3_gXcNameEx012[];
extern const char x3_gXcNameEx013[];
extern const char x3_gXcNameEx014[];
extern const char x3_gXcNameEx015[];
extern const char x3_gXcNameEx016[];
extern const char x3_gXcNameEx017[];
extern const char x3_gXcNameEx018[];
extern const char x3_gXcNameEx019[];
extern const char x3_gXcNameEx020[];
extern const char x3_gXcNameEx021[];
extern const char x3_gXcNameEx022[];
extern const char x3_gXcNameEx023[];
extern const char x3_gXcNameEx024[];
extern const char x3_gXcNameEx025[];
extern const char x3_gXcNameEx026[];
extern const char x3_gXcNameEx027[];
extern const char x3_gXcNameEx028[];
extern const char x3_gXcNameEx029[];
extern const char x3_gXcNameEx030[];
extern const char x3_gXcNameEx031[];
extern const char x3_gXcNameEx032[];
extern const char x3_gXcNameEx033[];
extern const char x3_gXcNameEx034[];
extern const char x3_gXcNameEx035[];
extern const char x3_gXcNameEx036[];
extern const char x3_gXcNameEx037[];
extern const char x3_gXcNameEx038[];
extern const char x3_gXcNameEx039[];
extern const char x3_gXcNameEx040[];
extern const char x3_gXcNameEx041[];
extern const char x3_gXcNameEx042[];
extern const char x3_gXcNameEx043[];
extern const char x3_gXcNameEx044[];
extern const char x3_gXcNameEx045[];
extern const char x3_gXcNameEx046[];
extern const char x3_gXcNameEx047[];
extern const char x3_gXcNameEx048[];
extern const char x3_gXcNameEx049[];
extern const char x3_gXcNameEx050[];
extern const char x3_gXcNameEx051[];
extern const char x3_gXcNameEx052[];
extern const char x3_gXcNameEx053[];
extern const char x3_gXcNameEx054[];
extern const char x3_gXcNameEx055[];
extern const char x3_gXcNameEx056[];
extern const char x3_gXcNameEx057[];
extern const char x3_gXcNameEx058[];
extern const char x3_gXcNameEx059[];
extern const char x3_gXcNameEx060[];
extern const char x3_gXcNameEx061[];
extern const char x3_gXcNameEx062[];
extern const char x3_gXcNameEx063[];
extern const char x3_gXcNameEx064[];
extern const char x3_gXcNameEx065[];
extern const char x3_gXcNameEx066[];
extern const char x3_gXcNameEx067[];
extern const char x3_gXcNameEx068[];
extern const char x3_gXcNameEx069[];
extern const char x3_gXcNameEx070[];
extern const char x3_gXcNameEx071[];
extern const char x3_gXcNameEx072[];
extern const char x3_gXcNameEx073[];
extern const char x3_gXcNameEx074[];
extern const char x3_gXcNameEx075[];
extern const char x3_gXcNameEx076[];
extern const char x3_gXcNameEx077[];
extern const char x3_gXcNameEx078[];
extern const char x3_gXcNameEx079[];
extern const char x3_gXcNameEx080[];
extern const char x3_gXcNameEx081[];
extern const char x3_gXcNameEx082[];
extern const char x3_gXcNameEx083[];
extern const char x3_gXcNameEx084[];
extern const char x3_gXcNameEx085[];
extern const char x3_gXcNameEx086[];
extern const char x3_gXcNameEx087[];
extern const char x3_gXcNameEx088[];
extern const char x3_gXcNameEx089[];
extern const char x3_gXcNameEx090[];
extern const char x3_gXcNameEx091[];
extern const char x3_gXcNameEx092[];
extern const char x3_gXcNameEx093[];
extern const char x3_gXcNameEx094[];
extern const char x3_gXcNameEx095[];
extern const char x3_gXcNameEx096[];
extern const char x3_gXcNameEx097[];
extern const char x3_gXcNameEx098[];
extern const char x3_gXcNameEx099[];
extern const char x3_gXcNameEx100[];
extern const char x3_gXcNameMe000200[];
extern const char x3_gXcNameMe000310[];
extern const char x3_gXcNameMe000400[];
extern const char x3_gXcNameMe000800[];
extern const char x3_gXcNameMe000900[];
extern const char x3_gXcNameMe001000[];
extern const char x3_gXcNameMe001100[];
extern const char x3_gXcNameMe001200[];
extern const char x3_gXcNameMe001300[];
extern const char x3_gXcNameMe010010[];
extern const char x3_gXcNameMe010050[];
extern const char x3_gXcNameMe010060[];
extern const char x3_gXcNameMe010400[];
extern const char x3_gXcNameMe010500[];
extern const char x3_gXcNameMe020050[];
extern const char x3_gXcNameMe020100[];
extern const char x3_gXcNameMe020150[];
extern const char x3_gXcNameMe020200[];
extern const char x3_gXcNameMe020300[];
extern const char x3_gXcNameMe020400[];
extern const char x3_gXcNameMe020500[];
extern const char x3_gXcNameMe020600[];
extern const char x3_gXcNameMe020700[];
extern const char x3_gXcNameMe020800[];
extern const char x3_gXcNameMe020900[];
extern const char x3_gXcNameMe021000[];
extern const char x3_gXcNameMe021100[];
extern const char x3_gXcNameMe021400[];
extern const char x3_gXcNameMe021410[];
extern const char x3_gXcNameMe021600[];
extern const char x3_gXcNameMe021700[];
extern const char x3_gXcNameMe021810[];
extern const char x3_gXcNameMe021910[];
extern const char x3_gXcNameMe022000[];
extern const char x3_gXcNameMe022100[];
extern const char x3_gXcNameMe022200[];
extern const char x3_gXcNameMe022400[];
extern const char x3_gXcNameMe022450[];
extern const char x3_gXcNameMe022500[];
extern const char x3_gXcNameMe022700[];
extern const char x3_gXcNameMe022900[];
extern const char x3_gXcNameMe023000[];
extern const char x3_gXcNameMe023100[];
extern const char x3_gXcNameMe023200[];
extern const char x3_gXcNameMe023300[];
extern const char x3_gXcNameMe023400[];
extern const char x3_gXcNameMe023800[];
extern const char x3_gXcNameMe024000[];
extern const char x3_gXcNameMe024100[];
extern const char x3_gXcNameMe024200[];
extern const char x3_gXcNameMe024300[];
extern const char x3_gXcNameMe024400[];
extern const char x3_gXcNameMe024500[];
extern const char x3_gXcNameMe024700[];
extern const char x3_gXcNameMe024800[];
extern const char x3_gXcNameMe024900[];
extern const char x3_gXcNameMe025000[];
extern const char x3_gXcNameMe025050[];
extern const char x3_gXcNameMe025200[];
extern const char x3_gXcNameMe025400[];
extern const char x3_gXcNameMe025500[];
extern const char x3_gXcNameMe025900[];
extern const char x3_gXcNameMe025920[];
extern const char x3_gXcNameMe030200[];
extern const char x3_gXcNameMe030300[];
extern const char x3_gXcNameMe030400[];
extern const char x3_gXcNameMe030500[];
extern const char x3_gXcNameMe030710[];
extern const char x3_gXcNameMe030800[];
extern const char x3_gXcNameMe031000[];
extern const char x3_gXcNameMe031100[];
extern const char x3_gXcNameMe040100[];
extern const char x3_gXcNameMe040200[];
extern const char x3_gXcNameMe040300[];
extern const char x3_gXcNameMe040400[];
extern const char x3_gXcNameMe040410[];
extern const char x3_gXcNameMe040500[];
extern const char x3_gXcNameMe040800[];
extern const char x3_gXcNameMe040900[];
extern const char x3_gXcNameMe040910[];
extern const char x3_gXcNameMe040920[];
extern const char x3_gXcNameMe041000[];
extern const char x3_gXcNameMe041100[];
extern const char x3_gXcNameMe041300[];
extern const char x3_gXcNameMe041500[];
extern const char x3_gXcNameMe041600[];
extern const char x3_gXcNameMe041700[];
extern const char x3_gXcNameMe041800[];
extern const char x3_gXcNameMe041900[];
extern const char x3_gXcNameMe041910[];
extern const char x3_gXcNameMe050010[];
extern const char x3_gXcNameMe050100[];
extern const char x3_gXcNameMe050250[];
extern const char x3_gXcNameMe050300[];
extern const char x3_gXcNameMe050400[];
extern const char x3_gXcNameMe050500[];
extern const char x3_gXcNameMe050600[];
extern const char x3_gXcNameMe050700[];
extern const char x3_gXcNameMe050800[];
extern const char x3_gXcNameMe050810[];
extern const char x3_gXcNameMe050900[];
extern const char x3_gXcNameMe051000[];
extern const char x3_gXcNameMe051100[];
extern const char x3_gXcNameMe051200[];
extern const char x3_gXcNameMe051205[];
extern const char x3_gXcNameMe051210[];
extern const char x3_gXcNameMe051220[];
extern const char x3_gXcNameMe051230[];
extern const char x3_gXcNameMe051300[];
extern const char x3_gXcNameMe051320[];
extern const char x3_gXcNameMe051350[];
extern const char x3_gXcNameMe060010[];
extern const char x3_gXcNameMe060100[];
extern const char x3_gXcNameMe060200[];
extern const char x3_gXcNameMe060310[];
extern const char x3_gXcNameMe060710[];
extern const char x3_gXcNameMe060800[];
extern const char x3_gXcNameMe060900[];
extern const char x3_gXcNameMe060950[];
extern const char x3_gXcNameMe061000[];
extern const char x3_gXcNameMe061100[];
extern const char x3_gXcNameMe061150[];
extern const char x3_gXcNameMe061200[];
extern const char x3_gXcNameMe061250[];
extern const char x3_gXcNameMe061300[];
extern const char x3_gXcNameMe061410[];
extern const char x3_gXcNameMe061500[];
extern const char x3_gXcNameMe061800[];
extern const char x3_gXcNameMe070110[];
extern const char x3_gXcNameMe070115[];
extern const char x3_gXcNameMe070120[];
extern const char x3_gXcNameMe070200[];
extern const char x3_gXcNameMe070210[];
extern const char x3_gXcNameMe070300[];
extern const char x3_gXcNameMe070600[];
extern const char x3_gXcNameMe070700[];
extern const char x3_gXcNameMe070800[];
extern const char x3_gXcNameMe070900[];
extern const char x3_gXcNameMe071100[];
extern const char x3_gXcNameMe071150[];
extern const char x3_gXcNameMe071200[];
extern const char x3_gXcNameMe071300[];
extern const char x3_gXcNameMe071600[];
extern const char x3_gXcNameMe071700[];
extern const char x3_gXcNameMe071900[];
extern const char x3_gXcNameMe072110[];
extern const char x3_gXcNameMe072130[];
extern const char x3_gXcNameMe072200[];
extern const char x3_gXcNameMe072210[];
extern const char x3_gXcNameMe072300[];
extern const char x3_gXcNameMe072500[];
extern const char x3_gXcNameMe072710[];
extern const char x3_gXcNameMe073010[];
extern const char x3_gXcNameMe073110[];
extern const char x3_gXcNameMe073400[];
extern const char x3_gXcNameMe073700[];
extern const char x3_gXcNameMe080020[];
extern const char x3_gXcNameMe080040[];
extern const char x3_gXcNameMe080050[];
extern const char x3_gXcNameMe080060[];
extern const char x3_gXcNameMe080070[];
extern const char x3_gXcNameMe080080[];
extern const char x3_gXcNameMe080100[];
extern const char x3_gXcNameMe080150[];
extern const char x3_gXcNameMe080200[];
extern const char x3_gXcNameMe080300[];
extern const char x3_gXcNameMe080310[];
extern const char x3_gXcNameMe080500[];
extern const char x3_gXcNameMe080810[];
extern const char x3_gXcNameMe081000[];
extern const char x3_gXcNameMe081150[];
extern const char x3_gXcNameMe081200[];
extern const char x3_gXcNameMe081250[];
extern const char x3_gXcNameMe081300[];
extern const char x3_gXcNameMe081350[];
extern const char x3_gXcNameMe081400[];
extern const char x3_gXcNameMe081410[];
extern const char x3_gXcNameMe081510[];
extern const char x3_gXcNameMe081530[];
extern const char x3_gXcNameMe081700[];
extern const char x3_gXcNameMe081710[];
extern const char x3_gXcNameMe081720[];
extern const char x3_gXcNameMe081750[];
extern const char x3_gXcNameMe081760[];
extern const char x3_gXcNameMe081900[];
extern const char x3_gXcNameMe082000[];
extern const char x3_gXcNameMe082100[];
extern const char x3_gXcNameMe082200[];
extern const char x3_gXcNameMe082300[];
extern const char x3_gXcNameMe082400[];
extern const char x3_gXcNameMe082500[];
extern const char x3_gXcNameMe082600[];
extern const char x3_gXcNameMe082700[];
extern const char x3_gXcNameMe082900[];
extern const char x3_gXcNameMe083100[];
extern const char x3_gXcNameMe083310[];
extern const char x3_gXcNameMe083400[];
extern const char x3_gXcNameMe083500[];
extern const char x3_gXcNameMe083700[];
extern const char x3_gXcNameMe090150[];
extern const char x3_gXcNameMe090250[];
extern const char x3_gXcNameMe090300[];
extern const char x3_gXcNameMe090400[];
extern const char x3_gXcNameMe090410[];
extern const char x3_gXcNameMe090420[];
extern const char x3_gXcNameMe090500[];
extern const char x3_gXcNameMe090600[];
extern const char x3_gXcNameMe090610[];
extern const char x3_gXcNameMe090800[];
extern const char x3_gXcNameMe091200[];
extern const char x3_gXcNameMe091300[];
extern const char x3_gXcNameMe091400[];
extern const char x3_gXcNameMe091700[];
extern const char x3_gXcNameMe091900[];
extern const char x3_gXcNameMe092000[];
extern const char x3_gXcNameMe092400[];
extern const char x3_gXcNameMe092500[];
extern const char x3_gXcNameMe092610[];
extern const char x3_gXcNameMe092700[];
extern const char x3_gXcNameMe092800[];
extern const char x3_gXcNameMe093200[];
extern const char x3_gXcNameMe093700[];
extern const char x3_gXcNameMe093810[];
extern const char x3_gXcNameMe093820[];
extern const char x3_gXcNameMe093840[];
extern const char x3_gXcNameMe093850[];
extern const char x3_gXcNameMe093860[];
extern const char x3_gXcNameMe093900[];
extern const char x3_gXcNameMe094000[];
extern const char x3_gXcNameMe094100[];
extern const char x3_gXcNameMe094200[];
extern const char x3_gXcNameMe094300[];
extern const char x3_gXcNameMe094810[];
extern const char x3_gXcNameMe094910[];
extern const char x3_gXcNameMe100110[];
extern const char x3_gXcNamePacBat[];
extern const char x3_gXcNameShionSp01a[];
extern const char x3_gXcNameShionSp02a[];
extern const char x3_gXcNameShionSp03a[];
extern const char x3_gXcNameJinSp01a[];
extern const char x3_gXcNameJinSp02a[];
extern const char x3_gXcNameMomoSp01a[];
extern const char x3_gXcNameMomoSp02a[];
extern const char x3_gXcNameMomoSp03a[];
extern const char x3_gXcNameKosmosSp02a[];
extern const char x3_gXcNameKosmosSp03a[];
extern const char x3_gXcNameChaosSp01a[];
extern const char x3_gXcNameChaosSp02a[];
extern const char x3_gXcNameChaosSp03a[];
extern const char x3_gXcNameJrSp01a[];
extern const char x3_gXcNameJrSp02a[];
extern const char x3_gXcNameJrSp03a[];
extern const char x3_gXcNameZebulunSp01a[];
extern const char x3_gXcNameZebulunSp02a[];
extern const char x3_gXcNameZebulunSp03a[];
extern const char x3_gXcNameDinahSp02a[];
extern const char x3_gXcNameDinahSp03a[];
extern const char x3_gXcNameTop004Sp01a[];
extern const char x3_gXcNameTop005Sp01a[];
extern const char x3_gXcNameTop008Sp01a[];
extern const char x3_gXcNameTop010Sp01a[];
extern const char x3_gXcNameTop011Sp01a[];
extern const char x3_gXcNameTop019Sp01a[];
extern const char x3_gXcNameTop020Sp01a[];
extern const char x3_gXcNameTop021Sp01a[];
extern const char x3_gXcNameTop022Sp01a[];
extern const char x3_gXcNameTop024Sp01a[];
extern const char x3_gXcNameTop025Sp01a[];
extern const char x3_gXcNameTop026Sp01a[];
extern const char x3_gXcNameTop028Sp01a[];
extern const char x3_gXcNameTop029Sp01a[];
extern const char x3_gXcNameTop031Sp01a[];
extern const char x3_gXcNameTopDmy0[];
extern const char x3_gXcNameTopDmy1[];
extern const char x3_gXcNameTopDmy2[];
extern const char x3_gXcNameTopDmy3[];
extern const char x3_gXcNameTopDmy4[];
extern const char x3_gXcNameEtl001[];
extern const char x3_gXcNameEtl002[];
extern const char x3_gXcNameEtl003[];
extern const char x3_gXcNameEtl004[];
extern const char x3_gXcNameEtl005[];
extern const char x3_gXcNameEtl006[];
extern const char x3_gXcNameEtl007[];
extern const char x3_gXcNameEtl008[];
extern const char x3_gXcNameEtl009[];
extern const char x3_gXcNameEtl010[];
extern const char x3_gXcNameEtl011[];
extern const char x3_gXcNameEtl012[];
extern const char x3_gXcNameEtl013[];
extern const char x3_gXcNameEtl014[];
extern const char x3_gXcNameEtl015[];
extern const char x3_gXcNameEtl016[];
extern const char x3_gXcNameEtl017[];
extern const char x3_gXcNameEtl018[];
extern const char x3_gXcNameEtl019[];
extern const char x3_gXcNameEtl020[];
extern const char x3_gXcNameEtl021[];
extern const char x3_gXcNameEtl022[];
extern const char x3_gXcNameEtl023[];
extern const char x3_gXcNameEtl024[];
extern const char x3_gXcNameEtl025[];
extern const char x3_gXcNameEtl026[];
extern const char x3_gXcNameEtl027[];
extern const char x3_gXcNameEtl028[];
extern const char x3_gXcNameEtl029[];
extern const char x3_gXcNameEtl030[];
extern const char x3_gXcNameEtl031[];
extern const char x3_gXcNameEtl032[];
extern const char x3_gXcNameEtl033[];
extern const char x3_gXcNameEtl034[];
extern const char x3_gXcNameEtl035[];
extern const char x3_gXcNameEtl036[];
extern const char x3_gXcNameEtl037[];
extern const char x3_gXcNameEtl038[];
extern const char x3_gXcNameEtl039[];
extern const char x3_gXcNameEtl040[];
extern const char x3_gXcNameEtl041[];
extern const char x3_gXcNameEtl042[];
extern const char x3_gXcNameEtl043[];
extern const char x3_gXcNameEtl044[];
extern const char x3_gXcNameEtl045[];
extern const char x3_gXcNameEtl046[];
extern const char x3_gXcNameEtl047[];
extern const char x3_gXcNameEtl048[];
extern const char x3_gXcNameEtl049[];
extern const char x3_gXcNameEtl050[];
extern const char x3_gXcNameEtl051[];
extern const char x3_gXcNameEtl052[];
extern const char x3_gXcNameEtl053[];
extern const char x3_gXcNameEtl054[];
extern const char x3_gXcNameEtl055[];
extern const char x3_gXcNameEtl056[];
extern const char x3_gXcNameEtl057[];
extern const char x3_gXcNameEtl058[];
extern const char x3_gXcNameEtl059[];
extern const char x3_gXcNameEtl060[];
extern const char x3_gXcNameEtl061[];
extern const char x3_gXcNameEtl062[];
extern const char x3_gXcNameEtl063[];
extern const char x3_gXcNameEtl064[];
extern const char x3_gXcNameEtl065[];
extern const char x3_gXcNameEtl066[];
extern const char x3_gXcNameEtl067[];
extern const char x3_gXcNameEtl068[];
extern const char x3_gXcNameEtl069[];
extern const char x3_gXcNameEtl070[];
extern const char x3_gXcNameEtl071[];
extern const char x3_gXcNameEtl072[];
extern const char x3_gXcNameEtl073[];
extern const char x3_gXcNameEtl074[];
extern const char x3_gXcNameEtl075[];
extern const char x3_gXcNameEtl076[];
extern const char x3_gXcNameEtl077[];
extern const char x3_gXcNameEtl078[];
extern const char x3_gXcNameEtl079[];
extern const char x3_gXcNameEtl080[];
extern const char x3_gXcNameEtl081[];
extern const char x3_gXcNameEtl082[];
extern const char x3_gXcNameEtl083[];
extern const char x3_gXcNameEtl084[];
extern const char x3_gXcNameEtl085[];
extern const char x3_gXcNameEtl086[];
extern const char x3_gXcNameEtl087[];
extern const char x3_gXcNameEtl088[];
extern const char x3_gXcNameItm001[];
extern const char x3_gXcNameItm002[];
extern const char x3_gXcNameItm003[];
extern const char x3_gXcNameItm004[];
extern const char x3_gXcNameItm005[];
extern const char x3_gXcNameItm006[];
extern const char x3_gXcNameItm007[];
extern const char x3_gXcNameItm008[];
extern const char x3_gXcNameItm009[];
extern const char x3_gXcNameItm010[];
extern const char x3_gXcNameItm011[];
extern const char x3_gXcNameItm012[];
extern const char x3_gXcNameItm013[];
extern const char x3_gXcNameItm014[];
extern const char x3_gXcNameItm015[];
extern const char x3_gXcNameItm016[];
extern const char x3_gXcNameItm017[];
extern const char x3_gXcNameItm018[];
extern const char x3_gXcNameItm019[];
extern const char x3_gXcNameItm020[];
extern const char x3_gXcNameItm021[];
extern const char x3_gXcNameItm022[];
extern const char x3_gXcNameItm023[];
extern const char x3_gXcNameItm024[];
extern const char x3_gXcNameItm025[];
extern const char x3_gXcNameItm026[];
extern const char x3_gXcNameItm027[];
extern const char x3_gXcNameItm028[];
extern const char x3_gXcNameItm029[];
extern const char x3_gXcNameItm030[];
extern const char x3_gXcNameItm031[];
extern const char x3_gXcNameItm032[];
extern const char x3_gXcNameItm033[];
extern const char x3_gXcNameItm034[];
extern const char x3_gXcNameItm035[];
extern const char x3_gXcNameItm036[];
extern const char x3_gXcNameItm037[];
extern const char x3_gXcNameItm038[];
extern const char x3_gXcNameItm039[];
extern const char x3_gXcNameItm040[];
extern const char x3_gXcNameItm041[];
extern const char x3_gXcNameItm042[];
extern const char x3_gXcNameItm043[];
extern const char x3_gXcNameItm044[];
extern const char x3_gXcNameMot[];
extern const char x3_gXcNameFaceAllFap[];
extern const char x3_gXcNameEfEsp[];
extern const char x3_gXcNameDefaultEsp[];
extern const char x3_gXcNameCfdefEsp[];
extern const char x3_gXcNameEfMap[];
extern const char x3_gXcNameSndDat[];
extern const char x3_gXcNameSndAdx[];
extern const char x3_gAssetCodeE01Text[];
extern const char x3_gAssetCodeE02Text[];
extern const char x3_gAssetCodeE03Text[];
extern const char x3_gXcNameE03B[];
extern const char x3_gAssetCodeE04Text[];
extern const char x3_gAssetCodeE05Text[];
extern const char x3_gAssetCodeE06Text[];
extern const char x3_gAssetCodeE07Text[];
extern const char x3_gAssetCodeE08Text[];
extern const char x3_gAssetCodeE10Text[];
extern const char x3_gXcNameE10B[];
extern const char x3_gAssetCodeE11Text[];
extern const char x3_gXcNameE11B[];
extern const char x3_gAssetCodeE12Text[];
extern const char x3_gXcNameE12B[];
extern const char x3_gAssetCodeE14Text[];
extern const char x3_gAssetCodeE15Text[];
extern const char x3_gAssetCodeE16Text[];
extern const char x3_gXcNameE171[];
extern const char x3_gXcNameE172[];
extern const char x3_gAssetCodeE18Text[];
extern const char x3_gAssetCodeE19Text[];
extern const char x3_gXcNameE192[];
extern const char x3_gAssetCodeE20Text[];
extern const char x3_gAssetCodeE21Text[];
extern const char x3_gXcNameE21B[];
extern const char x3_gAssetCodeE22Text[];
extern const char x3_gXcNameE22B[];
extern const char x3_gXcNameE24A[];
extern const char x3_gXcNameE24B[];
extern const char x3_gAssetCodeE25Text[];
extern const char x3_gXcNameE25B[];
extern const char x3_gAssetCodeE26Text[];
extern const char x3_gXcNameE26B[];
extern const char x3_gAssetCodeE27Text[];
extern const char x3_gXcNameE27B[];
extern const char x3_gAssetCodeE28Text[];
extern const char x3_gXcNameE291[];
extern const char x3_gXcNameE292[];
extern const char x3_gAssetCodeE30Text[];
extern const char x3_gXcNameE30B[];
extern const char x3_gXcNameE30C[];
extern const char x3_gAssetCodeE31Text[];
extern const char x3_gAssetCodeE32Text[];
extern const char x3_gAssetCodeE35Text[];
extern const char x3_gXcNameE36A[];
extern const char x3_gXcNameE36B[];
extern const char x3_gAssetCodeE37Text[];
extern const char x3_gXcNameE37B[];
extern const char x3_gAssetCodeE38Text[];
extern const char x3_gXcNameE38B[];
extern const char x3_gAssetCodeE39Text[];
extern const char x3_gXcNameE39B[];
extern const char x3_gXcNameE401[];
extern const char x3_gXcNameE402[];
extern const char x3_gXcNameE411[];
extern const char x3_gXcNameE412[];
extern const char x3_gXcNameE413[];
extern const char x3_gAssetCodeE42Text[];
extern const char x3_gAssetCodeE43Text[];
extern const char x3_gAssetCodeE44Text[];
extern const char x3_gAssetCodeE45Text[];
extern const char x3_gXcNameE461[];
extern const char x3_gXcNameE462[];
extern const char x3_gAssetCodeE47Text[];
extern const char x3_gXcNameE47B[];
extern const char x3_gXcNameE481[];
extern const char x3_gXcNameE482[];
extern const char x3_gXcNameE482B[];
extern const char x3_gAssetCodeE49Text[];
extern const char x3_gXcNameE49B[];
extern const char x3_gAssetCodeE50Text[];
extern const char x3_gXcNameE511[];
extern const char x3_gXcNameE511B[];
extern const char x3_gXcNameE512A[];
extern const char x3_gXcNameE512B[];
extern const char x3_gAssetCodeE52Text[];
extern const char x3_gAssetCodeE53Text[];
extern const char x3_gAssetCodeE54Text[];
extern const char x3_gXcNameE55EndingFullsize[];
extern const char x3_gXcNameE551[];
extern const char x3_gXcNameE552[];
extern const char x3_gAssetCodeC01Text[];
extern const char x3_gXcNameC01B[];
extern const char x3_gAssetCodeC02Text[];
extern const char x3_gXcNameC02B[];
extern const char x3_gAssetCodeC03Text[];
extern const char x3_gAssetCodeC04Text[];
extern const char x3_gXcNameC04B[];
extern const char x3_gAssetCodeC05Text[];
extern const char x3_gXcNameC05B[];
extern const char x3_gAssetCodeC06Text[];
extern const char x3_gAssetCodeC07Text[];
extern const char x3_gAssetCodeC08Text[];
extern const char x3_gXcNameC08B[];
extern const char x3_gAssetCodeC09Text[];
extern const char x3_gAssetCodeC10Text[];
extern const char x3_gXcNameC10B[];
extern const char x3_gAssetCodeC11Text[];
extern const char x3_gXcNameC11B[];
extern const char x3_gAssetCodeC12Text[];
extern const char x3_gAssetCodeC13Text[];
extern const char x3_gAssetCodeC14Text[];
extern const char x3_gAssetCodeC15Text[];
extern const char x3_gXcNameC15B[];
extern const char x3_gAssetCodeC16Text[];
extern const char x3_gAssetCodeC17Text[];
extern const char x3_gAssetCodeC18Text[];
extern const char x3_gAssetCodeC19Text[];
extern const char x3_gAssetCodeC20Text[];
extern const char x3_gAssetCodeC21Text[];
extern const char x3_gAssetCodeC22Text[];
extern const char x3_gAssetCodeC23Text[];
extern const char x3_gXcNameC23B[];
extern const char x3_gAssetCodeC24Text[];
extern const char x3_gAssetCodeA01Text[];
extern const char x3_gAssetCodeS01Text[];
extern const char x3_gAssetCodeS02Text[];
extern const char x3_gAssetCodeS04Text[];
extern const char x3_gXcNameS05A[];
extern const char x3_gXcNameS05B[];
extern const char x3_gXcNameS05C[];
extern const char x3_gAssetCodeM02Text[];
extern const char x3_gAssetCodeM09Text[];
extern const char x3_gAssetCodeM11Text[];
extern const char x3_gAssetCodeM32Text[];
extern const char x3_gAssetCodeM55Text[];
extern const char x3_gXcNameM55B[];
extern const char x3_gAssetCodeM56Text[];
extern const char x3_gAssetCodeM57Text[];
extern const char x3_gAssetCodeM78Text[];
extern const char x3_gAssetCodeB01Text[];
extern const char x3_gAssetCodeB02Text[];
extern const char x3_gAssetCodeB03Text[];
extern const char x3_gAssetCodeB04Text[];
extern const char x3_gAssetCodeB05Text[];
extern const char x3_gAssetCodeB06Text[];
extern const char x3_gAssetCodeB07Text[];
extern const char x3_gAssetCodeB08Text[];
extern const char x3_gAssetCodeB09Text[];
extern const char x3_gAssetCodeB10Text[];
extern const char x3_gAssetCodeB11Text[];
extern const char x3_gAssetCodeB12Text[];
extern const char x3_gAssetCodeB13Text[];
extern const char x3_gAssetCodeB14Text[];
extern const char x3_gAssetCodeB15Text[];
extern const char x3_gAssetCodeB16Text[];
extern const char x3_gAssetCodeB17Text[];
extern const char x3_gAssetCodeB18Text[];
extern const char x3_gAssetCodeB19Text[];
extern const char x3_gAssetCodeB20Text[];
extern const char x3_gAssetCodeB21Text[];
extern const char x3_gAssetCodeB22Text[];
extern const char x3_gXcNameM24[];
extern const char x3_gXcNameM30[];
extern const char x3_gXcNameM08[];
extern const char x3_gXcNameM11[];
extern const char x3_gXcNameM13[];
extern const char x3_gXcNameM14[];
extern const char x3_gXcNameC04C[];
extern const char x3_gXcNameC04D[];
extern const char x3_gXcNameC04E[];
extern const char x3_gXcNameC04F[];
extern const char x3_gXcNameB01B[];
extern const char x3_gXcNameB01C[];
extern const char x3_gXcNameSndAdxBatVoice[];
extern const char x3_gXcNameKosmos1Sp01a[];
extern const char x3_gXcNameKosmos1Sp02a[];
extern const char x3_gXcNameKosmos1Sp03a[];
extern const char x3_gXcNameKosmos2Sp01a[];
extern const char x3_gXcNameKosmos2Sp02a[];
extern const char x3_gXcNameKosmos2Sp03a[];
extern const char x3_gXcNameTop006Sp01a[];
extern const char x3_gXcNameTop013Sp01a[];
extern const char x3_gXcNameTop018Sp01a[];
extern const char x3_gXcNameTop027Sp01a[];
extern const char x3_gXcNameTop032Sp01a[];
extern const char x3_gXcNameBat[];
extern const char x3_gXcNameBatleBgSb[];
extern const char x3_gXcNameUMDB01Sb[];
extern const char x3_gXcNameUMDB02Sb[];
extern const char x3_gXcNameUMDB03Sb[];
extern const char x3_gXcNameUMDB04Sb[];
extern const char x3_gXcNameSPCB01Sb[];
extern const char x3_gXcNameMUJB01Sb[];
extern const char x3_gXcNameELSB01Sb[];
extern const char x3_gXcNameZDAB01Sb[];
extern const char x3_gXcNameZDAB02Sb[];
extern const char x3_gXcNameZDAB03Sb[];
extern const char x3_gXcNameZDAB04Sb[];
extern const char x3_gXcNameZDAB05Sb[];
extern const char x3_gXcNameRENB01Sb[];
extern const char x3_gXcNameRENB02Sb[];
extern const char x3_gXcNameRENB03Sb[];
extern const char x3_gXcNameMORB01Sb[];
extern const char x3_gXcNameMORB02Sb[];
extern const char x3_gXcNameMORB03Sb[];
extern const char x3_gXcNameKYOB01Sb[];
extern const char x3_gXcNameKYOB02Sb[];
extern const char x3_gXcNameDOUB01Sb[];
extern const char x3_gXcNameDOUB02Sb[];
extern const char x3_gXcNameCITB01Sb[];
extern const char x3_gXcNameHOSB01Sb[];
extern const char x3_gXcNameHOSB02Sb[];
extern const char x3_gXcNameHOSB03Sb[];
extern const char x3_gXcNameHOSB04Sb[];
extern const char x3_gXcNameHOSB05Sb[];
extern const char x3_gXcNameHOSB06Sb[];
extern const char x3_gXcNameHOSB07Sb[];
extern const char x3_gXcNameHOSB08Sb[];
extern const char x3_gXcNameRAVB01Sb[];
extern const char x3_gXcNameRAVB02Sb[];
extern const char x3_gXcNameRAVB03Sb[];
extern const char x3_gXcNameRAVB04Sb[];
extern const char x3_gXcNameMERB01Sb[];
extern const char x3_gXcNameMERB02Sb[];
extern const char x3_gXcNameMERB03Sb[];
extern const char x3_gXcNameDYUB01Sb[];
extern const char x3_gXcNameDYUB02Sb[];
extern const char x3_gXcNameDYUB03Sb[];
extern const char x3_gXcNameHAKB01Sb[];
extern const char x3_gXcNameHAKB02Sb[];
extern const char x3_gXcNameHAKB03Sb[];
extern const char x3_gXcNameHAKB04Sb[];
extern const char x3_gXcNameHAKB05Sb[];
extern const char x3_gXcNameHAKB06Sb[];
extern const char x3_gXcNameHAKB07Sb[];
extern const char x3_gXcNameHAKB08Sb[];
extern const char x3_gXcNameHAKB09Sb[];
extern const char x3_gXcNameHAKB10Sb[];
extern const char x3_gXcNameHAKB11Sb[];
extern const char x3_gXcNameHAKB12Sb[];
extern const char x3_gXcNameHAKB13Sb[];
extern const char x3_gXcNameMIKB01Sb[];
extern const char x3_gXcNameMIKB02Sb[];
extern const char x3_gXcNameMIKB03Sb[];
extern const char x3_gXcNameMIKB04Sb[];
extern const char x3_gXcNameMIKB05Sb[];
extern const char x3_gXcNameMIKB06Sb[];
extern const char x3_gXcNameMIKB07Sb[];
extern const char x3_gXcNameMIKB08Sb[];
extern const char x3_gXcNameMIKB09Sb[];
extern const char x3_gXcNameMIKB10Sb[];
extern const char x3_gXcNameMIKB11Sb[];
extern const char x3_gXcNameMIKB12Sb[];
extern const char x3_gXcNameMIKB13Sb[];
extern const char x3_gXcNameBatdatBin[];
extern const char x3_gXcNameRoboMvsBin[];
extern const char x3_gXcNameEvt[];
extern const char x3_gXcNameMov[];
extern const char x3_gXcNameMnu[];
extern const char x3_gXcNameWindow0Xtx[];
extern const char x3_gXcNameWindow1Xtx[];
extern const char x3_gXcNameWindow2Xtx[];
extern const char x3_gXcNameMenutextTxd[];
extern const char x3_gXcNameNjBtlTextBin[];
extern const char x3_gXcNameNjDBcommonBin[];
extern const char x3_gXcNameDBCBin[];
extern const char x3_gXcNameDBC2Bin[];
extern const char x3_gXcNameSegmentFileDataBin[];
extern const char x3_gXcNameNjDataTextBin[];
extern const char x3_gXcNameMVtextBin[];
extern const char x3_gXcNameWallJpg[];
extern const char x3_gXcNameUmnPxy[];
extern const char x3_gXcNameUmnTxy[];
extern const char x3_gXcNameSkillbgBin[];
extern const char x3_gXcNameUmnBin[];
extern const char x3_gXcNameCtrlXtx[];
extern const char x3_gXcNameItemcapXtx[];
extern const char x3_gXcNameSegcapXtx[];
extern const char x3_gXcNameJpg[];
extern const char x3_gXcNameMvE3obj002Xap[];
extern const char x3_gXcNameMvE3obj003Xap[];
extern const char x3_gXcNameMvE3obj004Xap[];
extern const char x3_gXcNameMvE3obj005Xap[];
extern const char x3_gXcNameMvE3obj006Xap[];
extern const char x3_gXcNameMvE3obj022Xap[];
extern const char x3_gXcNameMvE3obj023Xap[];
extern const char x3_gXcNameMvE3obj024Xap[];
extern const char x3_gXcNameMvE3obj029Xap[];
extern const char x3_gXcNameMvE3obj074Xap[];
extern const char x3_gXcNameMvE3obj131Xap[];
extern const char x3_gXcNameMvE3obj148Xap[];
extern const char x3_gXcNameMvE3obj223Xap[];
extern const char x3_gXcNameMvC3maria00Xap[];
extern const char x3_gXcNameMvM3npdr12Xap[];
extern const char x3_gXcNameMvM3npdr15Xap[];
extern const char x3_gXcNameMvM3npcr17Xap[];
extern const char x3_gXcNameMvM3npcr19Xap[];
extern const char x3_gXcNameMvM3npcr20Xap[];
extern const char x3_gXcNameMvM3npdr21Xap[];
extern const char x3_gXcNameMvErude01Xap[];
extern const char x3_gXcNameMvErude02Xap[];
extern const char x3_gXcNameMvErude03Xap[];
extern const char x3_gXcNameMvTop031Xap[];
extern const char x3_gXcNameMvTop008Xap[];
extern const char x3_gXcNameC3Shion00Fap[];
extern const char x3_gXcNameC3AlbeltHFap[];
extern const char x3_gXcNameC3AllenHFap[];
extern const char x3_gXcNameC3ChaosHFap[];
extern const char x3_gXcNameC3GaignunH02Fap[];
extern const char x3_gXcNameC3GaignunHFap[];
extern const char x3_gXcNameC3JinHFap[];
extern const char x3_gXcNameC3JrHFap[];
extern const char x3_gXcNameC3KebinH01Fap[];
extern const char x3_gXcNameC3KebinHFap[];
extern const char x3_gXcNameC3KosmosoHFap[];
extern const char x3_gXcNameC3MarglisHFap[];
extern const char x3_gXcNameC3MomoHFap[];
extern const char x3_gXcNameC3ShionHFap[];
extern const char x3_gXcNameC3TerosHFap[];
extern const char x3_gXcNameC3VirgilH01Fap[];
extern const char x3_gXcNameC3VirgilHFap[];
extern const char x3_gXcNameC3VirhelmHFap[];
extern const char x3_gXcNameC3ZiggyHFap[];
extern const char x3_gXcNameMg1[];
extern const char x3_gXcNameMg1Com[];
extern const char x3_gXcNameMotionMGshion00Sme[];
extern const char x3_gXcNameMotionMGjr00Sme[];
extern const char x3_gXcNameMotionMGmomoSme[];
extern const char x3_gXcNameMotionMGziggy00Sme[];
extern const char x3_gXcNameMotionMGjin00Sme[];
extern const char x3_gXcNameMotionMGchaos00Sme[];
extern const char x3_gXcNameMotionMGkosmos00Sme[];
extern const char x3_gXcNameMotionMGallen00Sme[];
extern const char x3_gXcNameMotionMGmathewsSme[];
extern const char x3_gXcNameMotionMGtonnySme[];
extern const char x3_gXcNameMotionMGhammerSme[];
extern const char x3_gXcNameMotionMGhakaseSme[];
extern const char x3_gXcNameMotionMGscottSme[];
extern const char x3_gXcNameMotionMGmiyuki00Sme[];
extern const char x3_gXcNameMotionMGalbeltSme[];
extern const char x3_gXcNameMotionMGgaignunSme[];
extern const char x3_gXcNameMotionMGcanan00Sme[];
extern const char x3_gXcNameMotionMGmarySme[];
extern const char x3_gXcNameMotionMGshelleySme[];
extern const char x3_gXcNameProg[];
extern const char x3_gXcNameMap[];
extern const char x3_gXcNameChr[];
extern const char x3_gXcNameWpn[];
extern const char x3_gXcNameXtx[];
extern const char x3_gXcNameSme[];
extern const char x3_gXcNameEsp[];
extern const char x3_gXcNameDat[];
extern const char x3_gXcNameDap[];
extern const char x3_gXcNameAdx[];
extern const char x3_gSoundBankSuffixText[];

const char *x3_gXcMdlMapCfNames[284] = {
    x3_gXcNameMdlMapCf, x3_gXcNameE3CIT01, x3_gXcNameE3CIT02, x3_gXcNameE3CIT03, x3_gXcNameE3CIT04, x3_gXcNameE3CIT05, x3_gXcNameE3CIT06,
    x3_gXcNameE3CIT07,  x3_gXcNameE3CIT08, x3_gXcNameE3CIT09, x3_gXcNameE3CIT10, x3_gXcNameE3CIT11, x3_gXcNameE3DOU01, x3_gXcNameE3DOU02,
    x3_gXcNameE3DOU03,  x3_gXcNameE3DOU04, x3_gXcNameE3DOU05, x3_gXcNameE3DOU06, x3_gXcNameE3DOU07, x3_gXcNameE3DOU08, x3_gXcNameE3DOU09,
    x3_gXcNameE3DOU10,  x3_gXcNameE3DOU11, x3_gXcNameE3DOU12, x3_gXcNameE3DYU01, x3_gXcNameE3DYU02, x3_gXcNameE3DYU03, x3_gXcNameE3DYU04,
    x3_gXcNameE3DYU05,  x3_gXcNameE3DYU06, x3_gXcNameE3DYU07, x3_gXcNameE3DYU08, x3_gXcNameE3DYU09, x3_gXcNameE3DYU10, x3_gXcNameE3DYU11,
    x3_gXcNameE3DYU12,  x3_gXcNameE3DYU13, x3_gXcNameE3ELS01, x3_gXcNameE3ELS02, x3_gXcNameE3ELS03, x3_gXcNameE3ELS04, x3_gXcNameE3ELS05,
    x3_gXcNameE3ELS06,  x3_gXcNameE3ELS07, x3_gXcNameE3ELS08, x3_gXcNameE3ELS09, x3_gXcNameE3ELS10, x3_gXcNameE3HAK01, x3_gXcNameE3HAK02,
    x3_gXcNameE3HAK03,  x3_gXcNameE3HAK04, x3_gXcNameE3HAK05, x3_gXcNameE3HAK06, x3_gXcNameE3HAK07, x3_gXcNameE3HAK08, x3_gXcNameE3HAK09,
    x3_gXcNameE3HAK10,  x3_gXcNameE3HAK11, x3_gXcNameE3HAK12, x3_gXcNameE3HAK13, x3_gXcNameE3HAK14, x3_gXcNameE3HAK15, x3_gXcNameE3HAK16,
    x3_gXcNameE3HAK17,  x3_gXcNameE3HAK18, x3_gXcNameE3HAK19, x3_gXcNameE3HAK20, x3_gXcNameE3HAK21, x3_gXcNameE3HAK22, x3_gXcNameE3HOS01,
    x3_gXcNameE3HOS02,  x3_gXcNameE3HOS03, x3_gXcNameE3HOS04, x3_gXcNameE3HOS05, x3_gXcNameE3HOS06, x3_gXcNameE3HOS07, x3_gXcNameE3HOS08,
    x3_gXcNameE3HOS09,  x3_gXcNameE3HOS10, x3_gXcNameE3HOS11, x3_gXcNameE3HOS12, x3_gXcNameE3HOS13, x3_gXcNameE3HOS14, x3_gXcNameE3HOS15,
    x3_gXcNameE3HOS16,  x3_gXcNameE3HOS17, x3_gXcNameE3HOS18, x3_gXcNameE3HOS19, x3_gXcNameE3HOS20, x3_gXcNameE3HOS21, x3_gXcNameE3HOS22,
    x3_gXcNameE3HOS23,  x3_gXcNameE3HOS24, x3_gXcNameE3HOS25, x3_gXcNameE3KYM01, x3_gXcNameE3KYM02, x3_gXcNameE3KYO01, x3_gXcNameE3KYO02,
    x3_gXcNameE3KYO03,  x3_gXcNameE3KYO04, x3_gXcNameE3KYO05, x3_gXcNameE3KYO06, x3_gXcNameE3KYO07, x3_gXcNameE3MER01, x3_gXcNameE3MER02,
    x3_gXcNameE3MER03,  x3_gXcNameE3MER04, x3_gXcNameE3MER05, x3_gXcNameE3MER06, x3_gXcNameE3MER07, x3_gXcNameE3MIK01, x3_gXcNameE3MIK02,
    x3_gXcNameE3MIK03,  x3_gXcNameE3MIK04, x3_gXcNameE3MIK05, x3_gXcNameE3MIK06, x3_gXcNameE3MIK07, x3_gXcNameE3MIK08, x3_gXcNameE3MIK09,
    x3_gXcNameE3MIK10,  x3_gXcNameE3MIK11, x3_gXcNameE3MIK12, x3_gXcNameE3MIK13, x3_gXcNameE3MIK14, x3_gXcNameE3MIK15, x3_gXcNameE3MIK16,
    x3_gXcNameE3MIK17,  x3_gXcNameE3MIK18, x3_gXcNameE3MIK19, x3_gXcNameE3MIK20, x3_gXcNameE3MIK21, x3_gXcNameE3MIK22, x3_gXcNameE3MIK23,
    x3_gXcNameE3MIK24,  x3_gXcNameE3MIK25, x3_gXcNameE3MOR01, x3_gXcNameE3MOR02, x3_gXcNameE3MOR03, x3_gXcNameE3MOR04, x3_gXcNameE3MOR05,
    x3_gXcNameE3MOR06,  x3_gXcNameE3MOR07, x3_gXcNameE3MOR08, x3_gXcNameE3MOR09, x3_gXcNameE3MOR10, x3_gXcNameE3MOR11, x3_gXcNameE3MOR12,
    x3_gXcNameE3MOR13,  x3_gXcNameE3MOR14, x3_gXcNameE3MOR15, x3_gXcNameE3MOR16, x3_gXcNameE3MOR17, x3_gXcNameE3MUJ01, x3_gXcNameE3MUJ02,
    x3_gXcNameE3MUJ03,  x3_gXcNameE3MUJ04, x3_gXcNameE3MUJ05, x3_gXcNameE3RAV01, x3_gXcNameE3RAV02, x3_gXcNameE3RAV03, x3_gXcNameE3RAV04,
    x3_gXcNameE3RAV05,  x3_gXcNameE3RAV06, x3_gXcNameE3RAV07, x3_gXcNameE3RAV08, x3_gXcNameE3RAV09, x3_gXcNameE3RAV10, x3_gXcNameE3RAV11,
    x3_gXcNameE3RAV12,  x3_gXcNameE3RAV13, x3_gXcNameE3RAV14, x3_gXcNameE3RAV15, x3_gXcNameE3RAV16, x3_gXcNameE3RAV17, x3_gXcNameE3RAV18,
    x3_gXcNameE3RAV19,  x3_gXcNameE3RAV20, x3_gXcNameE3RAV21, x3_gXcNameE3RAV22, x3_gXcNameE3RAV23, x3_gXcNameE3REN01, x3_gXcNameE3REN02,
    x3_gXcNameE3REN03,  x3_gXcNameE3REN04, x3_gXcNameE3REN05, x3_gXcNameE3REN06, x3_gXcNameE3REN07, x3_gXcNameE3REN08, x3_gXcNameE3REN09,
    x3_gXcNameE3REN10,  x3_gXcNameE3REN11, x3_gXcNameE3REN12, x3_gXcNameE3REN13, x3_gXcNameE3REN14, x3_gXcNameE3REN15, x3_gXcNameE3REN16,
    x3_gXcNameE3REN17,  x3_gXcNameE3REN18, x3_gXcNameE3SYU01, x3_gXcNameE3SYU02, x3_gXcNameE3SYU03, x3_gXcNameE3SYU04, x3_gXcNameE3SYU05,
    x3_gXcNameE3SYU06,  x3_gXcNameE3SYU07, x3_gXcNameE3SYU08, x3_gXcNameE3SYU09, x3_gXcNameE3SYU10, x3_gXcNameE3SYU11, x3_gXcNameE3SYU12,
    x3_gXcNameE3SYU13,  x3_gXcNameE3SYU14, x3_gXcNameE3SYU15, x3_gXcNameE3UMD01, x3_gXcNameE3UMD02, x3_gXcNameE3UMD03, x3_gXcNameE3UMD04,
    x3_gXcNameE3UMD05,  x3_gXcNameE3UMD06, x3_gXcNameE3UMD07, x3_gXcNameE3UMD08, x3_gXcNameE3UMD09, x3_gXcNameE3UMD10, x3_gXcNameE3ZCF01,
    x3_gXcNameE3ZCF02,  x3_gXcNameE3ZCF03, x3_gXcNameE3ZCF04, x3_gXcNameE3ZCF05, x3_gXcNameE3ZCF06, x3_gXcNameE3ZCF07, x3_gXcNameE3ZCF08,
    x3_gXcNameE3ZCF09,  x3_gXcNameE3ZCF10, x3_gXcNameE3ZCF11, x3_gXcNameE3ZCF12, x3_gXcNameE3ZCF13, x3_gXcNameE3ZCF14, x3_gXcNameE3ZCF15,
    x3_gXcNameE3ZCF16,  x3_gXcNameE3ZDA01, x3_gXcNameE3ZDA02, x3_gXcNameE3ZDA03, x3_gXcNameE3ZDA04, x3_gXcNameE3ZDA05, x3_gXcNameE3ZDA06,
    x3_gXcNameE3ZDA07,  x3_gXcNameE3ZDA08, x3_gXcNameE3ZDA09, x3_gXcNameE3ZDA10, x3_gXcNameE3ZDA11, x3_gXcNameE3ZDA12, x3_gXcNameE3ZDA13,
    x3_gXcNameE3ZDA14,  x3_gXcNameE3ZDA15, x3_gXcNameE3ZDA16, x3_gXcNameE3ZDA17, x3_gXcNameE3ZDA18, x3_gXcNameE3ZDA19, x3_gXcNameE3ZDA20,
    x3_gXcNameE3ZDA21,  x3_gXcNameE3ZDA22, x3_gXcNameE3MEV01, x3_gXcNameE3MEV02, x3_gXcNameE3MEV03, x3_gXcNameE3MEV04, x3_gXcNameE3MEV05,
    x3_gXcNameE3MEV06,  x3_gXcNameE3MEV07, x3_gXcNameE3MEV08, x3_gXcNameE3MEV09, x3_gXcNameE3MEV10, x3_gXcNameE3MEV11, x3_gXcNameE3MEV12,
    x3_gXcNameE3MEV13,  x3_gXcNameE3MEV14, x3_gXcNameE3MEV15, x3_gXcNameE3MEV16, x3_gXcNameE3MEV17, x3_gXcNameE3MEV18, x3_gXcNameE3MEV19,
    x3_gXcNameE3MEV20,  x3_gXcNameE3MEV21, x3_gXcNameE3MEV22, x3_gXcNameE3MEV23};

const char *x3_gXcMdlMapBatNames[70] = {
    x3_gXcNameMdlMapBat, x3_gXcNameBatleBg, x3_gXcNameUMDB01, x3_gXcNameUMDB02, x3_gXcNameUMDB03, x3_gXcNameUMDB04, x3_gXcNameSPCB01,
    x3_gXcNameMUJB01,    x3_gXcNameELSB01,  x3_gXcNameZDAB01, x3_gXcNameZDAB02, x3_gXcNameZDAB03, x3_gXcNameZDAB04, x3_gXcNameZDAB05,
    x3_gXcNameRENB01,    x3_gXcNameRENB02,  x3_gXcNameRENB03, x3_gXcNameMORB01, x3_gXcNameMORB02, x3_gXcNameMORB03, x3_gXcNameKYOB01,
    x3_gXcNameKYOB02,    x3_gXcNameDOUB01,  x3_gXcNameDOUB02, x3_gXcNameCITB01, x3_gXcNameHOSB01, x3_gXcNameHOSB02, x3_gXcNameHOSB03,
    x3_gXcNameHOSB04,    x3_gXcNameHOSB05,  x3_gXcNameHOSB06, x3_gXcNameHOSB07, x3_gXcNameHOSB08, x3_gXcNameRAVB01, x3_gXcNameRAVB02,
    x3_gXcNameRAVB03,    x3_gXcNameRAVB04,  x3_gXcNameMERB01, x3_gXcNameMERB02, x3_gXcNameMERB03, x3_gXcNameDYUB01, x3_gXcNameDYUB02,
    x3_gXcNameDYUB03,    x3_gXcNameHAKB01,  x3_gXcNameHAKB02, x3_gXcNameHAKB03, x3_gXcNameHAKB04, x3_gXcNameHAKB05, x3_gXcNameHAKB06,
    x3_gXcNameHAKB07,    x3_gXcNameHAKB08,  x3_gXcNameHAKB09, x3_gXcNameHAKB10, x3_gXcNameHAKB11, x3_gXcNameHAKB12, x3_gXcNameHAKB13,
    x3_gXcNameMIKB01,    x3_gXcNameMIKB02,  x3_gXcNameMIKB03, x3_gXcNameMIKB04, x3_gXcNameMIKB05, x3_gXcNameMIKB06, x3_gXcNameMIKB07,
    x3_gXcNameMIKB08,    x3_gXcNameMIKB09,  x3_gXcNameMIKB10, x3_gXcNameMIKB11, x3_gXcNameMIKB12, x3_gXcNameMIKB13, x3_gXcNameBSPB01};

const char *x3_gXcTPrefixNames[2] = {x3_gCfPathPrefixText, 0};

const char *x3_gXcTPrefixNamesB[2] = {x3_gCfPathPrefixText, 0};

const char *x3_gXcMdlMapCfTstNames[284] = {x3_gXcNameMdlMapCfTst,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0};

const char *x3_gXcMdlMapCfChkNames[284] = {x3_gXcNameMdlMapCfChk,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0,
                                        0};

const char *x3_gXcMdlChrPcNames[74] = {x3_gXcNameMdlChrPc,    x3_gXcNameC3shion00,
                                    x3_gXcNameC3shion01,   x3_gXcNameC3shion02,
                                    x3_gXcNameC3shion03,   x3_gXcNameC3shion04,
                                    x3_gXcNameC3shion05,   x3_gXcNameC3shion06,
                                    x3_gXcNameC3shion07,   x3_gXcNameC3shion08,
                                    x3_gXcNameC3shion09,   x3_gXcNameC3shion10,
                                    x3_gXcNameC3shion11,   x3_gXcNameC3shion12,
                                    x3_gXcNameC3shion13,   x3_gXcNameC3shion99,
                                    x3_gXcNameC3kosmos00,  x3_gXcNameC3kosmos01,
                                    x3_gXcNameC3kosmos02,  x3_gXcNameC3kosmos03,
                                    x3_gXcNameC3kosmos04,  x3_gXcNameC3kosmos05,
                                    x3_gXcNameC3kosmos06,  x3_gXcNameC3kosmos07,
                                    x3_gXcNameC3momo00,    x3_gXcNameC3momo01,
                                    x3_gXcNameC3jr00,      x3_gXcNameC3jr01,
                                    x3_gXcNameC3jr02,      x3_gXcNameC3jr99,
                                    x3_gXcNameC3jin00,     x3_gXcNameC3jin01,
                                    x3_gXcNameC3jin02,     x3_gXcNameC3chaos00,
                                    x3_gXcNameC3chaos01,   x3_gXcNameC3chaos02,
                                    x3_gXcNameC3ziggy00,   x3_gXcNameC3ziggy01,
                                    x3_gXcNameC3allen00,   x3_gXcNameC3allen01,
                                    x3_gXcNameC3allen02,   x3_gXcNameC3canan00,
                                    x3_gXcNameC3miyuki00,  x3_gXcNameC3miyuki01,
                                    x3_gXcNameC3shionH00,  x3_gXcNameC3shionH04,
                                    x3_gXcNameC3shionH05,  x3_gXcNameC3shionH06,
                                    x3_gXcNameC3shionH09,  x3_gXcNameC3kosmosH00,
                                    x3_gXcNameC3kosmosH01, x3_gXcNameC3kosmosH04,
                                    x3_gXcNameC3kosmosH05, x3_gXcNameC3kosmosH06,
                                    x3_gXcNameC3kosmosH07, x3_gXcNameC3jrH00,
                                    x3_gXcNameC3jrH01,     x3_gXcNameC3jrH02,
                                    x3_gXcNameC3jinH00,    x3_gXcNameC3jinH01,
                                    x3_gXcNameC3jinH02,    x3_gXcNameC3chaosH00,
                                    x3_gXcNameC3chaosH01,  x3_gXcNameC3chaosH02,
                                    x3_gXcNameC3ziggyH00,  x3_gXcNameC3ziggyH01,
                                    x3_gXcNameC3allenH00,  x3_gXcNameC3allenH01,
                                    x3_gXcNameC3allenH03,  x3_gXcNameC3allen03,
                                    x3_gXcNameC3momoH00,   x3_gXcNameC3momoH01,
                                    x3_gXcNameC3kosmos17,  0};

const char *x3_gXcMdlChrNpcNames[84] = {
    x3_gXcNameMdlChrNpc,    x3_gXcNameC3kebin00,    x3_gXcNameC3kebin01,   x3_gXcNameC3kebin02,     x3_gXcNameC3kebin03,
    x3_gXcNameC3kebin04,    x3_gXcNameC3kebin05,    x3_gXcNameC3kebin06,   x3_gXcNameC3kebin07,     x3_gXcNameC3kemam00,
    x3_gXcNameC3kemam01,    x3_gXcNameC3voyager00,  x3_gXcNameC3voyager01, x3_gXcNameC3albelt00,    x3_gXcNameC3albelt01,
    x3_gXcNameC3virgil00,   x3_gXcNameC3virgil01,   x3_gXcNameC3virgil04,  x3_gXcNameC3virgil02,    x3_gXcNameC3virgil03,
    x3_gXcNameC3teros00,    x3_gXcNameC3virhelm00,  x3_gXcNameC3virhelm01, x3_gXcNameC3doctus00,    x3_gXcNameC3nephilim00,
    x3_gXcNameC3nephilim01, x3_gXcNameC3abel00,     x3_gXcNameC3abel01,    x3_gXcNameC3abel02,      x3_gXcNameC3marglis00,
    x3_gXcNameC3marglis01,  x3_gXcNameC3pelegri00,  x3_gXcNameC3pelegri01, x3_gXcNameC3richard00,   x3_gXcNameC3hermann00,
    x3_gXcNameC3sellers00,  x3_gXcNameC3hynlin00,   x3_gXcNameC3sergius00, x3_gXcNameC3togashi00,   x3_gXcNameC3yuri00,
    x3_gXcNameC3joachim00,  x3_gXcNameC3joachim01,  x3_gXcNameC3gaignun00, x3_gXcNameC3gaignun01,   x3_gXcNameC3gaignun02,
    x3_gXcNameC3gaignun03,  x3_gXcNameC3yuriev00,   x3_gXcNameC3yuriev01,  x3_gXcNameC3mary00,      x3_gXcNameC3shelley00,
    x3_gXcNameC3citren00,   x3_gXcNameC3sakura00,   x3_gXcNameC3tonny00,   x3_gXcNameC3hammer00,    x3_gXcNameC3mathews00,
    x3_gXcNameC3febronia00, x3_gXcNameC3febronia01, x3_gXcNameC3maria00,   x3_gXcNameC3hakase00,    x3_gXcNameC3scott00,
    x3_gXcNameC3shidad00,   x3_gXcNameC3shimam00,   x3_gXcNameC3helmer00,  x3_gXcNameC3mai00,       x3_gXcNameC3aizen00,
    x3_gXcNameC3virhelmH00, x3_gXcNameC3voyagerH01, x3_gXcNameC3albeltH00, x3_gXcNameC3gaignunH00,  x3_gXcNameC3gaignunH01,
    x3_gXcNameC3gaignunH02, x3_gXcNameC3kebinH01,   x3_gXcNameC3kebinH02,  x3_gXcNameC3kebinH03,    x3_gXcNameC3kebinH07,
    x3_gXcNameC3yurievH00,  x3_gXcNameC3yurievH01,  x3_gXcNameC3terosH00,  x3_gXcNameC3febroniaH00, x3_gXcNameC3marglisH00,
    x3_gXcNameC3virgilH01,  x3_gXcNameC3virgilH02,  x3_gXcNameC3virgilH03, x3_gXcNameC3virgilH04};

const char *x3_gXcMdlChrCfnNames[70] = {
    x3_gXcNameMdlChrCfn,   x3_gXcNameC3kereal00,  x3_gXcNameC3gfgsol00,  x3_gXcNameC3gfgsol01,  x3_gXcNameC3zoharm00,
    x3_gXcNameC3zoharm01,  x3_gXcNameC3zoharm02,  x3_gXcNameC3zoharm03,  x3_gXcNameC3zoharf00,  x3_gXcNameC3zoharf01,
    x3_gXcNameC3zoharf02,  x3_gXcNameC3uticrem00, x3_gXcNameC3uticrem01, x3_gXcNameC3uticrem02, x3_gXcNameC3uticref00,
    x3_gXcNameC3uticref01, x3_gXcNameC3uticref02, x3_gXcNameC3vecm00,    x3_gXcNameC3vecm01,    x3_gXcNameC3vecm02,
    x3_gXcNameC3vecm03,    x3_gXcNameC3vecm04,    x3_gXcNameC3vecf00,    x3_gXcNameC3vecf01,    x3_gXcNameC3vecf02,
    x3_gXcNameC3vecf03,    x3_gXcNameC3vecf04,    x3_gXcNameC3gfgm00,    x3_gXcNameC3gfgm01,    x3_gXcNameC3gfgm02,
    x3_gXcNameC3gfgm03,    x3_gXcNameC3gfgm04,    x3_gXcNameC3gfgf00,    x3_gXcNameC3gfgf01,    x3_gXcNameC3gfgf02,
    x3_gXcNameC3gfgf03,    x3_gXcNameC3gfgf04,    x3_gXcNameC3urtvm00,   x3_gXcNameC3uticm00,   x3_gXcNameC3uticm01,
    x3_gXcNameC3uticm02,   x3_gXcNameC3hyaku00,   x3_gXcNameC3gfgass00,  x3_gXcNameC3gfgass01,  x3_gXcNameC3gfgass02,
    x3_gXcNameC3dum00,     x3_gXcNameC3dum01,     x3_gXcNameC3dum02,     x3_gXcNameC3dum03,     x3_gXcNameC3duf00,
    x3_gXcNameC3duf01,     x3_gXcNameC3duf02,     x3_gXcNameC3realm00,   x3_gXcNameC3realf00,   x3_gXcNameC3brealm00,
    x3_gXcNameC3brealm01,  x3_gXcNameC3brealm02,  x3_gXcNameC3brealm03,  x3_gXcNameC3engm00,    x3_gXcNameC3engm01,
    x3_gXcNameC3engm02,    x3_gXcNameC3yurim00,   x3_gXcNameC3yurim01,   x3_gXcNameC3yurim02,   x3_gXcNameC3pelesol00,
    x3_gXcNameC3pelesol01, x3_gXcNameC3pelesol02, x3_gXcNameC3pelesol03, x3_gXcNameC3pelesol04, x3_gXcNameC3pelesol05};

const char *x3_gXcMdlChrCitNames[88] = {
    x3_gXcNameMdlChrCit,   x3_gXcNameC3rekidm100, x3_gXcNameC3rekidf100, x3_gXcNameC3reboy100,   x3_gXcNameC3reboy200,
    x3_gXcNameC3regirl100, x3_gXcNameC3regirl200, x3_gXcNameC3reman100,  x3_gXcNameC3rewoman100, x3_gXcNameC3reoldm100,
    x3_gXcNameC3reoldf100, x3_gXcNameC3mikidm100, x3_gXcNameC3mikidf100, x3_gXcNameC3miboy100,   x3_gXcNameC3miboy200,
    x3_gXcNameC3migirl100, x3_gXcNameC3migirl200, x3_gXcNameC3miman100,  x3_gXcNameC3miwoman100, x3_gXcNameC3mioldm100,
    x3_gXcNameC3mioldf100, x3_gXcNameC3kidm100,   x3_gXcNameC3kidm101,   x3_gXcNameC3kidm200,    x3_gXcNameC3kidm201,
    x3_gXcNameC3kidm300,   x3_gXcNameC3kidf100,   x3_gXcNameC3kidf101,   x3_gXcNameC3kidf200,    x3_gXcNameC3kidf201,
    x3_gXcNameC3kidf300,   x3_gXcNameC3boy100,    x3_gXcNameC3boy101,    x3_gXcNameC3boy200,     x3_gXcNameC3boy201,
    x3_gXcNameC3boy300,    x3_gXcNameC3boy301,    x3_gXcNameC3boy400,    x3_gXcNameC3boy401,     x3_gXcNameC3boy500,
    x3_gXcNameC3boy501,    x3_gXcNameC3boy600,    x3_gXcNameC3boy601,    x3_gXcNameC3girl100,    x3_gXcNameC3girl101,
    x3_gXcNameC3girl200,   x3_gXcNameC3girl201,   x3_gXcNameC3girl300,   x3_gXcNameC3girl301,    x3_gXcNameC3girl400,
    x3_gXcNameC3girl401,   x3_gXcNameC3girl500,   x3_gXcNameC3girl501,   x3_gXcNameC3man100,     x3_gXcNameC3man101,
    x3_gXcNameC3man200,    x3_gXcNameC3man201,    x3_gXcNameC3man300,    x3_gXcNameC3man301,     x3_gXcNameC3man400,
    x3_gXcNameC3man401,    x3_gXcNameC3woman100,  x3_gXcNameC3woman101,  x3_gXcNameC3woman200,   x3_gXcNameC3woman201,
    x3_gXcNameC3woman300,  x3_gXcNameC3woman301,  x3_gXcNameC3woman400,  x3_gXcNameC3woman401,   x3_gXcNameC3oldm100,
    x3_gXcNameC3oldm101,   x3_gXcNameC3oldm200,   x3_gXcNameC3oldm201,   x3_gXcNameC3oldf100,    x3_gXcNameC3oldf101,
    x3_gXcNameC3oldf200,   x3_gXcNameC3oldf201,   x3_gXcNameC3rorbo00,   x3_gXcNameC3rorbo01,    x3_gXcNameC3rorbo02,
    x3_gXcNameC3ukun00,    x3_gXcNameC3kitten00,  x3_gXcNameC3cat00,     x3_gXcNameC3dog00,      x3_gXcNameC3rat00,
    x3_gXcNameC3abby00,    x3_gXcNameC3saru00,    x3_gXcNameC3egirl00};

const char *x3_gXcMdlObjNames[398] = {x3_gXcNameMdlObj,     x3_gXcNameE3obj000,
                                   x3_gXcNameE3obj001,   x3_gXcNameE3obj002,
                                   x3_gXcNameE3obj003,   x3_gXcNameE3obj004,
                                   x3_gXcNameE3obj005,   x3_gXcNameE3obj006,
                                   x3_gXcNameE3obj007,   x3_gXcNameE3obj008,
                                   x3_gXcNameE3obj009,   x3_gXcNameE3obj010,
                                   x3_gXcNameE3obj011,   x3_gXcNameE3obj012,
                                   x3_gXcNameE3obj013,   x3_gXcNameE3obj014,
                                   x3_gXcNameE3obj015,   x3_gXcNameE3obj016,
                                   x3_gXcNameE3obj017,   x3_gXcNameE3obj018,
                                   x3_gXcNameE3obj019,   x3_gXcNameE3obj020,
                                   x3_gXcNameE3obj020a,  x3_gXcNameE3obj020b,
                                   x3_gXcNameE3obj020c,  x3_gXcNameE3obj020d,
                                   x3_gXcNameE3obj021,   x3_gXcNameE3obj022,
                                   x3_gXcNameE3obj023,   x3_gXcNameE3obj024,
                                   x3_gXcNameE3obj025,   x3_gXcNameE3obj026,
                                   x3_gXcNameE3obj027,   x3_gXcNameE3obj028,
                                   x3_gXcNameE3obj029,   x3_gXcNameE3obj030,
                                   x3_gXcNameE3obj031,   x3_gXcNameE3obj032,
                                   x3_gXcNameE3obj033,   x3_gXcNameE3obj034,
                                   x3_gXcNameE3obj035,   x3_gXcNameE3obj036,
                                   x3_gXcNameE3obj037,   x3_gXcNameE3obj038,
                                   x3_gXcNameE3obj039,   x3_gXcNameE3obj040,
                                   x3_gXcNameE3obj041,   x3_gXcNameE3obj042,
                                   x3_gXcNameE3obj043,   x3_gXcNameE3obj044,
                                   x3_gXcNameE3obj045,   x3_gXcNameE3obj046,
                                   x3_gXcNameE3obj047,   x3_gXcNameE3obj048,
                                   x3_gXcNameE3obj049,   x3_gXcNameE3obj050,
                                   x3_gXcNameE3obj051,   x3_gXcNameE3obj052,
                                   x3_gXcNameE3obj053,   x3_gXcNameE3obj054,
                                   x3_gXcNameE3obj055,   x3_gXcNameE3obj056,
                                   x3_gXcNameE3obj057,   x3_gXcNameE3obj058,
                                   x3_gXcNameE3obj059,   x3_gXcNameE3obj060,
                                   x3_gXcNameE3obj061,   x3_gXcNameE3obj062,
                                   x3_gXcNameE3obj063,   x3_gXcNameE3obj064,
                                   x3_gXcNameE3obj065,   x3_gXcNameE3obj066,
                                   x3_gXcNameE3obj067,   x3_gXcNameE3obj068a,
                                   x3_gXcNameE3obj068ab, x3_gXcNameE3obj068b,
                                   x3_gXcNameE3obj068bb, x3_gXcNameE3obj068c,
                                   x3_gXcNameE3obj068cb, x3_gXcNameE3obj068d,
                                   x3_gXcNameE3obj068e,  x3_gXcNameE3obj068eb,
                                   x3_gXcNameE3obj068f,  x3_gXcNameE3obj068fb,
                                   x3_gXcNameE3obj069a,  x3_gXcNameE3obj069ab,
                                   x3_gXcNameE3obj069b,  x3_gXcNameE3obj069c,
                                   x3_gXcNameE3obj069d,  x3_gXcNameE3obj069db,
                                   x3_gXcNameE3obj069e,  x3_gXcNameE3obj069eb,
                                   x3_gXcNameE3obj069f,  x3_gXcNameE3obj069fb,
                                   x3_gXcNameE3obj070a,  x3_gXcNameE3obj070ab,
                                   x3_gXcNameE3obj070b,  x3_gXcNameE3obj070c,
                                   x3_gXcNameE3obj070d,  x3_gXcNameE3obj070db,
                                   x3_gXcNameE3obj070e,  x3_gXcNameE3obj070f,
                                   x3_gXcNameE3obj070fb, x3_gXcNameE3obj071a,
                                   x3_gXcNameE3obj071b,  x3_gXcNameE3obj072,
                                   x3_gXcNameE3obj073,   x3_gXcNameE3obj074,
                                   x3_gXcNameE3obj075,   x3_gXcNameE3obj076,
                                   x3_gXcNameE3obj077,   x3_gXcNameE3obj078,
                                   x3_gXcNameE3obj079,   x3_gXcNameE3obj080,
                                   x3_gXcNameE3obj081,   x3_gXcNameE3obj082,
                                   x3_gXcNameE3obj083,   x3_gXcNameE3obj084,
                                   x3_gXcNameE3obj085,   x3_gXcNameE3obj086,
                                   x3_gXcNameE3obj087,   x3_gXcNameE3obj088,
                                   x3_gXcNameE3obj089,   x3_gXcNameE3obj090,
                                   x3_gXcNameE3obj091,   x3_gXcNameE3obj092,
                                   x3_gXcNameE3obj093,   x3_gXcNameE3obj094,
                                   x3_gXcNameE3obj095,   x3_gXcNameE3obj096,
                                   x3_gXcNameE3obj097,   x3_gXcNameE3obj098,
                                   x3_gXcNameE3obj099,   x3_gXcNameE3obj100,
                                   x3_gXcNameE3obj101,   x3_gXcNameE3obj102,
                                   x3_gXcNameE3obj103,   x3_gXcNameE3obj104,
                                   x3_gXcNameE3obj105,   x3_gXcNameE3obj106,
                                   x3_gXcNameE3obj107,   x3_gXcNameE3obj108,
                                   x3_gXcNameE3obj109,   x3_gXcNameE3obj110,
                                   x3_gXcNameE3obj111,   x3_gXcNameE3obj112,
                                   x3_gXcNameE3obj113,   x3_gXcNameE3obj114,
                                   x3_gXcNameE3obj115,   x3_gXcNameE3obj116,
                                   x3_gXcNameE3obj117,   x3_gXcNameE3obj118,
                                   x3_gXcNameE3obj119,   x3_gXcNameE3obj120,
                                   x3_gXcNameE3obj121,   x3_gXcNameE3obj122,
                                   x3_gXcNameE3obj123,   x3_gXcNameE3obj124,
                                   x3_gXcNameE3obj125,   x3_gXcNameE3obj125b,
                                   x3_gXcNameE3obj126,   x3_gXcNameE3obj127,
                                   x3_gXcNameE3obj128,   x3_gXcNameE3obj129,
                                   x3_gXcNameE3obj130,   x3_gXcNameE3obj131,
                                   x3_gXcNameE3obj132,   x3_gXcNameE3obj133,
                                   x3_gXcNameE3obj134,   x3_gXcNameE3obj135,
                                   x3_gXcNameE3obj136,   x3_gXcNameE3obj137,
                                   x3_gXcNameE3obj138,   x3_gXcNameE3obj139,
                                   x3_gXcNameE3obj140,   x3_gXcNameE3obj141,
                                   x3_gXcNameE3obj142,   x3_gXcNameE3obj143,
                                   x3_gXcNameE3obj144,   x3_gXcNameE3obj145,
                                   x3_gXcNameE3obj146,   x3_gXcNameE3obj147,
                                   x3_gXcNameE3obj148,   x3_gXcNameE3obj149,
                                   x3_gXcNameE3obj150,   x3_gXcNameE3obj151,
                                   x3_gXcNameE3obj152,   x3_gXcNameE3obj153,
                                   x3_gXcNameE3obj154,   x3_gXcNameE3obj155,
                                   x3_gXcNameE3obj156,   x3_gXcNameE3obj157,
                                   x3_gXcNameE3obj158,   x3_gXcNameE3obj159,
                                   x3_gXcNameE3obj160,   x3_gXcNameE3obj161,
                                   x3_gXcNameE3obj162,   x3_gXcNameE3obj163,
                                   x3_gXcNameE3obj164,   x3_gXcNameE3obj165,
                                   x3_gXcNameE3obj166,   x3_gXcNameE3obj167,
                                   x3_gXcNameE3obj168,   x3_gXcNameE3obj169,
                                   x3_gXcNameE3obj170,   x3_gXcNameE3obj171,
                                   x3_gXcNameE3obj172,   x3_gXcNameE3obj173,
                                   x3_gXcNameE3obj174,   x3_gXcNameE3obj175,
                                   x3_gXcNameE3obj176,   x3_gXcNameE3obj177,
                                   x3_gXcNameE3obj178,   x3_gXcNameE3obj179,
                                   x3_gXcNameE3obj180,   x3_gXcNameE3obj181,
                                   x3_gXcNameE3obj182,   x3_gXcNameE3obj183,
                                   x3_gXcNameE3obj184,   x3_gXcNameE3obj185,
                                   x3_gXcNameE3obj186,   x3_gXcNameE3obj187,
                                   x3_gXcNameE3obj188,   x3_gXcNameE3obj189,
                                   x3_gXcNameE3obj190,   x3_gXcNameE3obj191,
                                   x3_gXcNameE3obj192,   x3_gXcNameE3obj193,
                                   x3_gXcNameE3obj194,   x3_gXcNameE3obj195,
                                   x3_gXcNameE3obj196,   x3_gXcNameE3obj197,
                                   x3_gXcNameE3obj198,   x3_gXcNameE3obj199,
                                   x3_gXcNameE3obj200,   x3_gXcNameE3obj201,
                                   x3_gXcNameE3obj202,   x3_gXcNameE3obj203,
                                   x3_gXcNameE3obj204,   x3_gXcNameE3obj205,
                                   x3_gXcNameE3obj206,   x3_gXcNameE3obj207,
                                   x3_gXcNameE3obj208,   x3_gXcNameE3obj209,
                                   x3_gXcNameE3obj210,   x3_gXcNameE3obj211,
                                   x3_gXcNameE3obj212,   x3_gXcNameE3obj213,
                                   x3_gXcNameE3obj214,   x3_gXcNameE3obj215,
                                   x3_gXcNameE3obj216,   x3_gXcNameE3obj217,
                                   x3_gXcNameE3obj218,   x3_gXcNameE3obj219,
                                   x3_gXcNameE3obj220,   x3_gXcNameE3obj221,
                                   x3_gXcNameE3obj222,   x3_gXcNameE3obj223,
                                   x3_gXcNameE3obj224,   x3_gXcNameE3obj225,
                                   x3_gXcNameE3obj226,   x3_gXcNameE3obj227,
                                   x3_gXcNameE3obj228,   x3_gXcNameE3obj229,
                                   x3_gXcNameE3obj230,   x3_gXcNameE3obj231,
                                   x3_gXcNameE3obj232,   x3_gXcNameE3obj233,
                                   x3_gXcNameE3obj234,   x3_gXcNameE3obj235,
                                   x3_gXcNameE3obj236,   x3_gXcNameE3obj237,
                                   x3_gXcNameE3obj238,   x3_gXcNameE3obj239,
                                   x3_gXcNameE3obj240,   x3_gXcNameE3obj241,
                                   x3_gXcNameE3obj242,   x3_gXcNameE3obj243,
                                   x3_gXcNameE3obj244,   x3_gXcNameE3obj245,
                                   x3_gXcNameE3obj245a,  x3_gXcNameE3obj245b,
                                   x3_gXcNameE3obj245c,  x3_gXcNameE3obj245d,
                                   x3_gXcNameE3obj246a,  x3_gXcNameE3obj246b,
                                   x3_gXcNameE3obj247,   x3_gXcNameE3obj248,
                                   x3_gXcNameE3obj249,   x3_gXcNameE3obj250,
                                   x3_gXcNameE3obj251,   x3_gXcNameE3obj252,
                                   x3_gXcNameE3obj253,   x3_gXcNameE3obj254,
                                   x3_gXcNameE3obj255,   x3_gXcNameE3obj256,
                                   x3_gXcNameE3obj257,   x3_gXcNameE3obj258,
                                   x3_gXcNameE3obj259,   x3_gXcNameE3obj260,
                                   x3_gXcNameE3obj261,   x3_gXcNameE3obj262,
                                   x3_gXcNameE3obj263,   x3_gXcNameE3obj264,
                                   x3_gXcNameE3obj265,   x3_gXcNameE3obj266,
                                   x3_gXcNameE3obj267,   x3_gXcNameE3obj268,
                                   x3_gXcNameE3obj269,   x3_gXcNameE3obj270,
                                   x3_gXcNameE3obj271,   x3_gXcNameE3obj272,
                                   x3_gXcNameE3obj273,   x3_gXcNameE3obj274,
                                   x3_gXcNameE3obj275,   x3_gXcNameE3obj276,
                                   x3_gXcNameE3obj277,   x3_gXcNameE3obj278,
                                   x3_gXcNameE3obj279,   x3_gXcNameE3obj280,
                                   x3_gXcNameE3obj281,   x3_gXcNameE3obj282,
                                   x3_gXcNameE3obj283,   x3_gXcNameE3obj284,
                                   x3_gXcNameE3obj285,   x3_gXcNameE3obj286,
                                   x3_gXcNameE3obj287,   x3_gXcNameE3obj288,
                                   x3_gXcNameE3obj289,   x3_gXcNameE3obj290,
                                   x3_gXcNameE3obj291,   x3_gXcNameE3obj292,
                                   x3_gXcNameE3obj293,   x3_gXcNameE3obj294,
                                   x3_gXcNameE3obj295,   x3_gXcNameE3obj296,
                                   x3_gXcNameE3obj297,   x3_gXcNameE3obj298,
                                   x3_gXcNameE3obj299,   x3_gXcNameE3obj300,
                                   x3_gXcNameE3obj301,   x3_gXcNameE3obj302,
                                   x3_gXcNameE3obj303,   x3_gXcNameE3obj304,
                                   x3_gXcNameE3obj305,   x3_gXcNameE3obj306,
                                   x3_gXcNameE3obj307,   x3_gXcNameE3obj308,
                                   x3_gXcNameE3obj309,   x3_gXcNameE3obj310,
                                   x3_gXcNameE3obj311,   x3_gXcNameE3obj312,
                                   x3_gXcNameE3obj313,   x3_gXcNameE3obj314,
                                   x3_gXcNameE3obj315,   x3_gXcNameE3obj316,
                                   x3_gXcNameE3obj317,   x3_gXcNameE3obj318,
                                   x3_gXcNameE3obj319,   x3_gXcNameE3obj320,
                                   x3_gXcNameE3obj321,   x3_gXcNameE3obj322,
                                   x3_gXcNameE3obj323,   x3_gXcNameE3obj324,
                                   x3_gXcNameE3obj325,   x3_gXcNameE3obj326,
                                   x3_gXcNameE3obj327,   x3_gXcNameE3obj328,
                                   x3_gXcNameE3obj329,   x3_gXcNameE3obj330,
                                   x3_gXcNameE3obj331,   x3_gXcNameE3obj332,
                                   x3_gXcNameE3obj333,   x3_gXcNameE3obj334,
                                   x3_gXcNameE3obj335,   x3_gXcNameE3obj336,
                                   x3_gXcNameE3obj337,   x3_gXcNameE3obj338,
                                   x3_gXcNameE3obj339,   x3_gXcNameE3obj340,
                                   x3_gXcNameE3obj341,   x3_gXcNameE3obj342,
                                   x3_gXcNameE3obj343,   x3_gXcNameE3obj344,
                                   x3_gXcNameE3obj345,   x3_gXcNameE3obj346,
                                   x3_gXcNameE3obj347,   x3_gXcNameE3obj348,
                                   x3_gXcNameE3obj349,   x3_gXcNameE3obj350,
                                   x3_gXcNameTra001,     x3_gXcNameTre001,
                                   x3_gXcNameTre002,     x3_gXcNameSaveP,
                                   x3_gXcNameEvsP,       x3_gXcNameRetP,
                                   x3_gXcNameShopP,      0};

const char *x3_gXcMdlEneNames[160] = {x3_gXcNameMdlEne, x3_gXcNameSol001, x3_gXcNameSol002, x3_gXcNameSol003, x3_gXcNameSol004,
                                   x3_gXcNameSol005, x3_gXcNameSol006, x3_gXcNameSol007, x3_gXcNameSol008, x3_gXcNameSol009,
                                   x3_gXcNameSol010, x3_gXcNameSol011, x3_gXcNameSol012, x3_gXcNameSol013, x3_gXcNameSol014,
                                   x3_gXcNameSol015, x3_gXcNameSol016, x3_gXcNameSol017, x3_gXcNameSol018, x3_gXcNameSol019,
                                   x3_gXcNameSol020, x3_gXcNameSol021, x3_gXcNameSol022, x3_gXcNameSol023, x3_gXcNameSol024,
                                   x3_gXcNameSol025, x3_gXcNameSol026, x3_gXcNameSol027, x3_gXcNameSol028, x3_gXcNameSol029,
                                   x3_gXcNameSol030, x3_gXcNameSol031, x3_gXcNameSol032, x3_gXcNameSol033, x3_gXcNameSol034,
                                   x3_gXcNameMon001, x3_gXcNameMon002, x3_gXcNameMon003, x3_gXcNameMon004, x3_gXcNameMon005,
                                   x3_gXcNameMon006, x3_gXcNameMon007, x3_gXcNameMon008, x3_gXcNameMon009, x3_gXcNameMon010,
                                   x3_gXcNameMon011, x3_gXcNameMon012, x3_gXcNameMon013, x3_gXcNameMon014, x3_gXcNameMon015,
                                   x3_gXcNameMon016, x3_gXcNameMon017, x3_gXcNameMon018, x3_gXcNameMon019, x3_gXcNameMon020,
                                   x3_gXcNameMon021, x3_gXcNameMon022, x3_gXcNameMon023, x3_gXcNameMon024, x3_gXcNameMon025,
                                   x3_gXcNameMon026, x3_gXcNameMon027, x3_gXcNameMon028, x3_gXcNameMon029, x3_gXcNameMon030,
                                   x3_gXcNameMon031, x3_gXcNameMon032, x3_gXcNameMon033, x3_gXcNameMon034, x3_gXcNameMac001,
                                   x3_gXcNameMac002, x3_gXcNameMac003, x3_gXcNameMac004, x3_gXcNameMac005, x3_gXcNameMac006,
                                   x3_gXcNameMac007, x3_gXcNameMac008, x3_gXcNameMac009, x3_gXcNameMac010, x3_gXcNameMac011,
                                   x3_gXcNameMac012, x3_gXcNameMac013, x3_gXcNameMac014, x3_gXcNameMac015, x3_gXcNameMac016,
                                   x3_gXcNameMac017, x3_gXcNameMac018, x3_gXcNameMac019, x3_gXcNameMac020, x3_gXcNameMac021,
                                   x3_gXcNameMac022, x3_gXcNameMac023, x3_gXcNameMac024, x3_gXcNameMac025, x3_gXcNameMac026,
                                   x3_gXcNameMac027, x3_gXcNameMac028, x3_gXcNameMac029, x3_gXcNameMac030, x3_gXcNameMac031,
                                   x3_gXcNameMac032, x3_gXcNameMac033, x3_gXcNameMac034, x3_gXcNameRob001, x3_gXcNameRob002,
                                   x3_gXcNameRob003, x3_gXcNameRob004, x3_gXcNameRob005, x3_gXcNameRob006, x3_gXcNameRob007,
                                   x3_gXcNameRob008, x3_gXcNameRob009, x3_gXcNameRob010, x3_gXcNameRob011, x3_gXcNameRob012,
                                   x3_gXcNameRob013, x3_gXcNameRob014, x3_gXcNameRob015, x3_gXcNameRob016, x3_gXcNameRob017,
                                   x3_gXcNameRob018, x3_gXcNameRob019, x3_gXcNameRob020, x3_gXcNameRob021, x3_gXcNameTop001,
                                   x3_gXcNameTop002, x3_gXcNameTop003, x3_gXcNameTop004, x3_gXcNameTop005, x3_gXcNameTop006,
                                   x3_gXcNameTop007, x3_gXcNameTop008, x3_gXcNameTop009, x3_gXcNameTop010, x3_gXcNameTop011,
                                   x3_gXcNameTop012, x3_gXcNameTop013, x3_gXcNameTop014, x3_gXcNameTop015, x3_gXcNameTop016,
                                   x3_gXcNameTop017, x3_gXcNameTop018, x3_gXcNameTop019, x3_gXcNameTop020, x3_gXcNameTop021,
                                   x3_gXcNameTop022, x3_gXcNameTop023, x3_gXcNameTop024, x3_gXcNameTop025, x3_gXcNameTop026,
                                   x3_gXcNameTop027, x3_gXcNameTop028, x3_gXcNameTop029, x3_gXcNameTop030, x3_gXcNameTop031,
                                   x3_gXcNameTop032, x3_gXcNameTop033, x3_gXcNameTop034, x3_gXcNameTop035, 0};

const char *x3_gXcMdlRobPcrNames[8] = {x3_gXcNameMdlRobPcr,   x3_gXcNameM3dinah01,  x3_gXcNameM3asher01,   x3_gXcNameM3asher05,
                                    x3_gXcNameM3zebulun01, x3_gXcNameM3reuben01, x3_gXcNameM3reubenH01, 0};

const char *x3_gXcMdlRobNprNames[8] = {x3_gXcNameMdlRobNpr, x3_gXcNameM3npcr12, x3_gXcNameM3npcr15, x3_gXcNameM3npcr17,
                                    x3_gXcNameM3npcr19,  x3_gXcNameM3npcr20, x3_gXcNameM3npcr21, 0};

const char *x3_gXcMdlEtcNames[8] = {x3_gXcNameMdlEtc,  x3_gXcNameE3eru01, x3_gXcNameE3eru02,  x3_gXcNameE3eru03,
                                 x3_gXcNameE3eru04, x3_gXcNameElsa,    x3_gXcNameDurandal, 0};

const char *x3_gXcMdlWpnNames[134] = {
    x3_gXcNameMdlWpn,        x3_gXcNameShionBox01,    x3_gXcNameShionBox01T,   x3_gXcNameShionBox02,    x3_gXcNameShionBox02T,
    x3_gXcNameShionBox03,    x3_gXcNameShionBox03T,   x3_gXcNameShionBox04,    x3_gXcNameShionBox05,    x3_gXcNameJinSw01,
    x3_gXcNameJinSw01T,      x3_gXcNameJinSw02,       x3_gXcNameJinSw02T,      x3_gXcNameJinSw03,       x3_gXcNameJinSw03T,
    x3_gXcNameJinSaya01,     x3_gXcNameJinSaya01T,    x3_gXcNameJinSp03a,      x3_gXcNameMomoBow01,     x3_gXcNameMomoBow01T,
    x3_gXcNameMomoBow02,     x3_gXcNameMomoBow02T,    x3_gXcNameMomoBow03,     x3_gXcNameMomoBow03T,    x3_gXcNameMomoBow04,
    x3_gXcNameZiggyRkn01,    x3_gXcNameZiggyLkn01,    x3_gXcNameZiggyRkn01T,   x3_gXcNameZiggyLkn01T,   x3_gXcNameZiggyRkn02,
    x3_gXcNameZiggyLkn02,    x3_gXcNameZiggyRkn02T,   x3_gXcNameZiggyLkn02T,   x3_gXcNameZiggyRkn03,    x3_gXcNameZiggyLkn03,
    x3_gXcNameZiggyRkn03T,   x3_gXcNameZiggyLkn03T,   x3_gXcNameZiggySp01a,    x3_gXcNameZiggySp02a,    x3_gXcNameZiggySp03a,
    x3_gXcNameKosmosRb01,    x3_gXcNameKosmosLc01,    x3_gXcNameKosmosRb01T,   x3_gXcNameKosmosLc01T,   x3_gXcNameKosmosRb02,
    x3_gXcNameKosmosLc02,    x3_gXcNameKosmosRb02T,   x3_gXcNameKosmosLc02T,   x3_gXcNameKosmosSp01a,   x3_gXcNameChaosRarm01,
    x3_gXcNameChaosLarm01,   x3_gXcNameChaosRarm01T,  x3_gXcNameChaosLarm01T,  x3_gXcNameChaosRarm02,   x3_gXcNameChaosLarm02,
    x3_gXcNameChaosRarm02T,  x3_gXcNameChaosLarm02T,  x3_gXcNameChaosRarm03,   x3_gXcNameChaosLarm03,   x3_gXcNameChaosRarm03T,
    x3_gXcNameChaosLarm03T,  x3_gXcNameChaosRarm04,   x3_gXcNameChaosLarm04,   x3_gXcNameChaosRarm04T,  x3_gXcNameChaosLarm04T,
    x3_gXcNameJrRgun01,      x3_gXcNameJrLgun01,      x3_gXcNameJrRgun01T,     x3_gXcNameJrLgun01T,     x3_gXcNameJrRgun01T2,
    x3_gXcNameJrLgun01T2,    x3_gXcNameJrRgun02,      x3_gXcNameJrLgun02,      x3_gXcNameJrRgun02T,     x3_gXcNameJrLgun02T,
    x3_gXcNameJrRgun03,      x3_gXcNameJrLgun03,      x3_gXcNameJrRgun04,      x3_gXcNameJrLgun04,      x3_gXcNameMiyukiBox01,
    x3_gXcNameCannanKif01,   x3_gXcNameAllenBow01,    x3_gXcNameAsherGat01,    x3_gXcNameAsherGat01T,   x3_gXcNameAsherSld01,
    x3_gXcNameAsherSld01T,   x3_gXcNameAsherSgun01,   x3_gXcNameAsherSgun01T,  x3_gXcNameAsherBaz01,    x3_gXcNameAsherBaz01T,
    x3_gXcNameAsherGre01,    x3_gXcNameAsherGre01T,   x3_gXcNameAsherSp01a,    x3_gXcNameAsherSp02a,    x3_gXcNameAsherSp03a,
    x3_gXcNameZebulunSld01,  x3_gXcNameZebulunSld01T, x3_gXcNameZebulunPod01,  x3_gXcNameZebulunPod01T, x3_gXcNameZebulunNet01,
    x3_gXcNameZebulunNet01T, x3_gXcNameZebulunCut01,  x3_gXcNameZebulunCut01T, x3_gXcNameZebulunFun01,  x3_gXcNameZebulunFun01T,
    x3_gXcNameZebulunFun02,  x3_gXcNameZebulunFun02T, x3_gXcNameDinahSw01,     x3_gXcNameDinahGun01,    x3_gXcNameDinahGun01T,
    x3_gXcNameDinahRif01,    x3_gXcNameDinahRif01T,   x3_gXcNameDinahGat01,    x3_gXcNameDinahGat01T,   x3_gXcNameDinahSnp01,
    x3_gXcNameDinahSnp01T,   x3_gXcNameDinahBaz01,    x3_gXcNameDinahBaz01T,   x3_gXcNameDinahSp01a,    x3_gXcNameReubenSw01,
    x3_gXcNameReubenSw01T,   x3_gXcNameReubenSw02,    x3_gXcNameReubenSw02T,   x3_gXcNameReubenSw03,    x3_gXcNameReubenSw03T,
    x3_gXcNameReubenSw04,    x3_gXcNameReubenSw04T,   x3_gXcNameReubenTh01,    x3_gXcNameReubenTh01T,   x3_gXcNameReubenTh02,
    x3_gXcNameReubenTh02T,   x3_gXcNameReubenSp01a,   x3_gXcNameReubenSp02a,   x3_gXcNameReubenSp03a};

const char *x3_gXcMdlPacNames[2] = {x3_gXcNameMdlPac, x3_gXcNameItemsChp};

const char *x3_gXcKaoNames[352] = {x3_gXcNameKao,           x3_gXcNameShion01Nol,    x3_gXcNameShion02Nol,    x3_gXcNameShion03Nol,
                                x3_gXcNameShion05Nol,    x3_gXcNameShion06Nol,    x3_gXcNameShion08Nol,    x3_gXcNameShion05Anl,
                                x3_gXcNameShion06Anl,    x3_gXcNameShion08Anl,    x3_gXcNameShion02Sal,    x3_gXcNameShion03Sal,
                                x3_gXcNameShion05Sal,    x3_gXcNameShion06Sal,    x3_gXcNameShion08Sal,    x3_gXcNameShion02Jol,
                                x3_gXcNameShion04Jol,    x3_gXcNameShion05Jol,    x3_gXcNameShion06Jol,    x3_gXcNameShion07Jol,
                                x3_gXcNameShion08Jol,    x3_gXcNameShion01Sul,    x3_gXcNameShion04Sul,    x3_gXcNameShion05Sul,
                                x3_gXcNameShion06Sul,    x3_gXcNameShion08Sul,    x3_gXcNameShion05Awl,    x3_gXcNameShion06Awl,
                                x3_gXcNameShion07Awl,    x3_gXcNameShion08Awl,    x3_gXcNameShion02Thl,    x3_gXcNameShion03Thl,
                                x3_gXcNameShion04Thl,    x3_gXcNameShion07Thl,    x3_gXcNameShion08Thl,    x3_gXcNameShion02Arl,
                                x3_gXcNameShion08Arl,    x3_gXcNameShion05Apl,    x3_gXcNameShion08Apl,    x3_gXcNameShion08Fal,
                                x3_gXcNameKosmos01Nol,   x3_gXcNameKosmos02Nol,   x3_gXcNameKosmos03Nol,   x3_gXcNameKosmos03Sal,
                                x3_gXcNameKosmos03Sul,   x3_gXcNameKosmos03Awl,   x3_gXcNameMomo01Nol,     x3_gXcNameMomo01Anl,
                                x3_gXcNameMomo01Sal,     x3_gXcNameMomo01Jol,     x3_gXcNameMomo01Sul,     x3_gXcNameMomo01Awl,
                                x3_gXcNameMomo01Thl,     x3_gXcNameJr01Nol,       x3_gXcNameJr02Nol,       x3_gXcNameJr01Anl,
                                x3_gXcNameJr01Sal,       x3_gXcNameJr01Jol,       x3_gXcNameJr01Sul,       x3_gXcNameJr01Awl,
                                x3_gXcNameJr01Arl,       x3_gXcNameJr01Apl,       x3_gXcNameJin01Nol,      x3_gXcNameJin02Nol,
                                x3_gXcNameJin03Nol,      x3_gXcNameJin01Anl,      x3_gXcNameJin01Sal,      x3_gXcNameJin01Sul,
                                x3_gXcNameJin01Awl,      x3_gXcNameJin01Thl,      x3_gXcNameJin01Arl,      x3_gXcNameChaos01Nol,
                                x3_gXcNameChaos01Sal,    x3_gXcNameChaos01Jol,    x3_gXcNameChaos01Sul,    x3_gXcNameChaos01Awl,
                                x3_gXcNameChaos01Thl,    x3_gXcNameZiggy01Nol,    x3_gXcNameZiggy01Anl,    x3_gXcNameZiggy01Sal,
                                x3_gXcNameZiggy01Sul,    x3_gXcNameZiggy01Awl,    x3_gXcNameZiggy01Thl,    x3_gXcNameKebin01Nol,
                                x3_gXcNameKebin02Nol,    x3_gXcNameKebin03Nol,    x3_gXcNameKebin04Nol,    x3_gXcNameKebin06Nol,
                                x3_gXcNameKebin07Nol,    x3_gXcNameKebin03Anl,    x3_gXcNameKebin05Anl,    x3_gXcNameKebin07Anl,
                                x3_gXcNameKebin02Sal,    x3_gXcNameKebin04Sal,    x3_gXcNameKebin07Sal,    x3_gXcNameKebin02Jol,
                                x3_gXcNameKebin04Jol,    x3_gXcNameKebin06Jol,    x3_gXcNameKebin07Jol,    x3_gXcNameKebin02Sul,
                                x3_gXcNameKebin07Sul,    x3_gXcNameKebin03Awl,    x3_gXcNameKebin05Awl,    x3_gXcNameKebin02Thl,
                                x3_gXcNameKebin06Thl,    x3_gXcNameKebin07Thl,    x3_gXcNameKebin03Arl,    x3_gXcNameKebin04Arl,
                                x3_gXcNameKebin07Arl,    x3_gXcNameAlbelt01Nol,   x3_gXcNameAlbelt01Anl,   x3_gXcNameAlbelt01Jol,
                                x3_gXcNameAlbelt01Arl,   x3_gXcNameVirgil01Nol,   x3_gXcNameVirgil02Nol,   x3_gXcNameVirgil04Nol,
                                x3_gXcNameVirgil02Anl,   x3_gXcNameVirgil02Sal,   x3_gXcNameVirgil03Sal,   x3_gXcNameVirgil02Jol,
                                x3_gXcNameVirgil02Sul,   x3_gXcNameVirgil02Thl,   x3_gXcNameVirgil04Arl,   x3_gXcNameVirhelm01Nol,
                                x3_gXcNameVirhelm01Awl,  x3_gXcNameVirhelm01Arl,  x3_gXcNameVoyger01Anl,   x3_gXcNameVoyger01Arl,
                                x3_gXcNameDoctus01Nol,   x3_gXcNameDoctus02Nol,   x3_gXcNameDoctus02Jol,   x3_gXcNameDoctus01Awl,
                                x3_gXcNameDoctus01Arl,   x3_gXcNameNephilim01Nol, x3_gXcNameNephilim01Sal, x3_gXcNameNephilim01Jol,
                                x3_gXcNameNephilim01Thl, x3_gXcNameAbel01Nol,     x3_gXcNameMarglis01Nol,  x3_gXcNameMarglis02Nol,
                                x3_gXcNameMarglis01Anl,  x3_gXcNameMarglis02Anl,  x3_gXcNameMarglis01Sal,  x3_gXcNameMarglis01Sul,
                                x3_gXcNameMarglis01Awl,  x3_gXcNameMarglis01Thl,  x3_gXcNameMarglis02Thl,  x3_gXcNameMarglis01Arl,
                                x3_gXcNameMarglis02Arl,  x3_gXcNamePelegri01Nol,  x3_gXcNamePelegri02Nol,  x3_gXcNamePelegri01Anl,
                                x3_gXcNamePelegri02Anl,  x3_gXcNamePelegri01Sal,  x3_gXcNamePelegri01Jol,  x3_gXcNamePelegri01Sul,
                                x3_gXcNamePelegri02Sul,  x3_gXcNamePelegri01Thl,  x3_gXcNamePelegri01Arl,  x3_gXcNamePelegri02Arl,
                                x3_gXcNameSellers01Nol,  x3_gXcNameSellers01Anl,  x3_gXcNameSellers01Sal,  x3_gXcNameSellers01Arl,
                                x3_gXcNameCanan01Nol,    x3_gXcNameCanan02Nol,    x3_gXcNameCanan01Sal,    x3_gXcNameCanan01Awl,
                                x3_gXcNameCanan01Arl,    x3_gXcNameCanan01Apl,    x3_gXcNameAllen01Nol,    x3_gXcNameAllen02Nol,
                                x3_gXcNameAllen03Nol,    x3_gXcNameAllen01Anl,    x3_gXcNameAllen03Anl,    x3_gXcNameAllen01Sal,
                                x3_gXcNameAllen02Sal,    x3_gXcNameAllen03Sal,    x3_gXcNameAllen01Jol,    x3_gXcNameAllen01Sul,
                                x3_gXcNameAllen02Sul,    x3_gXcNameAllen03Sul,    x3_gXcNameAllen01Awl,    x3_gXcNameAllen02Awl,
                                x3_gXcNameAllen03Awl,    x3_gXcNameAllen01Thl,    x3_gXcNameAllen01Arl,    x3_gXcNameAllen01Apl,
                                x3_gXcNameTogash01Nol,   x3_gXcNameTogash02Nol,   x3_gXcNameTogash01Anl,   x3_gXcNameTogash01Sal,
                                x3_gXcNameTogash01Jol,   x3_gXcNameTogash02Awl,   x3_gXcNameTogash01Arl,   x3_gXcNameTogash02Arl,
                                x3_gXcNameYuri01Nol,     x3_gXcNameYuri01Sal,     x3_gXcNameYuri01Jol,     x3_gXcNameYuri01Sul,
                                x3_gXcNameYuri01Awl,     x3_gXcNameYuri01Thl,     x3_gXcNameYuri01Arl,     x3_gXcNameJoachim01Nol,
                                x3_gXcNameJoachim01Sal,  x3_gXcNameJoachim01Jol,  x3_gXcNameJoachim01Thl,  x3_gXcNameGaignun01Nol,
                                x3_gXcNameGaignun01Sal,  x3_gXcNameGaignun01Jol,  x3_gXcNameGaignun01Sul,  x3_gXcNameGaignun01Arl,
                                x3_gXcNameYuriev01Nol,   x3_gXcNameYuriev01Sal,   x3_gXcNameYuriev01Awl,   x3_gXcNameYuriev02Awl,
                                x3_gXcNameYuriev01Arl,   x3_gXcNameMary01Nol,     x3_gXcNameMary01Anl,     x3_gXcNameMary01Jol,
                                x3_gXcNameMary01Sul,     x3_gXcNameMary01Awl,     x3_gXcNameShelley02Nol,  x3_gXcNameShelley02Anl,
                                x3_gXcNameShelley02Sal,  x3_gXcNameShelley02Jol,  x3_gXcNameShelley02Sul,  x3_gXcNameShelley02Awl,
                                x3_gXcNameCitren01Nol,   x3_gXcNameCitren01Anl,   x3_gXcNameCitren01Sal,   x3_gXcNameCitren01Arl,
                                x3_gXcNameTonny01Nol,    x3_gXcNameTonny01Sal,    x3_gXcNameTonny02Jol,    x3_gXcNameTonny01Sul,
                                x3_gXcNameHammer01Nol,   x3_gXcNameHammer02Jol,   x3_gXcNameHammer01Sul,   x3_gXcNameMathews01Nol,
                                x3_gXcNameMathews01Anl,  x3_gXcNameMathews02Anl,  x3_gXcNameMathews01Sal,  x3_gXcNameMathews01Jol,
                                x3_gXcNameMathews02Jol,  x3_gXcNameMathews01Sul,  x3_gXcNameMathews01Awl,  x3_gXcNameTeros01Nol,
                                x3_gXcNameFebronia01Nol, x3_gXcNameFebronia01Anl, x3_gXcNameFebronia01Sal, x3_gXcNameFebronia01Jol,
                                x3_gXcNameFebronia01Sul, x3_gXcNameFebronia01Awl, x3_gXcNameFebronia01Thl, x3_gXcNameMai01Anl,
                                x3_gXcNameMai01Sul,      x3_gXcNameMai01Thl,      x3_gXcNameMai01Apl,      x3_gXcNameHakase01Nol,
                                x3_gXcNameHakase01Jol,   x3_gXcNameHakase01Arl,   x3_gXcNameScott01Nol,    x3_gXcNameScott01Sal,
                                x3_gXcNameScott01Jol,    x3_gXcNameScott01Arl,    x3_gXcNameShidad01Nol,   x3_gXcNameShidad01Anl,
                                x3_gXcNameShidad01Sal,   x3_gXcNameShidad01Sul,   x3_gXcNameShidad01Awl,   x3_gXcNameShidad01Thl,
                                x3_gXcNameShidad01Arl,   x3_gXcNameMiyuki01Nol,   x3_gXcNameMiyuki02Nol,   x3_gXcNameMiyuki01Anl,
                                x3_gXcNameMiyuki01Sal,   x3_gXcNameMiyuki02Sal,   x3_gXcNameMiyuki01Jol,   x3_gXcNameMiyuki02Jol,
                                x3_gXcNameMiyuki01Sul,   x3_gXcNameMiyuki01Awl,   x3_gXcNameMiyuki02Arl,   x3_gXcNameHelmer01Nol,
                                x3_gXcNameHyaku01Nol,    x3_gXcNameAizen01Nol,    x3_gXcNameAizen01Anl,    x3_gXcNameAizen01Sal,
                                x3_gXcNameAizen01Sul,    x3_gXcNameUticm01Nol,    x3_gXcNameOrmm01Nol,     x3_gXcNameYurim01Nol,
                                x3_gXcNameUticref01Nol,  x3_gXcNameVecm01Nol,     x3_gXcNameVecf01Nol,     x3_gXcNameVecf02Sul,
                                x3_gXcNameZoharf01Sul,   x3_gXcNameRichard01Nol,  x3_gXcNameHynlin01Nol,   x3_gXcNameUdo01Nol,
                                x3_gXcNameMary01Sal,     x3_gXcNameMary01Apl,     x3_gXcNameYuriev02Sal,   x3_gXcNameMiyuki01Arl,
                                x3_gXcNameKosmos04Nol,   x3_gXcNameYuri02Nol,     x3_gXcNameChaos02Nol,    x3_gXcNameYuriev03Nol,
                                x3_gXcNameYuriev03Arl,   x3_gXcNameMiyuki03Nol,   x3_gXcNameMiyuki03Anl,   x3_gXcNameMiyuki03Sal,
                                x3_gXcNameMiyuki03Sul,   x3_gXcNameMiyuki03Awl,   x3_gXcNameGaignun02Nol,  x3_gXcNameGaignun02Jol,
                                x3_gXcNameKebin08Nol,    x3_gXcNameKebin08Anl,    x3_gXcNameKebin08Sal,    x3_gXcNameKebin08Jol,
                                x3_gXcNameKebin08Sul,    x3_gXcNameKebin08Awl,    x3_gXcNameKebin08Thl,    x3_gXcNameKebin08Arl,
                                x3_gXcNameJin03Sal,      x3_gXcNameJr02Anl,       x3_gXcNameShion01Anl,    x3_gXcNameYuri02Sal,
                                x3_gXcNameYuriev02Arl,   x3_gXcNameZoharf01Nol,   x3_gXcNameVoyger01Nol,   x3_gXcNameMai01Nol,
                                x3_gXcNameCanan02Arl,    x3_gXcNameChaos02Sal,    x3_gXcNameShion01Sal,    x3_gXcNameShion02Anl,
                                x3_gXcNameAllen02Apl,    x3_gXcNameDoctus02Arl,   x3_gXcNameShion01Jol,    x3_gXcNameMiyuki02Sul,
                                x3_gXcNameChaos02Jol,    x3_gXcNameAllen04Anl,    x3_gXcNameAllen04Sal,    x3_gXcNameShion09Nol,
                                x3_gXcNameShion10Nol,    x3_gXcNameShion11Nol,    x3_gXcNameShion11Sul,    x3_gXcNameShion11Awl,
                                x3_gXcNameShion11Thl,    x3_gXcNameShion11Jol,    x3_gXcNameShion11Sal,    0};

const char *x3_gXcPacCfNames[568] = {
    x3_gXcNamePacCf,      x3_gXcNameC3shion00,  x3_gXcNameC3shion01,  x3_gXcNameC3shion99,  x3_gXcNameC3Childshion, x3_gXcNameC3jin00,
    x3_gXcNameC3momo00,   x3_gXcNameC3ziggy00,  x3_gXcNameC3kosmos00, x3_gXcNameC3kosmos01, x3_gXcNameC3chaos00,    x3_gXcNameC3jr00,
    x3_gXcNameC3jr99,     x3_gXcNameC3allen00,  x3_gXcNameC3canan00,  x3_gXcNameC3miyuki00, x3_gXcNameM3asher00,    x3_gXcNameM3zebulun00,
    x3_gXcNameM3dinah00,  x3_gXcNameM3reuben00, x3_gXcNameC3Abel,     x3_gXcNameC3Albelt,   x3_gXcNameC3Citren,     x3_gXcNameC3Doctus,
    x3_gXcNameC3Febronia, x3_gXcNameC3Gaignun,  x3_gXcNameC3Girl,     x3_gXcNameC3Hakase,   x3_gXcNameC3Hammer,     x3_gXcNameC3Hynlin,
    x3_gXcNameC3Joachim,  x3_gXcNameC3Kebin,    x3_gXcNameC3Voyager,  x3_gXcNameC3Man,      x3_gXcNameC3Marglis,    x3_gXcNameC3Maria,
    x3_gXcNameC3Mary,     x3_gXcNameC3Mathews,  x3_gXcNameC3Nephilim, x3_gXcNameC3Pelegri,  x3_gXcNameC3Sakura,     x3_gXcNameC3Scott,
    x3_gXcNameC3Sellers,  x3_gXcNameC3Shelley,  x3_gXcNameC3Shidad,   x3_gXcNameC3Shimam,   x3_gXcNameC3Teros,      x3_gXcNameC3Togashi,
    x3_gXcNameC3Tonny,    x3_gXcNameC3Virgil,   x3_gXcNameC3Virhelm,  x3_gXcNameC3Yuri,     x3_gXcNameC3Yuriev,     x3_gXcNameC3Helmer,
    x3_gXcNameC3Mai,      x3_gXcNameC3Aizen,    x3_gXcNameC3Boy,      x3_gXcNameC3Kidf,     x3_gXcNameC3Kidm,       x3_gXcNameC3Soldf,
    x3_gXcNameC3Soldm,    x3_gXcNameC3Cat,      x3_gXcNameC3Dog,      x3_gXcNameC3Erobo,    x3_gXcNameC3Kitten,     x3_gXcNameC3Oldf,
    x3_gXcNameC3Oldm,     x3_gXcNameC3Rat,      x3_gXcNameC3Woman,    x3_gXcNameC3Woo,      x3_gXcNameC3Abby,       x3_gXcNameC3Saru,
    x3_gXcNameSol001,     x3_gXcNameSol002,     x3_gXcNameSol003,     x3_gXcNameSol004,     x3_gXcNameSol005,       x3_gXcNameSol006,
    x3_gXcNameSol007,     x3_gXcNameSol008,     x3_gXcNameSol009,     x3_gXcNameSol010,     x3_gXcNameSol011,       x3_gXcNameSol012,
    x3_gXcNameSol013,     x3_gXcNameSol014,     x3_gXcNameSol015,     x3_gXcNameSol016,     x3_gXcNameSol017,       x3_gXcNameSol018,
    x3_gXcNameSol019,     x3_gXcNameSol020,     x3_gXcNameSol021,     x3_gXcNameSol022,     x3_gXcNameSol023,       x3_gXcNameSol024,
    x3_gXcNameSol025,     x3_gXcNameSol026,     x3_gXcNameSol027,     x3_gXcNameSol028,     x3_gXcNameSol029,       x3_gXcNameSol030,
    x3_gXcNameSol031,     x3_gXcNameSol032,     x3_gXcNameSol033,     x3_gXcNameSol034,     x3_gXcNameMon001,       x3_gXcNameMon002,
    x3_gXcNameMon003,     x3_gXcNameMon004,     x3_gXcNameMon005,     x3_gXcNameMon006,     x3_gXcNameMon007,       x3_gXcNameMon008,
    x3_gXcNameMon009,     x3_gXcNameMon010,     x3_gXcNameMon011,     x3_gXcNameMon012,     x3_gXcNameMon013,       x3_gXcNameMon014,
    x3_gXcNameMon015,     x3_gXcNameMon016,     x3_gXcNameMon017,     x3_gXcNameMon018,     x3_gXcNameMon019,       x3_gXcNameMon020,
    x3_gXcNameMon021,     x3_gXcNameMon022,     x3_gXcNameMon023,     x3_gXcNameMon024,     x3_gXcNameMon025,       x3_gXcNameMon026,
    x3_gXcNameMon027,     x3_gXcNameMon028,     x3_gXcNameMon029,     x3_gXcNameMon030,     x3_gXcNameMon031,       x3_gXcNameMon032,
    x3_gXcNameMon033,     x3_gXcNameMon034,     x3_gXcNameMac001,     x3_gXcNameMac002,     x3_gXcNameMac003,       x3_gXcNameMac004,
    x3_gXcNameMac005,     x3_gXcNameMac006,     x3_gXcNameMac007,     x3_gXcNameMac008,     x3_gXcNameMac009,       x3_gXcNameMac010,
    x3_gXcNameMac011,     x3_gXcNameMac012,     x3_gXcNameMac013,     x3_gXcNameMac014,     x3_gXcNameMac015,       x3_gXcNameMac016,
    x3_gXcNameMac017,     x3_gXcNameMac018,     x3_gXcNameMac019,     x3_gXcNameMac020,     x3_gXcNameMac021,       x3_gXcNameMac022,
    x3_gXcNameMac023,     x3_gXcNameMac024,     x3_gXcNameMac025,     x3_gXcNameMac026,     x3_gXcNameMac027,       x3_gXcNameMac028,
    x3_gXcNameMac029,     x3_gXcNameMac030,     x3_gXcNameMac031,     x3_gXcNameMac032,     x3_gXcNameMac033,       x3_gXcNameMac034,
    x3_gXcNameRob001,     x3_gXcNameRob002,     x3_gXcNameRob003,     x3_gXcNameRob004,     x3_gXcNameRob005,       x3_gXcNameRob006,
    x3_gXcNameRob007,     x3_gXcNameRob008,     x3_gXcNameRob009,     x3_gXcNameRob010,     x3_gXcNameRob011,       x3_gXcNameRob012,
    x3_gXcNameRob013,     x3_gXcNameRob014,     x3_gXcNameRob015,     x3_gXcNameRob016,     x3_gXcNameRob017,       x3_gXcNameRob018,
    x3_gXcNameRob019,     x3_gXcNameRob020,     x3_gXcNameRob021,     x3_gXcNameTop001,     x3_gXcNameTop002,       x3_gXcNameTop003,
    x3_gXcNameTop004,     x3_gXcNameTop005,     x3_gXcNameTop006,     x3_gXcNameTop007,     x3_gXcNameTop008,       x3_gXcNameTop009,
    x3_gXcNameTop010,     x3_gXcNameTop011,     x3_gXcNameTop012,     x3_gXcNameTop013,     x3_gXcNameTop014,       x3_gXcNameTop015,
    x3_gXcNameTop016,     x3_gXcNameTop017,     x3_gXcNameTop018,     x3_gXcNameTop019,     x3_gXcNameTop020,       x3_gXcNameTop021,
    x3_gXcNameTop022,     x3_gXcNameTop023,     x3_gXcNameTop024,     x3_gXcNameTop025,     x3_gXcNameTop026,       x3_gXcNameTop027,
    x3_gXcNameTop028,     x3_gXcNameTop029,     x3_gXcNameTop030,     x3_gXcNameTop031,     x3_gXcNameTop032,       x3_gXcNameTop033,
    x3_gXcNameTop034,     x3_gXcNameTop035,     x3_gXcNameEx001,      x3_gXcNameEx002,      x3_gXcNameEx003,        x3_gXcNameEx004,
    x3_gXcNameEx005,      x3_gXcNameEx006,      x3_gXcNameEx007,      x3_gXcNameEx008,      x3_gXcNameEx009,        x3_gXcNameEx010,
    x3_gXcNameEx011,      x3_gXcNameEx012,      x3_gXcNameEx013,      x3_gXcNameEx014,      x3_gXcNameEx015,        x3_gXcNameEx016,
    x3_gXcNameEx017,      x3_gXcNameEx018,      x3_gXcNameEx019,      x3_gXcNameEx020,      x3_gXcNameEx021,        x3_gXcNameEx022,
    x3_gXcNameEx023,      x3_gXcNameEx024,      x3_gXcNameEx025,      x3_gXcNameEx026,      x3_gXcNameEx027,        x3_gXcNameEx028,
    x3_gXcNameEx029,      x3_gXcNameEx030,      x3_gXcNameEx031,      x3_gXcNameEx032,      x3_gXcNameEx033,        x3_gXcNameEx034,
    x3_gXcNameEx035,      x3_gXcNameEx036,      x3_gXcNameEx037,      x3_gXcNameEx038,      x3_gXcNameEx039,        x3_gXcNameEx040,
    x3_gXcNameEx041,      x3_gXcNameEx042,      x3_gXcNameEx043,      x3_gXcNameEx044,      x3_gXcNameEx045,        x3_gXcNameEx046,
    x3_gXcNameEx047,      x3_gXcNameEx048,      x3_gXcNameEx049,      x3_gXcNameEx050,      x3_gXcNameEx051,        x3_gXcNameEx052,
    x3_gXcNameEx053,      x3_gXcNameEx054,      x3_gXcNameEx055,      x3_gXcNameEx056,      x3_gXcNameEx057,        x3_gXcNameEx058,
    x3_gXcNameEx059,      x3_gXcNameEx060,      x3_gXcNameEx061,      x3_gXcNameEx062,      x3_gXcNameEx063,        x3_gXcNameEx064,
    x3_gXcNameEx065,      x3_gXcNameEx066,      x3_gXcNameEx067,      x3_gXcNameEx068,      x3_gXcNameEx069,        x3_gXcNameEx070,
    x3_gXcNameEx071,      x3_gXcNameEx072,      x3_gXcNameEx073,      x3_gXcNameEx074,      x3_gXcNameEx075,        x3_gXcNameEx076,
    x3_gXcNameEx077,      x3_gXcNameEx078,      x3_gXcNameEx079,      x3_gXcNameEx080,      x3_gXcNameEx081,        x3_gXcNameEx082,
    x3_gXcNameEx083,      x3_gXcNameEx084,      x3_gXcNameEx085,      x3_gXcNameEx086,      x3_gXcNameEx087,        x3_gXcNameEx088,
    x3_gXcNameEx089,      x3_gXcNameEx090,      x3_gXcNameEx091,      x3_gXcNameEx092,      x3_gXcNameEx093,        x3_gXcNameEx094,
    x3_gXcNameEx095,      x3_gXcNameEx096,      x3_gXcNameEx097,      x3_gXcNameEx098,      x3_gXcNameEx099,        x3_gXcNameEx100,
    x3_gXcNameMe000200,   x3_gXcNameMe000310,   x3_gXcNameMe000400,   x3_gXcNameMe000800,   x3_gXcNameMe000900,     x3_gXcNameMe001000,
    x3_gXcNameMe001100,   x3_gXcNameMe001200,   x3_gXcNameMe001300,   x3_gXcNameMe010010,   x3_gXcNameMe010050,     x3_gXcNameMe010060,
    x3_gXcNameMe010400,   x3_gXcNameMe010500,   x3_gXcNameMe020050,   x3_gXcNameMe020100,   x3_gXcNameMe020150,     x3_gXcNameMe020200,
    x3_gXcNameMe020300,   x3_gXcNameMe020400,   x3_gXcNameMe020500,   x3_gXcNameMe020600,   x3_gXcNameMe020700,     x3_gXcNameMe020800,
    x3_gXcNameMe020900,   x3_gXcNameMe021000,   x3_gXcNameMe021100,   x3_gXcNameMe021400,   x3_gXcNameMe021410,     x3_gXcNameMe021600,
    x3_gXcNameMe021700,   x3_gXcNameMe021810,   x3_gXcNameMe021910,   x3_gXcNameMe022000,   x3_gXcNameMe022100,     x3_gXcNameMe022200,
    x3_gXcNameMe022400,   x3_gXcNameMe022450,   x3_gXcNameMe022500,   x3_gXcNameMe022700,   x3_gXcNameMe022900,     x3_gXcNameMe023000,
    x3_gXcNameMe023100,   x3_gXcNameMe023200,   x3_gXcNameMe023300,   x3_gXcNameMe023400,   x3_gXcNameMe023800,     x3_gXcNameMe024000,
    x3_gXcNameMe024100,   x3_gXcNameMe024200,   x3_gXcNameMe024300,   x3_gXcNameMe024400,   x3_gXcNameMe024500,     x3_gXcNameMe024700,
    x3_gXcNameMe024800,   x3_gXcNameMe024900,   x3_gXcNameMe025000,   x3_gXcNameMe025050,   x3_gXcNameMe025200,     x3_gXcNameMe025400,
    x3_gXcNameMe025500,   x3_gXcNameMe025900,   x3_gXcNameMe025920,   x3_gXcNameMe030200,   x3_gXcNameMe030300,     x3_gXcNameMe030400,
    x3_gXcNameMe030500,   x3_gXcNameMe030710,   x3_gXcNameMe030800,   x3_gXcNameMe031000,   x3_gXcNameMe031100,     x3_gXcNameMe040100,
    x3_gXcNameMe040200,   x3_gXcNameMe040300,   x3_gXcNameMe040400,   x3_gXcNameMe040410,   x3_gXcNameMe040500,     x3_gXcNameMe040800,
    x3_gXcNameMe040900,   x3_gXcNameMe040910,   x3_gXcNameMe040920,   x3_gXcNameMe041000,   x3_gXcNameMe041100,     x3_gXcNameMe041300,
    x3_gXcNameMe041500,   x3_gXcNameMe041600,   x3_gXcNameMe041700,   x3_gXcNameMe041800,   x3_gXcNameMe041900,     x3_gXcNameMe041910,
    x3_gXcNameMe050010,   x3_gXcNameMe050100,   x3_gXcNameMe050250,   x3_gXcNameMe050300,   x3_gXcNameMe050400,     x3_gXcNameMe050500,
    x3_gXcNameMe050600,   x3_gXcNameMe050700,   x3_gXcNameMe050800,   x3_gXcNameMe050810,   x3_gXcNameMe050900,     x3_gXcNameMe051000,
    x3_gXcNameMe051100,   x3_gXcNameMe051200,   x3_gXcNameMe051205,   x3_gXcNameMe051210,   x3_gXcNameMe051220,     x3_gXcNameMe051230,
    x3_gXcNameMe051300,   x3_gXcNameMe051320,   x3_gXcNameMe051350,   x3_gXcNameMe060010,   x3_gXcNameMe060100,     x3_gXcNameMe060200,
    x3_gXcNameMe060310,   x3_gXcNameMe060710,   x3_gXcNameMe060800,   x3_gXcNameMe060900,   x3_gXcNameMe060950,     x3_gXcNameMe061000,
    x3_gXcNameMe061100,   x3_gXcNameMe061150,   x3_gXcNameMe061200,   x3_gXcNameMe061250,   x3_gXcNameMe061300,     x3_gXcNameMe061410,
    x3_gXcNameMe061500,   x3_gXcNameMe061800,   x3_gXcNameMe070110,   x3_gXcNameMe070115,   x3_gXcNameMe070120,     x3_gXcNameMe070200,
    x3_gXcNameMe070210,   x3_gXcNameMe070300,   x3_gXcNameMe070600,   x3_gXcNameMe070700,   x3_gXcNameMe070800,     x3_gXcNameMe070900,
    x3_gXcNameMe071100,   x3_gXcNameMe071150,   x3_gXcNameMe071200,   x3_gXcNameMe071300,   x3_gXcNameMe071600,     x3_gXcNameMe071700,
    x3_gXcNameMe071900,   x3_gXcNameMe072110,   x3_gXcNameMe072130,   x3_gXcNameMe072200,   x3_gXcNameMe072210,     x3_gXcNameMe072300,
    x3_gXcNameMe072500,   x3_gXcNameMe072710,   x3_gXcNameMe073010,   x3_gXcNameMe073110,   x3_gXcNameMe073400,     x3_gXcNameMe073700,
    x3_gXcNameMe080020,   x3_gXcNameMe080040,   x3_gXcNameMe080050,   x3_gXcNameMe080060,   x3_gXcNameMe080070,     x3_gXcNameMe080080,
    x3_gXcNameMe080100,   x3_gXcNameMe080150,   x3_gXcNameMe080200,   x3_gXcNameMe080300,   x3_gXcNameMe080310,     x3_gXcNameMe080500,
    x3_gXcNameMe080810,   x3_gXcNameMe081000,   x3_gXcNameMe081150,   x3_gXcNameMe081200,   x3_gXcNameMe081250,     x3_gXcNameMe081300,
    x3_gXcNameMe081350,   x3_gXcNameMe081400,   x3_gXcNameMe081410,   x3_gXcNameMe081510,   x3_gXcNameMe081530,     x3_gXcNameMe081700,
    x3_gXcNameMe081710,   x3_gXcNameMe081720,   x3_gXcNameMe081750,   x3_gXcNameMe081760,   x3_gXcNameMe081900,     x3_gXcNameMe082000,
    x3_gXcNameMe082100,   x3_gXcNameMe082200,   x3_gXcNameMe082300,   x3_gXcNameMe082400,   x3_gXcNameMe082500,     x3_gXcNameMe082600,
    x3_gXcNameMe082700,   x3_gXcNameMe082900,   x3_gXcNameMe083100,   x3_gXcNameMe083310,   x3_gXcNameMe083400,     x3_gXcNameMe083500,
    x3_gXcNameMe083700,   x3_gXcNameMe090150,   x3_gXcNameMe090250,   x3_gXcNameMe090300,   x3_gXcNameMe090400,     x3_gXcNameMe090410,
    x3_gXcNameMe090420,   x3_gXcNameMe090500,   x3_gXcNameMe090600,   x3_gXcNameMe090610,   x3_gXcNameMe090800,     x3_gXcNameMe091200,
    x3_gXcNameMe091300,   x3_gXcNameMe091400,   x3_gXcNameMe091700,   x3_gXcNameMe091900,   x3_gXcNameMe092000,     x3_gXcNameMe092400,
    x3_gXcNameMe092500,   x3_gXcNameMe092610,   x3_gXcNameMe092700,   x3_gXcNameMe092800,   x3_gXcNameMe093200,     x3_gXcNameMe093700,
    x3_gXcNameMe093810,   x3_gXcNameMe093820,   x3_gXcNameMe093840,   x3_gXcNameMe093850,   x3_gXcNameMe093860,     x3_gXcNameMe093900,
    x3_gXcNameMe094000,   x3_gXcNameMe094100,   x3_gXcNameMe094200,   x3_gXcNameMe094300,   x3_gXcNameMe094810,     x3_gXcNameMe094910,
    x3_gXcNameMe100110,   x3_gXcNameE3obj079,   x3_gXcNameE3obj121,   x3_gXcNameE3obj243};

const char *x3_gXcPacBatNames[362] = {
    x3_gXcNamePacBat,      x3_gXcNameC3shion00,   x3_gXcNameC3jin00,      x3_gXcNameC3momo00,     x3_gXcNameC3ziggy00,
    x3_gXcNameC3kosmos00,  x3_gXcNameC3chaos00,   x3_gXcNameC3jr00,       x3_gXcNameC3miyuki00,   x3_gXcNameC3canan00,
    x3_gXcNameC3allen00,   x3_gXcNameM3asher00,   x3_gXcNameM3zebulun00,  x3_gXcNameM3dinah00,    x3_gXcNameM3reuben00,
    x3_gXcNameSol001,      x3_gXcNameSol002,      x3_gXcNameSol003,       x3_gXcNameSol004,       x3_gXcNameSol005,
    x3_gXcNameSol006,      x3_gXcNameSol007,      x3_gXcNameSol008,       x3_gXcNameSol009,       x3_gXcNameSol010,
    x3_gXcNameSol011,      x3_gXcNameSol012,      x3_gXcNameSol013,       x3_gXcNameSol014,       x3_gXcNameSol015,
    x3_gXcNameSol016,      x3_gXcNameSol017,      x3_gXcNameSol018,       x3_gXcNameSol019,       x3_gXcNameSol020,
    x3_gXcNameSol021,      x3_gXcNameSol022,      x3_gXcNameSol023,       x3_gXcNameSol024,       x3_gXcNameSol025,
    x3_gXcNameSol026,      x3_gXcNameSol027,      x3_gXcNameSol028,       x3_gXcNameSol029,       x3_gXcNameSol030,
    x3_gXcNameSol031,      x3_gXcNameSol032,      x3_gXcNameSol033,       x3_gXcNameSol034,       x3_gXcNameMon001,
    x3_gXcNameMon002,      x3_gXcNameMon003,      x3_gXcNameMon004,       x3_gXcNameMon005,       x3_gXcNameMon006,
    x3_gXcNameMon007,      x3_gXcNameMon008,      x3_gXcNameMon009,       x3_gXcNameMon010,       x3_gXcNameMon011,
    x3_gXcNameMon012,      x3_gXcNameMon013,      x3_gXcNameMon014,       x3_gXcNameMon015,       x3_gXcNameMon016,
    x3_gXcNameMon017,      x3_gXcNameMon018,      x3_gXcNameMon019,       x3_gXcNameMon020,       x3_gXcNameMon021,
    x3_gXcNameMon022,      x3_gXcNameMon023,      x3_gXcNameMon024,       x3_gXcNameMon025,       x3_gXcNameMon026,
    x3_gXcNameMon027,      x3_gXcNameMon028,      x3_gXcNameMon029,       x3_gXcNameMon030,       x3_gXcNameMon031,
    x3_gXcNameMon032,      x3_gXcNameMon033,      x3_gXcNameMon034,       x3_gXcNameMac001,       x3_gXcNameMac002,
    x3_gXcNameMac003,      x3_gXcNameMac004,      x3_gXcNameMac005,       x3_gXcNameMac006,       x3_gXcNameMac007,
    x3_gXcNameMac008,      x3_gXcNameMac009,      x3_gXcNameMac010,       x3_gXcNameMac011,       x3_gXcNameMac012,
    x3_gXcNameMac013,      x3_gXcNameMac014,      x3_gXcNameMac015,       x3_gXcNameMac016,       x3_gXcNameMac017,
    x3_gXcNameMac018,      x3_gXcNameMac019,      x3_gXcNameMac020,       x3_gXcNameMac021,       x3_gXcNameMac022,
    x3_gXcNameMac023,      x3_gXcNameMac024,      x3_gXcNameMac025,       x3_gXcNameMac026,       x3_gXcNameMac027,
    x3_gXcNameMac028,      x3_gXcNameMac029,      x3_gXcNameMac030,       x3_gXcNameMac031,       x3_gXcNameMac032,
    x3_gXcNameMac033,      x3_gXcNameMac034,      x3_gXcNameRob001,       x3_gXcNameRob002,       x3_gXcNameRob003,
    x3_gXcNameRob004,      x3_gXcNameRob005,      x3_gXcNameRob006,       x3_gXcNameRob007,       x3_gXcNameRob008,
    x3_gXcNameRob009,      x3_gXcNameRob010,      x3_gXcNameRob011,       x3_gXcNameRob012,       x3_gXcNameRob013,
    x3_gXcNameRob014,      x3_gXcNameRob015,      x3_gXcNameRob016,       x3_gXcNameRob017,       x3_gXcNameRob018,
    x3_gXcNameRob019,      x3_gXcNameRob020,      x3_gXcNameRob021,       x3_gXcNameTop001,       x3_gXcNameTop002,
    x3_gXcNameTop003,      x3_gXcNameTop004,      x3_gXcNameTop005,       x3_gXcNameTop006,       x3_gXcNameTop007,
    x3_gXcNameTop008,      x3_gXcNameTop009,      x3_gXcNameTop010,       x3_gXcNameTop011,       x3_gXcNameTop012,
    x3_gXcNameTop013,      x3_gXcNameTop014,      x3_gXcNameTop015,       x3_gXcNameTop016,       x3_gXcNameTop017,
    x3_gXcNameTop018,      x3_gXcNameTop019,      x3_gXcNameTop020,       x3_gXcNameTop021,       x3_gXcNameTop022,
    x3_gXcNameTop023,      x3_gXcNameTop024,      x3_gXcNameTop025,       x3_gXcNameTop026,       x3_gXcNameTop027,
    x3_gXcNameTop028,      x3_gXcNameTop029,      x3_gXcNameTop030,       x3_gXcNameTop031,       x3_gXcNameTop032,
    x3_gXcNameTop033,      x3_gXcNameTop034,      x3_gXcNameTop035,       x3_gXcNameShionSp01a,   x3_gXcNameShionSp02a,
    x3_gXcNameShionSp03a,  x3_gXcNameJinSp01a,    x3_gXcNameJinSp02a,     x3_gXcNameJinSp03a,     x3_gXcNameMomoSp01a,
    x3_gXcNameMomoSp02a,   x3_gXcNameMomoSp03a,   x3_gXcNameZiggySp01a,   x3_gXcNameZiggySp02a,   x3_gXcNameZiggySp03a,
    x3_gXcNameKosmosSp01a, x3_gXcNameKosmosSp02a, x3_gXcNameKosmosSp03a,  x3_gXcNameChaosSp01a,   x3_gXcNameChaosSp02a,
    x3_gXcNameChaosSp03a,  x3_gXcNameJrSp01a,     x3_gXcNameJrSp02a,      x3_gXcNameJrSp03a,      x3_gXcNameAsherSp01a,
    x3_gXcNameAsherSp02a,  x3_gXcNameAsherSp03a,  x3_gXcNameZebulunSp01a, x3_gXcNameZebulunSp02a, x3_gXcNameZebulunSp03a,
    x3_gXcNameDinahSp01a,  x3_gXcNameDinahSp02a,  x3_gXcNameDinahSp03a,   x3_gXcNameReubenSp01a,  x3_gXcNameReubenSp02a,
    x3_gXcNameReubenSp03a, x3_gXcNameTop004Sp01a, x3_gXcNameTop005Sp01a,  x3_gXcNameTop008Sp01a,  x3_gXcNameTop010Sp01a,
    x3_gXcNameTop011Sp01a, x3_gXcNameTop019Sp01a, x3_gXcNameTop020Sp01a,  x3_gXcNameTop021Sp01a,  x3_gXcNameTop022Sp01a,
    x3_gXcNameTop024Sp01a, x3_gXcNameTop025Sp01a, x3_gXcNameTop026Sp01a,  x3_gXcNameTop028Sp01a,  x3_gXcNameTop029Sp01a,
    x3_gXcNameTop031Sp01a, x3_gXcNameTopDmy0,     x3_gXcNameTopDmy1,      x3_gXcNameTopDmy2,      x3_gXcNameTopDmy3,
    x3_gXcNameTopDmy4,     x3_gXcNameEtl001,      x3_gXcNameEtl002,       x3_gXcNameEtl003,       x3_gXcNameEtl004,
    x3_gXcNameEtl005,      x3_gXcNameEtl006,      x3_gXcNameEtl007,       x3_gXcNameEtl008,       x3_gXcNameEtl009,
    x3_gXcNameEtl010,      x3_gXcNameEtl011,      x3_gXcNameEtl012,       x3_gXcNameEtl013,       x3_gXcNameEtl014,
    x3_gXcNameEtl015,      x3_gXcNameEtl016,      x3_gXcNameEtl017,       x3_gXcNameEtl018,       x3_gXcNameEtl019,
    x3_gXcNameEtl020,      x3_gXcNameEtl021,      x3_gXcNameEtl022,       x3_gXcNameEtl023,       x3_gXcNameEtl024,
    x3_gXcNameEtl025,      x3_gXcNameEtl026,      x3_gXcNameEtl027,       x3_gXcNameEtl028,       x3_gXcNameEtl029,
    x3_gXcNameEtl030,      x3_gXcNameEtl031,      x3_gXcNameEtl032,       x3_gXcNameEtl033,       x3_gXcNameEtl034,
    x3_gXcNameEtl035,      x3_gXcNameEtl036,      x3_gXcNameEtl037,       x3_gXcNameEtl038,       x3_gXcNameEtl039,
    x3_gXcNameEtl040,      x3_gXcNameEtl041,      x3_gXcNameEtl042,       x3_gXcNameEtl043,       x3_gXcNameEtl044,
    x3_gXcNameEtl045,      x3_gXcNameEtl046,      x3_gXcNameEtl047,       x3_gXcNameEtl048,       x3_gXcNameEtl049,
    x3_gXcNameEtl050,      x3_gXcNameEtl051,      x3_gXcNameEtl052,       x3_gXcNameEtl053,       x3_gXcNameEtl054,
    x3_gXcNameEtl055,      x3_gXcNameEtl056,      x3_gXcNameEtl057,       x3_gXcNameEtl058,       x3_gXcNameEtl059,
    x3_gXcNameEtl060,      x3_gXcNameEtl061,      x3_gXcNameEtl062,       x3_gXcNameEtl063,       x3_gXcNameEtl064,
    x3_gXcNameEtl065,      x3_gXcNameEtl066,      x3_gXcNameEtl067,       x3_gXcNameEtl068,       x3_gXcNameEtl069,
    x3_gXcNameEtl070,      x3_gXcNameEtl071,      x3_gXcNameEtl072,       x3_gXcNameEtl073,       x3_gXcNameEtl074,
    x3_gXcNameEtl075,      x3_gXcNameEtl076,      x3_gXcNameEtl077,       x3_gXcNameEtl078,       x3_gXcNameEtl079,
    x3_gXcNameEtl080,      x3_gXcNameEtl081,      x3_gXcNameEtl082,       x3_gXcNameEtl083,       x3_gXcNameEtl084,
    x3_gXcNameEtl085,      x3_gXcNameEtl086,      x3_gXcNameEtl087,       x3_gXcNameEtl088,       x3_gXcNameItm001,
    x3_gXcNameItm002,      x3_gXcNameItm003,      x3_gXcNameItm004,       x3_gXcNameItm005,       x3_gXcNameItm006,
    x3_gXcNameItm007,      x3_gXcNameItm008,      x3_gXcNameItm009,       x3_gXcNameItm010,       x3_gXcNameItm011,
    x3_gXcNameItm012,      x3_gXcNameItm013,      x3_gXcNameItm014,       x3_gXcNameItm015,       x3_gXcNameItm016,
    x3_gXcNameItm017,      x3_gXcNameItm018,      x3_gXcNameItm019,       x3_gXcNameItm020,       x3_gXcNameItm021,
    x3_gXcNameItm022,      x3_gXcNameItm023,      x3_gXcNameItm024,       x3_gXcNameItm025,       x3_gXcNameItm026,
    x3_gXcNameItm027,      x3_gXcNameItm028,      x3_gXcNameItm029,       x3_gXcNameItm030,       x3_gXcNameItm031,
    x3_gXcNameItm032,      x3_gXcNameItm033,      x3_gXcNameItm034,       x3_gXcNameItm035,       x3_gXcNameItm036,
    x3_gXcNameItm037,      x3_gXcNameItm038,      x3_gXcNameItm039,       x3_gXcNameItm040,       x3_gXcNameItm041,
    x3_gXcNameItm042,      x3_gXcNameItm043,      x3_gXcNameItm044,       x3_gXcNameE3eru01,      x3_gXcNameE3eru02,
    x3_gXcNameE3eru03,     x3_gXcNameE3eru04};

const char *x3_gXcMotNames[2] = {x3_gXcNameMot, x3_gXcNameFaceAllFap};

const char *x3_gXcEfEspNames[4] = {x3_gXcNameEfEsp, x3_gXcNameDefaultEsp, x3_gXcNameCfdefEsp, 0};

const char *x3_gXcEfMapNames[2] = {x3_gXcNameEfMap, 0};

const char *x3_gXcSndDatNames[2] = {x3_gXcNameSndDat, 0};

const char *x3_gXcSndDatLinkNames[2] = {x3_gXcNameSndDat, 0};

const char *x3_gXcSndAdxNames[166] = {x3_gXcNameSndAdx,     x3_gAssetCodeE01Text, x3_gAssetCodeE02Text,
                                   x3_gAssetCodeE03Text, x3_gXcNameE03B,       x3_gAssetCodeE04Text,
                                   x3_gAssetCodeE05Text, x3_gAssetCodeE06Text, x3_gAssetCodeE07Text,
                                   x3_gAssetCodeE08Text, x3_gAssetCodeE10Text, x3_gXcNameE10B,
                                   x3_gAssetCodeE11Text, x3_gXcNameE11B,       x3_gAssetCodeE12Text,
                                   x3_gXcNameE12B,       x3_gAssetCodeE14Text, x3_gAssetCodeE15Text,
                                   x3_gAssetCodeE16Text, x3_gXcNameE171,       x3_gXcNameE172,
                                   x3_gAssetCodeE18Text, x3_gAssetCodeE19Text, x3_gXcNameE192,
                                   x3_gAssetCodeE20Text, x3_gAssetCodeE21Text, x3_gXcNameE21B,
                                   x3_gAssetCodeE22Text, x3_gXcNameE22B,       x3_gXcNameE24A,
                                   x3_gXcNameE24B,       x3_gAssetCodeE25Text, x3_gXcNameE25B,
                                   x3_gAssetCodeE26Text, x3_gXcNameE26B,       x3_gAssetCodeE27Text,
                                   x3_gXcNameE27B,       x3_gAssetCodeE28Text, x3_gXcNameE291,
                                   x3_gXcNameE292,       x3_gAssetCodeE30Text, x3_gXcNameE30B,
                                   x3_gXcNameE30C,       x3_gAssetCodeE31Text, x3_gAssetCodeE32Text,
                                   x3_gAssetCodeE35Text, x3_gXcNameE36A,       x3_gXcNameE36B,
                                   x3_gAssetCodeE37Text, x3_gXcNameE37B,       x3_gAssetCodeE38Text,
                                   x3_gXcNameE38B,       x3_gAssetCodeE39Text, x3_gXcNameE39B,
                                   x3_gXcNameE401,       x3_gXcNameE402,       x3_gXcNameE411,
                                   x3_gXcNameE412,       x3_gXcNameE413,       x3_gAssetCodeE42Text,
                                   x3_gAssetCodeE43Text, x3_gAssetCodeE44Text, x3_gAssetCodeE45Text,
                                   x3_gXcNameE461,       x3_gXcNameE462,       x3_gAssetCodeE47Text,
                                   x3_gXcNameE47B,       x3_gXcNameE481,       x3_gXcNameE482,
                                   x3_gXcNameE482B,      x3_gAssetCodeE49Text, x3_gXcNameE49B,
                                   x3_gAssetCodeE50Text, x3_gXcNameE511,       x3_gXcNameE511B,
                                   x3_gXcNameE512A,      x3_gXcNameE512B,      x3_gAssetCodeE52Text,
                                   x3_gAssetCodeE53Text, x3_gAssetCodeE54Text, x3_gXcNameE55EndingFullsize,
                                   x3_gXcNameE551,       x3_gXcNameE552,       x3_gAssetCodeC01Text,
                                   x3_gXcNameC01B,       x3_gAssetCodeC02Text, x3_gXcNameC02B,
                                   x3_gAssetCodeC03Text, x3_gAssetCodeC04Text, x3_gXcNameC04B,
                                   x3_gAssetCodeC05Text, x3_gXcNameC05B,       x3_gAssetCodeC06Text,
                                   x3_gAssetCodeC07Text, x3_gAssetCodeC08Text, x3_gXcNameC08B,
                                   x3_gAssetCodeC09Text, x3_gAssetCodeC10Text, x3_gXcNameC10B,
                                   x3_gAssetCodeC11Text, x3_gXcNameC11B,       x3_gAssetCodeC12Text,
                                   x3_gAssetCodeC13Text, x3_gAssetCodeC14Text, x3_gAssetCodeC15Text,
                                   x3_gXcNameC15B,       x3_gAssetCodeC16Text, x3_gAssetCodeC17Text,
                                   x3_gAssetCodeC18Text, x3_gAssetCodeC19Text, x3_gAssetCodeC20Text,
                                   x3_gAssetCodeC21Text, x3_gAssetCodeC22Text, x3_gAssetCodeC23Text,
                                   x3_gXcNameC23B,       x3_gAssetCodeC24Text, x3_gAssetCodeA01Text,
                                   x3_gAssetCodeS01Text, x3_gAssetCodeS02Text, x3_gAssetCodeS04Text,
                                   x3_gXcNameS05A,       x3_gXcNameS05B,       x3_gXcNameS05C,
                                   x3_gAssetCodeM02Text, x3_gAssetCodeM09Text, x3_gAssetCodeM11Text,
                                   x3_gAssetCodeM32Text, x3_gAssetCodeM55Text, x3_gXcNameM55B,
                                   x3_gAssetCodeM56Text, x3_gAssetCodeM57Text, x3_gAssetCodeM78Text,
                                   x3_gAssetCodeB01Text, x3_gAssetCodeB02Text, x3_gAssetCodeB03Text,
                                   x3_gAssetCodeB04Text, x3_gAssetCodeB05Text, x3_gAssetCodeB06Text,
                                   x3_gAssetCodeB07Text, x3_gAssetCodeB08Text, x3_gAssetCodeB09Text,
                                   x3_gAssetCodeB10Text, x3_gAssetCodeB11Text, x3_gAssetCodeB12Text,
                                   x3_gAssetCodeB13Text, x3_gAssetCodeB14Text, x3_gAssetCodeB15Text,
                                   x3_gAssetCodeB16Text, x3_gAssetCodeB17Text, x3_gAssetCodeB18Text,
                                   x3_gAssetCodeB19Text, x3_gAssetCodeB20Text, x3_gAssetCodeB21Text,
                                   x3_gAssetCodeB22Text, x3_gXcNameM24,        x3_gXcNameM30,
                                   x3_gXcNameM08,        x3_gXcNameM11,        x3_gXcNameM13,
                                   x3_gXcNameM14,        x3_gXcNameC04C,       x3_gXcNameC04D,
                                   x3_gXcNameC04E,       x3_gXcNameC04F,       x3_gXcNameB01B,
                                   x3_gXcNameB01C};

const char *x3_gXcSndAdxBatVoiceNames[40] = {
    x3_gXcNameSndAdxBatVoice, x3_gXcNameShionSp01a,   x3_gXcNameShionSp02a,   x3_gXcNameShionSp03a,   x3_gXcNameJinSp01a,
    x3_gXcNameJinSp02a,       x3_gXcNameJinSp03a,     x3_gXcNameMomoSp01a,    x3_gXcNameMomoSp02a,    x3_gXcNameMomoSp03a,
    x3_gXcNameZiggySp01a,     x3_gXcNameZiggySp02a,   x3_gXcNameZiggySp03a,   x3_gXcNameKosmos1Sp01a, x3_gXcNameKosmos1Sp02a,
    x3_gXcNameKosmos1Sp03a,   x3_gXcNameKosmos2Sp01a, x3_gXcNameKosmos2Sp02a, x3_gXcNameKosmos2Sp03a, x3_gXcNameChaosSp01a,
    x3_gXcNameChaosSp02a,     x3_gXcNameChaosSp03a,   x3_gXcNameJrSp01a,      x3_gXcNameJrSp02a,      x3_gXcNameJrSp03a,
    x3_gXcNameTop005Sp01a,    x3_gXcNameTop006Sp01a,  x3_gXcNameTop008Sp01a,  x3_gXcNameTop010Sp01a,  x3_gXcNameTop011Sp01a,
    x3_gXcNameTop013Sp01a,    x3_gXcNameTop018Sp01a,  x3_gXcNameTop019Sp01a,  x3_gXcNameTop026Sp01a,  x3_gXcNameTop027Sp01a,
    x3_gXcNameTop028Sp01a,    x3_gXcNameTop029Sp01a,  x3_gXcNameTop031Sp01a,  x3_gXcNameTop032Sp01a,  0};

const char *x3_gXcSbPrefixNames[2] = {x3_gCfPathPrefixText, 0};

const char *x3_gXcBatNames[70] = {
    x3_gXcNameBat,      x3_gXcNameBatleBgSb, x3_gXcNameUMDB01Sb, x3_gXcNameUMDB02Sb, x3_gXcNameUMDB03Sb, x3_gXcNameUMDB04Sb,
    x3_gXcNameSPCB01Sb, x3_gXcNameMUJB01Sb,  x3_gXcNameELSB01Sb, x3_gXcNameZDAB01Sb, x3_gXcNameZDAB02Sb, x3_gXcNameZDAB03Sb,
    x3_gXcNameZDAB04Sb, x3_gXcNameZDAB05Sb,  x3_gXcNameRENB01Sb, x3_gXcNameRENB02Sb, x3_gXcNameRENB03Sb, x3_gXcNameMORB01Sb,
    x3_gXcNameMORB02Sb, x3_gXcNameMORB03Sb,  x3_gXcNameKYOB01Sb, x3_gXcNameKYOB02Sb, x3_gXcNameDOUB01Sb, x3_gXcNameDOUB02Sb,
    x3_gXcNameCITB01Sb, x3_gXcNameHOSB01Sb,  x3_gXcNameHOSB02Sb, x3_gXcNameHOSB03Sb, x3_gXcNameHOSB04Sb, x3_gXcNameHOSB05Sb,
    x3_gXcNameHOSB06Sb, x3_gXcNameHOSB07Sb,  x3_gXcNameHOSB08Sb, x3_gXcNameRAVB01Sb, x3_gXcNameRAVB02Sb, x3_gXcNameRAVB03Sb,
    x3_gXcNameRAVB04Sb, x3_gXcNameMERB01Sb,  x3_gXcNameMERB02Sb, x3_gXcNameMERB03Sb, x3_gXcNameDYUB01Sb, x3_gXcNameDYUB02Sb,
    x3_gXcNameDYUB03Sb, x3_gXcNameHAKB01Sb,  x3_gXcNameHAKB02Sb, x3_gXcNameHAKB03Sb, x3_gXcNameHAKB04Sb, x3_gXcNameHAKB05Sb,
    x3_gXcNameHAKB06Sb, x3_gXcNameHAKB07Sb,  x3_gXcNameHAKB08Sb, x3_gXcNameHAKB09Sb, x3_gXcNameHAKB10Sb, x3_gXcNameHAKB11Sb,
    x3_gXcNameHAKB12Sb, x3_gXcNameHAKB13Sb,  x3_gXcNameMIKB01Sb, x3_gXcNameMIKB02Sb, x3_gXcNameMIKB03Sb, x3_gXcNameMIKB04Sb,
    x3_gXcNameMIKB05Sb, x3_gXcNameMIKB06Sb,  x3_gXcNameMIKB07Sb, x3_gXcNameMIKB08Sb, x3_gXcNameMIKB09Sb, x3_gXcNameMIKB10Sb,
    x3_gXcNameMIKB11Sb, x3_gXcNameMIKB12Sb,  x3_gXcNameMIKB13Sb, x3_gXcNameBatdatBin};

const char *x3_gXcBatRoboNames[2] = {x3_gXcNameBat, x3_gXcNameRoboMvsBin};

const char *x3_gXcEvtNames[2] = {x3_gXcNameEvt, 0};

const char *x3_gXcMovNames[2] = {x3_gXcNameMov, 0};

const char *x3_gXcMnuNames[14] = {x3_gXcNameMnu,           x3_gXcNameWindow0Xtx,
                               x3_gXcNameWindow1Xtx,    x3_gXcNameWindow2Xtx,
                               x3_gXcNameMenutextTxd,   x3_gXcNameNjBtlTextBin,
                               x3_gXcNameNjDBcommonBin, x3_gXcNameDBCBin,
                               x3_gXcNameDBC2Bin,       x3_gXcNameSegmentFileDataBin,
                               x3_gXcNameNjDataTextBin, x3_gXcNameMVtextBin,
                               x3_gXcNameWallJpg,       0};

const char *x3_gXcMnuUmnNames[8] = {x3_gXcNameMnu,    x3_gXcNameUmnPxy,  x3_gXcNameUmnTxy,     x3_gXcNameSkillbgBin,
                                 x3_gXcNameUmnBin, x3_gXcNameCtrlXtx, x3_gXcNameItemcapXtx, x3_gXcNameSegcapXtx};

const char *x3_gXcJpgNames[46] = {x3_gXcNameJpg,
                               x3_gXcNameMvE3obj002Xap,
                               x3_gXcNameMvE3obj003Xap,
                               x3_gXcNameMvE3obj004Xap,
                               x3_gXcNameMvE3obj005Xap,
                               x3_gXcNameMvE3obj006Xap,
                               x3_gXcNameMvE3obj022Xap,
                               x3_gXcNameMvE3obj023Xap,
                               x3_gXcNameMvE3obj024Xap,
                               x3_gXcNameMvE3obj029Xap,
                               x3_gXcNameMvE3obj074Xap,
                               x3_gXcNameMvE3obj131Xap,
                               x3_gXcNameMvE3obj148Xap,
                               x3_gXcNameMvE3obj223Xap,
                               x3_gXcNameMvC3maria00Xap,
                               x3_gXcNameMvM3npdr12Xap,
                               x3_gXcNameMvM3npdr15Xap,
                               x3_gXcNameMvM3npcr17Xap,
                               x3_gXcNameMvM3npcr19Xap,
                               x3_gXcNameMvM3npcr20Xap,
                               x3_gXcNameMvM3npdr21Xap,
                               x3_gXcNameMvErude01Xap,
                               x3_gXcNameMvErude02Xap,
                               x3_gXcNameMvErude03Xap,
                               x3_gXcNameMvTop031Xap,
                               x3_gXcNameMvTop008Xap,
                               x3_gXcNameC3Shion00Fap,
                               x3_gXcNameC3AlbeltHFap,
                               x3_gXcNameC3AllenHFap,
                               x3_gXcNameC3ChaosHFap,
                               x3_gXcNameC3GaignunH02Fap,
                               x3_gXcNameC3GaignunHFap,
                               x3_gXcNameC3JinHFap,
                               x3_gXcNameC3JrHFap,
                               x3_gXcNameC3KebinH01Fap,
                               x3_gXcNameC3KebinHFap,
                               x3_gXcNameC3KosmosoHFap,
                               x3_gXcNameC3MarglisHFap,
                               x3_gXcNameC3MomoHFap,
                               x3_gXcNameC3ShionHFap,
                               x3_gXcNameC3TerosHFap,
                               x3_gXcNameC3VirgilH01Fap,
                               x3_gXcNameC3VirgilHFap,
                               x3_gXcNameC3VirhelmHFap,
                               x3_gXcNameC3ZiggyHFap,
                               0};

const char *x3_gXcMgNames[2] = {x3_gXcNameMg1, 0};

const char *x3_gXcMgComNames[20] = {x3_gXcNameMg1Com,
                                 x3_gXcNameMotionMGshion00Sme,
                                 x3_gXcNameMotionMGjr00Sme,
                                 x3_gXcNameMotionMGmomoSme,
                                 x3_gXcNameMotionMGziggy00Sme,
                                 x3_gXcNameMotionMGjin00Sme,
                                 x3_gXcNameMotionMGchaos00Sme,
                                 x3_gXcNameMotionMGkosmos00Sme,
                                 x3_gXcNameMotionMGallen00Sme,
                                 x3_gXcNameMotionMGmathewsSme,
                                 x3_gXcNameMotionMGtonnySme,
                                 x3_gXcNameMotionMGhammerSme,
                                 x3_gXcNameMotionMGhakaseSme,
                                 x3_gXcNameMotionMGscottSme,
                                 x3_gXcNameMotionMGmiyuki00Sme,
                                 x3_gXcNameMotionMGalbeltSme,
                                 x3_gXcNameMotionMGgaignunSme,
                                 x3_gXcNameMotionMGcanan00Sme,
                                 x3_gXcNameMotionMGmarySme,
                                 x3_gXcNameMotionMGshelleySme};

const char *x3_gXcProgNames[2] = {x3_gXcNameProg, 0};

XcKeyRecord x3_gXcKeyRecords[38] = {{0x01000000, x3_gXcMdlMapCfNames, x3_gXcNameMap, 284, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlMapCfNames)},
                                 {0x01010000, x3_gXcMdlMapBatNames, x3_gXcNameMap, 70, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlMapBatNames)},
                                 {0x01020000, x3_gXcTPrefixNames, x3_gXcTSuffixText, 1, {0, 0}, 1, XC_TABLE_ENTRIES(x3_gXcTPrefixNames)},
                                 {0x01030000, x3_gXcTPrefixNamesB, x3_gXcTSuffixText, 1, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcTPrefixNamesB)},
                                 {0x01100000, x3_gXcMdlMapCfTstNames, x3_gXcNameMap, 284, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlMapCfTstNames)},
                                 {0x01110000, x3_gXcMdlMapCfChkNames, x3_gXcNameMap, 284, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlMapCfChkNames)},
                                 {0x02000000, x3_gXcMdlChrPcNames, x3_gXcNameChr, 73, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlChrPcNames)},
                                 {0x02010000, x3_gXcMdlChrNpcNames, x3_gXcNameChr, 84, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlChrNpcNames)},
                                 {0x02020000, x3_gXcMdlChrCfnNames, x3_gXcNameChr, 70, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlChrCfnNames)},
                                 {0x02030000, x3_gXcMdlChrCitNames, x3_gXcNameChr, 88, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlChrCitNames)},
                                 {0x02040000, x3_gXcMdlObjNames, x3_gXcNameChr, 397, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlObjNames)},
                                 {0x02050000, x3_gXcMdlEneNames, x3_gXcNameChr, 159, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlEneNames)},
                                 {0x02060000, x3_gXcMdlRobPcrNames, x3_gXcNameChr, 7, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlRobPcrNames)},
                                 {0x02070000, x3_gXcMdlRobNprNames, x3_gXcNameChr, 7, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlRobNprNames)},
                                 {0x02080000, x3_gXcMdlEtcNames, x3_gXcNameChr, 7, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlEtcNames)},
                                 {0x02090000, x3_gXcMdlWpnNames, x3_gXcNameWpn, 134, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlWpnNames)},
                                 {0x020B0000, x3_gXcMdlPacNames, x3_gXcEmptyText, 2, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMdlPacNames)},
                                 {0x020A0000, x3_gXcKaoNames, x3_gXcNameXtx, 351, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcKaoNames)},
                                 {0x03000000, x3_gXcPacCfNames, x3_gXcNameSme, 568, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcPacCfNames)},
                                 {0x03010000, x3_gXcPacBatNames, x3_gXcNameSme, 362, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcPacBatNames)},
                                 {0x03100000, x3_gXcMotNames, x3_gXcEmptyText, 2, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMotNames)},
                                 {0x04000000, x3_gXcEfEspNames, x3_gXcEmptyText, 3, {0, 0}, 1, XC_TABLE_ENTRIES(x3_gXcEfEspNames)},
                                 {0x04030000, x3_gXcEfMapNames, x3_gXcNameEsp, 1, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcEfMapNames)},
                                 {0x05000000, x3_gXcSndDatNames, x3_gXcNameDat, 1, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcSndDatNames)},
                                 {0x05010000, x3_gXcSndDatLinkNames, x3_gXcNameDap, 1, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcSndDatLinkNames)},
                                 {0x05100000, x3_gXcSndAdxNames, x3_gXcNameAdx, 166, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcSndAdxNames)},
                                 {0x05200000, x3_gXcSndAdxBatVoiceNames, x3_gXcNameAdx, 39, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcSndAdxBatVoiceNames)},
                                 {0x06000000, x3_gXcSbPrefixNames, x3_gSoundBankSuffixText, 1, {0, 0}, 1, XC_TABLE_ENTRIES(x3_gXcSbPrefixNames)},
                                 {0x06010000, x3_gXcBatNames, x3_gXcEmptyText, 70, {0, 0}, 1, XC_TABLE_ENTRIES(x3_gXcBatNames)},
                                 {0x06020000, x3_gXcBatRoboNames, x3_gXcEmptyText, 2, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcBatRoboNames)},
                                 {0x07000000, x3_gXcEvtNames, x3_gXcEmptyText, 1, {0, 0}, 1, XC_TABLE_ENTRIES(x3_gXcEvtNames)},
                                 {0x08000000, x3_gXcMovNames, x3_gXcEmptyText, 1, {0, 0}, 1, XC_TABLE_ENTRIES(x3_gXcMovNames)},
                                 {0x09000000, x3_gXcMnuNames, x3_gXcEmptyText, 13, {0, 0}, 1, XC_TABLE_ENTRIES(x3_gXcMnuNames)},
                                 {0x09010000, x3_gXcMnuUmnNames, x3_gXcEmptyText, 8, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMnuUmnNames)},
                                 {0x0A000000, x3_gXcJpgNames, x3_gXcEmptyText, 45, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcJpgNames)},
                                 {XC_KEY_TABLE_MINIGAME, x3_gXcMgNames, x3_gXcEmptyText, 1, {0, 0}, 1, XC_TABLE_ENTRIES(x3_gXcMgNames)},
                                 {0x10010000, x3_gXcMgComNames, x3_gXcEmptyText, 20, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcMgComNames)},
                                 {0x7F000000, x3_gXcProgNames, x3_gXcEmptyText, 1, {0, 0}, 0, XC_TABLE_ENTRIES(x3_gXcProgNames)}};
