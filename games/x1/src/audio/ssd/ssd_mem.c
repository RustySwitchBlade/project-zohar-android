#include "ssd/ssd_mem.h"
#include "ssd/ssd_init.h"

void x1_SsdMemoryClear(void *memory, int size);
int x1_SsdGetSpuMemManagerBlock(void);
SsdSpuMemoryBlock *x1_SsdGetSpuAddsBlock(int address);
int x1_SsdSpuMalloc2(int size, unsigned short type);
void x1_SsdDisposeMemoryMap(void *map);
void x1_SsdSetSpuType(unsigned int address, int type);

/*
 * Alignment of the blocks of the main memory arena. The original aligned to 4 bytes, the
 * size of its pointers. The records hold pointers of the host here, so blocks are aligned
 * to 8 bytes and sizes are rounded up to 8.
 */
#define SSD_MEM_ALIGN 8

/*
 * Sets up the main memory arena over memory for size bytes and writes its head block.
 * The area must be aligned for pointers, which every allocator of the host guarantees.
 */
void x1_SsdInitMainMemoryManager(void *memory, int size) {
    SsdMainMemoryBlock *block;
    size &= 0x7ffffff8;
    block = memory;
    x1_SsdWork.main_memory.first = block;
    x1_SsdWork.main_memory.end = (unsigned char *)memory + size;
    x1_SsdWork.main_memory.size = size;
    block->flags = SSD_MEM_BLOCK_ARENA;
    block->type = 0;
    block->cleared_word = 0;
    block->end = (unsigned char *)(block + 1);
    block->next = 0;
}

/* Rounds a position inside the arena up to the block alignment. */
static unsigned char *SsdAlignArenaPtr(unsigned char *position) {
    unsigned char *base = (unsigned char *)x1_SsdWork.main_memory.first;
    return base + ((position - base + (SSD_MEM_ALIGN - 1)) & ~(ptrdiff_t)(SSD_MEM_ALIGN - 1));
}

/*
 * The position of a record of the main memory arena as a 32-bit value: its byte offset from
 * the start of the arena. 0 stands for a null pointer and for anything outside the arena.
 * No record has offset 0, because the arena starts with its head block. The driver uses
 * this where the original kept an address in a 32-bit field: the link inside a loaded
 * effect file and the detail word of an error.
 */
unsigned int x1_SsdPtrToOffset(const void *memory) {
    const unsigned char *base = (const unsigned char *)x1_SsdWork.main_memory.first;
    const unsigned char *position = memory;
    if (position == 0 || base == 0 || position < base || position >= x1_SsdWork.main_memory.end)
        return 0;
    return (unsigned int)(position - base);
}

void *x1_SsdOffsetToPtr(unsigned int offset) {
    if (offset == 0 || x1_SsdWork.main_memory.first == 0)
        return 0;
    return (unsigned char *)x1_SsdWork.main_memory.first + offset;
}

/* Allocates size bytes from the first gap that is large enough and zeroes them. Returns the payload, or 0. */
void *x1_SsdNewPtr(int size) {
    SsdMainMemoryManager *manager = &x1_SsdWork.main_memory;
    int required = ((size + (SSD_MEM_ALIGN - 1)) & ~(SSD_MEM_ALIGN - 1)) + sizeof(SsdMainMemoryBlock);
    SsdMainMemoryBlock *block = manager->first;
    SsdMainMemoryBlock *next;
    SsdMainMemoryBlock *header;
    unsigned char *payload;
    if (block->next == 0) {
        next = (SsdMainMemoryBlock *)manager->end;
    } else {
        do {
            next = block->next;
            if ((unsigned char *)next - SsdAlignArenaPtr(block->end) >= required)
                goto allocate;
            block = next;
        } while (block->next != 0);
        next = (SsdMainMemoryBlock *)x1_SsdWork.main_memory.end;
    }
    if ((unsigned char *)next - SsdAlignArenaPtr(block->end) >= required) {
    allocate:
        header = (SsdMainMemoryBlock *)SsdAlignArenaPtr(block->end);
        payload = (unsigned char *)(header + 1);
        header->end = payload + size;
        header->next = 0;
        header->cleared_word = 0;
        header->flags = SSD_MEM_BLOCK_ALLOCATED;
        header->type = 0;
        header->next = block->next;
        block->next = header;
        x1_SsdMemoryClear(payload, size);
        return payload;
    }
    return 0;
}

/* Allocates size bytes at the upper end of the last gap that is large enough and zeroes them. Returns the payload, or
 * 0. */
void *x1_SsdNewPtr2(int size) {
    int required = ((size + (SSD_MEM_ALIGN - 1)) & ~(SSD_MEM_ALIGN - 1)) + sizeof(SsdMainMemoryBlock);
    SsdMainMemoryManager *manager = &x1_SsdWork.main_memory;
    SsdMainMemoryBlock *block = manager->first;
    SsdMainMemoryBlock *selected = 0;
    unsigned char *gap_end = (unsigned char *)selected;
    unsigned char **arena_end = &manager->end;
    SsdMainMemoryBlock *header;
    unsigned char *payload;

    for (;;) {
        SsdMainMemoryBlock *next = block->next;
        if (next == 0) {
            next = (SsdMainMemoryBlock *)*arena_end;
            if ((unsigned char *)next - SsdAlignArenaPtr(block->end) >= required) {
                selected = block;
                gap_end = (unsigned char *)next;
            }
            break;
        }
        if ((unsigned char *)next - SsdAlignArenaPtr(block->end) >= required) {
            selected = block;
            gap_end = (unsigned char *)next;
        }
        block = next;
    }
    if (selected == 0) {
        return 0;
    }
    /* The end of a gap and the required size are both multiples of the block alignment. */
    gap_end -= required;
    header = (SsdMainMemoryBlock *)gap_end;
    payload = (unsigned char *)(header + 1);
    header->end = payload + size;
    header->next = 0;
    header->cleared_word = 0;
    header->flags = SSD_MEM_BLOCK_ALLOCATED;
    header->type = 0;
    header->next = selected->next;
    selected->next = header;
    x1_SsdMemoryClear(payload, size);
    return payload;
}

/* Unlinks the block of memory from the main memory list. Returns the previous block's new next pointer, or the first
 * block when the block has no previous one. */
SsdMainMemoryBlock *x1_SsdDisposePtr(void *memory) {
    SsdMainMemoryBlock *const first = x1_SsdWork.main_memory.first;
    SsdMainMemoryBlock *previous = 0;
    SsdMainMemoryBlock *target = (SsdMainMemoryBlock *)memory - 1;
    SsdMainMemoryBlock *block = first;
    if (first != target) {
        do {
            previous = block;
            block = previous->next;
        } while (block != target);
    }
    return previous != 0 ? (previous->next = target->next) : first;
}

/* Returns the largest free gap between main memory blocks, in bytes, rounded down to a multiple of four. The
 * figure includes the header a new block needs, as in the original. */
int x1_ssd_SsdGetMemoryFreeSize(void) {
    SsdMainMemoryBlock *block = x1_SsdWork.main_memory.first;
    int largest = 0;
    int gap;
    while (block->next) {
        SsdMainMemoryBlock *next = block->next;
        gap = (unsigned char *)next - block->end;
        if (largest < gap) {
            largest = gap;
        }
        block = next;
    }
    gap = x1_SsdWork.main_memory.end - block->end;
    if (largest < gap) {
        largest = gap;
    }
    return largest & ~3;
}

int x1_SsdGetMemoryBlockCount(void) {
    SsdMainMemoryBlock *block = x1_SsdWork.main_memory.first;
    int count = 0;
    while (block) {
        ++count;
        block = block->next;
    }
    return count;
}

/* Copies size bytes, 16 bytes at a time, then the remaining words and bytes. */
void x1_SsdMemoryCopy(void *destination_memory, const void *source_memory, int size) {
    unsigned int *destination = destination_memory;
    const unsigned int *source = source_memory;
    int count = size >> 4;
    if (count) {
        do {
            unsigned int first = source[0];
            unsigned int second = source[1];
            unsigned int third = source[2];
            unsigned int fourth = source[3];
            destination[0] = first;
            destination[1] = second;
            destination[2] = third;
            destination[3] = fourth;
            source += 4;
            destination += 4;
        } while (--count);
    }
    count = (size >> 2) & 3;
    if (count) {
        do {
            *destination++ = *source++;
        } while (--count);
    }
    count = size & 3;
    if (count) {
        const unsigned char *source_bytes = (const unsigned char *)source;
        unsigned char *destination_bytes = (unsigned char *)destination;
        do {
            *destination_bytes++ = *source_bytes++;
        } while (--count);
    }
}

/* Zeroes size bytes, 16 bytes at a time, then the remaining words and bytes. */
void x1_SsdMemoryClear(void *memory, int size) {
    unsigned int *destination = memory;
    int count = size >> 4;
    int zero = 0;
    if (count) {
        do {
            destination[3] = zero;
            destination[2] = zero;
            destination[1] = zero;
            destination[0] = zero;
            destination += 4;
        } while (--count);
    }
    count = (size >> 2) & 3;
    if (count) {
        do {
            *destination++ = zero;
        } while (--count);
    }
    count = size & 3;
    if (count) {
        unsigned char *bytes = (unsigned char *)destination;
        do {
            *bytes++ = zero;
        } while (--count);
    }
}

/* Clears the SPU block table and the segment modes, and reserves the system area at address 0. */
void x1_SsdInitSpuMemoryManager(void) {
    int remaining;
    SsdSpuMemoryBlock *sentinel;
    x1_SsdWork.spu_memory.limit = SSD_SPU_RAM_SIZE;
    for (remaining = 0; remaining < SSD_SPU_BLOCK_COUNT; remaining++) {
        x1_SsdWork.spu_memory.blocks[remaining].flags = 0;
    }
    for (remaining = 0; remaining < SSD_SEGMENT_MODE_COUNT; remaining++) {
        x1_SsdWork.segment_modes[remaining].address = 0;
    }
    sentinel = x1_SsdWork.spu_memory.blocks;
    sentinel->flags = SSD_SPU_BLOCK_USED | SSD_SPU_BLOCK_FIXED;
    sentinel->type = SSD_SPU_BLOCK_SYSTEM;
    sentinel->address = 0;
    sentinel->size = SSD_SPU_SYSTEM_SIZE;
    sentinel->next_index = 0;
}

void x1_ssd_SsdSetSegmentAllocMode(unsigned int address, int size) {
    int index = 0;
    for (; index < SSD_SEGMENT_MODE_COUNT; ++index) {
        if (!x1_SsdWork.segment_modes[index].address) {
            x1_SsdWork.segment_modes[index].address = address;
            x1_SsdWork.segment_modes[index].size = size;
            return;
        }
    }
}

void x1_ssd_SsdResetSegmentAllocMode(unsigned int address) {
    int index = 0;
    SsdSegmentAllocMode *mode = x1_SsdWork.segment_modes;
    for (; index < SSD_SEGMENT_MODE_COUNT; ++index, ++mode) {
        if (mode->address == address) {
            mode->address = 0;
            return;
        }
    }
}

/* Allocates size bytes of SPU RAM at the first gap that is large enough. Returns the address, or 0. */
int x1_SsdSpuMalloc(int size, int type) {
    SsdSpuMemoryBlock *block = x1_SsdWork.spu_memory.blocks;
    int address = block->address + block->size;
    int allocation_size = size;
    int allocation_type = type;
    int index;
    int gap;
    int next_address;
    SsdSpuMemoryBlock *candidate;

    for (;;) {
        if (!block->next_index) {
            gap = x1_SsdWork.spu_memory.limit - address;
            break;
        }
        candidate = &x1_SsdWork.spu_memory.blocks[block->next_index];
        next_address = candidate->address;
        gap = next_address - address;
        if (gap >= allocation_size)
            break;
        block = candidate;
        address = next_address + block->size;
    }
    if (gap >= allocation_size) {
        index = x1_SsdGetSpuMemManagerBlock();
        if (index >= 0) {
            candidate = &x1_SsdWork.spu_memory.blocks[index];
            candidate->flags = SSD_SPU_BLOCK_USED;
            candidate->type = allocation_type;
            candidate->address = address;
            candidate->size = allocation_size;
            candidate->next_index = block->next_index;
            block->next_index = index;
            return address;
        }
    }
    return 0;
}

/* Allocates size bytes of SPU RAM at the top of the last gap that is large enough. Returns the address, or 0. */
int x1_SsdSpuMalloc2(int size, unsigned short type) {
    SsdSpuMemoryBlock *block = x1_SsdWork.spu_memory.blocks;
    SsdSpuMemoryBlock *selected = 0;
    int address = 0;
    int *limit = &x1_SsdWork.spu_memory.limit;
    SsdSpuMemoryBlock *candidate;
    int index;
    for (;;) {
        int end = block->address + block->size;
        int upper;
        if (!block->next_index) {
            upper = *limit;
            if (upper - end >= size) {
                selected = block;
                address = upper - size;
            }
            break;
        }
        candidate = &x1_SsdWork.spu_memory.blocks[block->next_index];
        upper = candidate->address;
        if (upper - end >= size) {
            selected = block;
            address = upper - size;
        }
        block = candidate;
    }
    if (selected) {
        index = x1_SsdGetSpuMemManagerBlock();
        if (index >= 0) {
            candidate = &x1_SsdWork.spu_memory.blocks[index];
            candidate->flags = SSD_SPU_BLOCK_USED;
            candidate->type = type;
            candidate->address = address;
            candidate->size = size;
            candidate->next_index = selected->next_index;
            selected->next_index = index;
            return address;
        }
    }
    return 0;
}

/* Allocates size bytes of SPU RAM at the fixed address when that range is free. Returns the address, or 0. */
int x1_SsdSpuMallocAdrs(int size, int address, unsigned short type) {
    SsdSpuMemoryBlock *block = x1_SsdWork.spu_memory.blocks;
    int gap = 0;
    unsigned short allocation_type = type;
    int end = block->address + block->size;
    int requested_end = address + size;
    SsdSpuMemoryBlock *candidate;
    int next_address;
    int index;

    while (block->address < address) {
        if (!block->next_index) {
            gap = x1_SsdWork.spu_memory.limit - end;
            break;
        }
        candidate = &x1_SsdWork.spu_memory.blocks[block->next_index];
        next_address = candidate->address;
        if (next_address >= requested_end) {
            gap = next_address - end;
            break;
        }
        end = next_address + candidate->size;
        block = candidate;
    }
    if (gap >= size) {
        if (address < end) {
            return 0;
        } else {
            index = x1_SsdGetSpuMemManagerBlock();
            if (index >= 0) {
                candidate = &x1_SsdWork.spu_memory.blocks[index];
                candidate->flags = SSD_SPU_BLOCK_USED;
                candidate->type = allocation_type;
                candidate->address = address;
                candidate->size = size;
                candidate->next_index = block->next_index;
                block->next_index = index;
                return address;
            } else {
                return 0;
            }
        }
    } else {
        return 0;
    }
}

/* Allocates size bytes of SPU RAM at the first gap at or above minimum_address. Returns the address, or 0. */
int x1_SsdSpuMallocAdrsDynamic(int size, int minimum_address, int type) {
    SsdSpuMemoryBlock *block = x1_SsdWork.spu_memory.blocks;
    int *limit = &x1_SsdWork.spu_memory.limit;
    int address;
    int gap;
    int index;
    SsdSpuMemoryBlock *next;
    for (;;) {
        address = block->address + block->size;
        if (!block->next_index) {
            if (address < minimum_address) {
                address = minimum_address;
            }
            gap = *limit - address;
            break;
        }
        next = &x1_SsdWork.spu_memory.blocks[block->next_index];
        if (address < minimum_address) {
            address = minimum_address;
        }
        if (next->address - address >= size) {
            /* Goto the shared descriptor insertion below instead of repeating it. */
            goto reserve_descriptor;
        }
        block = next;
    }
    if (gap >= size) {
    reserve_descriptor:
        index = x1_SsdGetSpuMemManagerBlock();
        if (index >= 0) {
            next = &x1_SsdWork.spu_memory.blocks[index];
            next->flags = SSD_SPU_BLOCK_USED;
            next->type = type;
            next->address = address;
            next->size = size;
            next->next_index = block->next_index;
            block->next_index = index;
            return address;
        }
    }
    return 0;
}

/*
 * Like SsdSpuMallocAdrsDynamic, but minimum_address first advances in steps of
 * segment_size past the end of the current block.
 */
int x1_SsdSpuMallocAdrsSegment(int size, int minimum_address, int segment_size, int type) {
    SsdSpuMemoryBlock *block = x1_SsdWork.spu_memory.blocks;
    int *limit = &x1_SsdWork.spu_memory.limit;
    int address;
    int gap;
    int index;
    SsdSpuMemoryBlock *next;
    for (;;) {
        address = block->address + block->size;
        while (address >= minimum_address) {
            minimum_address += segment_size;
        }
        if (!block->next_index) {
            if (address < minimum_address) {
                address = minimum_address;
            }
            gap = *limit - address;
            break;
        }
        next = &x1_SsdWork.spu_memory.blocks[block->next_index];
        if (address < minimum_address) {
            address = minimum_address;
        }
        if (next->address - address >= size) {
            /* Goto the shared descriptor insertion below instead of repeating it. */
            goto reserve_descriptor;
        }
        block = next;
    }
    if (gap >= size) {
    reserve_descriptor:
        index = x1_SsdGetSpuMemManagerBlock();
        if (index >= 0) {
            next = &x1_SsdWork.spu_memory.blocks[index];
            next->flags = SSD_SPU_BLOCK_USED;
            next->type = type;
            next->address = address;
            next->size = size;
            next->next_index = block->next_index;
            block->next_index = index;
            return address;
        }
    }
    return 0;
}

/* Frees the SPU block that starts at address. Returns address, or 0 when no block starts there. */
unsigned int x1_SsdSpuMFree(unsigned int address) {
    SsdSpuMemoryBlock *block = x1_SsdWork.spu_memory.blocks;
    SsdSpuMemoryBlock *previous = 0;
    if (address == 0) {
        return 0;
    }
    for (;;) {
        int next;
        if (block->address == address) {
            if (previous == 0) {
                return 0;
            }
            previous->next_index = block->next_index;
            block->flags = 0;
            block->type = 0;
            block->address = 0;
            block->next_index = 0;
            return address;
        }
        next = block->next_index;
        if (!next) {
            return 0;
        }
        previous = block;
        block = &x1_SsdWork.spu_memory.blocks[next];
    }
}

void x1_SsdSetSpuType(unsigned int address, int type) {
    SsdSpuMemoryBlock *block = x1_SsdGetSpuAddsBlock(address);
    if (block) {
        block->type = type;
    }
}

/* Returns the largest free gap in SPU RAM, in bytes. */
int x1_SsdGetSpuMemoryFree(void) {
    SsdSpuMemoryBlock *block = x1_SsdWork.spu_memory.blocks;
    int largest = 0;
    int end;
    int gap;
    for (;;) {
        int next;
        end = block->address + block->size;
        next = block->next_index;
        if (!next) {
            break;
        }
        block = &x1_SsdWork.spu_memory.blocks[next];
        gap = block->address - end;
        if (largest < gap) {
            largest = gap;
        }
    }
    gap = x1_SsdWork.spu_memory.limit - end;
    if (largest < gap) {
        largest = gap;
    }
    return largest;
}

/* Returns the index of the first unused SPU block descriptor, or -1. */
int x1_SsdGetSpuMemManagerBlock(void) {
    SsdSpuMemoryBlock *block = x1_SsdWork.spu_memory.blocks;
    int index = 0;
    for (; index < SSD_SPU_BLOCK_COUNT; ++index, ++block) {
        if (!block->flags) {
            return index;
        }
    }
    return -1;
}

/* Returns the SPU block that starts at address, or 0. */
SsdSpuMemoryBlock *x1_SsdGetSpuAddsBlock(int address) {
    SsdSpuMemoryBlock *block = x1_SsdWork.spu_memory.blocks;
    for (;;) {
        int next;
        if (block->address == address) {
            return block;
        }
        next = block->next_index;
        if (!next) {
            return 0;
        }
        block = &x1_SsdWork.spu_memory.blocks[next];
    }
}

void x1_SsdDisposeMemoryMap(void *map) {
    x1_SsdDisposePtr(map);
}
