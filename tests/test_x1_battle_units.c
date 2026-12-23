/* The battle data getters of ov01/data_unit_org_get.c against data\yamamoto\batdat.bin of
 * the user's pack.
 *
 * The expected values come from an independent read of the file written here from
 * documentation/formats/game-tables.md ("Battle data (batdat.bin)"): a 0x50-byte header
 * (section count 18, the file size, 18 section offsets from the file start), then 18
 * sections of fixed-size records, back to back in header order. Every getter returns
 * record id - 1 of its section, except the gain getter, whose table starts 33 records
 * before its section so that it is indexed by the enemy's unit id.
 *
 * The file is disc-layout data read in place: the test checks that the getters point
 * into the loaded buffer at the documented places and that the buffer still holds the
 * file's bytes after every call. The unit records are compared field by field for all
 * 186 units, which include the party (characters 1, 2 and 3) and every enemy.
 * Exit code 77 means that the pack is not there and the test was skipped.
 *
 * The test links the one game file and the base library. Everything else the file
 * refers to is a weak stand-in below. */
#include "main/res_get_path.h"
#include "main/sdv.h"
#include "ov01/actor.h"
#include "ov01/calc.h"
#include "ov01/data_unit_org_get.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zrt.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x1_test_data.h"

#undef printf

#define PACK_PATH X1_TEST_MAIN_PACK
#define FILE_PATH "data\\yamamoto\\batdat.bin"
#define FILE_SIZE 0xE0D0

static int failures;
static int checks;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            if (failures < 40)                                                                                         \
                printf("FAILED line %d: %s\n", __LINE__, #condition);                                                  \
        }                                                                                                              \
    } while (0)

static ZfsSystem *files;
static ZmemScope *scope;

/* ---- Stand-ins for game symbols of files that this test does not link ---- */
#define STAND_IN __attribute__((weak))

static int game_prints;
static int copy_para_calls;
static int skill_init_calls;
static int callback_reads;
static void (*pending_notify)(int event, int value);

STAND_IN BattleDataStorage x1_batDatBuf;
STAND_IN unsigned char x1_orgData[33][0x180];
STAND_IN unsigned char x1_plChaData[16][0xA8];
STAND_IN unsigned char x1_thinkBuf[0x4000];
STAND_IN unsigned char x1_PadData[0x100];
STAND_IN GameResourceEntry x1_GameResource[GAME_RESOURCE_COUNT];

STAND_IN int zgs_printf(const char *format, ...) {
    (void)format;
    game_prints++;
    return 0;
}

static int read_file(const char *name, void *buffer) {
    ZfsFile *file = zfs_open(files, name);
    int size;

    if (!file)
        return -1;
    size = (int)zfs_size(file);
    if (zfs_read(file, 0, buffer, size) != 0)
        size = -1;
    zfs_close(file);
    return size;
}
STAND_IN int x1_xglCdReadFile(const char *name, void *buffer, int mode, int flags) {
    (void)mode;
    (void)flags;
    return read_file(name, buffer);
}
STAND_IN int x1_xglCdReadFileCallback(const char *name, void *buffer, int mode, void (*notify)(int event, int value)) {
    int size = read_file(name, buffer);

    (void)mode;
    callback_reads++;
    if (size < 0)
        return -1;
    pending_notify = notify; /* the "done" event comes later, as from the reader thread */
    return 0;
}
STAND_IN int x1_xglCdGetFileSize(const char *name) {
    ZfsFile *file = zfs_open(files, name);
    int size;

    if (!file)
        return -1;
    size = (int)zfs_size(file);
    zfs_close(file);
    return size;
}
STAND_IN CalcUnitParam *x1_calcUPGet(BattleUnit *unit) {
    return unit->work->up;
}
STAND_IN void x1_calcCopyParaMake(void *origin, unsigned char *table) {
    (void)origin;
    (void)table;
    copy_para_calls++;
}
STAND_IN int x1_calcSkillInit(BattleUnit *unit) {
    (void)unit;
    skill_init_calls++;
    return 0;
}
STAND_IN int x1_GameResourceSearch(int type, int key) {
    (void)type;
    (void)key;
    return -1;
}
/* What a finished read releases: the twins of the files it has overwritten. */
static const void *released_start;
static size_t released_size;
static int release_calls;
STAND_IN void x1_nml_twin_release_range(const void *start, size_t size) {
    released_start = start;
    released_size = size;
    release_calls++;
}
/* The test runs without a render context: no file has a twin to register. */
STAND_IN void x1_nml_twin_register_file(const char *game_path, const void *data) {
    (void)game_path;
    (void)data;
}
STAND_IN void x1_nml_twin_register_member(const char *archive_path, int member, const char *game_path,
                                          const void *data) {
    (void)archive_path;
    (void)member;
    (void)game_path;
    (void)data;
}

/* The stand-in takes the symbol's name without its prototype, which some headers declare. */
#define NOT_REACHED(name)                                                                                              \
    void not_reached_##name(void) __asm__(#name);                                                                      \
    STAND_IN void not_reached_##name(void) {                                                                           \
        printf("reached the stand-in of %s\n", #name);                                                                 \
        exit(1);                                                                                                       \
    }
NOT_REACHED(x1_ACT_allocMatrix)
NOT_REACHED(x1_ACT_create)
NOT_REACHED(x1_ACT_dispose)
NOT_REACHED(x1_ACT_getInUseId)
NOT_REACHED(x1_ACT_initMotion)
NOT_REACHED(x1_ACT_setArms)
NOT_REACHED(x1_ACT_setFace)
NOT_REACHED(x1_ACT_setHand)
NOT_REACHED(x1_ACT_setModelWrapper)
NOT_REACHED(x1_ACT_updateDefault)
NOT_REACHED(x1_calcAccEquChk)
NOT_REACHED(x1_calcStatGet)
NOT_REACHED(x1_dataSndSeRegLoad2)
NOT_REACHED(x1_MenuScenarioNoGet)
NOT_REACHED(x1_PartyDataGet)
NOT_REACHED(x1_RES_GetMdlFileName)
NOT_REACHED(x1_rnd)
NOT_REACHED(x1_sefCreateEffect2)
NOT_REACHED(x1_thinkNoSet)
NOT_REACHED(x1_unitCidGet)
NOT_REACHED(x1_unitCmdSet)
NOT_REACHED(x1_unitFaceMotSet)
NOT_REACHED(x1_unitWpnMotSet)

/* ---- The functions under test ---- */
void x1_dataBatDatLoad(void);
static void *unit_init_get(int entry) {
    return x1_dataUnitInitGet(entry);
}
/* The getters with their definitions' types (the records the test does not read stay incomplete). */
TecRecord *x1_dataTecGet(int entry);
struct NormalInitRecord *x1_dataNormInitGet(int entry);
struct SpecialInitRecord *x1_dataSpecInitGet(int entry);
struct EtherInitRecord *x1_dataEtherInitGet(int entry);
WpnRecord *x1_dataWpnGet(int entry);
EthRecord *x1_dataEthGet(int entry);
struct ItmRecord *x1_dataItmGet(int entry);
struct AttRecord *x1_dataAttGet(int entry);
struct AccRecord *x1_dataAccGet(int entry);
struct SklRecord *x1_dataSklGet(int entry);
struct GainRecord *x1_dataGainGet(int entry);
unsigned char *x1_dataExpTblGet(void);
struct ParameterRecord *x1_dataParaTblGet(int entry);
struct SpecialTableRecord *x1_dataSpecTblGet(int entry);
struct DefaultEquipmentRecord *x1_dataDefEquipGet(int entry);
struct FrmRecord *x1_dataFrmGet(int entry);
struct EngRecord *x1_dataEngGet(int entry);
void *x1_dataUnitOrgGet(int id);
/* The section table reads every getter as a byte address. */
#define SECTION_GETTER(name)                                                                                           \
    static void *name##_bytes(int entry) {                                                                             \
        return name(entry);                                                                                            \
    }
SECTION_GETTER(x1_dataTecGet)
SECTION_GETTER(x1_dataNormInitGet)
SECTION_GETTER(x1_dataSpecInitGet)
SECTION_GETTER(x1_dataEtherInitGet)
SECTION_GETTER(x1_dataWpnGet)
SECTION_GETTER(x1_dataEthGet)
SECTION_GETTER(x1_dataItmGet)
SECTION_GETTER(x1_dataAttGet)
SECTION_GETTER(x1_dataAccGet)
SECTION_GETTER(x1_dataSklGet)
SECTION_GETTER(x1_dataParaTblGet)
SECTION_GETTER(x1_dataSpecTblGet)
SECTION_GETTER(x1_dataDefEquipGet)
SECTION_GETTER(x1_dataFrmGet)
SECTION_GETTER(x1_dataEngGet)
void x1_dataPlUnitInit(void);
void x1_dataBattleInit(void);
void x1_dataUnitInitSet(BattleUnit *unit, int charaId);
int x1_dataFileLoadNB(const char *filename, void *destination);
int x1_dataCdSync(void);
void *x1_dataBattleModelArea(int slot);
void *x1_dataMapLoadAdrGet(int mapNo);
void *x1_dataXtxFileAdrGet(int index);

/* ---- The independent reader ---- */
static unsigned char file_bytes[FILE_SIZE];

static unsigned int rd16(int offset) {
    return file_bytes[offset] | (file_bytes[offset + 1] << 8);
}
static unsigned int rd32(int offset) {
    return rd16(offset) | (rd16(offset + 2) << 16);
}

/* The documented section list: offset, record size, record count. */
typedef struct Section {
    const char *name;
    int offset;
    int record;
    int count;
    void *(*get)(int entry);
} Section;

static const Section sections[18] = {
    {"unitInit", 0x0050, 0x34, 186, unit_init_get},
    {"technique", 0x2618, 0x18, 871, x1_dataTecGet_bytes},
    {"normalInit", 0x77C0, 0x0C, 186, x1_dataNormInitGet_bytes},
    {"specialInit", 0x8078, 0x0C, 16, x1_dataSpecInitGet_bytes},
    {"etherInit", 0x8138, 0x18, 186, x1_dataEtherInitGet_bytes},
    {"weapon", 0x92A8, 0x20, 115, x1_dataWpnGet_bytes},
    {"eth", 0xA108, 0x0C, 178, x1_dataEthGet_bytes},
    {"itm", 0xA960, 0x14, 72, x1_dataItmGet_bytes},
    {"att", 0xAF00, 0x0E, 178, x1_dataAttGet_bytes},
    {"accessory", 0xB8BC, 0x10, 180, x1_dataAccGet_bytes},
    {"skill", 0xC3FC, 0x08, 90, x1_dataSklGet_bytes},
    {"gain", 0xC6CC, 0x14, 154, 0},
    {"experience", 0xD2D4, 0x04, 99, 0},
    {"parameter", 0xD460, 0x20, 16, x1_dataParaTblGet_bytes},
    {"specialTable", 0xD660, 0x20, 16, x1_dataSpecTblGet_bytes},
    {"defaultEquipment", 0xD860, 0x20, 32, x1_dataDefEquipGet_bytes},
    {"frame", 0xDC60, 0x10, 41, x1_dataFrmGet_bytes},
    {"eng", 0xDEF0, 0x0C, 40, x1_dataEngGet_bytes},
};

int main(void) {
    FILE *probe;
    unsigned char *loaded = (unsigned char *)&x1_batDatBuf;
    int section, entry, records = 0, units_with_hp = 0;
    int id;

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

    /* The file as the documentation describes it. */
    CHECK(read_file(FILE_PATH, file_bytes) == FILE_SIZE);
    CHECK(rd32(0) == 18);
    CHECK(rd32(4) == FILE_SIZE);
    for (section = 0; section < 18; section++) {
        int end = section < 17 ? sections[section + 1].offset : FILE_SIZE;

        CHECK((int)rd32(8 + 4 * section) == sections[section].offset);
        CHECK(sections[section].offset + sections[section].record * sections[section].count == end);
    }

    /* The game loads it into its buffer unchanged. */
    x1_dataBatDatLoad();
    CHECK(memcmp(loaded, file_bytes, FILE_SIZE) == 0);

    /* Every getter points at record id - 1 of its section, inside the buffer. */
    for (section = 0; section < 18; section++) {
        const Section *s = &sections[section];

        if (!s->get)
            continue;
        for (entry = 1; entry <= s->count; entry++) {
            unsigned char *record = s->get(entry);

            CHECK(record == loaded + s->offset + s->record * (entry - 1));
            CHECK(record && memcmp(record, file_bytes + s->offset + s->record * (entry - 1), (size_t)s->record) == 0);
            records++;
        }
    }
    /* The getters with a lower bound refuse id 0 and print the game's error text. */
    game_prints = 0;
    CHECK(x1_dataTecGet(0) == 0);
    CHECK(x1_dataWpnGet(0) == 0);
    CHECK(x1_dataGainGet(0) == 0);
    CHECK(game_prints == 3);
    {
        /* Weapons without a technique: the battle load tests the technique kind, which the
         * original read through the null record (the byte 0 at address 0x11 of the console's
         * kernel memory). The port gives 0 and reports the original's defect once. The A.G.W.S.
         * weapon ids from 118 on lie past the 115 weapon records and read what follows them. */
        uint64_t reports = zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG);
        int without = 0;

        for (entry = 1; entry <= 180; entry++) {
            const unsigned char *weapon = file_bytes + 0x92A8 + 0x20 * (entry - 1);
            int tecId = (int16_t)(weapon[0x14] | (weapon[0x15] << 8));

            if (tecId <= 0) {
                CHECK(x1_dataUnitFileTecKind(tecId) == 0);
                without++;
            } else if (tecId <= 871) {
                CHECK(x1_dataUnitFileTecKind(tecId) ==
                      (signed char)file_bytes[0x2618 + 0x18 * (tecId - 1) + 0x11]);
            }
        }
        CHECK(without > 0);
        CHECK(zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG) == reports + 1);
    }
    /* Gain records are indexed by the enemy's unit id, 33 to 186. */
    for (id = 33; id <= 186; id++) {
        CHECK((unsigned char *)x1_dataGainGet(id) == loaded + 0xC6CC + 0x14 * (id - 33));
        records++;
    }
    /* The experience table is returned whole: 99 words, rising with the level. */
    CHECK(x1_dataExpTblGet() == loaded + 0xD2D4);
    for (entry = 1; entry < 99; entry++)
        CHECK(rd32(0xD2D4 + 4 * entry) >= rd32(0xD2D4 + 4 * (entry - 1)));

    /* Unit records, field by field against the documented layout. */
    for (id = 1; id <= 186; id++) {
        UnitInitData *unit = x1_dataUnitInitGet(id);
        int at = 0x50 + 0x34 * (id - 1);

        CHECK(unit->maxHp == rd16(at));
        CHECK(unit->maxEp == rd16(at + 2));
        CHECK(unit->atkRange == (int16_t)rd16(at + 0x10));
        CHECK(unit->defRange == (int16_t)rd16(at + 0x12));
        CHECK(unit->flags == rd16(at + 0x1C));
        CHECK(rd16(at + 0x22) == 0); /* documented: no reader, always 0 */
        if (unit->maxHp != 0)
            units_with_hp++;
    }
    CHECK(units_with_hp == 186 - 14); /* documented: fourteen records have a maxHp of 0 */
    {
        /* The first record is character 1, with the values the documentation lists. */
        UnitInitData *chaos = x1_dataUnitInitGet(1);
        const unsigned char *bytes = (const unsigned char *)chaos;

        CHECK(chaos->maxHp == 400 && chaos->maxEp == 31);
        CHECK(bytes[4] == 20 && bytes[6] == 19 && bytes[8] == 23 && bytes[10] == 26);  /* str vit eatk edef */
        CHECK(bytes[12] == 20 && bytes[13] == 22 && bytes[14] == 8 && bytes[15] == 0); /* hit eva agl move */
        CHECK(chaos->atkRange == 150 && chaos->defRange == 50);
        CHECK(bytes[0x14] == 11 && chaos->flags == 0 && bytes[0x1E] == 52); /* level, flags, weight */
    }

    /* The records of the party's units, built from the tables. */
    x1_dataPlUnitInit();
    for (id = 1; id <= 32; id++) {
        const unsigned char *record = x1_dataUnitOrgGet(id);
        int at = 0x50 + 0x34 * (id - 1);

        CHECK(record == x1_orgData[id - 1]);
        CHECK(memcmp(record, file_bytes + at, 0x34) == 0);
        CHECK((record[0x34] | (record[0x35] << 8)) == (int)rd16(at));     /* current HP = maximum */
        CHECK((record[0x36] | (record[0x37] << 8)) == (int)rd16(at + 2)); /* current EP = maximum */
        CHECK((record[0x38] | (record[0x39] << 8)) == id);
        CHECK(memcmp(record + 0x76, file_bytes + 0x77C0 + 0x0C * (id - 1), 0x0C) == 0); /* normal techniques */
        if (id <= 16) {
            const unsigned char *character = x1_plChaData[id - 1];
            int level = (signed char)record[0x14];
            unsigned int next;

            CHECK(memcmp(record + 0x82, file_bytes + 0x8078 + 0x0C * (id - 1), 0x0C) == 0); /* Tech Attacks */
            CHECK(memcmp(record + 0x8E, file_bytes + 0x8138 + 0x18 * (id - 1), 0x18) == 0); /* ethers */
            memcpy(&next, character + 4, 4);
            CHECK(next == rd32(0xD2D4 + 4 * level)); /* experience for the next level */
            CHECK(memcmp(character + 0x18, file_bytes + 0xD460 + 0x20 * (id - 1), 16) == 0); /* growth */
        }
    }
    game_prints = 0;
    CHECK(x1_dataUnitOrgGet(33) == 0 && game_prints == 1);

    /* Battle slots: an enemy id fills a free enemy slot from its tables, five at most. */
    x1_dataBattleInit();
    CHECK(x1_dataBattleModelArea(0) != 0 && x1_dataBattleModelArea(6) != 0 && x1_dataBattleModelArea(7) == 0);
    /* The model and motion areas are one region laid out as the original's addresses
     * 0x1000000 to 0x1904000: a model area of 0x180000 bytes for a party slot, 0x100000 for
     * an enemy slot. */
    CHECK(zmem_block_size(x1_dataBattleModelArea(0)) == 0x904000);
    CHECK((unsigned char *)x1_dataBattleModelArea(1) - (unsigned char *)x1_dataBattleModelArea(0) == 0x180000);
    CHECK((unsigned char *)x1_dataBattleModelArea(4) - (unsigned char *)x1_dataBattleModelArea(3) == 0x100000);
    CHECK(zmem_block_base(x1_dataBattleModelArea(3)) == x1_dataBattleModelArea(0));
    CHECK(zmem_block_size(x1_dataMapLoadAdrGet(0)) == 0x200000);
    CHECK(x1_dataXtxFileAdrGet(2) != 0 && x1_dataXtxFileAdrGet(3) == 0);
    for (entry = 0; entry < 6; entry++) {
        static BattleWork work[6];
        BattleUnit unit;
        const unsigned char *record;
        int at;

        id = 33 + entry * 30;
        at = 0x50 + 0x34 * (id - 1);
        memset(&unit, 0, sizeof(unit));
        unit.work = &work[entry];
        game_prints = 0;
        x1_dataUnitInitSet(&unit, id);
        record = (const unsigned char *)work[entry].up;
        if (entry == 5) {
            CHECK(record == 0); /* no sixth enemy slot */
            CHECK(game_prints == 1);
            continue;
        }
        CHECK(record != 0);
        if (!record)
            continue;
        CHECK(memcmp(record, file_bytes + at, 0x34) == 0);
        CHECK((record[0x34] | (record[0x35] << 8)) == (int)rd16(at));
        CHECK((record[0x36] | (record[0x37] << 8)) == (int)rd16(at + 2));
        CHECK(memcmp(record + 0x76, file_bytes + 0x77C0 + 0x0C * (id - 1), 0x0C) == 0);
        CHECK(memcmp(record + 0x8E, file_bytes + 0x8138 + 0x18 * (id - 1), 0x18) == 0);
        /* The slot counts as taken once the caller has stored the unit's id, as unit creation does. */
        CHECK(work[entry].up->charaId == 0);
        work[entry].up->charaId = (short)id;
        CHECK(entry == 0 || work[entry].up != work[entry - 1].up);
    }
    {
        /* A party id takes a player slot and has its record made by the rules code. */
        static BattleWork work;
        BattleUnit unit;

        memset(&unit, 0, sizeof(unit));
        unit.work = &work;
        x1_dataUnitInitSet(&unit, 3);
        CHECK(work.up != 0 && copy_para_calls == 1 && skill_init_calls == 1);
    }

    /* A read with the file's own completion callback counts up and back down. */
    {
        unsigned char *target = zmem_alloc(scope, FILE_SIZE, 16, "second copy");

        CHECK(x1_dataFileLoadNB(FILE_PATH, target) == 1);
        CHECK(callback_reads == 1);
        CHECK(x1_dataCdSync() == 1); /* one read under way */
        CHECK(pending_notify != 0);
        release_calls = 0;
        if (pending_notify)
            pending_notify(4, 0); /* CD_EVENT_DONE */
        /* Every twin registered for the memory the file now fills is released, once. */
        CHECK(release_calls == 1 && released_start == target && released_size == FILE_SIZE);
        CHECK(x1_dataCdSync() == 0);
        CHECK(memcmp(target, file_bytes, FILE_SIZE) == 0);
    }

    /* The buffer still holds the file's bytes. */
    CHECK(memcmp(loaded, file_bytes, FILE_SIZE) == 0);

    printf("batdat.bin: %d bytes, 18 sections, %d records reached through the getters, 186 unit records "
           "(%d with HP), 32 party records and 5 enemy slots built\n",
           FILE_SIZE, records, units_with_hp);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
