#include "common.h"
#include "shared.h"
#include "main/rsrc.h"
#include "main/xgl_cd.h"

/* RsrcItem.kind: a named file entry, or an anonymous allocation keyed by id. */
#define RSRC_KIND_FILE 1
#define RSRC_KIND_ALLOC 2

/* RsrcItem.flags */
#define RSRC_FLAG_MARKED 0x0001
#define RSRC_FLAG_SELECTED 0x0002
#define RSRC_FLAG_INACTIVE 0x8000

/* RSRC_info: the low nibble of `mode` asks for the file path column. The path is cut to this width. */
#define RSRC_INFO_SHOW_PATH_MASK 0xf
#define RSRC_INFO_PATH_WIDTH 22

extern char x1_EWDefaultResourcePath[];
extern const char x1_rsrcBlankText[];
extern const char x1_rsrcDirtyMarkText[];
extern const char x1_dimColorTag[];
extern const char x1_spaceText[];
extern const char x1_grayColorTag[];

extern void x1_DB_pathGetShortPath(char *destination, const char *path, int size);

/* A read of the file layer fills whole sectors. */
#define RSRC_SECTOR 2048

/* These cursors begin at the sentinel used before a resource table is found. */
static int infoIndex;

static int infoLength;

static char *rsrcDefaultPath;

static char *markedSTR[2][2];

static char *selectedSTR[2][2];

static char *unselectedSTR[2][2];

static char *normalSTR[2][2];

static char *markedSTR[2][2] = {{(char *)x1_rsrcDirtyMarkText, (char *)x1_rsrcBlankText},
                                {(char *)x1_rsrcDirtyMarkText, (char *)x1_rsrcBlankText}};

static char *selectedSTR[2][2] = {{(char *)x1_rsrcBlankText, (char *)x1_rsrcBlankText},
                                  {(char *)x1_grayColorTag, (char *)x1_dimColorTag}};

static char *unselectedSTR[2][2] = {{(char *)x1_rsrcBlankText, (char *)x1_rsrcBlankText},
                                    {(char *)x1_dimColorTag, (char *)x1_dimColorTag}};

static char *normalSTR[2][2] = {{(char *)x1_spaceText, (char *)x1_rsrcBlankText},
                                {(char *)x1_spaceText, (char *)x1_rsrcBlankText}};

static int infoIndex = -1;

static int infoLength = -1;

const char x1_rsrcBlankText[8] = "";

const char x1_rsrcDirtyMarkText[8] = "*";

/* Text: {color #404040} */
const char x1_dimColorTag[8] = "\014@@@";

/* Text: {color #808080} */
const char x1_grayColorTag[8] = "\014\200\200\200";

const char x1_spaceText[4] = " ";

static char *rsrcDefaultPath = x1_EWDefaultResourcePath;

/* Sets the key of an item to a number. The other members of the key are cleared with it. */
static void set_key_value(RsrcItem *item, u32 value) {
    item->key.owner = 0;
    item->key.name = 0;
    item->key.value = value;
    item->key_type = RSRC_KEY_VALUE;
}

/* Clears the key of every item whose key equals source and marks those items inactive. */
void x1_RSRC_inactiveSource(RsrcManager *manager, int source) {
    u16 count = manager->item_count;
    int index = 0;
    RsrcItem *item = manager->items;

    if (count != 0) {
        do {
            if (item->key_type == RSRC_KEY_VALUE && item->key.value == (u32)source) {
                set_key_value(item, 0);
                item->flags |= RSRC_FLAG_INACTIVE;
            }
            index++;
            item++;
        } while (index < manager->item_count);
    }
}

/* The same for the items that owner allocated with RSRC_allocOwner. */
void x1_RSRC_inactiveOwner(RsrcManager *manager, const void *owner) {
    u16 count = manager->item_count;
    int index = 0;
    RsrcItem *item = manager->items;

    if (count != 0) {
        do {
            if (item->key_type == RSRC_KEY_OWNER && item->key.owner == owner) {
                set_key_value(item, 0);
                item->flags |= RSRC_FLAG_INACTIVE;
            }
            index++;
            item++;
        } while (index < manager->item_count);
    }
}

/*
 * Initialises a resource arena in memory. The manager sits at the end of the
 * block, the item table of item_capacity slots just below it, and the heap
 * grows upward from the start.
 */
RsrcManager *x1_RSRC_create(void *memory, u32 memory_size, int item_capacity) {
    RsrcManager *manager;

    memset(memory, 0, memory_size);
    /* The manager and the item table hold pointers and need a place that suits them. The
     * memory itself is expected to start at a multiple of 16, as every allocation does. */
    memory_size &= ~(u32)15;
    manager = (RsrcManager *)((char *)memory + memory_size - sizeof(RsrcManager));
    manager->heap_cursor = manager->heap_origin = memory;
    manager->heap_bound = memory_size - item_capacity * sizeof(RsrcItem) - sizeof(RsrcManager);
    manager->items = (RsrcItem *)manager - item_capacity;
    manager->item_capacity = item_capacity;
    manager->item_count = 0;
    return manager;
}

void x1_RSRC_setPrintParam(int index, int length) {
    infoIndex = index;
    infoLength = length;
}

/*
 * Walks the item range set by RSRC_setPrintParam, assembling each item's mark
 * strings (chosen by mode) and, for files when path display is on, its short
 * path. Nothing is printed. Then resets the range.
 */
int x1_RSRC_info(RsrcManager *manager, int mode) {
    char line[128];
    char marks[128];
    char path[128];
    int show_path = mode & RSRC_INFO_SHOW_PATH_MASK;
    int first = infoIndex;
    int length = infoLength;
    int last;
    int index;
    RsrcItem *item;

    if (first < 0) {
        first = 0;
    }
    if (length < 0) {
        last = manager->item_count;
    } else {
        last = first + length;
        if (manager->item_count < last) {
            last = manager->item_count;
        }
    }
    if (first < 0 || first >= manager->item_count) {
        first = 0;
    }
    index = first;
    while (index < last) {
        marks[0] = 0;
        line[0] = 0;
        item = manager->items + index;
        index++;
        if (item->flags & RSRC_FLAG_SELECTED) {
            strcat(line, selectedSTR[mode][0]);
            strcat(marks, selectedSTR[mode][1]);
        } else {
            strcat(line, unselectedSTR[mode][0]);
            strcat(marks, unselectedSTR[mode][1]);
        }
        if (item->flags & RSRC_FLAG_MARKED) {
            strcat(line, markedSTR[mode][0]);
            strcat(marks, markedSTR[mode][1]);
        } else {
            strcat(line, normalSTR[mode][0]);
            strcat(marks, normalSTR[mode][1]);
        }
        if (item->kind == RSRC_KIND_FILE && show_path != 0) {
            x1_DB_pathGetShortPath(path, item->key.name, RSRC_INFO_PATH_WIDTH);
        }
    }
    infoIndex = -1;
    infoLength = -1;
    return 0;
}

char *x1_RSRC_getDefaultPath(void) {
    return rsrcDefaultPath;
}

char *x1_RSRC_setDefaultPath(char *path) {
    rsrcDefaultPath = path;
    return path;
}

/* Empties the arena: resets the heap cursor, the item count and the flags of every item slot. */
void x1_RSRC_init(RsrcManager *manager) {
    u16 *item_flags;
    int index = 0;

    manager->heap_cursor = manager->heap_origin;
    manager->item_count = 0;

    if (manager->item_capacity != 0) {
        item_flags = &manager->items->flags;
        do {
            *item_flags = 0;
            index++;
            item_flags += sizeof(RsrcItem) / sizeof(*item_flags);
        } while (index < manager->item_capacity);
    }
}

/* Returns 0 when size more bytes fit in the heap, 1 when they do not. */
int x1_RSRC_check(RsrcManager *manager, int size) {
    if ((u32)((manager->heap_cursor + size) - manager->heap_origin) < manager->heap_bound) {
        return 0;
    }
    return 1;
}

/*
 * Allocates size zeroed bytes, rounded up to 16, reusing an inactive item
 * when one is large enough. key is stored with the item.
 */
void *x1_RSRC_alloc(RsrcManager *manager, u32 size, int key) {
    RsrcItem *item = x1_RSRC_getDirtyItem(manager, size);

    if (item == 0) {
        u32 aligned;

        if (manager->item_count >= manager->item_capacity) {
            item = x1_RSRC_getDirtyItem(manager, 0);
            if (item == 0) {
                x1_RSRC_info(manager, 0);
            }
        } else {
            item = manager->items + manager->item_count++;
        }
        if (x1_RSRC_check(manager, size)) {
            x1_RSRC_info(manager, 0);
        }
        aligned = (size + 15) >> 4 << 4;
        item->data = manager->heap_cursor;
        item->size = aligned;
        manager->heap_cursor += aligned;
    }
    set_key_value(item, key);
    item->flags = 0;
    item->kind = RSRC_KIND_ALLOC;
    memset(item->data, 0, item->size);
    return item->data;
}

void *x1_RSRC_allocOwner(RsrcManager *manager, u32 size, const void *owner) {
    void *data = x1_RSRC_alloc(manager, size, 0);
    RsrcItem *item = x1_RSRC_getItem(manager, data);

    if (item != 0) {
        item->key.owner = owner;
        item->key_type = RSRC_KEY_OWNER;
    }
    return data;
}

/* Returns the data of the file item whose name starts with name, or 0. */
void *x1_RSRC_searchFile(RsrcManager *manager, char *name) {
    int index = 0;
    u16 count = manager->item_count;
    int length = strlen(name);
    RsrcItem *item = manager->items;

    if (count != 0) {
        do {
            if (item->kind == RSRC_KIND_FILE && strncmp(item->key.name, name, length) == 0) {
                return item->data;
            }
            index++;
            item++;
        } while (index < count);
    }
    return 0;
}

static int isLeave(RsrcItem *item, int mode) {
    return item->flags & RSRC_FLAG_SELECTED;
}

/*
 * Compacts the arena: selected items are moved down to the heap origin and
 * packed in the item table, and every other item is dropped.
 */
void x1_RSRC_dispose(RsrcManager *manager, int mode) {
    RsrcItem *item = manager->items;
    u16 count = manager->item_count;
    char *dst = manager->heap_origin;
    int index;
    int live;

    for (index = 0; index < count; index++, item++) {
        if (isLeave(item, mode)) {
            if (dst != item->data) {
                memcpy(dst, item->data, item->size);
                /* The name of a file item lies behind its data and moves with it. */
                if (item->kind == RSRC_KIND_FILE) {
                    ptrdiff_t offset = item->key.name - item->data;

                    item->data = dst;
                    item->key.name = dst + offset;
                }
            }
            dst += item->size;
        } else {
            item->data = 0;
        }
    }
    manager->heap_cursor = dst;

    live = 0;
    item = manager->items;
    for (index = 0; index < count; index++, item++) {
        if (item->data != 0) {
            RsrcItem *slot = manager->items;
            int slot_index = 0;

            for (; slot_index < count; slot_index++, slot++) {
                if (slot->data == 0) {
                    break;
                }
            }
            if (slot_index < index) {
                *slot = *item;
                memset(item, 0, sizeof(RsrcItem));
                slot->flags = 0;
            }
            item->flags = 0;
            live++;
        } else {
            item->flags = 0;
        }
    }
    manager->item_count = live;
}

RsrcItem *x1_RSRC_getItemID(RsrcManager *manager, int id) {
    u16 count = manager->item_count;
    RsrcItem *item = manager->items;
    int index = 0;

    if (count != 0) {
        do {
            if (item->item_id == id)
                return item;
            index++;
            item++;
        } while (index < count);
    }
    return 0;
}

RsrcItem *x1_RSRC_getItem2(RsrcManager *manager, u32 key) {
    u16 count = manager->item_count;
    RsrcItem *item = manager->items;
    int index = 0;

    if (count != 0) {
        do {
            if (item->key_type == RSRC_KEY_VALUE && item->key.value == key)
                return item;
            index++;
            item++;
        } while (index < count);
    }
    return 0;
}

RsrcItem *x1_RSRC_getItem(RsrcManager *manager, void *data) {
    int index;
    u16 count = manager->item_count;
    RsrcItem *item = manager->items;

    if (data == 0)
        return 0;

    for (index = 0; index < count; index++) {
        if (item->data == data)
            return item;
        item++;
    }
    return 0;
}

/*
 * Loads path + file_name into the heap as a file item, unless a file of that
 * name is already loaded. Returns its data, or 0 when it cannot be found or
 * does not fit.
 *
 * The original opened the file through the development kit's own file calls,
 * which reached the developers' machines and not the disc. The file comes
 * from the game's file layer here. A read of that layer fills whole sectors,
 * so the file has to fit with its size rounded up to one.
 */
void *x1_RSRC_loadFileSub(RsrcManager *manager, char *path, char *file_name) {
    char buffer[1024];
    char *data;
    void *found;
    int size;
    int blocks;
    int name_length;
    int name_blocks;
    RsrcItem *item;

    found = x1_RSRC_searchFile(manager, file_name);
    if (found != 0) {
        return found;
    }

    /* The original wrote the item behind the table when the table was full. */
    if (manager->item_count >= manager->item_capacity) {
        return 0;
    }
    snprintf(buffer, sizeof(buffer), "%s%s", path, file_name);
    data = manager->heap_cursor;
    size = x1_xglCdGetFileSize(buffer);
    if (size < 0) {
        return 0;
    }
    name_length = strlen(file_name);
    name_blocks = (name_length + 16) / 16;
    if (x1_RSRC_check(manager, ((size + RSRC_SECTOR - 1) & -RSRC_SECTOR) + name_blocks * 16)) {
        return 0;
    }
    if (size != 0 && x1_xglCdReadFile(buffer, data, 0, 1) < 0) {
        return 0;
    }

    blocks = (size + 15) / 16;
    manager->heap_cursor += blocks * 16;
    strcpy(manager->heap_cursor, file_name);
    item = manager->items + manager->item_count;
    item->kind = RSRC_KIND_FILE;
    item->data = data;
    item->flags = 0;
    item->key.owner = 0;
    item->key.name = manager->heap_cursor;
    item->key_type = RSRC_KEY_NAME;
    item->size = (blocks + name_blocks) * 16;
    manager->heap_cursor += name_blocks * 16;
    manager->item_count++;
    return data;
}

void *x1_RSRC_loadFile2(RsrcManager *manager, char *path, char *file_name) {
    return x1_RSRC_loadFileSub(manager, path, file_name);
}

void *x1_RSRC_loadFile(RsrcManager *manager, char *file_name) {
    return x1_RSRC_loadFile2(manager, rsrcDefaultPath, file_name);
}

/*
 * Finds an inactive item to reuse. size 0 returns the smallest inactive item.
 * Otherwise the first inactive item with at least size bytes, or 0.
 */
RsrcItem *x1_RSRC_getDirtyItem(RsrcManager *manager, u32 size) {
    int index;
    u16 count = manager->item_count;
    RsrcItem *item = manager->items;

    if (size == 0) {
        RsrcItem *best = 0;
        u32 best_size = -1;

        if (count != 0) {
            index = count;
            do {
                if ((item->flags & RSRC_FLAG_INACTIVE) && item->size <= best_size) {
                    best_size = item->size;
                    best = item;
                }
                index--;
                item++;
            } while (index != 0);
        }
        return best;
    }
    for (index = 0; index < count; index++) {
        if ((item->flags & RSRC_FLAG_INACTIVE) && item->size >= size) {
            return item;
        }
        item++;
    }
    return 0;
}
