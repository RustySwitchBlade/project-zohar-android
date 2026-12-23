/* Episode II unit tests for runtime cheats state, game hooks, bug fixes, and F1 Cheats backend. */
#include "x2_battle_tools.h"
#include "x2_boot.h"
#include "x2_cheats.h"
#include "x2_quick_heal.h"
#include "main/enemy_1.h"
#include "main/game_data.h"
#include "main/get_ladder.h"
#include "main/menu_selection.h"
#include "main/msg_balance.h"
#include "main/pt_member.h"
#include "main/se_bank_load.h"
#include "main/sef.h"
#include "main/set_motion.h"
#include "main/xenoActor.h"
#include "main/ytachi_test.h"
#include "ov01/calc.h"
#include "ov01/choice_menu.h"
#include "ov01/data_box.h"
#include "ov01/data_file_load.h"
#include "ov01/data_record_get.h"
#include "ov01/menu.h"
#include "ov01/think_dispatch.h"
#include "ov01/unit_cmd.h"
#include "ov01/unit_tbl.h"

#include "zohar/zdbg_cheats.h"
#include "ztest.h"

#include <string.h>

/* Internal ov01 functions tested directly. */
int x2_calcCrit(struct AttackCommand *command, struct HitRecord *hit, int damage);
int x2_calcLvUp(int key, int gain, struct BattleResultRow *row);
int x2_calcUseItemMenu(int targetKey, int lookupKey);
int x2_stat1Proc(BattleUnit *unit, int commandKind, int hitDamage, int hitMode);
void x2_specNusumuProc(BattleUnit *unit, int percent);
void x2_calcResultSub(BattleUnit *unit, int *gains, int divisor, struct BattleResultRow *outRow);
void x2_Enemy_Damage_Explosion(int slotIndex);

extern unsigned short x2_dataBoxQuantityTable1[256];
extern unsigned short x2_dataBoxQuantityTable2[256];
extern int x2_uwamonoCurrentIndex;

/* ---- Minimal headless stubs (linked with --allow-multiple-definition) ---- */

static int s_in_game = 1;
static int s_in_battle = 0;

int x2_boot_in_game(void) {
    return s_in_game;
}

int x2_battle_tools_in_battle(void) {
    return s_in_battle;
}

int x2_battle_tools_after_battle(void) {
    return 0;
}

void x2_objDmgNumCreate(BattleUnit *owner, int amount, int kind, int scale) {
    (void)owner;
    (void)amount;
    (void)kind;
    (void)scale;
}

void x2_scenarioBatExecDst(BattleUnit **faceTarget, struct HitRecord *hit) {
    (void)faceTarget;
    (void)hit;
}

struct MsgObject *x2_msgPutObject(int x, int y, char *text, int frames, int width, int height) {
    (void)x;
    (void)y;
    (void)text;
    (void)frames;
    (void)width;
    (void)height;
    return 0;
}

SefEffectRecord *x2_sefCreateEffectCf(int effectId, const Vector4 *position, Vector4 *rotation) {
    static SefEffectRecord dummy;
    (void)effectId;
    (void)position;
    (void)rotation;
    return &dummy;
}

void x2_sefDeleteEffectCf(SefEffectRecord *record) {
    (void)record;
}

void x2_seVoiceStartDefault(int voice) {
    (void)voice;
}

void x2_XenoActorSetBlendLocal(struct XenoActor *actor) {
    (void)actor;
}

void x2_XenoActorSetBlendFrames(struct XenoActor *actor, float value) {
    (void)actor;
    (void)value;
}

void x2_XenoActorSetModeInSlot(struct XenoActor *actor, unsigned int slot, int mode) {
    (void)actor;
    (void)slot;
    (void)mode;
}

void x2_Homing_Search(int index) {
    (void)index;
}

/* ---- Synthetic battle data helpers ---- */

static PartyMember s_members[10];
static PartyMemberExpPoints s_limits[10];
static PartyTakenBits s_buffers[10];

static void init_batdat(void) {
    TecRecord *tec;
    EtherRecord *eth;
    UsableItemRecord *it;
    EsAccessoryRecord *acc;
    UnitExpEntry *exp_tbl;
    GrowthRecord *gr;
    struct EnemyRewardRecord *rew;
    short *str_offs;
    char *str_base;
    int i;

    memset(&batDat, 0, sizeof(batDat));
    batDat.header.tableOffset[0] = 0x100;   /* TecRecord (0x20 each) */
    batDat.header.tableOffset[4] = 0x1000;  /* EtherRecord (0x0C each) */
    batDat.header.tableOffset[5] = 0x1800;  /* SkillRecord (0x0C each) */
    batDat.header.tableOffset[6] = 0x2000;  /* EsAccessoryRecord (0x10 each) */
    batDat.header.tableOffset[7] = 0x2800;  /* UsableItemRecord (0x10 each) */
    batDat.header.tableOffset[13] = 0x4000; /* EnemyRewardRecord (0x10 each, key - 16) */
    batDat.header.tableOffset[14] = 0x5000; /* UnitExpEntry (4 bytes each, 0..99) */
    batDat.header.tableOffset[15] = 0x5400; /* GrowthRecord (0x20 each, 1..15) */
    batDat.header.tableOffset[16] = 0x5800; /* String offsets table (also enables x2_debug_data_ready) */

    /* Tec 1: HP item (effectFlags 0x01). */
    tec = x2_tecRecordGet(1);
    tec->type = 2;
    tec->kindBits.effectFlags = 0x01;

    /* Tec 2: Healing ether (cost 8 EP, single). */
    tec = x2_tecRecordGet(2);
    tec->flags = 1; /* party target */
    tec->type = 1;
    tec->kindBits.kind = 2;
    tec->epCost = 8;
    tec->power = 10;

    /* Tec 3: Sure-hit physical attack (kind 1, hitFlags 0x10 = sure hit, power 10). */
    tec = x2_tecRecordGet(3);
    tec->flags = 2;
    tec->type = 0;
    tec->kindBits.kind = 1;
    tec->hitFlags = 0x10;
    tec->evadeThreshold = 100;
    tec->guardThreshold = 100;
    tec->power = 10;

    /* Tec 4: HP drain attack (kind 6 -> hitMode kind 7, sure hit, power 10). */
    tec = x2_tecRecordGet(4);
    tec->flags = 2;
    tec->type = 0;
    tec->kindBits.kind = 6;
    tec->hitFlags = 0x10;
    tec->power = 10;

    /* Tec 5: EP drain attack (kind 6, hitFlags 0x20 | 0x10 -> hitMode kind 9, power 10). */
    tec = x2_tecRecordGet(5);
    tec->flags = 2;
    tec->type = 0;
    tec->kindBits.kind = 6;
    tec->hitFlags = 0x30;
    tec->power = 10;

    /* Tec 6: Always-miss attack (kind 1, evadeThreshold 0, no 0x10 sure-hit). */
    tec = x2_tecRecordGet(6);
    tec->flags = 2;
    tec->type = 0;
    tec->kindBits.kind = 1;
    tec->evadeThreshold = 0;
    tec->guardThreshold = 0;
    tec->power = 10;

    /* Tec 7: Attribute-0 physical attack (attributeBits 0x1) for immune-target test. */
    tec = x2_tecRecordGet(7);
    tec->flags = 2;
    tec->type = 0;
    tec->kindBits.kind = 1;
    tec->hitFlags = 0x10;
    tec->attributeBits = 0x1;
    tec->power = 10;

    /* Ether 1 -> Tec 2. */
    eth = x2_etherRecordGet(1);
    eth->tecIndex = 2;

    /* Usable item 1 -> Tec 1 (50% HP heal), with name offset pointing to empty string. */
    it = x2_usableItemRecordGet(1);
    it->entry = 1;
    it->amount = 2;
    it->texts.text[0] = 0x200;
    strcpy((char *)x2_usableItemRecordGet(1) + 0x200, "ItemA");

    it = x2_usableItemRecordGet(2);
    it->entry = 1;
    it->amount = 2;
    it->texts.text[0] = 0x210;
    strcpy((char *)x2_usableItemRecordGet(1) + 0x210, "ItemB");

    acc = x2_accessoryRecordGet(1);
    acc->texts.text[0] = 0x200;
    strcpy((char *)x2_accessoryRecordGet(1) + 0x200, "AccA");

    /* Enemy 20 reward record: 0% chance rare (cat 1, id 1) + 0% chance normal (cat 1, id 2). */
    rew = x2_enemyRewardRecordGet(20);
    rew->exp = 1000;
    rew->skillPoints = 200;
    rew->classPoints = 150;
    rew->firstChance = 0;
    rew->firstCategory = 1;
    rew->firstId = 1;
    rew->secondChance = 0;
    rew->secondCategory = 1;
    rew->secondId = 2;

    /* Experience table: 1000 EXP per level up to 98, 0 at 99. */
    exp_tbl = x2_dataExpTblGet();
    for (i = 0; i < 99; i++)
        exp_tbl[i].exp = 1000;
    exp_tbl[99].exp = 0;

    /* Growth records for slots 1..15. */
    for (i = 1; i <= 15; i++) {
        int j;
        gr = x2_growthRecordGet(i);
        for (j = 0; j < 8; j++) {
            gr->start[j] = 10;
            gr->target[j] = 500;
        }
    }

    /* String table for x2_tableStringGet (indices 1..3). */
    str_offs = x2_stringOffsetsGet(1);
    str_base = (char *)str_offs;
    str_offs[0] = 0x20;
    str_offs[1] = 0x24;
    str_offs[2] = 0x28;
    strcpy(str_base + 0x20, "S1");
    strcpy(str_base + 0x24, "Got ");
    strcpy(str_base + 0x28, "None");
}

static void clear_unit_table(void) {
    BattleUnit **units = 0;
    int count = x2_unitTblGet(UNIT_SIDE_ALL, &units);
    int i;

    for (i = 0; i < count; i++) {
        if (units[i] != 0)
            x2_unitTblRemove(units[i]);
    }
}

static void init_unit(BattleUnit *u, StatBlock *st, int key, int max_hp, int hp, short max_ep, short ep) {
    memset(u, 0, sizeof(*u));
    memset(st, 0, sizeof(*st));
    u->stats = st;
    st->key = (short)key;
    st->maxHp = max_hp;
    st->hp = hp;
    st->maxEp = max_ep;
    st->ep = ep;
    st->physAttack = 50;
    st->physDefence = 10;
    st->magAttack = 50;
    st->magDefence = 10;
    st->hitRate = 90;
    st->evadeRate = 10;
    st->valueBias = 10;
    st->expLevel = 10;
    st->esEnergyMax = 200;
    st->esEnergy = 0;
    st->stockCount = 0;
}

static void setup_slot(int id, int max_hp, int hp, short max_ep, short ep, short eatk) {
    StatBlock *s = x2_battleSlotGet(id);
    SlotRecord *rec = x2_slotRecordByIndex(id);

    memset(s, 0, sizeof(*s));
    memset(rec, 0, sizeof(*rec));
    s->key = (short)id;
    s->maxHp = max_hp;
    s->hp = hp;
    s->maxEp = max_ep;
    s->ep = ep;
    s->physAttack = 40;
    s->physDefence = 30;
    s->magAttack = eatk;
    s->magDefence = 25;
    s->hitRate = 20;
    s->evadeRate = 15;
    s->valueBias = 12;
    s->expLevel = 10;
    rec->expCounter = 1000;
}

static void setup_party(void) {
    int i;
    const int front_ids[3] = {1, 2, 3};
    const int back_ids[2] = {11, 12};

    memset(&x2_ptState, 0, sizeof(x2_ptState));
    memset(s_members, 0, sizeof(s_members));
    memset(s_limits, 0, sizeof(s_limits));
    memset(s_buffers, 0, sizeof(s_buffers));
    memset(x2_dataBoxQuantityTable1, 0, sizeof(x2_dataBoxQuantityTable1));
    memset(x2_dataBoxQuantityTable2, 0, sizeof(x2_dataBoxQuantityTable2));
    x2_selectionFlagTableInit();
    x2_ptResetStatusBlock();

    for (i = 0; i < 3; i++) {
        s_members[i].id = front_ids[i];
        s_members[i].limits = &s_limits[i];
        s_members[i].buffer = &s_buffers[i];
        x2_ptState.slots[i] = &s_members[i];
    }
    x2_ptState.counts[1] = 3;

    for (i = 0; i < 2; i++) {
        s_members[7 + i].id = back_ids[i];
        s_members[7 + i].limits = &s_limits[7 + i];
        s_members[7 + i].buffer = &s_buffers[7 + i];
        x2_ptState.slots[7 + i] = &s_members[7 + i];
    }
    x2_ptState.counts[2] = 2;
    x2_ptState.counts[0] = 5;
    x2_ptState.splitMode = PARTY_SPLIT_OFF;
    x2_ptRefresh();
}

/* ---- Individual test cases ---- */

static void test_state_and_reset(void) {
    x2_cheats_reset();
    ZTEST_CHECK(!x2_cheat_no_damage());
    ZTEST_CHECK(!x2_cheat_infinite_ep());
    ZTEST_CHECK(!x2_cheat_max_boost());
    ZTEST_CHECK(!x2_cheat_max_stock());
    ZTEST_CHECK(!x2_cheat_always_crit());
    ZTEST_CHECK(!x2_cheat_one_hit_kill());
    ZTEST_CHECK(!x2_cheat_anyone_escape());
    ZTEST_CHECK(!x2_cheat_guaranteed_drops());
    ZTEST_CHECK(!x2_cheat_guaranteed_rare_steal());
    ZTEST_CHECK(!x2_cheat_no_item_consume());
    ZTEST_CHECK(!x2_cheat_enemies_ignore());
    ZTEST_CHECK(!x2_cheat_no_encounters());
    ZTEST_CHECK_EQ(x2_cheat_exp_multiplier(), 1);
    ZTEST_CHECK_EQ(x2_cheat_sp_multiplier(), 1);
    ZTEST_CHECK_EQ(x2_cheat_cp_multiplier(), 1);

    x2_cheat_set_no_damage(true);
    x2_cheat_set_no_encounters(true);
    x2_cheat_set_exp_multiplier(0);
    ZTEST_CHECK_EQ(x2_cheat_exp_multiplier(), 1);
    x2_cheat_set_exp_multiplier(99);
    ZTEST_CHECK_EQ(x2_cheat_exp_multiplier(), 10);
    x2_cheat_set_sp_multiplier(-5);
    ZTEST_CHECK_EQ(x2_cheat_sp_multiplier(), 1);
    x2_cheat_set_cp_multiplier(7);
    ZTEST_CHECK_EQ(x2_cheat_cp_multiplier(), 7);

    x2_cheats_reset();
    ZTEST_CHECK(!x2_cheat_no_damage());
    ZTEST_CHECK(!x2_cheat_no_encounters());
    ZTEST_CHECK_EQ(x2_cheat_exp_multiplier(), 1);
    ZTEST_CHECK_EQ(x2_cheat_sp_multiplier(), 1);
    ZTEST_CHECK_EQ(x2_cheat_cp_multiplier(), 1);
}

static void test_no_damage_and_instant_loss(void) {
    BattleUnit party_foot, party_es, party_gattai, enemy;
    StatBlock st_foot, st_es, st_gattai, st_enemy;
    struct AttackCommand cmd;
    struct HitRecord hit;
    int i;

    x2_cheats_reset();
    x2_battleWorkTablesReset();
    clear_unit_table();

    init_unit(&party_foot, &st_foot, 1, 1000, 800, 50, 30);
    init_unit(&party_es, &st_es, 11, 5000, 4000, 50, 30);
    init_unit(&party_gattai, &st_gattai, 141, 6000, 5000, 50, 30);
    init_unit(&enemy, &st_enemy, 20, 1000, 1000, 50, 50);

    x2_unitTblSet(UNIT_SIDE_PLAYER, &party_foot);
    x2_unitTblSet(UNIT_SIDE_PLAYER, &party_es);
    x2_unitTblSet(UNIT_SIDE_PLAYER, &party_gattai);
    x2_unitTblSet(UNIT_SIDE_ENEMY, &enemy);

    x2_cheat_set_no_damage(true);

    /* Damage blocked on foot, E.S., and Gattai; heals still work; enemy still takes damage. */
    x2_calcHp(&party_foot, -300);
    ZTEST_CHECK_EQ(st_foot.hp, 800);
    x2_calcHp(&party_foot, 100);
    ZTEST_CHECK_EQ(st_foot.hp, 900);

    x2_calcHp(&party_es, -500);
    ZTEST_CHECK_EQ(st_es.hp, 4000);

    x2_calcHp(&party_gattai, -1000);
    ZTEST_CHECK_EQ(st_gattai.hp, 5000);

    x2_calcHp(&enemy, -250);
    ZTEST_CHECK_EQ(st_enemy.hp, 750);

    /* Enemy HP damage and HP drain hits zeroed in calcHitDmg. */
    memset(&cmd, 0, sizeof(cmd));
    memset(&hit, 0, sizeof(hit));
    cmd.attacker = &enemy;
    cmd.actionIdx = 3; /* HP attack */
    hit.target = &party_foot;
    x2_calcHitDmg(&cmd, &hit);
    ZTEST_CHECK_EQ(hit.damage, 0);

    memset(&hit, 0, sizeof(hit));
    cmd.actionIdx = 4; /* HP drain (kind 7) */
    hit.target = &party_gattai;
    x2_calcHitDmg(&cmd, &hit);
    ZTEST_CHECK_EQ(hit.damage, 0);

    /* Status DoT suppressed on party in stat1Proc. */
    st_foot.activeMask[0] |= 0x2; /* STAT1_HP_DRAIN */
    st_foot.activeMask[1] |= 0x2; /* STAT2_HP_DRAIN */
    ZTEST_CHECK_EQ(x2_stat1Proc(&party_foot, 0, 100, 1), 0);
    ZTEST_CHECK_EQ(st_foot.hp, 900);

    /* Instant-loss (row 2, bit 0x1) blocked directly and via Slow (row 1, 0x1) upgrade! */
    ZTEST_CHECK_EQ(x2_calcStatSet(&party_foot, 2, 0x1), 0);
    ZTEST_CHECK_EQ(st_foot.activeMask[1] & 0x1, 0);
    ZTEST_CHECK_EQ(x2_calcStatSet(&party_gattai, 2, 0x1), 0);
    ZTEST_CHECK_EQ(st_gattai.activeMask[1] & 0x1, 0);

    for (i = 0; i < 200; i++) {
        st_foot.activeMask[0] |= 0x1; /* Slow active */
        x2_calcStatSet(&party_foot, 1, 0x1);
        ZTEST_CHECK_EQ(st_foot.activeMask[1] & 0x1, 0);
    }

    /* Enemy can still receive row 2, bit 0x1. */
    ZTEST_CHECK_EQ(x2_calcStatSet(&enemy, 2, 0x1), 1);
    ZTEST_CHECK((st_enemy.activeMask[1] & 0x1) != 0);

    x2_cheats_reset();
    clear_unit_table();
}

static void test_infinite_ep_and_zero_ep_use(void) {
    BattleUnit party, enemy;
    StatBlock st_party, st_enemy;
    struct AttackCommand cmd;
    struct HitRecord hit;
    ZgsQuickHealResult qh;

    x2_cheats_reset();
    x2_battleWorkTablesReset();
    clear_unit_table();

    init_unit(&party, &st_party, 1, 1000, 1000, 50, 0);
    init_unit(&enemy, &st_enemy, 20, 1000, 1000, 50, 20);
    x2_unitTblSet(UNIT_SIDE_PLAYER, &party);
    x2_unitTblSet(UNIT_SIDE_ENEMY, &enemy);

    /* At 0 EP without cheat, ether 1 (cost 8) is disabled. */
    ZTEST_CHECK_EQ(x2_calcEthEnableChk(&party, 1), 0);

    x2_cheat_set_infinite_ep(true);

    /* At 0 EP with cheat, ether 1 is enabled unless Ether Sealed (row 2, 0x400). */
    ZTEST_CHECK_EQ(x2_calcEthEnableChk(&party, 1), 1);
    st_party.activeMask[1] |= 0x400;
    ZTEST_CHECK_EQ(x2_calcEthEnableChk(&party, 1), 0);
    st_party.activeMask[1] &= ~0x400;

    /* calcEp blocks negative delta on party, allows positive delta, still drains enemy. */
    st_party.ep = 10;
    x2_calcEp(&party, -8);
    ZTEST_CHECK_EQ(st_party.ep, 10);
    x2_calcEp(&party, 5);
    ZTEST_CHECK_EQ(st_party.ep, 15);
    x2_calcEp(&enemy, -8);
    ZTEST_CHECK_EQ(st_enemy.ep, 12);

    /* EP drain attack (kind 9) zeroed on party. */
    memset(&cmd, 0, sizeof(cmd));
    memset(&hit, 0, sizeof(hit));
    cmd.attacker = &enemy;
    cmd.actionIdx = 5;
    hit.target = &party;
    x2_calcHitDmg(&cmd, &hit);
    ZTEST_CHECK_EQ(hit.damage, 0);

    /* stat1Proc suppresses STAT1_EP_DRAIN while preserving STAT3_EP_REGEN. */
    st_party.activeMask[0] |= 0x100; /* STAT1_EP_DRAIN */
    st_party.activeMask[2] |= 0x1000; /* STAT3_EP_REGEN */
    x2_stat1Proc(&party, 0, 0, 0);
    ZTEST_CHECK(st_party.ep > 15);

    /* Quick heal works at 0 EP when infinite_ep is ON and spends 0 EP. */
    setup_party();
    setup_slot(1, 800, 600, 20, 0, 30); /* 0 EP! */
    setup_slot(2, 800, 800, 20, 0, 10);
    setup_slot(3, 800, 800, 20, 0, 10);
    x2_dataSkillLearnSet(1, 1); /* knows Ether 1 (Tec 2: heals Eatk*10 = 300, cost 8 EP) */
    ZTEST_CHECK_EQ(x2_quick_heal_run(ZGAME_QUICK_HEAL_SKILLS_FIRST, &qh), ZGAME_QUICK_HEAL_FULL);
    ZTEST_CHECK_EQ(x2_battleSlotGet(1)->hp, 800);
    ZTEST_CHECK_EQ(x2_battleSlotGet(1)->ep, 0);
    ZTEST_CHECK_EQ(qh.skills_used, 1);
    ZTEST_CHECK_EQ(qh.ep_spent, 0);

    x2_cheats_reset();
    clear_unit_table();
}

static void test_max_boost_and_max_stock(void) {
    BattleUnit party_foot, party_es, party_gattai, enemy;
    StatBlock st_foot, st_es, st_gattai, st_enemy;
    struct BoostGauge *pg, *eg;

    x2_cheats_reset();
    x2_cheat_set_max_boost(true);
    x2_battleWorkTablesReset();
    clear_unit_table();

    pg = x2_boostGaugeSelect(0);
    eg = x2_boostGaugeSelect(1);
    ZTEST_CHECK_EQ(pg->stock, pg->maxStock);
    ZTEST_CHECK_EQ(pg->progress, 50);

    init_unit(&party_foot, &st_foot, 1, 1000, 1000, 50, 50);
    init_unit(&party_es, &st_es, 11, 5000, 5000, 50, 50);
    init_unit(&party_gattai, &st_gattai, 141, 5000, 5000, 50, 50);
    init_unit(&enemy, &st_enemy, 20, 1000, 1000, 50, 50);
    x2_unitTblSet(UNIT_SIDE_PLAYER, &party_foot);
    x2_unitTblSet(UNIT_SIDE_PLAYER, &party_es);
    x2_unitTblSet(UNIT_SIDE_PLAYER, &party_gattai);
    x2_unitTblSet(UNIT_SIDE_ENEMY, &enemy);

    /* Free boost even at 0 stock for party, not for enemy, Gattai still blocked. */
    pg->stock = 0;
    eg->stock = 0;
    ZTEST_CHECK_EQ(x2_calcBoostChk(&party_foot, 1), 1);
    ZTEST_CHECK_EQ(x2_calcBoostChk(&enemy, 1), 0);
    ZTEST_CHECK_EQ(x2_calcBoostChk(&party_gattai, 1), 0);

    pg->stock = 2;
    x2_calcBoost(&party_foot, 1);
    ZTEST_CHECK_EQ(pg->stock, 2); /* not spent */

    eg->stock = 2;
    x2_calcBoost(&enemy, 1);
    ZTEST_CHECK_EQ(eg->stock, 1); /* enemy spends normally */

    /* Max stock refills at activation, turn start, and turn end WITHOUT freezing mid-combo. */
    x2_cheat_set_max_stock(true);
    st_foot.stockCount = 0;
    st_es.esEnergy = 0;
    x2_calcTurnStart(&party_foot);
    ZTEST_CHECK_EQ(st_foot.stockCount, 3);
    ZTEST_CHECK_EQ(pg->stock, pg->maxStock);

    x2_calcTurnStart(&party_es);
    ZTEST_CHECK_EQ(st_es.esEnergy, st_es.esEnergyMax);

    /* Mid-combo Stock spending must NOT be frozen! */
    x2_unitLevelAdd(&party_foot, -1);
    ZTEST_CHECK_EQ(st_foot.stockCount, 2);

    /* Turn end refills again. */
    x2_calcTurnEnd(&party_foot);
    ZTEST_CHECK_EQ(st_foot.stockCount, 3);

    /* E.S. current drain status suppressed in stat1Proc. */
    st_es.activeMask[0] |= 0x4000; /* STAT1_CURRENT_DRAIN */
    st_es.activeMask[1] |= 0x4000; /* STAT2_CURRENT_DRAIN */
    ZTEST_CHECK_EQ(x2_stat1Proc(&party_es, 0, 0, 0), 0);
    ZTEST_CHECK_EQ(st_es.esEnergy, st_es.esEnergyMax);

    /* Enemy does NOT get free stock on turn start. */
    st_enemy.stockCount = 0;
    x2_calcTurnStart(&enemy);
    ZTEST_CHECK_EQ(st_enemy.stockCount, 0);

    x2_cheats_reset();
    clear_unit_table();
}

static void test_always_crit_and_one_hit_kill(void) {
    BattleUnit party, enemy;
    StatBlock st_party, st_enemy;
    struct AttackCommand cmd;
    struct HitRecord hit;
    int non_crit_seen = 0;
    int i;

    x2_cheats_reset();
    x2_battleWorkTablesReset();
    clear_unit_table();

    init_unit(&party, &st_party, 1, 1000, 1000, 50, 50);
    init_unit(&enemy, &st_enemy, 20, 5000, 5000, 50, 50);
    x2_unitTblSet(UNIT_SIDE_PLAYER, &party);
    x2_unitTblSet(UNIT_SIDE_ENEMY, &enemy);

    /* Always crit: party -> enemy always crits; enemy -> party does NOT force crit. */
    x2_cheat_set_always_crit(true);
    x2_actStepCounterGet()->step = 1; /* non-crit event slot */

    for (i = 0; i < 20; i++) {
        memset(&cmd, 0, sizeof(cmd));
        memset(&hit, 0, sizeof(hit));
        cmd.attacker = &party;
        cmd.actionIdx = 3;
        hit.target = &enemy;
        hit.hitMode.word = 1;
        ZTEST_CHECK_EQ(x2_calcCrit(&cmd, &hit, 100), 150);
        ZTEST_CHECK((hit.hitMode.word & 0x100) != 0);
    }

    for (i = 0; i < 60; i++) {
        memset(&cmd, 0, sizeof(cmd));
        memset(&hit, 0, sizeof(hit));
        cmd.attacker = &enemy;
        cmd.actionIdx = 3;
        hit.target = &party;
        hit.hitMode.word = 1;
        x2_calcCrit(&cmd, &hit, 100);
        if ((hit.hitMode.word & 0x100) == 0)
            non_crit_seen++;
    }
    ZTEST_CHECK(non_crit_seen > 0);

    /* One-hit kill: scales normal hit to enemy HP while preserving 0x100 crit bit! */
    x2_cheat_set_one_hit_kill(true);
    memset(&cmd, 0, sizeof(cmd));
    memset(&hit, 0, sizeof(hit));
    cmd.attacker = &party;
    cmd.actionIdx = 3;
    hit.target = &enemy;
    x2_calcHitDmg(&cmd, &hit);
    ZTEST_CHECK_EQ(hit.damage, 5000);
    ZTEST_CHECK((hit.hitMode.word & 0x100) != 0);

    /* Must NOT trigger on miss (kind 0): face enemy head-on so backAttack == 0. */
    enemy.pose.position.z = 10.0f;
    st_enemy.facing = 3.1415927f;
    st_party.hitRate = 0;
    st_enemy.evadeRate = 99;
    memset(&cmd, 0, sizeof(cmd));
    memset(&hit, 0, sizeof(hit));
    cmd.attacker = &party;
    cmd.actionIdx = 6; /* always miss */
    hit.target = &enemy;
    x2_calcHitDmg(&cmd, &hit);
    ZTEST_CHECK_EQ(hit.hitMode.word & 0xFF, 0);
    ZTEST_CHECK_EQ(hit.damage, 0);
    st_party.hitRate = 90;
    st_enemy.evadeRate = 10;

    /* Must NOT trigger on immune target (attribute 0 reaction = 0 -> hitMode |= 0x2000). */
    st_enemy.attributeReaction[0] = 0;
    st_enemy.attributeReactionRoll[0] = 100;
    memset(&cmd, 0, sizeof(cmd));
    memset(&hit, 0, sizeof(hit));
    cmd.attacker = &party;
    cmd.actionIdx = 7;
    hit.target = &enemy;
    x2_calcHitDmg(&cmd, &hit);
    ZTEST_CHECK((hit.hitMode.word & 0x2000) != 0);
    ZTEST_CHECK_EQ(hit.damage, 0);
    st_enemy.attributeReactionRoll[0] = 0;

    /* Must NOT trigger on UNIT_FLAG_DOWN or untargetable (stats->flags & 0x4000). */
    enemy.flags |= UNIT_FLAG_DOWN;
    memset(&cmd, 0, sizeof(cmd));
    memset(&hit, 0, sizeof(hit));
    cmd.attacker = &party;
    cmd.actionIdx = 3;
    hit.target = &enemy;
    x2_calcHitDmg(&cmd, &hit);
    ZTEST_CHECK(hit.damage < 5000);
    enemy.flags &= ~UNIT_FLAG_DOWN;

    st_enemy.flags |= 0x4000;
    memset(&cmd, 0, sizeof(cmd));
    memset(&hit, 0, sizeof(hit));
    cmd.attacker = &party;
    cmd.actionIdx = 3;
    hit.target = &enemy;
    x2_calcHitDmg(&cmd, &hit);
    ZTEST_CHECK(hit.damage < 5000);
    st_enemy.flags &= ~0x4000;

    /* Must NOT trigger when enemy debug invincibility is set. */
    x2_battle_tools_set_invincible(X2_INVINCIBLE_ENEMY);
    memset(&cmd, 0, sizeof(cmd));
    memset(&hit, 0, sizeof(hit));
    cmd.attacker = &party;
    cmd.actionIdx = 3;
    hit.target = &enemy;
    x2_calcHitDmg(&cmd, &hit);
    ZTEST_CHECK(hit.damage < 5000);
    x2_battle_tools_set_invincible(X2_INVINCIBLE_NONE);

    x2_cheats_reset();
    clear_unit_table();
}

static void test_anyone_escape(void) {
    BattleUnit u;
    StatBlock st;
    int key;

    x2_cheats_reset();
    init_unit(&u, &st, 1, 1000, 1000, 50, 50);
    x2_cfEventSet(0);

    /* Without cheat, key 1 cannot escape; key 3 can. */
    ZTEST_CHECK_EQ(x2_calcCfEventKeyTest(&u), 0);
    st.key = 3;
    ZTEST_CHECK_EQ(x2_calcCfEventKeyTest(&u), 1);

    /* With cheat, keys 1..15 can escape, Gattai 141..143 and enemies cannot! */
    x2_cheat_set_anyone_escape(true);
    for (key = 1; key <= 15; key++) {
        st.key = (short)key;
        ZTEST_CHECK_EQ(x2_calcCfEventKeyTest(&u), 1);
    }
    for (key = 141; key <= 143; key++) {
        st.key = (short)key;
        ZTEST_CHECK_EQ(x2_calcCfEventKeyTest(&u), 0);
    }
    st.key = 20;
    ZTEST_CHECK_EQ(x2_calcCfEventKeyTest(&u), 0);

    /* Boss lock (0x400) is always respected. */
    x2_cfEventSet(0x400);
    st.key = 1;
    ZTEST_CHECK_EQ(x2_calcCfEventKeyTest(&u), 0);
    x2_cfEventSet(0);

    x2_cheats_reset();
}

static void test_drops_steal_and_no_item_consume(void) {
    BattleUnit enemy;
    StatBlock st_enemy;
    struct BattleResult *res;
    int i;

    x2_cheats_reset();
    x2_battleWorkTablesReset();
    memset(x2_dataBoxQuantityTable1, 0, sizeof(x2_dataBoxQuantityTable1));

    init_unit(&enemy, &st_enemy, 20, 1000, 1000, 50, 50);

    /* Guaranteed drops: adds BOTH rare and normal despite 0% chances. */
    x2_cheat_set_guaranteed_drops(true);
    res = x2_monsGainPtrGet();
    x2_monsGainSet(&enemy);
    ZTEST_CHECK_EQ(res->count, 2);
    ZTEST_CHECK_EQ(res->categories[0], 1);
    ZTEST_CHECK_EQ(res->ids[0], 1);
    ZTEST_CHECK_EQ(res->categories[1], 1);
    ZTEST_CHECK_EQ(res->ids[1], 2);

    /* Respects stolen flags (0x10000 rare, 0x8000 normal). */
    x2_battleWorkTablesReset();
    enemy.flags = 0x10000;
    x2_monsGainSet(&enemy);
    ZTEST_CHECK_EQ(res->count, 1);
    ZTEST_CHECK_EQ(res->ids[0], 2);

    /* Respects 8-item spoils cap. */
    enemy.flags = 0;
    for (i = 0; i < 10; i++)
        x2_monsGainSet(&enemy);
    ZTEST_CHECK_EQ(res->count, 8);

    /* Guaranteed rare steal: steals rare first even with percent = 0, then normal, then nothing. */
    x2_cheat_set_guaranteed_rare_steal(true);
    enemy.flags = 0;
    memset(x2_dataBoxQuantityTable1, 0, sizeof(x2_dataBoxQuantityTable1));
    x2_specNusumuProc(&enemy, 0);
    ZTEST_CHECK((enemy.flags & 0x10000) != 0);
    ZTEST_CHECK_EQ(x2_dataBoxChkCategory1(1), 1);
    ZTEST_CHECK_EQ(x2_dataBoxChkCategory1(2), 0);

    x2_specNusumuProc(&enemy, 0);
    ZTEST_CHECK((enemy.flags & 0x8000) != 0);
    ZTEST_CHECK_EQ(x2_dataBoxChkCategory1(2), 1);

    x2_specNusumuProc(&enemy, 0);
    ZTEST_CHECK_EQ(x2_dataBoxChkCategory1(1), 1);
    ZTEST_CHECK_EQ(x2_dataBoxChkCategory1(2), 1);

    /* No item consume in x2_calcUseItemMenu. */
    setup_slot(1, 800, 400, 20, 20, 20);
    x2_dataBoxQuantityTable1[0] = 3;
    x2_cheat_set_no_item_consume(true);
    x2_calcUseItemMenu(1, 1);
    ZTEST_CHECK_EQ(x2_battleSlotGet(1)->hp, 800);
    ZTEST_CHECK_EQ(x2_dataBoxChkCategory1(1), 3);

    x2_cheat_set_no_item_consume(false);
    x2_battleSlotGet(1)->hp = 400;
    x2_calcUseItemMenu(1, 1);
    ZTEST_CHECK_EQ(x2_battleSlotGet(1)->hp, 800);
    ZTEST_CHECK_EQ(x2_dataBoxChkCategory1(1), 2);

    x2_cheats_reset();
}

static void test_multipliers_overflow_and_lv99(void) {
    BattleUnit party;
    StatBlock st_party;
    struct BattleResult *res;
    struct BattleResultRow rows[3];
    int gains[3];

    x2_cheats_reset();
    x2_battleWorkTablesReset();
    clear_unit_table();
    x2_ptResetStatusBlock();

    setup_slot(1, 800, 800, 20, 20, 20);
    init_unit(&party, &st_party, 1, 800, 800, 20, 20);
    x2_unitTblSet(UNIT_SIDE_PLAYER, &party);
    x2_partySnapshotBuild();

    /* Normal multipliers: 5x EXP, 4x SP, 3x CP. */
    x2_cheat_set_exp_multiplier(5);
    x2_cheat_set_sp_multiplier(4);
    x2_cheat_set_cp_multiplier(3);
    res = x2_monsGainPtrGet();
    res->exp = 1000;
    res->skillPointsTotal = 200;
    res->classPointsTotal = 150;
    res->count = 0;
    x2_calcResult(rows);
    ZTEST_CHECK_EQ(rows[0].expGain, 5000);
    ZTEST_CHECK_EQ(rows[0].skillPointsGain, 800);
    ZTEST_CHECK_EQ(rows[0].classPointsGain, 450);

    /* Overflow clamp test (1 alive): 50M * 10 -> 99999999, 50000 * 10 -> 99999. */
    x2_battleWorkTablesReset();
    clear_unit_table();
    x2_unitTblSet(UNIT_SIDE_PLAYER, &party);
    x2_partySnapshotBuild();
    x2_cheat_set_exp_multiplier(10);
    x2_cheat_set_sp_multiplier(10);
    x2_cheat_set_cp_multiplier(10);
    res = x2_monsGainPtrGet();
    res->exp = 50000000;
    res->skillPointsTotal = 50000;
    res->classPointsTotal = 50000;
    res->count = 0;
    x2_calcResult(rows);
    ZTEST_CHECK_EQ(res->exp, 99999999);
    ZTEST_CHECK_EQ(res->skillPointsTotal, 99999);
    ZTEST_CHECK_EQ(res->classPointsTotal, 99999);
    ZTEST_CHECK_EQ(x2_slotRecordByIndex(1)->expGain, 99999999);
    ZTEST_CHECK_EQ(x2_slotRecordByIndex(1)->skillPointsGain, 99999);
    ZTEST_CHECK_EQ(x2_slotRecordByIndex(1)->classPointsGain, 99999);

    /* Multi-member pool scaling (3 alive): pool caps scale by alive so each member can receive 99999 SP/CP. */
    {
        BattleUnit p2, p3;
        StatBlock st2, st3;

        x2_battleWorkTablesReset();
        clear_unit_table();
        setup_slot(1, 800, 800, 20, 20, 20);
        setup_slot(2, 800, 800, 20, 20, 20);
        setup_slot(3, 800, 800, 20, 20, 20);
        init_unit(&party, &st_party, 1, 800, 800, 20, 20);
        init_unit(&p2, &st2, 2, 800, 800, 20, 20);
        init_unit(&p3, &st3, 3, 800, 800, 20, 20);
        x2_unitTblSet(UNIT_SIDE_PLAYER, &party);
        x2_unitTblSet(UNIT_SIDE_PLAYER, &p2);
        x2_unitTblSet(UNIT_SIDE_PLAYER, &p3);
        x2_partySnapshotBuild();
        res = x2_monsGainPtrGet();
        res->exp = 50000000;
        res->skillPointsTotal = 50000;
        res->classPointsTotal = 50000;
        res->count = 0;
        x2_calcResult(rows);
        ZTEST_CHECK_EQ(res->skillPointsTotal, 299997);
        ZTEST_CHECK_EQ(res->classPointsTotal, 299997);
        ZTEST_CHECK_EQ(rows[0].skillPointsGain, 99999);
        ZTEST_CHECK_EQ(rows[1].skillPointsGain, 99999);
        ZTEST_CHECK_EQ(rows[2].skillPointsGain, 99999);
    }

    /* Direct x2_calcResultSub huge gain check (no 32-bit overflow). */
    gains[0] = 99999999;
    gains[1] = 99999;
    gains[2] = 99999;
    x2_calcResultSub(&party, gains, 1, &rows[0]);
    ZTEST_CHECK_EQ(x2_slotRecordByIndex(1)->expGain, 99999999);
    ZTEST_CHECK_EQ(x2_slotRecordByIndex(1)->skillPointsGain, 99999);

    /* Level 99 expCounter clamp: reaching lv 99 with huge excess EXP leaves expCounter == 0. */
    x2_battleSlotGet(1)->expLevel = 98;
    x2_slotRecordByIndex(1)->expCounter = 500;
    memset(&rows[0], 0, sizeof(rows[0]));
    ZTEST_CHECK_EQ(x2_calcLvUp(1, 50000000, &rows[0]), 1);
    ZTEST_CHECK_EQ(x2_battleSlotGet(1)->expLevel, 99);
    ZTEST_CHECK_EQ(x2_slotRecordByIndex(1)->expCounter, 0);

    x2_cheats_reset();
    clear_unit_table();
}

static void test_field_discovery_and_encounters(void) {
    static struct XenoActor player_actor, enemy_actor;
    static UwamonoState enemy_state;
    int i;

    x2_cheats_reset();
    memset(&x2_gameWork, 0, sizeof(x2_gameWork));
    memset(&x2_uwamonoLadderState, 0, sizeof(x2_uwamonoLadderState));
    memset(&player_actor, 0, sizeof(player_actor));
    memset(&enemy_actor, 0, sizeof(enemy_actor));
    memset(&enemy_state, 0, sizeof(enemy_state));
    memset(&x2_uwamonoRecords[0], 0, sizeof(x2_uwamonoRecords[0]) * 2);

    x2_uwamonoCurrentIndex = 0;
    x2_uwamonoRecords[0].kind = 1;
    x2_uwamonoRecords[0].form = 1.0f;
    x2_uwamonoRecords[0].body.actor = &player_actor;

    x2_uwamonoRecords[1].kind = 1;
    x2_uwamonoRecords[1].parent = -1;
    x2_uwamonoRecords[1].body.actor = &enemy_actor;
    x2_uwamonoRecords[1].body.motions = &enemy_state;
    enemy_actor.kind = 1;
    enemy_state.flags = 1; /* enemy */
    enemy_state.action = UWAMONO_MODE_PAUSE;
    enemy_state.mode = UWAMONO_MODE_PAUSE;
    enemy_state.seIds[0] = -1;
    for (i = 0; i < 8; i++)
        enemy_state.setNumbers[i] = -1;
    enemy_state.setNumbers[0] = 42;

    /* Enemies ignore you: blocks x2_Check_Discovery for enemy. */
    x2_cheat_set_enemies_ignore(true);
    x2_Check_Discovery(1);
    ZTEST_CHECK_EQ(enemy_state.action, UWAMONO_MODE_PAUSE);

    /* Without cheat, discovery transitions to UWAMONO_MODE_AIM (4). */
    x2_cheat_set_enemies_ignore(false);
    x2_Check_Discovery(1);
    ZTEST_CHECK_EQ(enemy_state.action, UWAMONO_MODE_AIM);

    /* x2_Enemy_Damage_Explosion returns to UWAMONO_MODE_THREAT (2) when enemies_ignore is ON. */
    x2_cheat_set_enemies_ignore(true);
    enemy_state.action = UWAMONO_MODE_EXPLOSION;
    enemy_state.reactionFlags = 0;
    enemy_state.timer = 30;
    enemy_state.timerLimit = 30;
    x2_Enemy_Damage_Explosion(1);
    ZTEST_CHECK_EQ(enemy_state.action, UWAMONO_MODE_THREAT);

    /* No contact encounters: takeValue == 0 blocked, takeValue == 1 (scripted) and index == -1 preserved! */
    x2_cheat_set_no_encounters(true);
    x2_gameWork.encounterReaction = -1;
    x2_gameWork.sceneFlags = 0;
    x2_Check_Encount(1, 0, 0);
    ZTEST_CHECK_EQ(x2_gameWork.encounterReaction, -1);
    ZTEST_CHECK_EQ(x2_gameWork.sceneFlags, 0);

    /* Scripted encounter (takeValue == 1) still triggers! */
    x2_Check_Encount(1, 1, 2);
    ZTEST_CHECK_EQ(x2_gameWork.encounterReaction, 2);
    ZTEST_CHECK_EQ(x2_gameWork.encounterRecord, 1);
    ZTEST_CHECK((x2_gameWork.sceneFlags & 1) != 0);

    /* Direct index == -1 encounter still triggers! */
    x2_gameWork.encounterReaction = -1;
    x2_gameWork.sceneFlags = 0;
    x2_Check_Encount(-1, 0, 7);
    ZTEST_CHECK_EQ(x2_gameWork.encounterReaction, 0);
    ZTEST_CHECK_EQ(x2_gameWork.encounterFlags, 7);

    x2_cheats_reset();
}

static void test_cheats_backend_values_and_turn(void) {
    const ZdbgCheatsBackend *b;
    ZdbgCheatMember members[16];
    int member_count;
    int64_t v64 = 0;
    int v32 = 0;
    BattleUnit live_unit;
    StatBlock *live_entry;

    s_in_game = 1;
    s_in_battle = 0;
    x2_cheats_register();
    b = x2_cheats_backend();
    ZTEST_CHECK(b != 0);
    ZTEST_CHECK(b->values_unavailable(b->user) == 0);

    setup_party();
    setup_slot(1, 800, 600, 20, 10, 25);
    setup_slot(2, 800, 500, 20, 5, 20);
    setup_slot(3, 800, 400, 20, 0, 15);
    setup_slot(11, 2000, 1200, 30, 15, 40);
    setup_slot(12, 2000, 1000, 30, 10, 40);

    member_count = b->list_members(b->user, members, 16);
    ZTEST_CHECK_EQ(member_count, 5);

    /* Captain's Debt (globals[0]): subtract and clamp to [0, 10000000]. */
    x2_msgBalanceSet(500000);
    ZTEST_CHECK(b->globals[0].read(b->user, &v64));
    ZTEST_CHECK_EQ(v64, 500000);
    ZTEST_CHECK(b->globals[0].adjust(b->user, -600000));
    x2_cheats_turn();
    ZTEST_CHECK(b->globals[0].read(b->user, &v64));
    ZTEST_CHECK_EQ(v64, 0);
    ZTEST_CHECK(b->globals[0].adjust(b->user, 20000000));
    x2_cheats_turn();
    ZTEST_CHECK(b->globals[0].read(b->user, &v64));
    ZTEST_CHECK_EQ(v64, 10000000);

    /* EXP (member_values[0]): add-only, levels up, clamps lv 99 expCounter == 0. */
    ZTEST_CHECK(b->member_values[0].add_only);
    ZTEST_CHECK(!b->member_values[0].adjust(b->user, 1, -100));
    ZTEST_CHECK(b->member_values[0].adjust(b->user, 1, 2500));
    x2_cheats_turn();
    ZTEST_CHECK(b->member_values[0].read(b->user, 1, &v64));
    ZTEST_CHECK_EQ(v64, 2500);
    ZTEST_CHECK(x2_battleSlotGet(1)->expLevel > 10);

    /* SP & CP (member_values[1], [2]): work for foot (1..10), return false for E.S. (11..15)! */
    ZTEST_CHECK(b->member_values[1].read(b->user, 1, &v64));
    ZTEST_CHECK_EQ(v64, 0);
    ZTEST_CHECK(b->member_values[1].adjust(b->user, 1, 500));
    ZTEST_CHECK(b->member_values[2].adjust(b->user, 1, 300));
    x2_cheats_turn();
    ZTEST_CHECK(b->member_values[1].read(b->user, 1, &v64));
    ZTEST_CHECK_EQ(v64, 500);
    ZTEST_CHECK(b->member_values[2].read(b->user, 1, &v64));
    ZTEST_CHECK_EQ(v64, 300);

    ZTEST_CHECK(!b->member_values[1].read(b->user, 11, &v64));
    ZTEST_CHECK(!b->member_values[1].adjust(b->user, 11, 100));
    ZTEST_CHECK(!b->member_values[2].read(b->user, 11, &v64));
    ZTEST_CHECK(!b->member_values[2].adjust(b->user, 11, 100));

    /* Base stats: foot max_hp clamps to 9999, piloted & unpiloted E.S. max_hp clamp to 99999 safely. */
    x2_battleSlotGet(11)->linkedSlots[0] = 2;
    setup_slot(14, 2000, 1200, 30, 10, 10);
    x2_battleSlotGet(14)->linkedSlots[0] = 0; /* unpiloted / guest E.S. must not OOB in x2_battleSlotGet(0) */
    ZTEST_CHECK(b->stats[0].adjust(b->user, 1, 50000));
    ZTEST_CHECK(b->stats[0].adjust(b->user, 11, 200000));
    ZTEST_CHECK(b->stats[0].adjust(b->user, 14, 200000));
    x2_cheats_turn();
    ZTEST_CHECK(b->stats[0].read(b->user, 1, &v32));
    ZTEST_CHECK_EQ(v32, 9999);
    ZTEST_CHECK(b->stats[0].read(b->user, 11, &v32));
    ZTEST_CHECK_EQ(v32, 99999);
    ZTEST_CHECK(b->stats[0].read(b->user, 14, &v32));
    ZTEST_CHECK_EQ(v32, 99999);

    x2_battleSlotGet(1)->hp = 9999;
    ZTEST_CHECK(b->stats[0].adjust(b->user, 1, -9500));
    x2_cheats_turn();
    ZTEST_CHECK_EQ((int)x2_battleSlotGet(1)->maxHp, 499);
    ZTEST_CHECK_EQ(x2_battleSlotGet(1)->hp, 499);

    /* Live battle sync for base stats, full party heal, and mid-battle max_stock toggle edge. */
    x2_battleWorkTablesReset();
    clear_unit_table();
    s_in_battle = 1;
    live_entry = x2_battleEntryAcquire(0, 1);
    ZTEST_CHECK(live_entry != 0);
    memset(&live_unit, 0, sizeof(live_unit));
    live_unit.stats = live_entry;
    live_entry->key = 1;
    live_entry->maxHp = 499;
    live_entry->hp = 100;
    live_entry->maxEp = 20;
    live_entry->ep = 5;
    live_entry->physAttack = 40;
    live_entry->stockCount = 0;
    live_entry->esEnergy = 0;
    live_entry->esEnergyMax = 200;
    x2_unitTblSet(UNIT_SIDE_PLAYER, &live_unit);

    /* Base stat edit syncs to live battle entry. */
    ZTEST_CHECK(b->stats[2].adjust(b->user, 1, 25)); /* STR +25 */
    x2_cheats_turn();
    ZTEST_CHECK_EQ(live_entry->physAttack, 65);

    /* Full party heal restores persistent slots AND live battle unit. */
    x2_battleSlotGet(1)->hp = 100;
    x2_battleSlotGet(1)->ep = 5;
    ZTEST_CHECK(b->heal_party(b->user));
    x2_cheats_turn();
    ZTEST_CHECK_EQ(x2_battleSlotGet(1)->hp, 499);
    ZTEST_CHECK_EQ(x2_battleSlotGet(1)->ep, x2_battleSlotGet(1)->maxEp);
    ZTEST_CHECK_EQ(live_entry->hp, 499);
    ZTEST_CHECK_EQ(live_entry->ep, 20);

    /* Mid-battle max_stock toggle tops up live stockCount once, then allows spending mid-combo. */
    x2_cheat_set_max_stock(true);
    x2_cheats_turn();
    ZTEST_CHECK_EQ(live_entry->stockCount, 3);
    ZTEST_CHECK_EQ(live_entry->esEnergy, 200);
    x2_unitLevelAdd(&live_unit, -1);
    ZTEST_CHECK_EQ(live_entry->stockCount, 2);
    x2_cheats_turn();
    ZTEST_CHECK_EQ(live_entry->stockCount, 2); /* NOT re-frozen mid-combo! */

    /* Outside game or during Game Over / Exit: values_unavailable reports unavailable reason. */
    s_in_battle = 0;
    x2_gameWork.control = 0x08000000;
    ZTEST_CHECK(b->values_unavailable(b->user) != 0);
    x2_gameWork.control = 0;
    s_in_game = 0;
    ZTEST_CHECK(b->values_unavailable(b->user) != 0);
    s_in_game = 1;

    x2_cheats_reset();
    clear_unit_table();
}

int main(void) {
    init_batdat();
    test_state_and_reset();
    test_no_damage_and_instant_loss();
    test_infinite_ep_and_zero_ep_use();
    test_max_boost_and_max_stock();
    test_always_crit_and_one_hit_kill();
    test_anyone_escape();
    test_drops_steal_and_no_item_consume();
    test_multipliers_overflow_and_lv99();
    test_field_discovery_and_encounters();
    test_cheats_backend_values_and_turn();
    ZTEST_END();
}
