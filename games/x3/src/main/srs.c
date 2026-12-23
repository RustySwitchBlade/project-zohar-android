/*
 * Effect file names and keys, and the loading of effect files into the image lists of sv.
 *
 * PORT: the two fixed load buffers of the effect package loader (0xA1C000 and 0xA4E000) are their places in the
 * game's fixed window (x3_memory.h). A loaded file is a pointer everywhere: the fixed records, the image lists
 * (SvTypeList.file) and the arguments that name a file (srsStartResourceLoad, srsRegisterFile,
 * srsReleaseEffectRecordsByResource). The record a loaded file is registered with is SvFileRequest of
 * sv_get_image_item.h. The two read commands of xglCdSetupControlRecords are XcLoadCommand records with their
 * completion function as a function pointer. The user count of list 0 that the original read through a second
 * symbol (gSrsPackageUserCount) is read from the list.
 */
#include <string.h>

#include "common.h"
#include "main/xc_decode.h"
#include "main/xglCdReadQueue.h"
#include "x3_memory.h"
#include "main/srs.h"
#include "main/sv_get_image_item.h"
#include "main/sefEffectRuntime.h"
#include "main/xglDebugFile.h"

typedef int s32;

extern char x3_xglDebFileNameBuffer[];


/* Copies text into the debug file name buffer xglDebFileNameBuffer. */
void x3_xglDebFileNameSet(const char *text) {
    strcpy(x3_xglDebFileNameBuffer, text);
}

int x3_xglDebFileRead(const char *name, void *fileBuffer);

int x3_xglDebFileSize(const char *name);

/* Reads the debug file into fileBuffer; returns its size from xglDebFileSize, or -1 when the read fails. */
int x3_xglDebFileReadSize(void *fileBuffer, const char *name) {
    if (x3_xglDebFileRead(name, fileBuffer) >= 0) {
        return x3_xglDebFileSize(name);
    }
    return -1;
}


/* Returns the file name stored at +0x14 of an effect file buffer (not a size), or 0 when the name is empty. */
char *x3_srsFileBufferName(char *resource) {
    char *name;

    name = resource + 0x14;
    return (strlen(name) == 0) ? 0 : name;
}

/* Sprintf-shaped varargs callee; the link name of 0x0030E1B8 (test_050.c declares it the same way). */

/* Kind-prefix pointer table at 0x004AD6A0 (scaffold data of this TU). */
extern char *x3_srsEffectKindPrefix[4];

/* Formats the stem of effectNo into stemBuffer: the kind prefix from srsEffectKindPrefix, the index, and _sub when
 * withSubNo is set. Kind 3 keys print a 4-digit number; negative keys print an error text. */
void x3_srsFormatEffectStem(int effectNo, char *stemBuffer, int withSubNo) {
    int effectKind = (effectNo >> 28) & 3;
    int effectIndex = (effectNo >> 12) & 0x3ff;
    int effectSub = effectNo & 0x3ff;

    if (effectNo < 0) {
        sprintf(stemBuffer, "bad effect no:%d", effectNo);
        return;
    }
    if (effectKind == 3) {
        sprintf(stemBuffer, "%s%04d", x3_srsEffectKindPrefix[3], effectNo & 0x0fffffff);
        return;
    }
    if (withSubNo != 0) {
        sprintf(stemBuffer, "%s%03d_%03d", x3_srsEffectKindPrefix[effectKind], effectIndex, effectSub);
        return;
    }
    sprintf(stemBuffer, "%s%03d", x3_srsEffectKindPrefix[effectKind], effectIndex);
}

s32 x3_sefMakeEffectHandle(s32 kind, s32 index, s32 sub);


extern const signed char x3_gSrsEffectFileExtension[];

/* Parses an effect file name (stem pe, ce, ee or ef, then the index, and a sub number when the name has one) into an
 * effect key. */
s32 x3_srsParseEffectFileName(char *fileName) {
    s32 fileNameLength;
    s32 hasDotExtension;
    s32 suffixMatches;
    s32 stemStart;
    s32 effectKind;
    s32 effectIndex;
    s32 effectSub;

    if (fileName == 0) {
        return 0;
    }
    fileNameLength = strlen(fileName);
    if (fileNameLength == 0) {
        return 0;
    }
    hasDotExtension = fileName[fileNameLength - 4] == '.';
    if (hasDotExtension) {
        suffixMatches = strcmp(fileName + fileNameLength - 3, x3_gSrsEffectFileExtension) == 0;
    } else {
        suffixMatches = fileName[fileNameLength - 4] != '_';
    }
    if (hasDotExtension) {
        stemStart = suffixMatches ? fileNameLength - 9 : fileNameLength - 13;
    } else {
        stemStart = suffixMatches ? fileNameLength - 5 : fileNameLength - 9;
    }
    if (fileName[stemStart] == 'p' && fileName[stemStart + 1] == 'e') {
        effectKind = 0;
    } else if (fileName[stemStart] == 'c' && fileName[stemStart + 1] == 'e') {
        effectKind = 1;
    } else if (fileName[stemStart] == 'e' && fileName[stemStart + 1] == 'e') {
        effectKind = 2;
    } else {
        stemStart -= 1;
        if (fileName[stemStart] == 'e' && fileName[stemStart + 1] == 'f') {
            effectKind = 3;
        } else {
            stemStart += 1;
            effectKind = 0;
        }
    }
    if (effectKind != 3) {
        effectIndex = (fileName[stemStart + 2] - '0') * 100 + (fileName[stemStart + 3] - '0') * 10 +
                      (fileName[stemStart + 4] - '0');
        if (effectIndex < 0) {
            return 0;
        }
        effectSub = 0;
        if (!suffixMatches) {
            effectSub = (fileName[stemStart + 6] - '0') * 100 + (fileName[stemStart + 7] - '0') * 10 +
                        (fileName[stemStart + 8] - '0');
        }
    } else {
        effectIndex = (fileName[stemStart + 2] - '0') * 1000 + (fileName[stemStart + 3] - '0') * 100 +
                      (fileName[stemStart + 4] - '0') * 10 + (fileName[stemStart + 5] - '0');
        effectSub = 0;
    }
    return x3_sefMakeEffectHandle(effectKind, effectIndex, effectSub);
}

typedef signed char s8;

typedef unsigned int u32;

const s8 x3_gSrsEffectFileSuffixKindThree[8] = ".esp";

const s8 x3_gSrsEffectFileSuffixKindBelowThree[8] = ".esd";

static s8 gSrsEffectNameBuffer[24];


/* Returns the file name of effectNo (its stem from srsFormatEffectStem plus .esp for kind 3, .esd otherwise)
 * in a static buffer, or 0 when effectNo is not positive. */
s8 *x3_srsEffectNameGet(s32 effectNo) {
    if (!(effectNo > 0)) {
        return 0;
    }
    x3_srsFormatEffectStem(effectNo, gSrsEffectNameBuffer, 1);
    if (((effectNo >> 0x1C) & 3) == 3) {
        strcat(gSrsEffectNameBuffer, x3_gSrsEffectFileSuffixKindThree);
    } else {
        strcat(gSrsEffectNameBuffer, x3_gSrsEffectFileSuffixKindBelowThree);
    }
    return gSrsEffectNameBuffer;
}

const s8 x3_gSrsAssetFormatCeRepeatTag[16] = "ef\\esd\\%c%c\\%s";

const s8 x3_gSrsAssetFormatCdChars[24] = "ef\\esd\\%c%c%c00\\%s";

const s8 x3_gSrsAssetFormatEfPosition[16] = "ef\\map\\%c%c\\%s";

const s8 x3_gSrsAssetFormatEfFallback[16] = "ef\\map\\%s";

const s8 x3_gSrsAssetFormatNameOnly[16] = "ef\\esp\\%s";

static s8 gSrsAssetNameBuffer[64];

s32 x3_xglCdGetFileSize(const char *path);

/* Builds the CD path of an effect name in gSrsAssetNameBuffer. A loaded name goes to ef\esd (ce names with a
 * repeated 9 tag use the language tag form, others the first three characters). An unloaded ef name goes to
 * ef\map with the language code, or to the plain ef\map path when that file is missing. Any other name goes to ef\esp.
 */
char *x3_srsBuildAssetName(char *name, s32 isLoaded) {
    s8 nameSixthChar;
    s8 nameSeventhChar;
    u32 position;

    if (isLoaded != 0) {
        if (name[0] == 'c' && name[1] == 'e' && (nameSixthChar = name[6]) == '9' &&
            (nameSeventhChar = name[7]) == nameSixthChar && name[8] == nameSeventhChar) {
            position = x3_xglGetLanguageCode(0);
            sprintf(gSrsAssetNameBuffer, x3_gSrsAssetFormatCeRepeatTag, position, (position >> 8) & 0xFFFF, name);
            if (x3_xglCdGetFileSize(gSrsAssetNameBuffer) < 0) {
                sprintf(gSrsAssetNameBuffer, x3_gSrsAssetFormatCdChars, name[0], name[1], name[2], name);
            }
        } else {
            sprintf(gSrsAssetNameBuffer, x3_gSrsAssetFormatCdChars, name[0], name[1], name[2], name);
        }
    } else if (name[0] == 'e' && name[1] == 'f') {
        position = x3_xglGetLanguageCode(0);
        sprintf(gSrsAssetNameBuffer, x3_gSrsAssetFormatEfPosition, position, (position >> 8) & 0xFFFF, name);
        if (x3_xglCdGetFileSize(gSrsAssetNameBuffer) < 0) {
            sprintf(gSrsAssetNameBuffer, x3_gSrsAssetFormatEfFallback, name);
        }
    } else {
        sprintf(gSrsAssetNameBuffer, x3_gSrsAssetFormatNameOnly, name);
    }
    return gSrsAssetNameBuffer;
}

s8 *x3_srsEffectNameGet(s32 effectNo);

char *x3_srsBuildAssetName(char *name, s32 isLoaded);

s32 x3_srsClassifyEffectKey(s32);

/* Returns the CD asset path of effectNo: its file name from srsEffectNameGet, resolved by srsBuildAssetName with
 * isLoaded set when srsClassifyEffectKey returns 0. Returns 0 when there is no file name. */
signed char *x3_srsEffectPrepare(int effectNo) {
    s8 *effectName;
    s32 assetLoadResult;

    effectName = x3_srsEffectNameGet(effectNo);
    if (effectName != 0) {
        assetLoadResult = x3_srsClassifyEffectKey(effectNo);
        return (signed char *)x3_srsBuildAssetName(effectName, assetLoadResult == 0);
    }
    return 0;
}

/* Kind-0 keys with index 300 to 340 move to the first key of their group of 16, ((key - 1) & ~0xF) + 1;
 * other keys are returned unchanged. */
s32 x3_srsNormalizeEffectKey(s32 effectKey) {
    u32 effectIndex;
    effectIndex = (effectKey >> 0xC) & 0x3FF;
    if ((!((effectKey >> 0x1C) & 3)) && ((effectIndex - 0x12C) < 0x29U)) {
        effectKey = ((effectKey - 1) & (~0xF)) + 1;
    }
    return effectKey;
}

/* Maps a kind-0 key whose index is 300..340 to effectSlot (key - 1) & 0xF; any other key gives 100. */
int x3_srsGetEffectSlot(int effectKey) {
    u32 effectIndex = (effectKey >> 12) & 0x3ff;
    int effectSlot = 100;

    if (((effectKey >> 28) & 3) == 0 && (effectIndex - 300) < 41) {
        effectSlot = (effectKey - 1) & 0xf;
    }
    return effectSlot;
}

/* Load state of a fixed-buffer file record (type lists 2 and 3). */
typedef enum SrsFixedFileState { SRS_FIXED_FILE_NOT_LOADED, SRS_FIXED_FILE_LOADED } SrsFixedFileState;

/* One 40-byte record of a file that srsStartEffectLoad reads into a fixed buffer; record n belongs to type list n + 2.
 */
typedef struct SrsFixedFileRecord {
    void *fileBuffer; /* the fixed buffer the file is read into */
    s32 effectKey;
    char name[0x14];
    s32 fileSize;
    s32 inUse;
    SrsFixedFileState loadedState;
} SrsFixedFileRecord;

/* The records of the two fixed-buffer effect files (type lists 2 and 3); nothing to do with battle windows. */
static SrsFixedFileRecord gSrsFixedFileRecords[2];

/* Index (0 or 1) of the fixed-buffer record that srsStartEffectLoad tries next. */
static s32 gSrsNextFixedRecord;

void x3_srsResetPackage(void);

void x3_srsReleaseFileByName(s8 *name, s32 value);

void x3_srsReleaseFixedFileByName(s8 *name, s32 value);


/* Resets the effect file loaders: clears both fixed-buffer records, sets their load addresses, restarts the record
 * index, resets the package of list 0 and the CD command flags (srsResetPackage) and releases all effects of both
 * groups (srsReleaseFileByName and srsReleaseFixedFileByName with a null name). */
void x3_srsResetLoaders(void) {
    memset(gSrsFixedFileRecords, 0, sizeof(gSrsFixedFileRecords));
    gSrsFixedFileRecords[0].fileBuffer = x3_memWindowAt(X3_WIN_SRS_FIXED_0);
    gSrsFixedFileRecords[1].fileBuffer = x3_memWindowAt(X3_WIN_SRS_FIXED_1);
    gSrsNextFixedRecord = 0;
    x3_srsResetPackage();
    x3_srsReleaseFileByName(0, 1);
    x3_srsReleaseFixedFileByName(0, 1);
}

s32 x3_xglCdReadQueuedCount(s32);

void x3_xglCdControlThread(void);

/* Runs xglCdControlThread while xglCdReadQueuedCount(3) reports queued CD requests. */
void x3_xglCdWaitControl(void) {
    while (x3_xglCdReadQueuedCount(3) != 0) {
        x3_xglCdControlThread();
    }
}


extern void *x3_gCdPrimaryCommandSent;

extern void *x3_gCdSecondaryCommandSent;

/* CD read completion: command channels 0 and 1 store the loaded buffer address (the request's ownerBuffer) in their
 * command flag; other channels (2 and 3) mark their fixed-buffer record loaded and register it as type list 2 or 3. */
void x3_srsFixedReadComplete(void *request) {
    CdFileRequest *fileRequest = request;
    SvFileRequest loadedFile;
    s32 requestChannel;

    requestChannel = fileRequest->callbackParam;
    switch (requestChannel) {
    case 0: x3_gCdPrimaryCommandSent = fileRequest->ownerBuffer; return;
    case 1: x3_gCdSecondaryCommandSent = fileRequest->ownerBuffer; return;
    }
    x3_svImageListRelease(requestChannel);
    memset(&loadedFile, 0, sizeof(loadedFile));
    loadedFile.data = gSrsFixedFileRecords[fileRequest->callbackParam - 2].fileBuffer;
    loadedFile.name = gSrsFixedFileRecords[fileRequest->callbackParam - 2].name;
    requestChannel = fileRequest->callbackParam;
    gSrsFixedFileRecords[requestChannel - 2].loadedState = SRS_FIXED_FILE_LOADED;
    loadedFile.size = gSrsFixedFileRecords[requestChannel - 2].effectKey;
    x3_svRegisterResourceFile(requestChannel, &loadedFile);
}

/* Classifies an effect key from its kind (bits 28-29) and index (bits 12-21): 0 for none, 1 and 2 for the two file
 * kinds, 3 for kind 3. */
s32 x3_srsClassifyEffectKey(s32 effectNo) {
    s32 effectKind;
    s32 effectIndex;

    effectKind = (effectNo >> 28) & 3;
    effectIndex = (effectNo >> 12) & 0x3FF;
    if (effectKind == 2) {
        return 0;
    }
    if (effectKind == 3) {
        return 3;
    }
    if (effectKind == 1) {
        if (effectIndex == 100) {
            return 1;
        }
        if ((unsigned int)(effectIndex - 320) < 7) {
            return 2;
        }
        if ((unsigned int)(effectIndex - 330) < 5) {
            return 2;
        }
    }
    if (effectKind == 0) {
        if ((unsigned int)(effectIndex - 300) < 100) {
            return 1;
        }
        if ((unsigned int)(effectIndex - 1) < 10) {
            return 2;
        }
        if ((unsigned int)(effectIndex - 101) < 4) {
            return 2;
        }
        if ((unsigned int)(effectIndex - 500) < 301) {
            return 2;
        }
    }
    return 0;
}


void x3_srsFormatEffectStem(int effectNo, char *buffer, int flag);


/* Finds the entry of a type list whose name starts with the stem of effectId; *effectTypeKind receives the list's
 * release flag (typeKind). */
SvTypeListEntry *x3_svFindEffectEntryByStem(int typeListIndex, int effectId, int *effectTypeKind);

#define SV_TYPE_ENTRY_COUNT SV_ENTRY_COUNT

/* Returns the first type list from index 2 that holds an entry for effectNo, 0 for the skipped effect kinds and -1 when
 * none does. */
int x3_svFindEffectMapperIndex(int effectNo) {
    int effectKind;
    unsigned int effectIndex;
    int typeListIndex;

    effectKind = (effectNo >> 28) & 3;
    effectIndex = (effectNo >> 12) & 0x3FF;
    if (effectKind == 0 && (effectIndex - 300) < 100) {
        return 0;
    }
    if (effectKind == 1 && effectIndex == 100) {
        return 0;
    }
    for (typeListIndex = 2; typeListIndex < SV_TYPE_LIST_COUNT; typeListIndex++) {
        if (x3_svResourceTypeLists[typeListIndex].file != 0 &&
            x3_svFindEffectEntryByStem(typeListIndex, effectNo, 0) != 0) {
            return typeListIndex;
        }
    }
    return -1;
}

/* Finds the entry of a type list whose name starts with the stem of effectId; *effectTypeKind receives the list's
 * release flag (typeKind). */
SvTypeListEntry *x3_svFindEffectEntryByStem(int typeListIndex, int effectId, int *effectTypeKind) {
    SvTypeList *typeList;
    SvTypeListEntry *matchedEntry;
    char stem[0x100];
    int entryIndex;

    if (effectId == 0) {
        return 0;
    }
    typeList = &x3_svResourceTypeLists[typeListIndex];
    x3_srsFormatEffectStem(effectId, stem, 1);
    for (entryIndex = 0; entryIndex < SV_TYPE_ENTRY_COUNT; entryIndex++) {
        if (typeList->entries[entryIndex].used != 0 && typeList->entries[entryIndex].resourceKind == 5 &&
            typeList->entries[entryIndex].name != (char *)-1) {
            if (strncmp(stem, typeList->entries[entryIndex].name, strlen(stem)) == 0) {
                if (effectTypeKind != 0) {
                    *effectTypeKind = typeList->releaseWhenUnused;
                }
                return &typeList->entries[entryIndex];
            }
        }
    }
    return 0;
}

/* Starts loading the named effect into the next free fixed-buffer record (type list 2 or 3); 1 when it is loaded or
 * queued, 0 otherwise. */
s32 x3_srsStartEffectLoad(char *effectName, s32 waitForRead) {
    CdFileRequest fileRequest;
    char *assetPath;
    s32 nextRecordNumber;
    s32 effectNo = x3_srsParseEffectFileName(effectName);
    s32 firstRecordNumber = gSrsNextFixedRecord;

    if (x3_srsClassifyEffectKey(effectNo) != 0) {
        return 0;
    }
    if (gSrsFixedFileRecords[0].effectKey == effectNo || gSrsFixedFileRecords[1].effectKey == effectNo) {
        return 1;
    }
    assetPath = x3_srsBuildAssetName(effectName, 1);
    do {
        SrsFixedFileRecord *candidateRecord = &gSrsFixedFileRecords[gSrsNextFixedRecord];
        nextRecordNumber = (gSrsNextFixedRecord + 1) & 1;
        if (candidateRecord->inUse == 0 || x3_svResourceTypeLists[gSrsNextFixedRecord + 2].userCount == 0) {
            s32 alignedFileSize = x3_xglCdGetAlignedFileSize(assetPath);
            x3_xglCdFileRequestClear(&fileRequest);
            fileRequest.path = assetPath;
            fileRequest.fileBuffer = candidateRecord->fileBuffer;
            fileRequest.callback = x3_srsFixedReadComplete;
            fileRequest.callbackParam = gSrsNextFixedRecord + 2;
            fileRequest.channel = 0;
            if (!x3_xglCdReadRecordPrepare(&fileRequest)) {
                return 0;
            }
            strcpy(candidateRecord->name, effectName);
            candidateRecord->effectKey = effectNo;
            candidateRecord->fileSize = alignedFileSize;
            candidateRecord->inUse = 1;
            candidateRecord->loadedState = 0;
            if (waitForRead) {
                x3_xglCdWaitControl();
            }
            gSrsNextFixedRecord = (gSrsNextFixedRecord + 1) & 1;
            return 1;
        }
        gSrsNextFixedRecord = nextRecordNumber;
    } while (firstRecordNumber != nextRecordNumber);
    return 0;
}

s32 x3_srsStartEffectLoad(char *name, s32 wait);

/* Starts loading the effect named by effectNo (srsEffectNameGet), waiting for the read when waitForRead is nonzero. */
void x3_srsLoadEffectByKey(s32 effectNo, s32 waitForRead) {
    s8 *effectName;

    effectName = x3_srsEffectNameGet(effectNo);
    x3_srsStartEffectLoad((char *)effectName, waitForRead);
}

s32 x3_srsGetEffectLoadState(s32 effectNo);

/* Returns the loaded state of the fixed-buffer record of the effect that srsParseEffectFileName names. */
s32 x3_srsGetEffectLoadStateByName(s8 *effectName) {
    return x3_srsGetEffectLoadState(x3_srsParseEffectFileName(effectName));
}

/* Returns the loaded state of the fixed-buffer record of one effect, 0 when neither record holds it. */
s32 x3_srsGetEffectLoadState(s32 effectNo) {
    if (effectNo > 0) {
        if (gSrsFixedFileRecords[0].effectKey == effectNo) {
            return gSrsFixedFileRecords[0].loadedState;
        }
        if (gSrsFixedFileRecords[1].effectKey == effectNo) {
            return gSrsFixedFileRecords[1].loadedState;
        }
    }
    return 0;
}

/* Clears one 40-byte fixed-buffer record of gSrsFixedFileRecords. */
void x3_srsFixedRecordClear(s32 recordNumber) {
    gSrsFixedFileRecords[recordNumber].effectKey = 0;
    gSrsFixedFileRecords[recordNumber].name[0] = 0;
    gSrsFixedFileRecords[recordNumber].fileSize = 0;
    gSrsFixedFileRecords[recordNumber].inUse = 0;
}

/* Releases or counts the files of the two fixed-buffer lists (svResourceTypeLists 2 and 3) for effectKey (-1 means
 * all); a shouldRelease of 1 releases them. */
s32 x3_srsReleaseFixedFiles(s32 effectKey, s32 shouldRelease) {
    s32 recordNumber;
    if (effectKey < 0) {
        s32 summedTypeEntries = 0;
        for (recordNumber = 0; recordNumber < 2; recordNumber++) {
            if (x3_svResourceTypeLists[recordNumber + 2].file != 0) {
                if (x3_svResourceTypeLists[recordNumber + 2].userCount != 0) {
                    if (shouldRelease == 1) {
                        x3_sefReleaseOwnerEffects(effectKey);
                        x3_svImageListRelease(recordNumber + 2);
                        x3_srsFixedRecordClear(recordNumber);
                    } else {
                        summedTypeEntries += x3_svResourceTypeLists[recordNumber + 2].userCount;
                    }
                } else {
                    x3_svImageListRelease(recordNumber + 2);
                    x3_srsFixedRecordClear(recordNumber);
                }
            }
        }
        return summedTypeEntries;
    } else {
        for (recordNumber = 0; recordNumber < 2; recordNumber++) {
            if (x3_svResourceTypeLists[recordNumber + 2].effectKey == effectKey) {
                if (x3_svResourceTypeLists[recordNumber + 2].userCount != 0) {
                    if (shouldRelease == 1) {
                        x3_sefReleaseOwnerEffects(effectKey);
                        x3_svImageListRelease(recordNumber + 2);
                        x3_srsFixedRecordClear(recordNumber);
                        break;
                    }
                    return x3_svResourceTypeLists[recordNumber + 2].userCount;
                }
                x3_svImageListRelease(recordNumber + 2);
                x3_srsFixedRecordClear(recordNumber);
                break;
            }
        }
        return 0;
    }
}

s32 x3_srsReleaseFixedFiles(s32, s32);

/* Releases (value 1) or counts the fixed-buffer files of the effect named by name, or of all of them when name
 * is null (srsReleaseFixedFiles). */
void x3_srsReleaseFixedFileByName(s8 *name, s32 effectFlagValue) {
    s32 effectIndex;

    effectIndex = -1;
    if (name != 0) {
        effectIndex = x3_srsParseEffectFileName(name);
    }
    x3_srsReleaseFixedFiles(effectIndex, effectFlagValue);
}

/* Registers an already loaded effect file in a free svResourceTypeLists slot from 4 to 43 (an earlier file with the
 * same key is released first); 1 when it is loaded or queued, 0 otherwise. */
s32 x3_srsStartResourceLoad(void *resourceHandle, s32 argument) {
    SvFileRequest loadedFile;
    char *assetName;
    s32 effectKey;
    s32 typeListNumber;

    if (resourceHandle != 0) {
        assetName = x3_srsFileBufferName((char *)resourceHandle);
        if (assetName != 0) {
            effectKey = x3_srsParseEffectFileName(assetName);
            for (typeListNumber = 0; typeListNumber < 40; typeListNumber++) {
                if (x3_svResourceTypeLists[typeListNumber + 4].file != 0 &&
                    x3_svResourceTypeLists[typeListNumber + 4].effectKey == effectKey) {
                    if (x3_svResourceTypeLists[typeListNumber + 4].file == resourceHandle) {
                        return 1;
                    }
                    x3_svImageListRelease(typeListNumber + 4);
                    break;
                }
            }
            for (typeListNumber = 0; typeListNumber < 40; typeListNumber++) {
                if (x3_svResourceTypeLists[typeListNumber + 4].file == 0) {
                    loadedFile.data = resourceHandle;
                    loadedFile.name = assetName;
                    loadedFile.size = effectKey;
                    loadedFile.kind = argument;
                    x3_svRegisterResourceFile(typeListNumber + 4, &loadedFile);
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* Registers the loaded file and returns the result of srsStartResourceLoad; unused_arg1 is ignored. */
s32 x3_srsRegisterFileResult(void *effectHandleIndex, s32 unused_arg1, s32 effectHandleValue) {
    return x3_srsStartResourceLoad(effectHandleIndex, effectHandleValue);
}

/* Registers the loaded file like srsRegisterFileResult and discards the result; unused_arg1 is ignored. */
void x3_srsRegisterFile(void *effectHandleIndex, s32 unused_arg1, s32 effectHandleValue) {
    x3_srsStartResourceLoad(effectHandleIndex, effectHandleValue);
}

/* Releases or counts the svResourceTypeLists slots 4 to 43 whose effect key (pendingCount) matches effectKey (-1 means
 * all). */
s32 x3_srsReleaseEffectRecordsByKey(s32 effectKey, s32 shouldRelease) {
    s32 typeListNumber;
    if (effectKey < 0) {
        s32 summedTypeEntries = 0;
        for (typeListNumber = 0; typeListNumber < 40; typeListNumber++) {
            if (x3_svResourceTypeLists[typeListNumber + 4].file != 0) {
                if (x3_svResourceTypeLists[typeListNumber + 4].userCount != 0) {
                    if (shouldRelease == 1) {
                        x3_sefReleaseOwnerEffects(effectKey);
                        x3_svImageListRelease(typeListNumber + 4);
                    } else {
                        summedTypeEntries += x3_svResourceTypeLists[typeListNumber + 4].userCount;
                    }
                } else {
                    x3_svImageListRelease(typeListNumber + 4);
                }
            }
        }
        return summedTypeEntries;
    } else {
        s32 idIsKindThree = ((effectKey >> 28) & 3) == 3;
        s32 summedTypeEntries = 0;
        s32 recordMatches = 0;
        for (typeListNumber = 0; typeListNumber < 40; typeListNumber++) {
            if (((x3_svResourceTypeLists[typeListNumber + 4].effectKey >> 28) & 3) == 3 && !idIsKindThree) {
                if (x3_svFindEffectEntryByStem(typeListNumber + 4, effectKey, 0)) {
                    recordMatches = 1;
                }
            } else {
                if (x3_svResourceTypeLists[typeListNumber + 4].effectKey == effectKey) {
                    recordMatches = 1;
                }
            }
            if (recordMatches) {
                if (x3_svResourceTypeLists[typeListNumber + 4].userCount != 0) {
                    if (shouldRelease == 1) {
                        x3_sefReleaseOwnerEffects(effectKey);
                        x3_svImageListRelease(typeListNumber + 4);
                        if (!idIsKindThree) {
                            return summedTypeEntries;
                        }
                    } else {
                        if (!idIsKindThree) {
                            return x3_svResourceTypeLists[typeListNumber + 4].userCount;
                        }
                        summedTypeEntries += x3_svResourceTypeLists[typeListNumber + 4].userCount;
                    }
                } else {
                    x3_svImageListRelease(typeListNumber + 4);
                    if (!idIsKindThree) {
                        return summedTypeEntries;
                    }
                }
            }
            recordMatches = 0;
        }
        return summedTypeEntries;
    }
}

s32 x3_srsReleaseEffectRecordsByKey(s32, s32);

/* Releases (value 1) or counts the effect records of the effect named by name, or of all of them when name
 * is null (srsReleaseEffectRecordsByKey with key -1). */
void x3_srsReleaseFileByName(s8 *name, s32 effectFlagValue) {
    s32 effectIndex;

    effectIndex = -1;
    if (name != 0) {
        effectIndex = x3_srsParseEffectFileName(name);
    }
    x3_srsReleaseEffectRecordsByKey(effectIndex, effectFlagValue);
}

/* Releases or counts the svResourceTypeLists slots 4 to 43 for resourceHandle (0 means all). */
s32 x3_srsReleaseEffectRecordsByResource(const void *resourceHandle, s32 shouldRelease) {
    s32 typeListNumber;
    if (resourceHandle == 0) {
        s32 summedTypeEntries = 0;
        for (typeListNumber = 0; typeListNumber < 40; typeListNumber++) {
            if (x3_svResourceTypeLists[typeListNumber + 4].file != 0) {
                if (x3_svResourceTypeLists[typeListNumber + 4].userCount != 0) {
                    if (shouldRelease == 1) {
                        x3_sefReleaseOwnerEffects(x3_svResourceTypeLists[typeListNumber + 4].effectKey);
                        x3_svImageListRelease(typeListNumber + 4);
                    } else {
                        summedTypeEntries += x3_svResourceTypeLists[typeListNumber + 4].userCount;
                    }
                } else {
                    x3_svImageListRelease(typeListNumber + 4);
                }
            }
        }
        return summedTypeEntries;
    } else {
        for (typeListNumber = 0; typeListNumber < 40; typeListNumber++) {
            if (x3_svResourceTypeLists[typeListNumber + 4].file == resourceHandle) {
                if (x3_svResourceTypeLists[typeListNumber + 4].userCount != 0) {
                    if (shouldRelease == 1) {
                        x3_sefReleaseOwnerEffects(x3_svResourceTypeLists[typeListNumber + 4].effectKey);
                        x3_svImageListRelease(typeListNumber + 4);
                        break;
                    }
                    return x3_svResourceTypeLists[typeListNumber + 4].userCount;
                }
                x3_svImageListRelease(typeListNumber + 4);
                break;
            }
        }
        return 0;
    }
}

char *x3_srsEffectKindPrefix[4] = {"pe", "ce", "ee", "ef"};

char x3_xglDebFileNameBuffer[256] = {0};

const signed char x3_gSrsEffectFileExtension[4] = "esp";

/* The buffer of the last read of command channel 0 and 1, 0 until their command is sent again. */
void *x3_gCdPrimaryCommandSent = 0;

void *x3_gCdSecondaryCommandSent = 0;

void x3_xcBlockClear(void *block);
void x3_xglCdWaitControl(void);

/* Queues the primary and secondary CD read commands (completion: srsFixedReadComplete), each one only while its
 * gCd*CommandSent flag is 0, then waits with xglCdWaitControl. */
void x3_xglCdSetupControlRecords(void) {
    XcLoadCommand primaryRecord;
    XcLoadCommand secondaryRecord;

    if (x3_gCdPrimaryCommandSent == 0) {
        x3_xcBlockClear(&primaryRecord);
        primaryRecord.key = 0x04000001;
        primaryRecord.completionCallback = x3_srsFixedReadComplete;
        primaryRecord.channel = 0;
        primaryRecord.buffer = 0;
        primaryRecord.callbackParam = 0;
        x3_xcLoadToPool(&primaryRecord);
    }
    if (x3_gCdSecondaryCommandSent == 0) {
        x3_xcBlockClear(&secondaryRecord);
        secondaryRecord.key = 0x04000002;
        secondaryRecord.completionCallback = x3_srsFixedReadComplete;
        secondaryRecord.callbackParam = 1;
        secondaryRecord.channel = 0;
        secondaryRecord.buffer = 0;
        x3_xcLoadToPool(&secondaryRecord);
    }
    x3_xglCdWaitControl();
}


/* Resets the package list: releases the owner effects while gSrsPackageUserCount[0] is nonzero (it is the user
 * count of list 0, svResourceTypeLists[0].userCount, at 0x475628), releases type list 0
 * with svImageListRelease(0) and clears both CD command-sent flags. */
void x3_srsResetPackage(void) {
    if (x3_svResourceTypeLists[0].userCount != 0) {
        x3_sefReleaseOwnerEffects(-1);
    }
    x3_svImageListRelease(0);
    x3_gCdPrimaryCommandSent = 0;
    x3_gCdSecondaryCommandSent = 0;
}

/* Empty CD completion callback. */
void x3_xglCdEmptyCallback(void) {}
