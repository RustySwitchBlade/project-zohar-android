#include "common.h"
#include "main/assert_fail.h"
#include "shared.h"
#include "main/pad.h"
#include "main/test_128.h"
#include "main/vu0_matrix.h"
#include "x2_detectors.h"

/* Heap count of the heap windows (the assert text names it HEAP_MAX). */
#define HEAP_MAX 6
/* Size of one heap arena (the 2048 bytes InitRgHeap is given). */
#define HEAP_ARENA_SIZE 0x800
/* Smallest block a heap keeps: one RgHeapBlock header (0x40 on 32-bit, 0x50 on 64-bit) plus one byte. */
#define HEAP_MIN_BLOCK_SIZE ((u32)sizeof(struct RgHeapBlock) + 1)
/* Length of the block magic stamp (RgHeapBlock.magic holds it plus a terminator). */
#define HEAP_MAGIC_SIZE 15
/* Heap map: 256 pixels wide, painted over the arena in colour HEAP_MAP_ARENA_COLOR and the blocks in
 * HEAP_MAP_BLOCK_COLOR. */
#define HEAP_MAP_WIDTH 256
#define HEAP_MAP_ARENA_COLOR 0x80000080
#define HEAP_MAP_BLOCK_COLOR 0x80008080
/* Window placement: the per-heap window (heapWindowCreate), the allocation position window (heapWindowOpen)
 * and the overview of all heaps (heapOverviewWindowOpen). */
#define HEAP_WINDOW_X 100
#define HEAP_WINDOW_Y 80
#define HEAP_WINDOW_WIDTH 256
#define HEAP_WINDOW_HEIGHT 300
#define HEAP_ALLOC_WINDOW_X 10
#define HEAP_ALLOC_WINDOW_Y 120
#define HEAP_ALLOC_WINDOW_WIDTH 480
#define HEAP_ALLOC_WINDOW_HEIGHT 200
#define HEAP_OVERVIEW_WINDOW_X 100
#define HEAP_OVERVIEW_WINDOW_Y 100
#define HEAP_OVERVIEW_WINDOW_WIDTH 200
#define HEAP_OVERVIEW_WINDOW_HEIGHT 140
/* The map stride clamp range of heapWindowMapStrideAdjust (1.0 is 0x10000). */
#define TEXT_SCALE_MIN 1
#define TEXT_SCALE_MAX 0x10000

/*
 * RgHeapBlock: the header RgHeapAlloc places immediately before the block it
 * returns (0x40 bytes in the original).
 * pre/next link the block into whichever circular list currently owns it
 * (RgHeap's free chain from _SetHeapHead, or its allocated chain from
 * _Link/_InsertNext), evidenced by "pre %p next %p\n". size is the block's
 * byte size and mark is set/cleared by _MarkAlloc/_UnmarkAlloc/_IsAllocated,
 * evidenced by "size %p mark %d\n" (size itself is dumped through %p in that
 * string). module and line record the RgHeapAlloc call site (module is
 * strncpy'd from its source_file argument and terminated at module[31]),
 * evidenced by "module '%s' line %d\n". The dumps print module + 1, and
 * RgHeapFree reads module[0] as the owning heap id before it looks the heap
 * up. magic holds the 15-character
 * s_szMagicString stamp _SetMagicString/_IsCollectMagicString read and write
 * at block+0x30.
 */
struct RgHeapBlock {
    struct RgHeapBlock *pre;
    struct RgHeapBlock *next;
    u32 size;
    u16 mark;
    u16 line;
    char module[32];
    char magic[16];
} __attribute__((aligned(16))); /* the header keeps a multiple of 16 bytes with pointers of any size */

/*
 * The heap head: top and size are printed as "heap = %p top = %p size = %d",
 * +0x08 is the top of the free chain that the dump prints as "FREE MAP top",
 * +0x0C heads the allocated chain. +0x10 (mapStride) is stored as 0x100 by
 * InitRgHeap; heapWindowPaintMap uses it both as the map row length and as the
 * bytes per map cell.
 */
struct RgHeap {
    void *top;
    int size;
    struct RgHeapBlock *freeHead;
    struct RgHeapBlock *allocHead;
    int mapStride;
};

void x2_testWindowSetColumnTable(int, void *);
void x2_RgHeapDump_sub(struct RgHeap *pHeap, const char *pComment, const char *pSourceFile, int line);
extern const char x2_heapAssertHeaderFormat[];
extern const char x2_heapAssertExpressionFormat[];
extern const char x2_heapAssertHeapInfoFormat[];
extern const char x2_heapAssertDumpComment[];
extern const char x2_heapSourcePath[];
extern const char x2_heapAssertHeapNilFormat[];

/*
 * Heap assertion handler: prints the failed expression with its call site,
 * dumps the heap when one is given, then spins forever. The second argument
 * is the tag the callers pass ("make block", "init-2"); this build never
 * prints it.
 */
void x2__Error(const char *pExpression, const void *unused, struct RgHeap *pHeap, const char *pSourceFile, int line) {
    /* Detector hook: the heap library stopped on an assertion. */
    x2_detect_heap_assert(pExpression, pSourceFile, line);
    printf(x2_heapAssertHeaderFormat);
    printf(x2_heapAssertExpressionFormat, pExpression, pSourceFile, line);
    if (pHeap != 0) {
        printf(x2_heapAssertHeapInfoFormat, pHeap, pHeap->top, pHeap->size);
        x2_RgHeapDump_sub(pHeap, x2_heapAssertDumpComment, x2_heapSourcePath, 0xA1);
    } else {
        printf(x2_heapAssertHeapNilFormat);
    }
    for (;;) {
    }
}

void x2__Link(struct RgHeapBlock *pBlock, struct RgHeapBlock *pPre, struct RgHeapBlock *pNext) {
    pBlock->pre = pPre;
    pBlock->next = pNext;
}

void x2__InsertPre(struct RgHeapBlock *pBlock, struct RgHeapBlock *pNew) {
    x2__Link(pNew, pBlock->pre, pBlock);
    pBlock->pre->next = pNew;
    pBlock->pre = pNew;
}

void x2__InsertNext(struct RgHeapBlock *pBlock, struct RgHeapBlock *pNew) {
    x2__Link(pNew, pBlock, pBlock->next);
    pBlock->next->pre = pNew;
    pBlock->next = pNew;
}

void x2__Unlink(struct RgHeapBlock *pBlock) {
    pBlock->next->pre = pBlock->pre;
    pBlock->pre->next = pBlock->next;
}

void x2__MarkAlloc(struct RgHeapBlock *pBlock) {
    pBlock->mark = 1;
}

void x2__UnmarkAlloc(struct RgHeapBlock *pBlock) {
    pBlock->mark = 0;
}

int x2__IsAllocated(struct RgHeapBlock *pBlock) {
    return pBlock->mark != 0;
}

extern unsigned char *x2_heapMagicStringPtr;

/* Stamps the 15-byte magic (read through the heapMagicStringPtr pointer) into the block header. */
void x2__SetMagicString(struct RgHeapBlock *pBlock) {
    char *pMagic = pBlock->magic;
    int index = 0;

    do {
        *pMagic = x2_heapMagicStringPtr[index];
        index += 1;
        pMagic += 1;
    } while (index < HEAP_MAGIC_SIZE);
}

/* Returns 1 when the 15 magic bytes at block+0x30 equal the stamp heapMagicStringPtr points to, else 0. */
int x2__IsCollectMagicString(struct RgHeapBlock *pBlock) {
    int index = 0;

    do {
        if ((unsigned char)pBlock->magic[index] != (signed char)x2_heapMagicStringPtr[index]) {
            return 0;
        }
        index += 1;
    } while (index < HEAP_MAGIC_SIZE);
    return 1;
}

extern const char x2_heapAssertHeadSizeBelowBlockSize[];
extern const char x2_heapMakeBlockComment[];

struct RgHeapBlock *x2__SetHeapHead(struct RgHeapBlock *pBlock, u32 size) {
    if (size < HEAP_MIN_BLOCK_SIZE) {
        x2__Error(x2_heapAssertHeadSizeBelowBlockSize, x2_heapMakeBlockComment, 0, x2_heapSourcePath, 269);
    }
    x2__Link(pBlock, pBlock, pBlock);
    pBlock->size = size;
    return pBlock;
}

/*
 * Walks the circular free list once and folds every block that ends exactly
 * where its successor starts into that block.
 */
void x2__MergeBlocks(struct RgHeapBlock *pHead) {
    struct RgHeapBlock *pBlock = pHead;
    struct RgHeapBlock *pNext;

    if (pHead == 0) {
        return;
    }
    do {
        pNext = pBlock->next;
        while ((u8 *)pBlock + pBlock->size == (u8 *)pNext) {
            pBlock->next = pNext->next;
            pBlock->size += pNext->size;
            pNext->next->pre = pBlock;
            pNext = pBlock->next;
        }
        pBlock = pNext;
    } while (pBlock != pHead);
}

/* InstanceOfRgHeapById: the heap heapId (the original kept them 0x20 bytes apart; the record is larger with 8-byte
 * pointers, so they are an array of the record); its 0x800-byte arena is set up by the first call, tracked
 * by a halfword flag per id. */
static struct RgHeap heapInstances[HEAP_MAX];
static _Alignas(16) unsigned char heapArenas[HEAP_MAX][HEAP_ARENA_SIZE];
/* Not heap data: sefAppliedLightSet is the applied effect light set used by sef_light_set.c and sv_get_image_item.c;
   the original layout places it among this file's heap arrays. */
static unsigned char sefAppliedLightSet[384];
extern short x2_heapInitFlags[8];

struct RgHeap *x2_InstanceOfRgHeapById(u32 heapId) {
    if (x2_heapInitFlags[heapId] == 0) {
        x2_heapInitFlags[heapId] = 1;
        x2_InitRgHeap(&heapInstances[heapId], heapArenas[heapId], HEAP_ARENA_SIZE);
    }
    return &heapInstances[heapId];
}

void x2_ClearRgHeap(struct RgHeap *pHeap) {
    pHeap->freeHead = x2__SetHeapHead(pHeap->top, pHeap->size);
}

extern const char x2_heapAssertBufSizeAligned[];
extern char x2_heapInitStageComment[];

void x2_InitRgHeap(struct RgHeap *pHeap, void *pMemory, int size) {
    struct RgHeapBlock *pFreeBlock;

    if (size & 0xF) {
        x2__Error(x2_heapAssertBufSizeAligned, x2_heapInitStageComment, 0, x2_heapSourcePath, 321);
    }
    memset(pMemory, 0, size);
    pHeap->size = size;
    pHeap->top = pMemory;
    pFreeBlock = x2__SetHeapHead(pMemory, size);
    pHeap->allocHead = 0;
    pHeap->freeHead = pFreeBlock;
    pHeap->mapStride = 0x100;
}

extern const char x2_heapAllocZeroSizeFormat[];
extern const char x2_heapAssertHeapNotNilParenthesized[];
extern const char x2_heapAllocEntryHeapPtrComment[];
extern const char x2_heapAllocNoHeapFormat[];
extern const char x2_heapNoHeapIdFormat[];
extern const char x2_heapAllocTooBigDataHeapFormat[];
extern const char x2_heapAssertMatchBlockSizeEnough[];
extern const char x2_heapBlockAlignComment[];
extern const char x2_heapAssertAllocAligned[];
extern const char x2_heapNotAlignedBlockComment[];

void *x2_RgHeapAllocById(u32 heapId, u32 size, const char *pSourceFile, int line) {
    char buf[32];
    struct RgHeap *pHeap;
    struct RgHeapBlock *pFreeHead;
    struct RgHeapBlock *pBlock;
    struct RgHeapBlock *pFit;
    struct RgHeapBlock *pSplit;
    u32 bestSize;
    u32 blockSize;
    u32 remainder;
    void *pPayload;

    pHeap = x2_InstanceOfRgHeapById(heapId);
    if (size == 0) {
        printf(x2_heapAllocZeroSizeFormat, pSourceFile, line);
    }
    if (pHeap == 0) {
        x2__Error(x2_heapAssertHeapNotNilParenthesized, x2_heapAllocEntryHeapPtrComment, 0, x2_heapSourcePath, 347);
    }
    pFreeHead = pHeap->freeHead;
    if (pFreeHead == 0) {
        printf(x2_heapAllocNoHeapFormat, pSourceFile, line);
        return 0;
    }
    pFit = 0;
    blockSize = ((size + 15) & -16) + sizeof(struct RgHeapBlock);
    bestSize = 0;
    pBlock = pFreeHead;
    do {
        if (pBlock->size >= blockSize) {
            if (pBlock->size < bestSize || bestSize == 0) {
                bestSize = pBlock->size;
                pFit = pBlock;
            }
        }
        pBlock = pBlock->next;
    } while (pBlock != pFreeHead);
    if (pFit == 0) {
        sprintf(buf, x2_heapNoHeapIdFormat, heapId);
        x2_RgHeapDump_sub(pHeap, buf, x2_heapSourcePath, 375);
        printf(x2_heapAllocTooBigDataHeapFormat, size, pSourceFile, line);
        return 0;
    }
    if (bestSize < blockSize) {
        x2__Error(x2_heapAssertMatchBlockSizeEnough, x2_heapBlockAlignComment, pHeap, x2_heapSourcePath, 385);
    }
    remainder = bestSize - blockSize;
    if (remainder >= HEAP_MIN_BLOCK_SIZE) {
        pSplit = (struct RgHeapBlock *)((u8 *)pFit + blockSize);
        x2__SetHeapHead(pSplit, remainder);
    } else {
        blockSize = bestSize;
        pSplit = 0;
    }
    if (pSplit != 0) {
        x2__InsertNext(pFit, pSplit);
    }
    if (pFit == pFreeHead) {
        pHeap->freeHead = (pFit->next == pFit) ? 0 : pFit->next;
    }
    x2__Unlink(pFit);
    x2__SetHeapHead(pFit, blockSize);
    x2__MarkAlloc(pFit);
    if (pSourceFile != 0) {
        strncpy(pFit->module + 1, pSourceFile, 30);
        pFit->module[31] = 0;
        pFit->line = line;
    } else {
        pFit->module[1] = 0;
        pFit->line = 0;
    }
    x2__SetMagicString(pFit);
    pFit->module[0] = heapId;
    if (pHeap->allocHead == 0) {
        pHeap->allocHead = pFit;
        x2__Link(pFit, pFit, pFit);
    } else {
        x2__InsertNext(pHeap->allocHead, pFit);
    }
    pPayload = pFit + 1;
    if (((uintptr_t)pPayload & 15) != 0) {
        x2__Error(x2_heapAssertAllocAligned, x2_heapNotAlignedBlockComment, pHeap, x2_heapSourcePath, 429);
    }
    return pPayload;
}

extern const char x2_heapAssertHeapNotNil[];
extern const char x2_heapFreeEntryComment[];
extern const char x2_heapFreeNilAddressFormat[];
extern const char x2_heapErrorComment[];
extern const char x2_heapAlreadyFreeFormat[];
extern const char x2_heapNotAllocatedFreeFormat[];
extern const char x2_heapBlockDestroyedFormat[];
extern const char x2_heapPtrNotInAreaFormat[];
extern const char x2_heapAllocListNodeFreeBlockMismatchFormat[];
int x2_RgHeapIsInSelf(struct RgHeap *pHeap, void *pPtr);

void x2_RgHeapFree(void *pPtr, const char *pSourceFile, int line) {
    struct RgHeapBlock *pBlock;
    struct RgHeap *pHeap;
    struct RgHeapBlock *pAllocHead;
    struct RgHeapBlock *pNext;
    struct RgHeapBlock *pCur;

    pBlock = (struct RgHeapBlock *)pPtr - 1;
    pHeap = x2_InstanceOfRgHeapById(pBlock->module[0]);
    if (pHeap == 0) {
        x2__Error(x2_heapAssertHeapNotNil, x2_heapFreeEntryComment, 0, x2_heapSourcePath, 443);
    }
    if (pPtr == 0) {
        printf(x2_heapFreeNilAddressFormat, pSourceFile, line);
    }
    if (x2__IsAllocated(pBlock) == 0) {
        if (x2__IsCollectMagicString(pBlock) != 0) {
            x2_RgHeapDump_sub(pHeap, x2_heapErrorComment, x2_heapSourcePath, 456);
            printf(x2_heapAlreadyFreeFormat, pPtr, pSourceFile, line, pBlock->module + 1, pBlock->line);
        } else {
            printf(x2_heapNotAllocatedFreeFormat, pPtr, pSourceFile, line);
        }
    }
    if (x2__IsCollectMagicString(pBlock) == 0) {
        printf(x2_heapBlockDestroyedFormat, pPtr, pSourceFile, line);
    }
    if (x2_RgHeapIsInSelf(pHeap, pBlock) == 0) {
        printf(x2_heapPtrNotInAreaFormat, pSourceFile, pHeap, pSourceFile, line);
    }
    pAllocHead = pHeap->allocHead;
    pNext = pAllocHead->next;
    if (pNext == pAllocHead) {
        if (pBlock != pNext) {
            printf(x2_heapAllocListNodeFreeBlockMismatchFormat);
        }
        pHeap->allocHead = 0;
    } else {
        if (pAllocHead == pBlock) {
            x2__Unlink(pBlock);
            pHeap->allocHead = pNext;
        } else {
            x2__Unlink(pBlock);
        }
    }
    x2__UnmarkAlloc(pBlock);
    if (pHeap->freeHead == 0) {
        pHeap->freeHead = x2__SetHeapHead(pBlock, pBlock->size);
        return;
    }
    pCur = pHeap->freeHead;
    x2__Link(pBlock, 0, 0);
    do {
        if (pBlock < pCur) {
            x2__InsertPre(pCur, pBlock);
            if (pBlock < pHeap->freeHead) {
                pHeap->freeHead = pBlock;
            }
            break;
        }
        pCur = pCur->next;
    } while (pCur != pHeap->freeHead);
    if (pBlock->next == 0) {
        x2__InsertPre(pHeap->freeHead, pBlock);
    }
    x2__MergeBlocks(pHeap->freeHead);
}

int x2_RgHeapIsInSelf(struct RgHeap *pHeap, void *pPtr) {
    if (pPtr < pHeap->top || (char *)pPtr >= (char *)pHeap->top + pHeap->size) {
        return 0;
    }
    return 1;
}

int x2_RgHeapIsInvalidMemory(struct RgHeap *pHeap, void *pPtr) {
    struct RgHeapBlock *pBlock;

    if (pPtr == 0) {
        return 1;
    }
    pBlock = (struct RgHeapBlock *)pPtr - 1;
    if (x2__IsAllocated(pBlock) == 0) {
        return 1;
    }
    if (x2__IsCollectMagicString(pBlock) == 0) {
        return 1;
    }
    return x2_RgHeapIsInSelf(pHeap, pBlock) == 0;
}

extern const char x2_heapDumpSeparatorFormat[];
extern const char x2_heapDumpHeadFormat[];
extern const char x2_heapDumpFreeMapFormat[];
extern const char x2_heapDumpFreeBlockFormat[];
extern const char x2_heapDumpAllocMapFormat[];
extern const char x2_heapDumpAllocBlockFormat[];

/* The allocated blocks of a heap in use: sums their sizes along the allocated chain, which is circular. */
int x2_RgHeapUsage(unsigned int heapId, int *size, int *blocks) {
    const struct RgHeap *pHeap;
    const struct RgHeapBlock *pBlock;
    int used = 0;
    int count = 0;

    if (heapId >= HEAP_MAX || x2_heapInitFlags[heapId] == 0) {
        return -1;
    }
    pHeap = &heapInstances[heapId];
    *size = pHeap->size;
    pBlock = pHeap->allocHead;
    while (pBlock != 0) {
        used += (int)pBlock->size;
        count += 1;
        pBlock = pBlock->next;
        if (pBlock == pHeap->allocHead) {
            break;
        }
        if (count > 100000) {
            return -1;
        }
    }
    *blocks = count;
    return used;
}

void x2_RgHeapDump_sub(struct RgHeap *pHeap, const char *pComment, const char *pSourceFile, int line) {
    struct RgHeapBlock *pBlock;

    pBlock = pHeap->freeHead;
    printf(x2_heapDumpSeparatorFormat);
    printf(x2_heapDumpHeadFormat, pHeap, pSourceFile, line);
    printf(x2_heapDumpFreeMapFormat, pBlock, pComment);
    if (pBlock != 0) {
        do {
            printf(x2_heapDumpFreeBlockFormat, pBlock, pBlock->size, pBlock->size, pBlock->next);
            pBlock = pBlock->next;
        } while (pBlock != pHeap->freeHead);
    }
    pBlock = pHeap->allocHead;
    printf(x2_heapDumpAllocMapFormat, pBlock, pComment);
    if (pBlock != 0) {
        do {
            printf(x2_heapDumpAllocBlockFormat, pBlock, (u32)(pBlock->size - sizeof(struct RgHeapBlock)), pBlock->size,
                   pBlock->next, pBlock->module + 1, pBlock->line);
            pBlock = pBlock->next;
        } while (pBlock != pHeap->allocHead);
    }
}

extern const char x2_heapDumpBlockHeaderFormat[];
extern const char x2_heapDumpBlockLinksFormat[];
extern const char x2_heapDumpBlockSizeMarkFormat[];
extern const char x2_heapDumpBlockModuleFormat[];
extern const char x2_heapDumpBlockNotInHeapFormat[];

void x2_RgHeapDumpBlock(struct RgHeap *pHeap, void *pPtr) {
    struct RgHeapBlock *pBlock;

    printf(x2_heapDumpBlockHeaderFormat);
    pBlock = (struct RgHeapBlock *)pPtr - 1;
    if (x2_RgHeapIsInSelf(pHeap, pPtr) != 0) {
        printf(x2_heapDumpBlockLinksFormat, pBlock->pre, pBlock->next);
        printf(x2_heapDumpBlockSizeMarkFormat, pBlock->size, pBlock->mark);
        printf(x2_heapDumpBlockModuleFormat, pBlock->module + 1, pBlock->line);
        return;
    }
    printf(x2_heapDumpBlockNotInHeapFormat, pHeap);
}

extern const char x2_heapDumpHeapIdFormat[];

void x2_RgHeapDumpById(u32 heapId) {
    char sourceFile[0x80];
    struct RgHeap *pHeap;

    if (heapId < HEAP_MAX) {
        pHeap = x2_InstanceOfRgHeapById(heapId);
        sprintf(sourceFile, x2_heapDumpHeapIdFormat, heapId);
        x2_RgHeapDump_sub(pHeap, sourceFile, x2_heapSourcePath, 611);
    }
}

/*
 * Row callback of the heap window: scales the heap map of the window's heap (RgHeap.mapStride, from
 * testWindowGetUserData), doubled while PAD_TRIANGLE is pressed and halved while PAD_SQUARE is pressed, then
 * keeps it within 1..0x10000.
 */
void *x2_testWindowGetUserData(int window);

void x2_heapWindowMapStrideAdjust(int window) {
    struct RgHeap *pHeap;
    u16 flags;

    pHeap = x2_testWindowGetUserData(window);
    flags = x2_PadData[0].pressed;
    if ((flags & PAD_TRIANGLE) != 0) {
        pHeap->mapStride = pHeap->mapStride * 2;
    }
    if ((flags & PAD_SQUARE) != 0) {
        pHeap->mapStride = pHeap->mapStride / 2;
    }
    if (pHeap->mapStride <= 0) {
        pHeap->mapStride = TEXT_SCALE_MIN;
    }
    if (pHeap->mapStride > TEXT_SCALE_MAX) {
        pHeap->mapStride = TEXT_SCALE_MAX;
    }
}

struct HeapWindowInfo {
    unsigned char unmodeled_00[0xC];
    int rowCount;
};

void x2_testWindowGetInfo(int window, struct HeapWindowInfo *pInfo);
void x2_testWindowDrawLine(int window, int x0, int y0, int x1, int y1, u32 color);

/*
 * Paints the heap map of a window. The arena is first filled in map rows
 * numbered from 1 with colour 0x80000080; a map row is mapStride cells wide
 * (InitRgHeap stores 0x100 there) and a cell is mapStride bytes, so the
 * partial last row is scaled to its share of the 256-pixel width. Every block
 * of the allocated chain (allocHead) is then painted over it with colour
 * 0x80008080, one run per map row. testWindowGetInfo supplies the row count in
 * info.rowCount.
 */
void x2_heapWindowPaintMap(int window) {
    struct HeapWindowInfo info;
    struct RgHeap *pHeap;
    struct RgHeapBlock *pBlock;
    int arenaCells;
    int blockRow;
    u32 blockCells;
    int mapRow = 1;
    u32 blockCol;
    u32 runCells;
    u32 byteOffset;
    u32 cellIndex;

    pHeap = x2_testWindowGetUserData(window);
    x2_testWindowGetInfo(window, &info);

    arenaCells = (u32)pHeap->size / pHeap->mapStride;
    if (arenaCells != 0) {
        do {
            if (arenaCells >= pHeap->mapStride) {
                x2_testWindowDrawLine(window, 0, mapRow, HEAP_MAP_WIDTH, mapRow, HEAP_MAP_ARENA_COLOR);
                arenaCells -= pHeap->mapStride;
            } else {
                x2_testWindowDrawLine(window, 0, mapRow, (arenaCells << 8) / pHeap->mapStride, mapRow,
                                   HEAP_MAP_ARENA_COLOR);
                arenaCells = 0;
            }
            mapRow += 1;
        } while (mapRow < info.rowCount && arenaCells != 0);
    }

    pBlock = pHeap->allocHead;
    if (pBlock != 0) {
        do {
            byteOffset = (u32)((uintptr_t)pBlock - (uintptr_t)pHeap->top);
            cellIndex = byteOffset / pHeap->mapStride;
            blockCells = pBlock->size / pHeap->mapStride;
            blockRow = cellIndex / pHeap->mapStride;
            blockCol = cellIndex % pHeap->mapStride;

            runCells = pHeap->mapStride - blockCol;
            if (blockCells < runCells) {
                runCells = blockCells;
            }
            x2_testWindowDrawLine(window, blockCol, blockRow, ((blockCol + runCells) << 8) / pHeap->mapStride, blockRow,
                               HEAP_MAP_BLOCK_COLOR);
            blockCells -= runCells;
            blockRow += 1;

            do {
                runCells = pHeap->mapStride;
                if (blockCells < runCells) {
                    runCells = blockCells;
                }
                x2_testWindowDrawLine(window, 0, blockRow, (runCells << 8) / pHeap->mapStride, blockRow,
                                   HEAP_MAP_BLOCK_COLOR);
                blockCells -= runCells;
                blockRow += 1;
            } while (blockRow <= info.rowCount && blockCells != 0);
            pBlock = pBlock->next;
        } while (pBlock != pHeap->allocHead);
    }
}

struct HeapWindowRow {
    void *callbacks[2];
    char *pModuleName;
    u16 *pLine;
    unsigned char unmodeled_10[0x24];
    union {
        struct RgHeap *pHeap;
        u32 heapId;
    } heap;
    unsigned char unmodeled_38[0x18];
};

/* A 0xa0-byte template: the HeapWindowRow the code copies, then 0x50 more bytes. */
struct HeapWindowRowTemplate {
    struct HeapWindowRow row;
    unsigned char unmodeled_50[0x50];
};

extern struct HeapWindowRowTemplate x2_heapWindowAllocRowTemplate;
void x2_testWindowAddRow(int window, struct HeapWindowRow *pRow);

/*
 * One window row per allocated block of heap 0. Every row starts as a copy of
 * the heapWindowAllocRowTemplate template; pModuleName points at module[1] (module[0] holds the
 * owning heap id, see RgHeapFree) and pLine at the block's line field.
 */
void x2_heapWindowAddAllocRows(int window) {
    struct HeapWindowRow row = x2_heapWindowAllocRowTemplate.row;
    struct RgHeap *pHeap = x2_InstanceOfRgHeapById(0);
    struct RgHeapBlock *pBlock = pHeap->allocHead;

    if (pBlock != 0) {
        do {
            row = x2_heapWindowAllocRowTemplate.row;
            row.pModuleName = &pBlock->module[1];
            row.pLine = &pBlock->line;
            x2_testWindowAddRow(window, &row);
            pBlock = pBlock->next;
        } while (pBlock != pHeap->allocHead);
    }
}

void x2_testWindowClearRows(void);

/* Window callback registered by heapWindowOpen: calls testWindowClearRows on the window, then rebuilds its heap
 * contents with heapWindowAddAllocRows, the same call heapWindowOpen makes once when it opens the window. */
void x2_heapWindowRefresh(int window) {
    x2_testWindowClearRows();
    x2_heapWindowAddAllocRows(window);
}

struct WindowCreateParam {
    int x;
    int y;
    int width;
    int height;
    char name[32];
};

extern char *x2_heapWindowTitles[];
extern const char x2_heapWindowIdAssertText[];
extern struct HeapWindowRowTemplate x2_heapWindowRowTemplate;
extern char x2_heapWindowEmptyModuleName[8];
extern char x2_heapWindowEmptyText[8];
int x2_testWindowFindByName(int parentWindow, const char *pName);
void x2_testWindowShow(int window);
int x2_testWindowCreate(struct WindowCreateParam *pParam, int parentWindow);

/*
 * Heap window for the heap id testWindowGetUserData gives parentWindow (below HEAP_MAX). If
 * testWindowFindByName finds a window for the named slot, it is shown with testWindowShow
 * and nothing else happens. Otherwise a window is created with testWindowCreate at
 * (100, 80), 256 by 300, and the heap's row is passed to testWindowAddRow.
 */
void x2_heapWindowCreate(int parentWindow) {
    struct WindowCreateParam param;
    struct HeapWindowRow row;
    u32 nId;
    int window;

    /* The window user data of a heap list entry is the heap id itself, stored in the pointer-sized slot. */
    nId = (u32)(uintptr_t)x2_testWindowGetUserData(parentWindow);
    if (nId >= HEAP_MAX) {
        x2_assertFailed(x2_heapWindowIdAssertText, x2_heapSourcePath, 800);
    }
    window = x2_testWindowFindByName(parentWindow, x2_heapWindowTitles[nId]);
    if (window >= 0) {
        x2_testWindowShow(window);
        return;
    }
    param.x = HEAP_WINDOW_X;
    param.y = HEAP_WINDOW_Y;
    param.width = HEAP_WINDOW_WIDTH;
    param.height = HEAP_WINDOW_HEIGHT;
    strcpy(param.name, x2_heapWindowTitles[nId]);
    window = x2_testWindowCreate(&param, parentWindow);
    row = x2_heapWindowRowTemplate.row;
    row.pModuleName = x2_heapWindowEmptyModuleName;
    row.heap.pHeap = x2_InstanceOfRgHeapById(nId);
    x2_testWindowAddRow(window, &row);
}

extern char x2_heapWindowAllocTitle[];
void x2_testWindowSetRefreshCallback(int window, void (*pCallback)(int));

void x2_heapWindowOpen(int parentWindow) {
    const char *pName = x2_heapWindowAllocTitle;
    struct WindowCreateParam param;
    int window;

    window = x2_testWindowFindByName(parentWindow, pName);
    if (window >= 0) {
        x2_testWindowShow(window);
    } else {
        param.x = HEAP_ALLOC_WINDOW_X;
        param.y = HEAP_ALLOC_WINDOW_Y;
        param.width = HEAP_ALLOC_WINDOW_WIDTH;
        param.height = HEAP_ALLOC_WINDOW_HEIGHT;
        strcpy(param.name, pName);
        window = x2_testWindowCreate(&param, parentWindow);
        x2_testWindowSetRefreshCallback(window, x2_heapWindowRefresh);
        x2_heapWindowAddAllocRows(window);
    }
}

extern char x2_heapOverviewTitle[8];
extern char x2_heapWindowTitleHeap0[];
extern char x2_heapWindowTitleHeap1[];
extern char x2_heapWindowTitleHeap2[];
extern char x2_heapWindowTitleHeap3[];
extern char x2_heapWindowTitleSystem[];
extern char x2_heapWindowTitleMatrix[];
extern unsigned char x2_heapOverviewWindowColumnTable[];
extern struct HeapWindowRowTemplate x2_heapOverviewRowTemplate;
extern const char x2_heapOverviewWindowCloseFormat[];
void x2_testWindowSetText(const char *pText, int window);

void x2_heapOverviewWindowOpen(int parentWindow) {
    struct WindowCreateParam param;
    struct HeapWindowRow row;
    int window;

    window = x2_testWindowFindByName(parentWindow, x2_heapOverviewTitle);
    if (window >= 0) {
        x2_testWindowShow(window);
        return;
    }
    param.x = HEAP_OVERVIEW_WINDOW_X;
    param.y = HEAP_OVERVIEW_WINDOW_Y;
    param.width = HEAP_OVERVIEW_WINDOW_WIDTH;
    param.height = HEAP_OVERVIEW_WINDOW_HEIGHT;
    strcpy(param.name, x2_heapOverviewTitle);
    window = x2_testWindowCreate(&param, parentWindow);
    x2_testWindowSetColumnTable(window, x2_heapOverviewWindowColumnTable);
    row = x2_heapOverviewRowTemplate.row;
    row.pModuleName = x2_heapWindowTitleHeap0;
    row.heap.heapId = 0;
    x2_testWindowAddRow(window, &row);
    row = x2_heapOverviewRowTemplate.row;
    row.pModuleName = x2_heapWindowTitleHeap1;
    row.heap.heapId = 1;
    x2_testWindowAddRow(window, &row);
    row = x2_heapOverviewRowTemplate.row;
    row.pModuleName = x2_heapWindowTitleHeap2;
    row.heap.heapId = 2;
    x2_testWindowAddRow(window, &row);
    row = x2_heapOverviewRowTemplate.row;
    row.pModuleName = x2_heapWindowTitleHeap3;
    row.heap.heapId = 3;
    x2_testWindowAddRow(window, &row);
    row = x2_heapOverviewRowTemplate.row;
    row.pModuleName = x2_heapWindowTitleSystem;
    row.heap.heapId = 4;
    x2_testWindowAddRow(window, &row);
    row = x2_heapOverviewRowTemplate.row;
    row.pModuleName = x2_heapWindowTitleMatrix;
    row.heap.heapId = 5;
    x2_testWindowAddRow(window, &row);
    x2_testWindowSetText(x2_heapOverviewWindowCloseFormat, window);
}

extern unsigned char x2_heapOverviewMenuColumnTable[];

void x2_heapOverviewMenuAttach(int value) {
    x2_testWindowSetColumnTable(value, x2_heapOverviewMenuColumnTable);
}

void x2_testOverlayMenuOpen(int, int, int, int, int);

void x2_testOverlayEntryCall(int value) {
    x2_testOverlayMenuOpen(value, 0, 0, 0, 0);
}

const char x2_heapAssertHeaderFormat[40] = "-------- Heap Assert %s ---------\n\000\000\000\000\000\000";

const char x2_heapAssertExpressionFormat[24] = "%s (in %s at %d)\n\n\000\000\000\000\000\000";

const char x2_heapAssertHeapInfoFormat[32] = "heap = %p top = %p size = %d\n\n\000\000";

const char x2_heapAssertDumpComment[16] = "heap-dump\000\000\000\000\000\000\000";

const char x2_heapSourcePath[16] = "../test.euc.c\000\000\000";

const char x2_heapAssertHeapNilFormat[40] = "heap = NIL\n\000\000\000\000\000gAMe sHoW 2001.10.15\000\000\000\000";

const char x2_heapAssertHeadSizeBelowBlockSize[24] = "HEAD_SIZE < nBlockSize\000\000";

const char x2_heapMakeBlockComment[40] = "make block\000\000\000\000\000\000(HEAD_SIZE & 0xf) == 0\000\000";

const char x2_heapAssertBufSizeAligned[24] = "(nBufSize & 0xf) == 0\000\000\000";

const char x2_heapAllocZeroSizeFormat[40] = "size <= 0 error allocated at %s,%d\000\000\000\000\000\000";

const char x2_heapAssertHeapNotNilParenthesized[16] = "(pHeap != NIL)\000\000";

const char x2_heapAllocEntryHeapPtrComment[24] = "alloc-entry-heap-ptr\000\000\000\000";

const char x2_heapAllocNoHeapFormat[48] = "there is no heap for allocation at %s,%d\000\000\000\000\000\000\000\000";

const char x2_heapNoHeapIdFormat[16] = "no heap %d\n\000\000\000\000\000";

const char x2_heapAllocTooBigDataHeapFormat[56] = "too big size (%d) of allocation\nat %s,%d\nfrom data heap\000";

const char x2_heapAssertMatchBlockSizeEnough[40] = "(nMatchBlockSiz >= nNeedBlockSiz)\000\000\000\000\000\000\000";

const char x2_heapBlockAlignComment[16] = "block align\000\000\000\000\000";

const char x2_heapAssertAllocAligned[48] = "(((int)(u_char*)pAlloc + HEAD_SIZE) & 0xf) == 0\000";

const char x2_heapNotAlignedBlockComment[24] = "not aligned block\000\000\000\000\000\000\000";

const char x2_heapAssertHeapNotNil[16] = "pHeap != NIL\000\000\000\000";

const char x2_heapFreeEntryComment[16] = "free entry\000\000\000\000\000\000";

const char x2_heapFreeNilAddressFormat[32] = "free NIL address at %s,%d\000\000\000\000\000\000\000";

const char x2_heapErrorComment[16] = "heap error\000\000\000\000\000\000";

const char x2_heapAlreadyFreeFormat[64] =
    "%p is already free at %s,%d\n(MAYBE allocated at %s,%d !\?)\000\000\000\000\000\000\000";

const char x2_heapNotAllocatedFreeFormat[32] = "not allocated %p free at %s,%d\000\000";

const char x2_heapBlockDestroyedFormat[56] = "heap block is destroyed or not in heap %p free at %s,%d\000";

const char x2_heapPtrNotInAreaFormat[48] = "%s is not in %p HEAP memory area\nfree at %s %d\000\000";

const char x2_heapAllocListNodeFreeBlockMismatchFormat[48] =
    "alloc list node 1 && free block is not this\000\000\000\000\000";

const char x2_heapDumpSeparatorFormat[40] = "\n\n---------------------------------\n\000\000\000\000";

const char x2_heapDumpHeadFormat[32] = "HEAD DUMP %p from %s %d\n\000\000\000\000\000\000\000\000";

const char x2_heapDumpFreeMapFormat[40] = "***** FREE MAP top %p (comment %s)\n\000\000\000\000\000";

const char x2_heapDumpFreeBlockFormat[32] = "%p : size = %x(%d) next:%p\n\000\000\000\000\000";

const char x2_heapDumpAllocMapFormat[40] = "***** ALLOC MAP top %p (comment %s)\n\000\000\000\000";

const char x2_heapDumpAllocBlockFormat[48] = "%p : size = %x(%d) next:%p allocated at %s,%d\n\000\000";

const char x2_heapDumpBlockHeaderFormat[24] = "------------ dump %p\n\000\000\000";

const char x2_heapDumpBlockLinksFormat[16] = "pre %p next %p\n\000";

const char x2_heapDumpBlockSizeMarkFormat[24] = "size %d mark %d\n\000\000\000\000\000\000\000\000";

const char x2_heapDumpBlockModuleFormat[24] = "module '%s' line %d\n\000\000\000\000";

const char x2_heapDumpBlockNotInHeapFormat[32] = "  this block is not in heap %p\n\000";

const char x2_heapDumpHeapIdFormat[16] = "heapId %d\000\000\000\000\000\000\000";

const char x2_heapWindowIdAssertText[32] = "nId>=0 && nId < HEAP_MAX\000\000\000\000\000\000\000\000";

const char x2_heapOverviewWindowCloseFormat[32] =
    "window close not %d\000\000\000\000\000\000\000\000\000\000\000\000\000";

const Vector4 x2_vu0IdentityMatrix[4] = {
    {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};

short x2_heapInitFlags[8] = {0};

/* JP: メモリ確保位置
 * EN: Memory allocation position */
char x2_heapWindowAllocTitle[16] = "\245\341\245\342\245\352\263\316\312\335\260\314\303\326\000\000";

/* JP: メモリ０配置状況
 * EN: Memory 0 layout */
char x2_heapWindowTitleHeap0[24] =
    "\245\341\245\342\245\352\243\260\307\333\303\326\276\365\266\267\000\000\000\000\000\000\000\000";

/* JP: メモリ１配置状況
 * EN: Memory 1 layout */
char x2_heapWindowTitleHeap1[24] =
    "\245\341\245\342\245\352\243\261\307\333\303\326\276\365\266\267\000\000\000\000\000\000\000\000";

/* JP: メモリ２配置状況
 * EN: Memory 2 layout */
char x2_heapWindowTitleHeap2[24] =
    "\245\341\245\342\245\352\243\262\307\333\303\326\276\365\266\267\000\000\000\000\000\000\000\000";

/* JP: メモリ３配置状況
 * EN: Memory 3 layout */
char x2_heapWindowTitleHeap3[24] =
    "\245\341\245\342\245\352\243\263\307\333\303\326\276\365\266\267\000\000\000\000\000\000\000\000";

/* JP: システム配置状況
 * EN: System layout */
char x2_heapWindowTitleSystem[24] =
    "\245\267\245\271\245\306\245\340\307\333\303\326\276\365\266\267\000\000\000\000\000\000\000\000";

/* JP: マトリクス配置状況
 * EN: Matrix layout */
char x2_heapWindowTitleMatrix[24] =
    "\245\336\245\310\245\352\245\257\245\271\307\333\303\326\276\365\266\267\000\000\000\000\000\000";

char *x2_heapWindowTitles[8] = {x2_heapWindowTitleHeap0,
                             x2_heapWindowTitleHeap1,
                             x2_heapWindowTitleHeap2,
                             x2_heapWindowTitleHeap3,
                             x2_heapWindowTitleSystem,
                             x2_heapWindowTitleMatrix,
                             0,
                             0};

struct HeapWindowRowTemplate x2_heapWindowAllocRowTemplate = {0,
                                                           0,
                                                           (char *)x2_heapWindowEmptyModuleName,
                                                           (u16 *)x2_heapWindowEmptyText,
                                                           4,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           255,
                                                           255,
                                                           255,
                                                           255,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
                                                           0,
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
unsigned char x2_heapOverviewMenuColumnTable[160] = {
    0,   0,   0,  0, 0, 0, 0, 0, 192, 218, 105, 0, 0, 0, 0, 0, 18, 0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0,   0, 0, 0, 0,
    0,   0,   0,  0, 0, 0, 0, 0, 0,   0,   0,   0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0,   0, 0, 0, 0,
    248, 226, 35, 0, 0, 0, 0, 0, 0,   0,   0,   0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 0, 0, 0, 0,
    0,   0,   0,  0, 0, 0, 0, 0, 0,   0,   0,   0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0,   0, 0, 0, 0,
    0,   0,   0,  0, 0, 0, 0, 0, 0,   0,   0,   0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0,   0, 0, 0, 0};

unsigned char x2_heapOverviewWindowColumnTable[160] = {
    0,  0,   0,  0, 0, 0, 0, 0, 128, 208, 62, 0, 0, 0, 0, 0, 18, 0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0,   0, 0, 0, 0,
    0,  0,   0,  0, 0, 0, 0, 0, 0,   0,   0,  0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0,   0, 0, 0, 0,
    72, 226, 35, 0, 0, 0, 0, 0, 0,   0,   0,  0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 0, 0, 0, 0,
    0,  0,   0,  0, 0, 0, 0, 0, 0,   0,   0,  0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0,   0, 0, 0, 0,
    0,  0,   0,  0, 0, 0, 0, 0, 0,   0,   0,  0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0,   0,   0,   0,   0, 0, 0, 0};
struct HeapWindowRowTemplate x2_heapOverviewRowTemplate = {0,   0,   (char *)x2_heapWindowTitleHeap0,
                                                        0,   18,  0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   128, 224,
                                                        35,  0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   255, 255,
                                                        255, 255, 0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0,   0,   0,
                                                        0};
struct HeapWindowRowTemplate x2_heapWindowRowTemplate = {(void *)x2_heapWindowMapStrideAdjust,
                                                      (void *)x2_heapWindowPaintMap,
                                                      (char *)x2_heapWindowTitleHeap0,
                                                      0,
                                                      20,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      255,
                                                      255,
                                                      255,
                                                      255,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
                                                      0,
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

unsigned char *x2_heapMagicStringPtr = (unsigned char *)(x2_heapAssertHeapNilFormat + 0x10);
char x2_heapInitStage1Comment[8] = "init-1";
char x2_heapInitStageComment[8] = "init-2\000\000";

char x2_heapWindowEmptyModuleName[8] = "\000\000\000\000\000\000\000\000";

/* JP: メモリ
 * EN: Memory */
char x2_heapOverviewTitle[8] = "\245\341\245\342\245\352\000\000";

char x2_heapWindowEmptyText[8] = "\000\000\000\000\000\000\000\000";
