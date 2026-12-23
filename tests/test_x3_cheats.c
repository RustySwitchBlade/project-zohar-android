/* Episode III unit tests for runtime Cheats (x3_cheats.h), hooks, bug fixes, and value edits. */
#include "x3_cheats.h"
#include "x3_overlay.h"
#include "x3_quick_heal.h"
#include "main/battle_shared.h"
#include "main/equipSkill.h"
#include "main/fieldAiSlots.h"
#include "main/gameLoop.h"
#include "main/gameLoopRuntime.h"
#include "main/partyRoster.h"
#include "main/rg_dispmodel.h"
#include "main/xgl_cd.h"
#include "ov02/battle_data_records.h"
#include "ov02/battle_drops.h"
#include "ov02/battle_inventory.h"
#include "ov02/battle_special_action.h"
#include "ov02/battle_stat_flags.h"
#include "ov02/battle_turn_order.h"
#include "ov02/battle_unit_slots.h"
#include "ov02/boost_gauge.h"
#include "ov02/calc.h"
#include "ov02/calc_hit.h"
#include "ov02/command_usable.h"
#include "ov02/exp_record.h"
#include "ov02/robo.h"
#include "ov02/robo_battle.h"
#include "ov02/robo_battle_table.h"
#include "ov02/robo_param.h"
#include "ov02/unit_tbl.h"
#include "zohar/zdbg_content.h"
#include "ztest.h"

#include <string.h>

/* Declarations for internal helpers under test. */
void x3_battleHpAddClamped(BattleActor *actor, s32 delta);
void x3_battleEpAddClamped(BattleActor *actor, s32 delta);
void x3_battleResultScaleSpoils(void *spoilsPtr);
int x3_battleResultIsActive(void);
s32 x3_playerEnemyContact(void);
void x3_npcRaiseWarning(void);
void x3_npcSenseCheck(void);
s32 x3_npcNoticeState(void *work);
s32 x3_npcChaseShouldEnd(void *work);
void x3_boostGaugeAddProgress(struct BoostGauge *gauge, int amount);
extern void *x3_gBattleResultBlock;

/* ---- Deterministic test stubs (first definition wins) ---- */

static int sInGame = 1;
static bool sInBattle = false;
static int sFixedRnd = 99;
static int sTurnDamagePopups = 0;
static int sLastTurnDamage = 0;
static int sCollectedTargets = 1;
static int sScenePoll = 0;

static RgDispModel sPlayerModel;
static RgDispModel sContactModel;
static FieldAiWorkBlock sAiWorkBlock;

int x3_boot_in_game(void) {
    return sInGame;
}

bool x3_debug_in_battle(void) {
    return sInBattle;
}

int x3_rnd(int upperBound) {
    if (upperBound <= 0)
        return 0;
    return sFixedRnd < upperBound ? sFixedRnd : upperBound - 1;
}

int x3_battleRollPercent(int percent) {
    return percent >= x3_rnd(99) + 1;
}

void x3_unitShowTurnDamage(BattleUnit *unit, s32 amount, s32 kind) {
    (void)unit;
    (void)kind;
    sTurnDamagePopups++;
    sLastTurnDamage = amount;
}

s32 x3_combatSessionCollectTargets(BattleCombatant *request, s32 flag) {
    (void)request;
    (void)flag;
    return sCollectedTargets;
}

s32 x3_scenePollStatus(void) {
    return sScenePoll;
}

char *x3_stringTableGet(s32 stringId) {
    (void)stringId;
    return "";
}

char *x3_battleRecordNameByKind(s32 textKind, s32 entryNumber) {
    (void)textKind;
    (void)entryNumber;
    return "";
}

void x3_sceneLayoutTextShow(char *text) {
    (void)text;
}

RgDispModel *x3_RgDispModelFindByKey(s32 key) {
    return key == 0 ? &sPlayerModel : 0;
}

RgDispModel *x3_RgDispModelFindByActor(XenoActor *actor) {
    if (actor == sContactModel.actor && actor != 0)
        return &sContactModel;
    return 0;
}

int x3_walkMeshSegmentClear(Vector4 *from, Vector4 *to, MapCollisionObject *walker, MapRecord **cursor) {
    (void)from;
    (void)to;
    (void)walker;
    (void)cursor;
    return 1;
}

/* ---- Synthetic battle data table ---- */

#define SEC_DROP 0x58
#define SEC_FORM 0x5C
#define SEC_WORD 0x60
#define SEC_GROUP 0x68

static void set_section_offset(s32 section, s32 offset) {
    *(s32 *)(x3_battleDataSectionTable + section) = offset;
}

static void init_battle_data(void) {
    int i;
    CombatCommand *cmd;
    EquipRecord *eq;

    memset(x3_battleDataSectionTable, 0, 0x8000);
    set_section_offset(SECTION_UNIT_STATS_LOW, 0x100);
    set_section_offset(SECTION_UNIT_STATS_HIGH, 0x500);
    set_section_offset(SECTION_ETHER, 0x1000);
    set_section_offset(SECTION_ARTS, 0x1400);
    set_section_offset(SECTION_SPECIAL, 0x1800);
    set_section_offset(SECTION_BATTLE_ITEM, 0x1C00);
    set_section_offset(SECTION_PAIR_A, 0x2400);
    set_section_offset(SECTION_PAIR_B, 0x2600);
    set_section_offset(SECTION_POOL, 0x2800);
    set_section_offset(SECTION_ACCESSORY, 0x2C00);
    set_section_offset(SECTION_WEAPON, 0x2E00);
    set_section_offset(SECTION_ARMOR, 0x3000);
    set_section_offset(SECTION_ES_FRAME, 0x3200);
    set_section_offset(SECTION_ES_GENERATOR, 0x3400);
    set_section_offset(SECTION_ES_CPU, 0x3600);
    set_section_offset(SECTION_ES_DISK, 0x3800);
    set_section_offset(SEC_DROP, 0x4000);
    set_section_offset(SEC_FORM, 0x4800);
    set_section_offset(SEC_WORD, 0x5000);
    set_section_offset(SEC_GROUP, 0x5400);
    set_section_offset(SECTION_SMALL_BLOCK, 0x6000);

    /* Status turn durations for row 0 and row 1. */
    for (i = 0; i < PAIR_ENTRY_COUNT; i++) {
        x3_battlePairEntryGet(0, i)->turns = 3;
        x3_battlePairEntryGet(1, i)->turns = 3;
    }

    /* EXP curve for levels 1..99. */
    for (i = 1; i <= EXP_LEVEL_LIMIT; i++) {
        PackedExpWord *w = (PackedExpWord *)x3_battleExpNeededGet(i);
        w->expForLevel = 100 * i;
    }

    /* Growth form for character 1. */
    {
        PartyGrowthEntry *form = x3_battleGrowthEntryGet(1);
        for (i = 0; i < EXP_RECORD_GROWTH_COUNT; i++)
            form->growth.target[i] = 200;
    }

    /* Learn table: level 2 teaches Ether 2, level 3 teaches Tech 4 (with matching character mask). */
    x3_battleLevelLearnEntryGet(2)->entries[0].kind = GROUP_KIND_ETHER;
    x3_battleLevelLearnEntryGet(2)->entries[0].id = 2;
    x3_battleLevelLearnEntryGet(3)->entries[0].kind = GROUP_KIND_TECH_ATTACK;
    x3_battleLevelLearnEntryGet(3)->entries[0].id = 4;

    /* Tech 1 (cost 6 EP) and Tech 4 (mask for char 1). */
    cmd = x3_battleArtsEntryGet(1);
    cmd->kind = 1;
    cmd->baseCost = 6;
    cmd = x3_battleArtsEntryGet(4);
    cmd->actionMask = 0xFFFF;

    /* Ether 1 (cost 8 EP, single heal) and Ether 3 (cost 8 EP, party heal). */
    cmd = x3_battleEtherEntryGet(1);
    cmd->kind = 1;
    cmd->handlerKind = 1;
    cmd->actionKind = 2;
    cmd->power = 10;
    cmd->baseCost = 8;

    cmd = x3_battleEtherEntryGet(3);
    cmd->flags = ITEM_TARGETS_PARTY;
    cmd->kind = 1;
    cmd->handlerKind = 1;
    cmd->actionKind = 2;
    cmd->power = 10;
    cmd->baseCost = 8;

    /* Special 1 (cost 2 Boost stock). */
    cmd = x3_battleSpecialEntryGet(1);
    cmd->kind = 4;
    cmd->baseCost = 2;

    /* Item 1 (single HP 50%) and Item 2 (party HP 100%). */
    cmd = x3_battleItemRecordGet(1);
    cmd->readyFlags = 0x01 | 0x08;
    cmd->classFlags = ITEM_RESTORES_HP;
    cmd->statBits = 2;

    cmd = x3_battleItemRecordGet(2);
    cmd->readyFlags = 0x01 | 0x08;
    cmd->flags = ITEM_TARGETS_PARTY;
    cmd->classFlags = ITEM_RESTORES_HP;
    cmd->statBits = 4;

    /* E.S. Frame 1 and Generator 1. */
    eq = x3_battleEsFrameEntryGet(1);
    eq->maxHp = 5000;
    eq = x3_battleEsGeneratorEntryGet(1);
    eq->maxEp = 120;
}

static void init_unit(BattleUnit *unit, BattleStats *stats, s16 lookupKey, s32 maxHp, s32 hp, s16 maxEp, s16 ep) {
    memset(unit, 0, sizeof(*unit));
    memset(stats, 0, sizeof(*stats));
    unit->stats = stats;
    stats->lookupKey = lookupKey;
    stats->maxHp = maxHp;
    stats->hp = hp;
    stats->maxEp = maxEp;
    stats->ep = ep;
    stats->maxBreak = 100;
    stats->physAttack = 100;
    stats->physDefence = 10;
    stats->magAttack = 100;
    stats->magDefence = 10;
    stats->hitRate = 50;
    stats->evadeRate = 10;
    stats->speed = 20;
    stats->critRate = 0;
    stats->expLevel = 1;
}

/* ---- 1. State and Reset ---- */

static void test_state_and_reset(void) {
    x3_cheats_reset();
    ZTEST_CHECK(!x3_cheat_no_damage());
    ZTEST_CHECK(!x3_cheat_no_break());
    ZTEST_CHECK(!x3_cheat_infinite_ep());
    ZTEST_CHECK(!x3_cheat_max_boost());
    ZTEST_CHECK(!x3_cheat_max_anima());
    ZTEST_CHECK(!x3_cheat_always_crit());
    ZTEST_CHECK(!x3_cheat_one_hit_kill());
    ZTEST_CHECK(!x3_cheat_guaranteed_drops());
    ZTEST_CHECK(!x3_cheat_guaranteed_steal());
    ZTEST_CHECK(!x3_cheat_no_item_consume());
    ZTEST_CHECK(!x3_cheat_enemies_ignore());
    ZTEST_CHECK(!x3_cheat_no_encounters());
    ZTEST_CHECK_EQ(x3_cheat_exp_mult(), 1);
    ZTEST_CHECK_EQ(x3_cheat_sp_mult(), 1);
    ZTEST_CHECK_EQ(x3_cheat_gold_mult(), 1);

    x3_cheat_set_no_damage(true);
    x3_cheat_set_no_break(true);
    x3_cheat_set_infinite_ep(true);
    x3_cheat_set_max_boost(true);
    x3_cheat_set_max_anima(true);
    x3_cheat_set_always_crit(true);
    x3_cheat_set_one_hit_kill(true);
    x3_cheat_set_guaranteed_drops(true);
    x3_cheat_set_guaranteed_steal(true);
    x3_cheat_set_no_item_consume(true);
    x3_cheat_set_enemies_ignore(true);
    x3_cheat_set_no_encounters(true);
    x3_cheat_set_exp_mult(0);
    ZTEST_CHECK_EQ(x3_cheat_exp_mult(), 1);
    x3_cheat_set_exp_mult(99);
    ZTEST_CHECK_EQ(x3_cheat_exp_mult(), 10);
    x3_cheat_set_sp_mult(5);
    ZTEST_CHECK_EQ(x3_cheat_sp_mult(), 5);
    x3_cheat_set_gold_mult(7);
    ZTEST_CHECK_EQ(x3_cheat_gold_mult(), 7);

    x3_cheats_reset();
    ZTEST_CHECK(!x3_cheat_no_damage());
    ZTEST_CHECK(!x3_cheat_no_encounters());
    ZTEST_CHECK_EQ(x3_cheat_exp_mult(), 1);
    ZTEST_CHECK_EQ(x3_cheat_sp_mult(), 1);
    ZTEST_CHECK_EQ(x3_cheat_gold_mult(), 1);
}

/* ---- 2. No Damage, Drains, Instant KO (Lost / Doom E.S.), Turn-End DoTs ---- */

static void test_no_damage_and_status(void) {
    BattleUnit partyUnit, esUnit, enemyUnit;
    BattleStats partyStats, esStats, enemyStats;
    CombatCommand cmd;
    BattleCombatant atk;
    CombatTarget tgt;
    BattleActor esActor, enemyActor;

    x3_cheats_reset();
    sFixedRnd = 99;
    init_unit(&partyUnit, &partyStats, 1, 1000, 800, 50, 40);
    init_unit(&esUnit, &esStats, 13, 5000, 4000, 100, 80);
    init_unit(&enemyUnit, &enemyStats, 20, 2000, 1000, 50, 50);

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = 1;
    cmd.handlerKind = 0;
    cmd.element = 1;
    cmd.power = 20;

    /* Normal HP damage hits party when cheat is off. */
    memset(&atk, 0, sizeof(atk));
    memset(&tgt, 0, sizeof(tgt));
    atk.unit = &enemyUnit;
    atk.command = &cmd;
    tgt.unit = &partyUnit;
    tgt.kindWord = 1; /* COMBAT_KIND_HP_DAMAGE */
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK(partyStats.hp < 800);

    /* With no_damage: HP damage and HP drain blocked on both character and E.S. party. */
    partyStats.hp = 800;
    esStats.hp = 4000;
    enemyStats.hp = 1000;
    x3_cheat_set_no_damage(true);

    memset(&tgt, 0, sizeof(tgt));
    tgt.unit = &partyUnit;
    tgt.kindWord = 7; /* COMBAT_KIND_HP_DRAIN */
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK_EQ(partyStats.hp, 800);
    ZTEST_CHECK_EQ(tgt.result, 0);
    ZTEST_CHECK_EQ(tgt.altResult, 0);
    ZTEST_CHECK_EQ(enemyStats.hp, 1000); /* attacker drained 0 HP */

    memset(&tgt, 0, sizeof(tgt));
    tgt.unit = &esUnit;
    tgt.kindWord = 1;
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK_EQ(esStats.hp, 4000);

    /* Element-absorbed hit (resist = 3 -> negative damage) still heals party. */
    partyStats.resist[0] = 3;
    memset(&tgt, 0, sizeof(tgt));
    tgt.unit = &partyUnit;
    tgt.kindWord = 1;
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK(partyStats.hp > 800);
    partyStats.resist[0] = 0;

    /* Enemies still take HP damage. */
    atk.unit = &partyUnit;
    memset(&tgt, 0, sizeof(tgt));
    tgt.unit = &enemyUnit;
    tgt.kindWord = 1;
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK(enemyStats.hp < 1000);

    /* x3_calcHp: negative blocked on party, positive heals allowed, enemy still damaged. */
    partyStats.hp = 500;
    x3_calcHp(&partyUnit, -200);
    ZTEST_CHECK_EQ(partyStats.hp, 500);
    x3_calcHp(&partyUnit, 100);
    ZTEST_CHECK_EQ(partyStats.hp, 600);
    enemyStats.hp = 500;
    x3_calcHp(&enemyUnit, -200);
    ZTEST_CHECK_EQ(enemyStats.hp, 300);

    /* x3_battleHpAddClamped: E.S. party blocked on delta < 0, healed on delta > 0; enemy E.S. damaged. */
    memset(&esActor, 0, sizeof(esActor));
    esActor.battleKey = 13;
    esActor.battleUnit = &esUnit;
    esStats.hp = 3000;
    x3_battleHpAddClamped(&esActor, -500);
    ZTEST_CHECK_EQ(esStats.hp, 3000);
    x3_battleHpAddClamped(&esActor, 200);
    ZTEST_CHECK_EQ(esStats.hp, 3200);

    memset(&enemyActor, 0, sizeof(enemyActor));
    enemyActor.battleKey = 20;
    enemyActor.battleUnit = &enemyUnit;
    enemyStats.hp = 1000;
    x3_battleHpAddClamped(&enemyActor, -400);
    ZTEST_CHECK_EQ(enemyStats.hp, 600);

    /* Status bits: Lost (bit 12 = 0x1000) and Doom E.S. (bit 14 = 0x4000) blocked on party even in combined masks. */
    x3_calcStatSet(&partyUnit, 0, 0x1000 | 0x4000 | 0x0008);
    ZTEST_CHECK_EQ(partyStats.byBit[0][12], 0);
    ZTEST_CHECK_EQ(partyStats.byBit[0][14], 0);
    ZTEST_CHECK(partyStats.byBit[0][3] > 0); /* other status still applied */

    /* Lost & Doom still apply on enemies. */
    x3_calcStatSet(&enemyUnit, 0, 0x1000 | 0x4000);
    ZTEST_CHECK(enemyStats.byBit[0][12] > 0);
    ZTEST_CHECK(enemyStats.byBit[0][14] > 0);

    /* Turn-end poison DoT zeroed on party (no popup), regen still heals, enemy still takes poison DoT. */
    partyStats.hp = 700;
    partyStats.byBit[0][2] = 2; /* Poison (0x4) */
    sTurnDamagePopups = 0;
    memset(&tgt, 0, sizeof(tgt));
    x3_unitTurnEndDrains(&partyUnit, &tgt);
    ZTEST_CHECK_EQ(partyStats.hp, 700);
    ZTEST_CHECK_EQ(sTurnDamagePopups, 0);

    partyStats.byBit[0][2] = 0;
    partyStats.byBit[1][2] = 2; /* Regen (row 1, 0x4) */
    x3_unitTurnEndDrains(&partyUnit, &tgt);
    ZTEST_CHECK(partyStats.hp > 700);

    enemyStats.hp = 600;
    enemyStats.byBit[0][2] = 2;
    x3_unitTurnEndDrains(&enemyUnit, &tgt);
    ZTEST_CHECK(enemyStats.hp < 600);

    x3_cheats_reset();
}

/* ---- 3. No Break ---- */

static void test_no_break(void) {
    BattleUnit partyUnit, enemyUnit;
    BattleStats partyStats, enemyStats;

    x3_cheats_reset();
    init_unit(&partyUnit, &partyStats, 2, 1000, 1000, 50, 50);
    init_unit(&enemyUnit, &enemyStats, 21, 1000, 1000, 50, 50);

    x3_cheat_set_no_break(true);
    partyStats.breakAmount = 30;
    x3_calcBreak(&partyUnit, 80);
    ZTEST_CHECK_EQ(partyStats.breakAmount, 30);
    ZTEST_CHECK_EQ(partyStats.byBit[0][0], 0);
    /* Break gauge recovery still works. */
    x3_calcBreak(&partyUnit, -10);
    ZTEST_CHECK_EQ(partyStats.breakAmount, 20);
    /* Direct Broken status bit 0 blocked even in multi-bit mask. */
    x3_calcStatSet(&partyUnit, 0, 0x0001 | 0x0008);
    ZTEST_CHECK_EQ(partyStats.byBit[0][0], 0);
    ZTEST_CHECK(partyStats.byBit[0][3] > 0);

    /* Enemy still breaks normally. */
    x3_calcBreak(&enemyUnit, 100);
    ZTEST_CHECK_EQ(enemyStats.breakAmount, 100);
    ZTEST_CHECK(enemyStats.byBit[0][0] > 0);

    x3_cheats_reset();
}

/* ---- 4. Infinite EP (Battle, E.S. EN drain, 0-EP Usability, Quick Heal) ---- */

static void test_infinite_ep(void) {
    BattleUnit partyUnit, esUnit, enemyUnit;
    BattleStats partyStats, esStats, enemyStats;
    CombatCommand cmd;
    BattleCombatant atk;
    CombatTarget tgt;
    BattleActor esActor, enemyActor;
    ZgsQuickHealResult qh;

    x3_cheats_reset();
    sCollectedTargets = 1;
    init_unit(&partyUnit, &partyStats, 1, 1000, 1000, 50, 0);
    init_unit(&esUnit, &esStats, 13, 5000, 5000, 100, 60);
    init_unit(&enemyUnit, &enemyStats, 22, 1000, 1000, 50, 0);

    /* At 0 EP without cheat: tech and ether unusable. */
    ZTEST_CHECK_EQ(x3_unitTechAttackUsable(&partyUnit, 1), 0);
    ZTEST_CHECK_EQ(x3_unitEtherUsable(&partyUnit, 1), 0);

    x3_cheat_set_infinite_ep(true);

    /* At 0 EP with cheat: party can use tech/ether, enemy cannot. */
    ZTEST_CHECK_EQ(x3_unitTechAttackUsable(&partyUnit, 1), 1);
    ZTEST_CHECK_EQ(x3_unitEtherUsable(&partyUnit, 1), 1);
    ZTEST_CHECK_EQ(x3_unitTechAttackUsable(&enemyUnit, 1), 0);
    ZTEST_CHECK_EQ(x3_unitEtherUsable(&enemyUnit, 1), 0);

    /* x3_calcEp blocks negative delta on party, allows positive, still drains enemy. */
    partyStats.ep = 20;
    x3_calcEp(&partyUnit, -15);
    ZTEST_CHECK_EQ(partyStats.ep, 20);
    x3_calcEp(&partyUnit, 10);
    ZTEST_CHECK_EQ(partyStats.ep, 30);
    enemyStats.ep = 20;
    x3_calcEp(&enemyUnit, -15);
    ZTEST_CHECK_EQ(enemyStats.ep, 5);

    /* EP drain in calcHitDmg blocked on party. */
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = 1;
    cmd.handlerKind = 1;
    cmd.element = 1;
    cmd.power = 10;
    memset(&atk, 0, sizeof(atk));
    memset(&tgt, 0, sizeof(tgt));
    atk.unit = &enemyUnit;
    atk.command = &cmd;
    tgt.unit = &partyUnit;
    tgt.kindWord = 8; /* COMBAT_KIND_EP_DRAIN */
    enemyStats.ep = 5;
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK_EQ(partyStats.ep, 30);
    ZTEST_CHECK_EQ(tgt.altResult, 0);
    ZTEST_CHECK_EQ(enemyStats.ep, 5);

    /* E.S. EN drain in x3_battleEpAddClamped blocked on allied E.S., allowed on enemy E.S. */
    memset(&esActor, 0, sizeof(esActor));
    esActor.battleKey = 13;
    esActor.battleUnit = &esUnit;
    x3_battleEpAddClamped(&esActor, -30);
    ZTEST_CHECK_EQ(esStats.ep, 60);
    x3_battleEpAddClamped(&esActor, 10);
    ZTEST_CHECK_EQ(esStats.ep, 70);

    memset(&enemyActor, 0, sizeof(enemyActor));
    enemyActor.battleKey = 22;
    enemyActor.battleUnit = &enemyUnit;
    enemyStats.ep = 40;
    x3_battleEpAddClamped(&enemyActor, -15);
    ZTEST_CHECK_EQ(enemyStats.ep, 25);

    /* Quick Heal with 0 EP caster uses Medica All and spends 0 EP. */
    memset(&x3_gBattleRosterTable, 0, sizeof(x3_gBattleRosterTable));
    memset(x3_gInventoryTable, 0, 0x6C0);
    x3_gBattleRosterTable.rosterPair.rosters[0].entryIdCount = 1;
    x3_gBattleRosterTable.rosterPair.rosters[0].entryIds[0] = 1;
    {
        BattleStats *s1 = x3_battleEntrySlot(1);
        memset(s1, 0, sizeof(*s1));
        s1->lookupKey = 1;
        s1->maxHp = 800;
        s1->hp = 500;
        s1->maxEp = 40;
        s1->ep = 0;
        s1->magAttack = 50;
        memset(&x3_gExpRecords[0], 0, sizeof(x3_gExpRecords[0]));
        x3_etherLearn(1, 3);
    }
    ZTEST_CHECK_EQ(x3_quick_heal_run(ZGAME_QUICK_HEAL_SKILLS_FIRST, &qh), ZGAME_QUICK_HEAL_FULL);
    ZTEST_CHECK_EQ(x3_battleEntrySlot(1)->hp, 800);
    ZTEST_CHECK_EQ(x3_battleEntrySlot(1)->ep, 0);
    ZTEST_CHECK_EQ(qh.ep_spent, 0);

    x3_cheats_reset();
}

/* ---- 5. Max Boost ---- */

static void test_max_boost(void) {
    BattleUnit partyUnit, enemyUnit;
    BattleStats partyStats, enemyStats;

    x3_cheats_reset();
    sScenePoll = 0;
    sCollectedTargets = 1;
    init_unit(&partyUnit, &partyStats, 1, 1000, 1000, 50, 50);
    init_unit(&enemyUnit, &enemyStats, 20, 1000, 1000, 50, 50);
    x3_boostGaugeTableInit();
    x3_gBoostGaugeTable[0].stock = 0;
    x3_gBoostGaugeTable[0].progress = 0;
    x3_gBoostGaugeTable[1].stock = 0;
    x3_gBoostGaugeTable[1].progress = 0;

    ZTEST_CHECK_EQ(x3_calcBoostChk(&partyUnit, 1), 0);
    ZTEST_CHECK_EQ(x3_unitSpecialAttackUsable(&partyUnit, 1), 0);

    x3_cheat_set_max_boost(true);

    /* Free boost & special even at 0 stock for party, not for enemy. */
    ZTEST_CHECK_EQ(x3_calcBoostChk(&partyUnit, 1), 1);
    ZTEST_CHECK_EQ(x3_unitSpecialAttackUsable(&partyUnit, 1), 1);
    ZTEST_CHECK_EQ(x3_calcBoostChk(&enemyUnit, 1), 0);
    ZTEST_CHECK_EQ(x3_unitSpecialAttackUsable(&enemyUnit, 1), 0);

    /* Table init tops up party gauge only. */
    x3_boostGaugeTableInit();
    ZTEST_CHECK_EQ(x3_gBoostGaugeTable[0].stock, x3_gBoostGaugeTable[0].maxStock);
    ZTEST_CHECK_EQ(x3_gBoostGaugeTable[0].progress, 0);
    ZTEST_CHECK_EQ(x3_gBoostGaugeTable[1].stock, 0);

    /* Negative stock/progress blocked on party gauge, applied on enemy gauge. */
    x3_gBoostGaugeTable[1].stock = 2;
    x3_gBoostGaugeTable[1].progress = 50;
    x3_boostGaugeAddStock(&x3_gBoostGaugeTable[0], -1);
    x3_boostGaugeAddProgress(&x3_gBoostGaugeTable[0], -20);
    ZTEST_CHECK_EQ(x3_gBoostGaugeTable[0].stock, x3_gBoostGaugeTable[0].maxStock);
    x3_boostGaugeAddStock(&x3_gBoostGaugeTable[1], -1);
    x3_boostGaugeAddProgress(&x3_gBoostGaugeTable[1], -20);
    ZTEST_CHECK_EQ(x3_gBoostGaugeTable[1].stock, 1);
    ZTEST_CHECK_EQ(x3_gBoostGaugeTable[1].progress, 30);

    x3_cheats_reset();
}

/* ---- 6. Max Anima ---- */

static void test_max_anima(void) {
    BattleActor allyEs, enemyEs;
    BattleUnit allyUnit, enemyUnit;
    BattleStats allyStats, enemyStats;

    x3_cheats_reset();
    x3_storyProgressSet(0);
    init_unit(&allyUnit, &allyStats, 13, 5000, 5000, 100, 100);
    init_unit(&enemyUnit, &enemyStats, 25, 5000, 5000, 100, 100);
    allyStats.modeNumber = 2;
    allyStats.activeMode = 0;
    allyStats.currentPoints = 0;
    enemyStats.modeNumber = 2;
    enemyStats.activeMode = 0;
    enemyStats.currentPoints = 0;

    memset(&allyEs, 0, sizeof(allyEs));
    allyEs.battleKey = 13;
    allyEs.battleUnit = &allyUnit;
    memset(&enemyEs, 0, sizeof(enemyEs));
    enemyEs.battleKey = 25;
    enemyEs.battleUnit = &enemyUnit;

    ZTEST_CHECK_EQ(x3_roboParamCanStartMode(&allyEs, 1), 0);

    x3_cheat_set_max_anima(true);

    /* Allied E.S. can start unlocked modes 1..modeNumber, NOT locked mode 3, NOT enemy E.S. */
    ZTEST_CHECK_EQ(x3_roboParamCanStartMode(&allyEs, 1), 1);
    ZTEST_CHECK_EQ(x3_roboParamCanStartMode(&allyEs, 2), 1);
    ZTEST_CHECK_EQ(x3_roboParamCanStartMode(&allyEs, 3), 0);
    ZTEST_CHECK_EQ(x3_roboParamCanStartMode(&enemyEs, 1), 0);

    /* Respects activeMode != 0. */
    allyStats.activeMode = 1;
    ZTEST_CHECK_EQ(x3_roboParamCanStartMode(&allyEs, 1), 0);
    allyStats.activeMode = 0;

    /* Respects fixed-points story lock (battleKey 13 at storyProgress 0xBC). */
    x3_storyProgressSet(0xBC);
    ZTEST_CHECK_EQ(x3_roboParamCanStartMode(&allyEs, 1), 0);
    x3_storyProgressSet(0);

    /* Negative anima adjustment blocked on allied E.S., allowed on enemy E.S. */
    allyStats.currentPoints = 200;
    enemyStats.currentPoints = 200;
    x3_roboParamAdjustCurrent(&allyEs, -100);
    x3_roboParamAdjustCurrent(&enemyEs, -100);
    ZTEST_CHECK_EQ(allyStats.currentPoints, 200);
    ZTEST_CHECK_EQ(enemyStats.currentPoints, 100);
    /* Mode cost clamp stays strictly < 400. */
    allyStats.modeNumber = 3;
    x3_roboParamAdjustCurrent(&allyEs, 999);
    ZTEST_CHECK_EQ(allyStats.currentPoints, 300);
    ZTEST_CHECK(allyStats.currentPoints < 400);

    x3_cheats_reset();
}

/* ---- 7. Always Crit & 8. One-Hit Kill ---- */

static void test_always_crit_and_one_hit_kill(void) {
    BattleUnit partyUnit, party2Unit, esUnit, enemyUnit;
    BattleStats partyStats, party2Stats, esStats, enemyStats;
    CombatCommand cmd;
    BattleCombatant atk;
    CombatTarget tgt;
    s32 baseDmg, critDmg, absorbedDmg;

    x3_cheats_reset();
    sFixedRnd = 99;
    init_unit(&partyUnit, &partyStats, 1, 1000, 1000, 50, 50);
    init_unit(&party2Unit, &party2Stats, 2, 1000, 1000, 50, 50);
    init_unit(&esUnit, &esStats, 13, 5000, 5000, 100, 100);
    init_unit(&enemyUnit, &enemyStats, 20, 50000, 50000, 50, 50);

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = 1;
    cmd.handlerKind = 0;
    cmd.element = 1;
    cmd.power = 20;

    memset(&atk, 0, sizeof(atk));
    memset(&tgt, 0, sizeof(tgt));
    atk.unit = &partyUnit;
    atk.command = &cmd;
    tgt.unit = &enemyUnit;
    tgt.kindWord = 1;
    baseDmg = x3_calcDmg(&atk, &tgt);
    ZTEST_CHECK(baseDmg > 0);
    ZTEST_CHECK_EQ(tgt.kindWord & 0x100, 0);

    /* Always crit: party -> enemy forces crit & doubles damage. */
    x3_cheat_set_always_crit(true);
    ZTEST_CHECK_EQ(x3_calcCritRoll(&atk, &tgt, 0), 1);
    tgt.kindWord = 1;
    critDmg = x3_calcDmg(&atk, &tgt);
    ZTEST_CHECK_EQ(tgt.kindWord & 0x100, 0x100);
    ZTEST_CHECK_EQ(critDmg, baseDmg * 2);

    /* Enemy -> party and party -> party do NOT force crit. */
    atk.unit = &enemyUnit;
    tgt.unit = &partyUnit;
    ZTEST_CHECK_EQ(x3_calcCritRoll(&atk, &tgt, 0), 0);
    atk.unit = &partyUnit;
    tgt.unit = &party2Unit;
    ZTEST_CHECK_EQ(x3_calcCritRoll(&atk, &tgt, 0), 0);

    /* Absorbed hit (resist = 3) must NOT crit-heal! */
    enemyStats.resist[0] = 3;
    atk.unit = &partyUnit;
    tgt.unit = &enemyUnit;
    tgt.kindWord = 1;
    absorbedDmg = x3_calcDmg(&atk, &tgt);
    ZTEST_CHECK(absorbedDmg < 0);
    ZTEST_CHECK_EQ(tgt.kindWord & 0x100, 0);
    ZTEST_CHECK_EQ(absorbedDmg, -baseDmg);
    enemyStats.resist[0] = 0;

    /* One-hit kill + always crit: preserves 0x100 crit flag and kills targetable enemy in 1 hit. */
    x3_cheat_set_one_hit_kill(true);
    enemyStats.hp = 50000;
    memset(&tgt, 0, sizeof(tgt));
    tgt.unit = &enemyUnit;
    tgt.kindWord = 1;
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK_EQ(enemyStats.hp, 0);
    ZTEST_CHECK_EQ(tgt.kindWord & 0x100, 0x100);

    /* Works for E.S. party attacking enemy too. */
    enemyStats.hp = 40000;
    atk.unit = &esUnit;
    memset(&tgt, 0, sizeof(tgt));
    tgt.unit = &enemyUnit;
    tgt.kindWord = 1;
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK_EQ(enemyStats.hp, 0);

    /* Does NOT trigger on miss (kind == 0). */
    enemyStats.hp = 5000;
    atk.unit = &partyUnit;
    memset(&tgt, 0, sizeof(tgt));
    tgt.unit = &enemyUnit;
    tgt.kindWord = 0;
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK_EQ(enemyStats.hp, 5000);

    /* Does NOT trigger on untargetable enemy. */
    enemyUnit.targetingFlags = BATTLE_UNIT_UNTARGETABLE;
    memset(&tgt, 0, sizeof(tgt));
    tgt.unit = &enemyUnit;
    tgt.kindWord = 1;
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK(enemyStats.hp > 0);
    enemyUnit.targetingFlags = 0;

    /* Does NOT trigger on confused ally (party -> party). */
    party2Stats.hp = 1000;
    memset(&tgt, 0, sizeof(tgt));
    tgt.unit = &party2Unit;
    tgt.kindWord = 1;
    x3_calcHitDmg(&atk, &tgt);
    ZTEST_CHECK(party2Stats.hp > 0);

    x3_cheats_reset();
}

/* ---- 9. Drops, Steal, No Item Consume ---- */

static void test_loot_and_items(void) {
    BattleUnit partyUnit, enemyUnit;
    BattleStats partyStats, enemyStats;
    CombatCommand cmd;
    DropRecord *drop;
    BattleSpoils *spoils;
    int i;

    x3_cheats_reset();
    sFixedRnd = 99;
    init_unit(&partyUnit, &partyStats, 1, 1000, 1000, 50, 50);
    init_unit(&enemyUnit, &enemyStats, 20, 1000, 0, 50, 50);
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = 1;
    enemyStats.mainEntryUnit = &partyUnit;
    enemyStats.mainEntryLink = &cmd;

    drop = x3_battleDropRecordGet(20);
    memset(drop, 0, sizeof(*drop));
    drop->exp = 100;
    drop->skillPoints = 20;
    drop->money = 50;
    drop->chanceA = 10;
    drop->categoryA = 1;
    drop->itemNumberA = 7;
    drop->chanceB = 5;
    drop->categoryB = 2;
    drop->itemNumberB = 9;
    drop->firstCategory = 1;
    drop->firstId = 12;

    /* Normal roll fails with sFixedRnd = 99. */
    x3_battleSpoilsReset();
    x3_unitRollDrops(&enemyUnit);
    spoils = x3_battleSpoilsGet();
    ZTEST_CHECK_EQ(spoils->itemCount, 0);

    /* Guaranteed drops adds BOTH A and B and stops safely at 10. */
    x3_cheat_set_guaranteed_drops(true);
    x3_battleSpoilsReset();
    x3_unitRollDrops(&enemyUnit);
    ZTEST_CHECK_EQ(spoils->itemCount, 2);
    ZTEST_CHECK_EQ(spoils->itemCategories[0], 1);
    ZTEST_CHECK_EQ(spoils->itemNumbers[0], 7);
    ZTEST_CHECK_EQ(spoils->itemCategories[1], 2);
    ZTEST_CHECK_EQ(spoils->itemNumbers[1], 9);

    for (i = 0; i < 8; i++)
        x3_unitRollDrops(&enemyUnit);
    ZTEST_CHECK_EQ(spoils->itemCount, 10);

    /* Guaranteed steal succeeds even at 0% once, sets UNIT_FLAG_ROBBED, refuses repeat. */
    memset(x3_gInventoryTable, 0, 0x6C0);
    x3_battleUnitTrySteal(&enemyUnit, 0);
    ZTEST_CHECK_EQ(x3_itemCountGet(0, 12), 0);

    x3_cheat_set_guaranteed_steal(true);
    x3_battleUnitTrySteal(&enemyUnit, 0);
    ZTEST_CHECK_EQ(x3_itemCountGet(0, 12), 1);
    ZTEST_CHECK((enemyUnit.targetingFlags & 0x20u) != 0);
    x3_battleUnitTrySteal(&enemyUnit, 0);
    ZTEST_CHECK_EQ(x3_itemCountGet(0, 12), 1); /* already robbed */

    /* No item consume: battle inventory and field items preserve count. */
    x3_itemCountSet(0, 1, 5);
    x3_battleInventoryTakeOne(1, 1);
    ZTEST_CHECK_EQ(x3_itemCountGet(0, 1), 4);

    x3_cheat_set_no_item_consume(true);
    x3_battleInventoryTakeOne(1, 1);
    ZTEST_CHECK_EQ(x3_itemCountGet(0, 1), 4);

    /* Field single-target and party items heal without decrementing count. */
    memset(&x3_gBattleRosterTable, 0, sizeof(x3_gBattleRosterTable));
    x3_gBattleRosterTable.rosterPair.rosters[0].entryIdCount = 1;
    x3_gBattleRosterTable.rosterPair.rosters[0].entryIds[0] = 1;
    {
        BattleStats *s1 = x3_battleEntrySlot(1);
        memset(s1, 0, sizeof(*s1));
        s1->lookupKey = 1;
        s1->maxHp = 800;
        s1->hp = 200;
    }
    x3_itemCountSet(0, 1, 3);
    x3_itemCountSet(0, 2, 3);
    ZTEST_CHECK_EQ(x3_itemCharacterUse(1, 1), 1);
    ZTEST_CHECK(x3_battleEntrySlot(1)->hp > 200);
    ZTEST_CHECK_EQ(x3_itemCountGet(0, 1), 3);

    x3_battleEntrySlot(1)->hp = 200;
    ZTEST_CHECK_EQ(x3_itemCharacterUse(1, 2), 1);
    ZTEST_CHECK_EQ(x3_battleEntrySlot(1)->hp, 800);
    ZTEST_CHECK_EQ(x3_itemCountGet(0, 2), 3);

    x3_cheats_reset();
}

/* ---- 10. Level-99 Div-by-Zero Fix & Battle Spoils Multipliers ---- */

static void test_exp_lv99_and_spoils_scaling(void) {
    BattleStats *slot = x3_battleEntrySlot(1);
    ExpRecord *rec = x3_expRecordGet(1);
    BattleSpoils spoils;

    x3_cheats_reset();
    memset(slot, 0, sizeof(*slot));
    memset(rec, 0, sizeof(*rec));
    slot->lookupKey = 1;
    slot->expLevel = 98;
    rec->exp = 1000000;
    rec->expToNext = 500;

    /* Huge EXP gain crossing level 99 must NOT divide by zero (100 - 100) and must zero expToNext. */
    ZTEST_CHECK_EQ(x3_expAdd(1, 20000000), 1);
    ZTEST_CHECK_EQ(slot->expLevel, EXP_LEVEL_LIMIT);
    ZTEST_CHECK_EQ(rec->expToNext, 0);
    /* Subsequent calls at level 99 return 0 cleanly. */
    ZTEST_CHECK_EQ(x3_expAdd(1, 50000), 0);
    ZTEST_CHECK_EQ(slot->expLevel, EXP_LEVEL_LIMIT);
    ZTEST_CHECK_EQ(rec->expToNext, 0);

    /* Spoils scaling with 64-bit clamps and bonus <= total invariant. */
    memset(&spoils, 0, sizeof(spoils));
    spoils.exp = 10000000;
    spoils.bonusExp = 5000000;
    spoils.skillPoints = 20000;
    spoils.bonusSkillPoints = 15000;
    spoils.moneyEarned = 30000000;
    spoils.bonusMoney = 20000000;

    x3_cheat_set_exp_mult(10);
    x3_cheat_set_sp_mult(10);
    x3_cheat_set_gold_mult(10);
    x3_battleResultScaleSpoils(&spoils);
    ZTEST_CHECK_EQ(spoils.exp, 26000000);
    ZTEST_CHECK_EQ(spoils.bonusExp, 26000000);
    ZTEST_CHECK(spoils.bonusExp <= spoils.exp);
    ZTEST_CHECK_EQ(spoils.skillPoints, 99999);
    ZTEST_CHECK_EQ(spoils.bonusSkillPoints, 99999);
    ZTEST_CHECK_EQ(spoils.moneyEarned, 99999999);
    ZTEST_CHECK_EQ(spoils.bonusMoney, 99999999);

    x3_cheats_reset();
}

/* ---- 11. Field Cheats (No Encounters & Enemies Ignore — preserving friendly NPCs!) ---- */

typedef struct TestSenseRequest {
    u8 unk_00[0xE];
    u16 issuedBits;
    f32 facingAngle;
    f32 radius;
    f32 limit;
} TestSenseRequest;

typedef struct TestBehaviourRecord {
    u8 pad_00[0x2C];
    f32 giveUpDistance;
} TestBehaviourRecord;

static void test_field_cheats(void) {
    XenoActor playerActor, enemyActor, friendlyActor;
    SlotBinding enemyBinding, friendlyBinding;
    SlotRuntime enemyRuntime, friendlyRuntime;
    TestSenseRequest enemySense, friendlySense;
    TestBehaviourRecord behav;

    x3_cheats_reset();
    memset(&x3_gFieldAiWork[0], 0, sizeof(x3_gFieldAiWork[0]));
    x3_gFieldAiWork[0].workBlock = &sAiWorkBlock;
    x3_gFieldAiWork[0].warningFrames = 0;

    /* 11a. No contact encounters. */
    memset(&sPlayerModel, 0, sizeof(sPlayerModel));
    memset(&sContactModel, 0, sizeof(sContactModel));
    memset(&enemyActor, 0, sizeof(enemyActor));
    sContactModel.actor = &enemyActor;
    sContactModel.spawnKind = 4; /* GAME_LOOP_ENEMY_UNIT_KIND */
    sPlayerModel.block.player.probeBlock.entry = &enemyActor;

    ZTEST_CHECK_EQ(x3_playerEnemyContact(), 1);
    x3_cheat_set_no_encounters(true);
    ZTEST_CHECK_EQ(x3_playerEnemyContact(), 0);
    x3_cheat_set_no_encounters(false);
    ZTEST_CHECK_EQ(x3_playerEnemyContact(), 1);

    /* 11b. Enemies ignore you: blocks enemies (bindingBits & 0x02000000), preserves friendly NPCs! */
    memset(&playerActor, 0, sizeof(playerActor));
    memset(&friendlyActor, 0, sizeof(friendlyActor));
    playerActor.extents.y = 2.0f;
    enemyActor.extents.y = 2.0f;
    friendlyActor.extents.y = 2.0f;
    playerActor.position.z = 2.0f; /* directly in front of actors at origin facing +Z */

    memset(&enemyBinding, 0, sizeof(enemyBinding));
    enemyBinding.bindingBits = 0x02000000;
    memset(&friendlyBinding, 0, sizeof(friendlyBinding));
    friendlyBinding.bindingBits = 0;

    memset(&enemySense, 0, sizeof(enemySense));
    enemySense.issuedBits = 1; /* stale detection bit */
    enemySense.facingAngle = 1.5f;
    enemySense.radius = 10.0f;
    enemySense.limit = 5.0f;

    memset(&friendlySense, 0, sizeof(friendlySense));
    friendlySense.issuedBits = 0;
    friendlySense.facingAngle = 1.5f;
    friendlySense.radius = 10.0f;
    friendlySense.limit = 5.0f;

    memset(&enemyRuntime, 0, sizeof(enemyRuntime));
    enemyRuntime.savedValues[4].record = &enemySense;
    memset(&friendlyRuntime, 0, sizeof(friendlyRuntime));
    friendlyRuntime.savedValues[4].record = &friendlySense;

    memset(&behav, 0, sizeof(behav));
    behav.giveUpDistance = 100.0f;

    x3_cheat_set_enemies_ignore(true);

    /* Enemy sense check clears issuedBits to 0. */
    memset(&sAiWorkBlock, 0, sizeof(sAiWorkBlock));
    sAiWorkBlock.targetActor = &playerActor;
    sAiWorkBlock.actorSlot = &enemyActor;
    sAiWorkBlock.actorRef = &enemyBinding;
    sAiWorkBlock.runtime = &enemyRuntime;
    sAiWorkBlock.behaviour = &behav;
    x3_gFieldAiWork[0].currentRecord = &enemySense;
    x3_npcSenseCheck();
    ZTEST_CHECK_EQ(enemySense.issuedBits, 0);

    /* Enemy notice state returns 1 (not noticed) even if record doneFlag == 1; chase ends immediately. */
    enemySense.issuedBits = 1;
    ZTEST_CHECK_EQ(x3_npcNoticeState(&sAiWorkBlock), 1);
    ZTEST_CHECK_EQ(x3_npcChaseShouldEnd(&sAiWorkBlock), 1);

    /* Friendly NPC (no 0x02000000 bit): sense STILL detects player, notice returns 4, chase does NOT force end! */
    sAiWorkBlock.actorSlot = &friendlyActor;
    sAiWorkBlock.actorRef = &friendlyBinding;
    sAiWorkBlock.runtime = &friendlyRuntime;
    x3_gFieldAiWork[0].currentRecord = &friendlySense;
    x3_npcSenseCheck();
    ZTEST_CHECK_EQ(friendlySense.issuedBits, 1);
    ZTEST_CHECK_EQ(x3_npcNoticeState(&sAiWorkBlock), 4);
    ZTEST_CHECK_EQ(x3_npcChaseShouldEnd(&sAiWorkBlock), 0);

    /* Warning raise suppressed while enemies_ignore is on. */
    x3_gFieldAiWork[0].frameRequests = 0;
    x3_npcRaiseWarning();
    ZTEST_CHECK_EQ(x3_gFieldAiWork[0].frameRequests & 2, 0);
    x3_cheat_set_enemies_ignore(false);
    x3_npcRaiseWarning();
    ZTEST_CHECK_EQ(x3_gFieldAiWork[0].frameRequests & 2, 2);

    x3_cheats_reset();
}

/* ---- 12. Queued Value Edits, Guards, Stats Sync, Full Party Heal ---- */

static void test_values_and_turn(void) {
    BattleStats *c1 = x3_battleEntrySlot(1);
    BattleStats *es13 = x3_battleEntrySlot(13);
    BattleUnit liveCharUnit, liveEsUnit;
    BattleStats liveCharStats, liveEsStats;
    XenoActor dummyEsMotion;
    int64_t val64 = 0;
    int val32 = 0;
    int dummyResultBlock = 1;

    x3_cheats_reset();
    zdbg_content_clear();
    x3_cheats_register();
    x3_overlay_load(OVERLAY_BATTLE);
    sInGame = 1;
    sInBattle = false;
    x3_gBattleResultBlock = 0;

    memset(x3_gInventoryTable, 0, 0x6C0);
    memset(c1, 0, sizeof(*c1));
    memset(es13, 0, sizeof(*es13));
    memset(&x3_gExpRecords[0], 0, sizeof(x3_gExpRecords[0]));
    c1->lookupKey = 1;
    c1->expLevel = 1;
    c1->maxHp = 500;
    c1->hp = 200;
    c1->maxEp = 40;
    c1->ep = 10;
    c1->physAttack = 30;
    c1->speed = 15;
    x3_gExpRecords[0].exp = 0;
    x3_gExpRecords[0].expToNext = 100;
    x3_gExpRecords[0].skillPoints = 50;

    es13->lookupKey = 13;
    es13->maxHp = 5000;
    es13->hp = 1000;
    es13->maxEp = 100;
    es13->ep = 20;

    /* Availability guards: rejected when outside game, before frame init, aborting, in minigame, or battle results. */
    GAME_LOOP_BLOCK->loopFlags = 0;
    ZTEST_CHECK(!x3_cheats_queue_gold(100));
    GAME_LOOP_BLOCK->loopFlags = LOOP_FLAG_FRAME_ENABLED | LOOP_FLAG_ABORT;
    ZTEST_CHECK(!x3_cheats_queue_gold(100));
    GAME_LOOP_BLOCK->loopFlags = LOOP_FLAG_FRAME_ENABLED;
    sInGame = 0;
    ZTEST_CHECK(!x3_cheats_queue_gold(100));
    sInGame = 1;
    x3_overlay_load(OVERLAY_MINIGAME);
    ZTEST_CHECK(!x3_cheats_queue_gold(100));
    x3_overlay_load(OVERLAY_BATTLE);
    x3_gBattleResultBlock = &dummyResultBlock;
    ZTEST_CHECK(!x3_cheats_queue_gold(100));
    x3_gBattleResultBlock = 0;

    /* Gold s64 clamping 0..99,999,999. */
    ZTEST_CHECK(x3_cheats_queue_gold(5000));
    x3_cheats_turn();
    ZTEST_CHECK_EQ(x3_itemCountGet(INVENTORY_KIND_MONEY, 0), 5000);
    ZTEST_CHECK(x3_cheats_queue_gold(100000000000LL));
    x3_cheats_turn();
    ZTEST_CHECK_EQ(x3_itemCountGet(INVENTORY_KIND_MONEY, 0), 99999999);
    ZTEST_CHECK(x3_cheats_queue_gold(-100000000000LL));
    x3_cheats_turn();
    ZTEST_CHECK_EQ(x3_itemCountGet(INVENTORY_KIND_MONEY, 0), 0);

    /* E.S. 13..16 return false for EXP and SP reads! */
    ZTEST_CHECK(!x3_cheats_read_member_value(13, "exp", &val64));
    ZTEST_CHECK(!x3_cheats_read_member_value(13, "sp", &val64));
    ZTEST_CHECK(x3_cheats_read_member_value(1, "exp", &val64));
    ZTEST_CHECK_EQ(val64, 0);

    /* Character EXP add levels up AND unlocks level-2 Ether + level-3 Tech via x3_groupEntryApply. */
    ZTEST_CHECK(x3_cheats_queue_exp(1, 350)); /* lv1->2 (100), lv2->3 (200), 50 into lv3 */
    x3_cheats_turn();
    ZTEST_CHECK_EQ(c1->expLevel, 3);
    ZTEST_CHECK_EQ(x3_etherIsLearned(1, 2), 1);
    ZTEST_CHECK_EQ(x3_techAttackIsLearned(1, 4), 1);

    /* SP clamping 0..99,999. */
    ZTEST_CHECK(x3_cheats_queue_sp(1, 200000));
    x3_cheats_turn();
    ZTEST_CHECK_EQ(x3_gExpRecords[0].skillPoints, 99999);
    ZTEST_CHECK(x3_cheats_queue_sp(1, -200000));
    x3_cheats_turn();
    ZTEST_CHECK_EQ(x3_gExpRecords[0].skillPoints, 0);

    /* Base stats edit x3_battleEntrySlot (persists across x3_unitGetValueById) + char/E.S. caps + live sync. */
    c1->maxHp = 500;
    c1->hp = 500;
    c1->physAttack = 30;
    c1->speed = 15;
    es13->maxHp = 5000;
    es13->hp = 5000;

    x3_unitInit();
    init_unit(&liveCharUnit, &liveCharStats, 1, 500, 300, 40, 10);
    liveCharStats.physAttack = 30;
    x3_unitTblSet(0, &liveCharUnit);

    memset(&x3_gRoboBattleTable, 0, sizeof(x3_gRoboBattleTable));
    memset(&dummyEsMotion, 0, sizeof(dummyEsMotion));
    init_unit(&liveEsUnit, &liveEsStats, 13, 5000, 1500, 100, 20);
    liveEsUnit.motionActor = &dummyEsMotion;
    x3_gRoboBattleTable.units[0].battleKey = 13;
    x3_gRoboBattleTable.units[0].battleUnit = &liveEsUnit;
    sInBattle = true;

    ZTEST_CHECK(x3_cheats_queue_stat(1, "str", 50));
    ZTEST_CHECK(x3_cheats_queue_stat(1, "max_hp", 20000)); /* char cap 9999 */
    ZTEST_CHECK(x3_cheats_queue_stat(13, "max_hp", 200000)); /* E.S. cap 99999 */
    ZTEST_CHECK(x3_cheats_queue_stat(1, "agl", 200)); /* speed cap 99 */
    x3_cheats_turn();

    ZTEST_CHECK_EQ(c1->physAttack, 80);
    ZTEST_CHECK_EQ(x3_unitGetValueById(1)->physAttack, 80); /* persisted, not scratch! */
    ZTEST_CHECK_EQ(liveCharStats.physAttack, 80); /* synced to live unit */
    ZTEST_CHECK_EQ(c1->maxHp, 9999);
    ZTEST_CHECK_EQ(es13->maxHp, 99999);
    ZTEST_CHECK_EQ(liveEsStats.maxHp, 99999);
    ZTEST_CHECK_EQ(c1->speed, 99);
    ZTEST_CHECK(x3_cheats_read_stat(1, "str", &val32));
    ZTEST_CHECK_EQ(val32, 80);

    /* Lowering max_hp clamps hp <= maxHp on both persistent slot and live battle unit. */
    c1->hp = 9999;
    liveCharStats.hp = 9999;
    ZTEST_CHECK(x3_cheats_queue_stat(1, "max_hp", -9500));
    x3_cheats_turn();
    ZTEST_CHECK_EQ(c1->maxHp, 499);
    ZTEST_CHECK_EQ(c1->hp, 499);
    ZTEST_CHECK_EQ(liveCharStats.maxHp, 499);
    ZTEST_CHECK_EQ(liveCharStats.hp, 499);

    /* Full party heal tops up persistent slots + live Character + live E.S. battle units! */
    c1->hp = 10;
    c1->ep = 1;
    es13->hp = 100;
    es13->ep = 5;
    liveCharStats.hp = 10;
    liveCharStats.ep = 1;
    liveEsStats.hp = 100;
    liveEsStats.ep = 5;
    ZTEST_CHECK(x3_cheats_queue_heal_party());
    x3_cheats_turn();
    ZTEST_CHECK_EQ(c1->hp, c1->maxHp);
    ZTEST_CHECK_EQ(c1->ep, c1->maxEp);
    ZTEST_CHECK_EQ(es13->hp, es13->maxHp);
    ZTEST_CHECK_EQ(es13->ep, es13->maxEp);
    ZTEST_CHECK_EQ(liveCharStats.hp, liveCharStats.maxHp);
    ZTEST_CHECK_EQ(liveCharStats.ep, liveCharStats.maxEp);
    ZTEST_CHECK_EQ(liveEsStats.hp, liveEsStats.maxHp);
    ZTEST_CHECK_EQ(liveEsStats.ep, liveEsStats.maxEp);

    sInBattle = false;
    x3_cheats_reset();
}

int main(void) {
    init_battle_data();
    test_state_and_reset();
    test_no_damage_and_status();
    test_no_break();
    test_infinite_ep();
    test_max_boost();
    test_max_anima();
    test_always_crit_and_one_hit_kill();
    test_loot_and_items();
    test_exp_lv99_and_spoils_scaling();
    test_field_cheats();
    test_values_and_turn();
    ZTEST_END();
}
