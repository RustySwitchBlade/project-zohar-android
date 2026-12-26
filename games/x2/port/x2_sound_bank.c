/* Bank slots of the sound driver (x2_sound.h): the .vsf sample banks and the .prj projects, read
 * as formats/sound.md describes them, and the files of the game's file system they come from.
 *
 * A .vsf is a 24-byte header ("VSFp", 0x10, sample count, total data size, two words without
 * meaning) and then, for each sample, a 40-byte record directly followed by its ADPCM data. The
 * data of the samples goes to sound memory one after the other in file order, from the address
 * of the slot on.
 *
 * A .prj is three chunks with a tag and a size each: "PRJp" (key count, program count, name),
 * "KEYp" (count, entry size 0x30, the keys) and "PRGp" (count, entry size 0x180, the programs). */
#include "x2_sound_internal.h"

#include "x2_files.h"
#include "zohar/zlog.h"

#include <string.h>

#define VSF_HEADER_BYTES 0x18
#define VSF_RECORD_BYTES 40
#define VSF_RECORD_RATE 0x08
#define VSF_RECORD_ROOT_KEY 0x0A
#define VSF_RECORD_FINE_TUNE 0x0B
#define VSF_RECORD_PITCH 0x0C
#define VSF_RECORD_SIZE 0x14
#define VSF_RECORD_NAME 0x18
#define VSF_NAME_BYTES 16
#define VSF_PLACEHOLDER_NAME "-- no sample --"

#define PRJ_CHUNK_HEADER_BYTES 8
#define PRJ_KEY_BYTES 0x30
#define PRJ_LAYER_BYTES 0x10
#define PRJ_PROGRAM_BYTES 0x180
#define PRJ_PROGRAM_VOLUME 0x13
#define PRJ_PROGRAM_LFO_WAVE 0x18
#define PRJ_PROGRAM_NOTE_MAP 0x40

/* Where the driver puts a bank that the caller gives no address: the first free place, at a
 * multiple of this many bytes. */
#define PLACEMENT_ALIGN 0x100
#define PATH_MAX_BYTES 256

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x2.sound");
    return channel;
}

static bool slot_valid(int slot) {
    return slot >= 0 && slot < X2_SND_BANK_SLOTS;
}

/* ---- Files ---- */

ZfsFile *x2_snd_open_file(const char *path) {
    ZfsSystem *files = x2_files_system();
    char key[PATH_MAX_BYTES];
    size_t length;
    size_t i;

    if (files == NULL || path == NULL)
        return NULL;
    if (strncmp(path, "data\\", 5) == 0)
        path += 5;
    length = strlen(path);
    if (length >= sizeof(key))
        return NULL;
    if (path[0] == '\\')
        return zfs_open(files, path + 1);
    for (i = 0; i <= length; i++)
        key[i] = path[i] == '/' ? '\\' : path[i];
    return zfs_open(files, key);
}

void *x2_snd_read_file(const char *path, size_t *size) {
    ZfsFile *file = x2_snd_open_file(path);
    int64_t bytes;
    void *data;

    *size = 0;
    if (file == NULL) {
        zlog_write(log_channel(), ZLOG_WARN, "%s does not exist", path != NULL ? path : "(null)");
        return NULL;
    }
    bytes = zfs_size(file);
    if (bytes <= 0 || x2_snd.scope == NULL) {
        zfs_close(file);
        return NULL;
    }
    data = zmem_alloc(x2_snd.scope, (size_t)bytes, 16, "sound file");
    if (data == NULL || zfs_read(file, 0, data, bytes) != Z_OK) {
        zlog_write(log_channel(), ZLOG_ERROR, "%s cannot be read", path);
        if (data != NULL)
            zmem_free(data);
        zfs_close(file);
        return NULL;
    }
    zfs_close(file);
    *size = (size_t)bytes;
    return data;
}

/* ---- Sound memory ---- */

static bool range_free(uint32_t address, uint32_t bytes, int except) {
    int slot;

    for (slot = 0; slot < X2_SND_BANK_SLOTS; slot++) {
        const X2SndBankSlot *s = &x2_snd.slots[slot];

        if (slot == except || !s->has_samples || s->bytes == 0)
            continue;
        if (address < s->address + s->bytes && s->address < address + bytes)
            return false;
    }
    return true;
}

/* The first place of the given size that no loaded bank uses, or -1. */
static int64_t place_find(uint32_t bytes, int except) {
    uint32_t address = 0;

    while ((uint64_t)address + bytes <= ZA_SOUND_MEMORY_SIZE) {
        uint32_t next = address;
        int slot;

        if (range_free(address, bytes, except))
            return address;
        /* Step past the end of the first bank in the way. */
        for (slot = 0; slot < X2_SND_BANK_SLOTS; slot++) {
            const X2SndBankSlot *s = &x2_snd.slots[slot];

            if (slot == except || !s->has_samples || s->bytes == 0)
                continue;
            if (address < s->address + s->bytes && s->address < address + bytes) {
                uint32_t end = (s->address + s->bytes + PLACEMENT_ALIGN - 1) & ~(uint32_t)(PLACEMENT_ALIGN - 1);

                if (end > next)
                    next = end;
            }
        }
        if (next <= address)
            break;
        address = next;
    }
    return -1;
}

/* ---- Loading ---- */

static void slot_silence(int slot) {
    uint32_t before[ZA_CORES];
    int core;
    int voice;

    for (core = 0; core < ZA_CORES; core++)
        before[core] = x2_snd.reverb_send[core];
    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        X2SndVoice *v = &x2_snd.voices[voice];

        if (!v->used || v->slot != slot)
            continue;
        {
            ZaVoiceParams params;

            memset(&params, 0, sizeof(params));
            za_voice_set(x2_snd.bank, voice, &params, ZA_VOICE_VOLUME_LEFT | ZA_VOICE_VOLUME_RIGHT);
            za_voice_key(x2_snd.bank, 0, (uint64_t)1 << voice);
        }
        v->used = false;
        v->held = false;
        v->released = false;
        x2_snd.reverb_send[voice / ZA_VOICES_PER_CORE] &= ~(1u << (voice % ZA_VOICES_PER_CORE));
    }
    for (core = 0; core < ZA_CORES; core++) {
        if (x2_snd.reverb_send[core] != before[core])
            za_core_switches(x2_snd.bank, core, 0, 0, x2_snd.reverb_send[core], 0xFFFFFF);
    }
}

void x2_snd_bank_free(int slot) {
    if (!slot_valid(slot) || x2_snd.bank == NULL)
        return;
    x2_snd_lock();
    slot_silence(slot);
    memset(&x2_snd.slots[slot], 0, sizeof(x2_snd.slots[slot]));
    x2_snd_unlock();
}

void x2_snd_banks_shutdown(void) {
    memset(x2_snd.slots, 0, sizeof(x2_snd.slots));
}

static bool placeholder_name(const uint8_t *name) {
    size_t length = strlen(VSF_PLACEHOLDER_NAME);

    return memcmp(name, VSF_PLACEHOLDER_NAME, length) == 0;
}

/* Whether the first end block of a sample's ADPCM data repeats (looping sample). */
static bool sample_loops(const uint8_t *data, uint32_t size) {
    uint32_t offset;

    for (offset = 0; offset + ZA_BLOCK_BYTES <= size; offset += ZA_BLOCK_BYTES) {
        if ((data[offset + 1] & ZA_BLOCK_END) != 0)
            return (data[offset + 1] & ZA_BLOCK_REPEAT) != 0;
    }
    return false;
}

int x2_snd_bank_load_vsf(int slot, const void *vsf, size_t size, uint32_t address) {
    const uint8_t *data = vsf;
    X2SndBankSlot *s;
    uint32_t count;
    uint32_t total;
    size_t position;
    uint32_t offset;
    uint32_t i;
    int64_t place;

    if (!slot_valid(slot) || vsf == NULL || x2_snd.bank == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    if ((size != 0 && size < VSF_HEADER_BYTES) || memcmp(data, "VSFp", 4) != 0)
        return Z_ERROR_FORMAT;
    count = x2_snd_le32(data + 0x08);
    total = x2_snd_le32(data + 0x0C);
    if (count > X2_SND_BANK_SAMPLES) {
        zlog_write(log_channel(), ZLOG_ERROR, "a sample bank of %u samples is above the limit of %d", count,
                   X2_SND_BANK_SAMPLES);
        return Z_ERROR_RANGE;
    }
    /* A caller that does not know the size gets the size the header states. */
    if (size == 0)
        size = VSF_HEADER_BYTES + (size_t)VSF_RECORD_BYTES * count + total;

    x2_snd_lock();
    x2_snd_bank_free(slot);
    s = &x2_snd.slots[slot];

    /* Walk the records first: sizes and the place in sound memory. */
    position = VSF_HEADER_BYTES;
    total = 0;
    for (i = 0; i < count; i++) {
        uint32_t sample_size;

        if (position + VSF_RECORD_BYTES > size) {
            x2_snd_unlock();
            return Z_ERROR_FORMAT;
        }
        sample_size = x2_snd_le32(data + position + VSF_RECORD_SIZE);
        if (position + VSF_RECORD_BYTES + sample_size > size) {
            x2_snd_unlock();
            return Z_ERROR_FORMAT;
        }
        total += sample_size;
        position += VSF_RECORD_BYTES + sample_size;
    }
    if (total > ZA_SOUND_MEMORY_SIZE) {
        x2_snd_unlock();
        return Z_ERROR_RANGE;
    }
    if (address == 0) {
        place = place_find(total, slot);
        if (place < 0) {
            zlog_write(log_channel(), ZLOG_ERROR, "no room in sound memory for a bank of %u bytes", total);
            x2_snd_unlock();
            return Z_ERROR_OUT_OF_MEMORY;
        }
        address = (uint32_t)place;
    } else if ((uint64_t)address + total > ZA_SOUND_MEMORY_SIZE) {
        x2_snd_unlock();
        return Z_ERROR_RANGE;
    }

    /* Then the samples and their data. */
    position = VSF_HEADER_BYTES;
    offset = address;
    for (i = 0; i < count; i++) {
        const uint8_t *record = data + position;
        X2SndSample *sample = &s->samples[i];

        sample->address = offset;
        sample->size = x2_snd_le32(record + VSF_RECORD_SIZE);
        sample->rate = x2_snd_le16(record + VSF_RECORD_RATE);
        sample->root_key = record[VSF_RECORD_ROOT_KEY];
        sample->fine_tune = (int8_t)record[VSF_RECORD_FINE_TUNE];
        sample->pitch = (uint16_t)x2_snd_le32(record + VSF_RECORD_PITCH);
        /* Sample 0 of every bank and the gaps of a bank are placeholders whose data is not
         * ADPCM. */
        sample->silent = i == 0 || placeholder_name(record + VSF_RECORD_NAME);
        sample->loops = !sample->silent && sample_loops(record + VSF_RECORD_BYTES, sample->size);
        if (sample->size != 0)
            za_bank_write(x2_snd.bank, offset, record + VSF_RECORD_BYTES, sample->size);
        offset += sample->size;
        position += VSF_RECORD_BYTES + sample->size;
    }
    s->sample_count = (int)count;
    s->address = address;
    s->bytes = total;
    s->has_samples = true;
    x2_snd_unlock();
    return Z_OK;
}

static void layer_read(const uint8_t *p, X2SndLayer *layer) {
    layer->sample = x2_snd_le16(p + 0x00);
    layer->envelope1 = x2_snd_le16(p + 0x02);
    layer->envelope2 = x2_snd_le16(p + 0x04);
    layer->volume = p[0x06];
    layer->pan = p[0x07];
    layer->coarse_tune = (int8_t)p[0x08];
    layer->fine_tune = (int8_t)p[0x09];
    layer->key_follow = p[0x0A];
    layer->group = p[0x0B];
    layer->one_shot = p[0x0C];
    layer->mode = p[0x0D];
}

/* Finds a chunk at position: checks its tag and returns the bytes of its body, or -1. */
static int64_t chunk_body(const uint8_t *data, size_t size, size_t position, const char *tag) {
    uint32_t body;

    if (position + PRJ_CHUNK_HEADER_BYTES > size || memcmp(data + position, tag, 4) != 0)
        return -1;
    body = x2_snd_le32(data + position + 4);
    if (position + PRJ_CHUNK_HEADER_BYTES + body > size)
        return -1;
    return body;
}

/* The bytes a .prj states for itself, for a caller that does not know them. */
static size_t project_size(const uint8_t *data) {
    size_t position = PRJ_CHUNK_HEADER_BYTES + x2_snd_le32(data + 4);
    int chunk;

    for (chunk = 0; chunk < 2; chunk++)
        position += PRJ_CHUNK_HEADER_BYTES + x2_snd_le32(data + position + 4);
    return position;
}

int x2_snd_bank_load_prj(int slot, const void *prj, size_t size) {
    const uint8_t *data = prj;
    X2SndBankSlot *s;
    int64_t body;
    size_t position;
    uint32_t key_count;
    uint32_t program_count;
    uint32_t entry_bytes;
    uint32_t i;

    if (!slot_valid(slot) || prj == NULL || x2_snd.bank == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    if ((size != 0 && size < 0x20) || memcmp(data, "PRJp", 4) != 0)
        return Z_ERROR_FORMAT;
    if (size == 0)
        size = project_size(data);

    body = chunk_body(data, size, 0, "PRJp");
    if (body < 8)
        return Z_ERROR_FORMAT;
    position = PRJ_CHUNK_HEADER_BYTES + (size_t)body;

    /* Keys. */
    body = chunk_body(data, size, position, "KEYp");
    if (body < 8)
        return Z_ERROR_FORMAT;
    key_count = x2_snd_le32(data + position + 8);
    entry_bytes = x2_snd_le32(data + position + 12);
    if (entry_bytes < PRJ_KEY_BYTES || (uint64_t)key_count * entry_bytes + 8 > (uint64_t)body)
        return Z_ERROR_FORMAT;
    if (key_count > X2_SND_BANK_KEYS)
        return Z_ERROR_RANGE;

    x2_snd_lock();
    s = &x2_snd.slots[slot];
    for (i = 0; i < key_count; i++) {
        const uint8_t *key = data + position + 16 + (size_t)i * entry_bytes;

        layer_read(key, &s->keys[i].layer[0]);
        layer_read(key + PRJ_LAYER_BYTES, &s->keys[i].layer[1]);
    }
    position += PRJ_CHUNK_HEADER_BYTES + (size_t)body;

    /* Programs. */
    body = chunk_body(data, size, position, "PRGp");
    if (body < 8) {
        x2_snd_unlock();
        return Z_ERROR_FORMAT;
    }
    program_count = x2_snd_le32(data + position + 8);
    entry_bytes = x2_snd_le32(data + position + 12);
    if (entry_bytes < PRJ_PROGRAM_BYTES || (uint64_t)program_count * entry_bytes + 8 > (uint64_t)body) {
        x2_snd_unlock();
        return Z_ERROR_FORMAT;
    }
    if (program_count > X2_SND_BANK_PROGRAMS) {
        x2_snd_unlock();
        return Z_ERROR_RANGE;
    }
    for (i = 0; i < program_count; i++) {
        const uint8_t *program = data + position + 16 + (size_t)i * entry_bytes;
        int note;

        s->programs[i].volume = program[PRJ_PROGRAM_VOLUME];
        s->programs[i].lfo_wave = program[PRJ_PROGRAM_LFO_WAVE];
        /* PRGp +0x20..0x33 (Pitch EG) is left unapplied until its exact KORGIVAG.IRX layout is verified. */
        for (note = 0; note < 128; note++)
            s->programs[i].note_map[note] = x2_snd_le16(program + PRJ_PROGRAM_NOTE_MAP + note * 2);
    }
    s->key_count = (int)key_count;
    s->program_count = (int)program_count;
    s->has_project = true;
    x2_snd_unlock();
    return Z_OK;
}

int x2_snd_bank_load_vsf_file(int slot, const char *path, uint32_t address) {
    size_t size;
    void *data = x2_snd_read_file(path, &size);
    int result;

    if (data == NULL)
        return Z_ERROR_NOT_FOUND;
    result = x2_snd_bank_load_vsf(slot, data, size, address);
    zmem_free(data);
    return result;
}

int x2_snd_bank_load_prj_file(int slot, const char *path) {
    size_t size;
    void *data = x2_snd_read_file(path, &size);
    int result;

    if (data == NULL)
        return Z_ERROR_NOT_FOUND;
    result = x2_snd_bank_load_prj(slot, data, size);
    zmem_free(data);
    return result;
}
