/* The twins of the models and texture files the game holds in memory, see x3_models.h. */
#include "x3_models.h"

#include "engine/zgs_loaded.h"
#include "x3_files.h"
#include "x3_frame.h"
#include "x3_symbols.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MODEL_SLOTS 256
#define MODEL_HASH_SIZE 512
#define SET_SLOTS 512
#define SET_HASH_SIZE 1024
#define KEY_BYTES 16
/* The parts of the two headers that say what a file is: a model's +0x10..+0x80 bytes, a
 * texture file's 0x90. An address that holds other bytes than before holds another file. */
#define MODEL_HEADER_OFFSET 0x10
#define MODEL_HEADER_SLICE 0x70
#define MODEL_SIZE_OFFSET 0x0c
#define TEXTURE_HEADER_BYTES 0x90
#define TEXTURE_SIZE_OFFSET 0x08
#define TEXTURE_SET_SLOTS 32

typedef struct ModelSlot {
    const void *address;
    unsigned char header[MODEL_HEADER_SLICE]; /* raw bytes +0x10..+0x80 to detect reuse without hashing */
    ZrModel *model;                           /* null: looked for and not found */
    ZrContext *context;
    uint64_t used;
} ModelSlot;

typedef struct SetSlot {
    const void *address;
    unsigned int set;
    unsigned char header[TEXTURE_HEADER_BYTES]; /* raw bytes +0x00..+0x90 to detect reuse without hashing */
    unsigned char key[KEY_BYTES];
    ZrTextureSet *textures;
    ZrTextureSet *xbox_textures;
    int xbox_checked;
    ZrContext *context;
    uint64_t used;
} SetSlot;

static ModelSlot models[MODEL_SLOTS];
static SetSlot sets[SET_SLOTS];
static int16_t model_hash[MODEL_HASH_SIZE];
static int16_t set_hash[SET_HASH_SIZE];
static int hash_initialized;
static ModelSlot *mru_model;
static SetSlot *mru_set;
static uint64_t use_tick;
static uint32_t models_gen;

static uint32_t hash_ptr(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (uint32_t)x;
}

static uint32_t hash_set_key(const void *p, unsigned int set) {
    return hash_ptr(p) ^ (set * 2654435761u);
}

static void model_hash_insert(int idx) {
    uint32_t mask = MODEL_HASH_SIZE - 1;
    uint32_t h = hash_ptr(models[idx].address) & mask;
    while (model_hash[h] >= 0) {
        h = (h + 1) & mask;
    }
    model_hash[h] = (int16_t)idx;
}

static void set_hash_insert(int idx) {
    uint32_t mask = SET_HASH_SIZE - 1;
    uint32_t h = hash_set_key(sets[idx].address, sets[idx].set) & mask;
    while (set_hash[h] >= 0) {
        h = (h + 1) & mask;
    }
    set_hash[h] = (int16_t)idx;
}

static void model_hash_rebuild(void) {
    int i;
    for (i = 0; i < MODEL_HASH_SIZE; i++)
        model_hash[i] = -1;
    for (i = 0; i < MODEL_SLOTS; i++) {
        if (models[i].address)
            model_hash_insert(i);
    }
}

static void set_hash_rebuild(void) {
    int i;
    for (i = 0; i < SET_HASH_SIZE; i++)
        set_hash[i] = -1;
    for (i = 0; i < SET_SLOTS; i++) {
        if (sets[i].address)
            set_hash_insert(i);
    }
}

static void ensure_hashes(void) {
    if (!hash_initialized) {
        model_hash_rebuild();
        set_hash_rebuild();
        hash_initialized = 1;
    }
}

static int log_channel(void) {
    static int channel = -1;
    if (channel < 0)
        channel = zlog_channel("x3.models");
    return channel;
}

static ZrContext *render_context(void) {
    const ZGameRunArgs *session = x3_frame_session();
    return session ? session->render : 0;
}

static unsigned int get_u32(const unsigned char *p) {
    return p[0] | (unsigned int)p[1] << 8 | (unsigned int)p[2] << 16 | (unsigned int)p[3] << 24;
}

static void close_model(ModelSlot *slot) {
    if (mru_model == slot)
        mru_model = 0;
    if (slot->address)
        models_gen++;
    /* A twin of a context that was destroyed went with it. */
    if (slot->model && slot->context == render_context())
        zr_model_close(slot->model);
    memset(slot, 0, sizeof(*slot));
}

static void close_set(SetSlot *slot) {
    if (mru_set == slot)
        mru_set = 0;
    if (slot->context == render_context()) {
        if (slot->textures)
            zr_texture_set_close(slot->textures);
        if (slot->xbox_textures)
            zr_texture_set_close(slot->xbox_textures);
    }
    memset(slot, 0, sizeof(*slot));
}

static ZrTextureSet *select_set(SetSlot *slot, ZrContext *context, ZfsSystem *files) {
    const int mode = x3_symbols_xbox();
    if (slot->textures && mode) {
        if (slot->xbox_checked != mode) {
            if (slot->xbox_textures) {
                zr_texture_set_close(slot->xbox_textures);
                slot->xbox_textures = 0;
            }
            slot->xbox_checked = mode;
            slot->xbox_textures = x3_symbols_model_set(context, files, slot->key);
        }
        if (slot->xbox_textures)
            return slot->xbox_textures;
    }
    return slot->textures;
}

ZrModel *x3_model_twin(const void *model) {
    const unsigned char *bytes = model;
    ZrContext *context = render_context();
    ZfsSystem *files = x3_files_system();
    unsigned char key[KEY_BYTES];
    ModelSlot *slot = 0, *free_slot = 0, *oldest_slot = 0;
    uint32_t mask, h;
    int i, found_idx = -1, need_rebuild = 0;

    if (!bytes || !context || !files || memcmp(bytes, "pxy", 4) != 0)
        return 0;
    if (mru_model && mru_model->address == model && mru_model->context == context &&
        memcmp(mru_model->header, bytes + MODEL_HEADER_OFFSET, MODEL_HEADER_SLICE) == 0) {
        mru_model->used = ++use_tick;
        return mru_model->model;
    }
    ensure_hashes();
    mask = MODEL_HASH_SIZE - 1;
    h = hash_ptr(model) & mask;
    while (model_hash[h] >= 0) {
        int idx = model_hash[h];
        if (models[idx].address == model) {
            found_idx = idx;
            slot = &models[idx];
            break;
        }
        h = (h + 1) & mask;
    }
    if (slot && slot->context == context &&
        memcmp(slot->header, bytes + MODEL_HEADER_OFFSET, MODEL_HEADER_SLICE) == 0) {
        slot->used = ++use_tick;
        mru_model = slot;
        return slot->model;
    }
    if (slot) {
        close_model(slot);
    } else {
        for (i = 0; i < MODEL_SLOTS; i++) {
            if (!models[i].address) {
                free_slot = &models[i];
                break;
            }
            if (!oldest_slot || models[i].used < oldest_slot->used) {
                oldest_slot = &models[i];
            }
        }
        if (free_slot) {
            slot = free_slot;
        } else {
            slot = oldest_slot;
            close_model(slot);
            need_rebuild = 1;
        }
    }
    {
        /* The key of a model: its header from +0x10 to +0x80 and its mesh data, the parts the
         * game leaves alone (games/x3/convert/x3_model_twin.h). */
        unsigned char parts[2 * KEY_BYTES];
        size_t begin = get_u32(bytes + 0x4c), end = get_u32(bytes + 0x3c);

        memset(parts, 0, sizeof(parts));
        zfs_content_key(bytes + MODEL_HEADER_OFFSET, MODEL_HEADER_SLICE, parts);
        if (begin <= end && end <= get_u32(bytes + MODEL_SIZE_OFFSET))
            zfs_content_key(bytes + begin, end - begin, parts + KEY_BYTES);
        zfs_content_key(parts, sizeof(parts), key);
    }
    slot->address = model;
    memcpy(slot->header, bytes + MODEL_HEADER_OFFSET, MODEL_HEADER_SLICE);
    slot->context = context;
    slot->used = ++use_tick;
    slot->model = zr_model_open(context, files, key);
    if (need_rebuild) {
        model_hash_rebuild();
    } else if (found_idx < 0) {
        model_hash_insert((int)(slot - models));
    }
    mru_model = slot;
    if (!slot->model)
        zlog_write(log_channel(), ZLOG_ERROR, "the render pack has no twin of the model '%.32s'",
                   (const char *)bytes + 0x10);
    return slot->model;
}

ZrTextureSet *x3_texture_set_twin(const void *textures, unsigned int set) {
    const unsigned char *bytes = textures;
    ZrContext *context = render_context();
    ZfsSystem *files = x3_files_system();
    unsigned char seed[KEY_BYTES + 4], key[KEY_BYTES];
    SetSlot *slot = 0, *free_slot = 0, *oldest_slot = 0;
    uint32_t mask, h;
    int i, found_idx = -1, need_rebuild = 0;

    if (!bytes || !context || !files || memcmp(bytes, "txy", 4) != 0 || set >= TEXTURE_SET_SLOTS ||
        set >= get_u32(bytes + 4))
        return 0;
    if (mru_set && mru_set->address == textures && mru_set->set == set && mru_set->context == context &&
        memcmp(mru_set->header, bytes, TEXTURE_HEADER_BYTES) == 0) {
        mru_set->used = ++use_tick;
        return select_set(mru_set, context, files);
    }
    ensure_hashes();
    mask = SET_HASH_SIZE - 1;
    h = hash_set_key(textures, set) & mask;
    while (set_hash[h] >= 0) {
        int idx = set_hash[h];
        if (sets[idx].address == textures && sets[idx].set == set) {
            found_idx = idx;
            slot = &sets[idx];
            break;
        }
        h = (h + 1) & mask;
    }
    if (slot && slot->context == context && memcmp(slot->header, bytes, TEXTURE_HEADER_BYTES) == 0) {
        slot->used = ++use_tick;
        mru_set = slot;
        return select_set(slot, context, files);
    }
    if (slot) {
        close_set(slot);
    } else {
        for (i = 0; i < SET_SLOTS; i++) {
            if (!sets[i].address) {
                free_slot = &sets[i];
                break;
            }
            if (!oldest_slot || sets[i].used < oldest_slot->used) {
                oldest_slot = &sets[i];
            }
        }
        if (free_slot) {
            slot = free_slot;
        } else {
            slot = oldest_slot;
            close_set(slot);
            need_rebuild = 1;
        }
    }
    /* The key of a set: the file's content key, then the set's index as four bytes. */
    zfs_content_key(bytes, get_u32(bytes + TEXTURE_SIZE_OFFSET), seed);
    seed[KEY_BYTES] = (unsigned char)set;
    seed[KEY_BYTES + 1] = (unsigned char)(set >> 8);
    seed[KEY_BYTES + 2] = (unsigned char)(set >> 16);
    seed[KEY_BYTES + 3] = (unsigned char)(set >> 24);
    zfs_content_key(seed, sizeof(seed), key);
    slot->address = textures;
    slot->set = set;
    memcpy(slot->header, bytes, TEXTURE_HEADER_BYTES);
    memcpy(slot->key, key, KEY_BYTES);
    slot->context = context;
    slot->used = ++use_tick;
    slot->textures = zr_texture_set_open(context, files, key);
    if (need_rebuild) {
        set_hash_rebuild();
    } else if (found_idx < 0) {
        set_hash_insert((int)(slot - sets));
    }
    mru_set = slot;
    /* The images are replaced by the game path of the texture file the game read and the set's
     * index in it, the name of the twin's path entry (<path>#<set>). */
    if (slot->textures && zr_context_images_named(context)) {
        char path[ZGS_LOADED_PATH_BYTES], name[ZGS_LOADED_PATH_BYTES + 16];

        /* A texture file of its own is named by its bytes, wherever the game moved them; one inside
         * another file by the file the game read. */
        if (zfs_path_of_content(files, seed, path, sizeof(path)) ||
            zgs_loaded_path(files, textures, get_u32(bytes + TEXTURE_SIZE_OFFSET), path, sizeof(path)) == 0) {
            snprintf(name, sizeof(name), "%s#%u", path, set);
            zr_texture_set_set_path(slot->textures, name);
        }
    }
    if (!slot->textures)
        zlog_write(log_channel(), ZLOG_ERROR, "the render pack has no twin of set %u of a texture file", set);
    return select_set(slot, context, files);
}

void x3_models_release_range(const void *start, size_t size) {
    const unsigned char *low = start;
    int i, released_model = 0, released_set = 0;

    if (!start || size == 0)
        return;
    models_gen++;
    for (i = 0; i < MODEL_SLOTS; i++) {
        const unsigned char *address = models[i].address;
        if (address && address >= low && (size_t)(address - low) < size) {
            close_model(&models[i]);
            released_model = 1;
        }
    }
    for (i = 0; i < SET_SLOTS; i++) {
        const unsigned char *address = sets[i].address;
        if (address && address >= low && (size_t)(address - low) < size) {
            close_set(&sets[i]);
            released_set = 1;
        }
    }
    if (hash_initialized) {
        if (released_model)
            model_hash_rebuild();
        if (released_set)
            set_hash_rebuild();
    }
}

void x3_models_release_all(void) {
    int i;

    models_gen++;
    mru_model = 0;
    mru_set = 0;
    for (i = 0; i < MODEL_SLOTS; i++)
        if (models[i].address)
            close_model(&models[i]);
    for (i = 0; i < SET_SLOTS; i++)
        if (sets[i].address)
            close_set(&sets[i]);
    if (hash_initialized) {
        model_hash_rebuild();
        set_hash_rebuild();
    }
}

uint32_t x3_models_generation(void) {
    return models_gen;
}
