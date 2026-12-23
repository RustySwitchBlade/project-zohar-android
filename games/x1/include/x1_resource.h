/* Memory and limits of the game's resource table.
 *
 * The original kept every loaded resource in one area of 16 MiB: a table of 128 slots
 * described consecutive extents of it, a load went to the first free byte, and a reset
 * from a slot onward moved that byte back. Here every slot owns an allocation of its
 * own in the scope below, and a reset frees the allocations of the slots it clears.
 *
 * The sizes of the table stay those of the original, in the original's bytes: the size
 * of the area given at initialisation, the size of each resource rounded up to 64 with
 * its 16-byte or 96-byte header, and the free rest in the first free slot. Code that
 * compares these numbers decides as the original did. Memory itself sets no limit: a
 * resource that would not have fitted is loaded all the same and counted here. */
#ifndef X1_RESOURCE_H
#define X1_RESOURCE_H

#include "zohar/zmem.h"

#include <stddef.h>

/* The scope of the resource table's memory. Opened on first use. */
ZmemScope *x1_resource_scope(void);
/* Closes the scope: every resource, the work block and a scene archive in memory are
 * gone. The table has to be initialised again before its next use. */
void x1_resource_mem_close(void);
/* A block of the scope, aligned to 64 bytes and zero. Null when the range is full. */
void *x1_resource_alloc(size_t size, const char *tag);
void x1_resource_free(void *block);

/* The checks that the original's fixed sizes produced. */
typedef struct X1ResourceOptions {
    /* A screen that borrows the free part of the area (menu, shop, U.M.N.) and asks for
     * more than is free made the original reload the scene when it closed. The borrowed block
     * never damages a resource here, so the reload is off by default. */
    int reload_after_borrow;
} X1ResourceOptions;
extern X1ResourceOptions x1_resource_options;

/* Number of times that a size went past the original's area since the start: a load or
 * a block larger than the free rest, or a borrow that did not fit. */
unsigned int x1_resource_limit_count(void);
/* Notes one such event. The text says what did not fit. */
void x1_resource_limit_note(const char *format, ...) __attribute__((format(__printf__, 1, 2)));

#endif
