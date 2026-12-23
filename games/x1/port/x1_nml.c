/* Frame memory, pointer check and twin table of the model library. See x1_nml.h. */
#include "x1_nml.h"
#include "x1_effect_image.h"

#include "x1_buttons.h"
#include "x1_files.h"
#include "engine/zgs_loaded.h"
#include "x1_frame.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zr_scene.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Frame memory ---- */

#define FRAME_FIRST_PIECE ((size_t)1 << 20)

static ZmemScope *sScope;
static ZmemLinear *sFrame[2];
static size_t sUsed[2];
static int sCurrent;

static ZmemLinear *frame_memory(void) {
    if (!sScope) {
        sScope = zmem_scope_open(ZMEM_PROCESS, "x1 model library");
        if (!sScope)
            return NULL;
    }
    if (!sFrame[sCurrent])
        sFrame[sCurrent] = zmem_linear_create(sScope, FRAME_FIRST_PIECE, "x1 model frame records");
    return sFrame[sCurrent];
}

void *x1_nml_frame_alloc(size_t size) {
    ZmemLinear *memory = frame_memory();
    void *block;

    if (!memory)
        return NULL;
    if (size == 0)
        size = 16;
    block = zmem_linear_alloc(memory, size, 16);
    if (block)
        sUsed[sCurrent] += size;
    return block;
}

void *x1_nml_frame_copy(const void *data, size_t size) {
    void *block = x1_nml_frame_alloc(size);

    if (block)
        memcpy(block, data, size);
    return block;
}

static void close_released(void);

static void buttons_sync(void);

void x1_nml_frame_flip(void) {
    close_released();
    buttons_sync();
    sCurrent ^= 1;
    if (sFrame[sCurrent])
        zmem_linear_reset(sFrame[sCurrent], 0);
    sUsed[sCurrent] = 0;
}

size_t x1_nml_frame_used(void) {
    return sUsed[sCurrent];
}

/* ---- Pointer check ---- */

int x1_nml_data_pointer_ok(const void *data) {
    const unsigned char *base = zmem_range_base();
    const unsigned char *bytes = data;
    uintptr_t address = (uintptr_t)data;

    if (!data || !base)
        return 0;
    if ((uintptr_t)bytes < (uintptr_t)base || (uintptr_t)bytes - (uintptr_t)base >= zmem_range_size())
        return 0;
    return (address & 0xf) == 0;
}

/* ---- Twin table ---- */

/* Open addressing with linear probing and backward-shift deletion (Knuth Algorithm R)
 * so removed entries never leave tombstones behind and probe chains stay short. */
#define TWIN_SLOTS 4096

typedef struct TwinEntry {
    const void *game_data; /* null: empty slot */
    void *twin;
} TwinEntry;

static TwinEntry sTwins[TWIN_SLOTS];

static unsigned twin_hash(const void *game_data) {
    uintptr_t address = (uintptr_t)game_data >> 4;

    return (unsigned)((address * (uintptr_t)0x9E3779B97F4A7C15ull) >> 20) & (TWIN_SLOTS - 1);
}

int x1_nml_twin_set(const void *game_data, void *twin) {
    unsigned slot;
    unsigned probe;

    if (!game_data)
        return -1;
    if (!twin) {
        x1_nml_twin_remove(game_data);
        return 0;
    }
    slot = twin_hash(game_data);
    for (probe = 0; probe < TWIN_SLOTS; probe++) {
        TwinEntry *entry = &sTwins[(slot + probe) & (TWIN_SLOTS - 1)];

        if (!entry->game_data) {
            entry->game_data = game_data;
            entry->twin = twin;
            return 0;
        }
        if (entry->game_data == game_data) {
            entry->twin = twin;
            return 0;
        }
    }
    return -1;
}

void x1_nml_twin_remove(const void *game_data) {
    const unsigned mask = TWIN_SLOTS - 1;
    unsigned slot;
    unsigned probe;

    if (!game_data)
        return;
    slot = twin_hash(game_data);
    for (probe = 0; probe < TWIN_SLOTS; probe++) {
        unsigned hole = (slot + probe) & mask;
        TwinEntry *entry = &sTwins[hole];

        if (!entry->game_data)
            return;
        if (entry->game_data == game_data) {
            unsigned curr = hole;

            entry->game_data = NULL;
            entry->twin = NULL;
            for (;;) {
                unsigned home;

                curr = (curr + 1u) & mask;
                if (!sTwins[curr].game_data)
                    return;
                home = twin_hash(sTwins[curr].game_data);
                /* Shift curr back to hole iff hole lies cyclically in [home, curr). */
                if (((hole - home) & mask) < ((curr - home) & mask)) {
                    sTwins[hole] = sTwins[curr];
                    sTwins[curr].game_data = NULL;
                    sTwins[curr].twin = NULL;
                    hole = curr;
                }
            }
        }
    }
}

void *x1_nml_twin_get(const void *game_data) {
    unsigned slot;
    unsigned probe;

    if (!game_data)
        return NULL;
    slot = twin_hash(game_data);
    for (probe = 0; probe < TWIN_SLOTS; probe++) {
        const TwinEntry *entry = &sTwins[(slot + probe) & (TWIN_SLOTS - 1)];

        if (!entry->game_data)
            return NULL;
        if (entry->game_data == game_data)
            return entry->twin;
    }
    return NULL;
}

/* ---- Twins of the files the game reads ---- */

enum { TWIN_MODEL = 0, TWIN_SET = 1 };

typedef struct FileTwin {
    const void *data;  /* the game data the twin is registered for */
    const void *block; /* the memory block that holds it */
    void *twin;
    int kind;
    int resident;   /* data of the whole session (x1_nml_twin_register_resident) */
    char path[288]; /* the pack path the twin was opened from, without "twin:" */
    /* The Xbox buttons of a texture set's pictures (buttons_sync): looked for once
     * (buttons_checked), the indices of the pictures that show buttons with their painted
     * pixels, and whether the set's images show those now. */
    int buttons_checked;
    int buttons_shown;
    int buttons_count;
    uint32_t *buttons_index;
    unsigned char **buttons_rgba;
} FileTwin;

static FileTwin *sFileTwins;
static int sFileTwinCount;
static int sFileTwinCapacity;
/* Set while x1_nml_twin_register_resident registers. */
static int sRegisterResident;

/* Twins taken out of the table, closed at the next frame flip. */
static FileTwin *sReleased;
static int sReleasedCount;
static int sReleasedCapacity;

static int twin_log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x1.nml");
    return channel;
}

static int grow(FileTwin **list, int *capacity, int needed) {
    FileTwin *bigger;
    int size;

    if (needed <= *capacity)
        return 0;
    size = *capacity ? *capacity * 2 : 64;
    while (size < needed)
        size *= 2;
    bigger = realloc(*list, (size_t)size * sizeof(FileTwin));
    if (!bigger)
        return -1;
    *list = bigger;
    *capacity = size;
    return 0;
}

static void close_twin(const FileTwin *entry) {
    int i;

    if (entry->kind == TWIN_MODEL)
        zr_model_close(entry->twin);
    else
        zr_texture_set_close(entry->twin);
    for (i = 0; i < entry->buttons_count; i++)
        free(entry->buttons_rgba[i]);
    free(entry->buttons_rgba);
    free(entry->buttons_index);
}

static void close_released(void) {
    int i;

    for (i = 0; i < sReleasedCount; i++)
        close_twin(&sReleased[i]);
    sReleasedCount = 0;
}

/* ---- The Xbox buttons in the pictures of the texture sets (x1_buttons.h) ----
 * PORT: the models draw the pictures of their sets themselves, so the pictures that show the
 * console's buttons (the card game's button pictures) are painted once and the set's own images
 * show the painted pixels while the Xbox set is chosen, and the twin's pixels again when the
 * console's set is chosen. The painted images are the twins "<path>#xbox" for mods. */

#define TWIN_RECORD_HEADER 32
#define TWIN_RECORD_SIZE 48

static unsigned int twin_u16(const unsigned char *p) {
    return (unsigned int)p[0] | (unsigned int)p[1] << 8;
}

static unsigned int twin_u32(const unsigned char *p) {
    return twin_u16(p) | twin_u16(p + 2) << 16;
}

/* Calls back for each picture of the set's twin: index, window values, pixels. */
typedef void (*TwinPicture)(FileTwin *entry, uint32_t index, const unsigned char *record, const unsigned char *rgba);

static int twin_pictures(FileTwin *entry, TwinPicture picture) {
    const ZGameRunArgs *session = x1_frame_session();
    ZfsSystem *files = session && session->files ? session->files : x1_files_system();
    unsigned char key[16];
    const void *twin = 0;
    const unsigned char *bytes;
    size_t size = 0;
    uint32_t count, i;

    if (!files)
        return -1;
    zr_texture_set_key(entry->twin, key);
    if (zfs_twin_open(files, key, &twin, &size) != 0)
        return -1;
    bytes = twin;
    count = size >= TWIN_RECORD_HEADER ? twin_u32(bytes + 28) : 0;
    if (count > (size - TWIN_RECORD_HEADER) / TWIN_RECORD_SIZE)
        count = 0;
    for (i = 0; i < count; i++) {
        const unsigned char *record = bytes + TWIN_RECORD_HEADER + (size_t)i * TWIN_RECORD_SIZE;
        const size_t offset = twin_u32(record + 16);
        const size_t pixel_bytes = (size_t)twin_u16(record) * twin_u16(record + 2) * 4;

        if (twin_u32(record + 4) == 3u && pixel_bytes > 0 && offset <= size && size - offset >= pixel_bytes)
            picture(entry, i, record, bytes + offset);
    }
    zfs_twin_release(files, twin);
    return 0;
}

static void paint_picture(FileTwin *entry, uint32_t index, const unsigned char *record, const unsigned char *rgba) {
    const int width = (int)twin_u16(record), height = (int)twin_u16(record + 2);
    const int left = (int)twin_u16(record + 40), top = (int)twin_u16(record + 42);
    const unsigned int base = twin_u32(record + 32), palette = twin_u32(record + 44);
    const size_t bytes = (size_t)width * height * 4;
    unsigned char *copy;
    uint32_t *indices;
    unsigned char **pixels;

    if (!x1_buttons_picture_part(entry->path, base, palette, left, top, left + width, top + height))
        return;
    copy = malloc(bytes);
    if (!copy)
        return;
    memcpy(copy, rgba, bytes);
    if (x1_buttons_paint(entry->path, base, palette, left, top, width, height, copy) == 0) {
        free(copy);
        return;
    }
    indices = realloc(entry->buttons_index, (size_t)(entry->buttons_count + 1) * sizeof(*indices));
    if (indices)
        entry->buttons_index = indices;
    pixels = realloc(entry->buttons_rgba, (size_t)(entry->buttons_count + 1) * sizeof(*pixels));
    if (pixels)
        entry->buttons_rgba = pixels;
    if (!indices || !pixels) {
        free(copy);
        return;
    }
    entry->buttons_index[entry->buttons_count] = index;
    entry->buttons_rgba[entry->buttons_count++] = copy;
}

static void show_picture(FileTwin *entry, uint32_t index, const unsigned char *record, const unsigned char *rgba) {
    char window[96];
    char path[300];
    ZrTwinImage twin;
    int i;

    for (i = 0; i < entry->buttons_count; i++) {
        ZrImage *image;
        const char *own = zr_texture_set_path(entry->twin);

        if (entry->buttons_index[i] != index)
            continue;
        image = zr_texture_set_image(entry->twin, index);
        if (!image)
            return;
        snprintf(window, sizeof(window), "base 0x%X width %u format 0x%02X x %u y %u palette 0x%X",
                 twin_u32(record + 32), twin_u16(record + 36), twin_u16(record + 38), twin_u16(record + 40),
                 twin_u16(record + 42), twin_u32(record + 44));
        twin.index = (int)index;
        twin.window = window;
        if (entry->buttons_shown) {
            static const char *const kSuffixes[4] = {"", "#xbox", "#swap", "#xbox-swap"};
            snprintf(path, sizeof(path), "%s%s", own && own[0] ? own : entry->path,
                     kSuffixes[entry->buttons_shown & 3]);
            twin.path = path;
            zr_image_update_twin(image, entry->buttons_rgba[i], &twin);
        } else {
            twin.path = own && own[0] ? own : 0;
            zr_image_update_twin(image, rgba, &twin);
        }
        return;
    }
}

static void buttons_sync(void) {
    const int xbox = x1_buttons_xbox();
    static int shown;
    int i;

    if (!xbox && !shown)
        return;
    shown = 0;
    for (i = 0; i < sFileTwinCount; i++) {
        FileTwin *entry = &sFileTwins[i];

        if (entry->kind != TWIN_SET)
            continue;
        if (xbox && entry->buttons_checked != xbox) {
            int k;
            if (entry->buttons_count > 0 && entry->buttons_shown) {
                entry->buttons_shown = 0;
                twin_pictures(entry, show_picture);
            }
            for (k = 0; k < entry->buttons_count; k++)
                free(entry->buttons_rgba[k]);
            free(entry->buttons_rgba);
            free(entry->buttons_index);
            entry->buttons_rgba = 0;
            entry->buttons_index = 0;
            entry->buttons_count = 0;
            entry->buttons_checked = xbox;
            twin_pictures(entry, paint_picture);
        }
        if (entry->buttons_count > 0 && entry->buttons_shown != xbox) {
            entry->buttons_shown = xbox;
            twin_pictures(entry, show_picture);
        }
        shown |= entry->buttons_shown;
    }
}

static void release(int index) {
    FileTwin *entry = &sFileTwins[index];

    if (x1_nml_twin_get(entry->data) == entry->twin)
        x1_nml_twin_remove(entry->data);
    if (grow(&sReleased, &sReleasedCapacity, sReleasedCount + 1) == 0)
        sReleased[sReleasedCount++] = *entry;
    else
        close_twin(entry);
    sFileTwins[index] = sFileTwins[--sFileTwinCount];
}

static void add(const void *data, void *twin, int kind, const char *path) {
    int i;

    /* Data read again to the same place replaces its twin. */
    for (i = 0; i < sFileTwinCount; i++) {
        if (sFileTwins[i].data == data) {
            release(i);
            break;
        }
    }
    if (grow(&sFileTwins, &sFileTwinCapacity, sFileTwinCount + 1) != 0 || x1_nml_twin_set(data, twin) != 0) {
        FileTwin lost = {.data = data, .twin = twin, .kind = kind};

        zlog_write(twin_log_channel(), ZLOG_ERROR, "the twin table is full");
        close_twin(&lost);
        return;
    }
    memset(&sFileTwins[sFileTwinCount], 0, sizeof(sFileTwins[sFileTwinCount]));
    sFileTwins[sFileTwinCount].data = data;
    sFileTwins[sFileTwinCount].block = zmem_block_base(data);
    sFileTwins[sFileTwinCount].twin = twin;
    sFileTwins[sFileTwinCount].kind = kind;
    sFileTwins[sFileTwinCount].resident = sRegisterResident;
    snprintf(sFileTwins[sFileTwinCount].path, sizeof(sFileTwins[sFileTwinCount].path), "%s", path);
    sFileTwinCount++;
}

static int has_suffix(const char *path, const char *suffix) {
    size_t length = strlen(path);
    size_t suffix_length = strlen(suffix);
    size_t i;

    if (length < suffix_length)
        return 0;
    for (i = 0; i < suffix_length; i++) {
        char c = path[length - suffix_length + i];

        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (c != suffix[i])
            return 0;
    }
    return 1;
}

/* The pack path of a name of the game's file layer, by the rule of its lookup: a name that
 * starts with a backslash is taken as it is after it, in any other name each '/' becomes a
 * backslash. */
static int pack_path(char *out, size_t size, const char *name) {
    int convert = name[0] != '\\';
    size_t i;

    if (!convert)
        name++;
    if (strlen(name) >= size)
        return -1;
    for (i = 0; name[i]; i++)
        out[i] = convert && name[i] == '/' ? '\\' : name[i];
    out[i] = 0;
    return 0;
}

/* Opens and registers the twin of "twin:<path>" for data, a model when is_model is set and a
 * texture set otherwise. path is a pack path. image_path, when not null, is the game path by which
 * the images of the texture sets are replaced in place of path (zr_texture_set_set_path), empty for
 * none. */
static void register_twin(const char *path, int is_model, const void *data, const char *image_path) {
    const ZGameRunArgs *session = x1_frame_session();
    /* A twin found by the key of an effect file's bytes has no game path of its own. */
    if (!image_path && strncmp(path, "effect:", 7) == 0)
        image_path = "";
    ZfsSystem *files = session && session->files ? session->files : x1_files_system();
    char entry[300];

    if (!session || !session->render || !files || !data)
        return;
    if (is_model) {
        ZrModel *model = zr_model_open_path(session->render, files, path);
        uint32_t set_offset;

        if (!model)
            return;
        add(data, model, TWIN_MODEL, path);
        /* A model with a texture set of its own: the offset of the set at +0x6c, as the
         * model library reads it. */
        memcpy(&set_offset, (const unsigned char *)data + 0x6c, sizeof(set_offset));
        if (set_offset - 1u <= 0x7ffffeu) {
            ZfsFile *probe;

            snprintf(entry, sizeof(entry), "twin:%s#set", path);
            probe = zfs_open(files, entry);
            if (probe) {
                ZrTextureSet *set;

                zfs_close(probe);
                snprintf(entry, sizeof(entry), "%s#set", path);
                set = zr_texture_set_open_path(session->render, files, entry);
                if (set && image_path) {
                    snprintf(entry, sizeof(entry), "%s#set", image_path);
                    zr_texture_set_set_path(set, image_path[0] ? entry : 0);
                    snprintf(entry, sizeof(entry), "%s#set", path);
                }
                if (set)
                    add((const unsigned char *)data + set_offset, set, TWIN_SET, entry);
            }
        }
    } else {
        ZrTextureSet *set = zr_texture_set_open_path(session->render, files, path);

        if (set && image_path)
            zr_texture_set_set_path(set, image_path);
        if (set)
            add(data, set, TWIN_SET, path);
    }
}

void x1_nml_twin_register_file(const char *game_path, const void *data) {
    char path[256];

    if (!game_path || pack_path(path, sizeof(path), game_path) != 0)
        return;
    if (has_suffix(path, ".lex"))
        register_twin(path, 1, data, 0);
    else if (has_suffix(path, ".xtx"))
        register_twin(path, 0, data, 0);
}

void x1_nml_note_member(const char *archive_path, int member, const void *data, size_t size) {
    char archive[256];
    char path[280];

    if (!archive_path || member < 0 || pack_path(archive, sizeof(archive), archive_path) != 0)
        return;
    snprintf(path, sizeof(path), "%s#%d", archive, member);
    zgs_loaded_note(data, size, path);
}

void x1_nml_twin_register_member(const char *archive_path, int member, const char *game_path, const void *data) {
    char archive[256];
    char path[280];
    int is_model;

    if (!archive_path || !game_path || member < 0 || pack_path(archive, sizeof(archive), archive_path) != 0)
        return;
    if (has_suffix(game_path, ".lex"))
        is_model = 1;
    else if (has_suffix(game_path, ".xtx"))
        is_model = 0;
    else
        return;
    snprintf(path, sizeof(path), "%s#%d", archive, member);
    register_twin(path, is_model, data, 0);
}

/* The header of an effect file, which the game leaves as it read it. */
#define EFFECT_HEADER_BYTES 0x40

void x1_nml_twin_register_effect_chunk_keyed(const void *file, uint64_t file_key, size_t chunk_offset, int is_model,
                                             const void *data) {
    const ZGameRunArgs *session = x1_frame_session();
    char path[64];
    char file_path[ZGS_LOADED_PATH_BYTES];
    char image_path[ZGS_LOADED_PATH_BYTES + 24];

    if (!file || !data)
        return;
    snprintf(path, sizeof(path), "effect:%016llx#%zu", (unsigned long long)file_key, chunk_offset);
    /* The images of the chunk are replaced by the game path of the effect file and the chunk's place
     * in it. */
    image_path[0] = 0;
    if (session && zr_context_images_named(session->render) &&
        zgs_loaded_path(session->files, file, EFFECT_HEADER_BYTES, file_path, sizeof(file_path)) == 0)
        snprintf(image_path, sizeof(image_path), "%s@%zu", file_path, chunk_offset);
    register_twin(path, is_model != 0, data, image_path);
}

void x1_nml_twin_register_effect_chunk(const void *file, size_t chunk_offset, int is_model, const void *data) {
    if (!file || !data)
        return;
    x1_nml_twin_register_effect_chunk_keyed(file, x1_effect_file_key(file), chunk_offset, is_model, data);
}

void x1_nml_twin_release_data(const void *data) {
    const void *embedded = 0;
    int i = 0;

    if (!data)
        return;
    while (i < sFileTwinCount) {
        if (sFileTwins[i].data == data) {
            /* A model's own set was registered for its place inside the model (+0x6c). */
            if (sFileTwins[i].kind == TWIN_MODEL) {
                uint32_t set_offset;

                memcpy(&set_offset, (const unsigned char *)data + 0x6c, sizeof(set_offset));
                if (set_offset - 1u <= 0x7ffffeu)
                    embedded = (const unsigned char *)data + set_offset;
            }
            release(i);
        } else {
            i++;
        }
    }
    if (embedded)
        x1_nml_twin_release_data(embedded);
}

void x1_nml_twin_register_copy(const void *from, const void *to) {
    char path[288];
    int kind = -1;
    int i;

    if (!from || !to || from == to)
        return;
    zgs_loaded_note_copy(from, to);
    for (i = 0; i < sFileTwinCount; i++) {
        if (sFileTwins[i].data == from) {
            snprintf(path, sizeof(path), "%s", sFileTwins[i].path);
            kind = sFileTwins[i].kind;
            break;
        }
    }
    if (kind < 0 || path[0] == 0)
        return;
    /* A model registers the set embedded in it again from its new place. The images keep the game
     * path they are replaced by. */
    register_twin(path, kind == TWIN_MODEL, to, kind == TWIN_SET ? zr_texture_set_path(sFileTwins[i].twin) : 0);
}

void x1_nml_twin_release_block(const void *block) {
    int i = 0;

    while (i < sFileTwinCount) {
        if (sFileTwins[i].block == block)
            release(i);
        else
            i++;
    }
}

void x1_nml_twin_release_range(const void *start, size_t size) {
    const unsigned char *low = start;
    int i = 0;

    if (!start)
        return;
    while (i < sFileTwinCount) {
        const unsigned char *data = sFileTwins[i].data;

        if (data >= low && (size_t)(data - low) < size)
            release(i);
        else
            i++;
    }
}

void x1_nml_twin_register_resident(const char *game_path, const void *data) {
    sRegisterResident = 1;
    x1_nml_twin_register_file(game_path, data);
    sRegisterResident = 0;
}

void x1_nml_twin_release_all(void) {
    int i = 0;

    while (i < sFileTwinCount) {
        if (!sFileTwins[i].resident)
            release(i);
        else
            i++;
    }
}

int x1_nml_twin_file_count(void) {
    return sFileTwinCount;
}

const char *x1_nml_twin_file_path(int index, const void **data) {
    if (index < 0 || index >= sFileTwinCount)
        return NULL;
    if (data)
        *data = sFileTwins[index].data;
    return sFileTwins[index].path;
}

const char *x1_nml_twin_set_path(const unsigned char key[16]) {
    int i;
    for (i = 0; i < sFileTwinCount; i++) {
        uint8_t own[16];
        if (sFileTwins[i].kind != TWIN_SET || sFileTwins[i].twin == NULL)
            continue;
        zr_texture_set_key((const ZrTextureSet *)sFileTwins[i].twin, own);
        if (memcmp(own, key, sizeof(own)) == 0)
            return sFileTwins[i].path;
    }
    return NULL;
}
