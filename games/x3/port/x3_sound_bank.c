/* Bank slots of the sound driver (x3_sound.h): the DTPK banks, read as formats/sound.md describes
 * them, and the files of the game's file system the stream players read.
 *
 * A bank is a header ("ps2_DTPK", 0x4C02, the bank size at 0x0C, the table size at 0x10, the sample
 * area size at 0x18, the table area at 0x1C, the link at 0x20), a table header ("ps2_TBLD", the bank
 * id at 0x84, ten table pointers T0 to T9 at 0x98) with the tables up to the table size, and from the
 * table area on a sample area ("ps2_VAGD", 0x4C02, its size) with the ADPCM data of the samples.
 * Of each mark's eight bytes the last four are checked: the first four name the console, a name that
 * the program does not hold.
 *
 * Sound memory. The pair table of the layout mode gives every slot a share of the sample area. A
 * slot's samples lie after the shares of the slots before it, so a bank never moves the banks of other
 * slots and the master bank keeps its place in every layout mode (its share is the same in all of
 * them). */
#include "x3_sound_internal.h"

#include "x3_files.h"
#include "zohar/zlog.h"

#include <string.h>

#define BANK_VERSION 0x4C02
#define HEADER_BANK_SIZE 0x0C
#define HEADER_TABLE_SIZE 0x10
#define HEADER_SAMPLE_SIZE 0x18
#define HEADER_TABLE_AREA 0x1C
#define HEADER_LINK 0x20
#define HEADER_TBLD 0x60
#define HEADER_ID 0x84
#define HEADER_TABLES 0x98
#define TABLES_START 0xC0
#define LINK_FLAG 0x80000000u

/* Whether the part at p starts with a mark that ends in the four letters. */
static int has_mark(const uint8_t *p, const char *letters) {
    return memcmp(p + 4, letters, 4) == 0;
}
#define VAGD_HEADER_BYTES 0x10

#define T0 0
#define T1 1
#define T2 2
#define T3 3
#define T4 4
#define T6 6
#define T8 8

#define TONE_BYTES 0x50
#define TONE_VEL_CURVE 0x16
#define TONE_BEND_UP 0x29
#define TONE_BEND_DOWN 0x2A
#define TONE_SAMPLE 0x32
#define TONE_IN_USE 0x33
#define TONE_PAN 0x37
#define TONE_MIX 0x38
#define TONE_VOLUME 0x39
#define TONE_TUNE 0x3A
#define TONE_DETUNE 0x3C
#define TONE_ENVELOPE1 0x3E
#define TONE_ENVELOPE2 0x40
#define TONE_PRIORITY 0x46

#define KEYS_LAST 0x10
#define KEYS_VEL_CURVE 0x16
#define KEYS_FIRST 0x30
#define KEY_BYTES 0x20
#define KEY_SAMPLE 0x02
#define KEY_PAN 0x07
#define KEY_MIX 0x08
#define KEY_VOLUME 0x09
#define KEY_TUNE 0x0A
#define KEY_DETUNE 0x0C
#define KEY_ENVELOPE1 0x0E
#define KEY_ENVELOPE2 0x10
#define KEY_POLY_FLAGS 0x14
#define KEY_VOICE_GROUP 0x15
#define KEY_PRIORITY 0x16
#define KEY_MAX_VOICES 0x17

#define SAMPLE_RECORD_BYTES 16
#define SAMPLE_LOOP_WORD 4

#define PAIR_KEY_ALIGN 32
#define PAIR_VALUE_ALIGN 64
#define PATH_MAX_BYTES 256

static bool slot_valid(int slot) {
    return slot >= 0 && slot < X3_SND_BANK_SLOTS;
}

/* ---- Files ---- */

ZfsFile *x3_snd_open_file(const char *path) {
    ZfsSystem *files = x3_files_system();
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

void *x3_snd_read_file(const char *path, size_t *size) {
    ZfsFile *file = x3_snd_open_file(path);
    int64_t bytes;
    void *data;

    *size = 0;
    if (file == NULL) {
        zlog_write(x3_snd_log_channel(), ZLOG_WARN, "%s does not exist", path != NULL ? path : "(null)");
        return NULL;
    }
    bytes = zfs_size(file);
    if (bytes <= 0 || x3_snd.scope == NULL) {
        zfs_close(file);
        return NULL;
    }
    data = zmem_alloc(x3_snd.scope, (size_t)bytes, 16, "sound file");
    if (data == NULL || zfs_read(file, 0, data, bytes) != Z_OK) {
        zlog_write(x3_snd_log_channel(), ZLOG_ERROR, "%s cannot be read", path);
        if (data != NULL)
            zmem_free(data);
        zfs_close(file);
        return NULL;
    }
    zfs_close(file);
    *size = (size_t)bytes;
    return data;
}

/* ---- Slots ---- */

static void slot_forget(X3SndBankSlot *s) {
    if (s->table != NULL)
        zmem_free(s->table);
    if (s->samples != NULL)
        zmem_free(s->samples);
    if (s->tones != NULL)
        zmem_free(s->tones);
    if (s->keys != NULL)
        zmem_free(s->keys);
    memset(s, 0, sizeof(*s));
}

void x3_snd_banks_shutdown(void) {
    int slot;

    for (slot = 0; slot < X3_SND_BANK_SLOTS; slot++)
        slot_forget(&x3_snd.slots[slot]);
}

int x3_snd_bank_find_id(uint32_t id) {
    int slot;

    for (slot = 0; slot < X3_SND_BANK_SLOTS; slot++) {
        const X3SndBankSlot *s = &x3_snd.slots[slot];

        if (s->loaded && s->sample_count > 0 && s->id == id)
            return slot;
    }
    return -1;
}

/* The link of a bank without samples is resolved when a voice starts, to the installed bank with
 * that id and samples: the linked bank may be installed after the bank that names it. */
int x3_snd_bank_sample_owner(int slot) {
    const X3SndBankSlot *s;

    if (!slot_valid(slot))
        return -1;
    s = &x3_snd.slots[slot];
    if (!s->loaded)
        return -1;
    if (s->sample_count > 0)
        return slot;
    return s->linked ? x3_snd_bank_find_id(s->link_id) : -1;
}

/* A program of an event stream names a tone of T1. A program at or above the bank's tone count, or a
 * tone not in use, plays the tone of the linked bank when the bank has a link (the banks that link
 * have one unused tone of their own), else nothing. Assumption until compared with the original's
 * sound (formats/sound.md, programs beyond the tone count). */
const X3SndTone *x3_snd_bank_program(int slot, int program, int *sample_slot) {
    const X3SndBankSlot *s = &x3_snd.slots[slot];
    int owner;

    *sample_slot = -1;
    if (!s->loaded)
        return NULL;
    if (program < s->tone_count && s->tones[program].used) {
        *sample_slot = slot;
        return &s->tones[program];
    }
    if (!s->linked)
        return NULL;
    owner = x3_snd_bank_find_id(s->link_id);
    if (owner < 0 || program >= x3_snd.slots[owner].tone_count || !x3_snd.slots[owner].tones[program].used)
        return NULL;
    *sample_slot = owner;
    return &x3_snd.slots[owner].tones[program];
}

/* The start of a slot's share of sound memory. */
static uint32_t slot_address(int slot) {
    uint32_t address = 0;
    int i;

    for (i = 0; i < slot; i++)
        address += (uint32_t)x3_snd.pair_values[i];
    return address;
}

int x3_sndf_pair_table(const int32_t *keys, const int32_t *values) {
    int slot;

    for (slot = 0; slot < X3_SND_BANK_SLOTS; slot++) {
        if (keys[slot] < 0 || values[slot] < 0 || keys[slot] % PAIR_KEY_ALIGN != 0 || values[slot] % PAIR_VALUE_ALIGN != 0)
            return X3_SNDF_ERROR_ARGUMENT;
    }
    x3_snd_lock();
    for (slot = 0; slot < X3_SND_BANK_SLOTS; slot++) {
        x3_snd.pair_keys[slot] = keys[slot];
        x3_snd.pair_values[slot] = values[slot];
    }
    /* A bank that stays installed across the change keeps its samples where they are. Its share must
     * not move: the game releases every slot whose share differs between its layout modes. */
    for (slot = 0; slot < X3_SND_BANK_SLOTS; slot++) {
        const X3SndBankSlot *s = &x3_snd.slots[slot];

        if (s->loaded && s->sample_bytes != 0 &&
            (slot_address(slot) != s->address || s->sample_bytes > (uint32_t)x3_snd.pair_values[slot]))
            zlog_write(x3_snd_log_channel(), ZLOG_WARN, "bank slot %d keeps a bank whose share of sound memory moved", slot);
    }
    if (slot_address(X3_SND_BANK_SLOTS) > ZA_SOUND_MEMORY_SIZE)
        zlog_write(x3_snd_log_channel(), ZLOG_ERROR, "the shares of the bank slots exceed the sound memory");
    x3_snd_unlock();
    return 0;
}

static bool tone_read(const uint8_t *p, X3SndTone *t) {
    uint8_t pan_byte = p[TONE_PAN];

    t->used = p[TONE_IN_USE] != 0;
    t->sample = p[TONE_SAMPLE];
    t->tune = (int16_t)x3_snd_le16(p + TONE_TUNE);
    t->detune = (int16_t)x3_snd_le16(p + TONE_DETUNE);
    t->volume = p[TONE_VOLUME];
    t->pan_from_midi = (pan_byte & 0x80) != 0;
    t->pan = pan_byte & 0x7F;
    t->mix = p[TONE_MIX];
    t->vel_curve = p[TONE_VEL_CURVE];
    t->bend_up = (uint8_t)((int8_t)p[TONE_BEND_UP] > 0 ? (int8_t)p[TONE_BEND_UP] : 0);
    t->bend_down = (uint8_t)((int8_t)p[TONE_BEND_DOWN] > 0 ? (int8_t)p[TONE_BEND_DOWN] : 0);
    t->priority_byte = p[TONE_PRIORITY];
    t->envelope1 = x3_snd_le16(p + TONE_ENVELOPE1);
    t->envelope2 = x3_snd_le16(p + TONE_ENVELOPE2);
    return true;
}

static void key_read(const uint8_t *p, uint8_t vel_curve, X3SndTone *t) {
    uint8_t poly_flags = p[KEY_POLY_FLAGS] & 0x8Fu;
    uint8_t pan_byte = p[KEY_PAN];

    t->used = true;
    t->sample = p[KEY_SAMPLE];
    t->tune = (int16_t)x3_snd_le16(p + KEY_TUNE);
    t->detune = (int16_t)x3_snd_le16(p + KEY_DETUNE);
    t->volume = p[KEY_VOLUME];
    t->pan_from_midi = (pan_byte & 0x80) != 0;
    t->pan = pan_byte & 0x7F;
    t->mix = p[KEY_MIX];
    t->vel_curve = vel_curve;
    t->bend_up = 0;
    t->bend_down = 0;
    t->priority_byte = p[KEY_PRIORITY];
    t->envelope1 = x3_snd_le16(p + KEY_ENVELOPE1);
    t->envelope2 = x3_snd_le16(p + KEY_ENVELOPE2);
    t->poly_flags = poly_flags;
    t->has_group = poly_flags != 0 && p[KEY_MAX_VOICES] > 0;
    t->voice_group = p[KEY_VOICE_GROUP];
    t->max_voices = p[KEY_MAX_VOICES];
}

static void *alloc_zero(size_t bytes, const char *what) {
    void *p = x3_snd.scope != NULL && bytes != 0 ? zmem_alloc(x3_snd.scope, bytes, 16, what) : NULL;

    if (p != NULL)
        memset(p, 0, bytes);
    return p;
}

/* Reads a bank into a slot. Returns NULL, or the reason it is refused. Under the lock. */
static const char *bank_read(int slot, const uint8_t *b) {
    X3SndBankSlot *s = &x3_snd.slots[slot];
    uint32_t bank_size = x3_snd_le32(b + HEADER_BANK_SIZE);
    uint32_t table_size = x3_snd_le32(b + HEADER_TABLE_SIZE);
    uint32_t sample_size = x3_snd_le32(b + HEADER_SAMPLE_SIZE);
    uint32_t table_area = x3_snd_le32(b + HEADER_TABLE_AREA);
    uint32_t link = x3_snd_le32(b + HEADER_LINK);
    uint32_t tables[10];
    int i;

    if (!has_mark(b, "DTPK") || x3_snd_le32(b + 8) != BANK_VERSION || !has_mark(b + HEADER_TBLD, "TBLD"))
        return "it is not a DTPK bank";
    if (table_size < TABLES_START || table_size > bank_size || (sample_size != 0 && (table_area < table_size ||
                                                                                      (uint64_t)table_area + sample_size > bank_size)))
        return "its sizes do not agree";
    /* The original driver refused a bank larger than the share of its slot. */
    if (table_size > (uint32_t)x3_snd.pair_keys[slot] || sample_size > (uint32_t)x3_snd.pair_values[slot])
        return "it is larger than the share of its slot in this layout mode";
    for (i = 0; i < 10; i++) {
        tables[i] = x3_snd_le32(b + HEADER_TABLES + 4 * i);
        if (tables[i] != 0 && (tables[i] < TABLES_START || tables[i] >= table_size))
            return "a table lies outside the tables";
    }

    s->table = alloc_zero(table_size, "sound bank tables");
    if (s->table == NULL)
        return "no memory for its tables";
    memcpy(s->table, b, table_size);
    s->table_size = table_size;
    s->id = x3_snd_le32(b + HEADER_ID);
    s->linked = (link & LINK_FLAG) != 0;
    s->link_id = link & ~LINK_FLAG;
    s->t3 = tables[T3];
    memset(s->midi_mix, 0x0F, sizeof(s->midi_mix));
    memset(s->midi_program, 0xFF, sizeof(s->midi_program));

    /* T0: per-MIDI-channel defaults (program at +0x03, dry/wet routing at +0x09). */
    if (tables[T0] != 0 && (uint64_t)tables[T0] + 2 <= table_size) {
        int group_count = (int)x3_snd_le16(b + tables[T0]) + 1;
        int g;

        for (g = 0; g < group_count; g++) {
            uint32_t goff_at = tables[T0] + 2u + 2u * (uint32_t)g;
            uint16_t goff;
            uint32_t group_at;
            int rec_count;
            int r;

            if ((uint64_t)goff_at + 2 > table_size)
                break;
            goff = x3_snd_le16(b + goff_at);
            if (goff == 0)
                continue;
            group_at = tables[T0] + goff;
            if ((uint64_t)group_at + 8 > table_size)
                continue;
            rec_count = (int)b[group_at] + 1;
            for (r = 0; r < rec_count; r++) {
                uint32_t rec_at = group_at + 8u + 16u * (uint32_t)r;
                uint8_t midi_ch;

                if ((uint64_t)rec_at + 16 > table_size)
                    break;
                if ((b[rec_at] & 0x80) == 0)
                    continue;
                midi_ch = b[rec_at + 1];
                if (midi_ch < X3_SND_MIDI_CHANNELS) {
                    s->midi_program[midi_ch] = b[rec_at + 3];
                    s->midi_mix[midi_ch] = b[rec_at + 9] & 0x0Fu;
                }
            }
        }
    }

    /* T6: reverb preset table (4-byte last-index + preset offsets; preset 0 carries core 0 and
     * core 1 mode, delay and feedback matching SNDFI.IRX 0xa1dc). */
    if (tables[T6] != 0 && (uint64_t)tables[T6] + 8 <= table_size) {
        uint32_t preset_rel = x3_snd_le32(b + tables[T6] + 4);
        uint64_t preset_at = (uint64_t)tables[T6] + (uint64_t)preset_rel;

        if (preset_at + 0x2C <= table_size) {
            int core;

            for (core = 0; core < ZA_CORES; core++) {
                uint64_t c_at = preset_at + 4u + 0x14u * (uint64_t)core;
                int mode = (int)(x3_snd_le32(b + c_at + 4) & 0xFFu);

                s->reverb_mode[core] = (mode >= 0 && mode < ZA_REVERB_TYPE_COUNT) ? mode : ZA_REVERB_STUDIO_C;
                s->reverb_delay[core] = (int)x3_snd_le32(b + c_at + 0x0C);
                s->reverb_feedback[core] = (int)x3_snd_le32(b + c_at + 0x10);
            }
            s->has_reverb = true;
        }
    }

    /* T2: 128-byte velocity curve tables (4-byte last-index header + N * 128 bytes). */
    if (tables[T2] != 0 && (uint64_t)tables[T2] + 4 + 128 <= table_size) {
        uint32_t avail = (table_size - (tables[T2] + 4u)) / 128u;
        uint32_t declared = x3_snd_le32(b + tables[T2]) + 1u;

        s->t2 = tables[T2];
        s->t2_curves = declared < avail ? declared : avail;
    }

    /* T1: one list of tones. */
    if (tables[T1] != 0) {
        uint32_t inner;
        int count;

        if ((uint64_t)tables[T1] + 4 > table_size)
            return "its tone list lies outside the tables";
        inner = tables[T1] + x3_snd_le16(b + tables[T1] + 2);
        if ((uint64_t)inner + 2 > table_size)
            return "its tone list lies outside the tables";
        count = x3_snd_le16(b + inner) + 1;
        s->tones = alloc_zero(sizeof(X3SndTone) * (size_t)count, "sound tones");
        if (s->tones == NULL)
            return "no memory for its tones";
        for (i = 0; i < count; i++) {
            uint32_t at;

            if ((uint64_t)inner + 2 + 2 * (uint64_t)i + 2 > table_size)
                return "its tone list lies outside the tables";
            at = inner + x3_snd_le16(b + inner + 2 + 2 * i);
            if ((uint64_t)at + TONE_BYTES > table_size)
                return "a tone lies outside the tables";
            tone_read(b + at, &s->tones[i]);
        }
        s->tone_count = count;
    }
    /* T4: the key records of tone cues. */
    if (tables[T4] != 0) {
        uint8_t vel_curve;
        int count;

        if ((uint64_t)tables[T4] + KEYS_VEL_CURVE >= table_size)
            return "its key records lie outside the tables";
        count = (int)x3_snd_le16(b + tables[T4] + KEYS_LAST) + 1;
        vel_curve = b[tables[T4] + KEYS_VEL_CURVE];
        if ((uint64_t)tables[T4] + KEYS_FIRST + (uint64_t)count * KEY_BYTES > table_size)
            return "its key records lie outside the tables";
        s->keys = alloc_zero(sizeof(X3SndTone) * (size_t)count, "sound keys");
        if (s->keys == NULL)
            return "no memory for its key records";
        for (i = 0; i < count; i++)
            key_read(b + tables[T4] + KEYS_FIRST + KEY_BYTES * i, vel_curve, &s->keys[i]);
        s->key_count = count;
    }
    /* T8 and the sample area. */
    if (tables[T8] != 0 && sample_size != 0) {
        int count;

        if ((uint64_t)tables[T8] + 4 > table_size)
            return "its sample table lies outside the tables";
        count = (int)x3_snd_le32(b + tables[T8]) + 1;
        if (count <= 0 || (uint64_t)tables[T8] + 4 + (uint64_t)count * SAMPLE_RECORD_BYTES > table_size)
            return "its sample table lies outside the tables";
        if (sample_size < 8 || !has_mark(b + table_area, "VAGD"))
            return "its sample area has no header";
        s->samples = alloc_zero(sizeof(X3SndSample) * (size_t)count, "sound samples");
        if (s->samples == NULL)
            return "no memory for its samples";
        s->address = slot_address(slot);
        if ((uint64_t)s->address + sample_size > ZA_SOUND_MEMORY_SIZE)
            return "its share lies outside the sound memory";
        for (i = 0; i < count; i++) {
            const uint8_t *r = b + tables[T8] + 4 + SAMPLE_RECORD_BYTES * i;
            uint32_t offset = x3_snd_le32(r);
            uint32_t size = x3_snd_le32(r + 12);

            if ((uint64_t)offset + size > sample_size)
                return "a sample lies outside the sample area";
            s->samples[i].address = s->address + offset;
            s->samples[i].size = size;
            s->samples[i].rate = x3_snd_le16(r + 10);
            s->samples[i].loop = x3_snd_le16(r + 8) == SAMPLE_LOOP_WORD;
        }
        s->sample_count = count;
        s->sample_bytes = sample_size;
        /* The whole area goes to the slot's share: its header and the samples at their offsets. */
        za_bank_write(x3_snd.bank, s->address, b + table_area, sample_size);
    }
    return NULL;
}

int x3_sndf_bank_register(int slot, const void *bank) {
    const char *reason;
    int duplicate;

    if (x3_snd.bank == NULL || !x3_snd.started)
        return X3_SNDF_ERROR_NOT_STARTED;
    if (!slot_valid(slot) || bank == NULL)
        return X3_SNDF_ERROR_ARGUMENT;
    x3_snd_lock();
    x3_snd_queue_flush();
    x3_snd_slot_silence(slot);
    slot_forget(&x3_snd.slots[slot]);
    if (x3_snd.pair_keys[slot] == 0 && x3_snd.pair_values[slot] == 0) {
        /* A slot with a {0, 0} share is unallocated in this layout mode (for example slot 9 in
         * battle layout mode 4 for HAK_B11 / formation 218, where Omega Res Novae carries a
         * 0-sample dummy bank). Leave its status idle (0) rather than X3_SNDF_BANK_ERROR (3) so
         * battle sound-slot polling (x3_seBankBusy == 0) does not wait forever. */
        zlog_write(x3_snd_log_channel(), ZLOG_INFO,
                   "bank slot %d has no share in this layout mode, bank skipped", slot);
        x3_snd.slots[slot].generation = ++x3_snd.generation;
        x3_snd_unlock();
        return X3_SNDF_ERROR_ARGUMENT;
    }
    reason = bank_read(slot, bank);
    if (reason != NULL) {
        zlog_write(x3_snd_log_channel(), ZLOG_ERROR, "bank slot %d refuses a bank: %s", slot, reason);
        slot_forget(&x3_snd.slots[slot]);
        x3_snd.slots[slot].status = X3_SNDF_BANK_ERROR;
        x3_snd.slots[slot].generation = ++x3_snd.generation;
        x3_snd_unlock();
        return X3_SNDF_ERROR_ARGUMENT;
    }
    x3_snd.slots[slot].loaded = true;
    x3_snd.slots[slot].status = X3_SNDF_BANK_DONE;
    x3_snd.slots[slot].generation = ++x3_snd.generation;
    if (x3_snd.slots[slot].has_reverb) {
        int core;

        for (core = 0; core < ZA_CORES; core++) {
            x3_snd.reverb_mode[core] = x3_snd.slots[slot].reverb_mode[core];
            x3_snd.reverb_delay[core] = x3_snd.slots[slot].reverb_delay[core];
            x3_snd.reverb_feedback[core] = x3_snd.slots[slot].reverb_feedback[core];
        }
        x3_snd.reverb_loaded = true;
        x3_snd_reverb_apply_all();
    }
    if (x3_snd.slots[slot].sample_count > 0) {
        duplicate = x3_snd_bank_find_id(x3_snd.slots[slot].id);
        if (duplicate >= 0 && duplicate != slot)
            zlog_write(x3_snd_log_channel(), ZLOG_INFO, "bank slots %d and %d hold banks with the id %u", duplicate, slot,
                       x3_snd.slots[slot].id);
    }
    x3_snd_unlock();
    return 0;
}

int x3_sndf_bank_release(int slot) {
    if (!slot_valid(slot))
        return X3_SNDF_ERROR_ARGUMENT;
    if (x3_snd.bank == NULL)
        return X3_SNDF_ERROR_NOT_STARTED;
    x3_snd_lock();
    x3_snd_queue_flush();
    x3_snd_slot_silence(slot);
    slot_forget(&x3_snd.slots[slot]);
    x3_snd.slots[slot].generation = ++x3_snd.generation;
    x3_snd_unlock();
    return 0;
}

int x3_sndf_bank_status(int slot) {
    if (!slot_valid(slot))
        return X3_SNDF_ERROR_ARGUMENT;
    return x3_snd.slots[slot].status;
}
