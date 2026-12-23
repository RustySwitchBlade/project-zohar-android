/*
 * OV01 original TU 5: 0x00a191c0..0x00a1d348 (93 functions)
 */
#include "common.h"
#include "ov01/actor.h"
#include "data_unit_org_get.h"
#include "ov01/calc.h"
#include "main/xgl_pad.h"
#include "main/xgl_thread.h"
#include "x1_battle_pilot.h"
#include "main/party.h"
#include "main/sdv.h"
#include "main/res_get_path.h"
#include "main/xgl_cd.h"
#include "quadword.h"
#include "x1_nml.h"
#include "x1_options.h"
#include "x1_original_defect.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"

static const char unitOrgDataSpecLearnSetErrText[32];

/*
 * orgData is a 33-entry table of 0x180-byte unit record table entries; callers
 * pass a one-based index, so dataUnitOrgGet returns orgData[id - 1].
 */
#define UNIT_ORG_RECORD_SIZE 0x180
#define UNIT_ORG_COUNT 0x21

typedef struct UnitOrgRecord {
    unsigned char unmodeled_0[0x180];
} UnitOrgRecord;

static const char unitOrgDataUnitOrgGetErrText[32];
extern UnitOrgRecord x1_orgData[];

static const char unitOrgDataUnitOrgGetErrText[32] = "** dataUnitOrgGet: err %d\n";

/* The record the original returned for id 0: the 0x180 bytes in front of orgData, which held
 * the tail of the script work area (_scriptWork) and the sdv handler and colour tables. Their
 * contents at that moment depend on the script engine's state, so the port gives a record of
 * zeros. Writes through it stay in this record as they stayed in those bytes. */
static _Alignas(16) UnitOrgRecord unitOrgBeforeTable;

/* Returns the org record for a one-based unit org id, or 0 after printing an error when the id is out of range. */
void *x1_dataUnitOrgGet(int unitOrgId) {
    if (unitOrgId >= UNIT_ORG_COUNT) {
        printf(unitOrgDataUnitOrgGetErrText, unitOrgId);
        return 0;
    }
    /* The original has no lower bound: an empty party slot (id 0) reaches here from
     * dataLeaderChk, and the character menu asks for character 0 on the frame it closes. */
    if (unitOrgId < 1) {
        static int reported;
        if (!reported) {
            reported = 1;
            X1_ORIGINAL_DEFECT(A2, "dataUnitOrgGet: id below the table reads the record in front of orgData");
        }
        return &unitOrgBeforeTable;
    }
    return &x1_orgData[unitOrgId - 1];
}

extern const char x1_unitOrgDataPlChaGetErrText[];
extern PlCharacter x1_plChaData[];

/* The record the original returned for id 0: the 0xA8 bytes in front of plChaData, which are the
 * last 0xA8 bytes of orgData[32] (orgData 0x00422940, 33 records of 0x180 bytes, plChaData
 * 0x00425AC0). dataUnitOrgGet stops at id 32 and dataPlUnitInit fills ids 1 to 32 only, so those
 * bytes stay zero unless written through this record, and the game state save keeps all 33
 * records. The port gives the same bytes of its orgData. */
_Static_assert(sizeof(PlCharacter) == 0xA8, "a character record is 0xA8 bytes");
_Static_assert(UNIT_ORG_RECORD_SIZE >= sizeof(PlCharacter), "the record fits the tail of an org record");

static PlCharacter *plChaBeforeTable(void) {
    unsigned char *tail = (unsigned char *)&x1_orgData[UNIT_ORG_COUNT - 1] + UNIT_ORG_RECORD_SIZE - sizeof(PlCharacter);

    return (PlCharacter *)(void *)tail;
}

/* Returns the character record for a one-based character id, or 0 after printing an error when the id is out of range.
 */
PlCharacter *x1_dataPlChaGet(int cid) {
    if (cid >= PL_CHARACTER_ID_END) {
        printf(x1_unitOrgDataPlChaGetErrText, cid);
        return 0;
    }
    /* The original has no lower bound: the ether, skill and character menus ask for character 0
     * on their first frames, before MenuWork names a character. */
    if (cid < 1) {
        static int reported;
        if (!reported) {
            reported = 1;
            X1_ORIGINAL_DEFECT(A2, "dataPlChaGet: id below the table reads the record in front of plChaData");
        }
        return plChaBeforeTable();
    }
    return &x1_plChaData[cid - 1];
}

/* Battle-data header offsets are byte offsets from the loaded block batDatBuf.
 * Other record contents remain opaque until a consumer evidences their fields. */
#define BATTLE_DATA_FIELD_OFFSET(member) __builtin_offsetof(BattleDataHeader, member)

typedef struct NormalInitRecord {
    unsigned char opaque[0x0C];
} NormalInitRecord;
typedef struct SpecialInitRecord {
    unsigned char opaque[0x0C];
} SpecialInitRecord;
typedef struct EtherInitRecord {
    unsigned char opaque[0x18];
} EtherInitRecord;
typedef struct ParameterRecord {
    unsigned char opaque[0x20];
} ParameterRecord;
typedef struct DefaultEquipmentRecord {
    unsigned char opaque[0x20];
} DefaultEquipmentRecord;
typedef struct SpecialTableRecord {
    unsigned char opaque[0x20];
} SpecialTableRecord;

UnitInitData *x1_dataUnitInitGet(int entry) {
    int *field = &x1_batDatBuf.header.unitInitOffset;
    unsigned char *block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(unitInitOffset);
    int byteOffset = *field;
    UnitInitData *records = (UnitInitData *)(block + byteOffset);

    /* Caller indices are one-based; retain the original lack of bounds checks. */
    return &records[entry - 1];
}

NormalInitRecord *x1_dataNormInitGet(int entry) {
    int *field = &x1_batDatBuf.header.normalInitOffset;
    unsigned char *block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(normalInitOffset);
    int byteOffset = *field;
    NormalInitRecord *records = (NormalInitRecord *)(block + byteOffset);

    /* Caller indices are one-based; retain the original lack of bounds checks. */
    return &records[entry - 1];
}

SpecialInitRecord *x1_dataSpecInitGet(int entry) {
    int *field = &x1_batDatBuf.header.specialInitOffset;
    unsigned char *block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(specialInitOffset);
    int byteOffset = *field;
    SpecialInitRecord *records = (SpecialInitRecord *)(block + byteOffset);

    /* Caller indices are one-based; retain the original lack of bounds checks. */
    return &records[entry - 1];
}

EtherInitRecord *x1_dataEtherInitGet(int entry) {
    int *field = &x1_batDatBuf.header.etherInitOffset;
    unsigned char *block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(etherInitOffset);
    int byteOffset = *field;
    EtherInitRecord *records = (EtherInitRecord *)(block + byteOffset);

    /* Caller indices are one-based; retain the original lack of bounds checks. */
    return &records[entry - 1];
}

/*
 * batDatBuf.header.experienceOffset is the experience table's byte offset from
 * the loaded block; dataExpTblGet returns the table.
 */
unsigned char *x1_dataExpTblGet(void) {
    int *field = &x1_batDatBuf.header.experienceOffset;
    unsigned char *block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(experienceOffset);

    return *field + block;
}

ParameterRecord *x1_dataParaTblGet(int entry) {
    int *field = &x1_batDatBuf.header.parameterOffset;
    unsigned char *block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(parameterOffset);
    int byteOffset = *field;
    ParameterRecord *records = (ParameterRecord *)(block + byteOffset);

    /* Caller indices are one-based; retain the original lack of bounds checks. */
    return &records[entry - 1];
}

DefaultEquipmentRecord *x1_dataDefEquipGet(int entry) {
    int *field = &x1_batDatBuf.header.defaultEquipmentOffset;
    unsigned char *block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(defaultEquipmentOffset);
    int byteOffset = *field;
    DefaultEquipmentRecord *records = (DefaultEquipmentRecord *)(block + byteOffset);

    /* Caller indices are one-based; retain the original lack of bounds checks. */
    return &records[entry - 1];
}

SpecialTableRecord *x1_dataSpecTblGet(int entry) {
    int *field = &x1_batDatBuf.header.specialTableOffset;
    unsigned char *block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(specialTableOffset);
    int byteOffset = *field;
    SpecialTableRecord *records = (SpecialTableRecord *)(block + byteOffset);

    /* Caller indices are one-based; retain the original lack of bounds checks. */
    return &records[entry - 1];
}

extern void x1_dataEtherLearnSet(int etherType, int techniqueId, int selector);
static const char unitOrgDataEtherTecSetErrText[40] = "dataEtherTecSet: err %d\n";
extern void *x1_dataUnitFileGet(BattleUnit *unit, int charaId);
extern int x1_dataUnitFileLoadMot(BattleUnit *unit, int motionId, int slot, UnitFileInfo *file);

extern void x1_dataSpecLearnSet(int cid, int specialId);

/*
 * Teaches the ether technique and special technique mapped to selector 1 to 8.
 * Prints an error and returns for any other selector.
 */
void x1_dataEtherTecSet(int selector) {
    int etherType = 0;
    int techniqueId = 0;
    int specialId = 0;

    switch (selector) {
    case 1:
        etherType = 3;
        techniqueId = 13;
        break;
    case 2:
        etherType = 3;
        techniqueId = 14;
        break;
    case 3:
        etherType = 3;
        techniqueId = 15;
        break;
    case 4:
        etherType = 3;
        techniqueId = 16;
        break;
    case 5:
        etherType = 6;
        techniqueId = 43;
        specialId = 90;
        break;
    case 6:
        etherType = 6;
        techniqueId = 46;
        specialId = 89;
        break;
    case 7:
        etherType = 7;
        techniqueId = 57;
        specialId = 97;
        break;
    case 8:
        etherType = 6;
        specialId = 88;
        break;
    default: printf(unitOrgDataEtherTecSetErrText, selector); return;
    }

    if (techniqueId != 0) {
        x1_dataEtherLearnSet(etherType, techniqueId, selector);
    }
    if (specialId != 0) {
        x1_dataSpecLearnSet(etherType, specialId);
    }
}

extern const char x1_unitOrgDataEtherLearnSetErrText[];

/* Sets the learned-ether bit for techniqueId of character cid, when techniqueId is not 0. */
/* The third argument is supplied by dataEtherTecSet but is not read here. */
void x1_dataEtherLearnSet(int cid, int techniqueId, int selector) {
    PlCharacter *pl;
    int index;

    if (cid >= PL_LEARNING_CHARACTER_ID_END) {
        printf(x1_unitOrgDataEtherLearnSetErrText, cid);
        return;
    }
    if (techniqueId != 0) {
        pl = x1_dataPlChaGet(cid);
        index = techniqueId - 1;
        pl->learnedEther[index / 8] |= 1 << (index % 8);
    }
}

extern const char x1_unitOrgDataEtherLearnGetErrText[];

int x1_dataEtherLearnGet(int cid, int techniqueId) {
    PlCharacter *pl;
    int index;

    if (cid >= PL_LEARNING_CHARACTER_ID_END) {
        printf(x1_unitOrgDataEtherLearnGetErrText, cid);
        return 0;
    }
    pl = x1_dataPlChaGet(cid);
    index = techniqueId - 1;
    return pl->learnedEther[index / 8] & (1 << (index % 8));
}

extern const char x1_unitOrgDataSkillLearnSetErrText[];

void x1_dataSkillLearnSet(int cid, int skillId) {
    PlCharacter *pl;
    int index;

    if (cid >= PL_LEARNING_CHARACTER_ID_END) {
        printf(x1_unitOrgDataSkillLearnSetErrText, cid);
        return;
    }
    if (skillId != 0) {
        pl = x1_dataPlChaGet(cid);
        index = skillId - 1;
        pl->learnedSkill[index / 8] |= 1 << (index % 8);
    }
}

extern const char x1_unitOrgDataSkillLearnGetErrText[];

int x1_dataSkillLearnGet(int cid, int skillId) {
    PlCharacter *pl;
    int index;

    if (cid >= PL_LEARNING_CHARACTER_ID_END) {
        printf(x1_unitOrgDataSkillLearnGetErrText, cid);
        return 0;
    }
    pl = x1_dataPlChaGet(cid);
    index = skillId - 1;
    return pl->learnedSkill[index / 8] & (1 << (index % 8));
}

/*
 * The base ids of the special techniques and of the backup techniques of each character.
 *
 * The original addressed both tables one word before their start (the last word of
 * thinkMapTbl for the first, the last word of specTbl for the second), so that the character
 * id, which starts at 1, indexes them directly. Character 0 read that preceding word, which is
 * 0 in both cases. The tables keep their own bounds here and the functions take one off the id.
 */
#define BASE_TABLE_COUNT 16

static const int specTbl[BASE_TABLE_COUNT];
static const int bakpTbl[BASE_TABLE_COUNT];

int x1_dataSpecBaseGet(int cid) {
    if (cid < 1 || cid > BASE_TABLE_COUNT) {
        return 0;
    }
    return specTbl[cid - 1];
}

int x1_dataBakpBaseGet(int cid) {
    if (cid < 1 || cid > BASE_TABLE_COUNT) {
        return 0;
    }
    return bakpTbl[cid - 1];
}

void x1_dataSpecLearnSet(int cid, int specialId) {
    PlCharacter *pl;

    if (cid >= PL_LEARNING_CHARACTER_ID_END) {
        printf(unitOrgDataSpecLearnSetErrText, cid);
        return;
    }
    if (specialId != 0) {
        pl = x1_dataPlChaGet(cid);
        pl->special[specialId - x1_dataSpecBaseGet(cid)].id = specialId;
    }
}

static const char unitOrgDataSpecLearnGetErrText[32];
/*
 * Returns the special id stored in the character's slot for specialId, or 0 when
 * specialId is 0 or cid is out of range. The slot index is specialId minus the
 * character's base id (dataSpecBaseGet).
 */
short x1_dataSpecLearnGet(int cid, int specialId) {
    short learned;

    if (cid >= PL_LEARNING_CHARACTER_ID_END) {
        printf(unitOrgDataSpecLearnGetErrText, cid);
        return 0;
    }
    learned = 0;
    if (specialId != 0) {
        learned = x1_dataPlChaGet(cid)->special[specialId - x1_dataSpecBaseGet(cid)].id;
    }
    return learned;
}

/* Returns the special slot of character cid whose id is specialId, or 0 when none matches. */
PlSpecialSlot *x1_dataSpecDataGet(int cid, int specialId) {
    PlCharacter *pl;
    int i;

    if (cid >= PL_LEARNING_CHARACTER_ID_END) {
        return 0;
    }
    if (specialId == 0) {
        return 0;
    }
    pl = x1_dataPlChaGet(cid);
    for (i = 0; i < PL_SPECIAL_SLOT_COUNT; i++) {
        if (pl->special[i].id == specialId) {
            return &pl->special[i];
        }
    }
    return 0;
}

/* Returns the index of normalId in the unit's normal technique list, or -1 when it is absent. */
int x1_dataNormIdxGet(BattleUnit *unit, int normalId) {
    int i;
    int result = -1;

    for (i = 0; i < CALC_NORMAL_TECHNIQUE_COUNT; i++) {
        if (x1_calcUPGet(unit)->normalTechniqueId[i] == normalId) {
            result = i;
            break;
        }
    }
    return result;
}

typedef struct PlInitCopy12 {
    unsigned char b[0xC];
} PlInitCopy12;
typedef struct PlInitCopy24 {
    unsigned char b[0x18];
} PlInitCopy24;
typedef struct PlInitCopy34 {
    unsigned char b[0x34];
} PlInitCopy34;
typedef struct PlUnitSub {
    unsigned char pad0[4];
    unsigned short f4;
    unsigned short f6;
    unsigned short f8;
    unsigned char b[3];
    unsigned char padD;
    unsigned short s[3][3];
} PlUnitSub;
typedef struct PlUnitInit {
    unsigned short w0;
    unsigned short w2;
    unsigned char pad4[0x10];
    signed char level;
    unsigned char pad15[0x34 - 0x15];
} PlUnitInit;
typedef struct PlUnitRec {
    unsigned short w0;
    unsigned short w2;
    unsigned char pad4[0x10];
    signed char level;
    unsigned char pad15[0x30 - 0x15];
    PlUnitSub a;
    PlUnitSub b;
    unsigned char pad70[0x180 - 0x70];
} PlUnitRec;
typedef struct PlEquipSlot {
    unsigned short s0;
    unsigned char b;
    unsigned char pad;
    unsigned short s1;
} PlEquipSlot;
typedef struct PlChaSpec {
    short id;
    short pad2[2];
    short lv;
    unsigned char pad8[4];
} PlChaSpec;
typedef struct PlChaRec {
    unsigned char pad0[4];
    int nextExp;
    unsigned char pad8[0x10];
    unsigned short growth[8];
    unsigned char pad28[0x20];
    PlChaSpec spec[8];
} PlChaRec;
typedef struct PlShortTbl {
    short v[12];
} PlShortTbl;

/*
 * The init tables inside orgData[0] (+0x76, +0x82, +0x8E), which dataPlUnitInit
 * steps through in record strides.
 */
typedef struct PlNormSlot {
    PlInitCopy12 norm;
    unsigned char pad[0x180 - 0xC];
} PlNormSlot;
#define orgNormalInit ((PlNormSlot *)((unsigned char *)x1_orgData + 0x76))
#define orgSpecialInit (*(PlInitCopy12 *)((unsigned char *)x1_orgData + 0x82))
#define orgEtherInit (*(PlInitCopy24 *)((unsigned char *)x1_orgData + 0x8E))

/* Fills the unit org records of ids 1 to 32 from the battle data tables. */
void x1_dataPlUnitInit(void) {
    PlInitCopy12 *nb;
    unsigned char *cha;
    int i;
    int id;
    int k;
    int ofs;
    int ofs2;
    int j;
    PlUnitRec *rec;
    PlUnitSub *p;
    PlUnitSub *p2;
    unsigned char *q4;
    PlEquipSlot *eq;
    unsigned char *q;
    unsigned char *exp;
    unsigned short *para;
    PlInitCopy12 *sb;
    PlInitCopy24 *new_var;
    unsigned char *new_var2;
    unsigned short *d2;
    PlChaRec *chaRec;
    int nextExp;
    int expEntry;
    new_var = &orgEtherInit;
    cha = (unsigned char *)x1_plChaData;
    /* Unit org records for ids 1 to 32. */
    for (i = 0; i < 0x20; i++) {
        rec = &((PlUnitRec *)x1_orgData)[i];
        nb = &orgNormalInit[i].norm;
        memset(rec, 0, UNIT_ORG_RECORD_SIZE);
        id = i + 1;
        *((PlUnitInit *)rec) = *((PlUnitInit *)x1_dataUnitInitGet(id));
        ofs = (i * UNIT_ORG_RECORD_SIZE) + 0x30;
        p = (PlUnitSub *)(((unsigned char *)x1_orgData) + ofs);
        p->f4 = ((PlUnitInit *)rec)->w0;
        p->f6 = ((PlUnitInit *)rec)->w2;
        p->f8 = id;
        *nb = *((PlInitCopy12 *)x1_dataNormInitGet(id));
        eq = (PlEquipSlot *)x1_dataDefEquipGet(id);
        d2 = rec->b.s[2];
        for (k = 0; k < 3; k++) {
            j = k * 6;
            q = ((unsigned char *)eq) + 2;
            q4 = ((unsigned char *)eq) + 4;
            rec->b.b[k] = q[j];
            d2[-6] = *((unsigned short *)(((unsigned char *)eq) + j));
            *d2 = *((unsigned short *)(q4 + j));
            d2++;
        }

        for (k = 0; k < 3; k++) {
            ((PlUnitRec *)(((unsigned char *)x1_orgData) + (UNIT_ORG_RECORD_SIZE * i)))->b.s[1][k] =
                ((unsigned short *)(q + 0x10))[k];
        }

        new_var2 = (unsigned char *)new_var;
        ofs2 = (i * UNIT_ORG_RECORD_SIZE) + 0x50;
        p2 = (PlUnitSub *)(((unsigned char *)x1_orgData) + ofs2);
        p2->f4 = *((unsigned short *)(((unsigned char *)eq) + 0x18));
        p2->f8 = *((unsigned short *)(((unsigned char *)eq) + 0x1A));
        p2->f6 = *((unsigned short *)(((unsigned char *)eq) + 0x1C));
        /* Ids 1 to 16 also fill their character records. */
        if (i < 0x10) {
            memset(cha + i * 0xA8, 0, 0xA8);
            for (k = 7; k >= 0; k--) {
                ((short *)(cha + (i * 0xA8)))[(k * 6) + 0x27] = 2;
            }

            /* The original passes id to dataExpTblGet, which takes no argument. */
            exp = x1_dataExpTblGet();
            chaRec = (PlChaRec *)x1_dataPlChaGet(id);
            expEntry = ((PlUnitRec *)(((unsigned char *)x1_orgData) + (i * UNIT_ORG_RECORD_SIZE)))->level * 4;
            memcpy(&nextExp, exp + expEntry, 4);
            chaRec->nextExp = nextExp;
            para = (unsigned short *)x1_dataParaTblGet(id);
            for (k = 0; k < 8; k++) {
                ((PlChaRec *)x1_dataPlChaGet(id))->growth[k] = ((PlShortTbl *)para)->v[k];
            }

            for (k = 0; k < 6; k++) {
                x1_dataSpecLearnSet(i + 1, ((PlShortTbl *)x1_dataSpecInitGet(i + 1))->v[k]);
            }

            for (k = 0; k < 12; k++) {
                /* The original passes two arguments. dataEtherLearnSet does not read its third. */
                x1_dataEtherLearnSet(i + 1, ((PlShortTbl *)x1_dataEtherInitGet(i + 1))->v[k], 0);
            }

            sb = (PlInitCopy12 *)(((unsigned char *)(&orgSpecialInit)) + (i * UNIT_ORG_RECORD_SIZE));
            *sb = *((PlInitCopy12 *)x1_dataSpecInitGet(id));
            *((PlInitCopy24 *)(new_var2 + (i * UNIT_ORG_RECORD_SIZE))) = *((PlInitCopy24 *)x1_dataEtherInitGet(id));
            nb = &orgNormalInit[i].norm;
        }
    }
}

void x1_dataDummySet(void) {}


/*
 * playerData (7 entries) and enemyData (5 entries) are 0x180-byte battle
 * unit records. dataBattleInit clears the character id at +0x38 of each entry.
 */
typedef struct BattleUnitInfo {
    UnitInitData init;        /* +0x00: copy of dataUnitInitGet's record */
    unsigned short currentHp; /* +0x34: init.maxHp */
    unsigned short currentEp; /* +0x36: init.maxEp */
    short charaId;            /* +0x38 */
    unsigned char unmodeled_3A[0x5E - 0x3A];
    short weaponId[3]; /* +0x5E */
    unsigned char unmodeled_64[0x76 - 0x64];
    NormalInitRecord normalInit; /* +0x76: dataNormInitGet's 0xC-byte record */
    unsigned char unmodeled_82[0x8E - 0x82];
    EtherInitRecord etherInit; /* +0x8E: dataEtherInitGet's 0x18-byte record */
    unsigned char unmodeled_A6[0x180 - 0xA6];
} BattleUnitInfo;

/* A unit's parameter block: the original's 0x180-byte record, in the layout the enemy data
 * fills, followed by the pointers of CalcUnitParam (ov01/calc.h). */
typedef union BattleUnitSlot {
    CalcUnitParam up;
    BattleUnitInfo info;
} BattleUnitSlot;

_Static_assert(sizeof(BattleUnitInfo) == CALC_UNIT_RECORD_SIZE, "the enemy layout is the original's record");

extern void x1_dataFileInfoInit(void);
static BattleUnitSlot playerData[7];
static BattleUnitSlot enemyData[5];
static UnitFileInfo unitFileInfo[6];
static int cdReqNum;
static int leaderCid;
static int padMode;
static short padData;

/* Clears the character id of every player and enemy battle slot, after initializing the file info. */
void x1_dataBattleInit(void) {
    int i;

    x1_dataFileInfoInit();
    for (i = 6; i >= 0; i--) {
        playerData[i].up.charaId = 0;
    }
    for (i = 4; i >= 0; i--) {
        enemyData[i].up.charaId = 0;
    }
}

/*
 * Binds the battle unit record for charaId to unit->work: ids 1 to 32 use or fill a
 * player slot, ids 33 to 186 fill a free enemy slot, and ids 187 to 194 copy a player
 * slot and clear its weapon ids. Prints an error and returns when no slot is free.
 */
struct CalcCharParaData;
extern void x1_calcCopyParaMake(struct CalcCharParaData *origin, unsigned char *table);
extern int x1_calcSkillInit(BattleUnit *unit);
extern const char x1_unitOrgDataUnitInitSetErrText[32];
extern const char x1_unitOrgDataUnitInitSetErrPLText[32];
extern const char x1_unitOrgDataUnitInitSetErrENText[32];
extern const char x1_unitOrgDataUnitInitSetErrSKJText[32];

void x1_dataUnitInitSet(BattleUnit *unit, int charaId) {
    BattleUnitSlot *slot;
    BattleWork *work;
    int i;
    int sourceSlotId;

    slot = 0;
    if (charaId < 1) {
        printf(x1_unitOrgDataUnitInitSetErrText);
        return;
    }
    work = unit->work;
    if (charaId <= 32) {
        for (i = 0; i < 7; i++) {
            if (playerData[i].up.charaId == charaId) {
                work->up = &playerData[i].up;
                return;
            }
        }
        for (i = 0; i < 7; i++) {
            if (playerData[i].up.charaId == 0) {
                slot = &playerData[i];
                break;
            }
        }
        if (!slot) {
            printf(x1_unitOrgDataUnitInitSetErrPLText);
            return;
        }
        /* calcCopyParaMake fills the record. The pointers after it start empty. */
        memset(slot, 0, sizeof(*slot));
        work->up = &slot->up;
        x1_calcCopyParaMake(x1_dataUnitOrgGet(charaId), (unsigned char *)work->up);
        x1_calcSkillInit(unit);
    } else if (charaId <= 186) {
        for (i = 0; i < 5; i++) {
            if (enemyData[i].up.charaId == 0) {
                slot = &enemyData[i];
                break;
            }
        }
        if (!slot) {
            printf(x1_unitOrgDataUnitInitSetErrENText);
            return;
        }
        work->up = &slot->up;
        memset(slot, 0, sizeof(*slot));
        slot->info.init = *x1_dataUnitInitGet(charaId);
        slot->info.currentHp = slot->info.init.maxHp;
        slot->info.currentEp = slot->info.init.maxEp;
        slot->info.normalInit = *x1_dataNormInitGet(charaId);
        slot->info.etherInit = *x1_dataEtherInitGet(charaId);
    } else {
        /* Find a free player slot for ids 187 to 194. */
        for (i = 0; i < 7; i++) {
            if (playerData[i].up.charaId == 0) {
                slot = &playerData[i];
                break;
            }
        }
        if (!slot) {
            printf(x1_unitOrgDataUnitInitSetErrSKJText);
            return;
        }
        switch (charaId) {
        case 188:
        case 187: sourceSlotId = 7; break;
        case 189: sourceSlotId = 6; break;
        case 193:
        case 192:
        case 191:
        case 190: sourceSlotId = 3; break;
        case 194: sourceSlotId = 2; break;
        default: printf(x1_unitOrgDataUnitInitSetErrSKJText); return;
        }
        work->up = &slot->up;
        /* Copy the player slot whose charaId is the source id. */
        for (i = 0; i < 7; i++) {
            if (playerData[i].up.charaId == sourceSlotId) {
                *slot = playerData[i];
            }
        }
        for (i = 0; i < 3; i++) {
            slot->up.weaponId[i] = 0;
        }
    }
}

/*
 * posTbl is a table of 0x20-byte position records; dataPosTblGet and
 * dataPosLineGet both index it with the absolute value of the caller's
 * position id (negative ids alias the same record as their positive
 * counterpart). dataPosLineGet reads the halfword at +0x10 of the record.
 */
typedef struct PosTblEntry {
    float position[4]; /* +0x00, four coordinates used by unit positioning */
    short line;        /* +0x10 */
    unsigned char unmodeled_12[0x20 - 0x12];
} PosTblEntry;

static PosTblEntry posTbl[];

void *x1_dataPosTblGet(int id) {
    if (id < 0) {
        id = -id;
    }
    return &posTbl[id];
}

short x1_dataPosLineGet(int id) {
    if (id < 0) {
        id = -id;
    }
    return posTbl[id].line;
}

static const unsigned char unitOrgDataCidGetErrText[24]; /* "** dataCidGet: err %d\n" */
static short cidChgTbl[];

short x1_dataCidGet(unsigned int cid) {
    if (cid >= 0xC4) {
        printf(unitOrgDataCidGetErrText, cid);
        return 0;
    }
    return cidChgTbl[cid];
}

static const unsigned char unitOrgDataWidGetErrText[24]; /* "** dataWidGet: err %d" */
static short widChgTbl[];

short x1_dataWidGet(unsigned int wid) {
    if (wid >= 0x75) {
        printf(unitOrgDataWidGetErrText, wid);
        return 0;
    }
    return widChgTbl[wid];
}

/* TecRecord, WpnRecord and EthRecord are in include/ov01/data_unit_org_get.h. */

extern const char x1_unitOrgDataTecGetErrText[];

TecRecord *x1_dataTecGet(int entry) {
    int *field;
    unsigned char *block;
    int byteOffset;
    TecRecord *records;

    if (entry <= 0) {
        printf(x1_unitOrgDataTecGetErrText, entry);
        return 0;
    }
    field = &x1_batDatBuf.header.techniqueOffset;
    block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(techniqueOffset);
    byteOffset = *field;
    records = (TecRecord *)(block + byteOffset);
    return &records[entry - 1];
}

extern const char x1_unitOrgDataWpnGetErrText[];

WpnRecord *x1_dataWpnGet(int entry) {
    int *field;
    unsigned char *block;
    int byteOffset;
    WpnRecord *records;

    if (entry <= 0) {
        printf(x1_unitOrgDataWpnGetErrText, entry);
        return 0;
    }
    field = &x1_batDatBuf.header.weaponOffset;
    block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(weaponOffset);
    byteOffset = *field;
    records = (WpnRecord *)(block + byteOffset);
    return &records[entry - 1];
}

typedef struct AttRecord {
    unsigned char opaque[0x0E];
} AttRecord;

extern const char x1_unitOrgDataAttGetErrText[];

AttRecord *x1_dataAttGet(int entry) {
    int *field;
    unsigned char *block;
    int byteOffset;
    AttRecord *records;

    if (entry <= 0) {
        printf(x1_unitOrgDataAttGetErrText, entry);
        return 0;
    }
    field = &x1_batDatBuf.header.attOffset;
    block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(attOffset);
    byteOffset = *field;
    records = (AttRecord *)(block + byteOffset);
    return &records[entry - 1];
}

extern const char x1_unitOrgDataEthGetErrText[];

EthRecord *x1_dataEthGet(int entry) {
    int *field;
    unsigned char *block;
    int byteOffset;
    EthRecord *records;

    if (entry <= 0) {
        printf(x1_unitOrgDataEthGetErrText, entry);
        return 0;
    }
    field = &x1_batDatBuf.header.ethOffset;
    block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(ethOffset);
    byteOffset = *field;
    records = (EthRecord *)(block + byteOffset);
    return &records[entry - 1];
}

typedef struct ItmRecord {
    unsigned char opaque[0x14];
} ItmRecord;

extern const char x1_unitOrgDataItmGetErrText[];

ItmRecord *x1_dataItmGet(int entry) {
    int *field;
    unsigned char *block;
    int byteOffset;
    ItmRecord *records;

    if (entry <= 0) {
        printf(x1_unitOrgDataItmGetErrText, entry);
        return 0;
    }
    field = &x1_batDatBuf.header.itmOffset;
    block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(itmOffset);
    byteOffset = *field;
    records = (ItmRecord *)(block + byteOffset);
    return &records[entry - 1];
}

typedef struct AccRecord {
    unsigned char opaque[0x10];
} AccRecord;

extern const char x1_unitOrgDataAccGetErrText[];

AccRecord *x1_dataAccGet(int entry) {
    int *field;
    unsigned char *block;
    int byteOffset;
    AccRecord *records;

    if (entry <= 0) {
        printf(x1_unitOrgDataAccGetErrText, entry);
        return 0;
    }
    field = &x1_batDatBuf.header.accessoryOffset;
    block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(accessoryOffset);
    byteOffset = *field;
    records = (AccRecord *)(block + byteOffset);
    return &records[entry - 1];
}

typedef struct FrmRecord {
    unsigned char opaque[0x10];
} FrmRecord;

extern const char x1_unitOrgDataFrmGetErrText[];

FrmRecord *x1_dataFrmGet(int entry) {
    int *field;
    unsigned char *block;
    int byteOffset;
    FrmRecord *records;

    if (entry <= 0) {
        printf(x1_unitOrgDataFrmGetErrText, entry);
        return 0;
    }
    field = &x1_batDatBuf.header.frameOffset;
    block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(frameOffset);
    byteOffset = *field;
    records = (FrmRecord *)(block + byteOffset);
    return &records[entry - 1];
}

typedef struct EngRecord {
    unsigned char opaque[0x0C];
} EngRecord;

extern const char x1_unitOrgDataEngGetErrText[];

EngRecord *x1_dataEngGet(int entry) {
    int *field;
    unsigned char *block;
    int byteOffset;
    EngRecord *records;

    if (entry <= 0) {
        printf(x1_unitOrgDataEngGetErrText, entry);
        return 0;
    }
    field = &x1_batDatBuf.header.engOffset;
    block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(engOffset);
    byteOffset = *field;
    records = (EngRecord *)(block + byteOffset);
    return &records[entry - 1];
}

typedef struct SklRecord {
    unsigned char opaque[0x08];
} SklRecord;

extern const char x1_unitOrgDataSklGetErrText[];

SklRecord *x1_dataSklGet(int entry) {
    int *field;
    unsigned char *block;
    int byteOffset;
    SklRecord *records;

    if (entry <= 0) {
        printf(x1_unitOrgDataSklGetErrText, entry);
        return 0;
    }
    field = &x1_batDatBuf.header.skillOffset;
    block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(skillOffset);
    byteOffset = *field;
    records = (SklRecord *)(block + byteOffset);
    return &records[entry - 1];
}

typedef struct GainRecord {
    unsigned char opaque[0x14];
} GainRecord;

/*
 * batDatBuf.header.gainOffset is the gain table's byte offset from the loaded block;
 * dataGainGet's table starts 0x294 bytes before that offset.
 */
extern const char x1_unitOrgDataGainGetErrText[];

GainRecord *x1_dataGainGet(int entry) {
    int *field;
    unsigned char *block;
    int byteOffset;
    GainRecord *records;

    if (entry <= 0) {
        printf(x1_unitOrgDataGainGetErrText, entry);
        return 0;
    }
    field = &x1_batDatBuf.header.gainOffset;
    block = (unsigned char *)field - BATTLE_DATA_FIELD_OFFSET(gainOffset);
    byteOffset = *field;
    records = (GainRecord *)(block + byteOffset);
    return (GainRecord *)((unsigned char *)&records[entry] - 0x294);
}

extern const char x1_unitOrgReadErrText[];
extern const char x1_unitOrgReadText[];

/* Reads a whole file into dst; returns 1 on success and 0 when the read fails. */
int x1_dataFileLoad(const char *name, void *dst) {
    x1_s64 size = x1_xglCdReadFile(name, dst, 0, 0);

    if (size < 0) {
        printf(x1_unitOrgReadErrText, name);
        return 0;
    }
    printf(x1_unitOrgReadText, name, (int)size);
    return 1;
}

/*
 * The reads that dataFileLoadNB started, oldest first. The file layer finishes reads in the
 * order they were asked for, so the oldest entry is the one each completion reports. When
 * a read ends, the twins of the models and texture sets it brought in are registered for
 * the place they landed, the way the resource system registers the twins of the files it
 * reads (res_get_path.c).
 */
#define BATTLE_READ_QUEUE 64

typedef struct BattleRead {
    char path[64];
    const void *data;
} BattleRead;

static BattleRead battleReads[BATTLE_READ_QUEUE];
static int battleReadHead;
static int battleReadCount;

int x1_dataCdSync(void) {
    return cdReqNum;
}

void x1_dataCdSyncClear(void) {
    cdReqNum = 0;
    battleReadHead = 0;
    battleReadCount = 0;
}

static const char unitOrgNBreadErrText[24];
static const char unitOrgNBreadEndText[24];

static void dataReadQueuePush(const char *path, const void *data) {
    BattleRead *read;

    if (battleReadCount == BATTLE_READ_QUEUE) {
        zlog_write(zlog_channel("x1"), ZLOG_ERROR, "too many battle reads at once, %s gets no twin", path);
        return;
    }
    read = &battleReads[(battleReadHead + battleReadCount) % BATTLE_READ_QUEUE];
    snprintf(read->path, sizeof(read->path), "%s", path);
    read->data = data;
    battleReadCount++;
}

static int dataReadQueuePop(BattleRead *out) {
    if (battleReadCount == 0) {
        return 0;
    }
    *out = battleReads[battleReadHead];
    battleReadHead = (battleReadHead + 1) % BATTLE_READ_QUEUE;
    battleReadCount--;
    return 1;
}

static int dataPathHasSuffix(const char *path, const char *suffix) {
    size_t length = strlen(path);
    size_t suffixLength = strlen(suffix);

    return length >= suffixLength && strcmp(path + length - suffixLength, suffix) == 0;
}

/* The member name of a battle pack: path without dir and without its ".bin". */
static int dataPackName(char *name, size_t size, const char *path, const char *dir) {
    size_t dirLength = strlen(dir);
    size_t length = strlen(path);

    if (length <= dirLength + 4 || strncmp(path, dir, dirLength) != 0 || !dataPathHasSuffix(path, ".bin") ||
        length - dirLength - 4 >= size) {
        return 0;
    }
    memcpy(name, path + dirLength, length - dirLength - 4);
    name[length - dirLength - 4] = 0;
    return 1;
}

/*
 * The files whose bytes the members of each character pack (data\\yamamoto\\pc\\NAME.bin,
 * with five members for party characters or three for special summon models) are: member 0
 * and 1 are the body model and its texture set, and member 3 (when present and face is
 * non-null) is the face model. A costume pack holds the costume's body with the character's
 * one face, and a special summon pack holds a model from another directory with no face, so
 * the names do not follow the pack's name. Read from the retail data by comparing bytes.
 */
typedef struct PcPackTwinFiles {
    const char *pack;
    const char *directory;
    const char *body;
    const char *face;
} PcPackTwinFiles;

static const PcPackTwinFiles pcPackTwinFiles[] = {
    {"chaos", "data\\char\\pc\\", "chaos", "chaos_face"},
    {"chaosm", "data\\char\\pc\\", "chaos1", "chaos_face"},
    {"jr", "data\\char\\pc\\", "jr", "jr_face"},
    {"jrm", "data\\char\\pc\\", "jr2", "jr_face"},
    {"kosmos", "data\\char\\pc\\", "kosmos", "kosmos_face"},
    {"kosmos1", "data\\char\\pc\\", "kosmos1", "kosmos_face"},
    {"momo", "data\\char\\pc\\", "momo", "momo_face"},
    {"momoa", "data\\char\\pc\\", "momo1", "momo_face"},
    {"momob", "data\\char\\pc\\", "momo2", "momo_face"},
    {"momom", "data\\char\\pc\\", "momo3", "momo_face"},
    {"shion", "data\\char\\pc\\", "shion", "shion_face"},
    {"shionm", "data\\char\\pc\\", "shion3", "shion_face"},
    {"skj_jr", "data\\enemy\\boss\\", "boss_029", 0},
    {"skj_kosmos1", "data\\weapon\\pc\\", "sat", 0},
    {"skj_momo1", "data\\robo\\etc\\", "ukunB", 0},
    {"skj_shion1", "data\\robo\\etc\\", "gr_head", 0},
    {"skj_shion2", "data\\robo\\etc\\", "gr_hand", 0},
    {"skj_shion3", "data\\robo\\etc\\", "gr_leg", 0},
    {"skj_shion4", "data\\robo\\etc\\", "gr_final", 0},
    {"virgil", "data\\char\\npc\\", "virgil4", "virgil1_face"},
    {"ziggy", "data\\char\\pc\\", "ziggy", "ziggy_face"},
};

static const PcPackTwinFiles *pcPackTwinFilesFind(const char *pack) {
    size_t i;

    for (i = 0; i < sizeof(pcPackTwinFiles) / sizeof(pcPackTwinFiles[0]); i++) {
        if (strcmp(pcPackTwinFiles[i].pack, pack) == 0) {
            return &pcPackTwinFiles[i];
        }
    }
    return 0;
}

/*
 * Weapon packs (data\\yamamoto\\wpn\\NAME.bin) whose packed model and texture set match
 * standalone files in data\\weapon\\pc\\ under a different stem than the pack's own name.
 * Read from the retail data by comparing bytes (jr_gun06 and jr_gun07 differ from jr_hg06
 * and jr_hg07 only in header metadata bytes outside the model twin content key).
 */
typedef struct WpnPackTwinFile {
    const char *pack;
    const char *weapon;
} WpnPackTwinFile;

static const WpnPackTwinFile wpnPackTwinFiles[] = {
    {"jr_gun06", "jr_hg06"},
    {"jr_gun07", "jr_hg07"},
    {"kos_bw03", "kos_bw02"},
    {"kos_bw04", "kos_bw03"},
    {"kos_bw05", "kos_bw04"},
};

static const char *wpnPackTwinName(const char *pack) {
    size_t i;

    for (i = 0; i < sizeof(wpnPackTwinFiles) / sizeof(wpnPackTwinFiles[0]); i++) {
        if (strcmp(wpnPackTwinFiles[i].pack, pack) == 0) {
            return wpnPackTwinFiles[i].weapon;
        }
    }
    return pack;
}

static void dataTwinRegisterMember(const char *dir, const char *name, const char *suffix, const void *data) {
    char path[96];

    snprintf(path, sizeof(path), "%s%s%s", dir, name, suffix);
    x1_nml_twin_register_file(path, data);
}

static int dataTwinMemberExists(const char *path, int member) {
    char entry[128];

    snprintf(entry, sizeof(entry), "twin:%s#%d", path, member);
    return x1_xglCdGetFileSize(entry) == 16;
}

extern const char x1_unitOrgDataYamamotoPcText[24];
extern const char x1_unitOrgDataYamamotoWpnText[24];
extern char x1_unitOrgDataYamamotoMapText[24];

/*
 * Registers the twins of a battle file that was read to data. Model and texture set files
 * have twins under their own path. A party member's pack (pc\NAME.bin) holds the model,
 * the texture set, the joints, and for party characters the face model and face joints, the
 * same bytes as the files that pcPackTwinFiles names; a weapon pack (wpn\NAME.bin) holds
 * the weapon's .lex, .xtx and .jnt, matched by its own converted member twin when present
 * (e.g. mmo_rd15.bin#0/#1) or otherwise by data\weapon\pc\<stem>.{lex,xtx} via
 * wpnPackTwinName. Both are registered at the places of the members in the pack. A stage
 * (map\mapNNN.bin) holds the stage model and its texture set as members 0 and 1, whose
 * twins are those of the stage path ("twin:<path>#0" and "#1").
 */
static void dataTwinRegister(const char *path, const void *data) {
    const unsigned char *bytes = data;
    char name[48];
    int offsets[7];

    if (dataPathHasSuffix(path, ".lex") || dataPathHasSuffix(path, ".xtx")) {
        x1_nml_twin_register_file(path, data);
    } else if (dataPackName(name, sizeof(name), path, x1_unitOrgDataYamamotoPcText)) {
        const PcPackTwinFiles *files = pcPackTwinFilesFind(name);

        memcpy(offsets, bytes, sizeof(offsets));
        if (files == 0) {
            zlog_write(zlog_channel("x1"), ZLOG_WARN, "the character pack %s has no known files: no twins", path);
            return;
        }
        if (offsets[0] >= 2) {
            dataTwinRegisterMember(files->directory, files->body, ".lex", bytes + offsets[2]);
            dataTwinRegisterMember(files->directory, files->body, ".xtx", bytes + offsets[3]);
        }
        if (offsets[0] >= 4 && files->face != 0) {
            dataTwinRegisterMember(files->directory, files->face, ".lex", bytes + offsets[5]);
        }
    } else if (dataPackName(name, sizeof(name), path, x1_unitOrgDataYamamotoWpnText)) {
        const char *twinName = wpnPackTwinName(name);

        memcpy(offsets, bytes, 5 * sizeof(int));
        if (dataTwinMemberExists(path, 0)) {
            x1_nml_twin_register_member(path, 0, ".lex", bytes + offsets[2]);
        } else {
            dataTwinRegisterMember("data\\weapon\\pc\\", twinName, ".lex", bytes + offsets[2]);
        }
        if (dataTwinMemberExists(path, 1)) {
            x1_nml_twin_register_member(path, 1, ".xtx", bytes + offsets[3]);
        } else {
            dataTwinRegisterMember("data\\weapon\\pc\\", twinName, ".xtx", bytes + offsets[3]);
        }
    } else if (dataPackName(name, sizeof(name), path, x1_unitOrgDataYamamotoMapText)) {
        /* The header: part count, file size, model offset, texture set offset, camera block. */
        memcpy(offsets, bytes, 5 * sizeof(int));
        x1_nml_twin_register_member(path, 0, ".lex", bytes + offsets[2]);
        x1_nml_twin_register_member(path, 1, ".xtx", bytes + offsets[3]);
    }
}

/*
 * CD read callback for dataFileLoadNB: prints read errors and, on result 4,
 * counts down cdReqNum and prints the end text when it reaches zero.
 */
void x1_dataNBreadCB(int result) {
    BattleRead read;

    if (result < 0) {
        dataReadQueuePop(&read);
        printf(unitOrgNBreadErrText, result);
        return;
    }
    if (result == 4) {
        if (dataReadQueuePop(&read)) {
            int size = x1_xglCdGetFileSize(read.path);

            /* PORT: the file has overwritten what an earlier battle read to this memory, often at other
             * addresses. The twins of those files go now, or their pictures would stay for the session. */
            if (size > 0) {
                x1_nml_twin_release_range(read.data, (size_t)size);
            }
            dataTwinRegister(read.path, read.data);
        }
        if (--cdReqNum == 0) {
            printf(unitOrgNBreadEndText, 0);
        }
    }
}

/* The file layer hands a completion callback the event and a value. The game's callback reads the event only. */
static void dataNBreadNotify(int event, int value) {
    (void)value;
    x1_dataNBreadCB(event);
}

extern const char x1_unitOrgNBreadErrText2[];
extern const char x1_unitOrgNBreadText[];

/*
 * Starts an asynchronous CD read of filename into destination and counts it in
 * cdReqNum. Returns 1 when the request is accepted and 0 when it fails.
 */
int x1_dataFileLoadNB(const char *filename, void *destination) {
    int result = x1_xglCdReadFileCallback(filename, destination, 1, dataNBreadNotify);

    if (result < 0) {
        printf(x1_unitOrgNBreadErrText2, filename);
        return 0;
    }
    cdReqNum++;
    dataReadQueuePush(filename, destination);
    printf(x1_unitOrgNBreadText, cdReqNum, filename, destination);
    return 1;
}

/*
 * The battle's file buffers. The original read the files of a battle to fixed
 * addresses: seven model areas (three of 0x180000 bytes for the party, three
 * of 0x100000 for the enemies, one of 0x1E000 for the third weapon of a
 * character), seven motion areas (0x40000, 0x32000 and one of 0x10000), three
 * areas for the status textures and one of 0x200000 for the battle stage.
 * The model and motion areas are one block of game memory laid out as the
 * original's addresses lay them out, the other areas a block each with the
 * size the original layout gave it. The blocks are made on first use and
 * kept for the rest of the run, so their pointers are stored outside the
 * data that a load of the overlay resets. With game.x1.limit.battle_file_areas
 * on when the blocks are made, every area has room for the largest file of
 * its kind, so that no file runs into the next area (battles 0.5, 0.92 and
 * 40.2 stop on the original's sizes: games/x1/ORIGINAL_DEFECTS.txt D1).
 *
 * The first model area is also where the field keeps the player's model
 * files: the leader of the party is drawn from that copy (see dataLeaderChk
 * and the LEADER and FACE offsets below).
 */
#define BATTLE_MODEL_AREAS 7
#define BATTLE_MOTION_AREAS 7
#define BATTLE_STAT_TEXTURE_AREAS 3
#define BATTLE_MAP_AREA_SIZE 0x200000

#if defined(__APPLE__)
#define BATTLE_KEPT_DATA __attribute__((section("__DATA,x1keep")))
#else
#define BATTLE_KEPT_DATA __attribute__((section("x1keep")))
#endif

typedef struct BattleBuffers {
    ZmemScope *scope;
    void *model[BATTLE_MODEL_AREAS];
    void *motion[BATTLE_MOTION_AREAS];
    void *statTexture[BATTLE_STAT_TEXTURE_AREAS];
    void *map;
    int raised; /* the areas have the sizes of game.x1.limit.battle_file_areas */
} BattleBuffers;

static BattleBuffers battleBuffers BATTLE_KEPT_DATA = {0};

static const int battleModelAreaSize[BATTLE_MODEL_AREAS] = {0x180000, 0x180000, 0x180000, 0x100000,
                                                            0x100000, 0x100000, 0x1E000};
static const int battleMotionAreaSize[BATTLE_MOTION_AREAS] = {0x40000, 0x40000, 0x40000, 0x32000,
                                                              0x32000, 0x32000, 0x10000};
/* The sizes with game.x1.limit.battle_file_areas on: room for the largest file of each kind on
 * the disc (boss_021's model of 0x192000 bytes, skj_shion4's of 0x151600, boss_016's motion
 * pack of 0x6DC54) with its weapon files behind it. */
static const int battleModelAreaSizeRaised[BATTLE_MODEL_AREAS] = {0x300000, 0x300000, 0x300000, 0x300000,
                                                                  0x300000, 0x300000, 0x100000};
static const int battleMotionAreaSizeRaised[BATTLE_MOTION_AREAS] = {0x100000, 0x100000, 0x100000, 0x100000,
                                                                    0x100000, 0x100000, 0x100000};
/* In the order of xtxFile: the status pictures, the menu pictures, the cursor. */
static const int battleStatTextureAreaSize[BATTLE_STAT_TEXTURE_AREAS] = {0x8A800, 0xA000, 0x5800};

void *x1_mdlAdrTbl[BATTLE_MODEL_AREAS];
void *x1_motAdrTbl[BATTLE_MOTION_AREAS];

/* The size of model area slot (motion 0) or motion area slot (motion 1), in the original's
 * layout or in that of game.x1.limit.battle_file_areas (raised 1). */
int x1_dataBattleAreaSize(int motion, int slot, int raised) {
    if (slot < 0 || slot >= BATTLE_MODEL_AREAS) {
        return 0;
    }
    if (motion) {
        return raised ? battleMotionAreaSizeRaised[slot] : battleMotionAreaSize[slot];
    }
    return raised ? battleModelAreaSizeRaised[slot] : battleModelAreaSize[slot];
}

/* 1 when the battle's areas were made with the sizes of game.x1.limit.battle_file_areas. */
int x1_dataBattleAreasRaised(void) {
    return battleBuffers.raised;
}

static void *dataBattleBufferAlloc(int size, const char *tag) {
    void *block = zmem_alloc(battleBuffers.scope, (size_t)size, 64, tag);

    if (block == 0) {
        zlog_write(zlog_channel("x1"), ZLOG_ERROR, "no memory for the %s of %d bytes", tag, size);
    }
    return block;
}

/* Makes the buffers on first use and fills the two address tables. */
static BattleBuffers *dataBattleBuffers(void) {
    int i;

    if (battleBuffers.scope == 0) {
        int region_size = 0;
        u8 *area;

        battleBuffers.scope = zmem_scope_open(ZMEM_SESSION, "x1 battle files");
        battleBuffers.raised = x1_option(X1_OPTION_LIMIT_BATTLE_FILE_AREAS);
        /* The model and motion areas follow each other in one region, model areas first,
         * as the original's two address tables place them. A file larger than its area
         * runs on into the next area as it did on the console: boss_012's motion pack
         * (0x4A000 bytes) fills its enemy area of 0x32000 and the start of the next one,
         * and a pack loaded there later replaces the boss's last motions. */
        for (i = 0; i < BATTLE_MODEL_AREAS; i++) {
            region_size += x1_dataBattleAreaSize(0, i, battleBuffers.raised);
        }
        for (i = 0; i < BATTLE_MOTION_AREAS; i++) {
            region_size += x1_dataBattleAreaSize(1, i, battleBuffers.raised);
        }
        area = dataBattleBufferAlloc(region_size, "battle model and motion areas");
        for (i = 0; i < BATTLE_MODEL_AREAS; i++) {
            battleBuffers.model[i] = area;
            area = area != 0 ? area + x1_dataBattleAreaSize(0, i, battleBuffers.raised) : 0;
        }
        for (i = 0; i < BATTLE_MOTION_AREAS; i++) {
            battleBuffers.motion[i] = area;
            area = area != 0 ? area + x1_dataBattleAreaSize(1, i, battleBuffers.raised) : 0;
        }
        for (i = 0; i < BATTLE_STAT_TEXTURE_AREAS; i++) {
            battleBuffers.statTexture[i] =
                dataBattleBufferAlloc(battleStatTextureAreaSize[i], "battle status textures");
        }
        battleBuffers.map = dataBattleBufferAlloc(BATTLE_MAP_AREA_SIZE, "battle stage");
    }
    for (i = 0; i < BATTLE_MODEL_AREAS; i++) {
        x1_mdlAdrTbl[i] = battleBuffers.model[i];
    }
    for (i = 0; i < BATTLE_MOTION_AREAS; i++) {
        x1_motAdrTbl[i] = battleBuffers.motion[i];
    }
    return &battleBuffers;
}

void *x1_dataBattleModelArea(int slot) {
    if (slot < 0 || slot >= BATTLE_MODEL_AREAS) {
        return 0;
    }
    return dataBattleBuffers()->model[slot];
}

/* Resets the unit file table and fills its motion and model addresses from motAdrTbl and mdlAdrTbl. */
void x1_dataFileInfoInit(void) {
    int i;
    int j;
    int k;

    dataBattleBuffers();
    for (i = 0; i < 6; i++) {
        UnitFileInfo *file = &unitFileInfo[i];

        file->charaId = 0;
        for (j = 0; j < 5; j++) {
            file->motion[j].motionId = 0;
            file->motion[j].adr = 0;
            file->motion[j].size = 0;
        }
        file->motion[0].adr = x1_motAdrTbl[i];
        file->motion[4].adr = x1_motAdrTbl[6];
        /* Every part of the model starts at the slot's model area. The face parts start empty. */
        file->modelCharaId = 0;
        file->modelAdr = x1_mdlAdrTbl[i];
        file->modelSize = 0;
        file->animationId = 0;
        file->animationAdr = x1_mdlAdrTbl[i];
        file->animationSize = 0;
        file->textureId = 0;
        file->textureAdr = x1_mdlAdrTbl[i];
        file->textureSize = 0;
        file->faceCharaId = 0;
        file->faceModelAdr = 0;
        file->faceModelSize = 0;
        file->faceAnimationId = 0;
        file->faceAnimationAdr = 0;
        file->faceAnimationSize = 0;
        file->faceTextureId = 0;
        file->faceTextureAdr = 0;
        file->faceTextureSize = 0;
        for (j = 0; j < 3; j++) {
            for (k = 0; k < 3; k++) {
                file->wpn[k].part[j].id = 0;
                file->wpn[k].part[j].adr = 0;
                file->wpn[k].part[j].size = 0;
            }
        }
    }
}

extern const char x1_unitOrgDataFileInfoInitChgErrText[];

/*
 * Clears the unit file's model id, its three weapon motion records and its
 * weapon records (see dataFileInfoInit).
 */
void x1_dataFileInfoInitChg(BattleUnit *unit, int charaId) {
    UnitFileInfo *file = x1_dataUnitFileGet(unit, charaId);
    int i;
    int j;

    if (file == 0) {
        printf(x1_unitOrgDataFileInfoInitChgErrText);
        return;
    }
    file->modelCharaId = 0;
    for (i = 0; i < 3; i++) {
        file->motion[1 + i].motionId = 0;
        file->motion[1 + i].adr = 0;
        file->motion[1 + i].size = 0;
        for (j = 0; j < 3; j++) {
            file->wpn[i].part[j].id = 0;
            file->wpn[i].part[j].adr = 0;
            file->wpn[i].part[j].size = 0;
        }
    }
}

typedef struct EnemyMdlEnt {
    short id;
    short pad[3];
} EnemyMdlEnt;

extern GameResourceEntry x1_GameResource[];
extern void x1_RES_GetMdlFileName(char *name, int charaId);
extern int x1_GameResourceSearch(int type, int key);

extern const char x1_unitOrgSrcText[];
extern const char x1_unitOrgDstText[];
extern const char x1_unitOrgEnemyMdlFoundText[];

/*
 * Finds the GameResource block of the first entry of tbl (at most three, ended by
 * id 0) whose parts are in order and copies it to unit file slot 3 + i, placing its
 * animation and texture parts at the same distances from the slot's model address.
 * A block of the resource table starts with its file set, and its files follow.
 */
void x1_dataEnemyMdlChk(EnemyMdlEnt *tbl) {
    UnitFileInfo *dst;
    const ResourceFileSet *set;
    const unsigned char *top;
    const unsigned char *mid;
    const unsigned char *end;
    unsigned char *base;
    size_t room;
    int id;
    int cid;
    int idx;
    int sz;
    int i;

    for (i = 0; (tbl[i].id != 0) && (i < 3); i++) {
        id = x1_dataCidGet(tbl[i].id);
        cid = id;
        idx = x1_GameResourceSearch(0, cid);
        if (idx != -1) {
            set = (const ResourceFileSet *)x1_GameResource[idx].address;
            sz = x1_GameResource[idx].size;
            top = set->first_file;
            mid = set->second_file;
            end = set->third_file;
            printf(x1_unitOrgSrcText, top, mid, end, sz);
            if (top != 0 && mid != 0 && end != 0 && top < mid && mid < end) {
                id = tbl[i].id;
                dst = &unitFileInfo[3 + i];
                base = dst->modelAdr;
                dst->charaId = id;
                dst->modelCharaId = cid;
                dst->animationAdr = base + (mid - top);
                dst->textureAdr = base + (end - top);
                /* The files end with the block. The original copied the block's size from the model on. */
                room = zmem_block_size(top) - (size_t)(top - (const unsigned char *)zmem_block_base(top));
                if ((size_t)sz > room) {
                    sz = (int)room;
                }
                memmove(base, top, (size_t)sz);
                /* The copy is drawn from its new place: its model and texture set get the
                 * twins of the files the field read to the block, which may be members of
                 * a scene archive. */
                x1_nml_twin_register_copy(top, dst->modelAdr);
                x1_nml_twin_register_copy(mid, dst->animationAdr);
                printf(x1_unitOrgDstText, dst->modelAdr, dst->animationAdr, dst->textureAdr);
                printf(x1_unitOrgEnemyMdlFoundText, tbl[i].id);
                return;
            }
        }
    }
}

typedef struct LeaderChkWork {
    BattleWork x1_actor; /* only `up` is read, through calcAccEquChk */
} LeaderChkWork;

extern int x1_calcAccEquChk(BattleUnit *unit, int accId);
/* Id of the party leader, set by dataLeaderChk and compared in dataUnitFileLoad. */
static int leaderId;

/*
 * Scans the party candidates ids[0], ids[4] and ids[8]. The first one whose cid matches
 * the party leader's battle id and who has no accessory 0x2D equipped becomes the leader: the
 * battle id is stored in leaderCid, its id in leaderId, and its file slot trades model areas
 * with slot 0, whose area holds the leader's files from the field.
 */
void x1_dataLeaderChk(short *ids) {
    BattleUnit unit;
    LeaderChkWork work;
    PartyDataPrefix *party;
    int i;

    party = x1_PartyDataGet();
    x1_dataLeaderCidReset();
    for (i = 0; i < 3; i++) {
        unsigned short cid;

        memset(&unit, 0, sizeof(unit));
        unit.work = &work.x1_actor;
        work.x1_actor.up = x1_dataUnitOrgGet(ids[i * 4]);
        cid = party->leader_battle_id;
        if ((cid == x1_dataCidGet(ids[i * 4])) && (x1_calcAccEquChk(&unit, 0x2D) == 0)) {
            void *leaderArea = unitFileInfo[i].modelAdr;
            void *firstArea = unitFileInfo[0].modelAdr;

            unitFileInfo[0].modelAdr = leaderArea;
            leaderCid = party->leader_battle_id;
            unitFileInfo[i].modelAdr = firstArea;
            leaderId = ids[i * 4];
            return;
        }
    }
}

int x1_dataLeaderCidGet(void) {
    return leaderCid;
}

void x1_dataLeaderCidReset(void) {
    leaderCid = 0;
}

extern const char x1_unitOrgDataLeaderReloadText[];

void x1_dataLeaderReload(void) {
    unsigned short leaderBattleId = x1_PartyDataGet()->leader_battle_id;

    if (leaderBattleId != leaderCid) {
        printf(x1_unitOrgDataLeaderReloadText);
    }
}

extern int x1_dataMotNameGetSub(char *name, CalcUnitParam *up, int motionId, int weaponId);
static const char *motNameBase;
static const char *motNameExt;

/*
 * Menu-side motion name lookup for one weapon slot of a unit origin record. The weapon
 * id comes from weaponId[], the weapon record names its technique and the technique
 * record names the motion.
 */
int x1_dataMotNameGetMenu(char *name, int orgId, int weaponSlot) {
    CalcUnitParam *origin;
    int weaponId;
    int tecId;
    int motionId;
    int found;

    *name = 0;
    origin = (CalcUnitParam *)x1_dataUnitOrgGet(orgId);
    weaponId = origin->weaponId[weaponSlot];
    if (weaponId == 0) {
        return 0;
    }
    tecId = x1_dataWpnGet(weaponId)->tecId;
    /*
     * Weapons without a technique (tecId 0, several A.G.W.S. weapons from 118 on) get no
     * record from dataTecGet. The original read the motion id through the null record, the
     * halfword at address 0x14 of the console's kernel memory (0xD021 in every capture), and
     * then took a name pointer 49 KiB before motFile out of overlay code (0xE7A00000), which
     * is not a readable address: the original faults there. The port reports it once and
     * gives the weapon no motion name, which is also what a motion id of 0 gives.
     */
    if (tecId <= 0) {
        static int reported;

        if (!reported) {
            reported = 1;
            X1_ORIGINAL_DEFECT(B7, "dataMotNameGetMenu: a weapon without a technique has no motion record");
        }
        return 0;
    }
    motionId = x1_dataTecGet(tecId)->motionId;
    if (motionId == 0) {
        return 0;
    }
    strcpy(name, motNameBase);
    found = x1_dataMotNameGetSub(name, origin, motionId, weaponSlot);
    strcat(name, motNameExt);
    if (found == 0) {
        *name = 0;
    }
    return found;
}

/* Builds the motion name of motionId for weaponId into name, and clears name when no suffix matches. */
int x1_dataMotNameGet(char *name, BattleUnit *unit, int motionId, int weaponId) {
    int found;

    strcpy(name, motNameBase);
    found = x1_dataMotNameGetSub(name, x1_calcUPGet(unit), motionId, weaponId);
    strcat(name, motNameExt);
    if (found == 0) {
        *name = 0;
    }
    return found;
}

static const char *motFile[303];
static const char *agwsName[13];
static const char *agwsLRName[3];

/* Motion ids at or above MOTION_NAME_ID_LIMIT have no suffix. From
 * MOTION_NAME_REMAP_ID on, the suffix index is the id minus
 * MOTION_NAME_REMAP_OFFSET; from MOTION_NAME_AGWS_ID on, a unit with flag 0x40
 * takes its AGWS name. The names are guesses from this use: the meaning of the
 * id ranges is not established. */
#define MOTION_NAME_ID_LIMIT 0x157
#define MOTION_NAME_REMAP_ID 0x12E
#define MOTION_NAME_REMAP_OFFSET 0x2A
#define MOTION_NAME_AGWS_ID 0x103

/* dataWidGet returns this id for a weapon that has no model (widChgTbl). */
#define WEAPON_MODEL_ID_NONE 0x3000

/* Appends the motion-name suffix of motionId to name, with the AGWS name and
 * left/right part for flag-0x40 units from MOTION_NAME_AGWS_ID on. */
int x1_dataMotNameGetSub(char *name, CalcUnitParam *up, int motionId, int weaponId) {
    const char *suffix;
    int lrIdx;
    int tableIdx;
    int agwsIdx;

    if (motionId < MOTION_NAME_ID_LIMIT) {
        tableIdx = motionId;
        if (motionId >= MOTION_NAME_REMAP_ID) {
            tableIdx = motionId - MOTION_NAME_REMAP_OFFSET;
        }
        suffix = motFile[tableIdx - 1];
        if (suffix != 0) {
            if (motionId >= MOTION_NAME_AGWS_ID && (up->flags & 0x40)) {
                agwsIdx = up->charaId - 0x11;
                if (motionId >= MOTION_NAME_REMAP_ID) {
                    lrIdx = 2;
                } else {
                    lrIdx = ((signed char *)up)[0x5A + weaponId] < 0x20;
                }
                strcat(name, agwsName[agwsIdx]);
                strcat(name, suffix);
                strcat(name, agwsLRName[lrIdx]);
            } else {
                strcat(name, suffix);
            }
            return 1;
        }
    }
    return 0;
}

extern int x1_unitCidGet(BattleUnit *unit);
extern int x1_dataUnitFileLoadMdl(BattleUnit *unit, int charaId, UnitFileInfo *file);
extern int x1_dataUnitFileLoadWep(BattleUnit *unit, int weaponId, int slot, UnitFileInfo *fileInfo);

/*
 * The technique kind dataUnitFileLoad and dataUnitFileLoad2Sub test for a weapon. Weapons
 * without a technique (tecId 0, several A.G.W.S. weapons) get no record from dataTecGet, and
 * the original read the kind through the null record: the byte at address 0x11 of the
 * console's kernel memory, which is 0 in every capture (fixed kernel code lives there). So
 * the original loaded such a weapon's model (0 is not 6) and gave it no motion of its own
 * (0 is not 4). The port reports it once and gives the kind the value the original read.
 */
int x1_dataUnitFileTecKind(int tecId) {
    static int reported;

    if (tecId <= 0) {
        if (!reported) {
            reported = 1;
            X1_ORIGINAL_DEFECT(B7, "dataUnitFileLoad: a weapon without a technique has no technique record");
        }
        return 0;
    }
    return x1_dataTecGet(tecId)->kind;
}

/*
 * Load a unit's model, its weapons (except kind-6 techniques' weapons), its
 * base motion and the motions of weapons that carry their own (motion type
 * 1 with a kind-4 technique, into motion slot weapon slot + 1).
 */
int x1_dataUnitFileLoad(BattleUnit *unit, int charaId) {
    UnitFileInfo *file;
    int weaponId;
    int i;

    file = x1_dataUnitFileGet(unit, charaId);
    if (file == 0) {
        return 0;
    }
    if (leaderId == charaId && leaderId != x1_calcUPGet(unit)->charaId) {
        x1_dataLeaderCidReset();
    }
    charaId = x1_calcUPGet(unit)->charaId;
    x1_dataUnitFileLoadMdl(unit, x1_unitCidGet(unit), file);
    for (i = 0; i < 3; i++) {
        weaponId = x1_calcUPGet(unit)->weaponId[i];
        if (weaponId != 0 && x1_dataUnitFileTecKind(x1_dataWpnGet(weaponId)->tecId) != 6) {
            x1_dataUnitFileLoadWep(unit, weaponId, i, file);
        }
    }
    x1_dataUnitFileLoadMot(unit, charaId, 0, file);
    for (i = 0; i < 3; i++) {
        weaponId = x1_calcUPGet(unit)->weaponId[i];
        if (weaponId != 0 && x1_dataWpnGet(weaponId)->motionType == 1 &&
            x1_dataUnitFileTecKind(x1_dataWpnGet(weaponId)->tecId) == 4) {
            x1_dataUnitFileLoadMot(unit, x1_dataTecGet(x1_dataWpnGet(weaponId)->tecId)->motionId, i + 1, file);
        }
    }
    return 1;
}

static const char unitOrgDataUnitFileLoadErrText[32];

/*
 * Returns the file slot holding charaId, or else claims a free slot for it: ids 0x21
 * to 0xBA use slots 3 to 5 and other ids use slots 0 to 2. Returns 0 and prints an
 * error when no slot is free.
 */
void *x1_dataUnitFileGet(BattleUnit *unit, int charaId) {
    UnitFileInfo *slot;
    int lo;
    int hi;
    int i;

    slot = 0;
    for (i = 0; i < 6; i++) {
        if (unitFileInfo[i].charaId == charaId) {
            slot = &unitFileInfo[i];
            slot->charaId = x1_calcUPGet(unit)->charaId;
            break;
        }
    }
    if (slot == 0) {
        if (charaId < 0x21 || charaId >= 0xBB) {
            lo = 0;
            hi = 3;
        } else {
            lo = 3;
            hi = 6;
        }
        for (i = lo; i < hi; i++) {
            if (unitFileInfo[i].charaId == 0) {
                slot = &unitFileInfo[i];
                slot->charaId = x1_calcUPGet(unit)->charaId;
                break;
            }
        }
        if (slot == 0) {
            printf(unitOrgDataUnitFileLoadErrText);
        }
    }
    return slot;
}

typedef struct PackMdlEntry {
    int charaId;
    const char *mdlName;
} PackMdlEntry;

static PackMdlEntry pcPack_0[15];
extern const char x1_unitOrgShionmText[];
extern const char x1_unitOrgMomomText[];
extern const char x1_unitOrgChaosmText[];
extern const char x1_unitOrgJrmText[];
extern const char x1_unitOrgKosmos1Text[];
extern const char x1_unitOrgMomoaText[];
extern const char x1_unitOrgMomobText[];
extern int x1_MenuScenarioNoGet(void);

/*
 * Picks the packed model name for a party member: pcPack_0 maps the character id to a name,
 * and outside the special character range accessory and status checks may replace it.
 * AGWS-flagged units outside that range get no name.
 */
const char *x1_dataPackPcMdlNameGet(BattleUnit *unit) {
    const char *name;
    short charaId;
    int i;

    if ((unit->work->flags & CALC_UNIT_FLAG_IS_AGWS) != 0 || (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) != 0 ||
        (x1_calcUPGet(unit)->charaId >= SPECIAL_MODEL_CHARACTER_ID_BEGIN &&
         x1_calcUPGet(unit)->charaId < SPECIAL_MODEL_CHARACTER_ID_END)) {
        if (x1_calcUPGet(unit)->charaId < SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
            x1_calcUPGet(unit)->charaId >= SPECIAL_MODEL_CHARACTER_ID_END) {
            return 0;
        }
    }

    name = 0;
    charaId = x1_calcUPGet(unit)->charaId;
    for (i = 0; pcPack_0[i].charaId != 0; i++) {
        if (charaId == pcPack_0[i].charaId) {
            name = pcPack_0[i].mdlName;
            break;
        }
    }
    if (x1_calcUPGet(unit)->charaId < SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
        x1_calcUPGet(unit)->charaId >= SPECIAL_MODEL_CHARACTER_ID_END) {
        if (x1_calcAccEquChk(unit, 0x2D) != 0) {
            if (charaId == 3) {
                name = x1_unitOrgShionmText;
            } else if (charaId == 6) {
                name = x1_unitOrgMomomText;
            } else if (charaId == 1) {
                name = x1_unitOrgChaosmText;
            } else if (charaId == 7) {
                name = x1_unitOrgJrmText;
            }
        }
        if (charaId == 2 && x1_MenuScenarioNoGet() < 0xA) {
            name = x1_unitOrgKosmos1Text;
        }
        if (x1_calcStatGet(unit, 7, 2) != 0) {
            name = x1_unitOrgMomoaText;
        } else if (x1_calcStatGet(unit, 7, 1) != 0) {
            name = x1_unitOrgMomobText;
        }
    }
    return name;
}

/* pcPack_1 is a 38-entry table (0x130 bytes, 8-byte stride), terminated by
 * a zero weaponId; dataPackWpnMdlNameGet searches it and returns the packed
 * model name for a matching weapon. */
typedef struct PcPackEntry {
    int weaponId;
    const char *name;
} PcPackEntry;

static PcPackEntry pcPack_1[38];

const char *x1_dataPackWpnMdlNameGet(int weaponId) {
    const char *name;
    int index;

    name = 0;
    for (index = 0; pcPack_1[index].weaponId != 0; index++) {
        if (weaponId == pcPack_1[index].weaponId) {
            name = pcPack_1[index].name;
            break;
        }
    }
    return name;
}

extern void x1_ACT_initMotion(Actor *x1_actor);

#define CD_SECTOR_SIZE 0x800

static char mdlFileName[256];
static char mdlFileName2[256];
static const char *pcNameBase;
extern char x1_unitOrgBinText[];
extern const char x1_unitOrgDataUnitFileLoadMdlLeaderText[];
extern const char x1_unitOrgLexText[];
extern const char x1_unitOrgXtxText[];
extern const char x1_unitOrgJntText[];
extern const char x1_unitOrgDataUnitFileLoadMdlHitText[];
extern const char x1_unitOrgMDLReadSizeText[];
extern const char *x1_dataPackPcMdlNameGet(BattleUnit *unit);
extern int x1_xglCdGetFileSize(const char *name);
extern int x1_dataUnitFileLoadFaceMdl(BattleUnit *unit, int charaId, UnitFileInfo *file);

/*
 * Loads the model, animation and texture data of a unit, or reuses it when the character
 * id matches. The leader's resident data, a packed player model or separate files are used,
 * each rounded to a CD sector. Repeated calcUPGet calls and signed division keep the original
 * call sequence and sector rounding.
 */
int x1_dataUnitFileLoadMdl(BattleUnit *unit, int charaId, UnitFileInfo *file) {
    Actor *x1_actor;
    const char *packedName;

    x1_actor = unit->x1_actor;
    if (charaId != file->modelCharaId) {
        file->modelCharaId = charaId;
        if (((unit->work->flags & ACTOR_FLAG_ENEMY) == 0 && (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) == 0 &&
             (x1_calcUPGet(unit)->charaId < SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
              x1_calcUPGet(unit)->charaId >= SPECIAL_MODEL_CHARACTER_ID_END)) ||
            (x1_calcUPGet(unit)->charaId >= SPECIAL_MODEL_CHARACTER_ID_BEGIN &&
             x1_calcUPGet(unit)->charaId < SPECIAL_MODEL_CHARACTER_ID_END)) {
            /* The original took the party leader's files from the copy the field kept in the
             * first model area. The port's field keeps its files elsewhere, so the leader's
             * pack is read like any other party member's. */
            if (x1_dataLeaderCidGet() == charaId) {
                printf(x1_unitOrgDataUnitFileLoadMdlLeaderText, charaId);
            }
            {
                packedName = x1_dataPackPcMdlNameGet(unit);
                strcpy(mdlFileName2, pcNameBase);
                strcat(mdlFileName2, packedName);
                strcat(mdlFileName2, x1_unitOrgBinText);
                x1_dataFileLoadNB(mdlFileName2, file->modelAdr);
                file->modelSize =
                    ((x1_xglCdGetFileSize(mdlFileName2) + (CD_SECTOR_SIZE - 1)) / CD_SECTOR_SIZE) * CD_SECTOR_SIZE;
                file->animationAdr = 0;
                file->textureAdr = 0;
            }
        } else {
            /* Separate model, animation and texture files. */
            x1_RES_GetMdlFileName(mdlFileName, charaId);
            strcpy(mdlFileName2, mdlFileName);
            strcat(mdlFileName2, x1_unitOrgLexText);
            x1_dataFileLoadNB(mdlFileName2, file->modelAdr);
            file->modelSize =
                ((x1_xglCdGetFileSize(mdlFileName2) + (CD_SECTOR_SIZE - 1)) / CD_SECTOR_SIZE) * CD_SECTOR_SIZE;
            file->animationAdr = (unsigned char *)file->modelAdr + file->modelSize;
            strcpy(mdlFileName2, mdlFileName);
            strcat(mdlFileName2, x1_unitOrgXtxText);
            x1_dataFileLoadNB(mdlFileName2, file->animationAdr);
            file->animationSize =
                ((x1_xglCdGetFileSize(mdlFileName2) + (CD_SECTOR_SIZE - 1)) / CD_SECTOR_SIZE) * CD_SECTOR_SIZE;
            file->textureAdr = (unsigned char *)file->animationAdr + file->animationSize;
            strcpy(mdlFileName2, mdlFileName);
            strcat(mdlFileName2, x1_unitOrgJntText);
            x1_dataFileLoadNB(mdlFileName2, file->textureAdr);
            file->textureSize =
                ((x1_xglCdGetFileSize(mdlFileName2) + (CD_SECTOR_SIZE - 1)) / CD_SECTOR_SIZE) * CD_SECTOR_SIZE;
        }
    } else {
        printf(x1_unitOrgDataUnitFileLoadMdlHitText, charaId, file->modelAdr);
    }
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MODEL] = file->modelAdr;
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MATRIX] = file->animationAdr;
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MOVE] = file->textureAdr;
    x1_ACT_initMotion(x1_actor);
    printf(x1_unitOrgMDLReadSizeText, file->modelSize + file->animationSize + file->textureSize);
    if ((unit->work->flags & ACTOR_FLAG_ENEMY) == 0 && (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) == 0 &&
        (x1_calcUPGet(unit)->charaId < SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
         x1_calcUPGet(unit)->charaId >= SPECIAL_MODEL_CHARACTER_ID_END)) {
        x1_dataUnitFileLoadFaceMdl(unit, charaId, file);
    } else {
        file->faceCharaId = 0;
    }
    return 1;
}

extern const char x1_unitOrgDataUnitFileLoadFaceMdlHitText[];
extern void *x1_dataChildActorCreate(int callerId);

/* Creates the face child actor of a unit. The leader's fixed face buffers are set when its id changes. */
int x1_dataUnitFileLoadFaceMdl(BattleUnit *unit, int charaId, UnitFileInfo *file) {
    Actor *x1_actor;

    if (charaId != file->faceCharaId) {
        /* The face comes from the character's pack (dataUnitFileLoad2Sub), also for the
         * leader, whose face the original took from the field's copy. */
        file->faceCharaId = charaId;
    } else {
        printf(x1_unitOrgDataUnitFileLoadFaceMdlHitText, charaId, file->faceModelAdr);
    }

    x1_actor = x1_dataChildActorCreate(charaId);
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MODEL] = file->faceModelAdr;
    unit->subActor = (Actor *)x1_actor;
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MATRIX] = file->animationAdr;
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MOVE] = file->faceTextureAdr;
    return 1;
}

static char motFileName[256];
extern const char x1_unitOrgFPKDataNothingText[];
extern const char x1_unitOrgDataUnitFileLoadMotHitText[];
extern const char x1_unitOrgMOTReadSizeText[];

/* Loads the motion pack for motionId into slot of the unit file and points the actor's pack table entry at it. */
int x1_dataUnitFileLoadMot(BattleUnit *unit, int motionId, int slot, UnitFileInfo *file) {
    Actor *x1_actor;
    char *pack;
    int index;
    int i;

    x1_actor = unit->x1_actor;
    if (motionId != file->motion[slot].motionId) {
        if (x1_dataMotNameGet(motFileName, unit, motionId, slot - 1) == 0) {
            printf(x1_unitOrgFPKDataNothingText);
            return 0;
        }
        file->motion[slot].size =
            ((x1_xglCdGetFileSize(motFileName) + (CD_SECTOR_SIZE - 1)) / CD_SECTOR_SIZE) * CD_SECTOR_SIZE;
        if (slot == 0 || slot == 4) {
            pack = file->motion[slot].adr;
        } else {
            pack = file->motion[0].adr;
            pack += x1_dataBattleAreaSize(1, (unit->work->flags & ACTOR_FLAG_ENEMY) == 0 ? 0 : 3,
                                          battleBuffers.raised);
            for (i = 1; i < 4; i++) {
                if (file->motion[i].motionId != 0 && file->motion[i].adr != 0 &&
                    (char *)file->motion[i].adr < pack) {
                    pack = file->motion[i].adr;
                }
            }
            pack -= file->motion[slot].size;
        }
        file->motion[slot].adr = pack;
        x1_dataFileLoadNB(motFileName, pack);
        if (slot != 4) {
            file->motion[slot].motionId = motionId;
        }
    } else {
        printf(x1_unitOrgDataUnitFileLoadMotHitText, motionId, file->motion[slot].adr);
    }
    pack = file->motion[slot].adr;
    index = BATTLE_ACTOR_RESOURCE_ANIM_PACK_TABLE + slot;
    ACTOR_RESOURCES(x1_actor)[index] = pack;
    x1_actorBattle(x1_actor)->motionPackEntry[slot] = pack;
    printf(x1_unitOrgMOTReadSizeText, file->motion[slot].size, slot);
    return 1;
}

static const char *wpnNameBase;
extern const char x1_unitOrgDataUnitFileLoadWepHitText[];
extern const char x1_unitOrgWEPReadSizeText[];
extern const char x1_unitOrgWpnActotText[];

#define WPN_FILE_SECTORS(name) (((x1_xglCdGetFileSize(name) + (CD_SECTOR_SIZE - 1)) / CD_SECTOR_SIZE) * CD_SECTOR_SIZE)

/* Loads a weapon model into the unit's weapon slot and creates its child actor. Returns 0 when the weapon has no model.
 */
int x1_dataUnitFileLoadWep(BattleUnit *unit, int weaponId, int slot, UnitFileInfo *file) {
    Actor *x1_actor;
    const char *packedName;
    int packed;
    unsigned char *address;
    int i;

    if (x1_dataWidGet(weaponId) == WEAPON_MODEL_ID_NONE) {
        return 0;
    }
    if (weaponId != file->wpn[slot].part[0].id) {
        packedName = x1_dataPackWpnMdlNameGet(weaponId);
        if (packedName != 0) {
            packed = 1;
            strcpy(mdlFileName2, wpnNameBase);
            strcat(mdlFileName2, packedName);
            strcat(mdlFileName2, x1_unitOrgBinText);
            file->wpn[slot].part[0].size = WPN_FILE_SECTORS(mdlFileName2);
            file->wpn[slot].part[1].size = 0;
            file->wpn[slot].part[2].size = 0;
        } else {
            packed = 0;
            x1_RES_GetMdlFileName(mdlFileName, x1_dataWidGet(weaponId));
            strcpy(mdlFileName2, mdlFileName);
            strcat(mdlFileName2, x1_unitOrgLexText);
            file->wpn[slot].part[0].size = WPN_FILE_SECTORS(mdlFileName2);
            strcpy(mdlFileName2, mdlFileName);
            strcat(mdlFileName2, x1_unitOrgXtxText);
            file->wpn[slot].part[1].size = WPN_FILE_SECTORS(mdlFileName2);
            strcpy(mdlFileName2, mdlFileName);
            strcat(mdlFileName2, x1_unitOrgJntText);
            file->wpn[slot].part[2].size = WPN_FILE_SECTORS(mdlFileName2);
        }
        /* Slot 2 of a unit without the AGWS flag uses the mdlAdrTbl[6] address. */
        if (!(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) && slot == 2) {
            address = x1_mdlAdrTbl[6];
            file->wpn[2].part[0].id = 0x3000;
        } else {
            address = file->modelAdr;
            address += x1_dataBattleAreaSize(0, (unit->work->flags & ACTOR_FLAG_ENEMY) == 0 ? 0 : 3,
                                             battleBuffers.raised);
            for (i = 0; i < 3; i++) {
                if (file->wpn[i].part[0].id != 0 && file->wpn[i].part[0].adr != 0 &&
                    (unsigned char *)file->wpn[i].part[0].adr < address) {
                    address = file->wpn[i].part[0].adr;
                }
            }
            address -= file->wpn[slot].part[0].size + file->wpn[slot].part[1].size + file->wpn[slot].part[2].size;
            file->wpn[slot].part[0].id = weaponId;
        }
        /* Packed weapon models load as one file; other models load their parts in sequence. */
        if (packed == 1) {
            if (x1_dataWpnLRChk(unit, weaponId, slot, file)) {
                file->wpn[slot].part[0].adr = file->wpn[0].part[0].adr;
            } else {
                file->wpn[slot].part[0].adr = address;
                x1_dataFileLoadNB(mdlFileName2, address);
            }
            file->wpn[slot].part[1].adr = 0;
            file->wpn[slot].part[2].adr = 0;
        } else if (x1_dataWpnLRChk(unit, weaponId, slot, file)) {
            file->wpn[slot].part[0].adr = file->wpn[0].part[0].adr;
            file->wpn[slot].part[1].adr = file->wpn[0].part[1].adr;
            file->wpn[slot].part[2].adr = file->wpn[0].part[2].adr;
        } else {
            file->wpn[slot].part[0].adr = address;
            strcpy(mdlFileName2, mdlFileName);
            strcat(mdlFileName2, x1_unitOrgLexText);
            x1_dataFileLoadNB(mdlFileName2, file->wpn[slot].part[0].adr);
            file->wpn[slot].part[1].adr = (unsigned char *)file->wpn[slot].part[0].adr + file->wpn[slot].part[0].size;
            strcpy(mdlFileName2, mdlFileName);
            strcat(mdlFileName2, x1_unitOrgXtxText);
            x1_dataFileLoadNB(mdlFileName2, file->wpn[slot].part[1].adr);
            file->wpn[slot].part[2].adr = (unsigned char *)file->wpn[slot].part[1].adr + file->wpn[slot].part[1].size;
            strcpy(mdlFileName2, mdlFileName);
            strcat(mdlFileName2, x1_unitOrgJntText);
            x1_dataFileLoadNB(mdlFileName2, file->wpn[slot].part[2].adr);
        }
    } else {
        printf(x1_unitOrgDataUnitFileLoadWepHitText, weaponId, file->wpn[slot].part[0].adr);
    }
    printf(x1_unitOrgWEPReadSizeText,
           file->wpn[slot].part[0].size + file->wpn[slot].part[1].size + file->wpn[slot].part[2].size);
    x1_actor = x1_dataChildActorCreate(x1_dataWidGet(weaponId));
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MODEL] = file->wpn[slot].part[0].adr;
    x1_actor->drawEnv.flags |= 0x200;
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MATRIX] = file->wpn[slot].part[1].adr;
    unit->weapon[slot & 3] = x1_actor;
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MOVE] = file->wpn[slot].part[2].adr;
    printf(x1_unitOrgWpnActotText, x1_actor, unit->x1_actor->attachmentCount);
    return 1;
}

/* Returns 1 when slot 1 holds the same weapon as slot 0, so slot 1 can reuse slot 0's parts. */
int x1_dataWpnLRChk(BattleUnit *unit, int weaponId, int slot, UnitFileInfo *fileInfo) {
    (void)unit;
    if (slot != 1 || weaponId != fileInfo->wpn[0].part[0].id) {
        return 0;
    }
    return 1;
}

extern Actor *x1_ACT_create(int parent, int callerId);
static const char unitOrgDataChildActorCreateErrText[32];

/* Creates a child actor for callerId and initializes its motion. Returns 0 when creation fails. */
void *x1_dataChildActorCreate(int callerId) {
    Actor *x1_actor;

    x1_actor = x1_ACT_create(-1, callerId);
    if (x1_actor == 0) {
        printf(unitOrgDataChildActorCreateErrText);
        return 0;
    }
    x1_ACT_initMotion(x1_actor);
    x1_actor->update = 0;
    x1_actor->draw = 0;
    x1_actor->flags = 0x208;
    return x1_actor;
}

int x1_dataUnitFileLoadMotSp(BattleUnit *unit, int motionId, int slot) {
    x1_dataUnitFileLoadMot(unit, motionId, slot, x1_dataUnitFileGet(unit, x1_calcUPGet(unit)->charaId));
    return 1;
}

/*
 * Sets the slot's motion address and copies its pack entry into the weapon actors' motion
 * slots: both weapons when p4 is 5, else weapon p3 when p3 is not negative.
 */
int x1_dataUnitFileLoadMotSp2(BattleUnit *unit, int motionId, int slot, int p3, int p4) {
    Actor *x1_actor;

    x1_dataMotAdrSet(unit->x1_actor, slot);
    if (p4 == 5) {
        x1_actor = unit->weapon[0];
        if (x1_actor != 0) {
            ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_WEAPON_MOTION] =
                ACTOR_RESOURCES(unit->x1_actor)[BATTLE_ACTOR_RESOURCE_ANIM_PACK_TABLE + slot];
        }
        x1_actor = unit->weapon[1];
        if (x1_actor != 0) {
            ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_WEAPON_MOTION] =
                ACTOR_RESOURCES(unit->x1_actor)[BATTLE_ACTOR_RESOURCE_ANIM_PACK_TABLE + slot];
        }
    } else if (p3 >= 0) {
        x1_actor = unit->weapon[p3 & 3];
        if (x1_actor != 0) {
            ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_WEAPON_MOTION] =
                ACTOR_RESOURCES(unit->x1_actor)[BATTLE_ACTOR_RESOURCE_ANIM_PACK_TABLE + slot];
        }
    }
    return 1;
}

extern const char x1_unitOrgDataUnitFileLoad2Text[];
extern void x1_dataUnitFileLoad2Sub(BattleUnit *unit);

/* Queued-command record for unitCmdSet. dataUnitFileLoad2 writes only selector and argument;
 * extra and the trailing 8 bytes are left unwritten. */
struct CmdEntry;
extern void x1_unitCmdSet(BattleUnit *unit, struct CmdEntry *cmd);
extern void x1_unitWpnMotSet(BattleUnit *unit, int weaponIndex, int animGroup, int motion);
typedef struct CmdEntry {
    int selector;                  /* +0x00 */
    int argument;                  /* +0x04 */
    int extra;                     /* +0x08: unwritten by this call */
    unsigned char unmodeled_0c[8]; /* +0x0C: unwritten by this call */
} CmdEntry;
extern int x1_rnd(int max);

/* Runs dataUnitFileLoad2Sub and queues command 0x25 for the unit; enemies get a random argument, others 0. */
void x1_dataUnitFileLoad2(BattleUnit *unit) {
    CmdEntry cmd;

    printf(x1_unitOrgDataUnitFileLoad2Text, unit);
    x1_dataUnitFileLoad2Sub(unit);

    cmd.selector = 0x25;
    if (!(unit->work->flags & ACTOR_FLAG_ENEMY)) {
        cmd.argument = 0;
    } else {
        cmd.argument = x1_rnd(0xA);
    }
    x1_unitCmdSet(unit, &cmd);
}

/*
 * The actors of a unit keep their files in Actor.resource: the model, the
 * animation and the texture in slots 0 to 2, the base motion pack in slot 3
 * and one motion pack for each weapon slot from slot 4.
 */
#define BATTLE_ACTOR_RESOURCE_BASE_MOTION BATTLE_ACTOR_RESOURCE_ANIM_PACK_TABLE

/*
 * The id word that ACT_create stored in the motion actor, which selects the
 * hand model. It belongs to the main program's actor record (inUseId), which
 * this overlay's Actor does not describe.
 */
extern short x1_ACT_getInUseId(Actor *x1_actor);

extern void x1_ACT_setHand(void *x1_actor, int hand);
extern void x1_ACT_setFace(void *x1_actor, void *other, int flags);
extern void x1_unitFaceMotSet(BattleUnit *unit, int motionId);
extern SchedulerState *x1_sefCreateEffect2(SefEffectRequest *request);
extern void x1_dataSndSeRegLoad2(BattleUnit *unit);
extern void x1_dataPackWpnMdl2(Actor *x1_actor);
extern void x1_ACT_setArms(Actor *x1_actor, Actor *parent, int accId, int flags);
extern void x1_ACT_setModelWrapper(Actor *x1_actor, int flags);
extern void x1_ACT_updateDefault(Actor *self);
extern const char x1_unitOrgDataUnitFileLoad2SubMdlPackText[];
extern const char x1_unitOrgDataUnitFileLoad2SubWpnPackText[];

/*
 * Finishes the actors of a unit once its files are loaded: unpacks the model pack pointers
 * on first use, sets the hand, face and weapon actors and their motions, and creates the
 * unit effect when the stat checks allow it.
 */
void x1_dataUnitFileLoad2Sub(BattleUnit *unit) {
    SefEffectRequest effectParam;
    Actor *mot;
    Actor *face;
    Actor *x1_actor;
    unsigned char *pack;
    UnitWork *effect;
    int i;
    int off;
    int tecKind;
    short wpnId;

    mot = unit->x1_actor;
    face = unit->subActor;
    if (ACTOR_RESOURCES(mot)[1] == 0) {
        int *wpnHdr;
        int t;

        pack = ACTOR_RESOURCES(mot)[0];
        wpnHdr = (int *)pack;
        t = wpnHdr[2];
        ACTOR_RESOURCES(mot)[0] = pack + t;
        t = wpnHdr[3];
        ACTOR_RESOURCES(mot)[1] = pack + t;
        t = wpnHdr[4];
        ACTOR_RESOURCES(mot)[2] = pack + t;
        if (face != 0) {
            ACTOR_RESOURCES(face)[1] = pack + wpnHdr[3];
            t = wpnHdr[5];
            ACTOR_RESOURCES(face)[0] = pack + t;
            t = wpnHdr[6];
            do {
                ACTOR_RESOURCES(face)[2] = pack + t;
            } while (0);
        }
        printf(x1_unitOrgDataUnitFileLoad2SubMdlPackText);
    }
    /* Pack the models of weapons that have one (id other than 0x3000). */
    i = 0;
    off = 0x50;
    do {
        wpnId = *((short *)((((char *)x1_calcUPGet(unit)) + (off + (i * 2))) + 0xE));
        x1_actor = unit->weapon[i & 3];
        i += 1;
        if (wpnId != 0x3000) {
            if (x1_actor != 0) {
                if (ACTOR_RESOURCES(x1_actor)[1] == 0) {
                    x1_dataPackWpnMdl2(x1_actor);
                    printf(x1_unitOrgDataUnitFileLoad2SubWpnPackText);
                }
            }
        }
    } while (i < 3);
    x1_ACT_allocMatrix(mot, -1);
    x1_ACT_setModelWrapper(mot, 0);
    if (((!(unit->work->flags & ACTOR_FLAG_ENEMY)) && (!(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS))) &&
        ((x1_calcUPGet(unit)->charaId < SPECIAL_MODEL_CHARACTER_ID_BEGIN) ||
         (x1_calcUPGet(unit)->charaId >= SPECIAL_MODEL_CHARACTER_ID_END))) {
        short hand;
        int handSel;

        hand = x1_ACT_getInUseId(mot);
        if (((hand == 4) || (hand == 0x14)) || ((handSel = 0, hand == 0x15))) {
            handSel = 1;
        }
        x1_ACT_setHand(mot, handSel);
    }
    x1_dataMotAdrSet(mot, 0);
    if (face != 0) {
        x1_ACT_setFace(face, mot, 0);
        x1_ACT_allocMatrix(face, -1);
        x1_ACT_setModelWrapper(face, 0);
        face->update = x1_ACT_updateDefault;
        ACTOR_RESOURCES(face)[BATTLE_ACTOR_RESOURCE_BASE_MOTION] = ACTOR_RESOURCES(mot)[BATTLE_ACTOR_RESOURCE_BASE_MOTION];
        face->flags = face->flags & (~8);
        x1_unitFaceMotSet(unit, 0x35);
    }
    /* Attach each weapon to its arm slot and set its motion. */
    for (i = 0; i < 3; i++) {
        wpnId = x1_calcUPGet(unit)->weaponId[i];
        x1_actor = unit->weapon[i & 3];
        if (wpnId != 0) {
            tecKind = x1_dataUnitFileTecKind(x1_dataWpnGet(wpnId)->tecId);
            if (x1_dataWpnGet(wpnId)->motionType == 1) {
                if (tecKind == 4) {
                    x1_dataMotAdrSet(mot, i + 1);
                }
            }
            off = 0x5A;
            if ((x1_dataWidGet(wpnId) != WEAPON_MODEL_ID_NONE) && (0 != x1_actor)) {
                x1_ACT_setArms(x1_actor, mot, ((signed char *)x1_calcUPGet(unit))[off + i], 0);
                x1_ACT_allocMatrix(x1_actor, -1);
                x1_ACT_setModelWrapper(x1_actor, 0);
                x1_actor->update = x1_ACT_updateDefault;
                if ((tecKind != 6) && (wpnId != 0xC)) {
                    x1_actor->flags = x1_actor->flags & (~8);
                }
                if (!(unit->work->flags & ACTOR_FLAG_ENEMY)) {
                    if (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) {
                        ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_BASE_MOTION] = ACTOR_RESOURCES(mot)[BATTLE_ACTOR_RESOURCE_BASE_MOTION + 1 + i];
                        x1_unitWpnMotSet(unit, i, 0, 5);
                    } else {
                        ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_BASE_MOTION] = ACTOR_RESOURCES(mot)[BATTLE_ACTOR_RESOURCE_BASE_MOTION];
                        x1_unitWpnMotSet(unit, i, 0, 0xFF);
                    }
                }
            }
        }
    }

    if ((((!(unit->work->flags & ACTOR_FLAG_ENEMY)) && (!(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS))) &&
         ((x1_calcUPGet(unit)->charaId < SPECIAL_MODEL_CHARACTER_ID_BEGIN) ||
          (x1_calcUPGet(unit)->charaId >= SPECIAL_MODEL_CHARACTER_ID_END))) ||
        ((x1_calcUPGet(unit)->charaId >= 0x97) && (x1_calcUPGet(unit)->charaId < 0xBB))) {
        if ((x1_calcStatGet(unit, 7, 2) == 0) && (x1_calcStatGet(unit, 7, 1) == 0)) {
            memset(&effectParam, 0, sizeof(effectParam));
            effectParam.effect_no = 0x4001;
            effectParam.source = unit->x1_actor;
            effectParam.character_id = x1_calcUPGet(unit)->charaId;
            effect = x1_sefCreateEffect2(&effectParam);
            x1_calcUPGet(unit)->effectUnit = effect;
            if (effect != 0) {
                effect->flags = effect->flags | 0x100;
            }
        }
    } else {
        x1_calcUPGet(unit)->effectUnit = 0;
    }
    x1_dataSndSeRegLoad2(unit);
}

/*
 * A packed model or animation file: 8 bytes not recovered, then one byte
 * offset per packed entry, counted from the start of the header, the same
 * idiom dataFpkAdrGet below resolves for a single entry.
 */
typedef struct PackedFile {
    unsigned char unmodeled_00[8];
    int entryOffset[3]; /* +0x08 */
} PackedFile;

void x1_dataPackWpnMdl2(Actor *x1_actor) {
    PackedFile *pack;
    int offset;

    pack = (PackedFile *)ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MODEL];
    offset = pack->entryOffset[0];
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MODEL] = (unsigned char *)pack + offset;
    offset = pack->entryOffset[1];
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MATRIX] = (unsigned char *)pack + offset;
    offset = pack->entryOffset[2];
    ACTOR_RESOURCES(x1_actor)[BATTLE_ACTOR_RESOURCE_MOVE] = (unsigned char *)pack + offset;
}

/*
 * Resolves a loaded motion pack in place: the anim pack table slot gets the address of the
 * pack's first entry and the motionPackEntry slot that of its second, both as offsets from
 * the pack header (the PackedFile idiom above). The slot is computed in a local, and both
 * header offsets are read before the stores, to keep the original index copy.
 */
void x1_dataMotAdrSet(Actor *x1_actor, int motionId) {
    PackedFile *pack;
    unsigned char *motion;
    unsigned char *packEntry;
    int slot;

    slot = BATTLE_ACTOR_RESOURCE_ANIM_PACK_TABLE + motionId;
    pack = (PackedFile *)ACTOR_RESOURCES(x1_actor)[slot];
    motion = (unsigned char *)pack + pack->entryOffset[0];
    packEntry = (unsigned char *)pack + pack->entryOffset[1];
    ACTOR_RESOURCES(x1_actor)[slot] = motion;
    x1_actorBattle(x1_actor)->motionPackEntry[motionId] = packEntry;
}

/*
 * dataFpkAdrGet resolves a packed file's data pointer: 8 bytes not
 * recovered, then the offset of the packed data from the start of the
 * header.
 */
typedef struct FpkHeader {
    unsigned char unmodeled_00[8];
    int data_offset;
} FpkHeader;

void *x1_dataFpkAdrGet(FpkHeader *fpk) {
    return (unsigned char *)fpk + fpk->data_offset;
}

extern WepSpEntry x1_wepSpTbl[]; /* original storage, defined below */

/* Returns the special-weapon entry of technique `tecId`, or 0. */
WepSpEntry *x1_dataTid2WepSp(int tecId) {
    int i;

    for (i = 0; x1_wepSpTbl[i].tecId != 0; i++) {
        if (x1_wepSpTbl[i].tecId == tecId)
            return &x1_wepSpTbl[i];
    }
    return 0;
}

extern void x1_ACT_dispose(Actor *x1_actor);

/*
 * Loads the special weapon of technique tecId into slot 2, or into slot 1 for
 * a kind-6 technique without a table entry. Returns 0 when neither applies.
 */
int x1_dataFileLoadWepSp(BattleUnit *unit, int tecId) {
    WepSpEntry *ent;
    UnitFileInfo *fileInfo;
    int slot;

    fileInfo = x1_dataUnitFileGet(unit, x1_calcUPGet(unit)->charaId);
    ent = x1_dataTid2WepSp(tecId);
    slot = 2;
    if (ent == 0) {
        if (x1_dataTecGet(tecId)->kind == 6) {
            slot = 1;
        } else {
            return 0;
        }
    }
    if (slot == 2) {
        x1_calcUPGet(unit)->weaponId[2] = ent->weaponId;
        *(unsigned char *)((unsigned char *)x1_calcUPGet(unit) + 0x5C) = ent->unk8;
        x1_dataUnitFileLoadWep(unit, ent->weaponId, 2, fileInfo);
        return 1;
    } else if (slot == 1) {
        x1_dataUnitFileLoadWep(unit, x1_calcUPGet(unit)->weaponId[1], 1, fileInfo);
        return 1;
    }
    return 0;
}

/* Attaches the already loaded special-weapon model of slot 1 or 2 to its
 * equipment actor and starts its update. */
int x1_dataFileLoadWepSp2(BattleUnit *unit, int tecId) {
    int slot;
    Actor *parent;
    short wid;
    Actor *x1_actor;

    slot = 2;
    if (x1_dataTid2WepSp(tecId) == 0) {
        slot = 1;
        if (x1_dataTecGet(tecId)->kind != 6) {
            return 0;
        }
    }
    parent = unit->x1_actor;
    wid = x1_calcUPGet(unit)->weaponId[slot];
    x1_actor = unit->weapon[slot];
    if (wid != 0) {
        if (x1_dataWidGet(wid) == WEAPON_MODEL_ID_NONE) {
            return 1;
        }
        if (x1_actor == 0) {
            return 1;
        }
        if (ACTOR_RESOURCES(x1_actor)[1] == 0) {
            x1_dataPackWpnMdl2(x1_actor);
        }
        if ((unsigned int)(wid - 0xD) >= 4) {
            x1_ACT_setArms(x1_actor, parent, ((signed char *)x1_calcUPGet(unit))[0x5A + slot], 0);
        }
        x1_ACT_allocMatrix(x1_actor, -1);
        x1_ACT_setModelWrapper(x1_actor, 0);
        x1_actor->update = x1_ACT_updateDefault;
    }
    return 1;
}

/* Releases the equipment actor of the special-weapon slot of tecId and clears
 * its weapon id when that slot is slot 2. */
int x1_dataFileLoadWepSpEnd(BattleUnit *unit, int tecId) {
    int slot;
    int off;
    Actor **equipSlot;

    slot = 2;
    if (x1_dataTid2WepSp(tecId) == 0) {
        slot = 1;
        if (x1_dataTecGet(tecId)->kind != 6) {
            return 0;
        }
    }
    equipSlot = &unit->weapon[slot & 3];
    if (*equipSlot != 0) {
        x1_ACT_dispose(*equipSlot);
        *equipSlot = 0;
    }
    if (slot == 2) {
        x1_calcUPGet(unit)->weaponId[2] = 0;
        *(unsigned char *)((unsigned char *)x1_calcUPGet(unit) + 0x5C) = 0;
    }
    return 1;
}

/* Callers pass the unit whose default weapon they want; the function
 * always returns 0 and ignores it. */
int x1_dataDefWpnGet(BattleUnit *unit) {
    return 0;
}

extern const char x1_unitOrgMTDIdFrameText[];

/*
 * Finds the motion record for the actor's current motion id, then walks its
 * trigger records for one keyed by trigger. Returns 1 (after printing the key)
 * when that record lists the current frame, 2 when the trigger is present
 * without that frame, else 0.
 */
int x1_dataMtdRead(BattleUnit *unit, int trigger) {
    unsigned char *base;
    unsigned char *rec;
    unsigned char *r;
    short *p;
    unsigned int off;
    unsigned int v;
    int idx;
    int id;
    int i;
    int sk;
    int frame;
    unsigned short key;
    unsigned short k;
    float ft;
    short n;

    /* The current motion: its pack slot in bits 8 to 10, its number in the pack below. */
    idx = (unit->x1_actor->animation.slot.currentDataId & 0x700) >> 8;
    id = (unit->x1_actor->animation.slot.currentDataId & 0xFF) + 1;
    if (idx >= 5) {
        return 0;
    }
    base = x1_actorBattle(unit->x1_actor)->motionPackEntry[idx];
    if (base == 0) {
        return 0;
    }
    off = *(short *)base;
    p = (short *)(base + ((off >> 1) << 1));
    rec = 0;
    for (i = 0; (sk = p[i]) != 0; i += 2) {
        if (sk == id) {
            v = p[i + 1];
            rec = base + ((v >> 1) << 1);
            break;
        }
    }
    if (rec == 0) {
        return 0;
    }
    r = rec;
    key = *(unsigned short *)r;
    ft = unit->x1_actor->animation.slot.frame / 0.033333335f + 0.5f;
    frame = (int)ft;
    k = key;
    /* Walk the trigger records: key, frame count, then the frame ids. */
    while (k != 0) {
        if ((short)k == trigger) {
            for (i = 0; i < *(short *)(r + 2); i++) {
                idx = *(short *)(r + 4 + (i << 1));
                if (idx == frame) {
                    printf(x1_unitOrgMTDIdFrameText, (short)key, frame);
                    return 1;
                }
            }
            return 2;
        }
        n = *(short *)(r + 2);
        rec = (unsigned char *)((short *)rec + n + 2);
        r = rec;
        key = k = *(unsigned short *)r;
    }
    return 0;
}

/* A status texture file and where it is loaded: entry i loads into status
 * texture area i. The address is filled in by dataXtxLoad and dataXtxFileAdrGet. */
typedef struct XtxFileEntry {
    const char *name;
    void *address;
} XtxFileEntry;

static XtxFileEntry xtxFile[];

void *x1_dataXtxFileGet(int index) {
    return &xtxFile[index];
}

/* The load address of a status texture file, which callers hand to the texture transfer. */
void *x1_dataXtxFileAdrGet(int index) {
    if (index < 0 || index >= BATTLE_STAT_TEXTURE_AREAS) {
        return 0;
    }
    xtxFile[index].address = dataBattleBuffers()->statTexture[index];
    return xtxFile[index].address;
}

static const char unitOrgDataXtxAdrGetErrText[32];
static unsigned short xtxAdr[0x13];

unsigned short x1_dataXtxAdrGet(int index) {
    unsigned short value;

    value = 0;
    if (index < 0x13) {
        if (index >= 0) {
            value = xtxAdr[index];
        } else {
            goto fail;
        }
    } else {
    fail:
        printf(unitOrgDataXtxAdrGetErrText, index);
    }
    return value;
}

/* Starts a non-blocking load of every xtxFile entry up to the null name. */
void x1_dataXtxLoad(void) {
    int i;

    for (i = 0; xtxFile[i].name != 0; i++)
        x1_dataFileLoadNB(xtxFile[i].name, x1_dataXtxFileAdrGet(i));
}

extern int x1_dataFileLoad(const char *name, void *dst);

static const char unitOrgDataYamamotoBatdatBinText[32];

void x1_dataBatDatLoad(void) {
    x1_dataFileLoad(unitOrgDataYamamotoBatdatBinText, &x1_batDatBuf);
}

extern unsigned char x1_thinkBuf[0x4000];

void *x1_dataThinkAdrGet(void) {
    return x1_thinkBuf;
}

extern int x1_thinkMapGet(int mapNo);
extern void x1_thinkNoSet(int mappedNo);
static const char *thinkName;
static const char *thinkNameBase;
static const char *thinkNameExt;
static const char unitOrgJpText[8];

/* dataThinkLoad: defined below in this TU. */
void x1_dataThinkLoad(int thinkNo);

/* Load the remapped behavior file (dataThinkLoad) and select its number. */
int x1_dataThinkFileLoad(int thinkNo) {
    int mappedNo;

    mappedNo = x1_thinkMapGet(thinkNo);
    if (mappedNo != -1) {
        x1_dataThinkLoad(mappedNo);
        x1_thinkNoSet(mappedNo);
        return 1;
    }
    return 0;
}

/* Loads the behavior file of the remapped number thinkNo into thinkBuf. */
void x1_dataThinkLoad(int thinkNo) {
    char path[256];
    char num[16];

    strcpy(path, thinkNameBase);
    strcat(path, thinkName);
    sprintf(num, unitOrgJpText, thinkNo);
    strcat(path, num);
    strcat(path, thinkNameExt);
    x1_dataFileLoad(path, x1_thinkBuf);
}

/* dataMapLoad passes the map number it is loading; every map loads into
 * the same area, so the number is ignored. */
void *x1_dataMapLoadAdrGet(int mapNo) {
    (void)mapNo;
    return dataBattleBuffers()->map;
}

typedef struct MapHeader {
    unsigned char unmodeled_00[0x10];
    int cameraOffset; /* +0x10 */
} MapHeader;

void *x1_dataMapCameraAdrGet(int mapNo) {
    MapHeader *map = x1_dataMapLoadAdrGet(mapNo);
    return (unsigned char *)map + map->cameraOffset;
}

static const char *mapNameBase;
static const char *mapName;
static const char *mapNameExt;
static const char unitOrgDataMapLoadErrText[32];

/* Starts a non-blocking load of map mapNo into its fixed buffer; numbers of 100 or more print an error. */
void x1_dataMapLoad(int mapNo) {
    char path[256];
    char num[16];

    if (mapNo < 100) {
        strcpy(path, mapNameBase);
        strcat(path, mapName);
        sprintf(num, unitOrgJpText, mapNo);
        strcat(path, num);
        strcat(path, mapNameExt);
        x1_dataFileLoadNB(path, x1_dataMapLoadAdrGet(mapNo));
        return;
    }
    printf(unitOrgDataMapLoadErrText, mapNo);
}

extern const char x1_unitOrgChaoText[8];
extern const char x1_unitOrgKosmText[8];
extern const char x1_unitOrgShioText[8];
extern const char x1_unitOrgShitText[8];
extern const char x1_unitOrgZiggText[8];
extern const char x1_unitOrgMomoText[8];
extern const char x1_unitOrgJrText[8];
extern const char x1_unitOrgCeciText[8];
extern const char x1_unitOrgCathText[8];
extern const char x1_unitOrgVirgText[8];
extern const char x1_unitOrgVx01Text[8];
extern const char x1_unitOrgVx02Text[8];
extern const char x1_unitOrgVx03Text[8];
extern const char x1_unitOrgVx04Text[8];
extern const char x1_unitOrgVx05Text[8];
extern const char x1_unitOrgVx06Text[8];
extern const char x1_unitOrgAg01Text[8];
extern const char x1_unitOrgAg02Text[8];
extern const char x1_unitOrgAg03Text[8];
extern const char x1_unitOrgAg04Text[8];
extern const char x1_unitOrgAg05Text[8];
extern const char x1_unitOrgUknText[8];
extern const char x1_unitOrgSldText[8];
extern const char x1_unitOrgGuno001Text[16];
extern const char x1_unitOrgGuno002Text[16];
extern const char x1_unitOrgGuno003Text[16];
extern const char x1_unitOrgGuno004Text[16];
extern const char x1_unitOrgGuno005Text[16];
extern const char x1_unitOrgGuno006Text[16];
extern const char x1_unitOrgGuno007Text[16];
extern const char x1_unitOrgGuno008Text[16];
extern const char x1_unitOrgGuno009Text[16];
extern const char x1_unitOrgGuno010Text[16];
extern const char x1_unitOrgGuno011Text[16];
extern const char x1_unitOrgGuno012Text[16];
extern const char x1_unitOrgGuno013Text[16];
extern const char x1_unitOrgGuno014Text[16];
extern const char x1_unitOrgGuno015Text[16];
extern const char x1_unitOrgGuno016Text[16];
extern const char x1_unitOrgGuno017Text[16];
extern const char x1_unitOrgGuno018Text[16];
extern const char x1_unitOrgGuno019Text[16];
extern const char x1_unitOrgGuno020Text[16];
extern const char x1_unitOrgGuno021Text[16];
extern const char x1_unitOrgGuno022Text[16];
extern const char x1_unitOrgGuno023Text[16];
extern const char x1_unitOrgGuno024Text[16];
extern const char x1_unitOrgGuno025Text[16];
extern const char x1_unitOrgGuno114Text[16];
extern const char x1_unitOrgFema001Text[16];
extern const char x1_unitOrgFema002Text[16];
extern const char x1_unitOrgFema003Text[16];
extern const char x1_unitOrgFema004Text[16];
extern const char x1_unitOrgFema005Text[16];
extern const char x1_unitOrgFema006Text[16];
extern const char x1_unitOrgFere001Text[16];
extern const char x1_unitOrgFere002Text[16];
extern const char x1_unitOrgFere003Text[16];
extern const char x1_unitOrgFero001Text[16];
extern const char x1_unitOrgFeso001Text[16];
extern const char x1_unitOrgFeso002Text[16];
extern const char x1_unitOrgFeso003Text[16];
extern const char x1_unitOrgFeso004Text[16];
extern const char x1_unitOrgUtma001Text[16];
extern const char x1_unitOrgUtma002Text[16];
extern const char x1_unitOrgUtma003Text[16];
extern const char x1_unitOrgUtma004Text[16];
extern const char x1_unitOrgUtma005Text[16];
extern const char x1_unitOrgUtma006Text[16];
extern const char x1_unitOrgUtma007Text[16];
extern const char x1_unitOrgUtma008Text[16];
extern const char x1_unitOrgUtma009Text[16];
extern const char x1_unitOrgUtma010Text[16];
extern const char x1_unitOrgUtma011Text[16];
extern const char x1_unitOrgUtma012Text[16];
extern const char x1_unitOrgUtma013Text[16];
extern const char x1_unitOrgUtma014Text[16];
extern const char x1_unitOrgUtre001Text[16];
extern const char x1_unitOrgUtre002Text[16];
extern const char x1_unitOrgUtre003Text[16];
extern const char x1_unitOrgUtre004Text[16];
extern const char x1_unitOrgUtre005Text[16];
extern const char x1_unitOrgUtre006Text[16];
extern const char x1_unitOrgUtro001Text[16];
extern const char x1_unitOrgUtro002Text[16];
extern const char x1_unitOrgUtro003Text[16];
extern const char x1_unitOrgUtro004Text[16];
extern const char x1_unitOrgUtro005Text[16];
extern const char x1_unitOrgUtro006Text[16];
extern const char x1_unitOrgUtro007Text[16];
extern const char x1_unitOrgUtso001Text[16];
extern const char x1_unitOrgUtso002Text[16];
extern const char x1_unitOrgUtso003Text[16];
extern const char x1_unitOrgUtso004Text[16];
extern const char x1_unitOrgUtso005Text[16];
extern const char x1_unitOrgUtso006Text[16];
extern const char x1_unitOrgUtso007Text[16];
extern const char x1_unitOrgBoss001Text[16];
extern const char x1_unitOrgBoss002Text[16];
extern const char x1_unitOrgBoss003Text[16];
extern const char x1_unitOrgBoss004Text[16];
extern const char x1_unitOrgBoss005Text[16];
extern const char x1_unitOrgBoss006Text[16];
extern const char x1_unitOrgBoss007Text[16];
extern const char x1_unitOrgBoss008Text[16];
extern const char x1_unitOrgBoss009Text[16];
extern const char x1_unitOrgBoss010Text[16];
extern const char x1_unitOrgBoss011Text[16];
extern const char x1_unitOrgBoss012Text[16];
extern const char x1_unitOrgBoss013Text[16];
extern const char x1_unitOrgBoss014Text[16];
extern const char x1_unitOrgBoss015Text[16];
extern const char x1_unitOrgBoss016Text[16];
extern const char x1_unitOrgBoss017Text[16];
extern const char x1_unitOrgBoss018Text[16];
extern const char x1_unitOrgBoss019Text[16];
extern const char x1_unitOrgBoss020Text[16];
extern const char x1_unitOrgBoss021Text[16];
extern const char x1_unitOrgBoss022Text[16];
extern const char x1_unitOrgBoss023Text[16];
extern const char x1_unitOrgBoss024Text[16];
extern const char x1_unitOrgBoss025Text[16];
extern const char x1_unitOrgBoss026Text[16];
extern const char x1_unitOrgBoss027Text[16];
extern const char x1_unitOrgBoss028Text[16];
extern const char x1_unitOrgBoss029Text[16];
extern const char x1_unitOrgBoss030Text[16];
extern const char x1_unitOrgBoss031Text[16];
extern const char x1_unitOrgBoss032Text[16];
extern const char x1_unitOrgBoss033Text[16];
extern const char x1_unitOrgSkjJr1Text[8];
extern const char x1_unitOrgSkjJr2Text[8];
extern const char x1_unitOrgSkjMomo1Text[16];
extern const char x1_unitOrgSkjShion1Text[16];
extern const char x1_unitOrgSkjShion2Text[16];
extern const char x1_unitOrgSkjShion3Text[16];
extern const char x1_unitOrgSkjShion4Text[16];
extern const char x1_unitOrgSkjKosmos1Text[16];
extern const char x1_unitOrgChaoSp1Text[16];
extern const char x1_unitOrgChaoSp2Text[16];
extern const char x1_unitOrgChaoSp3Text[16];
extern const char x1_unitOrgChaoSp4Text[16];
extern const char x1_unitOrgChaoSp5Text[16];
extern const char x1_unitOrgChaoSp6Text[16];
extern const char x1_unitOrgChaoSp7Text[16];
extern const char x1_unitOrgChaoSp8Text[16];
extern const char x1_unitOrgKosmSp1Text[16];
extern const char x1_unitOrgKosmSp2Text[16];
extern const char x1_unitOrgKosmSp3Text[16];
extern const char x1_unitOrgKosmSp4Text[16];
extern const char x1_unitOrgKosmSp5Text[16];
extern const char x1_unitOrgKosmSp6Text[16];
extern const char x1_unitOrgKosmSp7Text[16];
extern const char x1_unitOrgShioSp1Text[16];
extern const char x1_unitOrgShioSp2Text[16];
extern const char x1_unitOrgShioSp3Text[16];
extern const char x1_unitOrgShioSp4Text[16];
extern const char x1_unitOrgShioSp5Text[16];
extern const char x1_unitOrgShioSp6Text[16];
extern const char x1_unitOrgShioSp7Text[16];
extern const char x1_unitOrgShioSp8Text[16];
extern const char x1_unitOrgShitSp1Text[16];
extern const char x1_unitOrgShitSp2Text[16];
extern const char x1_unitOrgShitSp3Text[16];
extern const char x1_unitOrgShitSp4Text[16];
extern const char x1_unitOrgShitSp5Text[16];
extern const char x1_unitOrgShitSp6Text[16];
extern const char x1_unitOrgShitSp7Text[16];
extern const char x1_unitOrgShitSp8Text[16];
extern const char x1_unitOrgZiggSp1Text[16];
extern const char x1_unitOrgZiggSp2Text[16];
extern const char x1_unitOrgZiggSp3Text[16];
extern const char x1_unitOrgZiggSp4Text[16];
extern const char x1_unitOrgZiggSp5Text[16];
extern const char x1_unitOrgZiggSp6Text[16];
extern const char x1_unitOrgZiggSp7Text[16];
extern const char x1_unitOrgMomoSp1Text[16];
extern const char x1_unitOrgMomoSp2Text[16];
extern const char x1_unitOrgMomoSp3Text[16];
extern const char x1_unitOrgMomoSp4Text[16];
extern const char x1_unitOrgMomoSp5Text[16];
extern const char x1_unitOrgMomoSp6Text[16];
extern const char x1_unitOrgMomoSp7Text[16];
extern const char x1_unitOrgMomoSp8Text[16];
extern const char x1_unitOrgJrSp1Text[8];
extern const char x1_unitOrgJrSp2Text[8];
extern const char x1_unitOrgJrSp3Text[8];
extern const char x1_unitOrgJrSp4Text[8];
extern const char x1_unitOrgJrSp5Text[8];
extern const char x1_unitOrgJrSp6Text[8];
extern const char x1_unitOrgJrSp7Text[8];
extern const char x1_unitOrgJrSp8Text[8];
extern const char x1_unitOrgKosmWp1Text[16];
extern const char x1_unitOrgKosmWp2Text[16];
extern const char x1_unitOrgKosmWp3Text[16];
extern const char x1_unitOrgKosmWp4Text[16];
extern const char x1_unitOrgKosmWp5Text[16];
extern const char x1_unitOrgKosmWp6Text[16];
extern const char x1_unitOrgZiggWp1Text[16];
extern const char x1_unitOrgZiggWp2Text[16];
extern const char x1_unitOrgZiggWp3Text[16];
extern const char x1_unitOrgZiggWp4Text[16];
extern const char x1_unitOrgSut0Text[8];
extern const char x1_unitOrgAx0Text[8];
extern const char x1_unitOrgBd0Text[8];
extern const char x1_unitOrgBd1Text[8];
extern const char x1_unitOrgBdf0Text[8];
extern const char x1_unitOrgHg0Text[8];
extern const char x1_unitOrgHg1Text[8];
extern const char x1_unitOrgHmr0Text[8];
extern const char x1_unitOrgHmr1Text[8];
extern const char x1_unitOrgHmr2Text[8];
extern const char x1_unitOrgMg0Text[8];
extern const char x1_unitOrgMg1Text[8];
extern const char x1_unitOrgRf0Text[8];
extern const char x1_unitOrgRf1Text[8];
extern const char x1_unitOrgRf2Text[8];
extern const char x1_unitOrgBam0Text[8];
extern const char x1_unitOrgBs0Text[8];
extern const char x1_unitOrgLsr0Text[8];
extern const char x1_unitOrgPbk0Text[8];
extern const char x1_unitOrgFl0Text[8];
extern const char x1_unitOrgGnd0Text[8];
extern const char x1_unitOrgGlg0Text[8];
extern const char x1_unitOrgHb0Text[8];
extern const char x1_unitOrgMsp0Text[8];
extern const char x1_unitOrgMsp2Text[8];
extern const char x1_unitOrgBl0Text[8];
extern const char x1_unitOrgCb0Text[8];
extern const char x1_unitOrgEac0Text[8];
extern const char x1_unitOrgBp0Text[8];
extern const char x1_unitOrgLgc0Text[8];
extern const char x1_unitOrgAmp2Text[8];
extern const char x1_unitOrgShb0Text[8];
extern const char x1_unitOrgFsd0Text[8];
extern const char x1_unitOrgVsd0Text[8];
extern const char x1_unitOrgBbc0Text[8];
extern const char x1_unitOrgEad0Text[8];
extern const char x1_unitOrgEcm1Text[8];
extern const char x1_unitOrgEcm2Text[8];
extern const char x1_unitOrgSmp1Text[8];
extern const char x1_unitOrgWir0Text[8];
extern const char x1_unitOrgSol0Text[8];
extern const char x1_unitOrgDef0Text[8];

#include "data_unit_org_get_data.inc"

void x1_dataVPadModeSet(int mode) {
    padMode = mode;
    padData = 0;
}

/* The port's battle pilot (x1_battle_pilot.h): whether the battle's scripts drive the pad. */
int x1_dataVPadModeGet(void) {
    return padMode;
}

#define VIRTUAL_PAD_BIT_COUNT 14

static unsigned short padConvTbl[14];
/* Maps the low 14 bits of virtualPad to pad bits through padConvTbl and stores the result in padData. */
void x1_dataVPadSet(int virtualPad) {
    unsigned short result = 0;
    int shift = 0;
    const unsigned short *entry = padConvTbl;
    virtualPad &= 0xFFFF;
    /* The loop enters its body before testing the count, as in the original; keep the
     * table pointer advance and 16-bit mask. */
    do {
        if ((virtualPad >> shift) & 1) {
            result |= *entry;
        }
        shift++;
        entry++;
    } while (shift < VIRTUAL_PAD_BIT_COUNT);
    padData = result;
}

/* MAIN's two pad records (2 * 0x68 bytes). */
extern XglPadRecord x1_PadData[2];

/*
 * Returns a direction word of pad 0 selected by padNo: 0 the held directions, 1 the newly
 * pressed ones, 2 the auto-repeated ones. In virtual-pad mode (dataVPadModeSet) the word
 * built by dataVPadSet is returned for any padNo.
 */
int x1_dataPadRead(int padNo) {
    int value = 0;

    if (padMode == 0) {
        switch (padNo) {
        case 0: value = x1_PadData[0].directions; break;
        case 1: value = x1_PadData[0].direction_pressed; break;
        case 2: value = x1_PadData[0].direction_repeated; break;
        }
    } else {
        value = (unsigned short)padData;
    }
    return value;
}

/* The battle's menus take their buttons once per drawn frame from the frame pad: not at the
 * original rate, in virtual-pad mode or while the port's battle pilot plays. */
int x1_dataPadFrameMode(void) {
    return zstep_active() && padMode == 0 && !x1_battle_pilot_enabled();
}

/*
 * The same words for the battle's menus, which handle their buttons once per drawn frame: from
 * the frame pad, whose presses count in the frame they are made in (dataPadRead's pad also
 * carries the presses made between two logic frames into the next one). At the original rate, in
 * virtual-pad mode and while the port's battle pilot plays, the buttons are the logic frame's,
 * on the piece that starts one, and none on the others.
 */
int x1_dataPadReadFrame(int padNo) {
    if (!x1_dataPadFrameMode()) {
        return x1_Step.tick ? x1_dataPadRead(padNo) : 0;
    }
    switch (padNo) {
    case 0: return x1_PadFrame[0].directions;
    case 1: return x1_PadFrame[0].direction_pressed;
    case 2: return x1_PadFrame[0].direction_repeated;
    }
    return 0;
}

char x1_unitOrgDataYamamotoMotText[24] = "data\\yamamoto\\mot\\";

char x1_unitOrgBinText[8] = ".bin";

char x1_unitOrgDataYamamotoMapText[24] = "data\\yamamoto\\map\\";

char x1_unitOrgMapText[8] = "map";

char x1_unitOrgDataYamamotoThinkText[24] = "data\\yamamoto\\think\\";

char x1_unitOrgThinkText[8] = "think";

char x1_unitOrgDataYamamotoStatCurXtxText[32] = "data\\yamamoto\\stat\\cur.xtx";

char x1_unitOrgDataYamamotoStatManuXtxText[32] = "data\\yamamoto\\stat\\manu.xtx";

char x1_unitOrgDataYamamotoStatStatXtxText[32] = "data\\yamamoto\\stat\\stat.xtx";

extern const char x1_unitOrgV6Text[8];
extern const char x1_unitOrgV3Text[8];
extern const char x1_unitOrgA1Text[8];
extern const char x1_unitOrgV4Text[8];
extern const char x1_unitOrgV1Text[8];
extern const char x1_unitOrgV5Text[8];
extern const char x1_unitOrgA3Text[8];
extern const char x1_unitOrgA5Text[8];
extern const char x1_unitOrgUkText[8];
extern const char x1_unitOrgA2Text[8];
extern const char x1_unitOrgA4Text[8];
extern const char x1_unitOrgA6Text[8];
extern const char x1_unitOrgV2Text[8];
extern const char x1_unitOrgDText[8];
extern const char x1_unitOrgLText[8];
extern const char x1_unitOrgRText[8];
extern const char x1_unitOrgDataYamamotoPcText[24];
extern const char x1_unitOrgChaosText[];
extern const char x1_unitOrgKosmosText[];
extern const char x1_unitOrgShionText[];
extern const char x1_unitOrgZiggyText[];
extern const char x1_unitOrgVirgilText[];
extern const char x1_unitOrgSkjJrText[];
extern const char x1_unitOrgDataYamamotoWpnText[24];
extern const char x1_unitOrgChoWingText[];
extern const char x1_unitOrgKosHw01Text[];
extern const char x1_unitOrgKosHw02Text[];
extern const char x1_unitOrgKosHw03Text[];
extern const char x1_unitOrgKosHw04Text[];
extern const char x1_unitOrgKosHw05Text[];
extern const char x1_unitOrgKosHw06Text[];
extern const char x1_unitOrgKosBw01Text[];
extern const char x1_unitOrgKosBw02Text[];
extern const char x1_unitOrgKosBw03Text[];
extern const char x1_unitOrgKosBw04Text[];
extern const char x1_unitOrgMmoRd01Text[];
extern const char x1_unitOrgMmoRd02Text[];
extern const char x1_unitOrgMmoRd03Text[];
extern const char x1_unitOrgMmoRd04Text[];
extern const char x1_unitOrgMmoRd05Text[];
extern const char x1_unitOrgMmoRd06Text[];
extern const char x1_unitOrgMmoRd07Text[];
extern const char x1_unitOrgMmoRd08Text[];
extern const char x1_unitOrgMmoRd09Text[];
extern const char x1_unitOrgMmoRd13Text[];
extern const char x1_unitOrgMmoRd14Text[];
extern const char x1_unitOrgMmoRd15Text[];
extern const char x1_unitOrgMmoRd16Text[];
extern const char x1_unitOrgMmoRd17Text[];
extern const char x1_unitOrgZigSw01Text[];
extern const char x1_unitOrgZigBw01Text[];
extern const char x1_unitOrgZigBw02Text[];
extern const char x1_unitOrgJrGun01Text[];
extern const char x1_unitOrgJrGun02Text[];
extern const char x1_unitOrgJrGun03Text[];
extern const char x1_unitOrgJrGun04Text[];
extern const char x1_unitOrgJrGun05Text[];
extern const char x1_unitOrgJrGun06Text[];
extern const char x1_unitOrgJrGun07Text[];
extern const char x1_unitOrgJrGun08Text[];
extern const char x1_unitOrgSonMboxText[];

static char mdlFileName[256] = "";

static char mdlFileName2[256] = "";

static char motFileName[256] = "";

static const char *agwsName[13] = {x1_unitOrgV1Text, x1_unitOrgV2Text, x1_unitOrgV3Text, x1_unitOrgV4Text, x1_unitOrgV5Text,
                                   x1_unitOrgV6Text, x1_unitOrgA1Text, x1_unitOrgA2Text, x1_unitOrgA3Text, x1_unitOrgA4Text,
                                   x1_unitOrgA5Text, x1_unitOrgA6Text, x1_unitOrgUkText};

static const char *agwsLRName[3] = {x1_unitOrgRText, x1_unitOrgLText, x1_unitOrgDText};

static const int bakpTbl[BASE_TABLE_COUNT] = {0, 0x2ed, 0, 0, 0x305, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

static const char *pcNameBase = x1_unitOrgDataYamamotoPcText;

static PackMdlEntry pcPack_0[15] = {{.charaId = 1, .mdlName = x1_unitOrgChaosText},
                                    {.charaId = 2, .mdlName = x1_unitOrgKosmosText},
                                    {.charaId = 3, .mdlName = x1_unitOrgShionText},
                                    {.charaId = 5, .mdlName = x1_unitOrgZiggyText},
                                    {.charaId = 6, .mdlName = x1_unitOrgMomoText},
                                    {.charaId = 7, .mdlName = x1_unitOrgJrText},
                                    {.charaId = 10, .mdlName = x1_unitOrgVirgilText},
                                    {.charaId = 187, .mdlName = x1_unitOrgSkjJrText},
                                    {.charaId = 188, .mdlName = x1_unitOrgSkjJrText},
                                    {.charaId = 189, .mdlName = x1_unitOrgSkjMomo1Text},
                                    {.charaId = 190, .mdlName = x1_unitOrgSkjShion1Text},
                                    {.charaId = 191, .mdlName = x1_unitOrgSkjShion2Text},
                                    {.charaId = 192, .mdlName = x1_unitOrgSkjShion3Text},
                                    {.charaId = 194, .mdlName = x1_unitOrgSkjKosmos1Text},
                                    {.charaId = 0, .mdlName = 0}};

static const char *wpnNameBase = x1_unitOrgDataYamamotoWpnText;

static PcPackEntry pcPack_1[38] = {
    {.weaponId = 11, .name = x1_unitOrgChoWingText}, {.weaponId = 12, .name = x1_unitOrgKosHw01Text},
    {.weaponId = 13, .name = x1_unitOrgKosHw02Text}, {.weaponId = 14, .name = x1_unitOrgKosHw03Text},
    {.weaponId = 15, .name = x1_unitOrgKosHw04Text}, {.weaponId = 16, .name = x1_unitOrgKosHw05Text},
    {.weaponId = 17, .name = x1_unitOrgKosHw06Text}, {.weaponId = 18, .name = x1_unitOrgKosBw01Text},
    {.weaponId = 19, .name = x1_unitOrgKosBw02Text}, {.weaponId = 20, .name = x1_unitOrgKosBw03Text},
    {.weaponId = 21, .name = x1_unitOrgKosBw04Text}, {.weaponId = 24, .name = x1_unitOrgMmoRd01Text},
    {.weaponId = 25, .name = x1_unitOrgMmoRd02Text}, {.weaponId = 26, .name = x1_unitOrgMmoRd03Text},
    {.weaponId = 27, .name = x1_unitOrgMmoRd04Text}, {.weaponId = 28, .name = x1_unitOrgMmoRd05Text},
    {.weaponId = 29, .name = x1_unitOrgMmoRd06Text}, {.weaponId = 30, .name = x1_unitOrgMmoRd07Text},
    {.weaponId = 31, .name = x1_unitOrgMmoRd08Text}, {.weaponId = 32, .name = x1_unitOrgMmoRd09Text},
    {.weaponId = 36, .name = x1_unitOrgMmoRd13Text}, {.weaponId = 37, .name = x1_unitOrgMmoRd14Text},
    {.weaponId = 38, .name = x1_unitOrgMmoRd15Text}, {.weaponId = 39, .name = x1_unitOrgMmoRd16Text},
    {.weaponId = 40, .name = x1_unitOrgMmoRd17Text}, {.weaponId = 41, .name = x1_unitOrgZigSw01Text},
    {.weaponId = 42, .name = x1_unitOrgZigBw01Text}, {.weaponId = 43, .name = x1_unitOrgZigBw02Text},
    {.weaponId = 46, .name = x1_unitOrgJrGun01Text}, {.weaponId = 47, .name = x1_unitOrgJrGun02Text},
    {.weaponId = 48, .name = x1_unitOrgJrGun03Text}, {.weaponId = 49, .name = x1_unitOrgJrGun04Text},
    {.weaponId = 50, .name = x1_unitOrgJrGun05Text}, {.weaponId = 51, .name = x1_unitOrgJrGun06Text},
    {.weaponId = 52, .name = x1_unitOrgJrGun07Text}, {.weaponId = 53, .name = x1_unitOrgJrGun08Text},
    {.weaponId = 69, .name = x1_unitOrgSonMboxText}, {.weaponId = 0, .name = 0}};

WepSpEntry x1_wepSpTbl[16] = {{.tecId = 48, .weaponId = 11, .unk8 = 27}, {.tecId = 53, .weaponId = 13, .unk8 = 0},
                           {.tecId = 54, .weaponId = 14, .unk8 = 0},  {.tecId = 55, .weaponId = 15, .unk8 = 0},
                           {.tecId = 58, .weaponId = 16, .unk8 = 0},  {.tecId = 59, .weaponId = 17, .unk8 = 32},
                           {.tecId = 83, .weaponId = 36, .unk8 = 32}, {.tecId = 84, .weaponId = 37, .unk8 = 32},
                           {.tecId = 86, .weaponId = 38, .unk8 = 32}, {.tecId = 87, .weaponId = 37, .unk8 = 32},
                           {.tecId = 88, .weaponId = 39, .unk8 = 32}, {.tecId = 90, .weaponId = 40, .unk8 = 32},
                           {.tecId = 92, .weaponId = 51, .unk8 = 32}, {.tecId = 95, .weaponId = 51, .unk8 = 32},
                           {.tecId = 97, .weaponId = 52, .unk8 = 32}, {.tecId = 0, .weaponId = 0, .unk8 = 0}};

static unsigned short padConvTbl[14] = {4096, 16384, 32768, 8192, 16, 64, 128, 32, 4, 1, 8, 2, 2048, 256};

const char x1_unitOrgDef0Text[8] = "def0";

const char x1_unitOrgSol0Text[8] = "sol0";

const char x1_unitOrgWir0Text[8] = "wir0";

const char x1_unitOrgSmp1Text[8] = "smp1";

const char x1_unitOrgEcm2Text[8] = "ecm2";

const char x1_unitOrgEcm1Text[8] = "ecm1";

const char x1_unitOrgEad0Text[8] = "ead0";

const char x1_unitOrgBbc0Text[8] = "bbc0";

const char x1_unitOrgVsd0Text[8] = "vsd0";

const char x1_unitOrgFsd0Text[8] = "fsd0";

const char x1_unitOrgShb0Text[8] = "shb0";

const char x1_unitOrgAmp2Text[8] = "amp2";

const char x1_unitOrgLgc0Text[8] = "lgc0";

const char x1_unitOrgBp0Text[8] = "bp0";

const char x1_unitOrgEac0Text[8] = "eac0";

const char x1_unitOrgCb0Text[8] = "cb0";

const char x1_unitOrgBl0Text[8] = "bl0";

const char x1_unitOrgMsp2Text[8] = "msp2";

const char x1_unitOrgMsp0Text[8] = "msp0";

const char x1_unitOrgHb0Text[8] = "hb0";

const char x1_unitOrgGlg0Text[8] = "glg0";

const char x1_unitOrgGnd0Text[8] = "gnd0";

const char x1_unitOrgFl0Text[8] = "fl0";

const char x1_unitOrgPbk0Text[8] = "pbk0";

const char x1_unitOrgLsr0Text[8] = "lsr0";

const char x1_unitOrgBs0Text[8] = "bs0";

const char x1_unitOrgBam0Text[8] = "bam0";

const char x1_unitOrgRf2Text[8] = "rf2";

const char x1_unitOrgRf1Text[8] = "rf1";

const char x1_unitOrgRf0Text[8] = "rf0";

const char x1_unitOrgMg1Text[8] = "mg1";

const char x1_unitOrgMg0Text[8] = "mg0";

const char x1_unitOrgHmr2Text[8] = "hmr2";

const char x1_unitOrgHmr1Text[8] = "hmr1";

const char x1_unitOrgHmr0Text[8] = "hmr0";

const char x1_unitOrgHg1Text[8] = "hg1";

const char x1_unitOrgHg0Text[8] = "hg0";

const char x1_unitOrgBdf0Text[8] = "bdf0";

const char x1_unitOrgBd1Text[8] = "bd1";

const char x1_unitOrgBd0Text[8] = "bd0";

const char x1_unitOrgAx0Text[8] = "ax0";

const char x1_unitOrgSut0Text[8] = "sut0";

const char x1_unitOrgZiggWp4Text[16] = "zigg_wp4";

const char x1_unitOrgZiggWp3Text[16] = "zigg_wp3";

const char x1_unitOrgZiggWp2Text[16] = "zigg_wp2";

const char x1_unitOrgZiggWp1Text[16] = "zigg_wp1";

const char x1_unitOrgKosmWp6Text[16] = "kosm_wp6";

const char x1_unitOrgKosmWp5Text[16] = "kosm_wp5";

const char x1_unitOrgKosmWp4Text[16] = "kosm_wp4";

const char x1_unitOrgKosmWp3Text[16] = "kosm_wp3";

const char x1_unitOrgKosmWp2Text[16] = "kosm_wp2";

const char x1_unitOrgKosmWp1Text[16] = "kosm_wp1";

const char x1_unitOrgJrSp8Text[8] = "jr_sp8";

const char x1_unitOrgJrSp7Text[8] = "jr_sp7";

const char x1_unitOrgJrSp6Text[8] = "jr_sp6";

const char x1_unitOrgJrSp5Text[8] = "jr_sp5";

const char x1_unitOrgJrSp4Text[8] = "jr_sp4";

const char x1_unitOrgJrSp3Text[8] = "jr_sp3";

const char x1_unitOrgJrSp2Text[8] = "jr_sp2";

const char x1_unitOrgJrSp1Text[8] = "jr_sp1";

const char x1_unitOrgMomoSp8Text[16] = "momo_sp8";

const char x1_unitOrgMomoSp7Text[16] = "momo_sp7";

const char x1_unitOrgMomoSp6Text[16] = "momo_sp6";

const char x1_unitOrgMomoSp5Text[16] = "momo_sp5";

const char x1_unitOrgMomoSp4Text[16] = "momo_sp4";

const char x1_unitOrgMomoSp3Text[16] = "momo_sp3";

const char x1_unitOrgMomoSp2Text[16] = "momo_sp2";

const char x1_unitOrgMomoSp1Text[16] = "momo_sp1";

const char x1_unitOrgZiggSp7Text[16] = "zigg_sp7";

const char x1_unitOrgZiggSp6Text[16] = "zigg_sp6";

const char x1_unitOrgZiggSp5Text[16] = "zigg_sp5";

const char x1_unitOrgZiggSp4Text[16] = "zigg_sp4";

const char x1_unitOrgZiggSp3Text[16] = "zigg_sp3";

const char x1_unitOrgZiggSp2Text[16] = "zigg_sp2";

const char x1_unitOrgZiggSp1Text[16] = "zigg_sp1";

const char x1_unitOrgShitSp8Text[16] = "shit_sp8";

const char x1_unitOrgShitSp7Text[16] = "shit_sp7";

const char x1_unitOrgShitSp6Text[16] = "shit_sp6";

const char x1_unitOrgShitSp5Text[16] = "shit_sp5";

const char x1_unitOrgShitSp4Text[16] = "shit_sp4";

const char x1_unitOrgShitSp3Text[16] = "shit_sp3";

const char x1_unitOrgShitSp2Text[16] = "shit_sp2";

const char x1_unitOrgShitSp1Text[16] = "shit_sp1";

const char x1_unitOrgShioSp8Text[16] = "shio_sp8";

const char x1_unitOrgShioSp7Text[16] = "shio_sp7";

const char x1_unitOrgShioSp6Text[16] = "shio_sp6";

const char x1_unitOrgShioSp5Text[16] = "shio_sp5";

const char x1_unitOrgShioSp4Text[16] = "shio_sp4";

const char x1_unitOrgShioSp3Text[16] = "shio_sp3";

const char x1_unitOrgShioSp2Text[16] = "shio_sp2";

const char x1_unitOrgShioSp1Text[16] = "shio_sp1";

const char x1_unitOrgKosmSp7Text[16] = "kosm_sp7";

const char x1_unitOrgKosmSp6Text[16] = "kosm_sp6";

const char x1_unitOrgKosmSp5Text[16] = "kosm_sp5";

const char x1_unitOrgKosmSp4Text[16] = "kosm_sp4";

const char x1_unitOrgKosmSp3Text[16] = "kosm_sp3";

const char x1_unitOrgKosmSp2Text[16] = "kosm_sp2";

const char x1_unitOrgKosmSp1Text[16] = "kosm_sp1";

const char x1_unitOrgChaoSp8Text[16] = "chao_sp8";

const char x1_unitOrgChaoSp7Text[16] = "chao_sp7";

const char x1_unitOrgChaoSp6Text[16] = "chao_sp6";

const char x1_unitOrgChaoSp5Text[16] = "chao_sp5";

const char x1_unitOrgChaoSp4Text[16] = "chao_sp4";

const char x1_unitOrgChaoSp3Text[16] = "chao_sp3";

const char x1_unitOrgChaoSp2Text[16] = "chao_sp2";

const char x1_unitOrgChaoSp1Text[16] = "chao_sp1";

const char x1_unitOrgSkjKosmos1Text[16] = "skj_kosmos1";

const char x1_unitOrgSkjShion4Text[16] = "skj_shion4";

const char x1_unitOrgSkjShion3Text[16] = "skj_shion3";

const char x1_unitOrgSkjShion2Text[16] = "skj_shion2";

const char x1_unitOrgSkjShion1Text[16] = "skj_shion1";

const char x1_unitOrgSkjMomo1Text[16] = "skj_momo1";

const char x1_unitOrgSkjJr2Text[8] = "skj_jr2";

const char x1_unitOrgSkjJr1Text[8] = "skj_jr1";

const char x1_unitOrgBoss033Text[16] = "boss_033";

const char x1_unitOrgBoss032Text[16] = "boss_032";

const char x1_unitOrgBoss031Text[16] = "boss_031";

const char x1_unitOrgBoss030Text[16] = "boss_030";

const char x1_unitOrgBoss029Text[16] = "boss_029";

const char x1_unitOrgBoss028Text[16] = "boss_028";

const char x1_unitOrgBoss027Text[16] = "boss_027";

const char x1_unitOrgBoss026Text[16] = "boss_026";

const char x1_unitOrgBoss025Text[16] = "boss_025";

const char x1_unitOrgBoss024Text[16] = "boss_024";

const char x1_unitOrgBoss023Text[16] = "boss_023";

const char x1_unitOrgBoss022Text[16] = "boss_022";

const char x1_unitOrgBoss021Text[16] = "boss_021";

const char x1_unitOrgBoss020Text[16] = "boss_020";

const char x1_unitOrgBoss019Text[16] = "boss_019";

const char x1_unitOrgBoss018Text[16] = "boss_018";

const char x1_unitOrgBoss017Text[16] = "boss_017";

const char x1_unitOrgBoss016Text[16] = "boss_016";

const char x1_unitOrgBoss015Text[16] = "boss_015";

const char x1_unitOrgBoss014Text[16] = "boss_014";

const char x1_unitOrgBoss013Text[16] = "boss_013";

const char x1_unitOrgBoss012Text[16] = "boss_012";

const char x1_unitOrgBoss011Text[16] = "boss_011";

const char x1_unitOrgBoss010Text[16] = "boss_010";

const char x1_unitOrgBoss009Text[16] = "boss_009";

const char x1_unitOrgBoss008Text[16] = "boss_008";

const char x1_unitOrgBoss007Text[16] = "boss_007";

const char x1_unitOrgBoss006Text[16] = "boss_006";

const char x1_unitOrgBoss005Text[16] = "boss_005";

const char x1_unitOrgBoss004Text[16] = "boss_004";

const char x1_unitOrgBoss003Text[16] = "boss_003";

const char x1_unitOrgBoss002Text[16] = "boss_002";

const char x1_unitOrgBoss001Text[16] = "boss_001";

const char x1_unitOrgUtso007Text[16] = "utso_007";

const char x1_unitOrgUtso006Text[16] = "utso_006";

const char x1_unitOrgUtso005Text[16] = "utso_005";

const char x1_unitOrgUtso004Text[16] = "utso_004";

const char x1_unitOrgUtso003Text[16] = "utso_003";

const char x1_unitOrgUtso002Text[16] = "utso_002";

const char x1_unitOrgUtso001Text[16] = "utso_001";

const char x1_unitOrgUtro007Text[16] = "utro_007";

const char x1_unitOrgUtro006Text[16] = "utro_006";

const char x1_unitOrgUtro005Text[16] = "utro_005";

const char x1_unitOrgUtro004Text[16] = "utro_004";

const char x1_unitOrgUtro003Text[16] = "utro_003";

const char x1_unitOrgUtro002Text[16] = "utro_002";

const char x1_unitOrgUtro001Text[16] = "utro_001";

const char x1_unitOrgUtre006Text[16] = "utre_006";

const char x1_unitOrgUtre005Text[16] = "utre_005";

const char x1_unitOrgUtre004Text[16] = "utre_004";

const char x1_unitOrgUtre003Text[16] = "utre_003";

const char x1_unitOrgUtre002Text[16] = "utre_002";

const char x1_unitOrgUtre001Text[16] = "utre_001";

const char x1_unitOrgUtma014Text[16] = "utma_014";

const char x1_unitOrgUtma013Text[16] = "utma_013";

const char x1_unitOrgUtma012Text[16] = "utma_012";

const char x1_unitOrgUtma011Text[16] = "utma_011";

const char x1_unitOrgUtma010Text[16] = "utma_010";

const char x1_unitOrgUtma009Text[16] = "utma_009";

const char x1_unitOrgUtma008Text[16] = "utma_008";

const char x1_unitOrgUtma007Text[16] = "utma_007";

const char x1_unitOrgUtma006Text[16] = "utma_006";

const char x1_unitOrgUtma005Text[16] = "utma_005";

const char x1_unitOrgUtma004Text[16] = "utma_004";

const char x1_unitOrgUtma003Text[16] = "utma_003";

const char x1_unitOrgUtma002Text[16] = "utma_002";

const char x1_unitOrgUtma001Text[16] = "utma_001";

const char x1_unitOrgFeso004Text[16] = "feso_004";

const char x1_unitOrgFeso003Text[16] = "feso_003";

const char x1_unitOrgFeso002Text[16] = "feso_002";

const char x1_unitOrgFeso001Text[16] = "feso_001";

const char x1_unitOrgFero001Text[16] = "fero_001";

const char x1_unitOrgFere003Text[16] = "fere_003";

const char x1_unitOrgFere002Text[16] = "fere_002";

const char x1_unitOrgFere001Text[16] = "fere_001";

const char x1_unitOrgFema006Text[16] = "fema_006";

const char x1_unitOrgFema005Text[16] = "fema_005";

const char x1_unitOrgFema004Text[16] = "fema_004";

const char x1_unitOrgFema003Text[16] = "fema_003";

const char x1_unitOrgFema002Text[16] = "fema_002";

const char x1_unitOrgFema001Text[16] = "fema_001";

const char x1_unitOrgGuno114Text[16] = "guno_114";

const char x1_unitOrgGuno025Text[16] = "guno_025";

const char x1_unitOrgGuno024Text[16] = "guno_024";

const char x1_unitOrgGuno023Text[16] = "guno_023";

const char x1_unitOrgGuno022Text[16] = "guno_022";

const char x1_unitOrgGuno021Text[16] = "guno_021";

const char x1_unitOrgGuno020Text[16] = "guno_020";

const char x1_unitOrgGuno019Text[16] = "guno_019";

const char x1_unitOrgGuno018Text[16] = "guno_018";

const char x1_unitOrgGuno017Text[16] = "guno_017";

const char x1_unitOrgGuno016Text[16] = "guno_016";

const char x1_unitOrgGuno015Text[16] = "guno_015";

const char x1_unitOrgGuno014Text[16] = "guno_014";

const char x1_unitOrgGuno013Text[16] = "guno_013";

const char x1_unitOrgGuno012Text[16] = "guno_012";

const char x1_unitOrgGuno011Text[16] = "guno_011";

const char x1_unitOrgGuno010Text[16] = "guno_010";

const char x1_unitOrgGuno009Text[16] = "guno_009";

const char x1_unitOrgGuno008Text[16] = "guno_008";

const char x1_unitOrgGuno007Text[16] = "guno_007";

const char x1_unitOrgGuno006Text[16] = "guno_006";

const char x1_unitOrgGuno005Text[16] = "guno_005";

const char x1_unitOrgGuno004Text[16] = "guno_004";

const char x1_unitOrgGuno003Text[16] = "guno_003";

const char x1_unitOrgGuno002Text[16] = "guno_002";

const char x1_unitOrgGuno001Text[16] = "guno_001";

const char x1_unitOrgSldText[8] = "sld";

const char x1_unitOrgUknText[8] = "ukn";

const char x1_unitOrgAg05Text[8] = "ag05";

const char x1_unitOrgAg04Text[8] = "ag04";

const char x1_unitOrgAg03Text[8] = "ag03";

const char x1_unitOrgAg02Text[8] = "ag02";

const char x1_unitOrgAg01Text[8] = "ag01";

const char x1_unitOrgVx06Text[8] = "vx06";

const char x1_unitOrgVx05Text[8] = "vx05";

const char x1_unitOrgVx04Text[8] = "vx04";

const char x1_unitOrgVx03Text[8] = "vx03";

const char x1_unitOrgVx02Text[8] = "vx02";

const char x1_unitOrgVx01Text[8] = "vx01";

const char x1_unitOrgVirgText[8] = "virg";

const char x1_unitOrgCathText[8] = "cath";

const char x1_unitOrgCeciText[8] = "ceci";

const char x1_unitOrgJrText[8] = "jr";

const char x1_unitOrgMomoText[8] = "momo";

const char x1_unitOrgZiggText[8] = "zigg";

const char x1_unitOrgShitText[8] = "shit";

const char x1_unitOrgShioText[8] = "shio";

const char x1_unitOrgKosmText[8] = "kosm";

const char x1_unitOrgChaoText[8] = "chao";

const char x1_unitOrgUkText[8] = "uk_";

const char x1_unitOrgA6Text[8] = "a6_";

const char x1_unitOrgA5Text[8] = "a5_";

const char x1_unitOrgA4Text[8] = "a4_";

const char x1_unitOrgA3Text[8] = "a3_";

const char x1_unitOrgA2Text[8] = "a2_";

const char x1_unitOrgA1Text[8] = "a1_";

const char x1_unitOrgV6Text[8] = "v6_";

const char x1_unitOrgV5Text[8] = "v5_";

const char x1_unitOrgV4Text[8] = "v4_";

const char x1_unitOrgV3Text[8] = "v3_";

const char x1_unitOrgV2Text[8] = "v2_";

const char x1_unitOrgV1Text[8] = "v1_";

const char x1_unitOrgDText[8] = "d";

const char x1_unitOrgLText[8] = "l";

const char x1_unitOrgRText[8] = "r";

const char x1_unitOrgDataPlChaGetErrText[32] = "** dataPlChaGet: err %d\n";

const char x1_unitOrgDataEtherLearnSetErrText[32] = "** dataEtherLearnSet: err %d\n";

const char x1_unitOrgDataEtherLearnGetErrText[32] = "** dataEtherLearnGet: err %d\n";

const char x1_unitOrgDataSkillLearnSetErrText[32] = "** dataSkillLearnSet: err %d\n";

const char x1_unitOrgDataSkillLearnGetErrText[32] = "** dataSkillLearnGet: err %d\n";

const char x1_unitOrgDataUnitInitSetErrText[32] = "** dataUnitInitSet: err %d\n";

const char x1_unitOrgDataUnitInitSetErrPLText[32] = "** dataUnitInitSet: err PL\n";

const char x1_unitOrgDataUnitInitSetErrENText[32] = "** dataUnitInitSet: err EN\n";

const char x1_unitOrgDataUnitInitSetErrSKJText[32] = "** dataUnitInitSet: err SKJ\n";

const char x1_unitOrgDataTecGetErrText[24] = "** dataTecGet: err %d\n";

const char x1_unitOrgDataWpnGetErrText[24] = "** dataWpnGet: err %d\n";

const char x1_unitOrgDataAttGetErrText[24] = "** dataAttGet: err %d\n";

const char x1_unitOrgDataEthGetErrText[24] = "** dataEthGet: err %d\n";

const char x1_unitOrgDataItmGetErrText[24] = "** dataItmGet: err %d\n";

const char x1_unitOrgDataAccGetErrText[24] = "** dataAccGet: err %d\n";

const char x1_unitOrgDataFrmGetErrText[24] = "** dataFrmGet: err %d\n";

const char x1_unitOrgDataEngGetErrText[24] = "** dataEngGet: err %d\n";

const char x1_unitOrgDataSklGetErrText[24] = "** dataSklGet: err %d\n";

const char x1_unitOrgDataGainGetErrText[24] = "** dataGainGet: err %d\n";

const char x1_unitOrgReadErrText[24] = "** read: err %s\n";

const char x1_unitOrgReadText[24] = "** read: %s / %d\n";

const char x1_unitOrgNBreadErrText2[24] = "** NBread: err %s\n";

const char x1_unitOrgNBreadText[32] = "** NBread: (%d) %s = %X\n";

const char x1_unitOrgDataFileInfoInitChgErrText[32] = "** dataFileInfoInitChg: err\n";

const char x1_unitOrgSrcText[24] = "** src %X,%X,%X %d\n";

const char x1_unitOrgDstText[24] = "** dst %X,%X,%X\n";

const char x1_unitOrgEnemyMdlFoundText[24] = "** enemy Mdl found %d\n";

const char x1_unitOrgDataLeaderReloadText[24] = "dataLeaderReload\n";

const char x1_unitOrgDataYamamotoPcText[24] = "data\\yamamoto\\pc\\";

const char x1_unitOrgSkjJrText[8] = "skj_jr";

const char x1_unitOrgVirgilText[8] = "virgil";

const char x1_unitOrgZiggyText[8] = "ziggy";

const char x1_unitOrgShionText[8] = "shion";

const char x1_unitOrgKosmosText[8] = "kosmos";

const char x1_unitOrgChaosText[8] = "chaos";

const char x1_unitOrgShionmText[8] = "shionm";

const char x1_unitOrgMomomText[8] = "momom";

const char x1_unitOrgChaosmText[8] = "chaosm";

const char x1_unitOrgJrmText[8] = "jrm";

const char x1_unitOrgKosmos1Text[8] = "kosmos1";

const char x1_unitOrgMomoaText[8] = "momoa";

const char x1_unitOrgMomobText[8] = "momob";

const char x1_unitOrgDataYamamotoWpnText[24] = "data\\yamamoto\\wpn\\";

const char x1_unitOrgSonMboxText[16] = "son_mbox";

const char x1_unitOrgJrGun08Text[16] = "jr_gun08";

const char x1_unitOrgJrGun07Text[16] = "jr_gun07";

const char x1_unitOrgJrGun06Text[16] = "jr_gun06";

const char x1_unitOrgJrGun05Text[16] = "jr_gun05";

const char x1_unitOrgJrGun04Text[16] = "jr_gun04";

const char x1_unitOrgJrGun03Text[16] = "jr_gun03";

const char x1_unitOrgJrGun02Text[16] = "jr_gun02";

const char x1_unitOrgJrGun01Text[16] = "jr_gun01";

const char x1_unitOrgZigBw02Text[16] = "zig_bw02";

const char x1_unitOrgZigBw01Text[16] = "zig_bw01";

const char x1_unitOrgZigSw01Text[16] = "zig_sw01";

const char x1_unitOrgMmoRd17Text[16] = "mmo_rd17";

const char x1_unitOrgMmoRd16Text[16] = "mmo_rd16";

const char x1_unitOrgMmoRd15Text[16] = "mmo_rd15";

const char x1_unitOrgMmoRd14Text[16] = "mmo_rd14";

const char x1_unitOrgMmoRd13Text[16] = "mmo_rd13";

const char x1_unitOrgMmoRd09Text[16] = "mmo_rd09";

const char x1_unitOrgMmoRd08Text[16] = "mmo_rd08";

const char x1_unitOrgMmoRd07Text[16] = "mmo_rd07";

const char x1_unitOrgMmoRd06Text[16] = "mmo_rd06";

const char x1_unitOrgMmoRd05Text[16] = "mmo_rd05";

const char x1_unitOrgMmoRd04Text[16] = "mmo_rd04";

const char x1_unitOrgMmoRd03Text[16] = "mmo_rd03";

const char x1_unitOrgMmoRd02Text[16] = "mmo_rd02";

const char x1_unitOrgMmoRd01Text[16] = "mmo_rd01";

const char x1_unitOrgKosBw04Text[16] = "kos_bw04";

const char x1_unitOrgKosBw03Text[16] = "kos_bw03";

const char x1_unitOrgKosBw02Text[16] = "kos_bw02";

const char x1_unitOrgKosBw01Text[16] = "kos_bw01";

const char x1_unitOrgKosHw06Text[16] = "kos_hw06";

const char x1_unitOrgKosHw05Text[16] = "kos_hw05";

const char x1_unitOrgKosHw04Text[16] = "kos_hw04";

const char x1_unitOrgKosHw03Text[16] = "kos_hw03";

const char x1_unitOrgKosHw02Text[16] = "kos_hw02";

const char x1_unitOrgKosHw01Text[16] = "kos_hw01";

const char x1_unitOrgChoWingText[16] = "cho_wing";

const char x1_unitOrgDataUnitFileLoadMdlLeaderText[40] = "** dataUnitFileLoadMdl: Leader %d\n";

const char x1_unitOrgLexText[8] = ".lex";

const char x1_unitOrgXtxText[8] = ".xtx";

const char x1_unitOrgJntText[8] = ".jnt";

const char x1_unitOrgDataUnitFileLoadMdlHitText[40] = "** dataUnitFileLoadMdl: hit %d / %X\n";

const char x1_unitOrgMDLReadSizeText[24] = "** MDL read Size = %d\n";

const char x1_unitOrgDataUnitFileLoadFaceMdlHitText[48] = "** dataUnitFileLoadFaceMdl: hit %d / %X\n";

const char x1_unitOrgFPKDataNothingText[24] = "** FPK data nothing!\n";

const char x1_unitOrgDataUnitFileLoadMotHitText[40] = "** dataUnitFileLoadMot: hit %d / %X\n";

const char x1_unitOrgMOTReadSizeText[32] = "** MOT read Size = %d %d\n";

const char x1_unitOrgDataUnitFileLoadWepHitText[40] = "** dataUnitFileLoadWep: hit %d / %X\n";

const char x1_unitOrgWEPReadSizeText[24] = "** WEP read Size = %d\n";

const char x1_unitOrgWpnActotText[24] = "** wpnActot=%X %d\n";

const char x1_unitOrgDataUnitFileLoad2Text[32] = "** dataUnitFileLoad2 %X\n";

const char x1_unitOrgDataUnitFileLoad2SubMdlPackText[40] = "** dataUnitFileLoad2Sub: Mdl Pack\n";

const char x1_unitOrgDataUnitFileLoad2SubWpnPackText[40] = "** dataUnitFileLoad2Sub: Wpn Pack\n";

const char x1_unitOrgMTDIdFrameText[32] = "** MTD id=%d frame=%d **\n";

/* For the achievements (port/x1_achievements.c): the records of the party (0) and of the enemies (1),
 * how many there are and how far apart they lie here. */
const void *x1_achUnitRecords(int enemies, int *count, unsigned int *stride) {
    *count = enemies ? 5 : 7;
    *stride = sizeof(BattleUnitSlot);
    return enemies ? enemyData : playerData;
}
