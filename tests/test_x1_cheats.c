/* Synthetic unit tests for Episode I cheats, hooks, value editors, and bug fixes.
 *
 * Uses synthetic battle data, unit records, and field actors (no disc files required). */
#include "x1_cheats.h"
#include "x1_overlay.h"
#include "x1_quick_heal.h"
#include "main/act_1.h"
#include "main/data.h"
#include "main/enemy_1.h"
#include "main/enemy_3.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/menu_1.h"
#include "main/party.h"
#include "main/save_block.h"
#include "main/sdv.h"
#include "main/set_motion.h"
#include "ov01/actor.h"
#include "ov01/battle_init.h"
#include "ov01/calc.h"
#include "ov01/data_unit_org_get.h"
#include "ov01/unit_cmd.h"
#include "ztest.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#undef printf

/* ---- External game functions & globals under test ---- */
extern Actor x1_actor[ACTOR_COUNT];
extern EnemyWorkEntry x1_enepc[ENEMY_COUNT];
extern unsigned char x1_SaveData[];

extern void *x1_dataUnitOrgGet(int entry);
extern void *x1_dataPlChaGet(int cid);
extern void *x1_dataItmGet(int entry);
extern EthRecord *x1_dataEthGet(int entry);
extern TecRecord *x1_dataTecGet(int entry);
extern WpnRecord *x1_dataWpnGet(int entry);
extern void *x1_dataGainGet(int entry);
extern unsigned char *x1_dataExpTblGet(void);
extern void *x1_dataParaTblGet(int entry);
extern void *x1_dataSpecTblGet(int entry);
extern short x1_dataSpecLearnGet(int cid, int specialId);
extern const char **x1_dataItmNameGet(int index);

extern int x1_calcCrit(BattleUnit *self, TgtCmd *arg, int *out, int *dmg);
extern int x1_calcBoostChk(BattleUnit *unit, int mode);
extern int x1_calcEthEnableChk(BattleUnit *unit, int etherId);
extern int x1_calcWpnEnableChk(BattleUnit *unit, int slot);
extern int x1_calcWpnUse(BattleUnit *unit, int slot);
extern int x1_calcStatSetChk(BattleUnit *unit, int category, int flag, int force);
extern int x1_calcResult(int *results);
extern int x1_calcLvUp(int cid, int exp, char *res);
extern void x1_cfEventSet(u8 cfEvent);
extern void x1_xglRandSeedInit(void);

extern void x1_unitParaInit(BattleUnit *unit, int charaId, int flag);
extern int x1_unitTblSet(int side, BattleUnit *unit);
extern int x1_unitTblRemove(BattleUnit *unit);

typedef struct TestStatUnit {
    BattleUnit *unit;
    int cmd;
    int hpBonus;
} TestStatUnit;

extern int x1_stat1Proc(TestStatUnit *stat);
extern int x1_convKey2unit(BattleUnit *unit, int *command, ManWork *input, BattleUnit *targetUnit);
extern int x1_specNusumuProc(ScenarioBatExec *exec, BattleUnit **dest);
extern void x1_monsGainInit(void);
extern void x1_monsGainSet(BattleUnit *unit);

extern void x1_ACT_updateEnemy(Actor *self);
extern void x1_Enemy_Damage_Explosion(Actor *self);

/* ---- Minimal stand-ins so synthetic tests need no disc/renderer state ---- */
static int s_last_dmg_val;
static int s_dmg_val_calls;

void x1_dmgValPut(int flag, ScenarioDstEntry *rec) {
    (void)flag;
    s_dmg_val_calls++;
    s_last_dmg_val = rec ? rec->word08 : 0;
}

void x1_unitCmdClear(BattleUnit *unit) {
    (void)unit;
}

void x1_unitCmdSet(BattleUnit *unit, CmdEntry *cmd) {
    (void)unit;
    (void)cmd;
}

short x1_ACT_getInUseId(Actor *actor) {
    return actor ? actor->inUseId : 0;
}

void x1_battleMsgPut(int x, int y, const char *text, int frames) {
    (void)x;
    (void)y;
    (void)text;
    (void)frames;
}

void x1_decoEffCall(BattleUnit *unit, int type) {
    (void)unit;
    (void)type;
}

int x1_sndSysSePlay(int soundId) {
    (void)soundId;
    return 0;
}

int x1_menuTimeGet(void) {
    return 0;
}

int x1_menuTimeXGet(void) {
    return 1;
}

void x1_Enemy_ActionReady(Actor *actor, signed char action) {
    if (!actor)
        return;
    x1_enepc[actor->number].action = action;
    x1_enepc[actor->number].hit_count = 0;
}

void x1_GameIdLightSet(Actor *actor, int mode) {
    (void)actor;
    (void)mode;
}

void x1_Start_Enemy_Command(Actor *actor) {
    (void)actor;
}

void x1_Check_Locater(Actor *actor) {
    (void)actor;
}

void x1_ActStepBegin(Actor *actor) {
    (void)actor;
}

void x1_ActStepMotion(Actor *actor) {
    (void)actor;
}

void x1_Script_Action(Actor *actor) {
    (void)actor;
}

int x1_RES_GetEnemySeType(int sound_id) {
    (void)sound_id;
    return 0;
}

int x1_RES_GetEnemySeBank(int sound_id) {
    (void)sound_id;
    return -1;
}

unsigned char x1_TM_Enemy_Move_Step(int actor_number, Vector4 *step_limit, float speed) {
    (void)actor_number;
    (void)step_limit;
    (void)speed;
    return 1;
}

/* ---- Synthetic data setup ---- */
typedef struct TestItemRecord {
    int price;
    u16 use_flags;
    u8 pad_06[2];
    u8 trg_flags;
    u8 use_flags_byte;
    u8 power;
    u8 target_sel;
    u16 attributes;
    u16 value;
    short sound;
    u8 pad_12[2];
} TestItemRecord;

typedef struct SynthUnit {
    BattleUnit unit;
    BattleWork work;
    CalcUnitParam up;
    Actor actor;
} SynthUnit;

static void init_synth_unit(SynthUnit *s, int chara_id, int is_enemy, short max_hp, short hp, short max_ep, short ep) {
    memset(s, 0, sizeof(*s));
    s->unit.work = &s->work;
    s->unit.x1_actor = &s->actor;
    s->work.up = &s->up;
    s->work.flags = is_enemy ? ACTOR_FLAG_ENEMY : 0;
    s->up.charaId = (short)chara_id;
    s->up.baseCharaId = (short)chara_id;
    s->up.maxHp = max_hp;
    s->up.currentHp = hp;
    s->up.maxEp = max_ep;
    s->up.currentEp = ep;
    s->up.baseAtk = 50;
    s->up.phyDefense = 10;
    s->up.magAttack = 50;
    s->up.magDefense = 10;
    s->up.hitStat = 50;
    s->up.evadeStat = 1;
    s->up.agility = 10;
    s->up.level = 10;
    s->up.bcLimit = 3;
    s->up.bcValue = 0;
    s->up.dblActKind = 0;
}

static void clear_unit_table(void) {
    BattleUnit **table = 0;
    int count = x1_unitTblGet(2, &table);
    int i;
    for (i = 0; table && i < count; i++) {
        if (table[i] != 0)
            x1_unitTblRemove(table[i]);
    }
}

static void init_batdat(void) {
    TestItemRecord *it;
    EthRecord *eth;
    TecRecord *tec;
    WpnRecord *wpn;
    UnitInitData *uid;
    unsigned char *gain;
    unsigned char *exp_tbl;
    unsigned short *para_tbl;
    unsigned short *spec_tbl;
    int i;

    memset(&x1_batDatBuf, 0, sizeof(x1_batDatBuf));
    x1_batDatBuf.header.unitInitOffset = (int)offsetof(BattleDataStorage, unitInitBytes);
    x1_batDatBuf.header.techniqueOffset = (int)offsetof(BattleDataStorage, techniqueBytes);
    x1_batDatBuf.header.weaponOffset = (int)offsetof(BattleDataStorage, weapons);
    x1_batDatBuf.header.ethOffset = (int)offsetof(BattleDataStorage, ethBytes);
    x1_batDatBuf.header.itmOffset = (int)offsetof(BattleDataStorage, items);
    x1_batDatBuf.header.attOffset = (int)offsetof(BattleDataStorage, bullets);
    x1_batDatBuf.header.accessoryOffset = (int)offsetof(BattleDataStorage, accessories);
    x1_batDatBuf.header.skillOffset = (int)offsetof(BattleDataStorage, skillBytes);
    x1_batDatBuf.header.gainOffset = (int)offsetof(BattleDataStorage, gainBytes);
    x1_batDatBuf.header.experienceOffset = (int)offsetof(BattleDataStorage, levelData.experience);
    x1_batDatBuf.header.parameterOffset = (int)offsetof(BattleDataStorage, levelData.parameters);
    x1_batDatBuf.header.specialTableOffset = (int)offsetof(BattleDataStorage, specialTableBytes);

    /* Item 1: field HP heal (150 HP). */
    it = (TestItemRecord *)x1_dataItmGet(1);
    it->use_flags = 0x8000;
    it->trg_flags = 0x40;
    it->power = 3;
    it->attributes = 0x0001;

    /* Technique 1: normal physical attack (jobType 0, guaranteed hit via TEC_FLAG_NO_HIT_ROLL = 0x200). */
    tec = x1_dataTecGet(1);
    tec->attr = 0x80;
    tec->epCost = 0;
    tec->flags = 0x200; /* TEC_FLAG_NO_HIT_ROLL */
    tec->jobType = 0;
    tec->powLevBase = 10;
    tec->kind = 0;

    /* Technique 2: single heal ether (jobType 1, cost 4 EP, Eatk * 10). */
    eth = x1_dataEthGet(1);
    eth->tecId = 2;
    tec = x1_dataTecGet(2);
    tec->attr = 0x40;
    tec->epCost = 4;
    tec->flags = 0x200;
    tec->jobType = 1;
    tec->powLevBase = 10;

    /* Technique 3: EP damage attack (jobType 0 + flags 0x40 -> mode 3). */
    tec = x1_dataTecGet(3);
    tec->attr = 0x80;
    tec->epCost = 6;
    tec->flags = 0x200 | 0x40; /* EP damage */
    tec->jobType = 0;
    tec->powLevBase = 5;

    /* Technique 4: status-only ether (jobType 3, 0% chance so it fails to mode 0). */
    tec = x1_dataTecGet(4);
    tec->attr = 0x80;
    tec->epCost = 2;
    tec->flags = 0x200;
    tec->jobType = 3; /* status-only */
    tec->statCategory = 0;
    tec->statRate = 0;
    tec->statMask = 1;

    /* Technique 5: HP drain attack (jobType 5 -> mode 7). */
    tec = x1_dataTecGet(5);
    tec->attr = 0x80;
    tec->epCost = 0;
    tec->flags = 0x200;
    tec->jobType = 5;
    tec->powLevBase = 4;

    /* Weapon 1: ammo weapon with EP cost (tecId 3 -> 6 EP, apCost 2, equipped 5 rounds). */
    wpn = x1_dataWpnGet(1);
    wpn->attack = 20;
    wpn->flags = 0x100;
    wpn->apCost = 2;
    wpn->equipped = 5;
    wpn->tecId = 3;

    /* Enemy unit init record for ID 33. */
    uid = x1_dataUnitInitGet(33);
    uid->maxHp = 500;
    uid->maxEp = 20;

    /* Gain record for enemy ID 33 (dataGainGet(33) == gainBytes + 0). */
    gain = (unsigned char *)x1_dataGainGet(33);
    memset(gain, 0, 0x14);
    *(int *)(gain + 0x00) = 100;           /* exp */
    *(unsigned short *)(gain + 0x04) = 50; /* money */
    gain[0x06] = 10;                       /* tp */
    gain[0x07] = 20;                       /* ep */
    gain[0x08] = 30;                       /* sp */
    gain[0x0A] = 0;                        /* normal drop rate 0% */
    gain[0x0B] = 0;                        /* rare drop rate 0% */
    gain[0x0D] = 0;                        /* normal item grp 0 */
    gain[0x0E] = 0;                        /* rare item grp 0 */
    gain[0x10] = 1;                        /* normal item id 1 */
    gain[0x11] = 2;                        /* rare item id 2 */

    /* Item names so specNusumuProc succeeds without mounted text pack. */
    *x1_dataItmNameGet(1) = "normal_item";
    *x1_dataItmNameGet(2) = "rare_item";

    /* Experience table: 100 EXP per level. */
    exp_tbl = x1_dataExpTblGet();
    for (i = 0; i < 99; i++) {
        int val = 100;
        memcpy(exp_tbl + i * 4, &val, sizeof(val));
    }

    /* Parameter growth targets for character 1. */
    para_tbl = (unsigned short *)x1_dataParaTblGet(1);
    for (i = 0; i < 16; i++)
        para_tbl[i] = 100;

    /* Special table for character 1: 8 learnable specs at level 2 (ids 1..8) to test learnedIds[6] fix. */
    spec_tbl = (unsigned short *)x1_dataSpecTblGet(1);
    for (i = 0; i < 8; i++) {
        spec_tbl[i * 2 + 0] = (unsigned short)(i + 1); /* spec id */
        spec_tbl[i * 2 + 1] = 2;                       /* required level */
    }
}

static void setup_org_member(int id, short max_hp, short hp, short max_ep, short ep) {
    MenuUnitOrg *org = (MenuUnitOrg *)x1_dataUnitOrgGet(id);
    MenuPlayerRecord *pl = (MenuPlayerRecord *)x1_dataPlChaGet(id);

    memset(org, 0, sizeof(*org));
    memset(pl, 0, sizeof(*pl));
    org->maxHp = max_hp;
    org->hp = hp;
    org->maxEp = max_ep;
    org->ep = ep;
    org->attack = 20;
    org->phyDefense = 15;
    org->magAttack = 25;
    org->magDefense = 15;
    org->hitStat = 10;
    org->evadeStat = 10;
    org->agility = 10;
    org->level = 1;
    ((CalcUnitParam *)org)->charaId = (short)id;
    pl->nextExp = 100;
}

static void test_state_and_reset(void) {
    x1_cheats_reset();
    ZTEST_CHECK(!x1_cheat_no_damage());
    ZTEST_CHECK(!x1_cheat_infinite_ep());
    ZTEST_CHECK(!x1_cheat_max_ap());
    ZTEST_CHECK(!x1_cheat_max_boost());
    ZTEST_CHECK(!x1_cheat_always_crit());
    ZTEST_CHECK(!x1_cheat_one_hit_kill());
    ZTEST_CHECK(!x1_cheat_guaranteed_drops());
    ZTEST_CHECK(!x1_cheat_guaranteed_rare_steal());
    ZTEST_CHECK(!x1_cheat_no_item_consume());
    ZTEST_CHECK(!x1_cheat_enemies_ignore());
    ZTEST_CHECK(!x1_cheat_no_encounters());
    ZTEST_CHECK_EQ(x1_cheat_exp_mult(), 1);
    ZTEST_CHECK_EQ(x1_cheat_tp_mult(), 1);
    ZTEST_CHECK_EQ(x1_cheat_ep_pts_mult(), 1);
    ZTEST_CHECK_EQ(x1_cheat_sp_mult(), 1);
    ZTEST_CHECK_EQ(x1_cheat_gold_mult(), 1);

    x1_cheat_set_exp_mult(0);
    ZTEST_CHECK_EQ(x1_cheat_exp_mult(), 1);
    x1_cheat_set_exp_mult(99);
    ZTEST_CHECK_EQ(x1_cheat_exp_mult(), 10);

    x1_cheat_set_no_damage(true);
    x1_cheat_set_gold_mult(7);
    ZTEST_CHECK(x1_cheat_no_damage());
    ZTEST_CHECK_EQ(x1_cheat_gold_mult(), 7);

    x1_cheats_reset();
    ZTEST_CHECK(!x1_cheat_no_damage());
    ZTEST_CHECK_EQ(x1_cheat_exp_mult(), 1);
    ZTEST_CHECK_EQ(x1_cheat_gold_mult(), 1);
}

static void test_no_damage_and_stat_dot(void) {
    SynthUnit party, agws, enemy;
    TgtCmd cmd;
    CalcHitInfo hit;
    TestStatUnit su;

    x1_cheats_reset();
    init_synth_unit(&party, 1, 0, 500, 300, 20, 10);
    init_synth_unit(&agws, 17, 0, 1000, 800, 20, 10);
    agws.up.flags |= CALC_UNIT_FLAG_IS_AGWS;
    init_synth_unit(&enemy, 33, 1, 500, 200, 20, 10);

    x1_cheat_set_no_damage(true);

    /* x1_calcHp: blocks damage on party & AGWS, preserves healing, still damages enemy. */
    ZTEST_CHECK_EQ(x1_calcHp(&party.unit, -100), 1);
    ZTEST_CHECK_EQ(party.up.currentHp, 300);
    ZTEST_CHECK_EQ(x1_calcHp(&agws.unit, -400), 1);
    ZTEST_CHECK_EQ(agws.up.currentHp, 800);
    ZTEST_CHECK_EQ(x1_calcHp(&party.unit, 50), 1);
    ZTEST_CHECK_EQ(party.up.currentHp, 350);
    ZTEST_CHECK_EQ(x1_calcHp(&enemy.unit, -50), 1);
    ZTEST_CHECK_EQ(enemy.up.currentHp, 150);

    /* x1_calcHpDmg: enemy HP drain (mode 7 & 8) on party zeroes damage and enemy heal. */
    x1_calcHpDmg(&enemy.unit, &party.unit, 7, 80);
    ZTEST_CHECK_EQ(party.up.currentHp, 350);
    ZTEST_CHECK_EQ(enemy.up.currentHp, 150);
    x1_calcHpDmg(&enemy.unit, &party.unit, 8, 80);
    ZTEST_CHECK_EQ(party.up.currentHp, 350);
    ZTEST_CHECK_EQ(enemy.up.currentHp, 150);

    /* Party HP drain on enemy still works. */
    x1_calcHpDmg(&party.unit, &enemy.unit, 7, 40);
    ZTEST_CHECK_EQ(enemy.up.currentHp, 110);
    ZTEST_CHECK_EQ(party.up.currentHp, 390);

    /* x1_calcStatSetChk: blocks instant-death (1, 0x100) on party even with force=1, allows on enemy. */
    ZTEST_CHECK_EQ(x1_calcStatSetChk(&party.unit, 1, 0x100, 0), 0);
    ZTEST_CHECK_EQ(x1_calcStatSetChk(&party.unit, 1, 0x100, 1), 0);
    ZTEST_CHECK_EQ(x1_calcStatSetChk(&party.unit, 0, 0x1, 0), 1);
    ZTEST_CHECK_EQ(x1_calcStatSetChk(&enemy.unit, 1, 0x100, 0), 1);

    /* x1_calcHitDmg: enemy attack on party is zeroed and marked blocked (0x200). */
    memset(&cmd, 0, sizeof(cmd));
    memset(&hit, 0, sizeof(hit));
    cmd.tecId = 1;
    cmd.target = &party.unit;
    cmd.itmId = -1;
    cmd.mode = TGT_CMD_MODE_ATTACK;
    x1_calcHitDmg(&enemy.unit, &cmd, &hit);
    ZTEST_CHECK_EQ(hit.damage, 0);
    ZTEST_CHECK_EQ(hit.ichigekiHit, 0);
    ZTEST_CHECK((hit.result & 0x200) != 0);

    /* x1_stat1Proc: poison DoT (0, 0x800) suppressed on party, regen (6, 0x200) preserved, enemy DoT still hurts. */
    party.up.statActiveMask[0] = 0x800;
    su.unit = &party.unit;
    su.cmd = 1;
    su.hpBonus = 0;
    s_dmg_val_calls = 0;
    ZTEST_CHECK_EQ(x1_stat1Proc(&su), 0);
    ZTEST_CHECK_EQ(party.up.currentHp, 390);
    ZTEST_CHECK_EQ(s_dmg_val_calls, 0);

    /* Regen (6, 0x200) at cmd=4 still heals party by maxHp/10 (50). */
    party.up.statActiveMask[0] = 0;
    party.up.statActiveMask[6] = 0x200;
    su.cmd = 4;
    ZTEST_CHECK_EQ(x1_stat1Proc(&su), 1);
    ZTEST_CHECK_EQ(party.up.currentHp, 440);

    /* Enemy poison DoT still hurts enemy. */
    enemy.up.statActiveMask[0] = 0x800;
    su.unit = &enemy.unit;
    su.cmd = 1;
    ZTEST_CHECK_EQ(x1_stat1Proc(&su), 1);
    ZTEST_CHECK_EQ(enemy.up.currentHp, 10);

    x1_cheats_reset();
}

static void test_infinite_ep(void) {
    SynthUnit party, enemy;
    TestStatUnit su;
    ZgsQuickHealResult qh_res;
    MenuUnitOrg *u1;

    x1_cheats_reset();
    clear_unit_table();
    init_synth_unit(&party, 1, 0, 500, 300, 20, 0);
    init_synth_unit(&enemy, 33, 1, 500, 300, 20, 10);
    party.up.weaponId[0] = 1;
    party.up.attachmentId[0] = 1;
    party.up.wpnSlotValue[0] = 5;
    party.up.dblActKind = 6;
    x1_unitTblSet(0, &party.unit);
    x1_unitTblSet(1, &enemy.unit);

    /* With cheat OFF: 0 EP refuses ether and EP weapon. */
    ZTEST_CHECK_EQ(x1_calcEthEnableChk(&party.unit, 1), 0);
    ZTEST_CHECK_EQ(x1_calcWpnEnableChk(&party.unit, 0), 0);

    /* With cheat ON: 0 EP allows both ether and weapon, and EP drain/spend are blocked. */
    x1_cheat_set_infinite_ep(true);
    ZTEST_CHECK_EQ(x1_calcEthEnableChk(&party.unit, 1), 1);
    ZTEST_CHECK_EQ(x1_calcWpnEnableChk(&party.unit, 0), 1);

    party.up.currentEp = 10;
    x1_calcEp(&party.unit, -6);
    ZTEST_CHECK_EQ(party.up.currentEp, 10);
    x1_calcEp(&party.unit, 5);
    ZTEST_CHECK_EQ(party.up.currentEp, 15);
    x1_calcEp(&enemy.unit, -4);
    ZTEST_CHECK_EQ(enemy.up.currentEp, 6);

    /* EP drain modes 9 & 10 from enemy to party zeroed. */
    x1_calcHpDmg(&enemy.unit, &party.unit, 9, 5);
    ZTEST_CHECK_EQ(party.up.currentEp, 15);
    ZTEST_CHECK_EQ(enemy.up.currentEp, 6);

    /* EP DoT (1, 0x20) at cmd=2 suppressed on party. */
    party.up.statActiveMask[1] = 0x20;
    su.unit = &party.unit;
    su.cmd = 2;
    su.hpBonus = 0;
    ZTEST_CHECK_EQ(x1_stat1Proc(&su), 0);
    ZTEST_CHECK_EQ(party.up.currentEp, 15);

    /* Quick Heal with 0 EP caster uses healing ether and spends 0 EP. */
    {
        PartyDataPrefix *p = x1_PartyDataGet();
        memset(p, 0, sizeof(*p));
        p->attack_slots[0].party_id = 1;
        p->friend_mask = 1u;
        memset(x1_itmBox, 0, sizeof(x1_itmBox));
        setup_org_member(1, 500, 300, 20, 0);
        u1 = (MenuUnitOrg *)x1_dataUnitOrgGet(1);
        u1->etherId[0] = 1;
        ZTEST_CHECK_EQ(x1_quick_heal_run(ZGAME_QUICK_HEAL_SKILLS_FIRST, &qh_res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(u1->hp, 500);
        ZTEST_CHECK_EQ(u1->ep, 0);
        ZTEST_CHECK_EQ(qh_res.skills_used, 1);
        ZTEST_CHECK_EQ(qh_res.ep_spent, 0);
    }

    clear_unit_table();
    x1_cheats_reset();
}

static void test_max_ap_and_max_boost(void) {
    SynthUnit party, enemy;

    x1_cheats_reset();
    init_synth_unit(&party, 1, 0, 500, 500, 20, 20);
    init_synth_unit(&enemy, 33, 1, 500, 500, 20, 20);

    /* Max AP sets dblActKind = 6 on party turn start, does not affect enemy, and AP still spends. */
    x1_cheat_set_max_ap(true);
    party.up.dblActKind = 0;
    enemy.up.dblActKind = 0;
    x1_calcTurnStart(&party.unit);
    ZTEST_CHECK_EQ(party.up.dblActKind, 6);
    x1_calcAp(&party.unit, -2);
    ZTEST_CHECK_EQ(party.up.dblActKind, 4);
    x1_calcTurnStart(&enemy.unit);
    ZTEST_CHECK_EQ(enemy.up.dblActKind, 4);

    /* Max Boost: unitParaInit sets bcValue=3 for flag=0 (party), NOT for flag=1 (enemy). */
    x1_cheat_set_max_boost(true);
    setup_org_member(1, 500, 500, 20, 20);
    x1_unitParaInit(&party.unit, 1, 0);
    ZTEST_CHECK_EQ(party.work.up->bcValue, 3);
    x1_unitParaInit(&enemy.unit, 33, 1);
    ZTEST_CHECK_EQ(enemy.work.up->bcValue, 0);

    /* Boost check passes at bcValue=0 for party when max_boost is on, and calcBc(-1) keeps bcLimit. */
    party.work.up->bcValue = 0;
    ZTEST_CHECK_EQ(x1_calcBoostChk(&party.unit, 1), 1);
    x1_calcBc(&party.unit, -1);
    ZTEST_CHECK_EQ(party.work.up->bcValue, party.work.up->bcLimit);

    x1_cheat_set_max_boost(false);
    party.work.up->bcValue = 0;
    ZTEST_CHECK_EQ(x1_calcBoostChk(&party.unit, 1), 0);

    x1_cheats_reset();
}

static void test_always_crit_and_one_hit_kill(void) {
    SynthUnit party, ally, enemy;
    TgtCmd cmd;
    CalcHitInfo hit;
    int i, out, dmg, non_crit_ally = 0;

    x1_cheats_reset();
    x1_xglRandSeedInit();
    init_synth_unit(&party, 1, 0, 500, 500, 20, 20);
    init_synth_unit(&ally, 2, 0, 500, 500, 20, 20);
    init_synth_unit(&enemy, 33, 1, 15000, 12000, 20, 20);

    /* Always crit: party -> enemy always crits; confused party -> ally does NOT force 100%; blocked does not crit. */
    x1_cheat_set_always_crit(true);
    memset(&cmd, 0, sizeof(cmd));
    cmd.tecId = 1;
    cmd.itmId = -1;
    cmd.mode = TGT_CMD_MODE_ATTACK;

    for (i = 0; i < 30; i++) {
        cmd.target = &enemy.unit;
        out = 1;
        dmg = 100;
        ZTEST_CHECK_EQ(x1_calcCrit(&party.unit, &cmd, &out, &dmg), 1);
        ZTEST_CHECK((out & 0x100) != 0);
        ZTEST_CHECK_EQ(dmg, 150);
    }

    /* Blocked hit (0x200) must not crit. */
    cmd.target = &enemy.unit;
    out = 0x201;
    dmg = 100;
    ZTEST_CHECK_EQ(x1_calcCrit(&party.unit, &cmd, &out, &dmg), 0);

    /* Confused party -> ally must not force crit. */
    party.work.flags &= ~0x2000;
    for (i = 0; i < 40; i++) {
        party.work.flags &= ~0x2000;
        cmd.target = &ally.unit;
        out = 1;
        dmg = 100;
        if (x1_calcCrit(&party.unit, &cmd, &out, &dmg) == 0)
            non_crit_ally++;
    }
    ZTEST_CHECK(non_crit_ally > 0);

    /* One-hit kill + always crit: kills 12000 HP enemy and preserves 0x100 crit bit. */
    x1_cheat_set_one_hit_kill(true);
    x1_cfEventSet(0);
    memset(&hit, 0, sizeof(hit));
    cmd.tecId = 1;
    cmd.target = &enemy.unit;
    cmd.mode = TGT_CMD_MODE_ATTACK;
    x1_calcHitDmg(&party.unit, &cmd, &hit);
    ZTEST_CHECK_EQ(hit.damage, 12000);
    ZTEST_CHECK_EQ(hit.ichigekiHit, 1);
    ZTEST_CHECK((hit.result & 0x100) != 0);

    /* cfEventGet() & 1 (invincible event enemy): must keep damage 0. */
    x1_cfEventSet(1);
    memset(&hit, 0, sizeof(hit));
    x1_calcHitDmg(&party.unit, &cmd, &hit);
    ZTEST_CHECK_EQ(hit.damage, 0);
    x1_cfEventSet(0);

    /* Untargetable/immortal enemy with up->flags & 0x80: one-hit kill must NOT trigger (even on mode 7 HP drain). */
    enemy.up.flags |= 0x80;
    memset(&hit, 0, sizeof(hit));
    cmd.tecId = 5;
    x1_calcHitDmg(&party.unit, &cmd, &hit);
    ZTEST_CHECK(hit.damage < 12000);
    ZTEST_CHECK_EQ(hit.ichigekiHit, 0);
    enemy.up.flags &= ~0x80;

    /* Failed status ether (tecId 4, jobType 3, 0% rate): mode becomes 0, must NOT trigger one-hit kill. */
    memset(&hit, 0, sizeof(hit));
    cmd.tecId = 4;
    cmd.mode = TGT_CMD_MODE_ETHER;
    x1_calcHitDmg(&party.unit, &cmd, &hit);
    ZTEST_CHECK_EQ(hit.damage, 0);
    ZTEST_CHECK_EQ(hit.ichigekiHit, 0);

    /* Enemy -> party must NOT trigger one-hit kill. */
    memset(&hit, 0, sizeof(hit));
    cmd.tecId = 1;
    cmd.target = &party.unit;
    cmd.mode = TGT_CMD_MODE_ATTACK;
    x1_calcHitDmg(&enemy.unit, &cmd, &hit);
    ZTEST_CHECK(hit.damage < 500);

    x1_cheats_reset();
}

static void test_drops_steal_and_no_consume(void) {
    SynthUnit party, enemy;
    ScenarioBatExec exec;
    BattleUnit *dest;
    MonsGain *mg;
    ManWork inp;
    int command[4];
    int i;
    ZgsQuickHealResult qh_res;
    MenuUnitOrg *u1;

    x1_cheats_reset();
    init_synth_unit(&party, 1, 0, 500, 500, 20, 20);
    init_synth_unit(&enemy, 33, 1, 500, 500, 20, 20);
    enemy.up.lastAttacker = &party.unit;

    /* Guaranteed drops: drops BOTH rare (id 2) and normal (id 1) even with 0% drop rates. */
    x1_cheat_set_guaranteed_drops(true);
    x1_monsGainInit();
    x1_monsGainSet(&enemy.unit);
    mg = x1_monsGainPtrGet();
    ZTEST_CHECK_EQ(mg->num, 2);
    ZTEST_CHECK_EQ(mg->item[0], 2);
    ZTEST_CHECK_EQ(mg->item[1], 1);

    /* Respects stolen flag (7, 8): only normal drops. */
    x1_monsGainInit();
    enemy.up.statActiveMask[7] = 8;
    x1_monsGainSet(&enemy.unit);
    ZTEST_CHECK_EQ(mg->num, 1);
    ZTEST_CHECK_EQ(mg->item[0], 1);

    /* Respects cap at 8 drops (never overflows). */
    x1_monsGainInit();
    enemy.up.statActiveMask[7] = 0;
    for (i = 0; i < 6; i++)
        x1_monsGainSet(&enemy.unit);
    ZTEST_CHECK_EQ(mg->num, 8);

    /* Guaranteed rare steal: steals rare first, then normal, then nothing. */
    x1_cheat_set_guaranteed_rare_steal(true);
    memset(x1_itmBox, 0, sizeof(x1_itmBox));
    enemy.up.statActiveMask[7] = 0;
    memset(&exec, 0, sizeof(exec));
    exec.unit = &party.unit;
    exec.tecId = 1;
    dest = &enemy.unit;
    ZTEST_CHECK_EQ(x1_specNusumuProc(&exec, &dest), 1);
    ZTEST_CHECK_EQ(x1_dataItmBoxChk(2), 1);
    ZTEST_CHECK_EQ(x1_dataItmBoxChk(1), 0);
    ZTEST_CHECK_EQ(x1_specNusumuProc(&exec, &dest), 1);
    ZTEST_CHECK_EQ(x1_dataItmBoxChk(1), 1);
    ZTEST_CHECK_EQ(x1_specNusumuProc(&exec, &dest), 0);

    /* No item consume: convKey2unit (single + double item), calcWpnUse, and quick heal. */
    x1_cheat_set_no_item_consume(true);
    x1_itmBox[0] = 3;
    memset(&inp, 0, sizeof(inp));
    inp.field04 = 21; /* KEY_CMD_ITEM */
    inp.selection = 1;
    x1_convKey2unit(&party.unit, command, &inp, &party.unit);
    ZTEST_CHECK_EQ(x1_dataItmBoxChk(1), 3);
    inp.field04 = 25; /* KEY_CMD_ITEM_WIDE */
    x1_convKey2unit(&party.unit, command, &inp, &party.unit);
    ZTEST_CHECK_EQ(x1_dataItmBoxChk(1), 3);

    party.up.weaponId[0] = 1;
    party.up.wpnSlotValue[0] = 5;
    x1_calcWpnUse(&party.unit, 0);
    ZTEST_CHECK_EQ(party.up.wpnSlotValue[0], 5);

    {
        PartyDataPrefix *p = x1_PartyDataGet();
        memset(p, 0, sizeof(*p));
        p->attack_slots[0].party_id = 1;
        p->friend_mask = 1u;
        setup_org_member(1, 500, 350, 20, 20);
        u1 = (MenuUnitOrg *)x1_dataUnitOrgGet(1);
        ZTEST_CHECK_EQ(x1_quick_heal_run(ZGAME_QUICK_HEAL_ITEMS_FIRST, &qh_res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(u1->hp, 500);
        ZTEST_CHECK_EQ(x1_dataItmBoxChk(1), 3);
    }

    /* With cheat OFF: item & ammo consume normally. */
    x1_cheat_set_no_item_consume(false);
    inp.field04 = 21;
    x1_convKey2unit(&party.unit, command, &inp, &party.unit);
    ZTEST_CHECK_EQ(x1_dataItmBoxChk(1), 2);
    x1_calcWpnUse(&party.unit, 0);
    ZTEST_CHECK_EQ(party.up.wpnSlotValue[0], 4);

    x1_cheats_reset();
}

static void test_multipliers_and_lvup_bounds(void) {
    SynthUnit p1;
    MonsGain *mg;
    MenuPlayerRecord *pl1, *pl2;
    MenuUnitOrg *org1;
    int results[45];
    struct {
        int buf[15];
        int canary;
    } lv_guard;
    int i;

    x1_cheats_reset();
    clear_unit_table();

    /* Test calcLvUp learnedIds[6] OOB fix: 8 specs learned in one level-up must not corrupt buf[14] or canary. */
    setup_org_member(1, 100, 100, 10, 10);
    memset(&lv_guard, 0, sizeof(lv_guard));
    lv_guard.canary = 0x5A5A5A5A;
    ZTEST_CHECK_EQ(x1_calcLvUp(1, 100, (char *)lv_guard.buf), 1);
    ZTEST_CHECK_EQ(lv_guard.buf[14], 6);
    ZTEST_CHECK_EQ(lv_guard.canary, 0x5A5A5A5A);
    for (i = 1; i <= 8; i++)
        ZTEST_CHECK(x1_dataSpecLearnGet(1, i) != 0);

    /* Test x1_calcResult multipliers and reserve 3/4 EXP share. */
    {
        PartyDataPrefix *party = x1_PartyDataGet();
        memset(party, 0, sizeof(*party));
        party->attack_slots[0].party_id = 1;
        party->friend_mask = (1u << 0) | (1u << 1); /* 1 active, 2 reserve */
    }
    setup_org_member(1, 200, 200, 20, 20);
    setup_org_member(2, 200, 200, 20, 20);
    org1 = (MenuUnitOrg *)x1_dataUnitOrgGet(1);
    org1->level = 99; /* prevent level-up mutation noise during multiplier check */
    ((MenuUnitOrg *)x1_dataUnitOrgGet(2))->level = 99;
    init_synth_unit(&p1, 1, 0, 200, 200, 20, 20);
    x1_unitTblSet(0, &p1.unit);

    x1_dataMoneyBoxDec(x1_dataMoneyBoxChk());
    x1_monsGainInit();
    mg = x1_monsGainPtrGet();
    mg->exp = 100;
    mg->tp = 10;
    mg->ep = 20;
    mg->sp = 30;
    mg->money = 50;

    x1_cheat_set_exp_mult(5);
    x1_cheat_set_tp_mult(3);
    x1_cheat_set_ep_pts_mult(4);
    x1_cheat_set_sp_mult(2);
    x1_cheat_set_gold_mult(10);

    memset(results, 0, sizeof(results));
    ZTEST_CHECK_EQ(x1_calcResult(results), 1);
    pl1 = (MenuPlayerRecord *)x1_dataPlChaGet(1);
    pl2 = (MenuPlayerRecord *)x1_dataPlChaGet(2);
    ZTEST_CHECK_EQ(pl1->exp, 500);
    ZTEST_CHECK_EQ(pl2->exp, 375); /* 3/4 of 500 */
    ZTEST_CHECK_EQ(pl1->points, 30);
    ZTEST_CHECK_EQ(pl1->etherPoints, 80);
    ZTEST_CHECK_EQ(pl1->skillPoints, 60);
    ZTEST_CHECK_EQ(x1_dataMoneyBoxChk(), 500);

    /* Overflow safety on extreme values x10. */
    x1_monsGainInit();
    mg->exp = 9000000;
    mg->tp = 9000;
    mg->ep = 9000;
    mg->sp = 9000;
    mg->money = 500000000;
    x1_cheat_set_exp_mult(10);
    x1_cheat_set_tp_mult(10);
    x1_cheat_set_ep_pts_mult(10);
    x1_cheat_set_sp_mult(10);
    x1_cheat_set_gold_mult(10);
    memset(results, 0, sizeof(results));
    x1_calcResult(results);
    ZTEST_CHECK_EQ(pl1->exp, 9999999);
    ZTEST_CHECK_EQ(pl1->points, 9999);
    ZTEST_CHECK_EQ(pl1->etherPoints, 9999);
    ZTEST_CHECK_EQ(pl1->skillPoints, 9999);
    ZTEST_CHECK_EQ(x1_dataMoneyBoxChk(), MONEY_BOX_MAX);

    clear_unit_table();
    x1_cheats_reset();
}

static void test_field_exploration(void) {
    Actor *player = &x1_actor[0];
    Actor *enemy = &x1_actor[1];
    EnemyWorkEntry *work = &x1_enepc[1];

    x1_cheats_reset();
    memset(player, 0, sizeof(*player));
    memset(enemy, 0, sizeof(*enemy));
    memset(work, 0, sizeof(*work));
    memset(&x1_GameLoopState, 0, sizeof(x1_GameLoopState));
    x1_GameLoopState.controlled_actor = player;

    player->number = 0;
    enemy->number = 1;
    enemy->inUseId = 16646;
    enemy->flags = ACTOR_FLAG_COLLIDABLE;
    enemy->enemy.gravity_mode = 1;
    enemy->enemy.light_level = ENEMY_LIGHT_LEVEL_FULL;
    enemy->enemy.sight_distance = 0.0f;
    enemy->enemy.monster_set_numbers[0] = 7;
    enemy->enemy.monster_set_numbers[1] = -1;
    enemy->enemy.monster_set_numbers[2] = -1;
    enemy->enemy.monster_set_numbers[3] = -1;
    work->applied_light_level = ENEMY_LIGHT_LEVEL_FULL;
    work->escape_target.scale_frame = -1;
    work->freeze_state = ENEMY_FREEZE_RELEASE;
    work->pause_kind = ENEMY_MOVE_WANDER_A;
    work->state_flags = ENEMY_STATE_FLAG_ENCOUNTER;

    /* Check_Discovery blocked when enemies_ignore is on. */
    x1_cheat_set_enemies_ignore(true);
    work->action = ENEMY_ACT_PAUSE;
    x1_Check_Discovery(enemy);
    ZTEST_CHECK_EQ(work->action, ENEMY_ACT_PAUSE);
    ZTEST_CHECK((enemy->flags & ACTOR_FLAG_FACE_PLAYER) == 0);

    /* Check_Discovery works when enemies_ignore is off. */
    x1_cheat_set_enemies_ignore(false);
    x1_Check_Discovery(enemy);
    ZTEST_CHECK_EQ(work->action, ENEMY_ACT_FOUND);

    /* Enemy_Damage_Explosion transitions to THREAT instead of CHASE when enemies_ignore is on. */
    x1_cheat_set_enemies_ignore(true);
    work->action = ENEMY_ACT_DAMAGE_EXPLOSION;
    work->hit_count = 5;
    work->hit_limit = 5;
    work->stiff_flag = 0;
    x1_Enemy_Damage_Explosion(enemy);
    ZTEST_CHECK_EQ(work->action, ENEMY_ACT_THREAT);

    /* x1_ACT_updateEnemy calms FOUND, CHASE, TENTACLE, and ROUTE_CHASE when enemies_ignore is on. */
    {
        static const signed char alerted[] = {ENEMY_ACT_FOUND, ENEMY_ACT_CHASE, ENEMY_ACT_TENTACLE,
                                              ENEMY_ACT_ROUTE_CHASE};
        int i;
        for (i = 0; i < 4; i++) {
            work->action = alerted[i];
            enemy->flags |= ACTOR_FLAG_FACE_PLAYER;
            x1_ACT_updateEnemy(enemy);
            ZTEST_CHECK_EQ(work->action, ENEMY_ACT_THREAT);
            ZTEST_CHECK((enemy->flags & ACTOR_FLAG_FACE_PLAYER) == 0);
        }
    }

    /* Check_Encount: contact (enable == 0) blocked when no_encounters is on, scripted (enable == 1) preserved! */
    x1_cheat_set_no_encounters(true);
    memset(&x1_GameLoopState.encount, 0, sizeof(x1_GameLoopState.encount));
    x1_GameLoopState.event_sub_id = 0;
    x1_Check_Encount(enemy, 0, 0);
    ZTEST_CHECK(x1_GameLoopState.encount.enemy == 0);
    ZTEST_CHECK_EQ(x1_GameLoopState.event_sub_id & 1, 0);

    x1_Check_Encount(enemy, 1, 2);
    ZTEST_CHECK(x1_GameLoopState.encount.enemy == enemy);
    ZTEST_CHECK_EQ(x1_GameLoopState.encount.monster_set_number, 7);
    ZTEST_CHECK_EQ(x1_GameLoopState.encount.encounter_side, 2);
    ZTEST_CHECK_EQ(x1_GameLoopState.event_sub_id & 1, 1);

    /* Contact works normally when no_encounters is off. */
    x1_cheat_set_no_encounters(false);
    memset(&x1_GameLoopState.encount, 0, sizeof(x1_GameLoopState.encount));
    x1_GameLoopState.event_sub_id = 0;
    x1_Check_Encount(enemy, 0, 0);
    ZTEST_CHECK(x1_GameLoopState.encount.enemy == enemy);

    x1_cheats_reset();
}

static void test_value_editors(void) {
    int64_t val64 = 0;
    int stat = 0;
    MenuUnitOrg *org1;
    MenuPlayerRecord *pl1;
    SynthUnit battle_p1;

    x1_cheats_reset();
    clear_unit_table();

    /* Outside game (ov02 / title): reads/writes refused. */
    x1_overlay_load(2);
    ZTEST_CHECK(!x1_cheats_read_gold(&val64));
    ZTEST_CHECK(!x1_cheats_apply_gold(100));
    ZTEST_CHECK(!x1_cheats_read_casino_coins(&val64));
    ZTEST_CHECK(!x1_cheats_apply_casino_coins(100));

    /* Casino overlay (ov11): Gold and Casino Coins work, party stats/heal refused. */
    x1_overlay_load(11);
    memset(x1_SaveData + X1_SAVE_MINIGAME_1, 0, X1_SAVE_MINIGAME_SIZE);
    ZTEST_CHECK(x1_cheats_apply_casino_coins(5000));
    ZTEST_CHECK(x1_cheats_read_casino_coins(&val64));
    ZTEST_CHECK_EQ(val64, 5000);
    ZTEST_CHECK(x1_cheats_apply_casino_coins(-99999));
    ZTEST_CHECK(x1_cheats_read_casino_coins(&val64));
    ZTEST_CHECK_EQ(val64, 0);
    ZTEST_CHECK(x1_cheats_apply_casino_coins(50000000));
    ZTEST_CHECK(x1_cheats_read_casino_coins(&val64));
    ZTEST_CHECK_EQ(val64, 9999999);
    ZTEST_CHECK(!x1_cheats_apply_heal_party());

    /* Field overlay (ov01) + GAME_MODE_CF_MAIN: Gold, Points, EXP, Stats, Heal. */
    x1_overlay_load(1);
    x1_GameLoopState.kind = GAME_MODE_CF_MAIN;
    x1_dataMoneyBoxDec(x1_dataMoneyBoxChk());
    ZTEST_CHECK(x1_cheats_apply_gold(2500));
    ZTEST_CHECK(x1_cheats_read_gold(&val64));
    ZTEST_CHECK_EQ(val64, 2500);
    ZTEST_CHECK(x1_cheats_apply_gold(-99999));
    ZTEST_CHECK(x1_cheats_read_gold(&val64));
    ZTEST_CHECK_EQ(val64, 0);
    ZTEST_CHECK(x1_cheats_apply_gold(2000000000LL));
    ZTEST_CHECK(x1_cheats_read_gold(&val64));
    ZTEST_CHECK_EQ(val64, MONEY_BOX_MAX);

    setup_org_member(1, 500, 450, 20, 18);
    org1 = (MenuUnitOrg *)x1_dataUnitOrgGet(1);
    pl1 = (MenuPlayerRecord *)x1_dataPlChaGet(1);

    /* Points clamp 0..9999. */
    ZTEST_CHECK(x1_cheats_apply_points(1, X1_CHEAT_PTS_TP, 500));
    ZTEST_CHECK_EQ(pl1->points, 500);
    ZTEST_CHECK(x1_cheats_apply_points(1, X1_CHEAT_PTS_TP, -9999));
    ZTEST_CHECK_EQ(pl1->points, 0);
    ZTEST_CHECK(x1_cheats_apply_points(1, X1_CHEAT_PTS_EP, 50000));
    ZTEST_CHECK_EQ(pl1->etherPoints, 9999);
    ZTEST_CHECK(x1_cheats_apply_points(1, X1_CHEAT_PTS_SP, 123));
    ZTEST_CHECK_EQ(pl1->skillPoints, 123);

    /* EXP add-only triggers level up cleanly. */
    ZTEST_CHECK(!x1_cheats_apply_exp(1, 0));
    ZTEST_CHECK(!x1_cheats_apply_exp(1, -50));
    ZTEST_CHECK(x1_cheats_apply_exp(1, 100));
    ZTEST_CHECK_EQ(pl1->exp, 100);
    ZTEST_CHECK_EQ(org1->level, 2);

    /* Base stats clamp & sync hp <= maxHp, ep <= maxEp, and sync live battle CalcUnitParam! */
    x1_GameLoopState.kind = GAME_MODE_BATTLE;
    init_synth_unit(&battle_p1, 1, 0, org1->maxHp, org1->maxHp, org1->maxEp, org1->maxEp);
    x1_unitTblSet(0, &battle_p1.unit);

    ZTEST_CHECK(x1_cheats_apply_stat(1, X1_CHEAT_STAT_MAX_HP, -10000));
    ZTEST_CHECK(x1_cheats_read_stat(1, X1_CHEAT_STAT_MAX_HP, &stat));
    ZTEST_CHECK_EQ(stat, 10);
    ZTEST_CHECK_EQ(org1->hp, 10);
    ZTEST_CHECK_EQ(battle_p1.up.maxHp, 10);
    ZTEST_CHECK_EQ(battle_p1.up.currentHp, 10);

    ZTEST_CHECK(x1_cheats_apply_stat(1, X1_CHEAT_STAT_MAX_EP, -500));
    ZTEST_CHECK_EQ(org1->maxEp, 1);
    ZTEST_CHECK_EQ(org1->ep, 1);
    ZTEST_CHECK_EQ(battle_p1.up.maxEp, 1);
    ZTEST_CHECK_EQ(battle_p1.up.currentEp, 1);

    ZTEST_CHECK(x1_cheats_apply_stat(1, X1_CHEAT_STAT_MAX_HP, 50000));
    ZTEST_CHECK_EQ(org1->maxHp, 9999);
    ZTEST_CHECK_EQ(battle_p1.up.maxHp, 9999);

    ZTEST_CHECK(x1_cheats_apply_stat(1, X1_CHEAT_STAT_STR, 5000));
    ZTEST_CHECK_EQ(org1->attack, 999);
    ZTEST_CHECK(x1_cheats_apply_stat(1, X1_CHEAT_STAT_AGL, 500));
    ZTEST_CHECK_EQ(org1->agility, 99);

    /* Full party heal restores both origin records and live battle units. */
    org1->hp = 10;
    org1->ep = 0;
    org1->maxEp = 20;
    battle_p1.up.currentHp = 10;
    battle_p1.up.maxEp = 20;
    battle_p1.up.currentEp = 0;
    ZTEST_CHECK(x1_cheats_apply_heal_party());
    ZTEST_CHECK_EQ(org1->hp, 9999);
    ZTEST_CHECK_EQ(org1->ep, 20);
    ZTEST_CHECK_EQ(battle_p1.up.currentHp, 9999);
    ZTEST_CHECK_EQ(battle_p1.up.currentEp, 20);

    clear_unit_table();
    x1_cheats_reset();
}

int main(void) {
    x1_overlay_init();
    x1_overlay_load(1);
    init_batdat();

    test_state_and_reset();
    test_no_damage_and_stat_dot();
    test_infinite_ep();
    test_max_ap_and_max_boost();
    test_always_crit_and_one_hit_kill();
    test_drops_steal_and_no_consume();
    test_multipliers_and_lvup_bounds();
    test_field_exploration();
    test_value_editors();

    ZTEST_END();
}
