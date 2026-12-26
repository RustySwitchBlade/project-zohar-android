/* The twins of the models and texture files the game holds in memory, see x2_models.h. */
#include "x2_models.h"

#include "engine/zgs_loaded.h"
#include "x2_files.h"
#include "x2_frame.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MODEL_SLOTS 512
#define MODEL_BUCKETS 1024
#define MODEL_BUCKET_MASK (MODEL_BUCKETS - 1)
#define SET_SLOTS 1024
#define SET_BUCKETS 2048
#define SET_BUCKET_MASK (SET_BUCKETS - 1)
#define KEY_BYTES 16
#define MODEL_TAG_BYTES 0x70
#define TEXTURE_TAG_BYTES 0x90
/* The parts of the two headers that say what a file is: a model's first 0x100 bytes, a
 * texture file's 0x90. An address that holds other bytes than before holds another file. */
#define MODEL_HEADER_BYTES 0x100
#define MODEL_SIZE_OFFSET 0x0c
#define TEXTURE_HEADER_BYTES 0x90
#define TEXTURE_SIZE_OFFSET 0x08
#define TEXTURE_SET_SLOTS 32

typedef struct ModelSlot {
    const void *address;
    unsigned int size;
    unsigned char tag[MODEL_TAG_BYTES]; /* bytes +0x10..+0x80 for O(1) hit verification */
    ZrModel *model;                     /* null: looked for and not found */
    ZrContext *context;
    uint64_t last_used;
} ModelSlot;

typedef struct SetSlot {
    const void *address;
    unsigned int set;
    unsigned char tag[TEXTURE_TAG_BYTES]; /* bytes +0x00..+0x90 for O(1) hit verification */
    ZrTextureSet *textures;
    ZrContext *context;
    uint64_t last_used;
} SetSlot;

static ModelSlot models[MODEL_SLOTS];
static SetSlot sets[SET_SLOTS];
/* Open-addressed hash tables storing (slot_index + 1); 0 means empty. */
static uint16_t model_buckets[MODEL_BUCKETS];
static uint16_t set_buckets[SET_BUCKETS];
static uint16_t last_model_entry; /* 1-based slot index, 0 for none */
static uint16_t last_set_entry;   /* 1-based slot index, 0 for none */
static int active_models;
static int active_sets;
static uint64_t use_clock;
static uint32_t models_gen;

static int log_channel(void) {
    static int channel = -1;
    if (channel < 0)
        channel = zlog_channel("x2.models");
    return channel;
}

static ZrContext *render_context(void) {
    const ZGameRunArgs *session = x2_frame_session();
    return session ? session->render : 0;
}

static unsigned int get_u32(const unsigned char *p) {
    return p[0] | (unsigned int)p[1] << 8 | (unsigned int)p[2] << 16 | (unsigned int)p[3] << 24;
}

static size_t hash_model_ptr(const void *address) {
    uint64_t x = (uint64_t)(uintptr_t)address;
    x >>= 4;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (size_t)x & MODEL_BUCKET_MASK;
}

static size_t hash_set_key(const void *address, unsigned int set) {
    uint64_t x = (uint64_t)(uintptr_t)address;
    x = (x >> 4) ^ ((uint64_t)set * 0x9e3779b97f4a7c15ULL);
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (size_t)x & SET_BUCKET_MASK;
}

static void model_bucket_insert(int idx) {
    size_t pos = hash_model_ptr(models[idx].address);
    uint16_t entry = (uint16_t)(idx + 1);
    while (model_buckets[pos] != 0 && model_buckets[pos] != entry)
        pos = (pos + 1) & MODEL_BUCKET_MASK;
    model_buckets[pos] = entry;
}

static void model_bucket_remove(int idx) {
    size_t pos = hash_model_ptr(models[idx].address);
    uint16_t entry = (uint16_t)(idx + 1);
    while (model_buckets[pos] != 0 && model_buckets[pos] != entry)
        pos = (pos + 1) & MODEL_BUCKET_MASK;
    if (model_buckets[pos] != entry)
        return;
    {
        size_t next = (pos + 1) & MODEL_BUCKET_MASK;
        while (model_buckets[next] != 0) {
            size_t ideal = hash_model_ptr(models[model_buckets[next] - 1].address);
            if (((pos - ideal) & MODEL_BUCKET_MASK) < ((next - ideal) & MODEL_BUCKET_MASK)) {
                model_buckets[pos] = model_buckets[next];
                pos = next;
            }
            next = (next + 1) & MODEL_BUCKET_MASK;
        }
        model_buckets[pos] = 0;
    }
}

static void model_buckets_rebuild(void) {
    int i;
    memset(model_buckets, 0, sizeof(model_buckets));
    last_model_entry = 0;
    for (i = 0; i < MODEL_SLOTS; i++)
        if (models[i].address)
            model_bucket_insert(i);
}

static void set_bucket_insert(int idx) {
    size_t pos = hash_set_key(sets[idx].address, sets[idx].set);
    uint16_t entry = (uint16_t)(idx + 1);
    while (set_buckets[pos] != 0 && set_buckets[pos] != entry)
        pos = (pos + 1) & SET_BUCKET_MASK;
    set_buckets[pos] = entry;
}

static void set_bucket_remove(int idx) {
    size_t pos = hash_set_key(sets[idx].address, sets[idx].set);
    uint16_t entry = (uint16_t)(idx + 1);
    while (set_buckets[pos] != 0 && set_buckets[pos] != entry)
        pos = (pos + 1) & SET_BUCKET_MASK;
    if (set_buckets[pos] != entry)
        return;
    {
        size_t next = (pos + 1) & SET_BUCKET_MASK;
        while (set_buckets[next] != 0) {
            const SetSlot *s = &sets[set_buckets[next] - 1];
            size_t ideal = hash_set_key(s->address, s->set);
            if (((pos - ideal) & SET_BUCKET_MASK) < ((next - ideal) & SET_BUCKET_MASK)) {
                set_buckets[pos] = set_buckets[next];
                pos = next;
            }
            next = (next + 1) & SET_BUCKET_MASK;
        }
        set_buckets[pos] = 0;
    }
}

static void set_buckets_rebuild(void) {
    int i;
    memset(set_buckets, 0, sizeof(set_buckets));
    last_set_entry = 0;
    for (i = 0; i < SET_SLOTS; i++)
        if (sets[i].address)
            set_bucket_insert(i);
}

static void close_model(ModelSlot *slot) {
    /* A twin of a context that was destroyed went with it. */
    if (slot->address)
        active_models--;
    if (slot->model && slot->context == render_context())
        zr_model_close(slot->model);
    memset(slot, 0, sizeof(*slot));
}

static void close_set(SetSlot *slot) {
    if (slot->address)
        active_sets--;
    if (slot->textures && slot->context == render_context())
        zr_texture_set_close(slot->textures);
    memset(slot, 0, sizeof(*slot));
}

ZrModel *x2_model_twin(const void *model) {
    const unsigned char *bytes = model;
    ZrContext *context = render_context();
    ZfsSystem *files = x2_files_system();
    unsigned int size;
    unsigned char key[KEY_BYTES];
    int idx = -1;
    int reuse_bucket = 0;
    ModelSlot *slot;

    if (!bytes || !context || !files || memcmp(bytes, "pxy", 4) != 0)
        return 0;
    size = get_u32(bytes + MODEL_SIZE_OFFSET);

    /* 1-entry MRU fast path: zero hashing, zero probing. */
    if (last_model_entry != 0) {
        ModelSlot *mru = &models[last_model_entry - 1];
        if (mru->address == model && mru->context == context && mru->size == size &&
            memcmp(mru->tag, bytes + 0x10, MODEL_TAG_BYTES) == 0) {
            mru->last_used = ++use_clock;
            return mru->model;
        }
    }

    /* Pointer-keyed open-addressed lookup. */
    {
        size_t pos = hash_model_ptr(model);
        while (model_buckets[pos] != 0) {
            int candidate = model_buckets[pos] - 1;
            if (models[candidate].address == model) {
                idx = candidate;
                break;
            }
            pos = (pos + 1) & MODEL_BUCKET_MASK;
        }
    }

    if (idx >= 0) {
        slot = &models[idx];
        if (slot->context == context && slot->size == size &&
            memcmp(slot->tag, bytes + 0x10, MODEL_TAG_BYTES) == 0) {
            slot->last_used = ++use_clock;
            last_model_entry = (uint16_t)(idx + 1);
            return slot->model;
        }
        /* Same address now holds different bytes or a different render context. */
        close_model(slot);
        reuse_bucket = 1;
    } else {
        int i, free_idx = -1, oldest_idx = -1;
        for (i = 0; i < MODEL_SLOTS; i++) {
            if (!models[i].address || models[i].context != context) {
                free_idx = i;
                break;
            }
            if (oldest_idx < 0 || models[i].last_used < models[oldest_idx].last_used)
                oldest_idx = i;
        }
        idx = free_idx >= 0 ? free_idx : oldest_idx;
        if (idx < 0) {
            zlog_write(log_channel(), ZLOG_ERROR, "no room for the twin of another model");
            return 0;
        }
        slot = &models[idx];
        if (slot->address) {
            model_bucket_remove(idx);
            if (last_model_entry == (uint16_t)(idx + 1))
                last_model_entry = 0;
            close_model(slot);
        }
    }

    /* Cold miss: compute XXH3-128 content key from header (+0x10..+0x80) and mesh data. */
    {
        /* The key of a model: its header from +0x10 to +0x80 and its mesh data, the parts the
         * game leaves alone (games/x2/convert/x2_model_twin.h). */
        unsigned char parts[2 * KEY_BYTES];
        size_t begin = get_u32(bytes + 0x4c), end = get_u32(bytes + 0x3c);

        memset(parts, 0, sizeof(parts));
        zfs_content_key(bytes + 0x10, 0x70, parts);
        if (begin <= end && end <= size)
            zfs_content_key(bytes + begin, end - begin, parts + KEY_BYTES);
        zfs_content_key(parts, sizeof(parts), key);
    }
    slot->address = model;
    slot->size = size;
    memcpy(slot->tag, bytes + 0x10, MODEL_TAG_BYTES);
    slot->context = context;
    slot->last_used = ++use_clock;
    active_models++;
    if (!reuse_bucket)
        model_bucket_insert(idx);
    last_model_entry = (uint16_t)(idx + 1);
    slot->model = zr_model_open(context, files, key);
    if (!slot->model)
        zlog_write(log_channel(), ZLOG_ERROR, "the render pack has no twin of the model '%.32s'",
                   (const char *)bytes + 0x10);
    return slot->model;
}

ZrTextureSet *x2_texture_set_twin(const void *textures, unsigned int set) {
    const unsigned char *bytes = textures;
    ZrContext *context = render_context();
    ZfsSystem *files = x2_files_system();
    unsigned char seed[KEY_BYTES + 4], key[KEY_BYTES];
    int idx = -1;
    int reuse_bucket = 0;
    SetSlot *slot;

    if (!bytes || !context || !files || memcmp(bytes, "txy", 4) != 0 || set >= TEXTURE_SET_SLOTS ||
        set >= get_u32(bytes + 4))
        return 0;

    /* 1-entry MRU fast path: zero hashing, zero probing. */
    if (last_set_entry != 0) {
        SetSlot *mru = &sets[last_set_entry - 1];
        if (mru->address == textures && mru->set == set && mru->context == context &&
            memcmp(mru->tag, bytes, TEXTURE_TAG_BYTES) == 0) {
            mru->last_used = ++use_clock;
            return mru->textures;
        }
    }

    /* Pointer + set index open-addressed lookup. */
    {
        size_t pos = hash_set_key(textures, set);
        while (set_buckets[pos] != 0) {
            int candidate = set_buckets[pos] - 1;
            if (sets[candidate].address == textures && sets[candidate].set == set) {
                idx = candidate;
                break;
            }
            pos = (pos + 1) & SET_BUCKET_MASK;
        }
    }

    if (idx >= 0) {
        slot = &sets[idx];
        if (slot->context == context && memcmp(slot->tag, bytes, TEXTURE_TAG_BYTES) == 0) {
            slot->last_used = ++use_clock;
            last_set_entry = (uint16_t)(idx + 1);
            return slot->textures;
        }
        close_set(slot);
        reuse_bucket = 1;
    } else {
        int i, free_idx = -1, oldest_idx = -1;
        for (i = 0; i < SET_SLOTS; i++) {
            if (!sets[i].address || sets[i].context != context) {
                free_idx = i;
                break;
            }
            if (oldest_idx < 0 || sets[i].last_used < sets[oldest_idx].last_used)
                oldest_idx = i;
        }
        idx = free_idx >= 0 ? free_idx : oldest_idx;
        if (idx < 0) {
            zlog_write(log_channel(), ZLOG_ERROR, "no room for the twin of another texture set");
            return 0;
        }
        slot = &sets[idx];
        if (slot->address) {
            set_bucket_remove(idx);
            if (last_set_entry == (uint16_t)(idx + 1))
                last_set_entry = 0;
            close_set(slot);
        }
    }

    /* Cold miss: compute XXH3-128 content key of the texture file + set index. */
    zfs_content_key(bytes, get_u32(bytes + TEXTURE_SIZE_OFFSET), seed);
    seed[KEY_BYTES] = (unsigned char)set;
    seed[KEY_BYTES + 1] = (unsigned char)(set >> 8);
    seed[KEY_BYTES + 2] = (unsigned char)(set >> 16);
    seed[KEY_BYTES + 3] = (unsigned char)(set >> 24);
    zfs_content_key(seed, sizeof(seed), key);
    slot->address = textures;
    slot->set = set;
    memcpy(slot->tag, bytes, TEXTURE_TAG_BYTES);
    slot->context = context;
    slot->last_used = ++use_clock;
    active_sets++;
    if (!reuse_bucket)
        set_bucket_insert(idx);
    last_set_entry = (uint16_t)(idx + 1);
    slot->textures = zr_texture_set_open(context, files, key);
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
    return slot->textures;
}

void x2_models_release_range(const void *start, size_t size) {
    const unsigned char *low = start;
    int i;
    int models_changed = 0;
    int sets_changed = 0;

    if (!start)
        return;
    if (active_models > 0) {
        for (i = 0; i < MODEL_SLOTS; i++) {
            const unsigned char *address = models[i].address;
            if (address && address >= low && (size_t)(address - low) < size) {
                close_model(&models[i]);
                models_changed = 1;
            }
        }
        if (models_changed) {
            models_gen++;
            model_buckets_rebuild();
        }
    }
    if (active_sets > 0) {
        for (i = 0; i < SET_SLOTS; i++) {
            const unsigned char *address = sets[i].address;
            if (address && address >= low && (size_t)(address - low) < size) {
                close_set(&sets[i]);
                sets_changed = 1;
            }
        }
        if (sets_changed)
            set_buckets_rebuild();
    }
}

void x2_models_release_all(void) {
    int i;

    models_gen++;
    if (active_models > 0) {
        for (i = 0; i < MODEL_SLOTS; i++)
            if (models[i].address)
                close_model(&models[i]);
        memset(model_buckets, 0, sizeof(model_buckets));
        last_model_entry = 0;
    }
    if (active_sets > 0) {
        for (i = 0; i < SET_SLOTS; i++)
            if (sets[i].address)
                close_set(&sets[i]);
        memset(set_buckets, 0, sizeof(set_buckets));
        last_set_entry = 0;
    }
}

uint32_t x2_models_generation(void) {
    return models_gen;
}
