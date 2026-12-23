/*
 * OV01 original TU 2: 0x00a00d60..0x00a07770 (119 functions)
 */
#include "common.h"
#include "shared.h"
#include "unit_cmd.h"
#include "ov01/battle_init.h"
#include "engine/zgs_console_float.h"
#include "x1_run_report.h"
#include "x1_cheats.h"
#include "x1_original_defect.h"
#include "zohar/zlog.h"
#include "main/xgl_thread.h"

static BattleUnit *unitTbl[8];
static int unitPlNum;
static int unitEnNum;

/*
 * The units unitCreate made in the current battle, with a word the original
 * kept in its work record's targetUnit pointer. A unit's reference is
 * its index here plus one; the records are kept until the next unitInit, so
 * that a reference to a removed unit still names it, as the original's task
 * address did.
 *
 * A unit is a task of the battle's object pool (objEntry), and a task slot
 * that is used again keeps its address, so a battle has at most one record
 * per slot of the pool: the table holds them all and is never full. A slot
 * used again for a new unit gives the same reference, as the original's task
 * address did.
 */
typedef struct UnitSideRecord {
    BattleUnit *unit;
    /* unitCmdMovePosNorm keeps its command's argument here between steps 0
     * and 2; the original parked it in the work actor's targetUnit word. */
    int parkedArgument;
} UnitSideRecord;

/* At least the 50 task slots of the pool (OBJ_TASK_CAPACITY of obj.h). */
#define UNIT_SIDE_RECORD_COUNT 64

static UnitSideRecord unitSide[UNIT_SIDE_RECORD_COUNT];
static int unitSideCount;

void x1_unitInit(void) {
    memset(&unitTbl, 0, sizeof(unitTbl));
    unitPlNum = 0;
    unitEnNum = 0;
    memset(unitSide, 0, sizeof(unitSide));
    unitSideCount = 0;
}

/* The side record of unit, made on first use. Returns 0 only for a null unit
 * or for an address that is not a task of the pool, which no caller passes. */
static UnitSideRecord *unitSideGet(BattleUnit *unit) {
    int i;

    if (unit == 0) {
        return 0;
    }
    for (i = 0; i < unitSideCount; i++) {
        if (unitSide[i].unit == unit) {
            return &unitSide[i];
        }
    }
    if (unitSideCount >= UNIT_SIDE_RECORD_COUNT) {
        printf("** unitSideGet: over\n");
        return 0;
    }
    unitSide[unitSideCount].unit = unit;
    unitSide[unitSideCount].parkedArgument = 0;
    return &unitSide[unitSideCount++];
}

int x1_unitRefGet(BattleUnit *unit) {
    UnitSideRecord *side = unitSideGet(unit);

    return side != 0 ? (int)(side - unitSide) + 1 : 0;
}

BattleUnit *x1_unitRefUnit(int ref) {
    if (ref <= 0 || ref > unitSideCount) {
        return 0;
    }
    return unitSide[ref - 1].unit;
}

/*
 * Returns the number of slots for side (0 players, 1 enemies, anything else
 * all 8) and points *table at the side's first slot.
 */
int x1_unitTblGet(int side, BattleUnit ***table) {
    if (side == 0) {
        *table = unitTbl;
        return 3;
    }
    if (side == 1) {
        *table = &unitTbl[3];
        return 5;
    }
    *table = unitTbl;
    return 8;
}

/*
 * Stores unit in the first free slot of its side (0 players, 1 enemies) and
 * returns 1, or returns 0 when no slot is free or the side is invalid.
 *
 * The side's first slot is its own local, copied into the loop index where
 * the two side paths meet; starting the loop index itself in each branch
 * keeps the copy out of the loop.
 */
int x1_unitTblSet(int side, BattleUnit *unit) {
    int first;
    int end;
    int i;

    if (side == 0) {
        first = 0;
        end = 3;
    } else if (side == 1) {
        first = 3;
        end = 8;
    } else {
        return 0;
    }
    for (i = first; i < end; i++) {
        if (unitTbl[i] == 0) {
            unitTbl[i] = unit;
            if (i < 3) {
                unitPlNum++;
            } else {
                unitEnNum++;
            }
            return 1;
        }
    }
    return 0;
}

/* Clears the slot holding unit and updates the side count. Returns 1 when found. */
int x1_unitTblRemove(BattleUnit *unit) {
    BattleUnit **units = unitTbl;
    int i;

    for (i = 0; i < 8; i++) {
        if (units[i] == unit) {
            units[i] = 0;
            if (i < 3) {
                unitPlNum--;
            } else {
                unitEnNum--;
            }
            return 1;
        }
    }
    return 0;
}

/* Puts newUnit in the slot of oldUnit. Returns 1 when oldUnit is found. */
int x1_unitTblChg(BattleUnit *oldUnit, BattleUnit *newUnit) {
    BattleUnit **units = unitTbl;
    int i;

    for (i = 0; i < 8; i++) {
        if (units[i] == oldUnit) {
            units[i] = newUnit;
            return 1;
        }
    }
    return 0;
}

/* Returns the number of units on side (0 players, 1 enemies, anything else both). */
int x1_unitNumGet(int side) {
    int count;

    if (side == 0) {
        count = unitPlNum;
    } else if (side == 1) {
        count = unitEnNum;
    } else {
        count = unitPlNum + unitEnNum;
    }
    return count;
}

/* Counts the units on side that are not dead. */
int x1_unitLiveNumGet(int side) {
    BattleUnit **table;
    BattleUnit **cur;
    BattleUnit *unit;
    int count;
    int remaining;
    int live;

    count = x1_unitTblGet(side, &table);
    live = 0;
    if (count > 0) {
        cur = table;
        remaining = count;
        do {
            unit = *cur;
            cur++;
            if (unit != 0) {
                if (!(unit->work->flags & ACTOR_FLAG_DEAD)) {
                    live++;
                }
            }
            remaining--;
        } while (remaining != 0);
    }
    return live;
}

/*
 * unitLiveNumGet that also skips units carrying status 0x2000 in category
 * 0 or 4.
 */
int x1_unitLiveNumGet2(int side) {
    BattleUnit **table;
    BattleUnit *unit;
    int count;
    int live;
    int i;

    live = 0;
    count = x1_unitTblGet(side, &table);
    for (i = 0; i < count; i++) {
        unit = table[i];
        if (unit != 0 && !(unit->work->flags & ACTOR_FLAG_DEAD)) {
            if (x1_calcStatGet(unit, 0, 0x2000) == 0 && x1_calcStatGet(table[i], 4, 0x2000) == 0) {
                live++;
            }
        }
    }
    return live;
}

/*
 * Returns the character id for the unit's CID: 0x14 when calcStatGet category
 * 7 flag 2 is set, 0x15 when flag 1 is set, otherwise the id from dataCidGet.
 */
int x1_unitCidGet(BattleUnit *unit) {
    int cid;

    cid = x1_dataCidGet(x1_calcUPGet(unit)->charaId);
    if (x1_calcStatGet(unit, 7, 2) != 0) {
        cid = 0x14;
    } else if (x1_calcStatGet(unit, 7, 1) != 0) {
        cid = 0x15;
    }
    return cid;
}

extern int x1_unitAgwsPilotGet(int agwsId);
int x1_unitPlFunc(XglTaskPrefix *task);

/* Original OV01 formatting strings, with their full 32-byte slots retained. */
static const char UnitPlCreateAgwsFormat[32] = "unitPlCreate: AGWS (pilot %d)\n";

/* unitCreate and unitLoad are defined later in this file. */
extern BattleUnit *x1_unitCreate(s16 *pl, int side, UnitTaskFunc func);
void x1_unitLoad(BattleUnit *unit, int mode);

/* Creates a player unit from the placement record pl; AGWS characters also get a linked pilot unit. */
BattleUnit *x1_unitPlCreate(s16 *pl) {
    BattleUnit *unit;
    BattleUnit *pilotUnit;
    int pilotId;
    s16 pilotPl[2];

    unit = x1_unitCreate(pl, 0, x1_unitPlFunc);
    if (unit != 0) {
        x1_run_report_battle_event(X1_BATTLE_EVENT_UNIT, 0, pl[0], 0);
        x1_run_report_battle_note(X1_BATTLE_NOTE_UNIT, pl[0], x1_calcUPGet(unit)->maxHp, x1_calcUPGet(unit)->baseAtk,
                                  x1_calcUPGet(unit)->magAttack);
        x1_unitTblSet(0, unit);
        x1_unitLoad(unit, pl[0]);
    }
    if (pl[0] >= 0x11) {
        /* AGWS characters (charaId >= 0x11) also get a linked pilot unit,
         * whose own CalcUnitParam is chained through linkedUnit. */
        pilotId = x1_unitAgwsPilotGet(pl[0]);
        if (pilotId != 0) {
            pilotPl[0] = (s16)pilotId;
            pilotPl[1] = 1;
            pilotUnit = x1_unitCreate(pilotPl, 0, x1_unitPlFunc);
            x1_calcUPGet(unit)->linkedUnit = x1_calcUPGet(pilotUnit);
        }
        printf(UnitPlCreateAgwsFormat, pilotId);
    }
    return unit;
}

int x1_unitEnFunc(XglTaskPrefix *task);

BattleUnit *x1_unitEnCreate(s16 *pl) {
    BattleUnit *unit;

    unit = x1_unitCreate(pl, 1, x1_unitEnFunc);
    if (unit != 0) {
        x1_run_report_battle_event(X1_BATTLE_EVENT_UNIT, 1, pl[0], 0);
        x1_run_report_battle_note(X1_BATTLE_NOTE_UNIT, pl[0], x1_calcUPGet(unit)->maxHp, x1_calcUPGet(unit)->baseAtk,
                                  x1_calcUPGet(unit)->magAttack);
        x1_unitTblSet(1, unit);
        x1_unitLoad(unit, *pl);
    }
    return unit;
}

/*
 * The player-character origin record dataUnitOrgGet (src/ov01/data_unit_org_get.c)
 * returns, as far as unitAgwsPilotGet reads it: the equipped AGWS at +0x54,
 * CalcCharParaData.agwsId in src/ov01/calc.h.
 */
typedef struct UnitOrgAgws {
    unsigned char unmodeled_00[0x54];
    short agwsId; /* +0x54 */
} UnitOrgAgws;

extern void *x1_dataUnitOrgGet(int charaId);

/*
 * The AGWS character ids (0x11 to 0x20) and the player character ids that
 * can pilot one (1 to 0x10).
 */
#define UNIT_AGWS_FIRST 0x11
#define UNIT_AGWS_COUNT 0x10
#define UNIT_PILOT_FIRST 1
#define UNIT_PILOT_LAST 0x10

/*
 * The player character whose origin record has AGWS agwsId equipped, or 0
 * when agwsId is not an AGWS or no character pilots it. The parameter is a
 * full int: the original reads $a0 without the sign extension an s16
 * parameter would add.
 */
int x1_unitAgwsPilotGet(int agwsId) {
    int charaId;

    if (agwsId < UNIT_AGWS_FIRST || agwsId >= UNIT_AGWS_FIRST + UNIT_AGWS_COUNT) {
        return 0;
    }
    for (charaId = UNIT_PILOT_FIRST; charaId <= UNIT_PILOT_LAST; charaId++) {
        if (((UnitOrgAgws *)x1_dataUnitOrgGet(charaId))->agwsId == agwsId) {
            return charaId;
        }
    }
    return 0;
}

extern const char x1_unitCmdCreateIDUAPOText[];
extern Actor *x1_ACT_create(int slot, int id);
extern void x1_ACT_initMotion(Actor *x1_actor);
extern void x1_objStdInit(ObjectTask *task);
extern ObjectTask *x1_objEntry(UnitTaskFunc callback);
void x1_unitActupdate(Actor *x1_actor);
void x1_unitActdraw(Actor *x1_actor);
int x1_unitTransFrame(Actor *x1_actor);
void x1_unitTransPlaced(Actor *x1_actor);
void x1_unitParaInit(BattleUnit *unit, int charaId, int flag);

/*
 * Creates a unit on side 0 (player) or 1 (enemy) from the placement record pl
 * (pl[0] character id, pl[1] position id). Returns the unit, or 0 when no
 * object or actor could be created.
 */
BattleUnit *x1_unitCreate(s16 *pl, int side, UnitTaskFunc func) {
    BattleUnit *unit;
    CalcUnitParam *up;
    Actor *act;
    int charaId;
    int pos;
    int ang;
    int i;
    double zero = 0.0;

    charaId = pl[0];
    unit = (BattleUnit *)x1_objEntry(func);
    if (unit == 0) {
        return 0;
    }
    x1_objStdInit((ObjectTask *)unit);
    x1_unitParaInit(unit, charaId, side);
    up = x1_calcUPGet(unit);
    pos = pl[1];
    ang = 270;
    if (side != 0) {
        ang = 90;
    }
    if (side != 0) {
        pos = -pos;
    }
    up->posId = pos;
    up->defaultYaw = ((float)ang / 180.0f) * 3.1415927f;
    if (side == 0) {
        up->placement = 0;
    } else {
        up->placement = pl;
        unit->work->flags |= ACTOR_FLAG_ENEMY;
        unit->work->flags |= 0x20;
    }
    unitSideGet(unit);
    x1_unitCmdClear(unit);
    act = x1_ACT_create(-1, x1_unitCidGet(unit));
    if (act == 0) {
        return 0;
    }
    x1_ACT_initMotion(act);
    unit->x1_actor = act;
    /* Position from the placement table; the x sign follows the placement id. */
    act->position.x = ((Vector4 *)x1_dataPosTblGet(pl[1]))->x;
    act->position.y = ((Vector4 *)x1_dataPosTblGet(pl[1]))->y;
    act->position.z = ((Vector4 *)x1_dataPosTblGet(pl[1]))->z;
    act->rotation.z = ZGS_DOUBLE_TO_FLOAT(zero);
    act->rotation.x = ZGS_DOUBLE_TO_FLOAT(zero);
    act->rotation.y = up->defaultYaw;
    if (pos < 0) {
        act->position.x = -act->position.x;
    }
    if (charaId != 0xB0) {
        act->shadow_kind = 9;
        act->flags |= 0x20;
        act->shadowSize = 0x3C;
        act->drawEnv.flags |= 0x40;
    }
    if (charaId == 0xAB) {
        act->drawEnv.renderLevel |= 0x80;
        act->drawEnv.cameraCullDistance = 10.0f;
    }
    act->flags |= 0x300;
    act->drawEnv.renderLevel |= 0x200;
    unit->x1_actor->flags |= 8;
    x1_actorBattle(act)->transparency = ZGS_DOUBLE_TO_FLOAT(zero);
    x1_unitTransPlaced(act);
    x1_actorBattle(act)->posSnapX = 0.1f;
    x1_actorBattle(act)->motionFrame = 0;
    x1_actorBattle(act)->motion = 0;
    /* Clears the five motion pack entries at +0x100 of the motion actor. */
    for (i = 0; i < 5; i++) {
        x1_actorBattle(act)->motionPackEntry[i] = 0;
    }
    act->update = x1_unitActupdate;
    act->draw = x1_unitActdraw;
    unit->subActor = 0;
    for (i = 0; i < 3; i++) {
        unit->weapon[i & 3] = 0;
    }
    printf(x1_unitCmdCreateIDUAPOText, charaId, unit, act, x1_calcUPGet(unit), unit->work);
    return unit;
}

/*
 * Disposes the unit's actors: the optional sub-actor, the three weapon slots
 * (indexed `slot & 3` like every other wpnActor access) and finally the
 * motion actor. The weapon slot is reached as pointer arithmetic on the
 * array: the subscript form makes the compiler hoist unit+12 as a loop base
 * (+16 displacement), the original keeps unit itself with +0x1C.
 */
void x1_unitRemoveActor(BattleUnit *unit) {
    Actor *motionActor;
    Actor *x1_actor;
    int i;

    motionActor = unit->x1_actor;
    x1_actor = unit->subActor;
    if (x1_actor != 0) {
        x1_ACT_dispose(x1_actor);
    }
    for (i = 0; i < 3; i++) {
        x1_actor = *(unit->weapon + (i & 3));
        if (x1_actor != 0) {
            x1_ACT_dispose(x1_actor);
        }
    }
    x1_ACT_dispose(motionActor);
}

typedef struct UnitRemoveEffects {
    struct UnitWork *units[8];
} UnitRemoveEffects;

extern const char x1_unitCmdRemoveUAPOText[];

/*
 * Removes a unit: its actors, then its scheduler object. A plain remove
 * (mode 1) stops there. Otherwise an enemy unit releases its sound and
 * effect slots only when no other living unit shares its character id, and
 * a player unit releases them unconditionally.
 */
void x1_unitRemove(BattleUnit *unit, int mode) {
    Actor *x1_actor;
    short cid;
    int flag;
    struct UnitWork *effect;
    UnitRemoveEffects effects;
    BattleUnit **table;
    BattleUnit *other;
    int count;
    int i;
    int n;

    x1_actor = unit->x1_actor;
    printf(x1_unitCmdRemoveUAPOText, x1_calcUPGet(unit)->charaId, unit, x1_actor, x1_calcUPGet(unit), unit->work);
    unit->x1_actor->flags |= ACTOR_FLAG_HIDDEN;
    cid = x1_calcUPGet(unit)->charaId;
    flag = unit->work->flags & ACTOR_FLAG_ENEMY;
    effect = x1_calcUPGet(unit)->effectUnit;
    memcpy(effects.units, x1_calcUPGet(unit)->statEffUnits, sizeof(effects.units));
    if ((unit->work->flags & ACTOR_FLAG_ENEMY) || (x1_calcUPGet(unit)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN &&
                                                   x1_calcUPGet(unit)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_END)) {
        x1_calcUPGet(unit)->charaId = 0;
    }
    x1_unitRemoveActor(unit);
    x1_objRemove((ObjectTask *)unit);
    if (mode == 1) {
        return;
    }
    n = 0;
    if (flag) {
        count = x1_unitTblGet(2, &table);
        for (i = 0; i < count; i++) {
            other = table[i];
            if (other != 0 && !(other->work->flags & ACTOR_FLAG_DEAD)) {
                if (x1_calcUPGet(other)->charaId == cid) {
                    n++;
                }
            }
        }
        if (n == 0) {
            x1_sefReleaseID(cid);
            x1_sndSeRegRemove(cid);
            if (effect != 0) {
                x1_sefDeleteEffect2((SchedulerState *)effect);
            }
        }
        for (i = 0; i < 8; i++) {
            if (effects.units[i] != 0) {
                x1_sefDeleteEffect2((SchedulerState *)effects.units[i]);
            }
        }
    } else {
        x1_sefReleaseID(cid);
        x1_sndSeRegRemove(cid);
        if (effect != 0) {
            x1_sefDeleteEffectWait(cid);
        }
    }
}

/*
 * Sets up the player or enemy sound and effect slots for a unit whose character
 * id is outside the special model range, then loads its unit files.
 */
void x1_unitLoad(BattleUnit *unit, int mode) {
    CalcUnitParam *up;

    up = x1_calcUPGet(unit);
    if (x1_calcUPGet(unit)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
        x1_calcUPGet(unit)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_END) {
        if (!(unit->work->flags & ACTOR_FLAG_ENEMY)) {
            x1_sefSetupPlayer(up->charaId, up->weaponId[0], up->weaponId[1], up->weaponId[2]);
        } else {
            x1_sefSetupEnemy(up->charaId);
        }
    }
    x1_dataUnitFileLoad(unit, mode);
    x1_dataSndSeRegLoad(unit);
}

void x1_unitActupdate(Actor *x1_actor) {
    if (x1_actor->flags & 0x8) { /* motion update does not run while set. */
        return;
    }
    if (x1_actor->flags & ACTOR_FLAG_ENEMY) {
        x1_actor->position.y = x1_UnduGet(x1_actor->position.x, x1_actor->position.z);
    }
    x1_actorBattle(x1_actor)->motionFrame += 1;
    x1_ACT_updateMotion(x1_actor);
}

/*
 * The transparency of each actor as the logic left it in the logic frame before and in the
 * logic frame being drawn. The logic changes it by a step per logic frame (the fades), a picture
 * inside a logic frame shows it part of the way from the one to the other.
 */
typedef struct UnitTransShow {
    uint64_t frame; /* the logic frame, plus one, that cur was taken in */
    float prev;
    float cur;
} UnitTransShow;

#define UNIT_TRANS_NONE (~(uint64_t)0)

static UnitTransShow unitTransShow[ACTOR_COUNT];

/*
 * Takes the transparency of the actor for the logic frame being drawn, on the first draw of it.
 * Reports 1 on that draw and 0 on the later pictures of the same logic frame, which keep the
 * value of the first. A fade that stepped from the value drawn in the logic frame before shows
 * between the two, any other change (the first draw, a value that was set) shows at once.
 */
int x1_unitTransFrame(Actor *x1_actor) {
    UnitTransShow *record = &unitTransShow[x1_actor->number];
    const uint64_t frame = x1_xglStepLogicFrame() + 1;
    const float live = x1_actorBattle(x1_actor)->transparency;

    if (record->frame == frame) {
        return 0;
    }
    record->prev = record->frame == frame - 1 ? record->cur : live;
    record->cur = live;
    record->frame = frame;
    return 1;
}

/* The transparency was set, not stepped: the next draw shows it at once. */
void x1_unitTransPlaced(Actor *x1_actor) {
    unitTransShow[x1_actor->number].frame = UNIT_TRANS_NONE;
}

/* The transparency that the picture being drawn shows. */
static float unitTransShown(Actor *x1_actor) {
    const UnitTransShow *record = &unitTransShow[x1_actor->number];
    const float reached = x1_StepPhase;

    if (!(reached > 0.0f && reached < 1.0f) || record->prev == record->cur) {
        return record->cur;
    }
    return record->prev + (record->cur - record->prev) * reached;
}

void x1_unitActdraw(Actor *x1_actor) {
    float transparency;

    x1_unitTransFrame(x1_actor);
    transparency = unitTransShown(x1_actor);
    if (transparency < 1.0f) {
        x1_nmlModelSetTransparency(transparency);
        x1_nmlModelSetToumei(1);
        x1_nmlModelSetZwrite(1);
    }
}

/*
 * Resets the unit's parameter record: the character id, the wait counters
 * from calcWct, and the three weapon-slot values taken from each equipped
 * weapon whose attachment is set. bcLimit is 3. For flag 0 (the player side)
 * bcValue is 1 when stat 0x1000 of category 7 is set and 0 otherwise; for
 * other flags it is the stored byte unmodeled_1e[3].
 */
void x1_unitParaInit(BattleUnit *unit, int charaId, int flag) {
    CalcUnitParam *up;
    short *dst;
    short *wp;
    int wct;
    int i;

    i = 2;
    x1_dataUnitInitSet(unit, charaId);
    up = x1_calcUPGet(unit);
    up->charaId = charaId;
    dst = up->wpnSlotValue;
    wp = up->weaponId;
    wct = x1_calcWct(unit);
    up->dblActKind = 0;
    up->waitCount = wct;
    up->waitCountBase = wct;
    up->turnBias = 0;
    do {
        if (*wp != 0 && dst[-3] != 0 && x1_calcAttWpnChk(*wp) != 0) {
            *dst = x1_dataWpnGet(*wp)->equipped;
        }
        i--;
        dst++;
        wp++;
    } while (i >= 0);
    up->bpGauge = 0;
    up->bcLimit = 3;
    if (flag == 0) {
        if (x1_cheat_max_boost()) {
            up->bcValue = up->bcLimit;
            return;
        }
        if (x1_calcStatGet(unit, 7, 0x1000) == 0) {
            up->bcValue = 0;
            return;
        }
        up->bcValue = 1;
    } else {
        up->bcValue = up->unmodeled_1e[3];
    }
}

/*
 * Creates a player unit for each entry of plTbl (three entries, 8 bytes apart)
 * whose leading short is nonzero.
 */
void x1_unitPlInit(short *plTbl) {
    int count;

    count = 2;
    do {
        if (*plTbl != 0) {
            x1_unitPlCreate(plTbl);
        }
        count -= 1;
        plTbl += 4;
    } while (count >= 0);
}

extern const char x1_unitCmdUnitEnInitENOverText[];

/*
 * Creates an enemy unit for each entry of pl (4 shorts apart) until an entry
 * with a zero leading short, and at most five.
 */
void x1_unitEnInit(s16 *pl) {
    int count;

    count = 0;
    for (;;) {
        if (pl[0] == 0) {
            break;
        }
        if (count >= 5) {
            printf(x1_unitCmdUnitEnInitENOverText);
            break;
        }
        count++;
        x1_unitEnCreate(pl);
        pl += 4;
    }
}

/*
 * Sets the motion actor's clipping bit 0x200 for a unit whose character is
 * 0xB4 or whose work actor is hidden, and clears it otherwise.
 */
void x1_unitClipSet(BattleUnit *unit) {
    Actor *motionActor;

    motionActor = unit->x1_actor;
    if (x1_calcUPGet(unit)->charaId == 0xB4) {
        motionActor->drawEnv.flags |= 0x200;
    } else if (unit->work->flags & ACTOR_FLAG_HIDDEN) {
        motionActor->drawEnv.flags |= 0x200;
    } else {
        motionActor->drawEnv.flags &= ~0x200;
    }
}

int x1_unitPlFunc(XglTaskPrefix *task) {
    BattleUnit *unit = (BattleUnit *)task;

    x1_unitCmdExec(unit);
    x1_statEffProc(unit);
    x1_unitClipSet(unit);
    return 0;
}

int x1_unitEnFunc(XglTaskPrefix *task) {
    BattleUnit *unit = (BattleUnit *)task;

    x1_unitCmdExec(unit);
    x1_statEffProc(unit);
    x1_unitClipSet(unit);
    return 0;
}

/* Defined in src/ov01/obj.c; unitCmdClear passes its unit argument straight through to it. */
extern void x1_objCmdClear(ObjectTask *task);

/*
 * unitCmdClear clears the shared object command queue, then the selector of
 * its first entry (the word at work +0x04), so that the unit runs CMD_FREE.
 */
void x1_unitCmdClear(BattleUnit *unit) {
    BattleWork *x1_actor;

    x1_objCmdClear((ObjectTask *)unit);
    x1_actor = unit->work;
    x1_actor->queue.entries[0].selector = 0;
}

CmdEntry *x1_unitCmdTailGet(BattleUnit *unit) {
    return x1_objCmdTailGet((ObjectTask *)unit);
}

CmdEntry *x1_unitCmdPtrGet(BattleUnit *unit) {
    return x1_objCmdPtrGet((ObjectTask *)unit);
}

int x1_unitCmdNext(BattleUnit *unit) {
    return x1_objCmdNext((ObjectTask *)unit);
}

/*
 * Pushes cmd onto the unit's command queue and resets its run counter and move
 * state. A nonzero selector marks the command pending.
 */
void x1_unitCmdSet(BattleUnit *unit, CmdEntry *cmd) {
    BattleWork *x1_actor;
    CmdEntry *entry;

    x1_actor = unit->work;
    x1_run_report_battle_event(X1_BATTLE_EVENT_COMMAND, (x1_actor->flags & ACTOR_FLAG_ENEMY) != 0, cmd->selector, 0);
    x1_run_report_battle_note(X1_BATTLE_NOTE_CMD, x1_calcUPGet(unit)->charaId, cmd->selector, cmd->argument, cmd->extra);
    entry = x1_objCmdPush((ObjectTask *)unit);
    x1_actor->runFrameCounter = 0;
    x1_actor->moveState = 0;
    *entry = *cmd;
    if (entry->selector != 0) {
        x1_actor->flags |= ACTOR_FLAG_CMD_PENDING;
    }
}

/*
 * Runs the handler for the unit's current command; the run frame counter
 * advances while the handler returns 0.
 */
void x1_unitCmdExec(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    if (x1_actor->runFrameCounter == 0 && cmd->selector != 0 && cmd->selector != 7) {
        x1_debugCmdPrint(unit, cmd->selector);
    }
    if (unitCmdTbl[cmd->selector](unit) == 0) {
        x1_actor->runFrameCounter++;
    }
}

int x1_unitCmdFree(BattleUnit *unit) {
    BattleWork *x1_actor;

    x1_actor = unit->work;
    x1_actor->flags &= ~ACTOR_FLAG_CMD_PENDING;
    return 0;
}

/*
 * Runs the attack once, while the action's move state is still 0: the
 * request takes the technique and the target from the queued entry and the
 * work actor, runs the attack, then pays the technique's ep and bp cost, and
 * the special-ability counter of the attacker's spec record advances.
 */
int x1_unitCmdAtk(BattleUnit *unit) {
    UnitActRequest request;
    BattleWork *x1_actor;
    CmdEntry *cmd;
    BattleUnit *target;
    unsigned short *spec;
    int value;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        value = cmd->argument;
        target = unit->work->targetUnit;
        request.tecId = value;
        request.target = target;
        value = cmd->itmId;
        request.mode = 1;
        request.itmId = value;
        x1_unitCmdAtkSub(unit, &request);
        x1_calcEp(unit, -x1_calcTakeEpGet(unit, request.tecId));
        x1_calcBp2Tid(unit, request.tecId);
        spec = (unsigned short *)x1_dataSpecDataGet(x1_calcUPGet(unit)->charaId, request.tecId);
        if (spec != 0) {
            spec[4] = spec[4] + 1;
        }
        x1_actor->moveState++;
    }
    return 0;
}

extern const char x1_unitCmdJobTypeErrTidText[];

/*
 * The error report is wrapped the way a debug-print macro wraps it, in a
 * do/while (0) block: the original calls printf with jal and returns
 * normally, while a bare trailing printf call is turned into a sibling call.
 * The two range tests stay nested: the original branches on each one (lb),
 * where a single `&&` folds them into one unsigned compare.
 */
#define UNIT_ERROR_PRINT(args)                                                                                         \
    do {                                                                                                               \
        printf args;                                                                                                   \
    } while (0)

/*
 * Starts the attack for technique request->tecId: a valid job type goes to
 * unitJobTypeAtk, and an unknown job type prints an error.
 */
void x1_unitCmdAtkSub(BattleUnit *unit, UnitActRequest *request) {
    TecRecord *tec;

    x1_scenarioBatInit();
    tec = x1_dataTecGet(request->tecId);
    if (tec->jobType < 8) {
        if (tec->jobType >= 0) {
            x1_unitJobTypeAtk(unit, request, tec);
            return;
        }
    }
    UNIT_ERROR_PRINT((x1_unitCmdJobTypeErrTidText, tec->jobType, request->tecId));
}


/* The source step that scenarioSrcSet receives. */
/* The source step of scenarioSrcSet is the shared ScenarioStep (ov01/battle_init.h): the
 * acting unit, the action mode, the technique, the item and the number of targets. */
typedef ScenarioStep UnitJtaStep;

/* One scenario destination record, appended by scenarioDstSet. */
typedef struct UnitJtaDst {
    BattleUnit *unit; /* +0x00: the target being hit */
    int kind;         /* +0x04: the animation/effect kind */
    int damage;       /* +0x08 */
    int hit;          /* +0x0C: the hit mode/side word */
    int unk08;        /* +0x10 */
    unsigned char unmodeled_14[4];
    int setCategory;   /* +0x18 */
    int setMask;       /* +0x1C */
    int clearCategory; /* +0x20 */
    int clearMask;     /* +0x24 */
} UnitJtaDst;

/* scenarioDstGet hands the records out as ScenarioDstEntry. */
_Static_assert(sizeof(UnitJtaDst) == sizeof(ScenarioDstEntry), "UnitJtaDst is a ScenarioDstEntry");
_Static_assert(offsetof(UnitJtaDst, setCategory) == offsetof(ScenarioDstEntry, word18), "UnitJtaDst is a ScenarioDstEntry");

extern int x1_scenarioSrcSet(UnitJtaStep *source);
extern int x1_scenarioDstSet(UnitJtaDst *entry);

/*
 * Runs an attack over the chain of targets from tgtFindNext. Each target gets
 * a destination record from calcHitDmg (job type 7 uses a fixed record) passed
 * to scenarioDstSet; when no target is left the source step is stored and the
 * unit's turn bias grows by calcPlusAglGet.
 */
int x1_unitJobTypeAtk(BattleUnit *unit, UnitActRequest *request, TecRecord *tec) {
    UnitJtaStep step;
    UnitJtaDst rec;
    CalcHitInfo out;
    CalcUnitParam *up;
    int stride = 0;
    int kind;
    int hitKind;
    int hitMode;
    int hitSide;
    int p;
    int t;
    BattleUnit *nextTarget;

    t = tec->jobType;
    for (;;) {
        if (t != 7) {
            x1_calcHitDmg(unit, request, &out);
            hitKind = out.result;
            hitMode = hitKind & 0xFF;
            hitSide = (hitKind >> 8) & 0xFF;
            /* Effect kind for each hit mode. */
            switch (hitMode) {
            case 0: kind = 0xA; break;
            case 1:
            case 3:
            case 7:
            case 8:
            case 9:
            case 10: kind = (hitSide & 2) ? 0xB : 9; break;
            case 2:
            case 4: kind = (hitSide & 8) ? 0x28 : 0x27; break;
            case 5:
            case 6: kind = 0x29; break;
            default: printf("** Hit Type err JTYPE_ATK -> %d\n", hitMode); return 0;
            }
        } else {
            kind = 0;
            memset(&out, 0, sizeof(out));
            hitKind = 0xB;
            out.result = 0xB;
        }
        stride += 1;
        rec.unit = request->target;
        rec.kind = kind;
        rec.damage = out.damage;
        rec.hit = hitKind;
        rec.unk08 = out.ichigekiHit;
        rec.setCategory = out.setCategory;
        rec.setMask = out.setMask;
        rec.clearCategory = out.clearCategory;
        rec.clearMask = out.clearMask;
        x1_scenarioDstSet(&rec);
        x1_calcUPGet(request->target)->lastAttacker = unit;
        x1_calcUPGet(request->target)->lastTecId = request->tecId;
        nextTarget = x1_tgtFindNext();
        request->target = nextTarget;
        if (nextTarget == 0) {
            step.exec.unit = unit;
            step.exec.type = request->mode;
            step.exec.tecId = request->tecId;
            step.exec.slotOrItemId = request->itmId;
            step.stride = stride;
            x1_scenarioSrcSet(&step);
            up = x1_calcUPGet(unit);
            p = x1_calcPlusAglGet(unit, request->tecId);
            up->turnBias = (short)(up->turnBias + p);
            return 0;
        }
    }
}

/*
 * Ends an attack: clears the command queue, then either queues command 0xD
 * with weapon motions (when the current motion is 0x20) or plays motion 1.
 * Face motion 0x35 is set last.
 */
void x1_unitCmdAtkEnd(BattleUnit *unit) {
    CmdEntry cmd;

    x1_unitCmdClear(unit);
    if (x1_unitMotGet(unit) == 0x20) {
        cmd.selector = 0xD;
        cmd.argument = 0x21;
        cmd.extra = 0;
        x1_unitCmdSet(unit, &cmd);
        x1_unitWpnMotSet(unit, x1_dataDefWpnGet(unit), 0, 0x32);
        if (x1_calcUPGet(unit)->charaId == 7) {
            x1_unitWpnMotSet(unit, 1, 0, 0x32);
        }
    } else {
        x1_unitMotSet(unit, 1);
    }
    x1_unitFaceMotSet(unit, 0x35);
}

/* Queues the dead command (selector 0xC) when the unit's current HP is zero. Returns 1 if it was queued. */
int x1_unitCmdDeadSet(BattleUnit *unit) {
    CmdEntry cmd;

    if (unit == 0 || (unit->work->flags & ACTOR_FLAG_DEAD)) {
        return 0;
    }
    if (x1_calcUPGet(unit)->currentHp != 0) {
        return 0;
    }
    cmd.selector = 0xC;
    x1_unitCmdSet(unit, &cmd);
    return 1;
}

extern EthRecord *x1_dataEthGet(int etherId);
extern void x1_calcEtherDisableSet(BattleUnit *unit, int bit);

/*
 * Runs the ether command once, while the action's move state is still 0: the
 * attack request runs in mode 2, the technique's ep cost is paid, and the
 * equipped slot holding the requested ether is disabled. Skips to the next
 * command when stat 0x1000 of category 1 is set.
 */
int x1_unitCmdEther(BattleUnit *unit) {
    UnitActRequest request;
    BattleWork *x1_actor;
    CmdEntry *cmd;
    int i;
    int value;
    BattleUnit *target;
    int itmId;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    if (x1_calcStatGet(unit, 1, 0x1000) != 0) {
        return x1_unitCmdNext(unit);
    }
    if (x1_actor->moveState == 0) {
        target = unit->work->targetUnit;
        value = cmd->argument;
        request.tecId = value;
        request.target = target;
        itmId = cmd->itmId;
        request.mode = 2;
        request.itmId = itmId;
        x1_unitCmdAtkSub(unit, &request);
        x1_calcEp(unit, -x1_calcTakeEpGet(unit, request.tecId));
        for (i = 0; i < 12; i++) {
            if (x1_dataEthGet(request.itmId)->flags & 0x2000) {
                if (x1_calcUPGet(unit)->etherId[i] == request.itmId) {
                    x1_calcEtherDisableSet(unit, i);
                    break;
                }
            }
        }
        x1_actor->moveState++;
    }
    return 0;
}

/*
 * Runs the item command once, while the action's move state is still 0:
 * the queued entry supplies the argument and item id, the work actor
 * supplies the target unit, and the item sub-routine runs with mode 3.
 */
int x1_unitCmdItem(BattleUnit *unit) {
    TgtCmd buf;
    BattleWork *x1_actor;
    CmdEntry *cmd;
    int value;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        value = cmd->argument;
        buf.tecId = value;
        buf.target = unit->work->targetUnit;
        value = cmd->itmId;
        buf.itmId = value;
        buf.mode = 3;
        x1_unitCmdItemSub(unit, &buf);
        x1_actor->moveState++;
    }
    return 0;
}


/*
 * Applies an item command to each target in turn: calcHitItem picks the hit
 * kind, scenarioDstSet records the target, and scenarioSrcSet stores the
 * source step once no targets remain.
 */
void x1_unitCmdItemSub(BattleUnit *unit, TgtCmd *buf) {
    UnitJtaStep src;
    UnitJtaDst dst;
    CalcHitInfo out;
    int count;
    int hit;
    int kind;
    int damage;
    int t;
    int b2;
    int neg;

    count = 0;
    x1_scenarioBatInit();
    for (;;) {
        hit = x1_calcHitItem(unit, buf, &out);
        t = hit & 0xFF;
        b2 = (hit >> 8) & 0xFF;
        /* Hit types 1 and 3 store the damage as its absolute value; 2 and 4 keep it signed; 5 and 6 deal none. */
        switch (t) {
        case 1:
        case 3:
            kind = 9;
            damage = x1_calcDmgItem(unit, buf);
            out.ichigekiHit = 0;
            neg = -damage;
            damage = (damage < 0) ? neg : damage;
            if (t == 1 && x1_cheat_no_damage() && buf->target != 0 && buf->target->work != 0 &&
                !(buf->target->work->flags & ACTOR_FLAG_ENEMY)) {
                damage = 0;
            }
            if (t == 3 && x1_cheat_infinite_ep() && buf->target != 0 && buf->target->work != 0 &&
                !(buf->target->work->flags & ACTOR_FLAG_ENEMY)) {
                damage = 0;
            }
            break;
        case 2:
        case 4:
            damage = x1_calcDmgItem(unit, buf);
            kind = (b2 & 8) ? 0x28 : 0x27;
            break;
        case 5:
        case 6:
            damage = 0;
            kind = 0x29;
            break;
        default: printf("** Hit Type err -> %d\n", t); return;
        }
        dst.kind = kind;
        dst.unit = buf->target;
        dst.damage = damage;
        dst.hit = hit;
        dst.unk08 = out.ichigekiHit;
        dst.setCategory = out.setCategory;
        dst.setMask = out.setMask;
        dst.clearCategory = out.clearCategory;
        dst.clearMask = out.clearMask;
        count++;
        x1_scenarioDstSet(&dst);
        x1_calcUPGet(buf->target)->lastAttacker = unit;
        buf->target = x1_tgtFindNext();
        if (buf->target != 0) {
            continue;
        }
        break;
    }
    src.exec.unit = unit;
    src.exec.type = buf->mode;
    src.exec.tecId = buf->tecId;
    src.exec.slotOrItemId = buf->itmId;
    src.stride = count;
    x1_scenarioSrcSet(&src);
}

/*
 * Moves the unit to its target: state 0 sets the destination and, unless the
 * move warps, the facing; state 1 jumps or warps, then calls unitCmdMoveNext.
 * Warping applies to AGWS player units and to enemies with moveKindId 4.
 */
int x1_unitCmdMove(BattleUnit *unit) {
    BattleWork *x1_actor;
    CalcUnitParam *calcParam;
    int useWarp;

    x1_actor = unit->work;
    x1_unitCmdPtrGet(unit);
    if (!(*(u32 *)unit->work & ACTOR_FLAG_ENEMY)) {
        calcParam = x1_calcUPGet(unit);
        useWarp = calcParam->flags & CALC_UNIT_FLAG_IS_AGWS;
    } else {
        calcParam = x1_calcUPGet(unit);
        useWarp = calcParam->moveKindId == 4;
    }
    switch (x1_actor->moveState) {
    case 0:
        x1_unitCmdDstSet(unit, 3, 1);
        if (!useWarp) {
            x1_unitCmdDirSet(unit);
        }
        x1_calcUPGet(unit);
        x1_unitCmdVASet(unit, 3, 0);
        x1_actor->movePhase = 0;
        x1_actor->moveState++;
        break;
    case 1:
        if (!useWarp) {
            if (x1_unitCmdJump(unit, 3, 1, 1) != 0) {
                x1_unitCmdMoveNext(unit, 1);
            }
        } else if (x1_unitCmdWarp(unit, 3, 1) != 0) {
            x1_unitCmdMoveNext(unit, 1);
        }
        break;
    }
    return 0;
}

/*
 * Guard: plays motion 0x1B and marks the unit as guarding
 * (ACTOR_FLAG_GUARD), then stands the unit once the motion ends.
 */
int x1_unitCmdGuard(BattleUnit *unit) {
    BattleWork *x1_actor;

    x1_actor = unit->work;
    x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        x1_unitMotSet(unit, 0x1B);
        /* The work slot is loaded again after the call, not read through the
         * cached `actor`. */
        unit->work->flags |= ACTOR_FLAG_GUARD;
        x1_actor->moveState++;
    } else if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
        x1_unitMotStandSet(unit);
        return x1_unitCmdNext(unit);
    }
    return 0;
}

/*
 * Queues the AGWS boarding pair: command 0x2B (with the queued argument and
 * the unit's character id: the linked unit's when CALC_UNIT_FLAG_IS_AGWS is
 * set, else baseCharaId) and then command 0x2D from the same entry.
 */
int x1_unitCmdAgws(BattleUnit *unit) {
    CmdEntry entry;
    CmdEntry *cmd;
    CalcUnitParam *param;
    int charaId;
    int effectId;
    int soundId;

    cmd = x1_unitCmdPtrGet(unit);
    param = x1_calcUPGet(unit);
    if (param->flags & CALC_UNIT_FLAG_IS_AGWS) {
        charaId = param->linkedUnit->charaId;
    } else {
        charaId = param->baseCharaId;
    }
    x1_calcStatResetAll(unit);
    entry.selector = 0x2B;
    entry.argument = cmd->argument;
    entry.extra = charaId;
    x1_unitCmdSet(unit, &entry);
    entry.selector = 0x2D;
    x1_unitCmdSet(unit, &entry);
    if (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) {
        effectId = 0x67;
        soundId = 0x20;
    } else {
        /* Both values are assigned around the sndSeTransPlay call, as in the original. */
        effectId = 0x66;
        soundId = 0x1F;
        x1_sndSeTransPlay(unit, 0x17, 3);
    }
    x1_decoEffCall(unit, effectId);
    x1_sndSysSePlay(soundId);
    return x1_unitCmdNext(unit);
}

/* Defined in src/ov01/data_unit_org_get.c. */
extern void x1_dataFileInfoInitChg(BattleUnit *unit, int charaId);

/*
 * Replaces the unit with a new unit of another character, built from the
 * record in the command. The old unit's remaining commands are copied to the
 * new unit, which is linked to the old one and takes over its gauge values,
 * then queues a change-in command (0x2A) and the saved commands.
 */
int x1_unitCmdUnitChange(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;
    CmdEntry sp;
    u16 hdr[4];
    CmdEntry list[5];
    int n;
    int wflags;
    s16 *placement;
    BattleUnit *savedTarget;
    int hiddenFlag;
    CalcUnitParam *up;
    BattleUnit *nu;
    CalcUnitParam *np;
    int removeMode;
    int k;
    int cdSync;
    signed char savedBcValue;
    signed char savedBpGauge;
    s16 cid;
    s16 ep;
    CmdEntry *lp;
    int playerSide;
    u16 h0;
    u16 h1;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    switch (x1_actor->moveState) {
    case 0: x1_actor->moveState = 1; return 0;
    case 1:
        if (x1_unitTelOut(unit) != 0) {
            x1_actor->moveState++;
        }
        return 0;
    case 2:
        up = x1_calcUPGet(unit);
        n = 0;
        wflags = unit->work->flags;
        h0 = (u16)cmd->extra;
        lp = list - 1;
        placement = up->placement;
        h1 = (u16)cmd->argument;
        hiddenFlag = wflags & 8;
        playerSide = ((wflags >> 6) ^ 1) & 1;
        hdr[0] = h0;
        hdr[1] = h1;
        hdr[2] = 0;
        hdr[3] = 0;
        /* Copies the old unit's queued commands into list. */
        while (x1_unitCmdNext(unit) != 0) {
            lp++;
            *lp = *(CmdEntry *)x1_unitCmdPtrGet(unit);
            n++;
        }
        cid = up->charaId;
        ep = up->currentEp;
        savedTarget = unit->work->targetUnit;
        savedBcValue = up->bcValue;
        savedBpGauge = up->bpGauge;
        x1_dataFileInfoInitChg(unit, cid);
        if ((s16)hdr[0] == 6 && (x1_calcStatGet(unit, 7, 2) != 0 || x1_calcStatGet(unit, 7, 1) != 0)) {
            removeMode = 1;
        } else {
            removeMode = 0;
        }
        x1_unitRemove(unit, removeMode);
        if (playerSide) {
            nu = x1_unitCreate((s16 *)hdr, 0, x1_unitPlFunc);
        } else {
            nu = x1_unitCreate((s16 *)hdr, 1, x1_unitEnFunc);
        }
        cdSync = x1_dataCdSync();
        x1_unitLoad(nu, cid);
        x1_unitTblChg(unit, nu);
        if (x1_calcUPGet(nu)->flags & CALC_UNIT_FLAG_IS_AGWS) {
            x1_calcUPGet(nu)->linkedUnit = up;
            x1_calcUPGet(nu)->currentEp = ep;
            x1_calcUPGet(nu)->bcValue = savedBcValue;
            x1_calcUPGet(nu)->bpGauge = savedBpGauge;
        } else if (!(nu->work->flags & ACTOR_FLAG_ENEMY) && !(x1_calcUPGet(nu)->flags & CALC_UNIT_FLAG_IS_AGWS) &&
                   !(x1_calcUPGet(nu)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN &&
                     x1_calcUPGet(nu)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_END)) {
            x1_calcUPGet(nu)->linkedUnit = up;
            x1_calcUPGet(nu)->currentEp = ep;
            x1_calcUPGet(nu)->bcValue = savedBcValue;
            x1_calcUPGet(nu)->bpGauge = savedBpGauge;
        } else if (x1_calcUPGet(nu)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN &&
                   x1_calcUPGet(nu)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_END) {
            x1_calcUPGet(nu)->linkedUnit = up;
            x1_calcUPGet(nu)->bcValue = savedBcValue;
            x1_calcUPGet(nu)->bpGauge = savedBpGauge;
        }
        /* Carries the hidden state over, then queues the change-in command and the saved commands. */
        nu->work->flags |= hiddenFlag;
        np = x1_calcUPGet(nu);
        sp.selector = 0x2A;
        np->placement = placement;
        sp.argument = cdSync;
        x1_unitCmdSet(nu, &sp);
        for (k = 0; k < n; k++) {
            sp = list[k];
            x1_unitCmdSet(nu, &sp);
        }
        nu->work->targetUnit = savedTarget;
        return 1;
    }
    return 0;
}

int x1_unitCmdStand(BattleUnit *unit) {
    BattleWork *x1_actor;

    x1_actor = unit->work;
    if (x1_actor->moveState == 0) {
        x1_unitMotStandSet(unit);
        x1_actor->flags &= ~ACTOR_FLAG_CMD_PENDING;
        x1_actor->moveState++;
    }
    return x1_unitCmdNext(unit);
}

int x1_unitCmdEnd(BattleUnit *unit) {
    return x1_unitCmdStand(unit);
}

/*
 * Damage reaction: the queued argument picks the hit motion and face (1 uses
 * motion 5 and 2 uses motion 0x26, both with face 0x3B; anything else uses
 * motion 4 and face 0x3A). A kind-2 hit on a front position (posId < 4) adds 3
 * to CalcUnitParam.posId and snaps the motion actor onto that position.
 */
int x1_unitCmdDmg(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;
    int kind;
    int motion;
    int face;
    CalcUnitParam *param;
    Vector4 *pos;
    Actor *motionActor;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    kind = cmd->argument;
    if (x1_actor->moveState == 0) {
        switch (kind) {
        case 1:
            motion = 5;
            face = 0x3B;
            break;
        case 2:
            motion = 0x26;
            face = 0x3B;
            break;
        case 0: /* Kept as its own case, separate from the default. */
        default:
            motion = 4;
            face = 0x3A;
            break;
        }
        x1_unitMotSet(unit, motion);
        x1_unitFaceMotSet(unit, face);
        x1_sndSeTransPlay(unit, 2, kind + 1);
        x1_actor->moveState++;
    } else if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
        if (kind == 2 && x1_calcUPGet(unit)->posId < 4) {
            param = x1_calcUPGet(unit);
            param->posId += 3;
            pos = x1_dataPosTblGet(param->posId);
            motionActor = unit->x1_actor;
            motionActor->position.x = pos->x;
            motionActor->position.y = pos->y;
            motionActor->position.z = pos->z;
        }
        x1_unitMotStandSet(unit);
        if (x1_calcStatGet(unit, 1, 0x2000) != 0) {
            x1_unitFaceMotSet(unit, 0x37);
        } else {
            x1_unitFaceMotSet(unit, 0x35);
        }
        return x1_unitCmdNext(unit);
    }
    return 0;
}

/* Evasion: plays motion 0x1A, then stands the unit once that motion reaches its end. */
int x1_unitCmdEva(BattleUnit *unit) {
    BattleWork *x1_actor;
    Actor *motionActor;

    x1_actor = unit->work;
    if (x1_actor->moveState == 0) {
        x1_unitMotSet(unit, 0x1A);
        x1_actor->moveState++;
    } else {
        motionActor = unit->x1_actor;
        if (motionActor->animation.slot.flags & MOVE_FLAG_REACHED) {
            x1_unitMotStandSet(unit);
            return x1_unitCmdNext(unit);
        }
    }
    return 0;
}

/*
 * Defence: plays motion 0x1E, then, once it ends, motion 0x1C unless the
 * unit is guarding (ACTOR_FLAG_GUARD), and stands the unit when the last
 * motion ends.
 */
int x1_unitCmdDef(BattleUnit *unit) {
    BattleWork *x1_actor;

    x1_actor = unit->work;
    switch (x1_actor->moveState) {
    case 0:
        x1_unitMotSet(unit, 0x1E);
        x1_actor->moveState++;
        break;
    case 1:
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            if (!(x1_actor->flags & ACTOR_FLAG_GUARD)) {
                x1_unitMotSet(unit, 0x1C);
            }
            x1_actor->moveState++;
        }
        break;
    default:
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            x1_unitMotStandSet(unit);
            return x1_unitCmdNext(unit);
        }
        break;
    }
    return 0;
}

extern void x1_calcTurnEnd(BattleUnit *unit);
extern int x1_unitDeadSpecChk(BattleUnit *unit);

/*
 * Death sequence over several move states: the death motion and sound, a
 * reset of the stat masks that keeps three bits, and for enemies the removal
 * from the unit table once the death spec check passes.
 */
int x1_unitCmdDead(BattleUnit *unit) {
    BattleWork *x1_actor;
    int i;
    int statKeep2;
    int statKeep3;
    int statKeep7;

    x1_actor = unit->work;
    switch (x1_actor->moveState) {
    case 0:
        if (x1_actor->flags & ACTOR_FLAG_ENEMY) {
            x1_actor->flags = x1_actor->flags | ACTOR_FLAG_DEAD;
        }
        if (unit->work->flags & ACTOR_FLAG_GUARD) {
            x1_unitMotSet(unit, 0x1C);
            x1_actor->moveState++;
        } else {
            x1_actor->moveState = 2;
        }
        break;
    case 1:
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            x1_actor->moveState++;
        }
        break;
    case 2:
        x1_unitMotSet(unit, 6);
        x1_calcTurnEnd(unit);
        if (unit->work->flags & ACTOR_FLAG_ENEMY) {
            int se;

            if (x1_calcUPGet(unit)->flags & 0x1000) {
                se = 0x23;
            } else {
                se = (x1_calcUPGet(unit)->flags & 0x2000) ? 0x22 : 0x21;
            }
            x1_sndSysSePlay(se);
        }
        x1_sndSeTransPlay(unit, 2, 4);
        x1_actor->moveState++;
        break;
    case 3:
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            x1_actor->movePhaseTimer = 0;
            x1_actor->moveState++;
        }
        break;
    case 4:
        statKeep2 = x1_calcUPGet(unit)->statActiveMask[2] & 0x4000;
        statKeep3 = x1_calcUPGet(unit)->statActiveMask[3] & 0x800;
        statKeep7 = x1_calcUPGet(unit)->statActiveMask[7] & 7;
        /* Clears every stat mask, then restores the three kept bits. */
        for (i = 0; i < 8; i++) {
            x1_calcUPGet(unit)->statActiveMask[i] = 0;
        }
        x1_calcUPGet(unit)->statActiveMask[2] |= statKeep2;
        x1_calcUPGet(unit)->statActiveMask[3] |= statKeep3;
        x1_calcUPGet(unit)->statActiveMask[7] |= statKeep7;
        if (unit->work->flags & ACTOR_FLAG_ENEMY) {
            if (x1_unitDeadSpecChk(unit) != 0) {
                if (x1_unitTelOut(unit) != 0) {
                    x1_actor->moveState++;
                }
            } else {
                x1_actor->moveState++;
            }
        } else {
            x1_actor->moveState++;
        }
        break;
    case 5:
        x1_actor->flags = (x1_actor->flags & 0x61) | 0x80;
        if (unit->work->flags & ACTOR_FLAG_ENEMY) {
            x1_unitTblRemove(unit);
            if (x1_unitDeadSpecChk(unit) != 0) {
                x1_unitRemove(unit, 0);
            }
        } else {
            x1_actor->moveState++;
        }
        break;
    }
    return 0;
}

/* Returns 0 for the character ids listed in the switch and 1 for every other unit. */
int x1_unitDeadSpecChk(BattleUnit *unit) {
    short charaId;

    charaId = x1_calcUPGet(unit)->charaId;
    switch (charaId) {
    case 0xA2:
    case 0xAA:
    case 0xAB:
    case 0xB0:
    case 0xB2:
    case 0xB3:
    case 0xB4:
    case 0xB7: return 0;
    default: return 1;
    }
}

/*
 * Plays the queued motion (argument), then waits either for it to end
 * (extra == 0: the motion actor's MOVE_FLAG_REACHED) or for extra frames
 * of Actor.runFrameCounter.
 */
int x1_unitCmdMot(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        x1_unitMotSet(unit, cmd->argument);
        x1_actor->moveState++;
    } else if (cmd->extra == 0 ? (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) != 0
                               : cmd->extra == x1_actor->runFrameCounter) {
        x1_unitMotStandSet(unit);
        return x1_unitCmdNext(unit);
    }
    x1_unitMtdProc(unit);
    return 0;
}

extern const char x1_unitCmdTgtSetErrText[];

/*
 * Sets the target from the queued command's technique, target, item and mode.
 * When no target is found, prints an error and cancels the queued commands.
 */
int x1_unitCmdTgtSet(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;
    TgtCmd tgtCmd;
    BattleUnit *target;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState != 0) {
        return 0;
    }
    tgtCmd.tecId = cmd->argument;
    tgtCmd.target = x1_unitRefUnit(cmd->extra);
    tgtCmd.itmId = cmd->itmId;
    tgtCmd.mode = cmd->mode;
    target = x1_tgtFindFirst(unit, &tgtCmd);
    if (target != 0) {
        /* The work slot is loaded again here, not read through the cached
         * `actor`, as in the original. */
        unit->work->targetUnit = target;
        return x1_unitCmdNext(unit);
    }
    printf(x1_unitCmdTgtSetErrText);
    x1_cmdListCansel(unit);
    x1_unitCmdClear(unit);
    return x1_unitCmdNext(unit);
}

/*
 * Turns the unit toward its target. Move state 0 picks the target point: the
 * target unit for cmd[0] 15, a position-table entry for 16, otherwise the
 * average of the living units on the other side. unitCmdTurnSub then rotates
 * the unit, and the command ends when that turn is done. The original was
 * declared void and the handler table read whatever its last call returned:
 * unitCmdNext's result, or unitCmdTurnSub's 0 while the turn goes on, which is
 * what this version returns.
 */
int x1_unitCmdTurn(BattleUnit *unit) {
    BattleWork *x1_actor;
    BattleWork *w;
    CmdEntry *cmd;
    Vector4 *tgt;
    struct {
        BattleUnit **p;
    } tb;
    BattleUnit *u;
    Actor *m;
    int count;
    int i;
    int n;
    int idx;
    float f;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    w = unit->work;
    tgt = unitWorkTurnTarget(w);
    if (x1_actor->moveState == 0) {
        if (cmd->selector == 15) {
            if (unit == w->targetUnit) {
                return x1_unitCmdNext(unit);
            }
            m = w->targetUnit->x1_actor;
            idx = 0;
            tgt->x = m->position.x;
            tgt->z = m->position.z;
        } else if (cmd->selector == 16) {
            idx = cmd->argument;
            tgt->x = ((Vector4 *)x1_dataPosTblGet(idx))->x;
            tgt->z = ((Vector4 *)x1_dataPosTblGet(idx))->z;
        } else {
            n = 0;
            idx = 0;
            tgt->x = tgt->z = 0.0f;
            count = x1_unitTblGet((((int)w->flags >> 6) ^ 1) & 1, &tb.p);
            for (i = 0; i < count; i++) {
                u = tb.p[i];
                if (u != 0) {
                    n++;
                    tgt->x += u->x1_actor->position.x;
                    tgt->z += u->x1_actor->position.z;
                }
            }
            if (n > 0) {
                f = n;
                tgt->x = zgs_console_div(tgt->x, f);
                tgt->z = zgs_console_div(tgt->z, f);
            }
        }
        if (idx < 0) {
            tgt->x = -tgt->x;
        }
        x1_actor->movePhaseTimer = 0;
        x1_actor->moveState++;
    }
    if (x1_unitCmdTurnSub(unit, 0) != 0) {
        return x1_unitCmdNext(unit);
    }
    return 0;
}

extern void x1_unitSetInterp(BattleUnit *unit);
extern void x1_unitSetInterpTime(BattleUnit *unit, float time);

/*
 * Rotates the unit's yaw toward its turn target, at a rate set by the size
 * class; mode 0 also sets the interpolation time and the turn motion. Returns
 * 1 when the turn is complete.
 */
int x1_unitCmdTurnSub(BattleUnit *unit, int mode) {
    BattleWork *x1_actor;
    Actor *m;
    CalcUnitParam *param;
    Vector4 *dst;
    Vector4 *tgt;
    float rate;
    float d;
    float nd;
    int done;

    done = 0;
    rate = 0.0f;
    x1_actor = unit->work;
    m = unit->x1_actor;
    param = x1_calcUPGet(unit);
    tgt = unitWorkTurnTarget(unit->work);
    dst = unitWorkTurnDst(unit->work);
    if (x1_actor->movePhaseTimer == 0) {
        if (tgt->x == m->position.x && tgt->z == m->position.z) {
            dst->y = param->defaultYaw;
        } else {
            dst->y = atan2f(tgt->x - m->position.x, tgt->z - m->position.z);
        }
        if (dst->y < 0.0f) {
            dst->y += 6.2831855f;
        }
        tgt->y = dst->y - m->rotation.y;
        if (tgt->y == 0.0f) {
            return 1;
        }
        if (mode == 0) {
            if (x1_calcUPGet(unit)->sizeClass >= 2 && (x1_calcUPGet(unit)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
                                                    x1_calcUPGet(unit)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_END)) {
                rate = 16.0f;
            } else {
                rate = 5.0f;
            }
        } else {
            if (x1_calcUPGet(unit)->sizeClass >= 2 && (x1_calcUPGet(unit)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
                                                    x1_calcUPGet(unit)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_END)) {
                rate = 10.0f;
            } else {
                rate = 5.0f;
            }
        }
        /* Takes the shorter way round the circle. */
        if (tgt->y < 0.0f) {
            nd = -tgt->y;
            if (nd > 3.1415927f) {
                goto wrap;
            }
        } else if (tgt->y > 3.1415927f) {
        wrap:
            if (tgt->y < 0.0f) {
                tgt->y = tgt->y + 6.2831855f;
                dst->y = dst->y + 6.2831855f;
            } else {
                tgt->y = tgt->y - 6.2831855f;
                dst->y = ZGS_DOUBLE_TO_FLOAT(dst->y + 6.2831854820251465);
            }
        }
        tgt->y = zgs_console_div(tgt->y, rate);
        if (mode == 0) {
            if (x1_calcUPGet(unit)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
                x1_calcUPGet(unit)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_END) {
                x1_unitSetInterp(unit);
                x1_unitSetInterpTime(unit, rate * 0.033333335f);
            }
            d = m->rotation.y - dst->y;
            if (d < 0.0f) {
                d = -d;
                if (d > 0.000001f) {
                    goto mot;
                }
            } else if (d > 0.000001f) {
            mot:
                if (x1_calcUPGet(unit)->sizeClass >= 2) {
                    x1_unitMotSet(unit, 0x17);
                }
            }
        }
        x1_actor->movePhaseTimer++;
    } else {
        if (m->rotation.y != dst->y) {
            d = m->rotation.y + tgt->y;
            m->rotation.y = d;
            if ((tgt->y > 0.0f && dst->y < m->rotation.y) || (tgt->y < 0.0f && m->rotation.y < dst->y)) {
                goto snap;
            }
            d = m->rotation.y - dst->y;
            if (d < 0.0f) {
                d = -d;
                if (d <= 0.000001f) {
                    goto snap;
                }
            } else if (d <= 0.000001f) {
            snap:
                m->rotation.y = dst->y;
                goto set;
            }
        } else {
        set:
            done = 1;
        }
        if (mode == 0 && done) {
            x1_unitSetInterpTime(unit, 0.26666668f);
        }
    }
    return done;
}

/*
 * Starts a turn toward cmdTarget; mode 1 turns away: the target is mirrored
 * through the unit's own position.
 */
void x1_unitCmdTurnSubInit(BattleUnit *unit, int mode) {
    Actor *motion = unit->x1_actor;
    BattleWork *work = unit->work;
    Vector4 *tgt = unitWorkTurnTarget(work);
    float dx;
    float dz;

    work->movePhaseTimer = 0;
    *tgt = work->cmdTarget.vector;
    if (mode == 1) {
        dx = tgt->x - motion->position.x;
        dz = tgt->z - motion->position.z;
        tgt->x = motion->position.x - dx;
        tgt->z = motion->position.z - dz;
    }
}

extern float x1_unitCmdLenGet(BattleUnit *unit);

/* Format for the error printed when unitCmdMoveCha gets an unknown move kind. */
extern const char x1_unitCmdMoveChaErrText[];

/*
 * Starts the move for the unit's moveKindId. Kind 0 jumps over short distances
 * and walks over long ones; the other kinds each select their own movement
 * command. An unknown kind prints an error.
 */
int x1_unitCmdMoveCha(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;
    float len;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    x1_unitCmdDstSet(unit, 3, 0);
    len = x1_unitCmdLenGet(unit);
    x1_actor->movePhase = 0;
    switch (x1_calcUPGet(unit)->moveKindId) {
    case 0:
        if (len <= 255.0f) {
            x1_unitCmdVASet(unit, 3, 0);
            cmd->selector = 0x17;
            x1_unitCmdMoveChaJump(unit);
        } else {
            cmd->selector = 0x13;
            x1_unitCmdMoveChaNorm(unit);
        }
        break;
    case 1:
        x1_unitCmdVASet(unit, 3, 0);
        cmd->selector = 0x17;
        x1_unitCmdMoveChaJump(unit);
        break;
    case 3:
        cmd->selector = 0x19;
        x1_unitCmdMoveChaHover(unit);
        break;
    case 4:
        cmd->selector = 0x1B;
        x1_unitCmdMoveChaWarp(unit);
        break;
    case 5:
        cmd->selector = 0x1D;
        x1_unitCmdMoveChaJump2(unit);
        break;
    case 2:
    case 6:
        x1_unitCmdVASet(unit, 1, 0);
        cmd->selector = 0x15;
        x1_unitCmdMoveChaRun(unit);
        break;
    case 7:
        x1_unitCmdVASet(unit, 9, 0);
        cmd->selector = 0x1F;
        x1_unitCmdMoveChaHover2(unit);
        break;
    case 8:
        cmd->selector = 0x21;
        x1_unitCmdMoveChaFloat(unit);
        break;
    case 9:
        x1_unitCmdVASet(unit, 9, 0);
        cmd->selector = 0x23;
        x1_unitCmdMoveChaHover3(unit);
        break;
    default: printf(x1_unitCmdMoveChaErrText, x1_calcUPGet(unit)->moveKindId); break;
    }
    return 0;
}


/*
 * Restores the default yaw and moves on to the next command. Mode 1 saves the
 * queued position index and stands the unit; any other mode sets the
 * destination and direction first.
 */
int x1_unitCmdMoveNext(BattleUnit *unit, int mode) {
    Actor *x1_actor;
    CmdEntry *cmdEntry;

    x1_actor = unit->x1_actor;
    cmdEntry = x1_unitCmdPtrGet(unit);
    x1_actor->rotation.y = x1_calcUPGet(unit)->defaultYaw;
    if (mode == 1) {
        x1_calcUPGet(unit)->posId = (s16)cmdEntry->argument;
    } else {
        x1_unitCmdDstSet(unit, 0, 0);
        x1_unitCmdDirSet(unit);
    }
    if (mode == 1) {
        x1_unitMotStandSet(unit);
    }
    return x1_unitCmdNext(unit);
}

/*
 * unitCmdLenGet returns the distance that unitCmdMoveChaNorm, unitCmdMoveChaJump2
 * and unitCmdMovePosNorm pass on to unitCmdDivSet.
 */
extern void x1_unitCmdDivSet(BattleUnit *unit, float distance, float step);

/*
 * A run up to the target unit, then a jump onto it: step 0 passes
 * unitCmdDivSet the distance and that distance less 255.0f as the step; step 1
 * waits for the run, step 2 starts the jump, and the last step waits for it to
 * land.
 */
int x1_unitCmdMoveChaNorm(BattleUnit *unit) {
    BattleWork *x1_actor;
    float length;

    x1_actor = unit->work;
    switch (x1_actor->moveState) {
    case 0:
        length = x1_unitCmdLenGet(unit);
        x1_unitCmdDivSet(unit, length, length - 255.0f);
        x1_unitCmdVASet(unit, 1, 0);
        x1_unitCmdRun(unit, 1, 2);
        x1_actor->moveState++;
        break;
    case 1:
        if (x1_unitCmdRun(unit, 1, 2) != 0) {
            x1_actor->moveState++;
        }
        break;
    case 2:
        x1_actor->movePhase = 0;
        x1_unitCmdDstSet(unit, 3, 0);
        x1_unitCmdVASet(unit, 3, 0);
        x1_unitCmdJump(unit, 3, 0, 0);
        x1_actor->moveState++;
        break;
    default:
        if (x1_unitCmdJump(unit, 3, 0, 0) != 0) {
            x1_unitCmdMoveNext(unit, 0);
        }
        break;
    }
    return 0;
}

int x1_unitCmdMoveChaRun(BattleUnit *unit) {
    if (x1_unitCmdRun(unit, 1, 0) != 0) {
        x1_unitCmdMoveNext(unit, 0);
    }
    return 0;
}

int x1_unitCmdMoveChaJump(BattleUnit *unit) {
    if (x1_unitCmdJump(unit, 3, 0, 0) != 0) {
        x1_unitCmdMoveNext(unit, 0);
    }
    return 0;
}

int x1_unitCmdMoveChaHover(BattleUnit *unit) {
    if (x1_unitCmdHover(unit, 5, 0) != 0) {
        x1_unitCmdMoveNext(unit, 0);
    }
    return 0;
}

int x1_unitCmdMoveChaWarp(BattleUnit *unit) {
    if (x1_unitCmdWarp(unit, 7, 0) != 0) {
        x1_unitCmdMoveNext(unit, 0);
    }
    return 0;
}

/*
 * A three-hop jump to the command's target: step 0 stores distance / 3 in
 * hopLength and passes unitCmdDivSet the whole distance and hopLength as the
 * step; steps 1..3 each wait for unitCmdJump to land, then aim the next hop,
 * passing the remaining distance with hopLength as the step, or the remaining
 * distance itself on the last hop. The step after the last hop finishes the
 * move. The work slot is read again after unitCmdPtrGet, as in the original.
 * hops stays an int rather than a 3.0f literal, which the original converts
 * at the division.
 */
int x1_unitCmdMoveChaJump2(BattleUnit *unit) {
    BattleWork *x1_actor;
    float *hopLength;
    int hops;
    float length;

    hops = 3;
    x1_actor = unit->work;
    x1_unitCmdPtrGet(unit);
    hopLength = unitWorkHopLength(unit->work);
    if (x1_actor->moveState == 0) {
        length = x1_unitCmdLenGet(unit);
        *hopLength = zgs_console_div(length, hops);
        x1_unitCmdDivSet(unit, length, *hopLength);
        x1_unitCmdVASet(unit, 3, 0);
        x1_actor->moveState++;
    } else if (x1_actor->moveState > hops) {
        x1_unitCmdMoveNext(unit, 0);
    } else if (x1_unitCmdJump(unit, 3, 2, 0) != 0) {
        x1_actor->movePhase = 0;
        x1_unitCmdDstSet(unit, 3, 0);
        length = x1_unitCmdLenGet(unit);
        x1_unitCmdDivSet(unit, length, x1_actor->moveState == hops ? length : *hopLength);
        x1_unitCmdVASet(unit, 3, 0);
        x1_actor->moveState++;
    }
    return 0;
}

int x1_unitCmdMoveChaHover2(BattleUnit *unit) {
    if (x1_unitCmdJump(unit, 9, 0, 0) != 0) {
        x1_unitCmdMoveNext(unit, 0);
    }
    return 0;
}

int x1_unitCmdMoveChaFloat(BattleUnit *unit) {
    if (x1_unitCmdFloat(unit, 0xB, 0) != 0) {
        x1_unitCmdMoveNext(unit, 0);
    }
    return 0;
}

int x1_unitCmdMoveChaHover3(BattleUnit *unit) {
    if (x1_unitCmdJump(unit, 0xD, 0, 0) != 0) {
        x1_unitCmdMoveNext(unit, 0);
    }
    return 0;
}

extern void x1_unitCmdDstSet(BattleUnit *unit, int cmdId, int mode);
extern int x1_unitCmdMovePosNorm(BattleUnit *unit);
extern int x1_unitCmdMovePosRun(BattleUnit *unit);
extern int x1_unitCmdMovePosJump(BattleUnit *unit);
extern int x1_unitCmdMovePosHover(BattleUnit *unit);
extern int x1_unitCmdMovePosWarp(BattleUnit *unit);
extern int x1_unitCmdMovePosHover2(BattleUnit *unit);
extern int x1_unitCmdMovePosFloat(BattleUnit *unit);
extern int x1_unitCmdMovePosHover3(BattleUnit *unit);

/*
 * Starts a move toward a position, chosen by the unit's moveKindId. Kind 0
 * jumps for short distances and uses the normal move for long ones. An
 * unknown kind prints an error.
 */
int x1_unitCmdMovePos(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;
    float len;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    x1_unitCmdDstSet(unit, 4, 1);
    len = x1_unitCmdLenGet(unit);
    x1_actor->movePhase = 0;
    switch (x1_calcUPGet(unit)->moveKindId) {
    case 0:
        if (!(len <= 255.0f)) {
            cmd->selector = 0x14;
            x1_unitCmdMovePosNorm(unit);
        } else {
            goto block_10;
        }
        break;
    case 2:
        x1_unitCmdVASet(unit, 2, 0);
        cmd->selector = 0x16;
        x1_unitCmdMovePosRun(unit);
        break;
    case 3:
        cmd->selector = 0x1A;
        x1_unitCmdMovePosHover(unit);
        break;
    case 4:
        cmd->selector = 0x1C;
        x1_unitCmdMovePosWarp(unit);
        break;
    case 5:
        cmd->selector = 0x1E;
        x1_unitCmdMovePosJump(unit);
        break;
    case 1:
    case 6:
    block_10:
        x1_unitCmdVASet(unit, 4, 0);
        cmd->selector = 0x18;
        x1_unitCmdMovePosJump(unit);
        break;
    case 7:
        x1_unitCmdVASet(unit, 0xA, 0);
        cmd->selector = 0x20;
        x1_unitCmdMovePosHover2(unit);
        break;
    case 8:
        cmd->selector = 0x22;
        x1_unitCmdMovePosFloat(unit);
        break;
    case 9:
        x1_unitCmdVASet(unit, 0xA, 0);
        cmd->selector = 0x24;
        x1_unitCmdMovePosHover3(unit);
        break;
    default: printf("** unitCmdMovePos: err -> %d\n", x1_calcUPGet(unit)->moveKindId); break;
    }
    return 0;
}

/*
 * Step 0 parks the queued command's argument word in Actor.targetUnit for the
 * jump and passes unitCmdDivSet the distance with 255.0f as the step. Step 2
 * writes the word back into the command before the run's unitCmdDstSet reads it.
 */
int x1_unitCmdMovePosNorm(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    switch (x1_actor->moveState) {
    case 0:
        unitSideGet(unit)->parkedArgument = cmd->argument;
        x1_unitCmdDivSet(unit, x1_unitCmdLenGet(unit), 255.0f);
        x1_unitCmdVASet(unit, 4, 0);
        x1_unitCmdJump(unit, 4, 2, 0);
        x1_actor->moveState++;
        break;
    case 1:
        if (x1_unitCmdJump(unit, 4, 2, 0) != 0) {
            x1_actor->moveState++;
        }
        break;
    case 2:
        x1_actor->movePhase = 0;
        cmd->argument = unitSideGet(unit)->parkedArgument;
        x1_unitCmdDstSet(unit, 2, 1);
        x1_unitCmdVASet(unit, 2, 0);
        x1_unitCmdDirSet(unit);
        x1_unitCmdRun(unit, 2, 1);
        x1_actor->moveState++;
        break;
    case 3:
        if (x1_unitCmdRun(unit, 2, 1) != 0) {
            x1_unitCmdMoveNext(unit, 1);
        }
        break;
    }
    return 0;
}

int x1_unitCmdMovePosRun(BattleUnit *unit) {
    if (x1_unitCmdRun(unit, 2, 1) != 0) {
        x1_unitCmdMoveNext(unit, 1);
    }
    return 0;
}

int x1_unitCmdMovePosJump(BattleUnit *unit) {
    if (x1_unitCmdJump(unit, 4, 1, 0) != 0) {
        x1_unitCmdMoveNext(unit, 1);
    }
    return 0;
}

int x1_unitCmdMovePosHover(BattleUnit *unit) {
    if (x1_unitCmdHover(unit, 6, 1) != 0) {
        x1_unitCmdMoveNext(unit, 1);
    }
    return 0;
}

int x1_unitCmdMovePosWarp(BattleUnit *unit) {
    if (x1_unitCmdWarp(unit, 8, 1) != 0) {
        x1_unitCmdMoveNext(unit, 1);
    }
    return 0;
}

int x1_unitCmdMovePosHover2(BattleUnit *unit) {
    if (x1_unitCmdJump(unit, 0xA, 1, 0) != 0) {
        x1_unitCmdMoveNext(unit, 1);
    }
    return 0;
}

int x1_unitCmdMovePosFloat(BattleUnit *unit) {
    if (x1_unitCmdFloat(unit, 0xC, 1) != 0) {
        x1_unitCmdMoveNext(unit, 1);
    }
    return 0;
}

int x1_unitCmdMovePosHover3(BattleUnit *unit) {
    if (x1_unitCmdJump(unit, 0xE, 1, 0) != 0) {
        x1_unitCmdMoveNext(unit, 1);
    }
    return 0;
}

/*
 * unitCmdDirAdj reads the position-table index at calcUPGet(unit)+0x44 as a
 * signed half: a negative index flips the side of the target that the offset
 * is placed on.
 */

void x1_unitCmdDirAdj(BattleUnit *unit, int cmdId, int flip) {
    BattleWork *x1_actor = unit->work;
    Actor *motionActor = unit->x1_actor;
    Vector4 *target = &x1_actor->cmdTarget.vector;
    float offset = !flip ? -1.0f : 1.0f;

    if (x1_calcUPGet(unit)->posId < 0) {
        offset = -offset;
    }
    motionActor->rotation.y = atan2f(target->x + offset - motionActor->position.x, target->z - motionActor->position.z);
    if (cmdId == 4 || cmdId == 2 || cmdId == 6 || cmdId == 0xA || cmdId == 0xE) {
        motionActor->rotation.y += 3.14159274f;
    }
}

/*
 * Moves the unit along the root-motion curve of its current step motion: the
 * per-frame offset is the curve's value at the motion actor's motionFrame less
 * the previous frame's, clamped to the distance left to the command target.
 * The target is blended by unitCmdDivSet, copied into the motion actor's
 * position and then restored. The calcUPGet call before the curve read has an
 * unused result, as in the original.
 */
static float adjCurveRead(const float *curve, int index);

void x1_unitCmdPosAdj(BattleUnit *unit, int cmdId) {
    BattleWork *x1_actor;
    Actor *motionActor;
    UnitVector *target;
    int frame;
    int index;
    UnitPosAdj *table;
    int i;
    int motion;
    float *curve;
    float offset;
    float length;
    UnitVector savedTarget;

    x1_actor = unit->work;
    motionActor = unit->x1_actor;
    target = &x1_actor->cmdTarget;
    frame = x1_actorBattle(motionActor)->motionFrame;
    index = 0;
    if (!(x1_actor->flags & ACTOR_FLAG_ENEMY) && !(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) &&
        (x1_calcUPGet(unit)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
         x1_calcUPGet(unit)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_END)) {
        table = x1_adjTblPl;
        for (i = 0; table[i].charaId != 0; i++) {
            if (table[i].charaId == x1_calcUPGet(unit)->charaId) {
                index = i;
                break;
            }
        }
    } else {
        table = x1_adjTblEn;
        for (i = 0; table[i].charaId != 0; i++) {
            if (table[i].charaId == x1_calcUPGet(unit)->charaId) {
                index = i;
                break;
            }
        }
    }
    motion = x1_unitMotGet(unit);
    if (motion == 0xD) {
        curve = table[index].front1;
    } else if (motion == 0x11 || motion == 0xF) {
        curve = table[index].front5;
    } else if (motion == 0x12) {
        curve = table[index].back1;
    } else if (motion == 0x16 || motion == 0x14) {
        curve = table[index].back5;
    } else {
        return;
    }
    if (curve == 0) {
        return;
    }
    x1_calcUPGet(unit);
    offset = adjCurveRead(curve, frame);
    if (frame != 0) {
        offset -= adjCurveRead(curve, frame - 1);
    }
    savedTarget = *target;
    length = x1_unitCmdLenGet(unit);
    if (length < offset) {
        offset = length;
    }
    x1_unitCmdDivSet(unit, length, offset);
    motionActor->position.x = target->vector.x;
    motionActor->position.z = target->vector.z;
    *target = savedTarget;
}

extern int x1_unitCmdTurnSub(BattleUnit *unit, int mode);
extern void x1_unitCmdTurnSubInit(BattleUnit *unit, int mode);
extern void x1_unitCmdDirAdj(BattleUnit *unit, int cmdId, int flip);
extern int x1_unitCmdMoveCalc(BattleUnit *unit, int freeX, int freeY, int freeZ);

/*
 * Runs the unit toward cmdTarget in three move phases: turn (cmdId 1 uses
 * motion 0xD, other ids use the backward motion 0x12), run the last stretch
 * with a step limited by size class, then stand facing the target. Returns 1
 * when the run is finished.
 */
int x1_unitCmdRun(BattleUnit *unit, int cmdId, int flip) {
    BattleWork *x1_actor;
    Actor *motionActor;
    Vector4 *cmdTgt;
    float *saved;
    int motionId;
    int seKind;
    int turnMode;
    float stepLimit;
    float len;

    x1_actor = unit->work;
    motionActor = unit->x1_actor;
    cmdTgt = &x1_actor->cmdTarget.vector;
    saved = unitWorkSavedTarget(x1_actor);

    switch (x1_actor->movePhase) {
    case 0:
        if (cmdId == 1) {
            motionId = 0xD;
            seKind = 1;
            turnMode = 0;
        } else {
            motionId = 0x12;
            seKind = 3;
            turnMode = 1;
        }
        x1_unitMotSet(unit, motionId);
        /* The target is saved here and restored after the run step. */
        saved[0] = cmdTgt->x;
        saved[1] = cmdTgt->y;
        saved[2] = cmdTgt->z;
        x1_sndSeTransPlay(unit, 1, seKind);
        x1_actor->movePhase++;
        x1_unitCmdTurnSubInit(unit, turnMode);
        /* fall through */
    case 1:
        x1_unitCmdTurnSub(unit, 1);
        if (unit->work->runFrameCounter % 3 == 0) {
            x1_decoEffCall(unit, 0x65);
        }
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            x1_unitMotSet(unit, (cmdId == 1) ? 0xE : 0x13);
            stepLimit = 0.8f;
            if (x1_calcUPGet(unit)->sizeClass != 0) {
                stepLimit = 1.0f;
                if (x1_calcUPGet(unit)->sizeClass != 1) {
                    stepLimit = 1.5f;
                }
            }
            len = x1_unitCmdLenGet(unit);
            if (len < stepLimit) {
                stepLimit = len;
            }
            x1_unitCmdDivSet(unit, len, stepLimit);
            motionActor->position.x = cmdTgt->x;
            motionActor->position.z = cmdTgt->z;
            cmdTgt->x = saved[0];
            cmdTgt->y = saved[1];
            cmdTgt->z = saved[2];
            x1_unitCmdVASet(unit, cmdId, 0);
            x1_actor->movePhase++;
        }
        break;
    case 2:
        x1_unitCmdDirAdj(unit, cmdId, flip);
        if (unit->work->runFrameCounter % 3 == 0) {
            x1_decoEffCall(unit, 0x65);
        }
        if (x1_unitCmdMoveCalc(unit, 0, 0, 0) != 0) {
            x1_sndSeTransPlay(unit, 1, ((cmdId ^ 1) == 0) ? 2 : 4);
            x1_unitMotStandSet(unit);
            return 1;
        }
        break;
    }
    return 0;
}

/*
 * Moves the unit toward cmdTarget through move phases 0 to 5, choosing motions
 * and sounds from cmdId; faceFlag 0 enables the direction updates.
 * Returns 1 when the jump is finished.
 */
int x1_unitCmdJump(BattleUnit *unit, int cmdId, int flip, int faceFlag) {
    BattleWork *work = unit->work;
    Vector4 *cmdTgt = &work->cmdTarget.vector;
    float *saved = unitWorkSavedTarget(work);
    Actor *motionActor = unit->x1_actor;
    int mot;
    int snd;
    int pre;
    int dir;
    float f20;
    float len;

    switch (work->movePhase) {
    case 0:
    case 1:
        /* While motion 2 plays, switch to motion 1 and wait nine frames. */
        if (work->movePhase == 0) {
            if (x1_unitMotGet(unit) == 2) {
                x1_unitMotSet(unit, 1);
                work->movePhase++;
                goto _sw_end;
            }
            work->movePhase += 2;
        } else {
            if ((int)((motionActor->animation.slot.frame / 0.033333335f) + 0.5f) >= 9) {
                work->movePhase = work->movePhase + 1;
            } else {
                goto _sw_end;
            }
        }
        /* fallthrough */
    case 2:
        if (cmdId == 3 || cmdId == 9 || cmdId == 0xD) {
            mot = 0xD;
            snd = 1;
            dir = 0;
        } else {
            mot = 0x12;
            snd = 3;
            dir = 1;
        }
        x1_unitMotSet(unit, mot);
        work->movePhase++;
        saved[0] = cmdTgt->x;
        saved[1] = cmdTgt->y;
        saved[2] = cmdTgt->z;
        x1_decoEffCall(unit, 0x65);
        x1_sndSeTransPlay(unit, 1, snd);
        x1_unitCmdTurnSubInit(unit, dir);
        /* fallthrough */
    case 3:
        x1_unitCmdTurnSub(unit, 1);
        if (!(unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED)) {
            goto block_62;
        }
        if (cmdId == 3 || cmdId == 9 || cmdId == 0xD) {
            mot = 0xE;
        } else {
            mot = 0x13;
        }
        x1_unitMotSet(unit, mot);
        f20 = 1.0f;
        if (x1_calcUPGet(unit)->sizeClass < 2) {
            f20 = 0.8f;
        }
        len = x1_unitCmdLenGet(unit);
        if ((unsigned)(cmdId - 0xD) < 2U) {
            /* A unit on its target has length 0: the console's 1 / 0 is the largest float. */
            unit->x1_actor->animation.slot.speed = zgs_console_mul(zgs_console_div(1.0f, len / 10.0f), 0.033333335f);
        }
        if (len < f20) {
            f20 = len;
        }
        x1_unitCmdDivSet(unit, len, f20);
        motionActor->position.x = cmdTgt->x;
        work->movePhase++;
        motionActor->position.z = cmdTgt->z;
        goto _sw_end;
    case 4:
        /* Restores the saved target, then sets the approach step. */
        cmdTgt->x = saved[0];
        cmdTgt->y = saved[1];
        cmdTgt->z = saved[2];
        f20 = 1.0f;
        if (x1_calcUPGet(unit)->sizeClass < 2) {
            f20 = 0.8f;
        }
        len = x1_unitCmdLenGet(unit);
        if (len < f20) {
            f20 = len;
        } else {
            f20 = len - f20;
        }
        x1_unitCmdDivSet(unit, len, f20);
        x1_unitCmdVASet(unit, cmdId, 0);
        x1_unitCmdMoveCalc(unit, 0, 1, 0);
        mot = (cmdId == 3 || cmdId == 9) ? 0xF : 0x14;
        if ((unsigned)(cmdId - 0xD) >= 2U) {
            x1_unitSetInterp(unit);
            x1_unitMotSet(unit, mot);
        }
        work->movePhase++;
        goto _sw_end;
    case 5:
        if (faceFlag == 0) {
            x1_unitCmdDirAdj(unit, cmdId, flip);
        }
        pre = (motionActor->velocity.y < 0.0f) ? -1 : 1;
        if (x1_unitCmdMoveCalc(unit, 0, 1, 0) != 0) {
            if (cmdId == 3 || cmdId == 9) {
                mot = 0x11;
                snd = 2;
            } else {
                mot = 0x16;
                snd = 4;
            }
            if (cmdId == 0xD) {
                mot = 0xF;
                snd = 2;
            } else if (cmdId == 0xE) {
                mot = 0x14;
                snd = 4;
            }
            x1_unitMotSet(unit, mot);
            unit->x1_actor->animation.slot.speed = 0.033333335f;
            work->movePhase++;
            cmdTgt->x = saved[0];
            cmdTgt->y = saved[1];
            cmdTgt->z = saved[2];
            x1_decoEffCall(unit, 0x65);
            x1_sndSeTransPlay(unit, 1, snd);
        block_62:
            x1_unitCmdPosAdj(unit, cmdId);
            break;
        }
        if ((unsigned)(cmdId - 3) < 2U) {
            if (pre != ((motionActor->velocity.y < 0.0f) ? -1 : 1)) {
                goto motion;
            }
        }
        if ((unsigned)(cmdId - 9) >= 2U) {
            goto _sw_end;
        }
        if ((int)*unitWorkPathLengthA(unit->work) != (int)(*unitWorkPathLengthB(unit->work) * 0.5f)) {
            goto _sw_end;
        }
    motion:
        mot = (cmdId == 3 || cmdId == 9) ? 0x10 : 0x15;
        x1_unitSetInterp(unit);
        x1_unitMotSet(unit, mot);
        goto _sw_end;
    default:
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            motionActor->position.x = saved[0];
            motionActor->position.y = saved[1];
            motionActor->position.z = saved[2];
            x1_unitSetInterpTime(unit, 0.26666668f);
            return 1;
        }
        if (faceFlag == 0) {
            x1_unitCmdDirAdj(unit, cmdId, flip);
        }
        x1_unitCmdPosAdj(unit, cmdId);
        break;
    }
_sw_end:
    return 0;
}

static CalcSpline sSp;

/*
 * Hovers the unit toward cmdTarget: turns to face it, moves along the sSp
 * spline, then settles on the target. Returns 1 when the hover is finished.
 */
int x1_unitCmdHover(BattleUnit *unit, int cmdId, int flip) {
    BattleWork *work = unit->work;
    Actor *motionActor = unit->x1_actor;
    Vector4 *cmdTgt = &work->cmdTarget.vector;
    int motionId;
    int seKind;
    int turnMode;

    switch (work->movePhase) {
    case 0:
        if (cmdId == 5) {
            motionId = 0xD;
            seKind = 1;
            turnMode = 0;
        } else {
            motionId = 0x12;
            seKind = 3;
            turnMode = 1;
        }
        x1_unitMotSet(unit, motionId);
        x1_sndSeTransPlay(unit, 1, seKind);
        x1_decoEffCall(unit, 0x65);
        work->movePhase++;
        x1_unitCmdTurnSubInit(unit, turnMode);
        /* fallthrough */
    case 1:
        x1_unitCmdTurnSub(unit, 1);
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            x1_unitMotSet(unit, (cmdId == 5) ? 0xE : 0x13);
            x1_unitCmdVASet(unit, cmdId, 0);
            work->movePhase++;
        }
        return 0;
    case 2:
        x1_unitCmdDirAdj(unit, cmdId, flip);
        if (x1_calcSpline(&sSp, &motionActor->position, 3) != 0) {
            work->movePhase++;
        }
        if (cmdId == 5) {
            if (x1_unitMotGet(unit) != 0xF) {
                x1_unitSetInterp(unit);
                x1_unitMotSet(unit, 0xF);
            }
        } else if (x1_unitMotGet(unit) != 0x14) {
            x1_unitSetInterp(unit);
            x1_unitMotSet(unit, 0x14);
        }
        return 0;
    default:
        if (motionActor->animation.slot.flags & MOVE_FLAG_REACHED) {
            motionActor->position.x = cmdTgt->x;
            motionActor->position.z = cmdTgt->z;
            x1_unitSetInterpTime(unit, 0.26666668f);
            x1_decoEffCall(unit, 0x65);
            return 1;
        }
        x1_unitCmdDirAdj(unit, cmdId, flip);
        return 0;
    }
}

/*
 * Floats the unit toward cmdTarget: turns to face it, lowers the motion actor
 * by a fixed offset, follows the sSp spline and then settles on the target.
 * Returns 1 when finished.
 */
int x1_unitCmdFloat(BattleUnit *unit, int cmdId, int flip) {
    BattleWork *work = unit->work;
    Actor *motionActor = unit->x1_actor;
    Vector4 *cmdTgt = &work->cmdTarget.vector;
    int turnMode;
    int m0;
    int m3;
    float y;
    float yOffset;
    int floatMotion;

    switch (work->movePhase) {
    case 0:
        if (cmdId == 0xB) {
            m0 = 0xD;
            turnMode = 0;
        } else {
            m0 = 0x12;
            turnMode = 1;
        }
        x1_unitMotSet(unit, m0);
        work->movePhase++;
        x1_unitCmdTurnSubInit(unit, turnMode);
        /* fallthrough */
    case 1:
        x1_unitCmdTurnSub(unit, 1);
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            motionActor->position.x += motionActor->rootTranslation.x;
            motionActor->position.z += motionActor->rootTranslation.z;
            if (cmdId == 0xB) {
                y = motionActor->position.y;
                yOffset = 1.3f;
                floatMotion = 0xE;
                motionActor->position.y = y - yOffset;
            } else {
                y = motionActor->position.y;
                floatMotion = 0x13;
                yOffset = 0.8f;
                motionActor->position.y = y - yOffset;
            }
            x1_unitMotSet(unit, floatMotion);
            unit->x1_actor->animation.slot.flags &= ~8;
            unit->x1_actor->animation.slot.speed =
                zgs_console_mul(zgs_console_div(1.0f, x1_unitCmdLenGet(unit) / 10.0f), 0.033333335f);
            x1_unitCmdVASet(unit, cmdId, 0);
            work->movePhase++;
        }
        break;
    case 2:
        if (cmdId == 0xB) {
            x1_unitCmdDirAdj(unit, cmdId, flip);
        }
        if (x1_calcSpline(&sSp, &motionActor->position, 3) != 0) {
            work->movePhase++;
        }
        break;
    case 3:
        m3 = 0x14;
        if (cmdId == 0xB) {
            m3 = 0xF;
        }
        x1_unitMotSet(unit, m3);
        unit->x1_actor->animation.slot.speed = 0.033333335f;
        motionActor->position.y = 0.0f;
        motionActor->position.x += motionActor->rootTranslation.x;
        work->movePhase++;
        motionActor->position.z += motionActor->rootTranslation.z;
        break;
    default:
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            motionActor->position.x = cmdTgt->x;
            motionActor->position.z = cmdTgt->z;
            x1_unitSetInterpTime(unit, 0.26666668f);
            return 1;
        }
        break;
    }
    return 0;
}

/*
 * Warps the unit to cmdTarget: stands it, fades it out, moves the motion actor
 * to the target and fades it back in. Returns 1 when finished.
 */
int x1_unitCmdWarp(BattleUnit *unit, int cmdId, int flag) {
    BattleWork *x1_actor = unit->work;
    Actor *motionActor = unit->x1_actor;
    Vector4 *target = &x1_actor->cmdTarget.vector;

    switch (x1_actor->movePhase) {
    case 0:
        x1_unitMotStandSet(unit);
        x1_actor->movePhaseTimer = 0;
        x1_actor->movePhase++;
        break;
    case 1:
        if (x1_unitTelOut(unit) != 0) {
            x1_actor->movePhase++;
        }
        break;
    case 2:
        x1_actor->movePhase = 3;
        motionActor->position.x = target->x;
        x1_actor->movePhaseTimer = 0;
        motionActor->position.y = target->y;
        motionActor->position.z = target->z;
        break;
    default:
        if (x1_unitTelIn(unit) == 0) {
            break;
        }
        return 1;
    }
    return 0;
}

/*
 * The queued command (unitCmdPtrGet) holds either a raw coordinate pair
 * (CmdEntry.x and .z) or a position-table index (CmdEntry.argument), chosen
 * by mode; mode 0 aims at the target unit's position, short of it by the
 * collision distance.
 */

void x1_unitCmdDstSet(BattleUnit *unit, int cmdId, int mode) {
    BattleWork *x1_actor;
    Vector4 *target;
    CmdEntry *cmdEntry;
    int idx;

    cmdEntry = x1_unitCmdPtrGet(unit);
    x1_actor = unit->work;
    target = &x1_actor->cmdTarget.vector;

    if (mode == 0) {
        BattleUnit *targetUnit = x1_actor->targetUnit;

        idx = x1_calcUPGet(targetUnit)->posId;
        target->x = ((Vector4 *)x1_dataPosTblGet(idx))->x;
        target->z = ((Vector4 *)x1_dataPosTblGet(idx))->z;
        if (cmdId != 0) {
            target->x -= x1_unitColiGet(unit, targetUnit);
        }
        if (idx < 0) {
            target->x = -target->x;
        }
    } else if (mode == 1) {
        idx = cmdEntry->argument;
        target->x = ((Vector4 *)x1_dataPosTblGet(idx))->x;
        target->z = ((Vector4 *)x1_dataPosTblGet(idx))->z;
        if (idx < 0) {
            target->x = -target->x;
        }
    } else {
        target->x = cmdEntry->x;
        target->z = cmdEntry->z;
    }
    target->y = 0.0f;
}

float x1_unitCmdDirSet(BattleUnit *unit) {
    float zero = 0.0f;
    BattleWork *self = unit->work;
    Vector4 *target = &self->cmdTarget.vector;
    Actor *motionActor = unit->x1_actor;
    float dx = target->x - motionActor->position.x;

    if (dx != zero || (target->z - motionActor->position.z) != zero) {
        motionActor->rotation.y = atan2f(dx, target->z - motionActor->position.z);
        if (motionActor->rotation.y < zero) {
            motionActor->rotation.y += 6.2831855f;
        }
    }
    return motionActor->rotation.y;
}

/*
 * Ground-plane distance from the motion actor to the pending move command's
 * target (cmdTarget x and z).
 */
float x1_unitCmdLenGet(BattleUnit *unit) {
    Vector4 *target;
    Actor *motionActor;
    float dx;
    float dz;

    target = &unit->work->cmdTarget.vector;
    motionActor = unit->x1_actor;
    dx = target->x - motionActor->position.x;
    if (dx < 0.0f) {
        dx = -dx;
    }
    dz = target->z - motionActor->position.z;
    if (dz < 0.0f) {
        dz = -dz;
    }
    return __builtin_sqrtf(dx * dx + dz * dz);
}

void x1_unitCmdDivSet(BattleUnit *unit, float distance, float step) {
    BattleWork *self = unit->work;
    Vector4 *target = &self->cmdTarget.vector;
    /* A unit already at its target divides 0 by 0. The console's result is finite and
     * the target stays where the unit is, where an IEEE NaN would spread into the unit's
     * position. */
    float ratio = zgs_console_div(step, distance);
    Actor *motionActor = unit->x1_actor;

    target->x = motionActor->position.x + (target->x - motionActor->position.x) * ratio;
    target->z = motionActor->position.z + (target->z - motionActor->position.z) * ratio;
}

static float cPoint[32];

/*
 * Prepares a move toward cmdTarget: sets the interpolation time and the path
 * length in the floats at +0xD0 and +0xD8. Ids 5, 6, 11 and 12 build a
 * five-point spline in sSp; other ids take a straight-line velocity, and ids
 * 3 and 4 also set a vertical acceleration and velocity.
 */
void x1_unitCmdVASet(BattleUnit *unit, int cmdId, int arg2) {
    float q = 0.25f;
    Actor *act = unit->x1_actor;
    float *tgt = &unit->work->cmdTarget.vector.x;
    float *p1 = unitWorkPathLengthA(unit->work);
    float *p2 = unitWorkPathLengthB(unit->work);
    float len = x1_unitCmdLenGet(unit) / 0.4f;
    int n = (int)len;
    float *arr;

    x1_unitSetInterpTime(unit, (((float)n) * q) * 0.033333335f);
    *p1 = len;
    *p2 = len;
    if (((unsigned int)(cmdId - 5)) < 2U) {
        arr = cPoint;
        arr[0] = act->position.x;
        arr[1] = act->position.y;
        arr[2] = act->position.z;
        arr[4] = act->position.x + ((tgt[0] - act->position.x) * 0.125f);
        arr[5] = act->position.y + ((tgt[1] - act->position.y) * 0.125f);
        arr[6] = act->position.z + ((tgt[2] - act->position.z) * 0.125f);
        arr[8] = act->position.x + ((tgt[0] - act->position.x) * 0.5f);
        arr[9] = act->position.y + ((tgt[1] - act->position.y) * 0.5f);
        arr[10] = act->position.z + ((tgt[2] - act->position.z) * 0.5f);
        arr[12] = act->position.x + (((tgt[0] - act->position.x) * 0.125f) * 7.0f);
        arr[13] = act->position.y + (((tgt[1] - act->position.y) * 0.125f) * 7.0f);
        arr[14] = act->position.z + (((tgt[2] - act->position.z) * 0.125f) * 7.0f);
        arr[16] = tgt[0];
        arr[17] = tgt[1];
        arr[18] = tgt[2];
        x1_calcSplineInit(&sSp, (Vector4 *)arr, 5, n);
        goto after_switch;
    }
    /* Ids 11 and 12 build the same points; 11 first sets the target height to the actor's. */
    if (cmdId == 11) {
        tgt[1] = act->position.y;
        cPoint[0] = act->position.x;
        cPoint[1] = act->position.y;
        cPoint[2] = act->position.z;
        cPoint[4] = act->position.x + ((tgt[0] - act->position.x) * q);
        cPoint[5] = (act->position.y + ((tgt[1] - act->position.y) * q)) - 0.125f;
        cPoint[6] = act->position.z + ((tgt[2] - act->position.z) * q);
        cPoint[8] = act->position.x + ((tgt[0] - act->position.x) * 0.5f);
        cPoint[9] = (act->position.y + ((tgt[1] - act->position.y) * 0.5f)) - q;
        cPoint[10] = act->position.z + ((tgt[2] - act->position.z) * 0.5f);
        cPoint[12] = act->position.x + (((tgt[0] - act->position.x) * q) * 3.0f);
        cPoint[13] = (act->position.y + (((tgt[1] - act->position.y) * q) * 3.0f)) - 0.125f;
        cPoint[14] = act->position.z + (((tgt[2] - act->position.z) * q) * 3.0f);
        cPoint[16] = tgt[0];
        cPoint[17] = tgt[1];
        cPoint[18] = tgt[2];
        x1_calcSplineInit(&sSp, (Vector4 *)cPoint, 5, n);
    } else if (cmdId == 12) {
        cPoint[0] = act->position.x;
        cPoint[1] = act->position.y;
        cPoint[2] = act->position.z;
        cPoint[4] = act->position.x + ((tgt[0] - act->position.x) * q);
        cPoint[5] = (act->position.y + ((tgt[1] - act->position.y) * q)) - 0.125f;
        cPoint[6] = act->position.z + ((tgt[2] - act->position.z) * q);
        cPoint[8] = act->position.x + ((tgt[0] - act->position.x) * 0.5f);
        cPoint[9] = (act->position.y + ((tgt[1] - act->position.y) * 0.5f)) - q;
        cPoint[10] = act->position.z + ((tgt[2] - act->position.z) * 0.5f);
        cPoint[12] = act->position.x + (((tgt[0] - act->position.x) * q) * 3.0f);
        cPoint[13] = (act->position.y + (((tgt[1] - act->position.y) * q) * 3.0f)) - 0.125f;
        cPoint[14] = act->position.z + (((tgt[2] - act->position.z) * q) * 3.0f);
        cPoint[16] = tgt[0];
        cPoint[17] = tgt[1];
        cPoint[18] = tgt[2];
        x1_calcSplineInit(&sSp, (Vector4 *)cPoint, 5, n);
    } else {
        float az = act->position.z;
        float ax = act->position.x;
        float t0 = tgt[0];

        act->velocity.x = zgs_console_div(t0 - ax, len);
        act->velocity.z = zgs_console_div(tgt[2] - az, len);
        act->acceleration.x = 0.0f;
        act->acceleration.z = 0.0f;
    }
after_switch:
    if (((unsigned int)(cmdId - 3)) < 2U) {
        act->acceleration.y = -0.0204375f;
        act->velocity.y = (len * 0.0204375f) * 0.5f;
    } else {
        *((int *)(&act->acceleration.y)) = 0;
        *((int *)(&act->velocity.y)) = 0;
    }
}

/*
 * One step of a move command toward cmdTarget: each axis adds the motion
 * actor's acceleration into its velocity and the velocity into its position.
 * An axis whose free flag is 1 keeps moving while at least one step remains
 * in posSnapX (the step count unitCmdVASet stores there, decremented here by
 * one per call); any other axis counts as arrived when it already equals the
 * target, or snaps onto the target once it passes it or comes within 1e-6.
 * Returns 1 when all three axes have arrived.
 *
 * Forms that moved the bytes: velocity/position locals keep both in FPRs
 * across the stores (no reload of +0x30/+0x10); the block-scoped zero is
 * materialized once per axis after the velocity/acceleration loads and shared
 * by the three sign tests; the || form of the overshoot test allocates arrived
 * to $9 and the target base to $8; the magnitude negates distance inside the
 * comparison, which keeps neg.s and the duplicated 1e-6 test, where a separate
 * `if (distance < zero) distance = -distance;` gives a branch-likely neg and
 * a ternary without the assignment folds into a compare against -1e-6.
 */
int x1_unitCmdMoveCalc(BattleUnit *unit, int freeX, int freeY, int freeZ) {
    BattleWork *x1_actor = unit->work;
    Actor *motionActor = unit->x1_actor;
    int arrived = 0;
    Vector4 *target = &x1_actor->cmdTarget.vector;
    float *steps = unitWorkPathLengthA(x1_actor);
    float velocity;
    float position;
    float distance;

    if (freeX == 1 && *steps >= 1.0f) {
        motionActor->velocity.x += motionActor->acceleration.x;
        motionActor->position.x += motionActor->velocity.x;
    } else if (motionActor->position.x == target->x) {
        arrived++;
    } else {
        float zero = 0.0f;

        velocity = motionActor->velocity.x + motionActor->acceleration.x;
        position = motionActor->position.x + velocity;
        motionActor->velocity.x = velocity;
        motionActor->position.x = position;
        if ((velocity > zero && position > target->x) || (velocity < zero && position < target->x)) {
            motionActor->position.x = target->x;
            arrived++;
        } else {
            distance = target->x - position;
            if ((distance < zero ? (distance = -distance) : distance) <= 1e-6f) {
                motionActor->position.x = target->x;
                arrived++;
            }
        }
    }

    if (freeY == 1 && *steps >= 1.0f) {
        motionActor->velocity.y += motionActor->acceleration.y;
        motionActor->position.y += motionActor->velocity.y;
    } else if (motionActor->position.y == target->y) {
        arrived++;
    } else {
        float zero = 0.0f;

        velocity = motionActor->velocity.y + motionActor->acceleration.y;
        position = motionActor->position.y + velocity;
        motionActor->velocity.y = velocity;
        motionActor->position.y = position;
        if ((velocity > zero && position > target->y) || (velocity < zero && position < target->y)) {
            motionActor->position.y = target->y;
            arrived++;
        } else {
            distance = target->y - position;
            if ((distance < zero ? (distance = -distance) : distance) <= 1e-6f) {
                motionActor->position.y = target->y;
                arrived++;
            }
        }
    }

    if (freeZ == 1 && *steps >= 1.0f) {
        motionActor->velocity.z += motionActor->acceleration.z;
        motionActor->position.z += motionActor->velocity.z;
    } else if (motionActor->position.z == target->z) {
        arrived++;
    } else {
        float zero = 0.0f;

        velocity = motionActor->velocity.z + motionActor->acceleration.z;
        position = motionActor->position.z + velocity;
        motionActor->velocity.z = velocity;
        motionActor->position.z = position;
        if ((velocity > zero && position > target->z) || (velocity < zero && position < target->z)) {
            motionActor->position.z = target->z;
            arrived++;
        } else {
            distance = target->z - position;
            if ((distance < zero ? (distance = -distance) : distance) <= 1e-6f) {
                motionActor->position.z = target->z;
                arrived++;
            }
        }
    }

    *steps -= 1.0f;
    return arrived == 3;
}

/*
 * Teleport fade-in: the first step clears the motion actor's transparency
 * and its hidden-draw flag (bit 0x8, the one unitDispOn clears); later steps
 * raise transparency by posSnapX until it reaches 1.0 and report 1.
 */
int x1_unitTelIn(BattleUnit *unit) {
    BattleWork *x1_actor = unit->work;
    Actor *motionActor = unit->x1_actor;

    if (x1_actor->movePhaseTimer == 0) {
        x1_actorBattle(motionActor)->transparency = 0.0f;
        x1_unitTransPlaced(motionActor);
        unit->x1_actor->flags &= ~ACTOR_FLAG_HIDDEN;
        x1_actor->movePhaseTimer++;
    } else {
        x1_actorBattle(motionActor)->transparency += x1_actorBattle(motionActor)->posSnapX;
        if (x1_actorBattle(motionActor)->transparency >= 1.0f) {
            x1_actorBattle(motionActor)->transparency = 1.0f;
            return 1;
        }
    }
    return 0;
}

/*
 * Teleport fade-out, unitTelIn reversed: the first step only starts the
 * phase timer; after that transparency falls by posSnapX each step, and at
 * 0.0 the hidden-draw flag is set and the step reports 1.
 */
int x1_unitTelOut(BattleUnit *unit) {
    BattleWork *x1_actor = unit->work;
    Actor *motionActor = unit->x1_actor;

    if (x1_actor->movePhaseTimer == 0) {
        x1_actor->movePhaseTimer++;
    } else {
        x1_actorBattle(motionActor)->transparency -= x1_actorBattle(motionActor)->posSnapX;
        if (x1_actorBattle(motionActor)->transparency <= 0.0f) {
            x1_actorBattle(motionActor)->transparency = 0.0f;
            unit->x1_actor->flags |= ACTOR_FLAG_HIDDEN;
            return 1;
        }
    }
    return 0;
}

/*
 * Battle start: step 0 counts the queued command's argument down as a delay,
 * step 1 plays the battle-ready motions (unitMotSet 0x23, weapon motion 0x2F)
 * for the same player units unitCmdBted poses, or the stand motion for any
 * other unit, step 2 waits for unitTelIn, and the last step waits for the
 * ready motion to end before putting the weapon away.
 */
int x1_unitCmdBtst(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        if (cmd->argument > 0) {
            cmd->argument--;
        } else {
            x1_actor->moveState = 1;
        }
    } else if (x1_actor->moveState == 1) {
        if (!(unit->work->flags & ACTOR_FLAG_ENEMY) && !(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) &&
            (x1_calcUPGet(unit)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
             x1_calcUPGet(unit)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_END)) {
            x1_unitMotSet(unit, 0x23);
            x1_unitWpnMotSet(unit, 0, 0, 0x2F);
        } else {
            x1_unitMotStandSet(unit);
        }
        x1_unitMtdProc(unit);
        x1_actor->movePhaseTimer = 0;
        x1_actor->moveState++;
    } else if (x1_actor->moveState == 2) {
        x1_unitMtdProc(unit);
        if (x1_unitTelIn(unit) != 0) {
            x1_actor->moveState++;
        }
    } else if (!(unit->work->flags & ACTOR_FLAG_ENEMY) && !(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) &&
               (x1_calcUPGet(unit)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
                x1_calcUPGet(unit)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_END)) {
        x1_unitMtdProc(unit);
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            x1_unitMotStandSet(unit);
            x1_unitWpnMotSet(unit, 0, 0, 0xFF);
            return x1_unitCmdNext(unit);
        }
    } else {
        return x1_unitCmdNext(unit);
    }
    return 0;
}

/*
 * Battle end: step 0 plays the victory motions (unitMotSet 0x24, weapon
 * motion 0x30, face motion 0x39) for a player unit that is neither an enemy,
 * nor an AGWS (CALC_UNIT_FLAG_IS_AGWS), nor a special-model character, then
 * turns the status effects off; the next step waits for the motion to end and
 * puts the weapon away.
 */
int x1_unitCmdBted(BattleUnit *unit) {
    BattleWork *x1_actor;

    x1_actor = unit->work;
    x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        if (!(unit->work->flags & ACTOR_FLAG_ENEMY) && !(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) &&
            (x1_calcUPGet(unit)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
             x1_calcUPGet(unit)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_END)) {
            x1_unitMotSet(unit, 0x24);
            x1_unitWpnMotSet(unit, 0, 0, 0x30);
            x1_unitFaceMotSet(unit, 0x39);
        }
        x1_unitMtdProc(unit);
        x1_statEffOff(unit);
        x1_actor->moveState++;
    } else {
        x1_unitMtdProc(unit);
        if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
            if (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) {
                x1_unitWpnMotSet(unit, 0, 0, 5);
            } else if (!(unit->work->flags & ACTOR_FLAG_ENEMY) && !(x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) &&
                       (x1_calcUPGet(unit)->charaId < CALC_SPECIAL_MODEL_CHARACTER_ID_BEGIN ||
                        x1_calcUPGet(unit)->charaId >= CALC_SPECIAL_MODEL_CHARACTER_ID_END)) {
                x1_unitWpnMotSet(unit, 0, 0, 0xFF);
            }
            return x1_unitCmdNext(unit);
        }
    }
    return 0;
}

/* Applies the weapon changes that the unit's motion data requests. */
void x1_unitMtdProc(BattleUnit *unit) {
    int defaultWeapon;

    defaultWeapon = x1_dataDefWpnGet(unit);
    if (x1_dataMtdRead(unit, 2) == 1) {
        x1_transWepIn(unit, defaultWeapon);
    }
    if (x1_dataMtdRead(unit, 3) == 1) {
        x1_transWepOut(unit, defaultWeapon);
    }
    if (x1_dataMtdRead(unit, 6) == 1) {
        x1_transWepIn(unit, defaultWeapon);
    }
    if (x1_dataMtdRead(unit, 6) == 1) {
        x1_transWepIn(unit, 1);
    }
    if (x1_dataMtdRead(unit, 7) != 1) {
        return;
    }
    x1_transWepOut(unit, 1);
}

/*
 * unitCmdRec and unitCmdStat read the queued command's argument as a flag:
 * when it is nonzero the stand motion is skipped. Both were declared void and
 * the handler table read unitCmdNext's result, which they return here.
 */

int x1_unitCmdRec(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        if (cmd->argument == 0) {
            x1_unitMotStandSet(unit);
        }
        x1_actor->moveState++;
    }
    return x1_unitCmdNext(unit);
}

/* Wakes the unit: plays motion 0x25 and its sound, then clears the dead flag and stands it once the motion ends. */
int x1_unitCmdWake(BattleUnit *unit) {
    BattleWork *x1_actor;

    x1_actor = unit->work;
    x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        x1_unitMotSet(unit, 0x25);
        x1_sndSeTransPlay(unit, 2, 5);
        x1_actor->moveState++;
    } else if (unit->x1_actor->animation.slot.flags & MOVE_FLAG_REACHED) {
        x1_actor->flags &= ~ACTOR_FLAG_DEAD;
        x1_unitMotStandSet(unit);
        return x1_unitCmdNext(unit);
    }
    return 0;
}

int x1_unitCmdStat(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        if (cmd->argument == 0) {
            x1_unitMotStandSet(unit);
        }
        x1_actor->moveState++;
    }
    return x1_unitCmdNext(unit);
}

/* Waits until the CD sync counter reaches the command's argument, then loads the unit's file data. */
int x1_unitCmdReadWait(BattleUnit *unit) {
    BattleWork *x1_actor;
    CmdEntry *cmd;

    x1_actor = unit->work;
    cmd = x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        if (x1_dataCdSync() <= cmd->argument) {
            x1_dataUnitFileLoad2Sub(unit);
            x1_actor->moveState++;
        }
    } else {
        return x1_unitCmdNext(unit);
    }
    return 0;
}

/*
 * Step 0 calls effect 0x67 for an AGWS unit (CALC_UNIT_FLAG_IS_AGWS), else
 * effect 0x66. Step 1 stands the unit and clears the teleport timer, then
 * step 2 waits for unitTelIn.
 */
int x1_unitCmdAgws2(BattleUnit *unit) {
    BattleWork *x1_actor;

    x1_actor = unit->work;
    x1_unitCmdPtrGet(unit);
    if (x1_actor->moveState == 0) {
        x1_decoEffCall(unit, (x1_calcUPGet(unit)->flags & CALC_UNIT_FLAG_IS_AGWS) ? 0x67 : 0x66);
        x1_actor->moveState++;
    } else if (x1_actor->moveState == 1) {
        x1_unitMotStandSet(unit);
        x1_actor->movePhaseTimer = 0;
        x1_actor->moveState++;
    } else if (x1_unitTelIn(unit) != 0) {
        return x1_unitCmdNext(unit);
    }
    return 0;
}

/* Teleports the unit out; an enemy is then taken out of the unit table and removed. */
int x1_unitCmdEscape(BattleUnit *unit) {
    BattleWork *x1_actor;

    x1_actor = unit->work;
    switch (x1_actor->moveState) {
    case 0: x1_actor->moveState = 1; break;
    case 1:
        if (x1_unitTelOut(unit) != 0) {
            x1_actor->moveState++;
        }
        break;
    case 2:
        x1_actor->flags = (x1_actor->flags & 0x61) | 0x80;
        if (unit->work->flags & ACTOR_FLAG_ENEMY) {
            x1_unitTblRemove(unit);
            x1_unitRemove(unit, 0);
        }
        break;
    }
    return 0;
}

/*
 * The reverse of unitCmdFadeOut: teleports the unit in, then unblocks the
 * unit's effect record and restarts its status effects.
 */
int x1_unitCmdFadeIn(BattleUnit *unit) {
    BattleWork *x1_actor;
    CalcUnitParam *param;

    x1_actor = unit->work;
    switch (x1_actor->moveState) {
    case 0:
        x1_actor->moveState++;
        x1_actor->movePhaseTimer = 0;
        break;
    case 1:
        if (x1_unitTelIn(unit) != 0) {
            x1_actor->moveState++;
        }
        break;
    case 2:
        param = x1_calcUPGet(unit);
        if (param->effectUnit != 0) {
            param->effectUnit->flags &= ~UNIT_WORK_STATUS_BLOCKED;
        }
        x1_statEffOn(unit);
        return x1_unitCmdNext(unit);
    }
    return 0;
}

/*
 * Blocks the unit's effect record and stops its status effects, then
 * teleports the unit out.
 */
int x1_unitCmdFadeOut(BattleUnit *unit) {
    BattleWork *x1_actor;
    CalcUnitParam *param;

    x1_actor = unit->work;
    switch (x1_actor->moveState) {
    case 0:
        param = x1_calcUPGet(unit);
        if (param->effectUnit != 0) {
            param->effectUnit->flags |= UNIT_WORK_STATUS_BLOCKED;
        }
        x1_statEffOff(unit);
        x1_actor->movePhaseTimer = 0;
        x1_actor->moveState++;
        break;
    case 1:
        if (x1_unitTelOut(unit) != 0) {
            x1_actor->moveState++;
        }
        break;
    case 2: return x1_unitCmdNext(unit);
    }
    return 0;
}

/* unitMotSet forwards to unitMotSetEx with a zero third argument. */
extern void x1_unitMotSetEx(BattleUnit *unit, int motion, int);

void x1_unitMotSet(BattleUnit *unit, int motion) {
    x1_unitMotSetEx(unit, motion, 0);
}

extern const char x1_unitCmdMotSetMotPackFlagText[];
extern const char x1_unitCmdIntrText[];

/*
 * Starts a motion on the unit's actor when animation data exists for
 * (arg2 << 8) + motion - 1. When arg2 is 0 the flags passed to ACT_setMotion2
 * (interpolation, 0x8, 0x20000000) are chosen from the motion id, and the effect
 * unit's UNIT_WORK_STATUS_BLOCKED bit is cleared for motions 1 and 2 and set for
 * all others.
 */
void x1_unitMotSetEx(BattleUnit *unit, int motion, int arg2) {
    Actor *x1_actor;
    int flags;
    unsigned int m;
    UnitWork *eff;

    x1_actor = unit->x1_actor;
    if (x1_ACT_animGetData(x1_actor, (arg2 << 8) + motion - 1) != 0) {
        if (x1_actor->animation.slot.flags & 0x80000) {
            if ((motion != 6) && (motion != 0x1C)) {
                x1_actor->animation.slot.flags |= 0x1000;
                return;
            }
            x1_actor->animation.slot.speed = 0.033333335f;
            x1_actor->animation.slot.flags &= 0xFFF7FFFF;
        }
        x1_actorBattle(x1_actor)->motionFrame = 0;
        flags = *unitWorkInterp(unit->work) & 1;
        if (arg2 == 0) {
            if (((unsigned int)(motion - 1) < 2U) || (motion == 0x1D) || (motion == 0x17) || (motion == 0x20) ||
                (motion == 0xE) || (motion == 0x13)) {
                flags |= 8;
            }
            m = motion - 1;
            if ((motion == 2) || (x1_unitMotGet(unit) == 2)) {
                flags |= 1;
                x1_unitSetInterpTime(unit, 0.26666668f);
            }
            if ((unsigned int)(motion - 4) < 2U || motion == 0x1E || motion == 0x1A) {
                flags |= 0x20000000;
            }
            eff = x1_calcUPGet(unit)->effectUnit;
            if (m < 2U) {
                if (eff != 0) {
                    eff->flags &= ~UNIT_WORK_STATUS_BLOCKED;
                }
            } else if (eff != 0) {
                eff->flags |= UNIT_WORK_STATUS_BLOCKED;
            }
        }
        if (x1_calcUPGet(unit)->charaId == 0xB4) {
            flags |= 0xC0000000;
        }
        printf(x1_unitCmdMotSetMotPackFlagText, motion, arg2, flags, unit);
        if ((flags & 1) != 0) {
            printf(x1_unitCmdIntrText, x1_actor->animation.blendDuration);
        }
        x1_actor->animation.slot.flags &= 0xDFFFFFF6;
        x1_ACT_setMotion2(x1_actor, (arg2 << 8) + motion - 1, flags);
        x1_actorBattle(x1_actor)->motion = motion - 1;
        *unitWorkInterp(unit->work) = 0;
    }
}

/*
 * unitSetInterp enables interpolation on the actor object owned by a unit
 * (the word at +0x100 of its work actor, the same slot unitMotSetEx clears).
 */
void x1_unitSetInterp(BattleUnit *unit) {
    *unitWorkInterp(unit->work) = 1;
}

void x1_unitSetInterpTime(BattleUnit *unit, float time) {
    unit->x1_actor->animation.blendDuration = time;
}

/* Plays a motion on the weapon actor at weaponIndex when its animation exists, or always for motion 0xFF. */
void x1_unitWpnMotSet(BattleUnit *unit, int weaponIndex, int animGroup, int motion) {
    Actor *x1_actor;
    unsigned int dataId;

    if (weaponIndex >= 0) {
        x1_actor = unit->weapon[weaponIndex & 3];
        if (x1_actor != 0) {
            dataId = (animGroup << 8) + motion - 1;
            if (x1_ACT_animGetData(x1_actor, dataId) != 0 || motion == 0xFF) {
                x1_ACT_setMotion(x1_actor, dataId);
            }
        }
    }
}

/*
 * Plays a motion on the unit's sub-actor (BattleUnit.subActor), when it has
 * the animation. The ACT_setMotion2 flags are 0 for motions 0x3A and 0x3B and
 * 8 otherwise. The flags start at 0 and the if sets 8, as in the original (a
 * ternary generates a different sequence); `motion - 1` is written out in both
 * calls, which keeps the original's register assignment (a named dataId local
 * swaps the two).
 */
void x1_unitFaceMotSet(BattleUnit *unit, int motion) {
    Actor *faceActor;
    unsigned int flags;

    flags = 0;
    if (motion != 0x3A && motion != 0x3B) {
        flags = 8; /* ACT_setMotion2's flag, not ACTOR_FLAG_HIDDEN */
    }
    faceActor = unit->subActor;
    if (faceActor != 0 && x1_ACT_animGetData(faceActor, motion - 1) != 0) {
        x1_ACT_setMotion2(faceActor, motion - 1, flags);
    }
}

int x1_unitMotGet(BattleUnit *unit) {
    return x1_actorBattle(unit->x1_actor)->motion + 1;
}

/*
 * Bits of Actor.flags (unit->work) that unitMotStandSet tests: 0x800 selects
 * motion 0x1D outright; 0x8 is tested only after calcIdol2Chk returned nonzero,
 * and when set gates motion 2 on unitMotGet returning 0x1C or 0x23. This TU is
 * not the only reader of 0x800: calcHitRate (src/ov01/calc.c) tests the same
 * bit of the target's actor flags and calcTurnStart tests and clears it; what
 * the bit means for them is not evidenced here.
 */
#define ACTOR_FLAG_STAND_MOTION_1D 0x800u
#define ACTOR_FLAG_STAND_MOTION_2_GATED 0x8u

/*
 * Picks the stand motion: 0x1D when the 0x800 flag is set, motion 2 when
 * calcIdol2Chk passes and the 0x8 gate allows it, otherwise motion 1. The
 * motion 2 test is written with separate if/else arms, as the original
 * branches on it.
 */
void x1_unitMotStandSet(BattleUnit *unit) {
    int motion;

    if (unit->work->flags & ACTOR_FLAG_STAND_MOTION_1D) {
        motion = 0x1D;
    } else if (x1_calcIdol2Chk(unit) != 0 && ((unit->work->flags & ACTOR_FLAG_STAND_MOTION_2_GATED) == 0 ||
                                           x1_unitMotGet(unit) == 0x1C || x1_unitMotGet(unit) == 0x23)) {
        motion = 2;
    } else {
        motion = 1;
    }
    x1_unitMotSet(unit, motion);
}

static const char UnitNoGetFailureFormat[32] = "** unitNoGet: err -> %X\n";

/* Returns the table index of unit, or -1 after printing an error when it is not in the table. */
int x1_unitNoGet(BattleUnit *unit) {
    BattleUnit **units = unitTbl;
    int i;

    for (i = 0; i < 8; i++) {
        if (units[i] == unit) {
            return i;
        }
    }
    printf(UnitNoGetFailureFormat, unit);
    return -1;
}

/* Returns the unit in table slot index, or 0 after printing an error for a slot past the table. */
static const char UnitPtrGetFailureFormat[32] = "** unitPtrGet: err -> %d\n";

BattleUnit *x1_unitPtrGet(int index) {
    if (index < 8) {
        return unitTbl[index];
    }
    printf(UnitPtrGetFailureFormat, index);
    return 0;
}

/* unitTblGet is defined at the top of this file. */
extern int x1_unitTblGet(int side, BattleUnit ***table);

/* Clears the hidden flag on the motion actors of the units on side. */
void x1_unitDispOn(int side) {
    BattleUnit **table;
    int count;
    BattleUnit **cur;
    int remaining;
    BattleUnit *unit;

    count = x1_unitTblGet(side, &table);
    if (count > 0) {
        cur = table;
        remaining = count;
        do {
            unit = *cur;
            cur++;
            if (unit != 0) {
                /* Clears the hidden-draw flag (bit 0x8 of Actor.flags) on the motion actor. */
                unit->x1_actor->flags &= ~ACTOR_FLAG_HIDDEN;
            }
            remaining--;
        } while (remaining != 0);
    }
}

/* Sets the hidden flag on the motion actors of the units on side. */
void x1_unitDispOff(int side) {
    BattleUnit **table;
    int count;
    BattleUnit **cur;
    int remaining;
    BattleUnit *unit;

    count = x1_unitTblGet(side, &table);
    if (count > 0) {
        cur = table;
        remaining = count;
        do {
            unit = *cur;
            cur++;
            if (unit != 0) {
                unit->x1_actor->flags |= ACTOR_FLAG_HIDDEN;
            }
            remaining--;
        } while (remaining != 0);
    }
}

/*
 * Collision distance between a unit and its target: the unit's coliMove plus
 * the target's coliTarget, divided by 100. The first term is held in a
 * callee-saved FP register across the second calcUPGet call, as the original
 * does.
 */
float x1_unitColiGet(BattleUnit *unit, BattleUnit *targetUnit) {
    float distance;

    distance = x1_calcUPGet(unit)->coliMove;
    distance += x1_calcUPGet(targetUnit)->coliTarget;
    return distance / 100.0f;
}

/*
 * Whether any unit on the side carries the CALC_UNIT_FLAG_IS_AGWS bit (0x40) in
 * CalcUnitParam.flags, the bit unitCmdMove tests to pick a warp move for a
 * player unit.
 */
int x1_unitAgwsChk(int side) {
    BattleUnit **table;
    int count;
    int found;
    int i;

    found = 0;
    count = x1_unitTblGet(side, &table);
    for (i = 0; i < count; i++) {
        if (table[i] != 0 && (x1_calcUPGet(table[i])->flags & CALC_UNIT_FLAG_IS_AGWS)) {
            found++;
        }
    }
    return found != 0;
}

/*
 * Returns 1 when a unit on the side has CalcUnitParam.charaId equal to
 * charaId, otherwise 0.
 */
int x1_unitIdChk(int side, int charaId) {
    BattleUnit **table;
    int count;
    int matchCount;
    int i;

    matchCount = 0;
    count = x1_unitTblGet(side, &table);
    for (i = 0; i < count; i++) {
        if (table[i] != 0) {
            if (x1_calcUPGet(table[i])->charaId == charaId) {
                matchCount++;
            }
        }
    }
    return matchCount != 0;
}

/* unitDispOnOff is defined below. */
extern void x1_unitDispOnOff(int flag);

void x1_unitDispOnAll(void) {
    x1_unitDispOnOff(0);
}

void x1_unitDispOffAll(void) {
    x1_unitDispOnOff(1);
}

/*
 * Shows every unit with its status effects (flag 0), or hides them (any other
 * flag). The hidden flag and the effect unit's blocked bit change with it, and
 * statEffOn or statEffOff is called for each unit.
 */
void x1_unitDispOnOff(int flag) {
    BattleUnit **table;
    int index;
    int count;
    BattleUnit *unit;
    struct UnitWork *effectUnit;

    index = 0;
    count = x1_unitTblGet(2, &table);
    if (count > 0) {
        do {
            unit = table[index];
            if (unit != 0) {
                if (flag == 0) {
                    unit->x1_actor->flags &= ~ACTOR_FLAG_HIDDEN;
                    effectUnit = x1_calcUPGet(unit)->effectUnit;
                    if (effectUnit != 0) {
                        effectUnit->flags &= ~UNIT_WORK_STATUS_BLOCKED;
                    }
                    x1_statEffOn(table[index]);
                } else {
                    unit->x1_actor->flags |= ACTOR_FLAG_HIDDEN;
                    effectUnit = x1_calcUPGet(unit)->effectUnit;
                    if (effectUnit != 0) {
                        effectUnit->flags |= UNIT_WORK_STATUS_BLOCKED;
                    }
                    x1_statEffOff(table[index]);
                }
            }
            index++;
        } while (index < count);
    }
}

static int (*unitCmdTbl[49])(BattleUnit *unit) = {x1_unitCmdFree,
                                                  x1_unitCmdAtk,
                                                  x1_unitCmdEther,
                                                  x1_unitCmdItem,
                                                  x1_unitCmdGuard,
                                                  x1_unitCmdAgws,
                                                  x1_unitCmdMove,
                                                  x1_unitCmdStand,
                                                  x1_unitCmdEnd,
                                                  x1_unitCmdDmg,
                                                  x1_unitCmdEva,
                                                  x1_unitCmdDef,
                                                  x1_unitCmdDead,
                                                  x1_unitCmdMot,
                                                  x1_unitCmdTgtSet,
                                                  x1_unitCmdTurn,
                                                  x1_unitCmdTurn,
                                                  x1_unitCmdMoveCha,
                                                  x1_unitCmdMovePos,
                                                  x1_unitCmdMoveChaNorm,
                                                  x1_unitCmdMovePosNorm,
                                                  x1_unitCmdMoveChaRun,
                                                  x1_unitCmdMovePosRun,
                                                  x1_unitCmdMoveChaJump,
                                                  x1_unitCmdMovePosJump,
                                                  x1_unitCmdMoveChaHover,
                                                  x1_unitCmdMovePosHover,
                                                  x1_unitCmdMoveChaWarp,
                                                  x1_unitCmdMovePosWarp,
                                                  x1_unitCmdMoveChaJump2,
                                                  x1_unitCmdMovePosJump,
                                                  x1_unitCmdMoveChaHover2,
                                                  x1_unitCmdMovePosHover2,
                                                  x1_unitCmdMoveChaFloat,
                                                  x1_unitCmdMovePosFloat,
                                                  x1_unitCmdMoveChaHover3,
                                                  x1_unitCmdMovePosHover3,
                                                  x1_unitCmdBtst,
                                                  x1_unitCmdBted,
                                                  x1_unitCmdRec,
                                                  x1_unitCmdWake,
                                                  x1_unitCmdStat,
                                                  x1_unitCmdReadWait,
                                                  x1_unitCmdUnitChange,
                                                  x1_unitCmdTurn,
                                                  x1_unitCmdAgws2,
                                                  x1_unitCmdEscape,
                                                  x1_unitCmdFadeIn,
                                                  x1_unitCmdFadeOut};

float x1_chaosF1[5] = {-0.02f, -0.05f, 0.0f, 0.18f, 0.49f};

float x1_chaosF5[9] = {0.21f, 0.38f, 0.51f, 0.61f, 0.69f, 0.74f, 0.77f, 0.79f, 0.8f};

float x1_chaosB1[5] = {0.02f, 0.07f, 0.16f, 0.31f, 0.52f};

float x1_chaosB5[9] = {0.3f, 0.52f, 0.64f, 0.71f, 0.75f, 0.78f, 0.79f, 0.8f, 0.8f};

float x1_kosmosF1[5] = {0.0f, 0.03f, 0.09f, 0.21f, 0.44f};

float x1_kosmosF5[9] = {0.22f, 0.39f, 0.53f, 0.63f, 0.7f, 0.75f, 0.78f, 0.79f, 0.8f};

float x1_kosmosB1[5] = {0.01f, 0.06f, 0.16f, 0.34f, 0.57f};

float x1_kosmosB5[9] = {0.25f, 0.45f, 0.59f, 0.67f, 0.72f, 0.76f, 0.78f, 0.79f, 0.8f};

float x1_shionF1[5] = {0.01f, 0.03f, 0.07f, 0.14f, 0.26f};

float x1_shionF5[9] = {0.2f, 0.37f, 0.53f, 0.63f, 0.69f, 0.73f, 0.76f, 0.79f, 0.8f};

float x1_shionB1[5] = {0.03f, 0.1f, 0.2f, 0.32f, 0.45f};

float x1_shionB5[9] = {0.21f, 0.35f, 0.47f, 0.57f, 0.65f, 0.71f, 0.75f, 0.78f, 0.8f};

float x1_ziggyF1[5] = {0.01f, 0.03f, 0.08f, 0.15f, 0.26f};

float x1_ziggyF5[9] = {0.18f, 0.34f, 0.5f, 0.6f, 0.67f, 0.72f, 0.75f, 0.78f, 0.8f};

float x1_ziggyB1[5] = {0.01f, 0.04f, 0.09f, 0.18f, 0.3f};

float x1_ziggyB5[9] = {0.17f, 0.33f, 0.48f, 0.6f, 0.7f, 0.76f, 0.79f, 0.8f, 0.8f};

float x1_momoF1[5] = {0.02f, 0.07f, 0.17f, 0.33f, 0.5f};

float x1_momoF5[9] = {0.21f, 0.39f, 0.52f, 0.62f, 0.7f, 0.75f, 0.77f, 0.79f, 0.8f};

float x1_momoB1[5] = {0.04f, 0.13f, 0.26f, 0.41f, 0.58f};

float x1_momoB5[9] = {0.21f, 0.38f, 0.51f, 0.62f, 0.69f, 0.74f, 0.77f, 0.79f, 0.8f};

float x1_jrF1[5] = {0.01f, 0.06f, 0.13f, 0.24f, 0.56f};

float x1_jrF5[9] = {0.26f, 0.44f, 0.56f, 0.64f, 0.69f, 0.73f, 0.76f, 0.78f, 0.8f};

float x1_jrB1[5] = {0.04f, 0.14f, 0.28f, 0.45f, 0.63f};

float x1_jrB5[9] = {0.21f, 0.37f, 0.48f, 0.56f, 0.63f, 0.69f, 0.74f, 0.77f, 0.79f};

float x1_virgilF1[5] = {-0.08f, -0.05f, 0.08f, 0.27f, 0.52f};

float x1_virgilF5[10] = {0.34f, 0.59f, 0.75f, 0.85f, 0.89f, 0.91f, 0.89f, 0.85f, 0.82f, 0.82f};

float x1_virgilB1[5] = {-0.02f, -0.05f, 0.01f, 0.18f, 0.44f};

float x1_virgilB5[10] = {0.32f, 0.52f, 0.63f, 0.69f, 0.74f, 0.77f, 0.79f, 0.8f, 0.8f, 0.8f};

float x1_vx01F1[37] = {-0.01f, -0.02f, -0.05f, -0.09f, -0.13f, -0.18f, -0.23f, -0.28f, -0.34f, -0.39f,
                    -0.44f, -0.49f, -0.54f, -0.58f, -0.61f, -0.64f, -0.66f, -0.67f, -0.68f, -0.69f,
                    -0.69f, -0.69f, -0.69f, -0.69f, -0.69f, -0.68f, -0.66f, -0.64f, -0.6f,  -0.54f,
                    -0.47f, -0.38f, -0.26f, -0.1f,  0.09f,  0.33f,  0.63f};

float x1_vx01F5[23] = {0.3f,  0.5f,  0.66f, 0.79f, 0.89f, 0.96f, 1.0f,  1.04f, 1.05f, 1.06f, 1.06f, 1.06f,
                    1.06f, 1.05f, 1.05f, 1.04f, 1.03f, 1.02f, 1.01f, 1.0f,  1.0f,  1.0f,  1.0f};

float x1_vx01B1[27] = {0.0f,   -0.02f, -0.03f, -0.06f, -0.08f, -0.11f, -0.14f, -0.17f, -0.19f,
                    -0.21f, -0.22f, -0.24f, -0.25f, -0.25f, -0.26f, -0.26f, -0.26f, -0.26f,
                    -0.26f, -0.26f, -0.23f, -0.19f, -0.11f, -0.01f, 0.18f,  0.39f,  0.66f};

float x1_vx01B5[24] = {0.34f, 0.59f, 0.75f, 0.88f, 0.98f, 1.06f, 1.12f, 1.16f, 1.19f, 1.21f, 1.22f, 1.22f,
                    1.22f, 1.22f, 1.21f, 1.19f, 1.17f, 1.14f, 1.11f, 1.08f, 1.06f, 1.03f, 1.02f, 1.0f};

float x1_vx02F1[13] = {0.01f, 0.01f, 0.03f, 0.04f, 0.07f, 0.1f, 0.14f, 0.19f, 0.26f, 0.33f, 0.43f, 0.55f, 0.73f};

float x1_vx02F5[32] = {0.17f, 0.5f,  0.79f, 1.03f, 1.24f, 1.4f,  1.54f, 1.64f, 1.71f, 1.76f, 1.79f,
                    1.8f,  1.79f, 1.75f, 1.7f,  1.64f, 1.57f, 1.49f, 1.41f, 1.33f, 1.26f, 1.19f,
                    1.12f, 1.06f, 0.99f, 0.93f, 0.88f, 0.84f, 0.81f, 0.79f, 0.78f, 0.79f};

float x1_vx02B1[13] = {-0.02f, -0.08f, -0.14f, -0.21f, -0.25f, -0.27f, -0.27f,
                    -0.25f, -0.18f, -0.06f, 0.12f,  0.35f,  0.64f};

float x1_vx02B5[32] = {0.17f, 0.46f, 0.71f, 0.92f, 1.08f, 1.22f, 1.31f, 1.39f, 1.44f, 1.47f, 1.48f,
                    1.49f, 1.49f, 1.49f, 1.47f, 1.44f, 1.41f, 1.37f, 1.32f, 1.27f, 1.22f, 1.17f,
                    1.11f, 1.06f, 1.01f, 0.96f, 0.92f, 0.88f, 0.85f, 0.83f, 0.81f, 0.8f};

float x1_vx03F1[34] = {0.0f,   -0.02f, -0.05f, -0.1f,  -0.18f, -0.27f, -0.37f, -0.48f, -0.59f, -0.7f, -0.79f, -0.88f,
                    -0.94f, -0.98f, -1.0f,  -1.0f,  -1.0f,  -1.0f,  -1.0f,  -1.0f,  -1.0f,  -1.0f, -0.97f, -0.94f,
                    -0.9f,  -0.84f, -0.77f, -0.67f, -0.54f, -0.39f, -0.2f,  0.03f,  0.3f,   0.63f};

float x1_vx03F5[29] = {0.32f, 0.5f, 0.61f, 0.7f, 0.77f, 0.84f, 0.89f, 0.92f, 0.95f, 0.97f, 0.99f, 0.99f, 1.0f, 1.0f, 1.0f,
                    1.0f,  1.0f, 1.0f,  1.0f, 1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f, 1.0f};

float x1_vx03B1[29] = {0.0f,   -0.02f, -0.05f, -0.1f,  -0.18f, -0.27f, -0.36f, -0.47f, -0.57f, -0.67f,
                    -0.77f, -0.85f, -0.92f, -0.97f, -1.0f,  -1.01f, -1.0f,  -0.98f, -0.95f, -0.9f,
                    -0.84f, -0.77f, -0.67f, -0.54f, -0.39f, -0.2f,  0.03f,  0.31f,  0.63f};

float x1_vx03B5[29] = {0.37f, 0.67f, 0.91f, 1.1f,  1.25f, 1.36f, 1.43f, 1.47f, 1.49f, 1.5f, 1.5f, 1.5f, 1.5f, 1.48f, 1.44f,
                    1.37f, 1.29f, 1.21f, 1.13f, 1.06f, 1.02f, 1.0f,  1.0f,  1.0f,  1.0f, 1.0f, 1.0f, 1.0f, 1.0f};

float x1_vx06F1[29] = {-0.03f, -0.1f,  -0.2f,  -0.32f, -0.47f, -0.63f, -0.8f,  -0.97f, -1.14f, -1.3f,
                    -1.42f, -1.48f, -1.5f,  -1.5f,  -1.5f,  -1.49f, -1.47f, -1.43f, -1.37f, -1.3f,
                    -1.2f,  -1.07f, -0.92f, -0.74f, -0.54f, -0.3f,  -0.03f, 0.28f,  0.62f};

float x1_vx06F5[29] = {0.36f, 0.64f, 0.85f, 1.02f, 1.04f, 1.24f, 1.32f, 1.4f,  1.47f, 1.52f,
                    1.56f, 1.58f, 1.59f, 1.6f,  1.6f,  1.59f, 1.57f, 1.54f, 1.5f,  1.45f,
                    1.4f,  1.34f, 1.28f, 1.23f, 1.17f, 1.12f, 1.08f, 1.04f, 1.01f};

float x1_vx06B1[29] = {-0.01f, -0.05f, -0.11f, -0.18f, -0.26f, -0.35f, -0.44f, -0.52f, -0.59f, -0.65f,
                    -0.69f, -0.72f, -0.74f, -0.75f, -0.75f, -0.75f, -0.75f, -0.75f, -0.74f, -0.73f,
                    -0.7f,  -0.65f, -0.57f, -0.47f, -0.33f, -0.16f, 0.05f,  0.32f,  0.63f};

float x1_vx06B5[29] = {0.36f, 0.65f, 0.88f, 1.05f, 1.17f, 1.26f, 1.32f, 1.35f, 1.37f, 1.4f,
                    1.42f, 1.43f, 1.45f, 1.46f, 1.47f, 1.48f, 1.49f, 1.5f,  1.5f,  1.5f,
                    1.49f, 1.45f, 1.39f, 1.32f, 1.25f, 1.18f, 1.11f, 1.05f, 1.01f};

float x1_ag04F1[55] = {0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   -0.02f,
                    -0.07f, -0.14f, -0.22f, -0.29f, -0.34f, -0.38f, -0.41f, -0.43f, -0.44f, -0.46f, -0.47f,
                    -0.48f, -0.48f, -0.49f, -0.49f, -0.49f, -0.49f, -0.49f, -0.49f, -0.48f, -0.47f, -0.45f,
                    -0.42f, -0.37f, -0.3f,  -0.24f, -0.16f, -0.09f, -0.04f, 0.0f,   0.02f,  0.03f,  0.03f,
                    0.03f,  0.03f,  0.02f,  0.01f,  0.0f,   0.0f,   0.02f,  0.08f,  0.2f,   0.39f,  0.65f};

float x1_ag04F5[10] = {0.33f, 0.56f, 0.7f, 0.8f, 0.89f, 0.94f, 0.97f, 0.99f, 1.0f, 1.0f};

float x1_ag04B1[15] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.04f, 0.17f, 0.43f};

float x1_ag04B5[44] = {0.36f, 0.64f, 0.84f, 0.96f, 1.0f,  1.02f, 1.07f, 1.14f, 1.22f, 1.29f, 1.34f,
                    1.38f, 1.41f, 1.43f, 1.44f, 1.46f, 1.47f, 1.47f, 1.48f, 1.49f, 1.49f, 1.49f,
                    1.49f, 1.49f, 1.49f, 1.49f, 1.48f, 1.46f, 1.44f, 1.41f, 1.39f, 1.35f, 1.32f,
                    1.28f, 1.25f, 1.21f, 1.17f, 1.14f, 1.11f, 1.08f, 1.05f, 1.03f, 1.01f, 1.0f};

float x1_fema005F1[34] = {-0.01f, -0.04f, -0.1f,  -0.17f, -0.26f, -0.36f, -0.47f, -0.59f, -0.72f, -0.85f, -0.97f, -1.1f,
                       -1.22f, -1.33f, -1.43f, -1.52f, -1.6f,  -1.65f, -1.69f, -1.7f,  -1.7f,  -1.7f,  -1.7f,  -1.68f,
                       -1.61f, -1.5f,  -1.36f, -1.17f, -0.95f, -0.7f,  -0.41f, -0.1f,  0.24f,  0.61f};

float x1_fema005F5[34] = {0.37f, 0.7f, 1.0f, 1.21f, 1.4f,  1.57f, 1.7f,  1.8f,  1.87f, 1.93f, 1.96f, 1.98f,
                       2.0f,  2.0f, 2.0f, 2.0f,  2.0f,  1.97f, 1.94f, 1.9f,  1.86f, 1.8f,  1.73f, 1.65f,
                       1.57f, 1.5f, 1.4f, 1.33f, 1.25f, 1.18f, 1.12f, 1.07f, 1.03f, 1.0f};

float x1_fema005B1[34] = {-0.01f, -0.04f, -0.1f,  -0.17f, -0.26f, -0.36f, -0.47f, -0.59f, -0.72f, -0.85f, -0.97f, -1.1f,
                       -1.22f, -1.33f, -1.43f, -1.52f, -1.6f,  -1.65f, -1.69f, -1.7f,  -1.7f,  -1.7f,  -1.7f,  -1.68f,
                       -1.61f, -1.5f,  -1.36f, -1.17f, -0.95f, -0.7f,  -0.41f, -0.1f,  0.24f,  0.61f};

float x1_fema005B5[34] = {0.37f, 0.7f,  0.98f, 1.2f, 1.4f,  1.55f, 1.66f, 1.74f, 1.79f, 1.8f, 1.8f,  1.79f,
                       1.78f, 1.76f, 1.73f, 1.7f, 1.66f, 1.62f, 1.58f, 1.52f, 1.46f, 1.4f, 1.34f, 1.28f,
                       1.23f, 1.18f, 1.14f, 1.1f, 1.08f, 1.05f, 1.03f, 1.02f, 1.01f, 1.0f};

float x1_guno001F1[11] = {-0.03f, -0.09f, -0.15f, -0.18f, -0.17f, -0.15f, -0.09f, 0.0f, 0.14f, 0.35f, 0.62f};

float x1_guno001F5[11] = {0.23f, 0.52f, 0.72f, 0.84f, 0.87f, 0.87f, 0.86f, 0.84f, 0.83f, 0.81f, 0.8f};

float x1_guno001B1[11] = {-0.02f, -0.06f, -0.12f, -0.16f, -0.18f, -0.18f, -0.17f, -0.11f, 0.01f, 0.23f, 0.57f};

float x1_guno001B5[11] = {0.24f, 0.6f, 0.85f, 1.0f, 1.08f, 1.1f, 1.08f, 1.02f, 0.95f, 0.88f, 0.82f};

float x1_guno004B1[5] = {-0.03f, -0.06f, -0.08f, 0.06f, 0.39f};

float x1_guno004B5[9] = {0.35f, 0.6f, 0.77f, 0.86f, 0.9f, 0.9f, 0.87f, 0.84f, 0.81f};

float x1_guno005B1[11] = {-0.01f, -0.04f, -0.08f, -0.11f, -0.12f, -0.12f, -0.1f, -0.04f, 0.07f, 0.27f, 0.57f};

float x1_guno005B5[11] = {0.41f, 0.66f, 0.8f, 0.88f, 0.94f, 0.98f, 1.01f, 1.02f, 1.02f, 1.01f, 1.0f};

float x1_guno006B1[11] = {-0.03f, -0.09f, -0.15f, -0.18f, -0.18f, -0.15f, -0.1f, -0.01f, 0.14f, 0.35f, 0.64f};

float x1_guno006B5[11] = {0.17f, 0.42f, 0.62f, 0.77f, 0.87f, 0.91f, 0.9f, 0.88f, 0.85f, 0.83f, 0.81f};

float x1_guno010B1[12] = {0.0f, 0.0f, -0.01f, -0.02f, -0.03f, -0.04f, -0.04f, -0.03f, -0.01f, 0.03f, 0.08f, 0.15f};

float x1_guno010B5[11] = {0.2f, 0.36f, 0.5f, 0.62f, 0.72f, 0.8f, 0.87f, 0.92f, 0.96f, 0.98f, 1.0f};

float x1_guno013F1[34] = {0.0f,   0.0f,   0.0f,   0.0f,  0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,  0.0f,
                       0.0f,   0.0f,   0.0f,   0.0f,  0.0f,   0.0f,   0.0f,   0.0f,   -0.04f, -0.16f, -0.3f, -0.44f,
                       -0.55f, -0.63f, -0.68f, -0.7f, -0.65f, -0.53f, -0.32f, -0.06f, 0.25f,  0.6f};

float x1_guno013F5[29] = {0.36f, 0.64f, 0.84f, 0.96f, 1.0f,  0.99f, 0.95f, 0.9f,  0.85f, 0.81f,
                       0.8f,  0.8f,  0.82f, 0.85f, 0.88f, 0.92f, 0.95f, 0.97f, 0.99f, 1.0f,
                       1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f};

float x1_guno013B1[34] = {0.0f,   0.0f,   0.0f,   0.0f,  0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,  0.0f,
                       0.0f,   0.0f,   0.0f,   0.0f,  0.0f,   0.0f,   0.0f,   0.0f,   -0.04f, -0.16f, -0.3f, -0.44f,
                       -0.55f, -0.63f, -0.68f, -0.7f, -0.65f, -0.53f, -0.32f, -0.06f, 0.25f,  0.6f};

float x1_guno013B5[29] = {0.36f, 0.64f, 0.84f, 0.96f, 1.0f,  0.99f, 0.95f, 0.9f,  0.85f, 0.81f,
                       0.8f,  0.8f,  0.82f, 0.85f, 0.88f, 0.92f, 0.95f, 0.97f, 0.99f, 1.0f,
                       1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f};

float x1_guno015B1[11] = {0.01f, 0.03f, 0.06f, 0.11f, 0.16f, 0.22f, 0.29f, 0.36f, 0.44f, 0.52f, 0.61f};

float x1_guno015B5[11] = {0.19f, 0.35f, 0.49f, 0.61f, 0.71f, 0.79f, 0.85f, 0.9f, 0.95f, 0.98f, 0.99f};

float x1_guno017F1[11] = {-0.03f, -0.09f, -0.15f, -0.18f, -0.17f, -0.15f, -0.09f, 0.0f, 0.14f, 0.35f, 0.62f};

float x1_guno017F5[11] = {0.23f, 0.52f, 0.72f, 0.84f, 0.87f, 0.87f, 0.86f, 0.84f, 0.83f, 0.81f, 0.8f};

float x1_guno017B1[11] = {-0.02f, -0.06f, -0.12f, -0.16f, -0.18f, -0.18f, -0.17f, -0.11f, 0.01f, 0.23f, 0.57f};

float x1_guno017B5[11] = {0.24f, 0.6f, 0.85f, 1.0f, 1.08f, 1.1f, 1.08f, 1.02f, 0.95f, 0.88f, 0.82f};

float x1_guno018F1[11] = {-0.02f, -0.06f, -0.12f, -0.18f, -0.22f, -0.24f, -0.24f, -0.21f, -0.13f, 0.03f, 0.31f};

float x1_guno018F5[11] = {0.76f, 1.2f, 1.41f, 1.45f, 1.43f, 1.38f, 1.31f, 1.23f, 1.14f, 1.07f, 1.02f};

float x1_guno018B1[11] = {-0.03f, -0.09f, -0.18f, -0.27f, -0.33f, -0.36f, -0.35f, -0.32f, -0.22f, -0.07f, 0.28f};

float x1_guno018B5[11] = {0.76f, 1.14f, 1.27f, 1.28f, 1.27f, 1.23f, 1.2f, 1.14f, 1.09f, 1.04f, 1.01f};

float x1_guno025B1[11] = {0.01f, 0.03f, 0.06f, 0.11f, 0.16f, 0.22f, 0.29f, 0.37f, 0.45f, 0.53f, 0.61f};

float x1_guno025B5[11] = {0.29f, 0.5f, 0.66f, 0.77f, 0.86f, 0.92f, 0.96f, 0.99f, 1.0f, 1.0f, 1.0f};

float x1_utma006F1[29] = {0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,  0.0f,
                       0.0f,   -0.04f, -0.14f, -0.27f, -0.42f, -0.56f, -0.66f, -0.69f, -0.7f, -0.69f,
                       -0.69f, -0.66f, -0.62f, -0.55f, -0.44f, -0.3f,  -0.11f, 0.13f,  0.43f};

float x1_utma006F5[28] = {0.39f, 0.73f, 1.0f, 1.18f, 1.24f, 1.19f, 1.06f, 0.9f, 0.77f, 0.72f, 0.73f, 0.76f, 0.79f, 0.8f,
                       0.8f,  0.8f,  0.8f, 0.8f,  0.8f,  0.8f,  0.8f,  0.8f, 0.8f,  0.8f,  0.8f,  0.8f,  0.8f,  0.8f};

float x1_utma006B1[29] = {0.0f,  0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,  0.0f,
                       0.0f,  0.0f,   0.0f,   -0.04f, -0.16f, -0.3f,  -0.45f, -0.56f, -0.6f, -0.61f,
                       -0.6f, -0.59f, -0.55f, -0.5f,  -0.4f,  -0.27f, -0.09f, 0.14f,  0.44f};

float x1_utma006B5[28] = {0.37f, 0.68f, 0.92f, 1.07f, 1.12f, 1.09f, 1.0f, 0.9f, 0.78f, 0.7f, 0.66f, 0.67f, 0.7f, 0.73f,
                       0.76f, 0.79f, 0.8f,  0.8f,  0.8f,  0.8f,  0.8f, 0.8f, 0.8f,  0.8f, 0.8f,  0.8f,  0.8f, 0.8f};

float x1_utma007B1[5] = {0.03f, 0.08f, 0.16f, 0.28f, 0.44f};

float x1_utma007B5[9] = {0.46f, 0.76f, 0.9f, 0.94f, 0.93f, 0.91f, 0.87f, 0.84f, 0.81f};

float x1_utre002B1[5] = {-0.01f, -0.01f, 0.05f, 0.2f, 0.45f};

float x1_utre002B5[5] = {0.36f, 0.62f, 0.75f, 0.79f, 0.8f};

float x1_utre003B1[5] = {-0.07f, -0.16f, -0.19f, -0.08f, 0.27f};

float x1_utre003B5[9] = {0.52f, 0.82f, 0.94f, 0.96f, 0.95f, 0.92f, 0.88f, 0.84f, 0.81f};

float x1_utre005B1[5] = {0.0f, 0.02f, 0.07f, 0.16f, 0.33f};

float x1_utre005B5[9] = {0.34f, 0.57f, 0.71f, 0.78f, 0.8f, 0.8f, 0.8f, 0.8f, 0.8f};

float x1_utro001B1[11] = {0.0f, 0.02f, 0.04f, 0.08f, 0.13f, 0.19f, 0.27f, 0.37f, 0.48f, 0.62f, 0.85f};

float x1_utro001B5[11] = {0.23f, 0.38f, 0.52f, 0.66f, 0.77f, 0.86f, 0.92f, 0.96f, 0.98f, 0.99f, 1.0f};

float x1_utro002F1[11] = {0.0f, 0.01f, 0.02f, 0.05f, 0.08f, 0.12f, 0.18f, 0.26f, 0.35f, 0.46f, 0.66f};

float x1_utro002F5[11] = {0.16f, 0.3f, 0.44f, 0.57f, 0.69f, 0.78f, 0.85f, 0.9f, 0.95f, 0.98f, 0.99f};

float x1_utro002B1[11] = {0.0f, 0.02f, 0.04f, 0.08f, 0.13f, 0.19f, 0.27f, 0.37f, 0.48f, 0.62f, 0.85f};

float x1_utro002B5[11] = {0.23f, 0.38f, 0.52f, 0.66f, 0.77f, 0.86f, 0.92f, 0.96f, 0.98f, 0.99f, 1.0f};

float x1_utso006B1[5] = {0.0f, 0.01f, 0.06f, 0.16f, 0.33f};

float x1_utso006B5[9] = {0.34f, 0.58f, 0.73f, 0.8f, 0.83f, 0.82f, 0.82f, 0.81f, 0.81f};

float x1_boss001B1[11] = {0.01f, 0.02f, 0.05f, 0.09f, 0.14f, 0.2f, 0.26f, 0.33f, 0.4f, 0.48f, 0.56f};

float x1_boss001B5[11] = {0.27f, 0.48f, 0.64f, 0.76f, 0.84f, 0.9f, 0.94f, 0.97f, 0.99f, 1.0f, 1.0f};

float x1_boss004F1[9] = {-0.02f, -0.06f, -0.09f, -0.09f, -0.07f, 0.0f, 0.15f, 0.37f, 0.66f};

float x1_boss004F5[14] = {0.24f, 0.42f, 0.55f, 0.66f, 0.74f, 0.81f, 0.87f, 0.91f, 0.94f, 0.97f, 0.98f, 0.99f, 1.0f, 1.0f};

float x1_boss004B1[11] = {0.0f, -0.01f, -0.02f, -0.03f, -0.02f, 0.01f, 0.06f, 0.15f, 0.28f, 0.46f, 0.7f};

float x1_boss004B5[14] = {0.28f, 0.48f, 0.61f, 0.7f, 0.79f, 0.85f, 0.9f, 0.94f, 0.96f, 0.98f, 0.99f, 1.0f, 1.0f, 1.0f};

float x1_boss007B1[11] = {-0.02f, -0.06f, -0.12f, -0.17f, -0.21f, -0.23f, -0.2f, -0.11f, 0.07f, 0.31f, 0.63f};

float x1_boss007B5[11] = {0.35f, 0.61f, 0.8f, 0.92f, 0.98f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};

float x1_boss012F1[24] = {-0.17f, -0.31f, -0.44f, -0.55f, -0.64f, -0.72f, -0.79f, -0.85f, -0.89f, -0.92f, -0.94f, -0.95f,
                       -0.96f, -0.95f, -0.94f, -0.9f,  -0.85f, -0.77f, -0.64f, -0.48f, -0.27f, -0.02f, 0.28f,  0.62f};

float x1_boss012F5[29] = {0.23f, 0.37f, 0.49f, 0.59f, 0.67f, 0.74f, 0.79f, 0.83f, 0.88f, 0.9f,
                       0.93f, 0.95f, 0.96f, 0.97f, 0.98f, 0.99f, 1.0f,  1.0f,  1.0f,  1.0f,
                       1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f};

float x1_boss012B1[24] = {-0.01f, -0.02f, -0.05f, -0.08f, -0.11f, -0.15f, -0.2f, -0.24f, -0.28f, -0.31f, -0.35f, -0.37f,
                       -0.39f, -0.39f, -0.39f, -0.37f, -0.33f, -0.28f, -0.2f, -0.09f, 0.04f,  0.19f,  0.39f,  0.65f};

float x1_boss012B5[39] = {0.38f, 0.71f, 1.0f,  1.26f, 1.47f, 1.65f, 1.81f, 1.95f, 2.07f, 2.18f, 2.27f, 2.33f, 2.38f,
                       2.41f, 2.42f, 2.42f, 2.42f, 2.41f, 2.4f,  2.37f, 2.34f, 2.31f, 2.27f, 2.22f, 2.15f, 2.08f,
                       1.99f, 1.9f,  1.8f,  1.7f,  1.6f,  1.5f,  1.4f,  1.31f, 1.22f, 1.15f, 1.09f, 1.04f, 1.01f};

float x1_boss013B1[11] = {0.02f, -0.03f, -0.1f, -0.17f, -0.23f, -0.25f, -0.21f, -0.1f, 0.08f, 0.32f, 0.63f};

float x1_boss013B5[11] = {0.37f, 0.68f, 0.93f, 1.1f, 1.2f, 1.25f, 1.23f, 1.2f, 1.14f, 1.09f, 1.05f};

float x1_boss014F1[11] = {-0.01f, -0.04f, -0.07f, -0.1f, -0.12f, -0.11f, -0.06f, 0.03f, 0.17f, 0.37f, 0.64f};

float x1_boss014F5[11] = {0.44f, 0.93f, 1.39f, 1.75f, 1.94f, 2.0f, 2.0f, 1.75f, 1.38f, 1.15f, 1.03f};

float x1_boss014B1[11] = {-0.01f, -0.05f, -0.1f, -0.15f, -0.2f, -0.24f, -0.25f, -0.18f, 0.0f, 0.27f, 0.61f};

float x1_boss014B5[11] = {0.43f, 0.9f, 1.34f, 1.7f, 1.94f, 2.0f, 1.89f, 1.69f, 1.46f, 1.23f, 1.06f};

float x1_boss016F1[25] = {-0.01f, -0.02f, -0.05f, -0.08f, -0.12f, -0.16f, -0.21f, -0.25f, -0.3f,
                       -0.34f, -0.38f, -0.41f, -0.43f, -0.45f, -0.46f, -0.46f, -0.45f, -0.43f,
                       -0.39f, -0.32f, -0.22f, -0.08f, 0.1f,   0.34f,  0.64f};

float x1_boss016F5[26] = {0.37f, 0.67f, 0.92f, 1.1f, 1.22f, 1.28f, 1.3f,  1.31f, 1.3f,  1.27f, 1.24f, 1.19f, 1.15f,
                       1.1f,  1.06f, 1.02f, 1.0f, 0.99f, 0.98f, 0.98f, 0.98f, 0.98f, 0.99f, 0.99f, 1.0f,  1.0f};

float x1_boss016B1[24] = {0.0f,   -0.01f, -0.02f, -0.04f, -0.05f, -0.07f, -0.09f, -0.11f, -0.13f, -0.15f, -0.17f, -0.18f,
                       -0.19f, -0.2f,  -0.2f,  -0.2f,  -0.21f, -0.2f,  -0.16f, -0.1f,  -0.0f,  0.15f,  0.36f,  0.64f};

float x1_boss016B5[27] = {0.39f, 0.76f, 1.08f, 1.34f, 1.5f,  1.56f, 1.56f, 1.53f, 1.49f, 1.44f, 1.38f, 1.32f, 1.26f, 1.19f,
                       1.13f, 1.08f, 1.03f, 1.0f,  0.98f, 0.97f, 0.96f, 0.97f, 0.97f, 0.98f, 0.99f, 1.0f,  1.0f};

float x1_boss017F1[24] = {-0.16f, -0.31f, -0.45f, -0.57f, -0.68f, -0.77f, -0.85f, -0.91f, -0.95f, -0.98f, -0.99f, -0.99f,
                       -0.96f, -0.92f, -0.87f, -0.8f,  -0.72f, -0.62f, -0.5f,  -0.35f, -0.17f, 0.04f,  0.3f,   0.63f};

float x1_boss017F5[24] = {0.33f, 0.6f,  0.81f, 0.95f, 1.04f, 1.1f,  1.13f, 1.15f, 1.16f, 1.16f, 1.16f, 1.16f,
                       1.15f, 1.14f, 1.12f, 1.1f,  1.09f, 1.07f, 1.06f, 1.04f, 1.03f, 1.02f, 1.01f, 1.0f};

float x1_boss017B1[24] = {-0.01f, -0.04f, -0.08f, -0.13f, -0.19f, -0.26f, -0.33f, -0.4f,  -0.46f, -0.52f, -0.58f, -0.62f,
                       -0.64f, -0.65f, -0.64f, -0.61f, -0.55f, -0.47f, -0.37f, -0.23f, -0.08f, 0.1f,   0.33f,  0.63f};

float x1_boss017B5[24] = {0.31f, 0.56f, 0.76f, 0.91f, 1.02f, 1.11f, 1.17f, 1.23f, 1.26f, 1.28f, 1.3f,  1.3f,
                       1.29f, 1.28f, 1.26f, 1.23f, 1.2f,  1.17f, 1.13f, 1.1f,  1.07f, 1.04f, 1.02f, 1.01f};

float x1_boss019F1[54] = {0.01f,  0.03f,  0.07f,  0.12f,  0.17f,  0.22f,  0.26f,  0.3f,   0.33f,  0.34f,  0.32f,
                       0.29f,  0.23f,  0.13f,  0.0f,   -0.21f, -0.53f, -0.93f, -1.39f, -1.87f, -2.37f, -2.84f,
                       -3.28f, -3.64f, -3.91f, -4.12f, -4.3f,  -4.45f, -4.58f, -4.67f, -4.74f, -4.78f, -4.79f,
                       -4.76f, -4.71f, -4.62f, -4.5f,  -4.34f, -4.14f, -3.91f, -3.65f, -3.38f, -3.08f, -2.77f,
                       -2.45f, -2.11f, -1.77f, -1.42f, -1.07f, -0.72f, -0.37f, -0.03f, 0.32f,  0.65f};

float x1_boss019F5[29] = {0.23f, 0.44f, 0.66f, 0.86f, 1.0f,  1.1f,  1.18f, 1.24f, 1.3f,  1.34f,
                       1.36f, 1.38f, 1.39f, 1.39f, 1.38f, 1.36f, 1.34f, 1.32f, 1.29f, 1.25f,
                       1.22f, 1.18f, 1.15f, 1.12f, 1.08f, 1.06f, 1.03f, 1.02f, 1.0f};

float x1_boss019B1[19] = {-0.01f, -0.05f, -0.11f, -0.17f, -0.25f, -0.32f, -0.4f, -0.46f, -0.5f, -0.52f,
                       -0.51f, -0.45f, -0.35f, -0.22f, -0.06f, 0.13f,  0.33f, 0.55f,  0.78f};

float x1_boss019B5[19] = {0.38f, 0.74f, 1.07f, 1.32f, 1.48f, 1.55f, 1.59f, 1.6f,  1.59f, 1.56f,
                       1.51f, 1.45f, 1.37f, 1.3f,  1.23f, 1.16f, 1.09f, 1.04f, 1.01f};

float x1_boss020F1[5] = {0.0f, 0.02f, 0.07f, 0.14f, 0.25f};

float x1_boss020F5[9] = {0.23f, 0.47f, 0.66f, 0.75f, 0.77f, 0.79f, 0.8f, 0.8f, 0.8f};

float x1_boss020B1[5] = {0.0f, 0.01f, 0.03f, 0.09f, 0.2f};

float x1_boss020B5[9] = {0.17f, 0.39f, 0.61f, 0.73f, 0.76f, 0.79f, 0.8f, 0.8f, 0.8f};

float x1_boss029F1[19] = {0.01f, 0.01f,  0.01f,  0.02f, 0.02f, 0.03f, 0.03f, 0.04f, 0.04f, 0.03f,
                       0.01f, -0.01f, -0.02f, 0.0f,  0.06f, 0.22f, 0.46f, 0.67f, 0.77f};

float x1_boss029F5[29] = {0.1f,  0.25f, 0.4f,  0.55f, 0.72f, 0.88f, 1.0f,  1.07f, 1.12f, 1.14f,
                       1.15f, 1.14f, 1.11f, 1.08f, 1.05f, 1.01f, 0.97f, 0.94f, 0.92f, 0.91f,
                       0.9f,  0.91f, 0.92f, 0.93f, 0.95f, 0.96f, 0.98f, 0.99f, 1.0f};

float x1_boss029B1[19] = {-0.01f, -0.02f, -0.03f, -0.04f, -0.05f, -0.06f, -0.06f, -0.06f, -0.04f, -0.01f,
                       0.02f,  0.07f,  0.14f,  0.21f,  0.31f,  0.43f,  0.57f,  0.73f,  0.89f};

float x1_boss029B5[29] = {0.25f, 0.41f, 0.55f, 0.68f, 0.71f, 0.86f, 0.92f, 0.97f, 1.01f, 1.04f,
                       1.06f, 1.07f, 1.07f, 1.07f, 1.07f, 1.07f, 1.06f, 1.06f, 1.06f, 1.07f,
                       1.07f, 1.07f, 1.07f, 1.06f, 1.04f, 1.03f, 1.02f, 1.01f, 1.0f};

/* The step curves in the original's data order. Each one started on an 8-byte boundary, so a
 * curve with an odd number of values was followed by one float of zero padding, and the
 * movement tables came after the last one. */
#define ADJ_CURVE(name) {x1_##name, (int)(sizeof(x1_##name) / sizeof(x1_##name[0]))}
static const struct {
    const float *values;
    int count;
} adjCurveLayout[] = {
    ADJ_CURVE(chaosF1),   ADJ_CURVE(chaosF5),   ADJ_CURVE(chaosB1),   ADJ_CURVE(chaosB5),   ADJ_CURVE(kosmosF1),
    ADJ_CURVE(kosmosF5),  ADJ_CURVE(kosmosB1),  ADJ_CURVE(kosmosB5),  ADJ_CURVE(shionF1),   ADJ_CURVE(shionF5),
    ADJ_CURVE(shionB1),   ADJ_CURVE(shionB5),   ADJ_CURVE(ziggyF1),   ADJ_CURVE(ziggyF5),   ADJ_CURVE(ziggyB1),
    ADJ_CURVE(ziggyB5),   ADJ_CURVE(momoF1),    ADJ_CURVE(momoF5),    ADJ_CURVE(momoB1),    ADJ_CURVE(momoB5),
    ADJ_CURVE(jrF1),      ADJ_CURVE(jrF5),      ADJ_CURVE(jrB1),      ADJ_CURVE(jrB5),      ADJ_CURVE(virgilF1),
    ADJ_CURVE(virgilF5),  ADJ_CURVE(virgilB1),  ADJ_CURVE(virgilB5),  ADJ_CURVE(vx01F1),    ADJ_CURVE(vx01F5),
    ADJ_CURVE(vx01B1),    ADJ_CURVE(vx01B5),    ADJ_CURVE(vx02F1),    ADJ_CURVE(vx02F5),    ADJ_CURVE(vx02B1),
    ADJ_CURVE(vx02B5),    ADJ_CURVE(vx03F1),    ADJ_CURVE(vx03F5),    ADJ_CURVE(vx03B1),    ADJ_CURVE(vx03B5),
    ADJ_CURVE(vx06F1),    ADJ_CURVE(vx06F5),    ADJ_CURVE(vx06B1),    ADJ_CURVE(vx06B5),    ADJ_CURVE(ag04F1),
    ADJ_CURVE(ag04F5),    ADJ_CURVE(ag04B1),    ADJ_CURVE(ag04B5),    ADJ_CURVE(fema005F1), ADJ_CURVE(fema005F5),
    ADJ_CURVE(fema005B1), ADJ_CURVE(fema005B5), ADJ_CURVE(guno001F1), ADJ_CURVE(guno001F5), ADJ_CURVE(guno001B1),
    ADJ_CURVE(guno001B5), ADJ_CURVE(guno004B1), ADJ_CURVE(guno004B5), ADJ_CURVE(guno005B1), ADJ_CURVE(guno005B5),
    ADJ_CURVE(guno006B1), ADJ_CURVE(guno006B5), ADJ_CURVE(guno010B1), ADJ_CURVE(guno010B5), ADJ_CURVE(guno013F1),
    ADJ_CURVE(guno013F5), ADJ_CURVE(guno013B1), ADJ_CURVE(guno013B5), ADJ_CURVE(guno015B1), ADJ_CURVE(guno015B5),
    ADJ_CURVE(guno017F1), ADJ_CURVE(guno017F5), ADJ_CURVE(guno017B1), ADJ_CURVE(guno017B5), ADJ_CURVE(guno018F1),
    ADJ_CURVE(guno018F5), ADJ_CURVE(guno018B1), ADJ_CURVE(guno018B5), ADJ_CURVE(guno025B1), ADJ_CURVE(guno025B5),
    ADJ_CURVE(utma006F1), ADJ_CURVE(utma006F5), ADJ_CURVE(utma006B1), ADJ_CURVE(utma006B5), ADJ_CURVE(utma007B1),
    ADJ_CURVE(utma007B5), ADJ_CURVE(utre002B1), ADJ_CURVE(utre002B5), ADJ_CURVE(utre003B1), ADJ_CURVE(utre003B5),
    ADJ_CURVE(utre005B1), ADJ_CURVE(utre005B5), ADJ_CURVE(utro001B1), ADJ_CURVE(utro001B5), ADJ_CURVE(utro002F1),
    ADJ_CURVE(utro002F5), ADJ_CURVE(utro002B1), ADJ_CURVE(utro002B5), ADJ_CURVE(utso006B1), ADJ_CURVE(utso006B5),
    ADJ_CURVE(boss001B1), ADJ_CURVE(boss001B5), ADJ_CURVE(boss004F1), ADJ_CURVE(boss004F5), ADJ_CURVE(boss004B1),
    ADJ_CURVE(boss004B5), ADJ_CURVE(boss007B1), ADJ_CURVE(boss007B5), ADJ_CURVE(boss012F1), ADJ_CURVE(boss012F5),
    ADJ_CURVE(boss012B1), ADJ_CURVE(boss012B5), ADJ_CURVE(boss013B1), ADJ_CURVE(boss013B5), ADJ_CURVE(boss014F1),
    ADJ_CURVE(boss014F5), ADJ_CURVE(boss014B1), ADJ_CURVE(boss014B5), ADJ_CURVE(boss016F1), ADJ_CURVE(boss016F5),
    ADJ_CURVE(boss016B1), ADJ_CURVE(boss016B5), ADJ_CURVE(boss017F1), ADJ_CURVE(boss017F5), ADJ_CURVE(boss017B1),
    ADJ_CURVE(boss017B5), ADJ_CURVE(boss019F1), ADJ_CURVE(boss019F5), ADJ_CURVE(boss019B1), ADJ_CURVE(boss019B5),
    ADJ_CURVE(boss020F1), ADJ_CURVE(boss020F5), ADJ_CURVE(boss020B1), ADJ_CURVE(boss020B5), ADJ_CURVE(boss029F1),
    ADJ_CURVE(boss029F5), ADJ_CURVE(boss029B1), ADJ_CURVE(boss029B5),
};
#undef ADJ_CURVE

#define ADJ_CURVE_LAYOUT_COUNT ((int)(sizeof(adjCurveLayout) / sizeof(adjCurveLayout[0])))

/* Value index of a step curve. The original indexed the curve with the motion frame without a
 * bound, so a motion that runs longer than its curve read on into the padding and the curves
 * that followed. This returns the value the original read there. */
static float adjCurveRead(const float *curve, int index) {
    int k;
    int count;

    for (k = 0; k < ADJ_CURVE_LAYOUT_COUNT; k++) {
        if (adjCurveLayout[k].values == curve) {
            break;
        }
    }
    if (k == ADJ_CURVE_LAYOUT_COUNT || index < adjCurveLayout[k].count) {
        return curve[index];
    }
    /* A read into the curves that follow gives the original's value: it is not reported. */
    for (; k < ADJ_CURVE_LAYOUT_COUNT; k++) {
        count = adjCurveLayout[k].count;
        if (index < count) {
            return adjCurveLayout[k].values[index];
        }
        index -= count;
        if (count & 1) {
            if (index == 0) {
                return 0.0f;
            }
            index--;
        }
    }
    /* Past the last curve the original read the movement tables (character ids and curve
     * addresses) as floats. Those values have no meaning on this machine, so this gives zero. */
    {
        static int reported;
        if (!reported) {
            reported = 1;
            X1_ORIGINAL_DEFECT(A4, "unitCmdPosAdj: motion frame past the end of the last step curve");
        }
    }
    return 0.0f;
}

UnitPosAdj x1_adjTblPl[8] = {{1, x1_chaosF1, x1_chaosF5, x1_chaosB1, x1_chaosB5},      {2, x1_kosmosF1, x1_kosmosF5, x1_kosmosB1, x1_kosmosB5},
                          {3, x1_shionF1, x1_shionF5, x1_shionB1, x1_shionB5},      {5, x1_ziggyF1, x1_ziggyF5, x1_ziggyB1, x1_ziggyB5},
                          {6, x1_momoF1, x1_momoF5, x1_momoB1, x1_momoB5},          {7, x1_jrF1, x1_jrF5, x1_jrB1, x1_jrB5},
                          {10, x1_virgilF1, x1_virgilF5, x1_virgilB1, x1_virgilB5}, {0, 0, 0, 0, 0}};

UnitPosAdj x1_adjTblEn[42] = {{17, x1_vx01F1, x1_vx01F5, x1_vx01B1, x1_vx01B5},
                           {18, x1_vx02F1, x1_vx02F5, x1_vx02B1, x1_vx02B5},
                           {19, x1_vx03F1, x1_vx03F5, x1_vx03B1, x1_vx03B5},
                           {22, x1_vx06F1, x1_vx06F5, x1_vx06B1, x1_vx06B5},
                           {26, x1_ag04F1, x1_ag04F5, x1_ag04B1, x1_ag04B5},
                           {67, x1_fema005F1, x1_fema005F5, x1_fema005B1, x1_fema005B5},
                           {34, x1_guno001F1, x1_guno001F5, x1_guno001B1, x1_guno001B5},
                           {50, x1_guno001F1, x1_guno001F5, x1_guno001B1, x1_guno001B5},
                           {59, x1_guno001F1, x1_guno001F5, x1_guno001B1, x1_guno001B5},
                           {37, 0, 0, x1_guno004B1, x1_guno004B5},
                           {38, 0, 0, x1_guno005B1, x1_guno005B5},
                           {39, 0, 0, x1_guno006B1, x1_guno006B5},
                           {43, 0, 0, x1_guno010B1, x1_guno010B5},
                           {46, x1_guno013F1, x1_guno013F5, x1_guno013B1, x1_guno013B5},
                           {48, 0, 0, x1_guno015B1, x1_guno015B5},
                           {50, x1_guno017F1, x1_guno017F5, x1_guno017B1, x1_guno017B5},
                           {51, x1_guno018F1, x1_guno018F5, x1_guno018B1, x1_guno018B5},
                           {58, 0, 0, x1_guno025B1, x1_guno025B5},
                           {82, x1_utma006F1, x1_utma006F5, x1_utma006B1, x1_utma006B5},
                           {83, 0, 0, x1_utma007B1, x1_utma007B5},
                           {92, 0, 0, x1_utre002B1, x1_utre002B5},
                           {93, 0, 0, x1_utre003B1, x1_utre003B5},
                           {95, 0, 0, x1_utre005B1, x1_utre005B5},
                           {97, 0, 0, x1_utro001B1, x1_utro001B5},
                           {98, x1_utro002F1, x1_utro002F5, x1_utro002B1, x1_utro002B5},
                           {104, 0, 0, x1_utso006B1, x1_utso006B5},
                           {151, 0, 0, x1_boss001B1, x1_boss001B5},
                           {154, x1_boss004F1, x1_boss004F5, x1_boss004B1, x1_boss004B5},
                           {159, x1_boss004F1, x1_boss004F5, x1_boss004B1, x1_boss004B5},
                           {160, x1_boss004F1, x1_boss004F5, x1_boss004B1, x1_boss004B5},
                           {161, x1_boss004F1, x1_boss004F5, x1_boss004B1, x1_boss004B5},
                           {185, x1_boss004F1, x1_boss004F5, x1_boss004B1, x1_boss004B5},
                           {157, 0, 0, x1_boss007B1, x1_boss007B5},
                           {162, x1_boss012F1, x1_boss012F5, x1_boss012B1, x1_boss012B5},
                           {163, 0, 0, x1_boss013B1, x1_boss013B5},
                           {164, x1_boss014F1, x1_boss014F5, x1_boss014B1, x1_boss014B5},
                           {166, x1_boss016F1, x1_boss016F5, x1_boss016B1, x1_boss016B5},
                           {167, x1_boss017F1, x1_boss017F5, x1_boss017B1, x1_boss017B5},
                           {169, x1_boss019F1, x1_boss019F5, x1_boss019B1, x1_boss019B5},
                           {170, x1_boss020F1, x1_boss020F5, x1_boss020B1, x1_boss020B5},
                           {179, x1_boss029F1, x1_boss029F5, x1_boss029B1, x1_boss029B5},
                           {0, 0, 0, 0, 0}};

const char x1_unitCmdCreateIDUAPOText[48] = "** Create (ID=%d) U=%X A=%X P=%X O=%X **\n";

const char x1_unitCmdRemoveUAPOText[40] = "** Remove (%d) U=%X A=%X P=%X O=%X **\n";

const char x1_unitCmdUnitEnInitENOverText[24] = "** unitEnInit: EN over\n";

const char x1_unitCmdJobTypeErrTidText[32] = "** JobType err -> %d tid=%d\n";

const char x1_unitCmdTgtSetErrText[24] = "\n** unitCmdTgtSet: err\n";

const char x1_unitCmdMoveChaErrText[40] = "** unitCmdMoveCha: err -> %d\n";

const char x1_unitCmdMotSetMotPackFlagText[48] = "** MotSet: Mot=%d Pack=%d flag=%X (%X) **\n";

const char x1_unitCmdIntrText[16] = "** Intr=%f\n";

static CalcSpline sSp;

static float cPoint[32];
