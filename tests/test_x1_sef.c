/* The effect engine (sef.c) on the converted pack: field effects of the first scenes and the
 * scripts of a battle pack are created through the engine's own entry points and stepped
 * headless for up to 300 frames each.
 *
 * The expected values come from a second reading of the same bytes, written here from the
 * layouts in documentation/formats/effects.md, on a copy of each file that the test reads
 * from the pack by itself:
 *   - a scheduler record is four timeline words and descriptors of three words (category,
 *     command list, setting), ended by a negative category. A setting of 0 or more names
 *     the loop target
 *   - a command list has six-word commands (start, end frame, line header, link, count,
 *     flags) up to a start of 0x400. A line header names a global and a local track table
 *   - global table entry 5 is the speed track (two prefix words, Key3, hundredths). Local
 *     table entries 0 and 1 are the life and its random spread, entry 2 the scale track
 *     (four prefix words, Key5), 4 the colour (Key5), 5 the alpha (two prefix words, Key3)
 *   - a key list ends with the frame word 0x400. A key reached with a jump of 0 or more
 *     sends the track back to the key of that index, which then takes its frame
 * Each frame every live particle's colour, alpha, scale and speed are compared with a
 * closed-form evaluation of its track at the particle's age.
 *
 * The image mapper (sv_get_image_item.c), the timelines (sdv.c) and the battle overlay
 * are not linked. Weak stand-ins take their place. Exit code 77 means that the pack is not
 * there and the test was skipped. */
#include "main/game_loop_state.h"
#include "main/act_1.h"
#include "main/exm_2.h"
#include "main/sc_get.h"
#include "ov01/m_cam.h"
#include "main/sef.h"
#include "main/sm_initilize.h"
#include "main/srs.h"
#include "main/xgl_cd.h"
#include "main/xgl_render.h"
#include "main/xgl_sound.h"
#include "main/xgl_studio.h"
#include "main/xgl_thread.h"
#include "sc_wait_parse_script.h"
#include "x1_effect.h"
#include "x1_files.h"
#include "zohar/zfs.h"
#include "zohar/zmem.h"
#include "zohar/zrt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x1_test_data.h"

#undef printf

/* Functions of sef.c and srs.c that no shared header declares. */
void x1_sefInitEffect(void);
void x1_sefInitEffectBattle(void);
void x1_sefCreateEffect(SefEffectRequest *request);
void x1_sefSetupPlayer(int character_id, int setup_value_1, int setup_value_2, int setup_value_3);
void x1_sefSetupEnemy(int character_id);
void x1_sefDeleteEffectCf(SchedulerState *scheduler);
void x1_sefHitEffect(void);
int x1_sefCheckLoad(void);
int x1_sefIsFinishEffect(int effect_no);
void *x1_sefGetLineAdr(int line_index);
void x1_sefGetParentMatrix(SchedulerState *scheduler, int index, Matrix4 *matrix);
int x1_sefLerpVector(const SefKey5 *keys, void *state_data);

#define PACK_PATH X1_TEST_MAIN_PACK
#define NAME_ENTRIES 3072
#define NAME_BYTES 16
#define MAX_FRAMES 300
#define KEY_END 0x400

/* ---- Checks ---- */
static int failures;
static int checks;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            printf("FAILED line %d: %s\n", __LINE__, #condition);                                                      \
        }                                                                                                              \
    } while (0)

#define CHECK_INT(actual, expected)                                                                                    \
    do {                                                                                                               \
        long long actual_value = (actual);                                                                             \
        long long expected_value = (expected);                                                                         \
        checks++;                                                                                                      \
        if (actual_value != expected_value) {                                                                          \
            failures++;                                                                                                \
            printf("FAILED line %d: %s is %lld, expected %lld\n", __LINE__, #actual, actual_value, expected_value);    \
        }                                                                                                              \
    } while (0)

static ZfsSystem *files;
static ZmemScope *scope;

/* ---- Stand-ins for the image mapper ---- */
#define STAND_IN __attribute__((weak))

typedef struct TestList {
    void *file;
    int count;
    SefImageItem entries[256];
} TestList;

static TestList lists[SRS_RES_COUNT];

STAND_IN void x1_svInitImageMapper(void) {
    memset(lists, 0, sizeof(lists));
}

/* The original registered the chunk list whose first entry is the file. */
STAND_IN void x1_svAddImageMapper(int type, int width, void *chunk, int height) {
    TestList *list = &lists[type];
    void *file = ((void **)chunk)[0];
    const X1EffectChunk *c;

    (void)width;
    (void)height;
    memset(list, 0, sizeof(*list));
    list->file = file;
    for (c = x1_effect_chunk_first(file, 0); c != 0; c = x1_effect_chunk_next(file, 0, c)) {
        SefImageItem *entry;

        if (c->kind == X1_EFFECT_CHUNK_END || c->kind == X1_EFFECT_CHUNK_FILE || list->count >= 256)
            continue;
        entry = &list->entries[list->count++];
        entry->used = 1;
        entry->type_flags = (unsigned short)(c->typeFlags & 0xFF);
        entry->name = c->name;
        entry->width = (unsigned short)c->width;
        entry->height = c->height;
        if (c->kind == X1_EFFECT_CHUNK_SCRIPT || c->kind == X1_EFFECT_CHUNK_EMBEDDED) {
            entry->resource_kind = X1_EFFECT_CHUNK_SCRIPT;
            entry->data = x1_effect_chunk_script(c);
        } else {
            entry->resource_kind = c->kind == X1_EFFECT_CHUNK_PACK_IMAGE ? X1_EFFECT_CHUNK_IMAGE : c->kind;
            entry->data = x1_effect_chunk_data(c);
        }
    }
}

STAND_IN void x1_svDeleteImageMapper(int type) {
    memset(&lists[type], 0, sizeof(lists[type]));
}

/* The first script entry whose name starts with the effect's name. The battle image list
 * gives its first entry without a look at the name. */
STAND_IN void **x1_svGetScript(int effectNo) {
    const char *name = x1_srsGetEsdData(effectNo);
    TestList *list;
    int i;

    if (name == 0)
        return 0;
    list = &lists[x1_sefSearchMapperIndex(effectNo)];
    if (list == &lists[SRS_RES_BATTLE_IMAGE]) {
        if (list->entries[0].used != 0 && list->entries[0].resource_kind != 0)
            return (void **)&list->entries[0].data;
    }
    for (i = 0; i < list->count; i++) {
        SefImageItem *entry = &list->entries[i];
        if (entry->used != 0 && entry->resource_kind == X1_EFFECT_CHUNK_SCRIPT &&
            strncmp(name, entry->name, strlen(name)) == 0)
            return (void **)&entry->data;
    }
    return 0;
}

static int image_lookups;
static int image_misses;

STAND_IN void *x1_svGetImageListItem(int type, unsigned int flags) {
    TestList *list;
    int i;

    image_lookups++;
    if (flags & 0x100)
        list = &lists[0];
    else if (flags & 0x200)
        list = &lists[type];
    else if (flags & 0x400)
        list = &lists[type];
    else if (flags & 0x1000)
        list = &lists[type];
    else if (flags & 0x800)
        list = &lists[SRS_RES_CF_IMAGE];
    else
        list = &lists[SRS_RES_BATTLE_IMAGE];
    for (i = 0; i < list->count; i++)
        if (list->entries[i].used != 0 && list->entries[i].type_flags == (flags & 0xFF) &&
            list->entries[i].resource_kind != X1_EFFECT_CHUNK_SCRIPT)
            return &list->entries[i];
    image_misses++;
    return 0;
}

STAND_IN int x1_svFileLoadScript(int cfId, int effectNo) {
    (void)cfId;
    (void)effectNo;
    return 0;
}
STAND_IN void x1_svDrawScheduler(void) {}
STAND_IN void x1_svDrawScheduler3D(int flags) {
    (void)flags;
}
STAND_IN void x1_svDrawScheduler2D(int flags) {
    (void)flags;
}

/* ---- Replacements for the timelines of sdv.c ----
 *
 * The test counts the steps that the scheduler hands to sdv.c, so these definitions replace
 * the real ones (the test is linked first with --allow-multiple-definition). */
#define REPLACES
static int timeline_steps;
static int camera_choices; /* sefCreateScheduler2 asks once for each scheduler it starts */

REPLACES int x1_sdvSelectCamera(void *choice, short *table, const unsigned short *cameraTable) {
    camera_choices++;
    (void)choice;
    (void)table;
    (void)cameraTable;
    return 0;
}
REPLACES void x1_sdvExecAmbient(void) {}
REPLACES void x1_sdvInitAmbient(void) {}
REPLACES void x1_sdvInitSpecialWork(void) {}
REPLACES void x1_sdvClearSpecialWork(void) {}
REPLACES void x1_sdvShow(float reached) {
    (void)reached;
}
REPLACES void x1_sdvShowFinish(void) {}
REPLACES void x1_sdvScheduleSound(void *sound) {
    (void)sound;
    timeline_steps++;
}
REPLACES void x1_sdvScheduleCamera(void *camera) {
    (void)camera;
}
REPLACES void x1_sdvExecSpecial(void *special, void *work) {
    (void)special;
    (void)work;
}
REPLACES void x1_sdvDrawSpecial(void *special, void *work) {
    (void)special;
    (void)work;
}
REPLACES void x1_sdvScheduleAlter(void *alter, void *request) {
    (void)alter;
    (void)request;
}
REPLACES void x1_sdvInitAlters(void) {}
REPLACES void x1_sdvDestroyAlters(void) {}
REPLACES void x1_sdvExecAlters(void) {}
REPLACES void x1_sdvSetAmbState(int state, int effect_no) {
    (void)state;
    (void)effect_no;
}
REPLACES void x1_sdvSetAmbState2(int state, int effect_no) {
    (void)state;
    (void)effect_no;
}

/* ---- Stand-ins for the frame services that this test does not run ---- */
STAND_IN GameLoopState x1_GameLoopState;
STAND_IN XglRenderState x1_sRender;
static StudioCamera camera;
static int sounds_stopped;

/* The constants of the math library of the battle overlay. */
STAND_IN const Vector4 x1_McMathUnitVector = {0.0f, 0.0f, 0.0f, 1.0f};
STAND_IN const float x1_McMathUnitMatrix[4][4] = {
    {1.0f, 0.0f, 0.0f, 0.0f},
    {0.0f, 1.0f, 0.0f, 0.0f},
    {0.0f, 0.0f, 1.0f, 0.0f},
    {0.0f, 0.0f, 0.0f, 1.0f},
};

STAND_IN StudioCamera *x1_xglStudioGetActiveCamera(void) {
    return &camera;
}
STAND_IN StudioCamera *x1_xglStudioGetCamera2(int camera_id) {
    (void)camera_id;
    return &camera;
}
/* The actors of the test have no model, so they have no accessory joints. */
STAND_IN int x1_ACT_jointGetAccessories(Actor *x1_actor, unsigned int accessoryId) {
    (void)x1_actor;
    (void)accessoryId;
    return -1;
}
STAND_IN void x1_xglSoundEffectStopID(int soundEffectId, int source) {
    (void)soundEffectId;
    (void)source;
    sounds_stopped++;
}

/* ---- Stand-ins for the battle overlay ---- */
static int missiles;

STAND_IN int x1_MEfCreate(MissileSpawn *spawn) {
    (void)spawn;
    missiles++;
    return 1;
}
STAND_IN int x1_MMvPlay(const char *filename) {
    (void)filename;
    return 0;
}
STAND_IN int x1_MMvIsPlaying(void) {
    return 0;
}
STAND_IN int x1_nusumeGet(void) {
    return 0;
}
STAND_IN void x1_mapDispOn(int value) {
    (void)value;
}
STAND_IN void x1_mapDispOff(int value) {
    (void)value;
}
STAND_IN Vector4 *x1_MCamGetCurrentCoord(Vector4 *position, int mode) {
    (void)mode;
    return position;
}
STAND_IN void x1_MCamSet(unsigned int mode, MCamPointParams *position) {
    (void)mode;
    (void)position;
}

/* ---- The second reading of the bytes ---- */
static int rd16s(const unsigned char *p) {
    return (short)(unsigned short)((unsigned int)p[0] | (unsigned int)p[1] << 8);
}
static int rd16(const unsigned char *p) {
    return (int)((unsigned int)p[0] | (unsigned int)p[1] << 8);
}
static int word(const unsigned char *table, int index) {
    return rd16(table + 2 * index);
}
static int sword(const unsigned char *table, int index) {
    return rd16s(table + 2 * index);
}
static unsigned long long hash_bytes(const unsigned char *p, size_t size) {
    unsigned long long h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < size; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static unsigned char *ref_load(const char *path, int *size) {
    ZfsFile *file = zfs_open(files, path);
    unsigned char *data;

    *size = 0;
    if (!file)
        return 0;
    *size = (int)zfs_size(file);
    data = malloc((size_t)*size + 1);
    if (zfs_read(file, 0, data, *size) != 0) {
        free(data);
        data = 0;
    }
    zfs_close(file);
    return data;
}

/* An address word of a table: 0 and 0xFFFF are none. */
static int ref_address(int value) {
    return value == 0xFFFF ? 0 : value;
}

/* A loaded file and the test's own copy of its bytes. */
typedef struct Region {
    const unsigned char *loaded;
    unsigned char *bytes;
    int size;
    unsigned long long hash;
    char name[64];
} Region;

static Region regions[32];
static int region_count;

static Region *region_add(const void *loaded, const char *path, const char *name) {
    Region *r = &regions[region_count];
    int size = 0;

    r->bytes = ref_load(path, &size);
    CHECK(r->bytes != 0);
    if (!r->bytes)
        return 0;
    r->loaded = loaded;
    r->size = size;
    CHECK(memcmp(loaded, r->bytes, (size_t)size) == 0);
    r->hash = hash_bytes(loaded, (size_t)size);
    snprintf(r->name, sizeof(r->name), "%s", name);
    region_count++;
    return r;
}

static void regions_verify(const char *when) {
    int changed = 0;
    for (int i = 0; i < region_count; i++)
        if (hash_bytes(regions[i].loaded, (size_t)regions[i].size) != regions[i].hash) {
            printf("changed %s: %s\n", when, regions[i].name);
            changed++;
        }
    CHECK_INT(changed, 0);
    printf("%s: %d loaded files hashed again, %d changed\n", when, region_count, changed);
}

/* The copy of the bytes of a place in a loaded file, and how many bytes follow it there. */
static const unsigned char *ref_place(const void *loaded, int *left) {
    const unsigned char *p = loaded;
    for (int i = 0; i < region_count; i++)
        if (p >= regions[i].loaded && p < regions[i].loaded + regions[i].size) {
            *left = (int)(regions[i].loaded + regions[i].size - p);
            return regions[i].bytes + (p - regions[i].loaded);
        }
    *left = 0;
    return 0;
}

/* ---- The tables of an effect, read from the copy ---- */
#define TABLE_WORDS_MAX 8192
enum { TRACK_SPEED, TRACK_SCALE, TRACK_COLOUR, TRACK_ALPHA, TRACK_KINDS };

typedef struct RefRecord {
    int word;
    int loops;   /* a descriptor names a loop target */
    int endless; /* a line without an end frame */
    int lo;      /* the earliest frame at which all slots can have ended */
    int hi;      /* the latest */
    /* The same for a request with a special value and hits from frame HIT_FRAME on. */
    int waits; /* a slot waits for the special value or signals a hit */
    int hit_lo;
    int hit_hi;
} RefRecord;

#define HIT_FRAME 20
#define HIT_STEP 10
#define HIT_COUNT 4

typedef struct RefTable {
    const short *loaded;
    const unsigned char *bytes;
    int words;
    unsigned char tracks[TRACK_KINDS][TABLE_WORDS_MAX / 8];
    int track_count[TRACK_KINDS];
    RefRecord records[32];
    int record_count;
} RefTable;

static RefTable tables[48];
static int table_count;

static void mark_track(RefTable *t, int kind, int offset) {
    if (offset <= 0 || offset >= TABLE_WORDS_MAX)
        return;
    if (!(t->tracks[kind][offset >> 3] & (1 << (offset & 7))))
        t->track_count[kind]++;
    t->tracks[kind][offset >> 3] |= (unsigned char)(1 << (offset & 7));
}

static int has_track(const RefTable *t, int kind, int offset) {
    return offset > 0 && offset < TABLE_WORDS_MAX && (t->tracks[kind][offset >> 3] & (1 << (offset & 7))) != 0;
}

/* Reads one scheduler record: its tracks, whether it loops and when it ends, for a
 * request without a special value. */
static void ref_record(RefTable *t, int record) {
    const unsigned char *b = t->bytes;
    RefRecord *r;
    int d;

    for (int i = 0; i < t->record_count; i++)
        if (t->records[i].word == record)
            return;
    if (t->record_count >= 32 || record <= 0 || record + 4 >= t->words)
        return;
    r = &t->records[t->record_count++];
    memset(r, 0, sizeof(*r));
    r->word = record;
    for (d = 0; d < SEF_EFFECT_COUNT; d++) {
        int at = record + 4 + 3 * d;
        int category = sword(b, at);
        int list = ref_address(word(b, at + 1));
        int setting = sword(b, at + 2);
        int start = category & 0x3FF;
        int lo;
        int hi;

        if (category < 0)
            break;
        if (setting >= 0)
            r->loops = 1;
        if (setting == -0x100)
            continue; /* filled only with bit 0 of initFlags */
        if (category & 0x3800)
            r->waits = 1;
        if ((category & 0x1000) || (category & 0x2800) || list == 0) {
            /* Without a special value a slot that waits for it ends at once, one that
             * signals ends at its start frame. A slot without commands ends at its start. */
            lo = hi = (category & 0x1000) ? 0 : start;
            if (list == 0) {
                if (lo > r->hit_lo)
                    r->hit_lo = lo;
                if (hi > r->hit_hi)
                    r->hit_hi = hi;
            }
        }
        if (list != 0) {
            int last = 0;
            int life = 0;
            for (int c = 0; c < SEF_EFFECT_LINE_COUNT; c++) {
                int cmd = list + 6 * c;
                int begin = sword(b, cmd);
                int end = sword(b, cmd + 1);
                int header = ref_address(word(b, cmd + 2));
                int global;
                int local;
                if (begin >= 1024)
                    break;
                if (end == 0)
                    r->endless = 1;
                if (end > last)
                    last = end;
                if (header == 0)
                    continue;
                global = ref_address(word(b, header));
                local = ref_address(word(b, header + 1));
                if (global != 0)
                    mark_track(t, TRACK_SPEED, ref_address(word(b, global + 5)));
                if (local != 0) {
                    int l = word(b, local) + word(b, local + 1);
                    if (l > life)
                        life = l;
                    mark_track(t, TRACK_SCALE, ref_address(word(b, local + 2)));
                    mark_track(t, TRACK_COLOUR, ref_address(word(b, local + 4)));
                    mark_track(t, TRACK_ALPHA, ref_address(word(b, local + 5)));
                }
            }
            /* With the special value and the hits, a slot that waits starts at a hit. Each
             * hit starts one waiting slot, the first in the order of the slots. */
            {
                int wait = (category & 0x1000) != 0;
                int hit_lo = (wait ? HIT_FRAME - 2 : start) + last;
                int hit_hi = (wait ? HIT_FRAME + HIT_STEP * (HIT_COUNT - 1) + 2 : start) + last + 2 * life + 8;
                if (hit_lo > r->hit_lo)
                    r->hit_lo = hit_lo;
                if (hit_hi > r->hit_hi)
                    r->hit_hi = hit_hi;
            }
            if (!(category & 0x3800)) {
                lo = start + last;
                hi = start + last + 2 * life + 8;
            }
        }
        if (lo > r->lo)
            r->lo = lo;
        if (hi > r->hi)
            r->hi = hi;
    }
}

/* Walks the program of a table from its entry to EXIT and reads every scheduler record
 * that it names. Returns the number of schedulers the program starts for one task. */
static int ref_program(RefTable *t, int variant, int single_variant, int *first_record) {
    const unsigned char *b = t->bytes;
    int pc = word(b, word(b, 0));
    int schedulers = 0;
    int commands = 0;

    *first_record = 0;
    while (pc > 0 && pc < t->words && commands++ < 256) {
        int op = word(b, pc++);
        int n;
        switch (op) {
        case 4: return schedulers;
        case 15: break;
        case 52: pc++; break;
        case 54: break;
        case 60:
            n = ref_address(word(b, pc++));
            if (n != 0) {
                ref_record(t, n);
                schedulers++;
                if (*first_record == 0)
                    *first_record = n;
            }
            break;
        case 61: {
            int count = word(b, pc++);
            int selector = single_variant ? 1 : variant;
            for (int i = 0; i < count; i++)
                ref_record(t, ref_address(word(b, pc + i)));
            n = selector < count ? ref_address(word(b, pc + selector)) : 0;
            pc += count;
            if (n != 0) {
                schedulers++;
                if (*first_record == 0)
                    *first_record = n;
            }
            break;
        }
        case 62: {
            int first;
            int second;
            pc++;
            first = ref_address(word(b, pc++));
            second = ref_address(word(b, pc++));
            ref_record(t, first);
            ref_record(t, second);
            schedulers += (first != 0) + (second != 0);
            if (*first_record == 0)
                *first_record = first != 0 ? first : second;
            break;
        }
        case 72: pc++; /* fallthrough */
        case 71: pc++; break;
        default: return -1;
        }
    }
    return -1;
}

static RefTable *ref_table(const short *loaded) {
    RefTable *t;
    int left = 0;

    for (int i = 0; i < table_count; i++)
        if (tables[i].loaded == loaded)
            return &tables[i];
    if (table_count >= 48)
        return 0;
    t = &tables[table_count++];
    memset(t, 0, sizeof(*t));
    t->loaded = loaded;
    t->bytes = ref_place(loaded, &left);
    t->words = left / 2 < TABLE_WORDS_MAX ? left / 2 : TABLE_WORDS_MAX;
    if (!t->bytes)
        return 0;
    return t;
}

static RefRecord *ref_find_record(RefTable *t, int record) {
    for (int i = 0; i < t->record_count; i++)
        if (t->records[i].word == record)
            return &t->records[i];
    return 0;
}

/* ---- Keys, evaluated in closed form ---- */
typedef struct RefKeys {
    int n;
    int frame[64];
    int value[64][3];
    int loop_key; /* the first key after the first with a jump of 0 or more, 0 for none */
    int loop_to;
    int usable; /* frames increase and the loop goes backward */
} RefKeys;

static void ref_keys(const unsigned char *p, int shape, RefKeys *k) {
    memset(k, 0, sizeof(*k));
    k->usable = 1;
    while (k->n < 64) {
        const unsigned char *key = p + 2 * shape * k->n;
        int frame = rd16s(key);
        int jump;
        if (frame == KEY_END)
            break;
        k->frame[k->n] = frame;
        for (int c = 0; c < shape - 2; c++)
            k->value[k->n][c] = rd16s(key + 2 + 2 * c);
        jump = rd16s(key + 2 * (shape - 1));
        if (k->n > 0 && jump >= 0 && k->loop_key == 0) {
            k->loop_key = k->n;
            k->loop_to = jump;
        }
        k->n++;
    }
    if (k->n == 0 || k->n == 64)
        k->usable = 0;
    {
        int last = k->loop_key != 0 ? k->loop_key : k->n - 1;
        for (int i = 1; i <= last && i < k->n; i++)
            if (k->frame[i] <= k->frame[i - 1])
                k->usable = 0;
    }
    if (k->loop_key != 0 && (k->loop_to >= k->loop_key || k->frame[k->loop_key] <= k->frame[k->loop_to]))
        k->usable = 0;
}

/* The value of component c at frame t: the frame is folded into the loop, then the two
 * keys around it are blended. Before the first key the first two are extended, behind the
 * last key its value holds. */
static float ref_eval(const RefKeys *k, int t, int c) {
    int last = k->n - 1;
    int i = 0;
    float factor;

    if (k->n == 1)
        return (float)k->value[0][c];
    if (k->loop_key != 0) {
        int period = k->frame[k->loop_key] - k->frame[k->loop_to];
        if (t >= k->frame[k->loop_key])
            t = k->frame[k->loop_to] + (t - k->frame[k->loop_key]) % period;
        last = k->loop_key;
    } else if (t >= k->frame[last]) {
        return (float)k->value[last][c];
    }
    for (int j = 0; j < last; j++)
        if (k->frame[j] <= t)
            i = j;
    factor = (float)(t - k->frame[i]) / (float)(k->frame[i + 1] - k->frame[i]);
    return (float)(k->value[i + 1][c] - k->value[i][c]) * factor + (float)k->value[i][c];
}

/* ---- Watching the engine ---- */
typedef struct Watch {
    int frames;
    int peak_schedulers;
    int peak_lines;
    int peak_particles;
    int created; /* schedulers started */
    int created_before;
    int compared[TRACK_KINDS];
    int differ[TRACK_KINDS];
    int skipped;
    int not_finite;
    int unknown_track;
    int count_mismatch;
} Watch;

static unsigned char seen_in_use[SEF_SCHEDULER_COUNT];

static int finite4(const float *v) {
    return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]) && isfinite(v[3]);
}

static int moving_values; /* values compared on tracks of more than one key */
static int looping_values;

static void count_kind(const RefKeys *k) {
    if (k->n > 1)
        moving_values++;
    if (k->loop_key != 0)
        looping_values++;
}

static void compare_int(Watch *w, int kind, int actual, float expected) {
    int e = (int)expected;
    w->compared[kind]++;
    if (actual != e) {
        if (w->differ[kind] < 3)
            printf("  track %d: %d, expected %d (%f)\n", kind, actual, e, (double)expected);
        w->differ[kind]++;
    }
}

static void compare_float(Watch *w, int kind, float actual, float expected) {
    w->compared[kind]++;
    if (fabsf(actual - expected) > 1e-5f * (1.0f + fabsf(expected))) {
        if (w->differ[kind] < 3)
            printf("  track %d: %f, expected %f\n", kind, (double)actual, (double)expected);
        w->differ[kind]++;
    }
}

/* The word index of a place in a table. */
static int offset_in(const short *table, const void *place) {
    return (int)((const short *)place - table);
}

static void check_particle(Watch *w, RefTable *t, const SefLineData *line, const SefParticle *p) {
    RefKeys k;
    int age = p->age;

    if (!finite4(&p->position.x) || !finite4(&p->scale.x) || !finite4(&p->direction.x) ||
        !finite4(&p->localMatrix[0][0]) || !finite4(&p->localMatrix[3][0]))
        w->not_finite++;
    if (!t)
        return;
    if (line->colorKeys != 0) {
        int at = offset_in(t->loaded, line->colorKeys);
        if (!has_track(t, TRACK_COLOUR, at))
            w->unknown_track++;
        ref_keys(t->bytes + 2 * at, 5, &k);
        if (k.usable)
            count_kind(&k);
        if (k.usable)
            for (int c = 0; c < 3; c++)
                compare_int(w, TRACK_COLOUR, p->colorTrack.vector.ints[c], ref_eval(&k, age, c));
        else
            w->skipped++;
    }
    if (line->alphaKeys != 0) {
        int at = offset_in(t->loaded, line->alphaKeys);
        if (!has_track(t, TRACK_ALPHA, at))
            w->unknown_track++;
        ref_keys(t->bytes + 2 * (at + 2), 3, &k);
        if (k.usable)
            count_kind(&k);
        if (k.usable)
            compare_int(w, TRACK_ALPHA, p->alphaTrack.value, (float)(short)(int)ref_eval(&k, age, 0));
        else
            w->skipped++;
    }
    if (line->scaleKeys != 0) {
        int at = offset_in(t->loaded, line->scaleKeys);
        if (!has_track(t, TRACK_SCALE, at))
            w->unknown_track++;
        ref_keys(t->bytes + 2 * (at + 4), 5, &k);
        if (k.usable)
            count_kind(&k);
        if (k.usable)
            for (int c = 0; c < 3; c++)
                compare_int(w, TRACK_SCALE, p->scaleTrack.vector.ints[c], ref_eval(&k, age, c));
        else
            w->skipped++;
    }
    {
        int at = offset_in(t->loaded, line->global.speed);
        if (at > 0 && at < t->words) {
            if (!has_track(t, TRACK_SPEED, at))
                w->unknown_track++;
            ref_keys(t->bytes + 2 * (at + 2), 3, &k);
            if (k.usable)
                count_kind(&k);
            if (k.usable)
                compare_float(w, TRACK_SPEED, p->speedTrack.value, ref_eval(&k, age, 0) * 0.01f);
            else
                w->skipped++;
        }
    }
}

/* Looks at the engine after a frame. */
static void watch_frame(Watch *w) {
    SchedulerState *schedulers = x1_sefGetScheduler();
    X1EffectCounts counts;
    int lines = 0;
    int particles = 0;

    x1_sefGetCounts(&counts);
    w->created = camera_choices - w->created_before;
    if (counts.schedulers > w->peak_schedulers)
        w->peak_schedulers = counts.schedulers;
    if (counts.lines > w->peak_lines)
        w->peak_lines = counts.lines;
    if (counts.particles > w->peak_particles)
        w->peak_particles = counts.particles;
    if (counts.particles + counts.freeParticles != X1_EFFECT_PARTICLE_HANDLES ||
        counts.schedulers > SEF_SCHEDULER_COUNT || counts.lines > SEF_LINE_COUNT)
        w->count_mismatch++;

    for (int s = 0; s < SEF_SCHEDULER_COUNT; s++) {
        SchedulerState *scheduler = &schedulers[s];
        if (scheduler->inUse == 0) {
            seen_in_use[s] = 0;
            continue;
        }
        if (!seen_in_use[s]) {
            if (getenv("SEF_TRACE"))
                printf("  frame %d: scheduler %d of effect %d starts, flags 0x%x\n", w->frames, s, scheduler->effectNo,
                       scheduler->flags);
        }
        seen_in_use[s] = 1;
        if (!finite4(&scheduler->localMatrix[3][0]) || !finite4(&scheduler->position.x))
            w->not_finite++;
        for (int e = 0; e < SEF_EFFECT_COUNT; e++) {
            const EffectData *effect = &scheduler->effects[e];
            if (effect->owner == SEF_SLOT_EMPTY)
                continue;
            for (int l = 0; l < SEF_EFFECT_LINE_COUNT; l++) {
                const SefLineData *line;
                RefTable *t;
                if (effect->lineHandles[l] < 0)
                    continue;
                line = x1_sefGetLineAdr(effect->lineHandles[l]);
                lines++;
                if (!finite4(&line->position.x) || !finite4(&line->targetPosition.x))
                    w->not_finite++;
                t = 0;
                for (int i = 0; i < table_count; i++)
                    if (tables[i].loaded == scheduler->scriptAddress)
                        t = &tables[i];
                for (int h = 0; h < SEF_LINE_PARTICLE_COUNT; h++) {
                    if (line->particles[h] < 0)
                        continue;
                    particles++;
                    check_particle(w, t, line, x1_sevGetPtAllocator2(line->particles[h]));
                }
            }
        }
    }
    /* Every line and particle that the tables count belongs to a slot of a live scheduler. */
    if (lines != counts.lines || particles != counts.particles)
        w->count_mismatch++;
}

static void watch_report(const char *name, int n, const Watch *w) {
    int compared = 0;
    int differ = 0;
    for (int k = 0; k < TRACK_KINDS; k++) {
        compared += w->compared[k];
        differ += w->differ[k];
    }
    printf("%-10s %4d: %d schedulers, peak %d lines %d particles, %d frames, %d key values compared, %d differ, %d "
           "tracks skipped\n",
           name, n, w->created, w->peak_lines, w->peak_particles, w->frames, compared, differ, w->skipped);
    CHECK_INT(differ, 0);
    CHECK_INT(w->not_finite, 0);
    CHECK_INT(w->unknown_track, 0);
    CHECK_INT(w->count_mismatch, 0);
    CHECK(w->peak_particles <= X1_EFFECT_PARTICLE_HANDLES);
}

static void check_empty(const char *when) {
    X1EffectCounts counts;
    x1_sefGetCounts(&counts);
    if (counts.schedulers != 0 || counts.lines != 0 || counts.particles != 0 ||
        counts.freeParticles != X1_EFFECT_PARTICLE_HANDLES)
        printf("not empty %s: %d schedulers, %d lines, %d particles, %d free handles\n", when, counts.schedulers,
               counts.lines, counts.particles, counts.freeParticles);
    CHECK_INT(counts.schedulers, 0);
    CHECK_INT(counts.lines, 0);
    CHECK_INT(counts.particles, 0);
    CHECK_INT(counts.freeParticles, X1_EFFECT_PARTICLE_HANDLES);
}

static struct {
    int effects;
    int frames;
    int compared;
    int schedulers;
} totals;

static void add_totals(const Watch *w) {
    totals.effects++;
    totals.frames += w->frames;
    totals.schedulers += w->created;
    for (int k = 0; k < TRACK_KINDS; k++)
        totals.compared += w->compared[k];
}

/* The effect number of a script chunk: the number whose name is the chunk's name without
 * its extension. */
static int chunk_effect_number(const char *chunk_name) {
    char name[48];
    char *dot;
    snprintf(name, sizeof(name), "%s", chunk_name);
    dot = strrchr(name, '.');
    if (dot)
        *dot = 0;
    return x1_srsEffectNameToID(name);
}

/* ---- The field ---- */
static const char *const field_names[] = {"eve003", "eve116", "eve119", "eve172", "ef30205a", "ef30106"};
#define FIELD_COUNT (int)(sizeof(field_names) / sizeof(field_names[0]))

static void run_field_effect(const char *name, int n) {
    int offset = 0;
    short *table;
    RefTable *t;
    RefRecord *record;
    int first = 0;
    Watch w;
    SchedulerState *scheduler;
    Vector4 position = {10.0f, 0.0f, -20.0f, 1.0f};
    Vector4 rotation = {0.0f, 0.5f, 0.0f, 0.0f};
    int character = 0;
    int type = 0;
    int limit;

    CHECK(n > 0);
    if (n <= 0)
        return;
    x1_srsAnalyzeEftNo(n, &character, &type);
    x1_sefLoadEffectCf(0, n);
    while (x1_sefCheckLoad())
        x1_xglSleep();
    if (type == SRS_RES_EFFECT) {
        int slot = x1_sefSearchMapperIndex(n) - SRS_RES_EFFECT;
        char path[96];
        CHECK(slot >= 0 && slot < SRS_EFFECT_SLOTS);
        if (slot < 0 || slot >= SRS_EFFECT_SLOTS)
            return;
        snprintf(path, sizeof(path), "data\\simajiri\\esd\\%s.esd", name);
        region_add(x1__srsMemRes.effectData[slot], path, path);
    }

    table = x1_scAnalyzeScriptCf(n, &offset);
    CHECK(table != 0);
    if (!table)
        return;
    t = ref_table(table);
    CHECK(t != 0);
    if (!t)
        return;
    CHECK(ref_program(t, x1_srsGetEffect2Idx(n), 0, &first) >= 0);
    /* The field reads the first scheduler record of the program without running it. */
    CHECK_INT(offset, first);
    record = ref_find_record(t, first);
    CHECK(record != 0);
    if (!record)
        return;

    memset(&w, 0, sizeof(w));
    w.created_before = camera_choices;
    memset(seen_in_use, 0, sizeof(seen_in_use));
    scheduler = x1_sefCreateEffectCf(n, &position, &rotation);
    CHECK(scheduler != 0);
    if (!scheduler)
        return;
    CHECK_INT(scheduler->flags & 0x412, 0x412);
    CHECK(scheduler->scriptAddress == table);
    CHECK(scheduler->position.x == 10.0f && scheduler->position.z == -20.0f && scheduler->rotation.y == 0.5f);
    CHECK(scheduler->scale.x == 1.0f && scheduler->scale.w == 1.0f);
    CHECK_INT(scheduler->effectNo, n);
    CHECK_INT(scheduler->mapperIndex, x1_sefSearchMapperIndex(n));
    /* 300 frames, or as long as the tables say the effect can last when it ends by itself. */
    limit = MAX_FRAMES;
    if (!record->loops && !record->endless && record->hi + 2 > limit)
        limit = record->hi + 2;
    while (w.frames < limit && scheduler->inUse != 0) {
        x1_sefExecEffect();
        w.frames++;
        watch_frame(&w);
    }
    if (record->loops || record->endless) {
        /* It runs until the scene deletes it. */
        CHECK(scheduler->inUse != 0);
        x1_sefDeleteEffectCf(scheduler);
    } else {
        CHECK(scheduler->inUse == 0);
        if (w.frames < record->lo || w.frames > record->hi)
            printf("%s: ended after %d frames, the tables say %d to %d\n", name, w.frames, record->lo, record->hi);
        CHECK(w.frames >= record->lo && w.frames <= record->hi);
    }
    CHECK_INT(w.created, 1);
    x1_sefExecEffect();
    check_empty(name);
    printf("%s record %d: %s, ends between %d and %d\n", name, first,
           record->loops     ? "loops"
           : record->endless ? "has a line without end"
                             : "ends",
           record->lo, record->hi);
    watch_report(name, n, &w);
    add_totals(&w);
}

static void test_field(void) {
    X1SmInfo before;
    X1SmInfo after;

    x1_sefInitEffectCf();
    CHECK(x1__srsMemRes.cfImage != 0);
    if (!x1__srsMemRes.cfImage)
        return;
    region_add(x1__srsMemRes.cfImage, "data\\simajiri\\esp\\cf_def.esp", "cf_def.esp");
    x1_smGetInfo(&before);
    for (int i = 0; i < FIELD_COUNT; i++)
        run_field_effect(field_names[i], x1_srsEffectNameToID((char *)field_names[i]));
    /* Every script of the common field pack. */
    {
        const X1EffectChunk *c;
        int run = 0;
        for (c = x1_effect_chunk_first(x1__srsMemRes.cfImage, 0); c != 0;
             c = x1_effect_chunk_next(x1__srsMemRes.cfImage, 0, c)) {
            if (c->kind != X1_EFFECT_CHUNK_SCRIPT && c->kind != X1_EFFECT_CHUNK_EMBEDDED)
                continue;
            run_field_effect(c->name, chunk_effect_number(c->name));
            run++;
        }
        printf("cf_def.esp: %d scripts run\n", run);
    }

    /* Two effects at once, one of them twice, then the scene ends while they run. */
    {
        Watch w;
        int a = x1_srsEffectNameToID("eve003");
        int b = x1_srsEffectNameToID("ef30106");
        Vector4 p = {0.0f, 0.0f, 0.0f, 1.0f};
        SchedulerState *s1 = x1_sefCreateEffectCf(a, &p, 0);
        SchedulerState *s2 = x1_sefCreateEffectCf(b, &p, 0);
        SchedulerState *s3 = x1_sefCreateEffectCf(a, &p, 0);
        memset(&w, 0, sizeof(w));
        w.created_before = camera_choices - 3;
        memset(seen_in_use, 0, sizeof(seen_in_use));
        CHECK(s1 && s2 && s3 && s1 != s3);
        for (int f = 0; f < 60; f++) {
            x1_sefExecEffect();
            w.frames++;
            watch_frame(&w);
        }
        CHECK(w.peak_schedulers >= 2);
        x1_sefDestroyEffectCf();
        x1_sefExecEffect();
        check_empty("after the scene ends");
        watch_report("together", 0, &w);
    }
    regions_verify("after the field effects");
    x1_smGetInfo(&after);
    CHECK_INT(after.damaged, 0);
}

/* ---- The battle ---- */
static Actor caster;
static Actor target;

/* Runs effect n from a battle request. With special the request carries a special value
 * and the battle code reports HIT_COUNT hits from HIT_FRAME on, as a multi-hit attack does. Returns 0 when the
 * program's first scheduler has no slot that waits for a hit. */
static int run_battle_effect(int n, int character, int target_character, short *expected_table, int special) {
    SefEffectRequest request;
    RefTable *t;
    Watch w;
    int first = 0;
    int expected;
    int scripts;

    t = ref_table(expected_table);
    CHECK(t != 0);
    if (!t)
        return 0;
    expected = ref_program(t, x1_srsGetEffect2Idx(n), n >= 2900 && n < 2999, &first);
    if (expected < 0) {
        printf("battle %d: a command outside the nine shipped ones, not run\n", n);
        return 0;
    }
    if (special && (ref_find_record(t, first) == 0 || !ref_find_record(t, first)->waits))
        return 0;
    memset(&request, 0, sizeof(request));
    request.source = &caster;
    request.target = &target;
    request.size = 1;
    request.size_copy = 1;
    request.character_id = (short)character;
    request.character_id_copy = (unsigned short)target_character;
    request.effect_no = (short)n;
    request.special = (short)(special ? 1 : 0);
    memset(&w, 0, sizeof(w));
    w.created_before = camera_choices;
    memset(seen_in_use, 0, sizeof(seen_in_use));
    x1_sefCreateEffect(&request);
    scripts = 0;
    for (int i = 0; i < SCRIPT_COUNT; i++)
        if (x1__scriptWork[i].dataTable != 0)
            scripts++;
    CHECK_INT(scripts, 1);
    for (;;) {
        int alive = 0;
        if (special && w.frames >= HIT_FRAME && (w.frames - HIT_FRAME) % HIT_STEP == 0 &&
            (w.frames - HIT_FRAME) / HIT_STEP < HIT_COUNT)
            x1_sefHitEffect();
        x1_sefExecEffect();
        w.frames++;
        watch_frame(&w);
        for (int i = 0; i < SCRIPT_COUNT; i++)
            if (x1__scriptWork[i].dataTable != 0)
                alive++;
        if (getenv("SEF_TRACE") && w.frames < 5)
            for (int i = 0; i < SCRIPT_COUNT; i++)
                if (x1__scriptWork[i].dataTable != 0)
                    printf("  frame %d: script %d tasks %d pc %d flags 0x%x scheduler %d\n", w.frames, i,
                           x1__scriptWork[i].activeTasks, x1__scriptWork[i].tasks[0].script_pc[0],
                           x1__scriptWork[i].tasks[0].flags, x1__scriptWork[i].tasks[0].effect_scheduler);
        if (!alive && x1_sefIsFinishEffect(n))
            break;
        if (w.frames >= MAX_FRAMES)
            break;
    }
    if (w.frames >= MAX_FRAMES) {
        int loops = 0;
        for (int i = 0; i < t->record_count; i++)
            loops |= t->records[i].loops | t->records[i].endless;
        printf("battle %d: still running after %d frames (%s)\n", n, w.frames, loops ? "the tables loop" : "?");
        if (getenv("SEF_TRACE")) {
            SchedulerState *all = x1_sefGetScheduler();
            for (int d = 0; d < 12; d++)
                printf("  descriptor %d: %04x %04x %04x\n", d, word(t->bytes, first + 4 + 3 * d),
                       word(t->bytes, first + 5 + 3 * d), word(t->bytes, first + 6 + 3 * d));
            for (int s = 0; s < SEF_SCHEDULER_COUNT; s++)
                if (all[s].inUse)
                    for (int e = 0; e < SEF_EFFECT_COUNT; e++)
                        if (all[s].effects[e].owner)
                            printf("  slot %d: owner %d category 0x%x next %d\n", e, all[s].effects[e].owner,
                                   (unsigned short)all[s].effects[e].category, all[s].effects[e].flags);
        }
        CHECK(loops);
        x1_sefKillEffect(n);
        x1_scDestroyScriptAll();
        x1_sefExecEffect();
    } else {
        /* Every scheduler the program starts, and the script ends with them: the
         * scheduler starts on the first frame, the script sees it gone on the frame after it
         * ends and is removed one frame later. */
        RefRecord *record = ref_find_record(t, first);
        CHECK_INT(w.created, expected);
        if (expected == 1 && record) {
            int lo = special ? record->hit_lo : record->lo;
            int hi = special ? record->hit_hi : record->hi;
            printf("battle %d record %d%s: ends between %d and %d, script gone after %d frames\n", n, first,
                   special ? " with hits" : "", lo, hi, w.frames);
            CHECK(w.frames >= lo + 2 && w.frames <= hi + 4);
        }
    }
    check_empty("after a battle effect");
    watch_report(special ? "battle hit" : "battle", n, &w);
    add_totals(&w);
    return 1;
}

static int run_pack_scripts(const void *pack, int character, int target_character, int limit) {
    const X1EffectChunk *c;
    int run = 0;

    for (c = x1_effect_chunk_first(pack, 0); c != 0 && run < limit; c = x1_effect_chunk_next(pack, 0, c)) {
        short *table;
        int n;
        if (c->kind != X1_EFFECT_CHUNK_SCRIPT && c->kind != X1_EFFECT_CHUNK_EMBEDDED)
            continue;
        table = x1_effect_chunk_script(c);
        n = chunk_effect_number(c->name);
        if (n <= 0 || !table)
            continue;
        run += run_battle_effect(n, character, target_character, table, 0);
        run += run_battle_effect(n, character, target_character, table, 1);
    }
    return run;
}

static void test_battle(void) {
    X1SmInfo info;
    void *shion;
    void *enemy;

    /* The battle frees the field's files, and the pool takes their place again. */
    x1_sefInitEffectBattle();
    CHECK(x1__srsMemRes.battleImage != 0);
    CHECK(x1__srsMemRes.cfImage == 0);
    for (int i = 1; i < region_count; i++)
        free(regions[i].bytes);
    region_count = 1;
    table_count = 0;
    x1_sefSetupPlayer(3, 0, 0, 0); /* character 3: the character's own pack */
    x1_sefSetupEnemy(34);          /* guno_001 */
    while (x1_sefCheckLoad())
        x1_xglSleep();
    shion = x1__srsMemRes.weaponData[0][0];
    enemy = x1__srsMemRes.comboData[0];
    CHECK(shion != 0 && enemy != 0);
    if (!shion || !enemy)
        return;
    region_add(shion, "data\\simajiri\\esp\\shion.esp", "shion.esp");
    region_add(enemy, "data\\simajiri\\esp\\guno_001.esp", "guno_001.esp");

    caster.position.z = 40.0f;
    caster.scale.x = caster.scale.y = caster.scale.z = caster.scale.w = 1.0f;
    caster.inUseId = 1;
    target.position.z = -40.0f;
    target.rotation.y = 3.1415927f;
    target.scale.x = target.scale.y = target.scale.z = target.scale.w = 1.0f;
    target.inUseId = 2;

    printf("shion.esp: %d runs of its scripts\n", run_pack_scripts(shion, 3, 34, 64));
    printf("guno_001.esp: %d runs of its scripts\n", run_pack_scripts(enemy, 34, 3, 64));
    regions_verify("after the battle effects");

    x1_sefDestroyEffect();
    check_empty("after the battle");
    x1_smGetInfo(&info);
    CHECK_INT(info.damaged, 0);
}

/* ---- The system threads ---- */
STAND_IN void x1_xglRenderEntry(void *argument) {
    (void)argument;
    for (;;)
        x1_xglSleep();
}

STAND_IN void x1_xglStudioEntry(void *argument) {
    (void)argument;
    for (;;)
        x1_xglSleep();
}

/* An effect on a map unit that a character holds: the root matrix of the character times its joint's. On a hidden
 * character whose pose stopped early the root counts as the identity, as in x1_MAP_drawUnitAt: the effect goes
 * away with the unit. */
static void test_held_unit(void) {
    static SchedulerState scheduler;
    static MapUnitRecord unit;
    static Actor holder;
    static Matrix4 joints[2];
    Matrix4 place;
    int i;

    for (i = 0; i < 2; i++)
        joints[i][0][0] = joints[i][1][1] = joints[i][2][2] = joints[i][3][3] = 1.0f;
    joints[0][3][2] = 1000.0f;
    joints[1][3][0] = 100.0f;
    holder.jointMatrices = joints;
    unit.position.y = 4.0f;
    unit.scale.x = unit.scale.y = unit.scale.z = unit.scale.w = 1.0f;
    unit.parent_peer = &holder;
    unit.parentMatrixIndex = 1;
    scheduler.flags = 2;
    scheduler.casterUnit = &unit;
    for (i = 0; i < 4; i++) {
        holder.flags = (i & 1) ? ACTOR_FLAG_HIDDEN : 0;
        holder.jointProducer.pending_output = (i & 2) ? 0x244 : 0;
        x1_sefGetParentMatrix(&scheduler, 0, &place);
        CHECK(place[3][0] == 100.0f && place[3][1] == 4.0f);
        CHECK(place[3][2] == (i == 3 ? 0.0f : 1000.0f));
    }
}

void x1_ControlEntry(void *argument) {
    X1SmInfo start;
    X1SmInfo end;

    (void)argument;
    x1_overlay_load(1);
    x1_sefInitEffect();
    while (x1_sefCheckLoad())
        x1_xglSleep();
    check_empty("after sefInitEffect");
    CHECK(x1__srsMemRes.x1_image != 0);
    if (x1__srsMemRes.x1_image)
        region_add(x1__srsMemRes.x1_image, "data\\simajiri\\esp\\default.esp", "default.esp");
    x1_smGetInfo(&start);
    test_field();
    test_battle();
    test_held_unit();

    /* The effect pool holds the common pack and the battle image only. */
    x1_sresFreeReloaderMemory(0);
    x1_smGetInfo(&end);
    CHECK_INT(end.damaged, 0);
    printf("effect pool: %u used blocks at the start, %u at the end\n", start.usedBlocks, end.usedBlocks);
    CHECK_INT(end.usedBlocks, start.usedBlocks);
    printf("totals: %d effects, %d schedulers, %d frames, %d key values compared, %d image lookups (%d without "
           "item), %d timeline steps, %d missiles\n",
           totals.effects, totals.schedulers, totals.frames, totals.compared, image_lookups, image_misses,
           timeline_steps, missiles);
    printf("keys: %d track evaluations on tracks of several keys, %d of them on looping tracks\n", moving_values,
           looping_values);
    CHECK(moving_values > 0 && looping_values > 0);
    zrt_coop_request_exit(0);
}

int main(void) {
    FILE *probe;

    zrt_float_mode_enter();
    probe = fopen(PACK_PATH, "rb");
    if (!probe) {
        printf("skipped: %s does not exist\n", PACK_PATH);
        return 77;
    }
    fclose(probe);
    if (zmem_reserve(ZMEM_DEFAULT_RANGE) != 0) {
        printf("cannot reserve the game range\n");
        return 1;
    }
    scope = zmem_scope_open(ZMEM_SESSION, "test");
    files = zfs_create(2);
    if (!scope || !files || zfs_mount_pack(files, PACK_PATH, 0, 0) != 0) {
        printf("cannot mount %s\n", PACK_PATH);
        return 1;
    }
    x1_files_set_system(files);
    x1_xglCdInitial();
    x1_xglThreadInitial();
    x1_xglThreadRotate();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
