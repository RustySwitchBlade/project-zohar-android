/* The scope of the resource table's memory and the count of its limit events. */
#include "x1_resource.h"

#include "x1_movie.h"
#include "x1_nml.h"
#include "zohar/zlog.h"

#include <stdarg.h>
#include <stdio.h>

#define RESOURCE_ALIGN 64

static ZmemScope *sScope;
static unsigned int sLimitCount;

X1ResourceOptions x1_resource_options = {.reload_after_borrow = 0};

ZmemScope *x1_resource_scope(void) {
    if (!sScope)
        sScope = zmem_scope_open(ZMEM_SCENE, "x1 resources");
    return sScope;
}

void x1_resource_mem_close(void) {
    /* The twins of the models and texture sets go with the memory they were read to. */
    x1_nml_twin_release_all();
    x1_movie_release_all_memory();
    if (sScope) {
        zmem_scope_close(sScope);
        sScope = 0;
    }
}

void *x1_resource_alloc(size_t size, const char *tag) {
    return zmem_alloc(x1_resource_scope(), size, RESOURCE_ALIGN, tag ? tag : "x1 resource");
}

void x1_resource_free(void *block) {
    if (block) {
        x1_nml_twin_release_block(block);
        /* A movie that the game opened from memory (a monitor's small movie) reads the
         * block in place, or keeps its work record there. */
        x1_movie_release_memory(block, zmem_block_size(block));
        zmem_free(block);
    }
}

unsigned int x1_resource_limit_count(void) {
    return sLimitCount;
}

void x1_resource_limit_note(const char *format, ...) {
    char text[256];
    va_list arguments;

    va_start(arguments, format);
    vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);
    sLimitCount++;
    zlog_write(zlog_channel("x1"), ZLOG_WARN, "resource table: %s", text);
}
