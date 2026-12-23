/* Episode II F1 Cheats panel backend, queued value mutations, and mid-battle refresh hook. */
#include "x2_cheats.h"

#include "x2_battle_tools.h"
#include "x2_debug_content.h"
#include "x2_debug_data.h"
#include "main/game_data.h"
#include "main/msg_balance.h"
#include "main/msg_window_bind.h"
#include "main/pt_member.h"
#include "ov01/calc.h"
#include "ov01/unit_cmd.h"
#include "ov01/unit_tbl.h"

#include "zohar/zdbg_cheats.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

/* ov01/calc.c: steps experience counter and level-up growth (not declared in calc.h). */
int x2_calcLvUp(int key, int gain, struct BattleResultRow *row);

#define X2_MEMBER_MIN 1
#define X2_CHAR_MAX 10
#define X2_MEMBER_MAX 15

#define X2_DEBT_MAX 10000000
#define X2_EXP_MAX 99999999
#define X2_PTS_MAX 99999
#define X2_HP_FOOT_MAX 9999
#define X2_HP_ES_MAX 99999
#define X2_EP_MAX 99
#define X2_STAT_PHYS_MAX 999
#define X2_STAT_RATE_MAX 100
#define X2_STAT_AGL_MAX 15
#define X2_STOCK_MAX 3
#define X2_BOOST_PROGRESS_MAX 50

#define X2_CHEAT_QUEUE_CAP 64

typedef enum X2CheatStatKind {
    X2_STAT_MAX_HP = 0,
    X2_STAT_MAX_EP,
    X2_STAT_STR,
    X2_STAT_VIT,
    X2_STAT_EATK,
    X2_STAT_EDEF,
    X2_STAT_DEX,
    X2_STAT_EVA,
    X2_STAT_AGL,
} X2CheatStatKind;

typedef enum X2CheatMutKind {
    X2_MUT_DEBT = 0,
    X2_MUT_EXP,
    X2_MUT_SP,
    X2_MUT_CP,
    X2_MUT_STAT,
    X2_MUT_HEAL_PARTY,
} X2CheatMutKind;

typedef struct X2CheatMutation {
    X2CheatMutKind kind;
    int member_id;
    int stat_kind;
    int64_t delta;
} X2CheatMutation;

static X2CheatMutation s_queue[X2_CHEAT_QUEUE_CAP];
static int s_queue_count;
static bool s_prev_max_stock_in_battle;
static char s_member_names[X2_MEMBER_MAX + 1][64];

static bool values_ready(void) {
    const bool in_results = x2_battle_tools_after_battle() != 0 && x2_gameWork.encounterReaction != -1;
    const bool in_exit_or_over = (x2_gameWork.control & 0x18000000u) != 0;
    return x2_debug_in_game() != 0 && x2_debug_data_ready() != 0 && !in_results && !in_exit_or_over;
}

static bool valid_member_id(int id) {
    return id >= X2_MEMBER_MIN && id <= X2_MEMBER_MAX;
}

static bool valid_char_id(int id) {
    return id >= X2_MEMBER_MIN && id <= X2_CHAR_MAX;
}

static int64_t clamp_i64(int64_t value, int64_t lo, int64_t hi) {
    if (value < lo)
        return lo;
    if (value > hi)
        return hi;
    return value;
}

static bool enqueue_mutation(X2CheatMutKind kind, int member_id, int stat_kind, int64_t delta) {
    if (!values_ready())
        return false;
    if (s_queue_count >= X2_CHEAT_QUEUE_CAP)
        return false;
    s_queue[s_queue_count].kind = kind;
    s_queue[s_queue_count].member_id = member_id;
    s_queue[s_queue_count].stat_kind = stat_kind;
    s_queue[s_queue_count].delta = delta;
    s_queue_count++;
    return true;
}

/* ---- Toggle wrappers ---- */

static bool get_no_damage(void *u) { (void)u; return x2_cheat_no_damage(); }
static void set_no_damage(void *u, bool on) { (void)u; x2_cheat_set_no_damage(on); }

static bool get_infinite_ep(void *u) { (void)u; return x2_cheat_infinite_ep(); }
static void set_infinite_ep(void *u, bool on) { (void)u; x2_cheat_set_infinite_ep(on); }

static bool get_max_boost(void *u) { (void)u; return x2_cheat_max_boost(); }
static void set_max_boost(void *u, bool on) { (void)u; x2_cheat_set_max_boost(on); }

static bool get_max_stock(void *u) { (void)u; return x2_cheat_max_stock(); }
static void set_max_stock(void *u, bool on) { (void)u; x2_cheat_set_max_stock(on); }

static bool get_always_crit(void *u) { (void)u; return x2_cheat_always_crit(); }
static void set_always_crit(void *u, bool on) { (void)u; x2_cheat_set_always_crit(on); }

static bool get_one_hit_kill(void *u) { (void)u; return x2_cheat_one_hit_kill(); }
static void set_one_hit_kill(void *u, bool on) { (void)u; x2_cheat_set_one_hit_kill(on); }

static bool get_anyone_escape(void *u) { (void)u; return x2_cheat_anyone_escape(); }
static void set_anyone_escape(void *u, bool on) { (void)u; x2_cheat_set_anyone_escape(on); }

static bool get_guaranteed_drops(void *u) { (void)u; return x2_cheat_guaranteed_drops(); }
static void set_guaranteed_drops(void *u, bool on) { (void)u; x2_cheat_set_guaranteed_drops(on); }

static bool get_guaranteed_rare_steal(void *u) { (void)u; return x2_cheat_guaranteed_rare_steal(); }
static void set_guaranteed_rare_steal(void *u, bool on) { (void)u; x2_cheat_set_guaranteed_rare_steal(on); }

static bool get_no_item_consume(void *u) { (void)u; return x2_cheat_no_item_consume(); }
static void set_no_item_consume(void *u, bool on) { (void)u; x2_cheat_set_no_item_consume(on); }

static bool get_enemies_ignore(void *u) { (void)u; return x2_cheat_enemies_ignore(); }
static void set_enemies_ignore(void *u, bool on) { (void)u; x2_cheat_set_enemies_ignore(on); }

static bool get_no_encounters(void *u) { (void)u; return x2_cheat_no_encounters(); }
static void set_no_encounters(void *u, bool on) { (void)u; x2_cheat_set_no_encounters(on); }

/* ---- Multiplier wrappers ---- */

static int get_exp_mult(void *u) { (void)u; return x2_cheat_exp_multiplier(); }
static void set_exp_mult(void *u, int v) { (void)u; x2_cheat_set_exp_multiplier(v); }

static int get_sp_mult(void *u) { (void)u; return x2_cheat_sp_multiplier(); }
static void set_sp_mult(void *u, int v) { (void)u; x2_cheat_set_sp_multiplier(v); }

static int get_cp_mult(void *u) { (void)u; return x2_cheat_cp_multiplier(); }
static void set_cp_mult(void *u, int v) { (void)u; x2_cheat_set_cp_multiplier(v); }

/* ---- Availability & member listing ---- */

static const char *values_unavailable(void *user) {
    (void)user;
    if (!values_ready())
        return "cheats.values.unavailable";
    return 0;
}

static void add_member_entry(int id, bool in_party, bool seen[X2_MEMBER_MAX + 1], ZdbgCheatMember *out, int max,
                             int *count) {
    char raw[48];
    const StatBlock *slot;

    if (!valid_member_id(id) || seen[id] || *count >= max)
        return;
    slot = x2_battleSlotGet(id);
    if (slot == 0 || slot->maxHp <= 0)
        return;
    seen[id] = true;
    x2_debug_member_name(id, raw, sizeof(raw));
    if (raw[0] != 0)
        snprintf(s_member_names[id], sizeof(s_member_names[id]), "%s", raw);
    else
        snprintf(s_member_names[id], sizeof(s_member_names[id]), "#%d", id);
    out[*count].id = id;
    out[*count].name = s_member_names[id];
    out[*count].in_party = in_party;
    (*count)++;
}

static int list_members(void *user, ZdbgCheatMember *out, int max) {
    bool seen[X2_MEMBER_MAX + 1];
    int count = 0;
    int i;
    (void)user;

    if (!values_ready() || out == 0 || max <= 0)
        return 0;
    memset(seen, 0, sizeof(seen));

    for (i = 0; i < PARTY_SLOTS; i++) {
        const PartyMember *member = x2_ptState.slots[i];

        if (member != 0)
            add_member_entry(member->id, true, seen, out, max, &count);
    }
    if (x2_battle_tools_in_battle() != 0) {
        BattleUnit **units = 0;
        const int unit_count = x2_unitTblGet(UNIT_SIDE_PLAYER, &units);

        for (i = 0; i < unit_count; i++) {
            if (units[i] != 0 && units[i]->stats != 0)
                add_member_entry(units[i]->stats->key, true, seen, out, max, &count);
        }
    }
    if (count == 0) {
        for (i = X2_MEMBER_MIN; i <= X2_MEMBER_MAX; i++) {
            const StatBlock *slot = x2_battleSlotGet(i);

            if (slot != 0 && slot->key == i && slot->maxHp > 0)
                add_member_entry(i, false, seen, out, max, &count);
        }
    }
    return count;
}

/* ---- Global values (Captain's Debt) ---- */

static bool read_debt(void *user, int64_t *out_value) {
    (void)user;
    if (!values_ready() || out_value == 0)
        return false;
    *out_value = (int64_t)x2_msgBalanceGet();
    return true;
}

static bool adjust_debt(void *user, int64_t delta) {
    (void)user;
    if (delta == 0)
        return false;
    return enqueue_mutation(X2_MUT_DEBT, 0, 0, delta);
}

/* ---- Per-member values (EXP, SP, CP) ---- */

static bool read_exp(void *user, int member_id, int64_t *out_value) {
    const StatBlock *slot;
    const SlotRecord *rec;
    (void)user;

    if (!values_ready() || !valid_member_id(member_id) || out_value == 0)
        return false;
    slot = x2_battleSlotGet(member_id);
    rec = x2_slotRecordByIndex(member_id);
    if (slot == 0 || rec == 0)
        return false;
    *out_value = (int64_t)rec->expGain;
    return true;
}

static bool adjust_exp(void *user, int member_id, int64_t delta) {
    (void)user;
    if (!valid_member_id(member_id) || delta <= 0)
        return false;
    return enqueue_mutation(X2_MUT_EXP, member_id, 0, delta);
}

static bool read_sp(void *user, int member_id, int64_t *out_value) {
    const SlotRecord *rec;
    (void)user;

    /* E.S. units (11..15) do not use character Skill Points. */
    if (!values_ready() || !valid_char_id(member_id) || out_value == 0)
        return false;
    rec = x2_slotRecordByIndex(member_id);
    if (rec == 0)
        return false;
    *out_value = (int64_t)rec->skillPointsGain;
    return true;
}

static bool adjust_sp(void *user, int member_id, int64_t delta) {
    (void)user;
    if (!valid_char_id(member_id) || delta == 0)
        return false;
    return enqueue_mutation(X2_MUT_SP, member_id, 0, delta);
}

static bool read_cp(void *user, int member_id, int64_t *out_value) {
    const SlotRecord *rec;
    (void)user;

    /* E.S. units (11..15) do not use character Class Points. */
    if (!values_ready() || !valid_char_id(member_id) || out_value == 0)
        return false;
    rec = x2_slotRecordByIndex(member_id);
    if (rec == 0)
        return false;
    *out_value = (int64_t)rec->classPointsGain;
    return true;
}

static bool adjust_cp(void *user, int member_id, int64_t delta) {
    (void)user;
    if (!valid_char_id(member_id) || delta == 0)
        return false;
    return enqueue_mutation(X2_MUT_CP, member_id, 0, delta);
}

/* ---- Base stats ---- */

static int stat_max_for_member(X2CheatStatKind kind, int member_id) {
    switch (kind) {
    case X2_STAT_MAX_HP: return member_id > X2_CHAR_MAX ? X2_HP_ES_MAX : X2_HP_FOOT_MAX;
    case X2_STAT_MAX_EP: return X2_EP_MAX;
    case X2_STAT_STR:
    case X2_STAT_VIT:
    case X2_STAT_EATK:
    case X2_STAT_EDEF: return X2_STAT_PHYS_MAX;
    case X2_STAT_DEX:
    case X2_STAT_EVA: return X2_STAT_RATE_MAX;
    case X2_STAT_AGL: return X2_STAT_AGL_MAX;
    }
    return 1;
}

static int read_stat_field(const StatBlock *block, X2CheatStatKind kind) {
    switch (kind) {
    case X2_STAT_MAX_HP: return (int)block->maxHp;
    case X2_STAT_MAX_EP: return (int)block->maxEp;
    case X2_STAT_STR: return (int)block->physAttack;
    case X2_STAT_VIT: return (int)block->physDefence;
    case X2_STAT_EATK: return (int)block->magAttack;
    case X2_STAT_EDEF: return (int)block->magDefence;
    case X2_STAT_DEX: return (int)block->hitRate;
    case X2_STAT_EVA: return (int)block->evadeRate;
    case X2_STAT_AGL: return (int)block->valueBias;
    }
    return 0;
}

static void write_stat_field(StatBlock *block, X2CheatStatKind kind, int value, bool clamp_cur) {
    switch (kind) {
    case X2_STAT_MAX_HP:
        block->maxHp = value;
        if (clamp_cur && block->hp > value)
            block->hp = value;
        break;
    case X2_STAT_MAX_EP:
        block->maxEp = (short)value;
        if (clamp_cur && block->ep > value)
            block->ep = (short)value;
        break;
    case X2_STAT_STR: block->physAttack = (short)value; break;
    case X2_STAT_VIT: block->physDefence = (short)value; break;
    case X2_STAT_EATK: block->magAttack = (short)value; break;
    case X2_STAT_EDEF: block->magDefence = (short)value; break;
    case X2_STAT_DEX: block->hitRate = (signed char)value; break;
    case X2_STAT_EVA: block->evadeRate = (signed char)value; break;
    case X2_STAT_AGL: block->valueBias = (signed char)value; break;
    }
}

static bool read_stat_generic(int member_id, X2CheatStatKind kind, int *out_value) {
    const StatBlock *slot;

    if (!values_ready() || !valid_member_id(member_id) || out_value == 0)
        return false;
    slot = x2_battleSlotGet(member_id);
    if (slot == 0)
        return false;
    *out_value = read_stat_field(slot, kind);
    return true;
}

static bool adjust_stat_generic(int member_id, X2CheatStatKind kind, int delta) {
    if (!valid_member_id(member_id) || delta == 0)
        return false;
    return enqueue_mutation(X2_MUT_STAT, member_id, (int)kind, (int64_t)delta);
}

#define DEFINE_STAT_CALLBACKS(NAME, KIND)                                                                              \
    static bool read_stat_##NAME(void *u, int id, int *out) {                                                          \
        (void)u;                                                                                                       \
        return read_stat_generic(id, KIND, out);                                                                       \
    }                                                                                                                  \
    static bool adjust_stat_##NAME(void *u, int id, int delta) {                                                       \
        (void)u;                                                                                                       \
        return adjust_stat_generic(id, KIND, delta);                                                                   \
    }

DEFINE_STAT_CALLBACKS(max_hp, X2_STAT_MAX_HP)
DEFINE_STAT_CALLBACKS(max_ep, X2_STAT_MAX_EP)
DEFINE_STAT_CALLBACKS(str, X2_STAT_STR)
DEFINE_STAT_CALLBACKS(vit, X2_STAT_VIT)
DEFINE_STAT_CALLBACKS(eatk, X2_STAT_EATK)
DEFINE_STAT_CALLBACKS(edef, X2_STAT_EDEF)
DEFINE_STAT_CALLBACKS(dex, X2_STAT_DEX)
DEFINE_STAT_CALLBACKS(eva, X2_STAT_EVA)
DEFINE_STAT_CALLBACKS(agl, X2_STAT_AGL)

static bool request_heal_party(void *user) {
    (void)user;
    return enqueue_mutation(X2_MUT_HEAL_PARTY, 0, 0, 0);
}

/* ---- Mutation execution (main_turn) ---- */

static void apply_exp_mutation(int member_id, int64_t delta) {
    StatBlock *slot = x2_battleSlotGet(member_id);
    SlotRecord *rec = x2_slotRecordByIndex(member_id);
    struct BattleResultRow row;
    int64_t next_exp;
    int gain;
    int before_max_hp, before_max_ep, before_str, before_vit, before_eatk, before_edef, before_dex, before_eva;

    if (slot == 0 || rec == 0 || delta <= 0)
        return;

    next_exp = clamp_i64((int64_t)rec->expGain + delta, 0, X2_EXP_MAX);
    gain = (int)(next_exp - (int64_t)rec->expGain);
    rec->expGain = (int)next_exp;
    if (gain <= 0) {
        if (slot->expLevel >= 99 && rec->expCounter < 0)
            rec->expCounter = 0;
        return;
    }

    before_max_hp = (int)slot->maxHp;
    before_max_ep = (int)slot->maxEp;
    before_str = (int)slot->physAttack;
    before_vit = (int)slot->physDefence;
    before_eatk = (int)slot->magAttack;
    before_edef = (int)slot->magDefence;
    before_dex = (int)slot->hitRate;
    before_eva = (int)slot->evadeRate;

    memset(&row, 0, sizeof(row));
    x2_calcLvUp(member_id, gain, &row);
    {
        const int hp_cap = stat_max_for_member(X2_STAT_MAX_HP, member_id);
        if (slot->maxHp > hp_cap)
            slot->maxHp = hp_cap;
    }
    if (slot->expLevel >= 99 && rec->expCounter < 0)
        rec->expCounter = 0;

    if (x2_battle_tools_in_battle() != 0) {
        StatBlock *live = x2_battleEntryFindByKey(member_id);

        if (live != 0) {
            const int hp_cap = stat_max_for_member(X2_STAT_MAX_HP, member_id);

            live->expLevel = slot->expLevel;
            write_stat_field(live, X2_STAT_MAX_HP,
                             (int)clamp_i64((int64_t)live->maxHp + ((int)slot->maxHp - before_max_hp), 1, hp_cap),
                             true);
            write_stat_field(live, X2_STAT_MAX_EP,
                             (int)clamp_i64((int64_t)live->maxEp + ((int)slot->maxEp - before_max_ep), 1, X2_EP_MAX),
                             true);
            write_stat_field(
                live, X2_STAT_STR,
                (int)clamp_i64((int64_t)live->physAttack + ((int)slot->physAttack - before_str), 1, X2_STAT_PHYS_MAX),
                true);
            write_stat_field(live, X2_STAT_VIT,
                             (int)clamp_i64((int64_t)live->physDefence + ((int)slot->physDefence - before_vit), 1,
                                            X2_STAT_PHYS_MAX),
                             true);
            write_stat_field(
                live, X2_STAT_EATK,
                (int)clamp_i64((int64_t)live->magAttack + ((int)slot->magAttack - before_eatk), 1, X2_STAT_PHYS_MAX),
                true);
            write_stat_field(
                live, X2_STAT_EDEF,
                (int)clamp_i64((int64_t)live->magDefence + ((int)slot->magDefence - before_edef), 1, X2_STAT_PHYS_MAX),
                true);
            write_stat_field(
                live, X2_STAT_DEX,
                (int)clamp_i64((int64_t)live->hitRate + ((int)slot->hitRate - before_dex), 1, X2_STAT_RATE_MAX), true);
            write_stat_field(
                live, X2_STAT_EVA,
                (int)clamp_i64((int64_t)live->evadeRate + ((int)slot->evadeRate - before_eva), 1, X2_STAT_RATE_MAX),
                true);
        }
    }
}

static void apply_stat_mutation(int member_id, X2CheatStatKind kind, int64_t delta) {
    StatBlock *slot = x2_battleSlotGet(member_id);
    int max_val, old_val, new_val, applied_delta;

    if (slot == 0)
        return;
    max_val = stat_max_for_member(kind, member_id);
    old_val = read_stat_field(slot, kind);
    new_val = (int)clamp_i64((int64_t)old_val + delta, 1, max_val);
    applied_delta = new_val - old_val;
    write_stat_field(slot, kind, new_val, false);
    if (kind == X2_STAT_MAX_HP || kind == X2_STAT_MAX_EP)
        (void)x2_calcTotalParaMenu(member_id);

    if (x2_battle_tools_in_battle() != 0) {
        StatBlock *live = x2_battleEntryFindByKey(member_id);

        if (live != 0) {
            const int live_old = read_stat_field(live, kind);
            const int live_new = (int)clamp_i64((int64_t)live_old + applied_delta, 1, max_val);

            write_stat_field(live, kind, live_new, true);
        }
    }
}

static bool live_unit_is_down(const StatBlock *live) {
    BattleUnit **units = 0;
    const int count = x2_unitTblGet(UNIT_SIDE_PLAYER, &units);
    int i;

    for (i = 0; i < count; i++) {
        if (units[i] != 0 && units[i]->stats == live && (units[i]->flags & UNIT_FLAG_DOWN) != 0)
            return true;
    }
    return false;
}

static void heal_member_slot(int id) {
    StatBlock *held;
    StatBlock *total;

    if (!valid_member_id(id))
        return;
    held = x2_battleSlotGet(id);
    total = x2_calcTotalParaMenu(id);
    if (held != 0 && total != 0) {
        held->hp = total->maxHp;
        held->ep = total->maxEp;
    }
}

static void apply_heal_party(void) {
    bool healed[X2_MEMBER_MAX + 1];
    int i;

    memset(healed, 0, sizeof(healed));
    for (i = 0; i < PARTY_SLOTS; i++) {
        const PartyMember *member = x2_ptState.slots[i];

        if (member != 0 && valid_member_id(member->id) && !healed[member->id]) {
            heal_member_slot(member->id);
            healed[member->id] = true;
        }
    }
    if (x2_battle_tools_in_battle() != 0) {
        BattleUnit **units = 0;
        const int count = x2_unitTblGet(UNIT_SIDE_PLAYER, &units);

        for (i = 0; i < count; i++) {
            BattleUnit *u = units[i];

            if (u == 0 || u->stats == 0)
                continue;
            if (valid_member_id(u->stats->key) && !healed[u->stats->key]) {
                heal_member_slot(u->stats->key);
                healed[u->stats->key] = true;
            }
            if ((u->flags & UNIT_FLAG_DOWN) == 0 && u->stats->hp > 0) {
                u->stats->hp = u->stats->maxHp;
                u->stats->ep = u->stats->maxEp;
            }
        }
        for (i = X2_MEMBER_MIN; i <= X2_MEMBER_MAX; i++) {
            StatBlock *live = x2_battleEntryFindByKey(i);

            if (live == 0)
                continue;
            if (!healed[i]) {
                heal_member_slot(i);
                healed[i] = true;
            }
            if (live->hp > 0 && !live_unit_is_down(live)) {
                live->hp = live->maxHp;
                live->ep = live->maxEp;
            }
        }
    }
}

static void apply_mutation(const X2CheatMutation *m) {
    switch (m->kind) {
    case X2_MUT_DEBT: {
        const int64_t next = clamp_i64((int64_t)x2_msgBalanceGet() + m->delta, 0, X2_DEBT_MAX);
        x2_msgBalanceSet((int)next);
        x2_msgResetBalances(0);
        break;
    }
    case X2_MUT_EXP:
        apply_exp_mutation(m->member_id, m->delta);
        break;
    case X2_MUT_SP:
        if (valid_char_id(m->member_id)) {
            SlotRecord *rec = x2_slotRecordByIndex(m->member_id);
            if (rec != 0)
                rec->skillPointsGain = (int)clamp_i64((int64_t)rec->skillPointsGain + m->delta, 0, X2_PTS_MAX);
        }
        break;
    case X2_MUT_CP:
        if (valid_char_id(m->member_id)) {
            SlotRecord *rec = x2_slotRecordByIndex(m->member_id);
            if (rec != 0)
                rec->classPointsGain = (int)clamp_i64((int64_t)rec->classPointsGain + m->delta, 0, X2_PTS_MAX);
        }
        break;
    case X2_MUT_STAT:
        apply_stat_mutation(m->member_id, (X2CheatStatKind)m->stat_kind, m->delta);
        break;
    case X2_MUT_HEAL_PARTY:
        apply_heal_party();
        break;
    }
}

static void cheats_turn_impl(void) {
    const bool in_battle = x2_battle_tools_in_battle() != 0;
    const bool max_stock_active = in_battle && x2_cheat_max_stock();
    int i;

    if (!x2_debug_in_game()) {
        s_queue_count = 0;
        s_prev_max_stock_in_battle = false;
        return;
    }
    if (!values_ready()) {
        s_prev_max_stock_in_battle = max_stock_active;
        return;
    }

    for (i = 0; i < s_queue_count; i++)
        apply_mutation(&s_queue[i]);
    s_queue_count = 0;

    if (in_battle) {
        if (x2_cheat_max_boost()) {
            struct BoostGauge *gauge = x2_boostGaugeSelect(0);

            if (gauge != 0) {
                gauge->stock = gauge->maxStock;
                gauge->progress = X2_BOOST_PROGRESS_MAX;
            }
        }
        /* Top up Stock and E.S. energy once when max_stock is toggled on mid-battle,
         * including benched (battleEntryPoolA) and downed units so Double Techs work after swap/revive,
         * without freezing stockCount mid-combo on subsequent frames. */
        if (max_stock_active && !s_prev_max_stock_in_battle) {
            BattleUnit **units = 0;
            const int count = x2_unitTblGet(UNIT_SIDE_PLAYER, &units);

            for (i = 0; i < count; i++) {
                if (units[i] != 0 && units[i]->stats != 0) {
                    units[i]->stats->stockCount = X2_STOCK_MAX;
                    units[i]->stats->esEnergy = units[i]->stats->esEnergyMax;
                }
            }
            for (i = X2_MEMBER_MIN; i <= X2_MEMBER_MAX; i++) {
                StatBlock *live = x2_battleEntryFindByKey(i);

                if (live != 0) {
                    live->stockCount = X2_STOCK_MAX;
                    live->esEnergy = live->esEnergyMax;
                }
            }
        }
    }
    s_prev_max_stock_in_battle = max_stock_active;
}

/* ---- Backend descriptor tables ---- */

static const ZdbgCheatToggle kToggles[] = {
    {"no_damage", "cheats.toggle.no_damage", "cheats.toggle.no_damage.help", ZDBG_CHEAT_COMBAT, get_no_damage,
     set_no_damage},
    {"infinite_ep", "cheats.toggle.infinite_ep", "cheats.toggle.infinite_ep.help", ZDBG_CHEAT_COMBAT, get_infinite_ep,
     set_infinite_ep},
    {"max_boost", "cheats.toggle.max_boost", "cheats.toggle.max_boost.help", ZDBG_CHEAT_COMBAT, get_max_boost,
     set_max_boost},
    {"max_stock", "cheats.toggle.max_stock", "cheats.toggle.max_stock.help", ZDBG_CHEAT_COMBAT, get_max_stock,
     set_max_stock},
    {"always_crit", "cheats.toggle.always_crit", "cheats.toggle.always_crit.help", ZDBG_CHEAT_COMBAT, get_always_crit,
     set_always_crit},
    {"one_hit_kill", "cheats.toggle.one_hit_kill", "cheats.toggle.one_hit_kill.help", ZDBG_CHEAT_COMBAT,
     get_one_hit_kill, set_one_hit_kill},
    {"anyone_escape", "cheats.toggle.anyone_escape", "cheats.toggle.anyone_escape.help", ZDBG_CHEAT_COMBAT,
     get_anyone_escape, set_anyone_escape},
    {"guaranteed_drops", "cheats.toggle.guaranteed_drops", "cheats.toggle.guaranteed_drops.help", ZDBG_CHEAT_LOOT,
     get_guaranteed_drops, set_guaranteed_drops},
    {"guaranteed_rare_steal", "cheats.toggle.guaranteed_rare_steal", "cheats.toggle.guaranteed_rare_steal.help",
     ZDBG_CHEAT_LOOT, get_guaranteed_rare_steal, set_guaranteed_rare_steal},
    {"no_item_consume", "cheats.toggle.no_item_consume", "cheats.toggle.no_item_consume.help", ZDBG_CHEAT_LOOT,
     get_no_item_consume, set_no_item_consume},
    {"enemies_ignore", "cheats.toggle.enemies_ignore", "cheats.toggle.enemies_ignore.help", ZDBG_CHEAT_FIELD,
     get_enemies_ignore, set_enemies_ignore},
    {"no_encounters", "cheats.toggle.no_encounters", "cheats.toggle.no_encounters.help", ZDBG_CHEAT_FIELD,
     get_no_encounters, set_no_encounters},
};

static const ZdbgCheatMultiplier kMultipliers[] = {
    {"exp", "cheats.mult.exp", "cheats.mult.exp.help", 1, 10, get_exp_mult, set_exp_mult},
    {"sp", "cheats.mult.sp", "cheats.mult.sp.help", 1, 10, get_sp_mult, set_sp_mult},
    {"cp", "cheats.mult.cp", "cheats.mult.cp.help", 1, 10, get_cp_mult, set_cp_mult},
};

static const ZdbgCheatGlobalValue kGlobals[] = {
    {"debt", "cheats.value.debt", "cheats.value.debt.help", 0, X2_DEBT_MAX, 10000, read_debt, adjust_debt},
};

static const ZdbgCheatMemberValue kMemberValues[] = {
    {"exp", "cheats.value.exp", "cheats.value.exp.help", true, 0, X2_EXP_MAX, 1000, read_exp, adjust_exp},
    {"sp", "cheats.value.sp", 0, false, 0, X2_PTS_MAX, 100, read_sp, adjust_sp},
    {"cp", "cheats.value.cp", 0, false, 0, X2_PTS_MAX, 100, read_cp, adjust_cp},
};

static const ZdbgCheatStat kStats[] = {
    {"max_hp", "cheats.stat.max_hp", 1, X2_HP_ES_MAX, 100, read_stat_max_hp, adjust_stat_max_hp},
    {"max_ep", "cheats.stat.max_ep", 1, X2_EP_MAX, 10, read_stat_max_ep, adjust_stat_max_ep},
    {"str", "cheats.stat.str", 1, X2_STAT_PHYS_MAX, 10, read_stat_str, adjust_stat_str},
    {"vit", "cheats.stat.vit", 1, X2_STAT_PHYS_MAX, 10, read_stat_vit, adjust_stat_vit},
    {"eatk", "cheats.stat.eatk", 1, X2_STAT_PHYS_MAX, 10, read_stat_eatk, adjust_stat_eatk},
    {"edef", "cheats.stat.edef", 1, X2_STAT_PHYS_MAX, 10, read_stat_edef, adjust_stat_edef},
    {"dex", "cheats.stat.dex", 1, X2_STAT_RATE_MAX, 5, read_stat_dex, adjust_stat_dex},
    {"eva", "cheats.stat.eva", 1, X2_STAT_RATE_MAX, 5, read_stat_eva, adjust_stat_eva},
    {"agl", "cheats.stat.agl", 1, X2_STAT_AGL_MAX, 1, read_stat_agl, adjust_stat_agl},
};

static const ZdbgCheatsBackend kBackend = {
    .panel_id = "x2.cheats",
    .title_key = "cheats.panel.title",
    .help_key = "cheats.panel.help",
    .user = 0,
    .toggles = kToggles,
    .toggle_count = (int)(sizeof(kToggles) / sizeof(kToggles[0])),
    .multipliers = kMultipliers,
    .multiplier_count = (int)(sizeof(kMultipliers) / sizeof(kMultipliers[0])),
    .values_unavailable = values_unavailable,
    .globals = kGlobals,
    .global_count = (int)(sizeof(kGlobals) / sizeof(kGlobals[0])),
    .list_members = list_members,
    .member_values = kMemberValues,
    .member_value_count = (int)(sizeof(kMemberValues) / sizeof(kMemberValues[0])),
    .stats = kStats,
    .stat_count = (int)(sizeof(kStats) / sizeof(kStats[0])),
    .heal_available = 0,
    .heal_party = request_heal_party,
};

const struct ZdbgCheatsBackend *x2_cheats_backend(void) {
    return &kBackend;
}

void x2_cheats_register(void) {
    x2_cheats_reset();
    s_queue_count = 0;
    s_prev_max_stock_in_battle = false;
    x2_cheats_set_turn_hook(cheats_turn_impl);
    zdbg_cheats_register(&kBackend);
}
