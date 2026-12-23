#include "common.h"
#include "x3_original_defect.h"
#include "shared.h"
#include "main/sb_vm.h"
#include "main/battle_shared.h"
#include "main/control_entry.h"
#include "main/xgl_render.h"
#include "main/gs_packet_setup.h"
#include "main/sb_natives.h"
#include "x3_sb_ref.h"
#include "x3_script_hooks.h"
#include "x3_battle_tools.h"

/* One entry of an image's name table: the name (offset from the header) and its value. */
typedef struct SbNameEntry {
    int name_offset;
    int entryPc;
} SbNameEntry;

/* Thread records of sbThreadTable, and the per-thread areas sbInit clears. */
#define SB_THREAD_COUNT 32
/* Words of a thread's operand stack (0x200 bytes). */
#define SB_STACK_WORDS 0x80
/* Slots in a thread's slot table (sbThreadSlotFind and sbThreadSlotStore scan 8). */
#define SB_SLOT_COUNT 8
/* Messages in a thread's queue (sbQueueReset: first 0, last 0xF). */
#define SB_QUEUE_LAST 0xF
#define SB_IMAGE_LINKED 0x80000000
/* Same bit in a thread's status word: the thread is suspended (the battle suspends the place script). */
#define SB_THREAD_SUSPENDED 0x80000000

/* Image headers start with these magic words: "SB  " and "SBL ". */
#define SB_IMAGE_MAGIC 0x20204253
#define SBL_IMAGE_MAGIC 0x204C4253
/* Number of opcodes; the handler table of sbRunOpcode has this many entries. */
#define SB_OPCODE_COUNT 99
/* Slot keys that sbOpBinary requests for a zero divisor and sbSlotJumpUnhandledKey skips. */
#define SB_SLOT_KEY_ZERO_DIVIDE 1
#define SB_SLOT_KEY_SKIP_OPERATION 2

/* Where the machine cannot go on, the original spins forever with the game stopped. The port stops the same way but
 * keeps giving the rest of the program its frame (x3_xglSleep), so that the window still answers. */
static void sbStopForGood(void) {
    for (;;) {
        x3_xglSleep();
    }
}

void x3_sbFatal(SbThread *thread);
int x3_sbThreadEnqueue(struct SbImageHeader *key, int entryPc, SbMessage *message, SbThread *sender);
struct SbThread;
void x3_sbFatalReport(struct SbThread *thread, int pc);
extern SbThread sbThreadTable[SB_THREAD_COUNT];
/* The per-thread areas: operand stack, slot table and message queue of thread index. */
extern int x3_sbStacks[SB_THREAD_COUNT][SB_STACK_WORDS];
extern SbSlot x3_sbThreadSlotTables[SB_THREAD_COUNT][SB_SLOT_COUNT];
extern SbQueue x3_sbChains[SB_THREAD_COUNT];
int x3_sbIsSbImage(struct SbImageHeader *header);
/* The thread's slot with this key, or 0. */
SbSlot *x3_sbThreadSlotFind(SbThread *thread, int key);
int *x3_sbStackGet(int index);
SbSlot *x3_sbThreadSlotsGet(int index);
SbQueue *x3_sbQueueGet(int index);
SbThread *x3_sbFindThread(struct SbImageHeader *key, int entryPc);
int x3_sbQueuePush(SbThread *thread);
SbMessage *x3_sbQueueEntryGet(SbThread *thread, int index);
/* Takes the next index from the thread's cursor ring; -1 when it is empty. */
int x3_sbQueuePop(SbThread *thread);
int x3_sbQueueCountGet(SbThread *thread);
int x3_sbNameTableFind(struct SbImageHeader *image, const char *name);
SbMessage *x3_sbThreadDequeue(struct SbImageHeader *key, int entryPc);
int x3_sbImageLinkImports(struct SbImageHeader *image, struct SbImageHeader *library);
int *x3_sbImageCodeTableGet(struct SbImageHeader *image);
/*
 * Creates a thread on the first free record of sbThreadTable for this image and entry: the record
 * takes the image, the entry and the stack, tag, slot and queue of its index; returns 1, or 0 when all
 * records are in use. The record is stored in the first zero word of sbThreadRing, from word 0 (the head
 * of the free-slot list); when no word is free it is not stored.
 */
int x3_sbThreadStart(struct SbImageHeader *image, int entry);
int *x3_sbImageKeyedEntryFind(struct SbImageHeader *image, int key);
void *x3_sbImportSectionGet(struct SbImageHeader *image);
int x3_sbStackPop(SbThread *thread);
void x3_sbGlobalVariableSet(SbThread *thread, int index, int globalVarContents);
int x3_sbGlobalVariableGet(SbThread *thread, int index);
int x3_sbOpLength(unsigned char opcode, int count);
extern void x3_xglRenderClearFrame(void);
extern void x3_xglCullingSuspend(void);
extern void x3_xglCullingResume(void);
extern void x3_soundSlotStop(int slot);
extern void x3_soundSlotSetPause(int slot, int pause);
extern int x3_soundSlotSetVolume(int slot, int volume, int unk);
extern void x3_soundSlotSetDriverParam(int slot, int param);
extern void x3_soundDriverSetEnable(int enable, int unk);
extern void x3_battleMapStateReset(void);
extern void x3_seNoOpCallback(void);
extern void x3_roboBattleStateReset(void);
extern void x3_roboBattleStartup(void);
extern void x3_roboBattleMainLoop(void);
extern void x3_battleShutdown(void);
extern void x3_battleSceneInit(void);
extern int x3_formationPickEntry(void);
extern void x3_sceneStartSubsystem(void);
extern void x3_battleSceneTeardown(void);
extern void x3_battleCountersAddBattle(int mode);
extern void x3_battleSpoilsSpinWait(void);
extern int x3_battleResultRunOnce(int mode);
extern int x3_gSoftResetPressed;

/* Runs one whole battle for the request in gBattleRequest (flag 1: E.S. battle, else normal battle; flag 0x10 is passed
   on): resets render and sound state, sets up the battle, runs it unless a soft reset was pressed, and returns when it
   is over. Not a soft reset. */
void x3_battleRequestRun(void) {
    int battleKind;
    int stateBlockOptions;
    int battleFlags;

    x3_xglRenderClearFrame();
    x3_xglCullingSuspend();
    x3_soundSlotStop(1);
    x3_soundSlotSetPause(1, 0);
    x3_soundSlotSetVolume(1, 127, 0);
    x3_soundSlotSetDriverParam(1, 0);
    x3_battleMapStateReset();
    x3_seNoOpCallback();
    x3_gSoftResetPressed = 0;
    if (x3_gBattleRequest.battleFlags & 1) {
        x3_roboBattleStateReset();
        x3_roboBattleStartup();
        x3_roboBattleMainLoop();
        x3_battleShutdown();
        battleKind = 1;
    } else {
        x3_battleSceneInit();
        x3_formationPickEntry();
        /* PORT: the battle tools and the run report learn that a battle begins (its formation is picked). */
        x3_battle_tools_begin();
        x3_sceneStartSubsystem();
        /* PORT: the battle's scene loop is over, its advance status is final. */
        x3_battle_tools_end();
        x3_battleSceneTeardown();
        battleKind = 0;
    }
    x3_battleCountersAddBattle(battleKind);
    x3_soundSlotStop(1);
    x3_soundDriverSetEnable(0, 0);
    x3_soundSlotSetDriverParam(1, 1);
    x3_battleSpoilsSpinWait();
    x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_ROBO_SCENE] = 0;
    battleFlags = x3_gBattleRequest.battleFlags;
    stateBlockOptions = 0;
    if (battleFlags & 1) {
        stateBlockOptions = 1;
    }
    if (battleFlags & 0x10) {
        stateBlockOptions |= 4;
    }
    if (x3_gSoftResetPressed == 0) {
        x3_battleResultRunOnce(stateBlockOptions);
    }
    x3_xglCullingResume();
}

typedef int s32;

extern unsigned char x3_sbBaseBlockStorage[];

/* Address of the E.S. move script buffer (sbBaseBlockStorage; the file bat\robo_mvs.bin is read into it). */
u8 *x3_moveScriptBufferGet(void) {
    return x3_sbBaseBlockStorage;
}

extern SbThread x3_gSbThreadTable[32];
void x3_sbNativeTablesReset(void);
extern SbThread *x3_sbThreadRing[32];
static s32 sbVmStateWord;
extern unsigned char x3_sbThreadTagBytes[SB_THREAD_COUNT * SB_STACK_WORDS + 1];

/* Clears the VM tables: the state word, every thread record, the ring, the operand stacks, tags, slots and queues. */
void x3_sbClearVmTables(void) {
    int threadIndex;

    sbVmStateWord = 0;
    for (threadIndex = SB_THREAD_COUNT - 1; threadIndex >= 0; threadIndex--) {
        x3_gSbThreadTable[threadIndex].image = 0;
    }
    memset(x3_sbThreadRing, 0, sizeof(x3_sbThreadRing));
    memset(x3_sbStacks, 0, sizeof(x3_sbStacks));
    memset(x3_sbThreadTagBytes, 0, sizeof(x3_sbThreadTagBytes));
    memset(x3_sbThreadSlotTables, 0, sizeof(x3_sbThreadSlotTables));
    memset(x3_sbChains, 0, sizeof(x3_sbChains));
    x3_sbNativeTablesReset();
    x3_sb_ref_reset();
}

static int sbNativeMethodCount;

static int sbNativeOwnerCount;

#define SB_NATIVE_HASH_SIZE 2048
static int sbNativeHashIds[SB_NATIVE_HASH_SIZE];
static int sbNativeHashBuilt;

static u32 sbNativeNameHash(const char *ownerName, const char *methodName) {
    u32 h = 2166136261u;
    const unsigned char *p;

    for (p = (const unsigned char *)ownerName; *p != 0; p++) {
        h = (h ^ *p) * 16777619u;
    }
    h = (h ^ 0xFFu) * 16777619u;
    for (p = (const unsigned char *)methodName; *p != 0; p++) {
        h = (h ^ *p) * 16777619u;
    }
    return h;
}

static void sbNativeHashRebuild(void) {
    int i;
    int owner;
    int method;
    u32 mask = SB_NATIVE_HASH_SIZE - 1;

    for (i = 0; i < SB_NATIVE_HASH_SIZE; i++) {
        sbNativeHashIds[i] = -1;
    }
    for (owner = 0; owner < sbNativeOwnerCount; owner++) {
        const char *oName = x3_sbNativeOwners[owner].name;
        for (method = 0; method < x3_sbNativeOwners[owner].count; method++) {
            const char *mName = x3_sbNativeOwners[owner].methods[method].name;
            u32 h = sbNativeNameHash(oName, mName) & mask;
            int id = (owner << 16) + method;

            while (sbNativeHashIds[h] >= 0) {
                int existing = sbNativeHashIds[h];
                int eo = existing >> 16;
                int em = existing & 0xFFFF;
                if (strcmp(oName, x3_sbNativeOwners[eo].name) == 0 &&
                    strcmp(mName, x3_sbNativeOwners[eo].methods[em].name) == 0) {
                    goto skip_dup;
                }
                h = (h + 1) & mask;
            }
            sbNativeHashIds[h] = id;
        skip_dup:;
        }
    }
    sbNativeHashBuilt = 1;
}

/* Empties the native method table and the owner table (sbNativeOwnerAdd appends to both). */
void x3_sbNativeTablesReset(void) {
    sbNativeMethodCount = 0;
    sbNativeOwnerCount = 0;
    sbNativeHashBuilt = 0;
}

/* Address of the image's code table (the header's +0x08 offset), or 0 when the image has none. */
int *x3_sbImageCodeTableGet(struct SbImageHeader *image) {
    int imageOffset;

    imageOffset = image->codeTableOffset;
    if (imageOffset == 0) {
        return 0;
    }
    return (int *)((u8 *)image + imageOffset);
}

/* A table offset in an image header is a byte offset from the header itself (read at runtime). */
#define BYTE_OFFSET(headerBase, tableOffset) ((u8 *)(headerBase) + (tableOffset))

unsigned char *x3_sbGlobalSection(struct SbImageHeader *image);

/* Address of the image's global section (the header's +0x0C offset), or 0 when there is none. */
unsigned char *x3_sbGlobalSection(struct SbImageHeader *image) {
    int imageOffset;

    imageOffset = image->globalSection;
    if (imageOffset == 0) {
        return 0;
    }
    return BYTE_OFFSET(image, imageOffset);
}

/* Address of the image's string table (the header's +0x10 word, read by vmStringGet), or 0 when there is none. */
void *x3_sbStringTableGet(struct SbImageHeader *image) {
    int imageOffset;

    imageOffset = image->stringTable;
    if (imageOffset == 0) {
        return 0;
    }
    return BYTE_OFFSET(image, imageOffset);
}

int *x3_sbNameTable(struct SbImageHeader *image);

int *x3_sbNameTable(struct SbImageHeader *image) {
    int imageOffset;

    imageOffset = image->name_table;
    if (imageOffset == 0) {
        return 0;
    }
    return (int *)BYTE_OFFSET(image, imageOffset);
}

/* Address of the image's import section (its offset sits in the header's +0x18 word), or 0 when there is none. Not the
   attached library image, whose reference number is the word at +0x20. */
void *x3_sbImportSectionGet(struct SbImageHeader *image) {
    int libraryOffset;

    libraryOffset = image->importSection;
    if (libraryOffset == 0) {
        return 0;
    }
    return (char *)image + libraryOffset;
}

/* Finds the keyed entry with this key in the image's keyed table. Each entry is a key word, a byte size word and
 * size bytes of data; a zero key ends the table. Returns 0 when there is none. */
int *x3_sbImageKeyedEntryFind(struct SbImageHeader *image, int key) {
    int *keyedEntry;

    if (image->keyed_table == 0) {
        return 0;
    }
    keyedEntry = (int *)((u8 *)image + image->keyed_table);
    while (keyedEntry[0] != 0) {
        if (keyedEntry[0] == key) {
            return keyedEntry;
        }
        keyedEntry = (int *)((u8 *)keyedEntry + keyedEntry[1] + 8);
    }
    return 0;
}

void x3_sbThreadRingRebuild(void);
int x3_sbRunThread(SbThread *thread);
int x3_sbSlotJump(SbThread *thread);
int x3_sbRunOpcode(SbThread *thread);
int x3_sbCodeReadUnsigned(SbThread *thread, int codePosition, int readWidth);

/* Rebuilds the thread ring, then runs every ring thread that has an image and is not suspended. */
void x3_sbRunThreads(void) {
    int threadIndex;
    SbThread *thread;

    x3_sbThreadRingRebuild();
    /* Debugger hook: where the pass starts (0, or the ring place a stop inside the last pass left); -1 while the
     * machine is held, which runs no thread. */
    for (threadIndex = x3_script_hook_pass(); threadIndex >= 0 && threadIndex < SB_THREAD_COUNT; threadIndex++) {
        thread = x3_sbThreadRing[threadIndex];
        if ((thread != 0) && (thread->image != 0) && !(thread->status & SB_THREAD_SUSPENDED)) {
            /* The debugger stopped the thread before an instruction: the pass ends here and goes on from this
             * thread when the machine is resumed. */
            if (x3_sbRunThread(thread) != 0) {
                break;
            }
        }
    }
}

/* Rebuilds sbThreadRing from the thread records that have an image, in table order. */
void x3_sbThreadRingRebuild(void) {
    int ringCount;
    int threadIndex;

    ringCount = 0;
    memset(x3_sbThreadRing, 0, sizeof(x3_sbThreadRing));
    for (threadIndex = 0; threadIndex < SB_THREAD_COUNT; threadIndex++) {
        if (x3_gSbThreadTable[threadIndex].image != 0) {
            x3_sbThreadRing[ringCount++] = &x3_gSbThreadTable[threadIndex];
        }
    }
}

/* Runs one thread: fatal past its code limit, takes its pending slot jump, and runs opcodes until one returns nonzero.
 * Returns 1 when the debugger stopped it before an instruction. */
int x3_sbRunThread(SbThread *thread) {
    s32 codeLimit;

    codeLimit = x3_sbImageCodeTableGet(thread->image)[2];
    do {
        if (codeLimit < thread->pc) {
            x3_sbFatal(thread);
        }
        x3_sbSlotJump(thread);
        /* Debugger hook: before the instruction at pc; nonzero holds the machine with it not yet run. */
        if (x3_script_hook_step(thread) != 0) {
            return 1;
        }
    } while (x3_sbRunOpcode(thread) == 0);
    return 0;
}

/* sbStartImage: starts the image at its code entry; an image that is not an SB image stops the machine for good. */
void x3_sbStartImage(struct SbImageHeader *image) {
    if (!x3_sbIsSbImage(image)) {
        /* A3: sbStartImage stops for good where the original spins in an empty loop (the image is not an
         * SB image (a place without its script, or a damaged one)). */
        sbStopForGood();
    }
    x3_sbThreadStart(image, x3_sbImageCodeTableGet(image)[1]);
    do {
        x3_sbImageKeyedEntryFind(image, 1);
    } while (0);
}

/* Slot table of thread index (a sbThreadSlotTables row). */
SbSlot *x3_sbThreadSlotsGet(int threadIndex) {
    return x3_sbThreadSlotTables[threadIndex];
}

/* The thread's slot with this key, or 0. */
SbSlot *x3_sbThreadSlotFind(SbThread *thread, int key) {
    SbSlot *candidate = thread->slots;
    int i;

    for (i = 0; i < SB_SLOT_COUNT; i++, candidate++) {
        if (candidate->key == key) {
            return candidate;
        }
    }
    return 0;
}

/* Copies entry into the slot with its key, else into the first free slot;
 * returns 0 when the table is full. */
int x3_sbThreadSlotStore(SbThread *thread, SbSlot *incomingSlot) {
    SbSlot *matchingSlot = x3_sbThreadSlotFind(thread, incomingSlot->key);
    SbSlot *threadSlots;
    int i;

    if (matchingSlot == 0) {
        threadSlots = thread->slots;
        for (i = 0; i < SB_SLOT_COUNT; i++) {
            if (threadSlots[i].key == 0) {
                matchingSlot = &threadSlots[i];
                break;
            }
        }
    }
    if (matchingSlot != 0) {
        *matchingSlot = *incomingSlot;
        return 1;
    }
    return 0;
}

/* Frees the slot with this key; returns 0 when there is none. */
int x3_sbThreadSlotRemove(SbThread *thread, int key) {
    SbSlot *matchedSlot = x3_sbThreadSlotFind(thread, key);

    if (matchedSlot == 0) {
        return 0;
    }
    matchedSlot->key = 0;
    return 1;
}

/* Requests a slot jump: stores key and the current pc as the jump position. */
void x3_sbSlotJumpRequest(SbThread *thread, int key) {
    /* Debugger hook: the jump requests show in the debugger (key 1: a division by zero, key 2: too few arguments). */
    x3_script_hook_jump_request(thread, key);
    thread->jumpKey = key;
    thread->jumpPosition = thread->pc;
}

void x3_sbSlotJumpUnhandledKey(SbThread *thread);

/* Runs the thread's pending slot jump (jumpKey at jumpPosition): an unknown key is
 * fatal; a position inside the slot's range jumps to its target. */
int x3_sbSlotJump(SbThread *thread) {
    int key;
    SbSlot *jumpSlot;
    int position;

    key = thread->jumpKey;
    if (key == 0) {
        return 0;
    }
    jumpSlot = x3_sbThreadSlotFind(thread, key);
    if (jumpSlot == 0) {
        thread->pc = thread->jumpPosition;
        if (key < 3) {
            x3_sbSlotJumpUnhandledKey(thread);
        }
        x3_sbFatal(thread);
        return 1;
    }
    position = thread->jumpPosition;
    thread->jumpKey = 0;
    thread->jumpPosition = 0;
    if (position >= jumpSlot->low) {
        if (jumpSlot->high >= position) {
            thread->pc = jumpSlot->target;
            return 1;
        }
    }
    return 0;
}

/* Called for the reserved jump keys 1 and 2 when no slot has the key: it has no effect (its reads are unused) and the
   caller then reaches sbFatal. */
void x3_sbSlotJumpUnhandledKey(SbThread *thread) {
    unsigned char opcode;
    int length;

    if (thread->jumpKey == SB_SLOT_KEY_ZERO_DIVIDE) {
        return;
    }
    if (thread->jumpKey == SB_SLOT_KEY_SKIP_OPERATION) {
        opcode = x3_sbCodeReadUnsigned(thread, thread->jumpPosition, 1);
        length = x3_sbOpLength(opcode, 0);
        x3_sbCodeReadUnsigned(thread, thread->jumpPosition + 1, length - 1);
        x3_sbImportSectionGet(thread->image);
        x3_sbImportSectionGet(thread->image);
    }
}

/* Exit of every fatal VM error (stack overflow, bad opcode, unknown slot key, ...): reports the thread, then stops the
 * machine for good. */
void x3_sbFatal(SbThread *thread) {
    x3_sbFatalReport(thread, thread->pc);
    /* Debugger hook: the debugger shows the thread that stopped the machine. */
    x3_script_hook_fatal(thread);
    /* A3: sbFatal stops for good where the original spins in an empty loop (a script broke a rule of the
     * machine). */
    sbStopForGood();
}

extern SbNativeMethod x3_sbNativeMethodTable[];

/*
 * Registers a native owner: appends its methods (a table ending with a null name) to sbNativeMethodTable and
 * the owner to sbNativeOwners. Returns 0 when there are 128 owners or 1024 methods already.
 */
int x3_sbNativeOwnerAdd(const char *name, SbNativeMethod *methods) {
    int methodCount;

    if (sbNativeOwnerCount >= 128) {
        return 0;
    }
    x3_sbNativeOwners[sbNativeOwnerCount].name = name;
    x3_sbNativeOwners[sbNativeOwnerCount].methods = &x3_sbNativeMethodTable[sbNativeMethodCount];
    for (methodCount = 0; methods[methodCount].name != 0; methodCount++) {
        if (sbNativeMethodCount >= 1024) {
            return 0;
        }
        x3_sbNativeMethodTable[sbNativeMethodCount] = methods[methodCount];
        sbNativeMethodCount++;
    }
    x3_sbNativeOwners[sbNativeOwnerCount].count = methodCount;
    sbNativeOwnerCount = sbNativeOwnerCount + 1;
    sbNativeHashBuilt = 0;
    return 1;
}

/* 1 when the header carries the SB image magic, 0 for a null or other header. */
int x3_sbIsSbImage(struct SbImageHeader *image) {
    if (image == 0) {
        return 0;
    }
    return image->magic == SB_IMAGE_MAGIC;
}

/* 1 when the header carries the SBL image magic, 0 for a null or other header. */
int x3_sbIsSblImage(struct SbImageHeader *image) {
    if (image == 0) {
        return 0;
    }
    return image->magic == SBL_IMAGE_MAGIC;
}

/*
 * Links the library image into image (sbLinkImage) and makes it the image's key table. Returns 0 when linking
 * fails; hangs on a library that is not an SBL image.
 */
int x3_sbLibraryLink(struct SbImageHeader *image, struct SbImageHeader *library) {
    if (x3_sbImageLinkImports(image, library) == 0) {
        return 0;
    }
    if (!x3_sbIsSblImage(library)) {
        /* A3: sbLibraryLink stops for good where the original spins in an empty loop (the library image
         * is not an SBL image (a place without its language file)). */
        sbStopForGood();
    }
    image->library = x3_sb_ref(library);
    return 1;
}

int x3_sbIsSbImage(struct SbImageHeader *image);
int x3_sbFindNative(const char *ownerName, const char *methodName);
s32 x3_sbStateWordGet(void);

struct SbImportSection {
    int imports_offset;
    int import_count;
};

/* Number of imports of the image: the count word of its import section. */
static inline int sbImportCountGet(struct SbImageHeader *image) {
    return ((struct SbImportSection *)x3_sbImportSectionGet(image))->import_count;
}

/* The import word table of the image's import section. */
static inline int *sbImportsGet(struct SbImageHeader *image) {
    return (int *)((char *)x3_sbImportSectionGet(image) +
                   ((struct SbImportSection *)x3_sbImportSectionGet(image))->imports_offset);
}

/*
 * Resolves each import of the image to a native id, stored in place of the import word: the high half of the
 * word is the owner name offset, the low half the method name offset. An unknown native is kept as -1 when
 * the state word has bit 0; otherwise the link fails. Hangs on an image that is not an SB image. The library
 * parameter is unused.
 */
int x3_sbImageLinkImports(struct SbImageHeader *image, struct SbImageHeader *library) {
    int importCount;
    int *imports;
    char *names;
    int importIndex;
    int importWord;
    int nativeId;

    if (x3_sbIsSbImage(image) == 0) {
        /* A3: sbImageLinkImports stops for good where the original spins in an empty loop (the image is
         * not an SB image (a place without its script, or a damaged one)). */
        sbStopForGood();
    }
    if (image->flags < 0) {
        return 1;
    }
    image->flags = image->flags | SB_IMAGE_LINKED;
    importCount = sbImportCountGet(image);
    imports = sbImportsGet(image);
    names = (char *)(imports + importCount);
    for (importIndex = 0; importIndex < importCount; importIndex++) {
        importWord = imports[importIndex];
        nativeId = x3_sbFindNative(names + (importWord >> 16), names + (importWord & 0xFFFF));
        if (nativeId < 0) {
            /* Detector hook: an import that no native table has. */
            x3_script_hook_native_missing(names + (importWord >> 16), names + (importWord & 0xFFFF));
            if (x3_sbStateWordGet() & 1) {
                nativeId = -1;
            } else {
                return 0;
            }
        }
        imports[importIndex] = nativeId;
    }
    return 1;
}


/* Native id of a method: owner index in the high half, method index in the low half; -1 when the owner or the method is
 * not registered. */
int x3_sbFindNative(const char *ownerName, const char *methodName) {
    u32 mask = SB_NATIVE_HASH_SIZE - 1;
    u32 h;

    if (sbNativeOwnerCount <= 0) {
        return -1;
    }
    if (!sbNativeHashBuilt) {
        sbNativeHashRebuild();
    }
    h = sbNativeNameHash(ownerName, methodName) & mask;
    while (sbNativeHashIds[h] >= 0) {
        int id = sbNativeHashIds[h];
        int owner = id >> 16;
        int method = id & 0xFFFF;

        if (strcmp(ownerName, x3_sbNativeOwners[owner].name) == 0 &&
            strcmp(methodName, x3_sbNativeOwners[owner].methods[method].name) == 0) {
            return id;
        }
        h = (h + 1) & mask;
    }
    return -1;
}

/* The owner and the method name of a native id; 0 when the id names none (for the debugger). */
int x3_sbNativeName(int id, const char **owner, const char **method) {
    int ownerIndex;
    int methodIndex;

    ownerIndex = id >> 16;
    methodIndex = id & 0xFFFF;
    if (id < 0 || ownerIndex >= sbNativeOwnerCount || methodIndex >= x3_sbNativeOwners[ownerIndex].count) {
        return 0;
    }
    *owner = x3_sbNativeOwners[ownerIndex].name;
    *method = x3_sbNativeOwners[ownerIndex].methods[methodIndex].name;
    return 1;
}

/* The VM state word (sbVmStateWord). */
s32 x3_sbStateWordGet(void) {
    return sbVmStateWord;
}

/* Sets the bits of the VM state word (sbVmStateWord). */
void x3_sbVmStateBitsSet(s32 stateBits) {
    s32 *vmStateWord;

    vmStateWord = &sbVmStateWord;
    *vmStateWord |= stateBits;
}

/* Clears the bits of the VM state word (sbVmStateWord) that are set in clearMask. */
void x3_sbVmStateBitsClear(s32 clearMask) {
    s32 *vmStateWord;

    vmStateWord = &sbVmStateWord;
    *vmStateWord &= ~clearMask;
}

/* Address of the thread record table (gSbThreadTable). */
SbThread *x3_sbThreadTableGet(void) {
    return x3_gSbThreadTable;
}

extern SbThread x3_gSbThreadTable[SB_THREAD_COUNT];
extern SbThread *x3_sbThreadRing[SB_THREAD_COUNT];
unsigned char *x3_sbTagsGet(int index);
void x3_sbQueueReset(SbThread *thread);

/* Creates a thread on the first free record of sbThreadTable for this image and entry: the record
 * takes the image, the entry and the stack, tag, slot and queue of its index; returns 1, or 0 when all
 * records are in use. The record is stored in the first zero word of sbThreadRing, from word 0 (the head
 * of the free-slot list); when no word is free it is not stored. */
int x3_sbThreadStart(struct SbImageHeader *image, int entryPc) {
    SbThread *thread;
    int threadIndex;
    int threadRingIndex;

    for (threadIndex = 0; threadIndex < SB_THREAD_COUNT; threadIndex++) {
        if (x3_gSbThreadTable[threadIndex].image == 0) {
            thread = &x3_gSbThreadTable[threadIndex];
            for (threadRingIndex = 0; threadRingIndex < SB_THREAD_COUNT; threadRingIndex++) {
                if (x3_sbThreadRing[threadRingIndex] == 0) {
                    x3_sbThreadRing[threadRingIndex] = thread;
                    break;
                }
            }
            memset(thread->wait, 0, 16);
            thread->pc = entryPc;
            thread->frame = 3;
            thread->image = image;
            thread->entryPc = entryPc;
            thread->sp = 0;
            thread->jumpKey = 0;
            thread->jumpPosition = 0;
            thread->stack = x3_sbStackGet(threadIndex);
            thread->tags = x3_sbTagsGet(threadIndex);
            thread->stackLimit = SB_STACK_WORDS;
            thread->slots = x3_sbThreadSlotsGet(threadIndex);
            thread->queue = x3_sbQueueGet(threadIndex);
            memset(thread->slots, 0, SB_SLOT_COUNT * sizeof(SbSlot));
            x3_sbQueueReset(thread);
            thread->status = 0;
            /* Debugger hook: a new thread record. */
            x3_script_hook_thread_start(thread, threadIndex);
            return 1;
        }
    }
    return 0;
}

/* The thread record whose image and entry pc match, or 0. */
SbThread *x3_sbFindThread(struct SbImageHeader *key, int entryPc) {
    int threadIndex;

    for (threadIndex = 0; threadIndex < SB_THREAD_COUNT; threadIndex++) {
        if (x3_gSbThreadTable[threadIndex].image == key && x3_gSbThreadTable[threadIndex].entryPc == entryPc) {
            return &x3_gSbThreadTable[threadIndex];
        }
    }
    return 0;
}

/* Frees the thread record (key, entryPc) by clearing its image; 0 when there is none. */
int x3_sbThreadRelease(struct SbImageHeader *key, int entryPc) {
    SbThread *thread = x3_sbFindThread(key, entryPc);

    if (thread == 0) {
        return 0;
    }
    /* Debugger hook: the record is about to be freed. */
    x3_script_hook_thread_end(thread);
    thread->image = 0;
    return 1;
}

/* Queues a copy of message on the thread (key, entryPc), recording the sender's entry pc (-1 without a sender); 0 when
 * there is no thread or its queue is full. */
int x3_sbThreadEnqueue(struct SbImageHeader *key, int entryPc, SbMessage *message, SbThread *sender) {
    SbThread *thread;
    SbMessage *queuedMessage;
    int messageIndex;

    thread = x3_sbFindThread(key, entryPc);
    if (thread == 0) {
        return 0;
    }
    messageIndex = x3_sbQueuePush(thread);
    if (messageIndex == -1) {
        return 0;
    }
    queuedMessage = x3_sbQueueEntryGet(thread, messageIndex);
    *queuedMessage = *message;
    if (sender != 0) {
        queuedMessage->sender = sender->entryPc;
    } else {
        queuedMessage->sender = -1;
    }
    return 1;
}

/* Dequeue side of sbThreadEnqueue: returns the next message of the thread's queue, or 0 when there is none. */
SbMessage *x3_sbThreadDequeue(struct SbImageHeader *key, int entryPc) {
    SbThread *thread;
    int messageIndex;

    thread = x3_sbFindThread(key, entryPc);
    if (thread == 0) {
        return 0;
    }
    if (x3_sbQueueCountGet(thread) == 0) {
        return 0;
    }
    messageIndex = x3_sbQueuePop(thread);
    return x3_sbQueueEntryGet(thread, messageIndex);
}

/* Entry pc of the image's name table entry called name, or -1 when there is none. */
int x3_sbNameTableFind(struct SbImageHeader *image, const char *name) {
    SbNameEntry *nameEntries;
    char *nameBase;
    int nameCount;
    int nameIndex;

    nameIndex = 0;
    nameCount = x3_sbNameTable(image)[1];
    nameBase = (char *)x3_sbNameTable(image);
    nameBase = nameBase + x3_sbNameTable(image)[0];
    nameEntries = (SbNameEntry *)nameBase;
    for (; nameIndex < nameCount; nameIndex++) {
        if (strcmp(name, nameBase + nameEntries[nameIndex].name_offset) == 0) {
            return nameEntries[nameIndex].entryPc;
        }
    }
    return -1;
}

extern int gSbNameTableSlotWords[];

/* Name of the image's name table entry with this entry pc, or 0 when there is none. */
char *x3_sbNameTableNameOf(struct SbImageHeader *image, int entryPc) {
    SbNameEntry *nameEntries;
    char *nameBase;
    int nameCount;
    int nameIndex;

    nameCount = x3_sbNameTable(image)[1];
    nameBase = (char *)x3_sbNameTable(image);
    nameBase = nameBase + x3_sbNameTable(image)[0];
    nameEntries = (SbNameEntry *)nameBase;
    for (nameIndex = 0; nameIndex < nameCount; nameIndex++) {
        if (entryPc == nameEntries[nameIndex].entryPc) {
            return nameBase + nameEntries[nameIndex].name_offset;
        }
    }
    return 0;
}

/* Enqueues a thread at the entry the image's name table gives for name; 0 when
 * the name is not there. */
int x3_sbThreadEnqueueByName(struct SbImageHeader *image, const char *name, SbMessage *message) {
    int entryPc = x3_sbNameTableFind(image, name);

    if (entryPc == -1) {
        return 0;
    }
    return x3_sbThreadEnqueue(image, entryPc, message, 0);
}

/* Frees every thread record of the image. */
void x3_sbThreadsRelease(struct SbImageHeader *key) {
    int threadIndex;

    for (threadIndex = 0; threadIndex < SB_THREAD_COUNT; threadIndex++) {
        if (x3_gSbThreadTable[threadIndex].image == key) {
            x3_sbThreadRelease(key, x3_gSbThreadTable[threadIndex].entryPc);
        }
    }
}

/* Sets the suspended bit of the thread (key, entryPc); 0 when there is none. */
int x3_sbThreadSuspend(struct SbImageHeader *key, int entryPc) {
    SbThread *thread = x3_sbFindThread(key, entryPc);

    if (thread == 0) {
        return 0;
    }
    thread->status |= SB_THREAD_SUSPENDED;
    return 1;
}

/* Sets the suspended bit of every thread of the image. */
void x3_sbThreadsSuspend(struct SbImageHeader *key) {
    int threadIndex;

    for (threadIndex = 0; threadIndex < SB_THREAD_COUNT; threadIndex++) {
        if (x3_gSbThreadTable[threadIndex].image == key) {
            x3_sbThreadSuspend(key, x3_gSbThreadTable[threadIndex].entryPc);
        }
    }
}

/* Clears the suspended bit of the thread with this key and value; 0 when there is none. */
int x3_sbThreadResume(struct SbImageHeader *key, int entryPc) {
    SbThread *thread = x3_sbFindThread(key, entryPc);

    if (thread == 0) {
        return 0;
    }
    thread->status &= ~SB_THREAD_SUSPENDED;
    return 1;
}

/* Clears the suspended bit of every thread of the image. */
void x3_sbThreadsResume(struct SbImageHeader *key) {
    int threadIndex;

    for (threadIndex = 0; threadIndex < SB_THREAD_COUNT; threadIndex++) {
        if (x3_gSbThreadTable[threadIndex].image == key) {
            x3_sbThreadResume(key, x3_gSbThreadTable[threadIndex].entryPc);
        }
    }
}

/* The message queue (sbChains entry) of thread index. */
SbQueue *x3_sbQueueGet(int threadIndex) {
    return &x3_sbChains[threadIndex];
}

/* Empties the thread's queue: first index 0, last index SB_QUEUE_LAST. */
void x3_sbQueueReset(SbThread *thread) {
    SbQueue *queue;

    queue = thread->queue;
    queue->ringLastIndex = SB_QUEUE_LAST;
    queue->ringFirstIndex = 0;
    queue->tail = 0;
    queue->head = 0;
    queue->used = 0;
}

/* Pushes one index onto the thread's cursor ring; -1 when the ring is full. */
int x3_sbQueuePush(SbThread *thread) {
    SbQueue *queue;
    int nextTail;

    queue = thread->queue;
    if (!(queue->used < (queue->ringLastIndex - queue->ringFirstIndex) + 1)) {
        return -1;
    }
    queue->used = queue->used + 1;
    nextTail = queue->tail + 1;
    queue->tail = nextTail;
    if (queue->ringLastIndex < nextTail) {
        queue->tail = queue->ringFirstIndex;
    }
    return queue->tail;
}

/* Takes the next index from the thread's cursor ring; -1 when it is empty. */
int x3_sbQueuePop(SbThread *thread) {
    SbQueue *queue;
    int nextHead;

    queue = thread->queue;
    if (queue->used <= 0) {
        return -1;
    }
    nextHead = queue->head + 1;
    queue->used = queue->used - 1;
    queue->head = nextHead;
    if (queue->ringLastIndex < nextHead) {
        queue->head = queue->ringFirstIndex;
    }
    return queue->head;
}

/* Number of messages queued on the thread. */
int x3_sbQueueCountGet(SbThread *thread) {
    return thread->queue->used;
}

/* Address of the message at messageIndex in the thread's queue. */
SbMessage *x3_sbQueueEntryGet(SbThread *thread, int messageIndex) {
    return &thread->queue->messages[messageIndex];
}

/* Operand stack of thread index (a sbStacks row). */
int *x3_sbStackGet(int threadIndex) {
    return x3_sbStacks[threadIndex];
}

/* Tag bytes of thread index: 128 bytes per thread in sbThreadTagBytes. */
unsigned char *x3_sbTagsGet(int threadIndex) {
    return x3_sbThreadTagBytes + (threadIndex << 7);
}

void x3_sbStackPush(SbThread *thread, int stackValue, int tag);
int x3_sbCodeReadUnsigned(SbThread *thread, int index, int count);

/* The code byte at codePosition of the thread's image code stream. */
unsigned char x3_sbImageByteAt(SbThread *thread, int codePosition) {
    unsigned char *codeStream;

    codeStream = (unsigned char *)x3_sbImageCodeTableGet(thread->image);
    codeStream += *x3_sbImageCodeTableGet(thread->image);
    return codeStream[codePosition];
}

/*
 * Reads count code bytes, big-endian, from byte offset of the code stream: the code base is the code table
 * (sbImageCodeTableGet) plus the code offset stored in its first word.
 */
int x3_sbCodeReadUnsigned(SbThread *thread, int codePosition, int readWidth) {
    unsigned char *codeStream;
    int bigEndianValue;
    int i;

    codeStream = (unsigned char *)x3_sbImageCodeTableGet(thread->image) + *x3_sbImageCodeTableGet(thread->image);
    bigEndianValue = 0;
    if (readWidth > 0) {
        for (i = readWidth; i != 0; i--) {
            bigEndianValue <<= 8;
            bigEndianValue |= codeStream[codePosition++];
        }
    }
    return bigEndianValue;
}

/* Reads global variable globalVarId: the word at that index of the global section (its first word is the offset of the
 * values). */
int x3_sbGlobalVariableGet(SbThread *thread, int globalVarId) {
    int *globals;

    globals = (int *)(x3_sbGlobalSection(thread->image) + *(int *)x3_sbGlobalSection(thread->image));
    return globals[globalVarId];
}

/* Writes globalVarContents to global variable globalVarId (same layout as sbGlobalVariableGet). */
void x3_sbGlobalVariableSet(SbThread *thread, int globalVarId, int globalVarContents) {
    int *globals;

    globals = (int *)(x3_sbGlobalSection(thread->image) + *(int *)x3_sbGlobalSection(thread->image));
    globals[globalVarId] = globalVarContents;
}

/* Reads local variable localVarId of the thread's current frame. */
int x3_sbLocalVariableGet(SbThread *thread, int localVarId) {
    int *locals;

    locals = thread->stack + thread->frame;
    return locals[localVarId];
}

/* Writes localVarContents to local variable localVarId of the thread's current frame. */
void x3_sbLocalVariableSet(SbThread *thread, int localVarId, int localVarContents) {
    int *locals;

    locals = thread->stack + thread->frame;
    locals[localVarId] = localVarContents;
}

/* Pushes value on the operand stack with its tag byte: a full stack is fatal. */
void x3_sbStackPush(SbThread *thread, int stackValue, int tag) {
    if (thread->sp >= thread->stackLimit) {
        x3_sbFatal(thread);
    }
    thread->tags[thread->sp] = tag;
    thread->stack[thread->sp++] = stackValue;
}

/* Pops and returns the top operand word; fatal on an empty stack. */
int x3_sbStackPop(SbThread *thread) {
    int top;

    if (thread->sp <= 0) {
        x3_sbFatal(thread);
    }
    top = thread->sp - 1;
    thread->sp = top;
    return thread->stack[top];
}

extern signed char x3_sbOpLengthTable[];

/* Length of the instruction with this opcode: opcode 98 takes 8 bytes per operand word
 * plus 6; the others use the signed table entry at sbOpLengthTable. */
int x3_sbOpLength(unsigned char opcode, int operandCount) {
    if (opcode == 98) {
        return operandCount * 8 + 6;
    }
    return x3_sbOpLengthTable[opcode];
}

/* Opcode table: 99 handlers, then a null word. */
extern int (*x3_sbOpHandlers[])(SbThread *, int);
unsigned char x3_sbImageByteAt(SbThread *thread, int index);

/* One step of the VM: fetch the opcode at pc and run its handler. */
int x3_sbRunOpcode(SbThread *thread) {
    unsigned int opcode;
    int startPc;
    int opcodeOutcome;

    opcode = x3_sbImageByteAt(thread, thread->pc);
    if (opcode < SB_OPCODE_COUNT) {
        startPc = thread->pc;
        opcodeOutcome = x3_sbOpHandlers[opcode](thread, opcode);
        if (opcodeOutcome == 1) {
            thread->status = opcodeOutcome;
            thread->pc = startPc;
        } else {
            thread->status = 0;
        }
        if (opcodeOutcome == 2) {
            thread->pc = thread->entryPc;
        }
    } else {
        opcodeOutcome = 2;
        x3_sbFatal(thread);
    }
    return opcodeOutcome;
}

/* Skips the instruction: advances pc past its operands and pushes nothing. */
int x3_sbOpSkipInstruction(SbThread *thread, int opcode) {
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Negates the top operand word (tag 1), then advances pc past the operation. */
int x3_sbOpNegate(SbThread *thread, int opcode) {
    int poppedValue;

    poppedValue = x3_sbStackPop(thread);
    x3_sbStackPush(thread, -poppedValue, 1);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Binary operator opcode (operators 2 to 18): pops the right and the left operand, applies the
 * operator of the opcode and pushes the result. A division or remainder by zero requests the
 * zero-divide jump and pushes 0; an unknown operator is fatal. */
int x3_sbOpBinary(SbThread *thread, int opcode) {
    int binaryOp;
    int right;
    int left;
    int binaryResult;

    right = x3_sbStackPop(thread);
    left = x3_sbStackPop(thread);
    binaryOp = opcode & 0xff;
    switch (binaryOp) {
    case 2: binaryResult = right + left; break;
    case 3: binaryResult = left - right; break;
    case 4: binaryResult = left * right; break;
    case 5:
        if (right == 0) {
            binaryResult = 0;
            x3_sbSlotJumpRequest(thread, SB_SLOT_KEY_ZERO_DIVIDE);
            break;
        }
        binaryResult = left / right;
        break;
    case 6:
        if (right == 0) {
            binaryResult = 0;
            x3_sbSlotJumpRequest(thread, SB_SLOT_KEY_ZERO_DIVIDE);
            break;
        }
        binaryResult = left % right;
        break;
    case 7: binaryResult = left | right; break;
    case 8: binaryResult = left & right; break;
    case 9: binaryResult = left >> right; break;
    case 10: binaryResult = left << right; break;
    case 11: binaryResult = left == right; break;
    case 12: binaryResult = right < left; break;
    case 13: binaryResult = left < right; break;
    case 14: binaryResult = left >= right; break;
    case 15: binaryResult = left <= right; break;
    case 16: binaryResult = left != right; break;
    case 17: binaryResult = left != 0 || right != 0; break;
    case 18: binaryResult = left != 0 && right != 0; break;
    default:
        x3_sbFatal(thread);
        binaryResult = 0;
        break;
    }
    x3_sbStackPush(thread, binaryResult, 1);
    thread->pc += x3_sbOpLength(binaryOp, 0);
    return 0;
}

int x3_sbOpLength(unsigned char opcode, int operandCount);
int x3_sbCodeReadUnsigned(SbThread *thread, int codePosition, int readWidth);

/*
 * Pushes the immediate of opcodes 19 to 31: a 4-byte word (19), a sign-extended byte (20), a sign-extended
 * half word (21), -1 (22) or the small constant opcode - 23 (23 to 31). Then advances pc. Other opcodes are fatal.
 */
int x3_sbOpPushSmallConstant(SbThread *thread, int opcode) {
    unsigned char opcodeByte;
    int operandValue;

    opcodeByte = opcode & 0xff;
    switch (opcodeByte) {
    case 19: operandValue = x3_sbCodeReadUnsigned(thread, thread->pc + 1, 4); break;
    case 20:
        operandValue = x3_sbCodeReadUnsigned(thread, thread->pc + 1, 1);
        if (operandValue & 0x80) {
            operandValue |= 0xffffff00;
        }
        break;
    case 21:
        operandValue = x3_sbCodeReadUnsigned(thread, thread->pc + 1, 2);
        if (operandValue & 0x8000) {
            operandValue |= 0xffff0000;
        }
        break;
    case 22: operandValue = -1; break;
    case 23:
    case 24:
    case 25:
    case 26:
    case 27:
    case 28:
    case 29:
    case 30:
    case 31: operandValue = opcodeByte - 23; break;
    default:
        operandValue = 0;
        x3_sbFatal(thread);
        break;
    }
    x3_sbStackPush(thread, operandValue, 1);
    thread->pc += x3_sbOpLength(opcodeByte, 0);
    return 0;
}

/* Pushes a word operand: a count of one byte, or two for opcode 0x20; then advances pc past the operation. */
int x3_sbOpPushImmediate(SbThread *thread, int opcode) {
    int operandValue;

    operandValue = x3_sbCodeReadUnsigned(thread, thread->pc + 1, (opcode == 0x20) ? 2 : 1);
    x3_sbStackPush(thread, operandValue, 1);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Pushes the entry pc of the name table entry given by the operand (2 bytes for opcode 0x22), tag 4. */
int x3_sbOpPushNameEntryPc(SbThread *thread, int opcode) {
    int nameIndex;
    char *nameBase;
    int *nameTable;
    SbNameEntry *nameEntries;

    nameIndex = x3_sbCodeReadUnsigned(thread, thread->pc + 1, opcode == 0x22 ? 2 : 1);
    nameBase = (char *)x3_sbNameTable(thread->image);
    nameTable = x3_sbNameTable(thread->image);
    nameBase = nameBase + *nameTable;
    nameEntries = (SbNameEntry *)nameBase;
    x3_sbStackPush(thread, nameEntries[nameIndex].entryPc, 4);
    thread->pc = thread->pc + x3_sbOpLength(opcode, 0);
    return 0;
}

/* Pushes a null word (tag 0), then advances pc past the operation. */
int x3_sbOpPushNull(SbThread *thread, int opcode) {
    x3_sbStackPush(thread, 0, 0);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Pushes a string index (operand of 1 byte, or 2 for opcode 0x25) with tag 2; then advances pc. */
int x3_sbOpPushString(SbThread *thread, int opcode) {
    int operandValue;

    operandValue = x3_sbCodeReadUnsigned(thread, thread->pc + 1, (opcode == 0x25) ? 2 : 1);
    x3_sbStackPush(thread, operandValue, 2);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Pushes a plain operand (1 byte, or 2 for opcode 0x27) with tag 3; touches no global; then advances pc. */
int x3_sbOpPushUntypedOperand(SbThread *thread, int opcode) {
    int operandValue;

    operandValue = x3_sbCodeReadUnsigned(thread, thread->pc + 1, (opcode == 0x27) ? 2 : 1);
    x3_sbStackPush(thread, operandValue, 3);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

int x3_sbGlobalVariableGet(SbThread *thread, int globalVarId);

/*
 * Pushes a global variable: opcodes 41 to 45 read a 2-byte id, 46 to 50 a 1-byte id; the tag is 1 to 5 by
 * opcode. Then advances pc. Other opcodes are fatal.
 */
int x3_sbOpPushGlobalVariable(SbThread *thread, int opcode) {
    unsigned char opcodeByte;
    int operandSize;
    int tag;
    int globalVarId;
    int globalVarContents;

    opcodeByte = opcode & 0xff;
    switch (opcodeByte) {
    case 41:
        operandSize = 2;
        tag = 1;
        break;
    case 42:
        operandSize = 2;
        tag = 2;
        break;
    case 43:
        operandSize = 2;
        tag = 3;
        break;
    case 44:
        operandSize = 2;
        tag = 4;
        break;
    case 45:
        operandSize = 2;
        tag = 5;
        break;
    case 46:
        operandSize = 1;
        tag = 1;
        break;
    case 47:
        operandSize = 1;
        tag = 2;
        break;
    case 48:
        operandSize = 1;
        tag = 3;
        break;
    case 49:
        operandSize = 1;
        tag = 4;
        break;
    case 50:
        operandSize = 1;
        tag = 5;
        break;
    default:
        operandSize = 0;
        tag = 0;
        x3_sbFatal(thread);
        break;
    }
    globalVarId = x3_sbCodeReadUnsigned(thread, thread->pc + 1, operandSize);
    globalVarContents = x3_sbGlobalVariableGet(thread, globalVarId);
    x3_sbStackPush(thread, globalVarContents, tag);
    thread->pc += x3_sbOpLength(opcodeByte, 0);
    return 0;
}

/* Load opcode (51 to 60): reads an operand of 2 bytes (opcodes 51 to 55) or 1 byte (56 to 60),
 * resolves it through sbLocalVariableGet and pushes it with the tag 1 to 5 of the opcode; an unknown
 * opcode is fatal. Then advances pc past the operands. */
int x3_sbOpPushLocalVariable(SbThread *thread, int opcode) {
    unsigned char opcodeByte;
    int operandSize;
    int tag;
    int localVarId;

    opcodeByte = opcode & 0xff;
    switch (opcodeByte) {
    case 51:
        operandSize = 2;
        tag = 1;
        break;
    case 52:
        operandSize = 2;
        tag = 2;
        break;
    case 53:
        operandSize = 2;
        tag = 3;
        break;
    case 54:
        operandSize = 2;
        tag = 4;
        break;
    case 55:
        operandSize = 2;
        tag = 5;
        break;
    case 56:
        operandSize = 1;
        tag = 1;
        break;
    case 57:
        operandSize = 1;
        tag = 2;
        break;
    case 58:
        operandSize = 1;
        tag = 3;
        break;
    case 59:
        operandSize = 1;
        tag = 4;
        break;
    case 60:
        operandSize = 1;
        tag = 5;
        break;
    default:
        operandSize = 0;
        tag = 0;
        x3_sbFatal(thread);
        break;
    }
    localVarId = x3_sbCodeReadUnsigned(thread, thread->pc + 1, operandSize);
    localVarId = x3_sbLocalVariableGet(thread, localVarId);
    x3_sbStackPush(thread, localVarId, tag);
    thread->pc += x3_sbOpLength(opcodeByte, 0);
    return 0;
}

/* Pops the index and then the value and stores the value through the global index; then advances pc past the operation.
 */
int x3_sbOpAssignGlobal(SbThread *thread, int opcode) {
    int globalVarId;
    int storedValue;

    globalVarId = x3_sbStackPop(thread);
    storedValue = x3_sbStackPop(thread);
    x3_sbGlobalVariableSet(thread, globalVarId, storedValue);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Pops the index and then the value and stores the value into the local at index; then advances pc past the operation.
 */
int x3_sbOpAssignLocal(SbThread *thread, int opcode) {
    int localVarId;
    int storedValue;

    localVarId = x3_sbStackPop(thread);
    storedValue = x3_sbStackPop(thread);
    x3_sbLocalVariableSet(thread, localVarId, storedValue);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Pops the index and then the value, stores the value through the global index and keeps the stack depth one word
 * higher; then advances pc. */
int x3_sbOpStoreGlobalKeep(SbThread *thread, int opcode) {
    int globalVarId;
    int storedValue;

    globalVarId = x3_sbStackPop(thread);
    storedValue = x3_sbStackPop(thread);
    x3_sbGlobalVariableSet(thread, globalVarId, storedValue);
    thread->sp++;
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Pops the index and then the value, stores the value into the local at index and keeps the stack depth one word
 * higher; then advances pc. */
int x3_sbOpStoreLocalKeep(SbThread *thread, int opcode) {
    int localVarId;
    int storedValue;

    localVarId = x3_sbStackPop(thread);
    storedValue = x3_sbStackPop(thread);
    x3_sbLocalVariableSet(thread, localVarId, storedValue);
    thread->sp++;
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Unconditional jump: adds the signed 16-bit displacement after the opcode to pc. */
int x3_sbOpJump(SbThread *thread, int opcode) {
    int branchOffset;

    branchOffset = x3_sbCodeReadUnsigned(thread, thread->pc + 1, 2);
    if (branchOffset & 0x8000) {
        branchOffset |= 0xffff0000;
    }
    thread->pc += branchOffset;
    return 0;
}

/* Branch on a popped word: a nonzero word falls through past the operation; zero jumps by the signed 16-bit
 * displacement after it. */
int x3_sbOpBranchIfZero(SbThread *thread, int opcode) {
    int branchOffset;

    if (x3_sbStackPop(thread) == 0) {
        branchOffset = x3_sbCodeReadUnsigned(thread, thread->pc + 1, 2);
        if (branchOffset & 0x8000) {
            branchOffset |= 0xFFFF0000;
        }
        thread->pc += branchOffset;
    } else {
        thread->pc += x3_sbOpLength(opcode, 0);
    }
    return 0;
}

/* Branch on a popped word: a nonzero word jumps by the signed 16-bit displacement after the operation, zero falls
 * through past it. */
int x3_sbOpBranchIfNotZero(SbThread *thread, int opcode) {
    int branchOffset;

    if (x3_sbStackPop(thread) != 0) {
        branchOffset = x3_sbCodeReadUnsigned(thread, thread->pc + 1, 2);
        if (branchOffset & 0x8000) {
            branchOffset |= 0xFFFF0000;
        }
        thread->pc += branchOffset;
    } else {
        thread->pc += x3_sbOpLength(opcode, 0);
    }
    return 0;
}

/* Opens a call frame: pushes 0, the frame index and 0 with tag 1, saves the stack depth in the local -1; then advances
 * pc. */
int x3_sbOpEnterFrame(SbThread *thread, int opcode) {
    x3_sbStackPush(thread, 0, 1);
    x3_sbStackPush(thread, thread->frame, 1);
    x3_sbStackPush(thread, 0, 1);
    x3_sbLocalVariableSet(thread, -1, thread->sp);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/*
 * Calls a named entry: opcode 0x45 reads a 2-byte index into the name table, the others 1 byte. Makes the frame saved
 * at local -1 (sbOpEnterFrame) the new frame, stores the return pc in its local -3, then jumps to the entry's pc.
 */
int x3_sbOpCallNamed(SbThread *thread, int opcode) {
    int width;
    int savedFrame;
    int returnPc;
    int nameEntryIndex;
    unsigned char *nameBase;
    SbNameEntry *nameEntry;

    width = ((opcode & 0xff) == 0x45) ? 2 : 1;
    savedFrame = x3_sbLocalVariableGet(thread, -1);
    returnPc = thread->pc;
    thread->frame = savedFrame;
    x3_sbLocalVariableSet(thread, -3, returnPc + width + 1);
    nameEntryIndex = x3_sbCodeReadUnsigned(thread, thread->pc + 1, width);
    nameBase = (unsigned char *)x3_sbNameTable(thread->image);
    nameBase = nameBase + x3_sbNameTable(thread->image)[0];
    nameEntry = (SbNameEntry *)(nameBase + nameEntryIndex * 8);
    nameEntryIndex = nameEntry->entryPc;
    thread->pc = nameEntryIndex;
    return 0;
}

/* Returns from the current call frame without a value: fatal on an empty stack, otherwise restores the saved frame and
 * pc. */
int x3_sbOpReturn(SbThread *thread, int opcode) {
    if (thread->sp == 0) {
        x3_sbFatal(thread);
    }
    thread->sp = thread->frame;
    x3_sbStackPop(thread);
    thread->frame = x3_sbStackPop(thread);
    thread->pc = x3_sbStackPop(thread);
    return 0;
}

/* Returns from the current call frame with the top word as the result; the result keeps its tag. */
int x3_sbOpReturnValue(SbThread *thread, int opcode) {
    int operand;
    int tag;

    /* The tag is read at sp before the pop, one word above the result: the original returns the tag left there by an
     * earlier push. With a full stack this is the first tag of the next thread's row, and for the last thread the byte
     * after the array, so the array has one more byte (the original read the first byte of the next table, 0). */
    tag = (signed char)thread->tags[thread->sp];
    operand = x3_sbStackPop(thread);
    if (thread->sp == 0) {
        x3_sbFatal(thread);
    }
    thread->sp = thread->frame;
    x3_sbStackPop(thread);
    thread->frame = x3_sbStackPop(thread);
    thread->pc = x3_sbStackPop(thread);
    x3_sbStackPush(thread, operand, tag);
    return 0;
}

/*
 * Calls a native: the operand (1 byte, or 2 for 0x49) indexes the native id table of the image's import section
 * (sbImportSectionGet). The id's owner and method select the function; fewer arguments than its minimum count request
 * the slot jump 2. The function runs with the status word; its result goes to the thread's result word (+0x0C) and
 * the argument words are dropped. A status of 1 returns 1 to the caller.
 */
int x3_sbOpCallNative(SbThread *thread, int opcode) {
    int operandSize;
    int nativeIndex;
    unsigned char *importSectionBase;
    int nativeIdTableOffset;
    int *stackTop;
    int nativeStatus;
    int nativeResult;
    int droppedWordCount;

    operandSize = opcode != 0x49 ? 1 : 2;
    nativeIndex = x3_sbCodeReadUnsigned(thread, thread->pc + 1, operandSize);
    importSectionBase = x3_sbImportSectionGet(thread->image);
    nativeIdTableOffset = *(int *)x3_sbImportSectionGet(thread->image);
    nativeIndex = ((int *)(importSectionBase + nativeIdTableOffset))[nativeIndex];
    stackTop = thread->stack + thread->sp;
    /* B34: a native id that names no method (an import that was not found and kept as -1 when the state
     * word allows it) would make the original call through a word outside the owner table. The call is skipped: the
     * arguments are dropped and the result is 0. */
    if (nativeIndex < 0 || (nativeIndex >> 16) >= sbNativeOwnerCount ||
        (nativeIndex & 0xFFFF) >= x3_sbNativeOwners[nativeIndex >> 16].count) {
        X3_ORIGINAL_DEFECT(B34, "a script called a native that was not found");
        thread->result = 0;
        thread->sp -= stackTop[-1] + 1;
        thread->pc += x3_sbOpLength(opcode, 0);
        return 0;
    }
    if (stackTop[-1] < x3_sbNativeOwners[nativeIndex >> 16].methods[nativeIndex & 0xFFFF].minimumArguments) {
        x3_sbSlotJumpRequest(thread, 2);
    }
    nativeStatus = 0;
    /* Debugger hook: the call record takes the native's name and arguments before the call. */
    x3_script_hook_native_begin(thread, nativeIndex);
    nativeResult = x3_sbNativeOwners[nativeIndex >> 16].methods[nativeIndex & 0xFFFF].func(thread, &nativeStatus);
    /* Debugger hook: the call record takes the status and the result. */
    x3_script_hook_native_end(thread, nativeStatus, nativeResult);
    if (nativeStatus == 1) {
        return 1;
    }
    droppedWordCount = stackTop[-1] + 1;
    thread->result = nativeResult;
    thread->sp -= droppedWordCount;
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Pushes the result word of the last native call (thread +0x0C, stored by sbOpCallNative), tag 1. */
int x3_sbOpPushNativeResult(SbThread *thread, int opcode) {
    u8 opcodeByte;

    opcodeByte = opcode & 0xFF;
    x3_sbStackPush(thread, thread->result, 1);
    thread->pc = thread->pc + x3_sbOpLength(opcodeByte, 0);
    return 0;
}

/* Pops an entry pc and starts a thread for this image at it; returns 2 (stop) when no thread record is free. */
int x3_sbOpSpawn(SbThread *thread, int opcode) {
    int entryPc;

    entryPc = x3_sbStackPop(thread);
    thread->pc += x3_sbOpLength(opcode, 0);
    return (x3_sbThreadStart(thread->image, entryPc) != 0) ? 0 : 2;
}

/* Pops an entry pc and releases the thread of this image at it; advances pc. Returns 2 (stop) when the thread killed
   itself or no such thread exists, else 0. */
int x3_sbOpKillThread(SbThread *thread, int opcode) {
    int key;
    int matched;

    key = x3_sbStackPop(thread);
    matched = (thread->entryPc == key) ? 2 : 0;
    thread->pc += x3_sbOpLength(opcode, 0);
    if (x3_sbThreadRelease(thread->image, key)) {
        return matched;
    }
    return 2;
}

/* Drops the top operand word, then advances pc past the operation. */
int x3_sbOpDrop(SbThread *thread, int opcode) {
    thread->sp = thread->sp - 1;
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/*
 * Pops a global variable id and pushes that global with tag 1 to 5 (opcodes 79 to 83); other opcodes are fatal.
 * Then advances pc.
 */
int x3_sbOpPushGlobalFromStack(SbThread *thread, int opcode) {
    unsigned char opcodeByte;
    int globalVarId;
    int tag;
    int globalVarContents;

    globalVarId = x3_sbStackPop(thread);
    opcodeByte = opcode & 0xff;
    switch (opcodeByte) {
    case 79: tag = 1; break;
    case 80: tag = 2; break;
    case 81: tag = 3; break;
    case 82: tag = 4; break;
    case 83: tag = 5; break;
    default:
        tag = 0;
        x3_sbFatal(thread);
        break;
    }
    globalVarContents = x3_sbGlobalVariableGet(thread, globalVarId);
    x3_sbStackPush(thread, globalVarContents, tag);
    thread->pc += x3_sbOpLength(opcodeByte, 0);
    return 0;
}

/* Loads the local at the popped index and pushes it; the operation is one of the five load opcodes 84 to 88, anything
 * else is fatal. */
int x3_sbOpPushLocalFromStack(SbThread *thread, int opcode) {
    int localVarId;
    int loadedValue;

    localVarId = x3_sbStackPop(thread);
    if ((unsigned int)(opcode - 84) >= 5) {
        x3_sbFatal(thread);
    }
    loadedValue = x3_sbLocalVariableGet(thread, localVarId);
    x3_sbStackPush(thread, loadedValue, 1);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Advances pc past the operation and returns 2, which sbRunOpcode turns into a jump to the thread's entry pc. */
int x3_sbOpRewindToEntry(SbThread *thread, int opcode) {
    thread->pc += x3_sbOpLength(opcode, 0);
    return 2;
}

/* Advances pc past the operation and returns 3, the yield outcome of sbRunOpcode. */
int x3_sbOpYield(SbThread *thread, int opcode) {
    thread->pc += x3_sbOpLength(opcode, 0);
    return 3;
}

/* Waits a number of frames: the first run takes the count from the stack, each later run counts it down, and the
 * operation completes at zero. */
int x3_sbOpWaitFrames(SbThread *thread, int opcode) {
    int waitResult;

    if (thread->status == 0) {
        thread->wait[0] = x3_sbStackPop(thread);
        waitResult = 1;
    } else {
        thread->wait[0] = thread->wait[0] - 1;
        if (thread->wait[0] <= 0) {
            thread->pc += x3_sbOpLength(opcode, 0);
            waitResult = 0;
        } else {
            waitResult = 1;
        }
    }
    return waitResult;
}

SbMessage *x3_sbGlobalEntryGet(SbThread *thread, int index);

/* Send opcode: pops a thread value and an entry index and queues that entry as a
 * message from this thread to the thread with the same key and the popped value. */
int x3_sbOpSend(SbThread *thread, int opcode) {
    unsigned char opcodeByte;
    int targetEntryPc;
    int globalVarId;
    SbMessage message;

    opcodeByte = opcode;
    targetEntryPc = x3_sbStackPop(thread);
    globalVarId = x3_sbStackPop(thread);
    message = *x3_sbGlobalEntryGet(thread, globalVarId);
    x3_sbThreadEnqueue(thread->image, targetEntryPc, &message, thread);
    thread->pc += x3_sbOpLength(opcodeByte, 0);
    return 0;
}

/* Receive opcode: pops a thread value and an entry index, takes the next message
 * of the thread with the same key and that value into the entry and pushes 1, or
 * pushes 0 when there is none. */
int x3_sbOpReceive(SbThread *thread, int opcode) {
    unsigned char opcodeByte;
    int sourceEntryPc;
    int globalVarId;
    SbMessage *globalMessage;
    SbMessage *message;
    int received;

    opcodeByte = opcode;
    sourceEntryPc = x3_sbStackPop(thread);
    globalVarId = x3_sbStackPop(thread);
    globalMessage = x3_sbGlobalEntryGet(thread, globalVarId);
    message = x3_sbThreadDequeue(thread->image, sourceEntryPc);
    if (message != 0) {
        *globalMessage = *message;
        received = 1;
    } else {
        received = 0;
    }
    x3_sbStackPush(thread, received, 1);
    thread->pc += x3_sbOpLength(opcodeByte, 0);
    return 0;
}

/* Adds one to the global at the popped index; then advances pc past the operation. */
int x3_sbOpIncGlobal(SbThread *thread, int opcode) {
    int globalVarId;

    globalVarId = x3_sbStackPop(thread);
    x3_sbGlobalVariableSet(thread, globalVarId, x3_sbGlobalVariableGet(thread, globalVarId) + 1);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Adds one to the local at the popped index; then advances pc past the operation. */
int x3_sbOpIncLocal(SbThread *thread, int opcode) {
    int localVarId;

    localVarId = x3_sbStackPop(thread);
    x3_sbLocalVariableSet(thread, localVarId, x3_sbLocalVariableGet(thread, localVarId) + 1);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Subtracts one from the global at the popped index; then advances pc past the operation. */
int x3_sbOpDecGlobal(SbThread *thread, int opcode) {
    int globalVarId;

    globalVarId = x3_sbStackPop(thread);
    x3_sbGlobalVariableSet(thread, globalVarId, x3_sbGlobalVariableGet(thread, globalVarId) - 1);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Subtracts one from the local at the popped index; then advances pc past the operation. */
int x3_sbOpDecLocal(SbThread *thread, int opcode) {
    int localVarId;

    localVarId = x3_sbStackPop(thread);
    x3_sbLocalVariableSet(thread, localVarId, x3_sbLocalVariableGet(thread, localVarId) - 1);
    thread->pc += x3_sbOpLength(opcode, 0);
    return 0;
}

/* Switch opcode: pops a key and looks it up by binary search in the sorted (key, target)
 * word pairs after the opcode (pair count byte at +1, default target at +2, pair i at
 * +6 + 8 * i); the pc moves by the matching or the default target. */
int x3_sbOpSwitch(SbThread *thread, int opcode) {
    int key;
    int bisectLow;
    int bisectHigh;
    int mid;
    int entryKey;

    key = x3_sbStackPop(thread);
    bisectLow = 0;
    bisectHigh = x3_sbCodeReadUnsigned(thread, thread->pc + 1, 1);
    while (bisectLow < bisectHigh) {
        mid = (bisectLow + bisectHigh) / 2;
        entryKey = x3_sbCodeReadUnsigned(thread, thread->pc + mid * 8 + 6, 4);
        if (entryKey < key) {
            bisectLow = mid + 1;
        } else if (key < entryKey) {
            bisectHigh = mid;
        } else {
            thread->pc += x3_sbCodeReadUnsigned(thread, thread->pc + mid * 8 + 10, 4);
            return 0;
        }
    }
    thread->pc += x3_sbCodeReadUnsigned(thread, thread->pc + 2, 4);
    return 0;
}

int x3_gSoftResetPressed = 0;

signed char x3_sbOpLengthTable[104] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 5, 2, 3, 1, 1, 1, 1,
                                    1, 1, 1, 1, 1, 1, 3, 2, 3, 2, 1, 3, 2, 3, 2, 3, 3, 3, 3, 3, 2, 2, 2, 2, 2, 3,
                                    3, 3, 3, 3, 2, 2, 2, 2, 2, 1, 1, 1, 1, 3, 3, 3, 1, 3, 2, 1, 1, 3, 2, 1, 1, 1,
                                    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0};

int (*x3_sbOpHandlers[100])(SbThread *, int) = {x3_sbOpSkipInstruction,
                                             x3_sbOpNegate,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpBinary,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushSmallConstant,
                                             x3_sbOpPushImmediate,
                                             x3_sbOpPushImmediate,
                                             x3_sbOpPushNameEntryPc,
                                             x3_sbOpPushNameEntryPc,
                                             x3_sbOpPushNull,
                                             x3_sbOpPushString,
                                             x3_sbOpPushString,
                                             x3_sbOpPushUntypedOperand,
                                             x3_sbOpPushUntypedOperand,
                                             x3_sbOpPushGlobalVariable,
                                             x3_sbOpPushGlobalVariable,
                                             x3_sbOpPushGlobalVariable,
                                             x3_sbOpPushGlobalVariable,
                                             x3_sbOpPushGlobalVariable,
                                             x3_sbOpPushGlobalVariable,
                                             x3_sbOpPushGlobalVariable,
                                             x3_sbOpPushGlobalVariable,
                                             x3_sbOpPushGlobalVariable,
                                             x3_sbOpPushGlobalVariable,
                                             x3_sbOpPushLocalVariable,
                                             x3_sbOpPushLocalVariable,
                                             x3_sbOpPushLocalVariable,
                                             x3_sbOpPushLocalVariable,
                                             x3_sbOpPushLocalVariable,
                                             x3_sbOpPushLocalVariable,
                                             x3_sbOpPushLocalVariable,
                                             x3_sbOpPushLocalVariable,
                                             x3_sbOpPushLocalVariable,
                                             x3_sbOpPushLocalVariable,
                                             x3_sbOpAssignGlobal,
                                             x3_sbOpAssignLocal,
                                             x3_sbOpStoreGlobalKeep,
                                             x3_sbOpStoreLocalKeep,
                                             x3_sbOpJump,
                                             x3_sbOpBranchIfZero,
                                             x3_sbOpBranchIfNotZero,
                                             x3_sbOpEnterFrame,
                                             x3_sbOpCallNamed,
                                             x3_sbOpCallNamed,
                                             x3_sbOpReturn,
                                             x3_sbOpReturnValue,
                                             x3_sbOpCallNative,
                                             x3_sbOpCallNative,
                                             x3_sbOpPushNativeResult,
                                             x3_sbOpSpawn,
                                             x3_sbOpKillThread,
                                             x3_sbOpDrop,
                                             x3_sbOpPushGlobalFromStack,
                                             x3_sbOpPushGlobalFromStack,
                                             x3_sbOpPushGlobalFromStack,
                                             x3_sbOpPushGlobalFromStack,
                                             x3_sbOpPushGlobalFromStack,
                                             x3_sbOpPushLocalFromStack,
                                             x3_sbOpPushLocalFromStack,
                                             x3_sbOpPushLocalFromStack,
                                             x3_sbOpPushLocalFromStack,
                                             x3_sbOpPushLocalFromStack,
                                             x3_sbOpRewindToEntry,
                                             x3_sbOpYield,
                                             x3_sbOpWaitFrames,
                                             x3_sbOpSend,
                                             x3_sbOpReceive,
                                             x3_sbOpIncGlobal,
                                             x3_sbOpIncLocal,
                                             x3_sbOpDecGlobal,
                                             x3_sbOpDecLocal,
                                             x3_sbOpSwitch,
                                             0};

SbThread *x3_sbThreadRing[32];
SbThread x3_gSbThreadTable[32];
int x3_sbStacks[32][128];
unsigned char x3_sbThreadTagBytes[SB_THREAD_COUNT * SB_STACK_WORDS + 1];
SbSlot x3_sbThreadSlotTables[32][8];
SbQueue x3_sbChains[32];
SbNativeOwner x3_sbNativeOwners[128];
SbNativeMethod x3_sbNativeMethodTable[1024];
