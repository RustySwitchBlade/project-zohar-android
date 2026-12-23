/* Episode III Cheats panel backend and main-turn mutation queue (x3_cheats.h). */
#include "x3_cheats.h"

#include "x3_debug_data.h"
#include "x3_debug_panels.h"
#include "x3_debug_tools.h"
#include "x3_overlay.h"
#include "main/battle_shared.h"
#include "main/gameLoop.h"
#include "main/gameLoopRuntime.h"
#include "main/hudSequence.h"
#include "main/partyRoster.h"
#include "main/xgl_cd.h"
#include "ov02/battle_unit_slots.h"
#include "ov02/calc.h"
#include "ov02/exp_record.h"
#include "ov02/robo.h"
#include "ov02/robo_battle.h"
#include "ov02/robo_battle_table.h"
#include "ov02/robo_menu.h"
#include "ov02/unit_tbl.h"

#include "zohar/zdbg_cheats.h"

#include <stdio.h>
#include <string.h>

/* Defined in ov02/calc_hit.c and main/battleResultScreen.c. */
void x3_battleEntriesResetToMax(s32 reserved0, s32 reserved1);
int x3_battleResultIsActive(void);

#define X3_CHEAT_CHAR_FIRST 1
#define X3_CHEAT_CHAR_LAST 10
#define X3_CHEAT_ES_FIRST 13
#define X3_CHEAT_ES_LAST 16

#define X3_CHEAT_GOLD_MAX 99999999
#define X3_CHEAT_EXP_STEP_MAX 26000000
#define X3_CHEAT_CHAR_HP_MAX 9999
#define X3_CHEAT_ES_HP_MAX 99999

#define X3_CHEAT_QUEUE_CAPACITY 64

typedef enum CheatStatId {
    CHEAT_STAT_MAX_HP = 0,
    CHEAT_STAT_MAX_EP,
    CHEAT_STAT_STR,
    CHEAT_STAT_VIT,
    CHEAT_STAT_EATK,
    CHEAT_STAT_EDEF,
    CHEAT_STAT_DEX,
    CHEAT_STAT_EVA,
    CHEAT_STAT_AGL,
    CHEAT_STAT_COUNT
} CheatStatId;

typedef enum CheatMutKind {
    CHEAT_MUT_GOLD = 0,
    CHEAT_MUT_EXP,
    CHEAT_MUT_SP,
    CHEAT_MUT_STAT,
    CHEAT_MUT_HEAL_PARTY
} CheatMutKind;

typedef struct CheatMutation {
    CheatMutKind kind;
    int member_id;
    CheatStatId stat;
    int64_t delta;
} CheatMutation;

static CheatMutation s_queue[X3_CHEAT_QUEUE_CAPACITY];
static int s_queue_head;
static int s_queue_tail;
static int s_queue_count;
static int s_queue_lock;

static void queue_lock(void) {
    while (__atomic_exchange_n(&s_queue_lock, 1, __ATOMIC_ACQUIRE) != 0) {
    }
}

static void queue_unlock(void) {
    __atomic_store_n(&s_queue_lock, 0, __ATOMIC_RELEASE);
}

static bool queue_push(const CheatMutation *mut) {
    bool ok = false;

    queue_lock();
    if (s_queue_count < X3_CHEAT_QUEUE_CAPACITY) {
        s_queue[s_queue_tail] = *mut;
        s_queue_tail = (s_queue_tail + 1) % X3_CHEAT_QUEUE_CAPACITY;
        s_queue_count++;
        ok = true;
    }
    queue_unlock();
    return ok;
}

static bool queue_pop(CheatMutation *out) {
    bool ok = false;

    queue_lock();
    if (s_queue_count > 0) {
        *out = s_queue[s_queue_head];
        s_queue_head = (s_queue_head + 1) % X3_CHEAT_QUEUE_CAPACITY;
        s_queue_count--;
        ok = true;
    }
    queue_unlock();
    return ok;
}

static bool member_is_char(int id) {
    return id >= X3_CHEAT_CHAR_FIRST && id <= X3_CHEAT_CHAR_LAST;
}

static bool member_is_es(int id) {
    return id >= X3_CHEAT_ES_FIRST && id <= X3_CHEAT_ES_LAST;
}

static bool member_is_valid(int id) {
    return member_is_char(id) || member_is_es(id);
}

static bool cheats_values_ready(void) {
    if (!x3_debug_in_game() || !x3_debug_data_ready())
        return false;
    if (x3_overlay_current() != OVERLAY_BATTLE)
        return false;
    if ((GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_FRAME_ENABLED) == 0 ||
        (GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_ABORT) != 0)
        return false;
    if (x3_battleResultIsActive())
        return false;
    return true;
}

static const char *values_unavailable(void *user) {
    (void)user;
    return cheats_values_ready() ? 0 : "cheats.values.unavailable";
}

/* ---- Stat helpers ---- */

static int stat_max_for_member(CheatStatId stat, int member_id) {
    switch (stat) {
    case CHEAT_STAT_MAX_HP: return member_is_es(member_id) ? X3_CHEAT_ES_HP_MAX : X3_CHEAT_CHAR_HP_MAX;
    case CHEAT_STAT_MAX_EP:
    case CHEAT_STAT_STR:
    case CHEAT_STAT_VIT:
    case CHEAT_STAT_EATK:
    case CHEAT_STAT_EDEF: return STAT_MAX;
    case CHEAT_STAT_DEX:
    case CHEAT_STAT_EVA:
    case CHEAT_STAT_AGL: return PERCENT_MAX;
    default: return STAT_MAX;
    }
}

static int stat_read_from_block(const BattleStats *stats, CheatStatId stat) {
    switch (stat) {
    case CHEAT_STAT_MAX_HP: return stats->maxHp;
    case CHEAT_STAT_MAX_EP: return stats->maxEp;
    case CHEAT_STAT_STR: return stats->physAttack;
    case CHEAT_STAT_VIT: return stats->physDefence;
    case CHEAT_STAT_EATK: return stats->magAttack;
    case CHEAT_STAT_EDEF: return stats->magDefence;
    case CHEAT_STAT_DEX: return stats->hitRate;
    case CHEAT_STAT_EVA: return stats->evadeRate;
    case CHEAT_STAT_AGL: return stats->speed;
    default: return 0;
    }
}

static void stat_write_to_block(BattleStats *stats, CheatStatId stat, int value) {
    switch (stat) {
    case CHEAT_STAT_MAX_HP:
        stats->maxHp = value;
        if (stats->hp > stats->maxHp)
            stats->hp = stats->maxHp;
        break;
    case CHEAT_STAT_MAX_EP:
        stats->maxEp = (short)value;
        if (stats->ep > stats->maxEp)
            stats->ep = stats->maxEp;
        break;
    case CHEAT_STAT_STR: stats->physAttack = (short)value; break;
    case CHEAT_STAT_VIT: stats->physDefence = (short)value; break;
    case CHEAT_STAT_EATK: stats->magAttack = (short)value; break;
    case CHEAT_STAT_EDEF: stats->magDefence = (short)value; break;
    case CHEAT_STAT_DEX: stats->hitRate = (signed char)value; break;
    case CHEAT_STAT_EVA: stats->evadeRate = (signed char)value; break;
    case CHEAT_STAT_AGL: stats->speed = (signed char)value; break;
    default: break;
    }
}

static int clamp_i64_range(int64_t value, int min_v, int max_v) {
    if (value < min_v)
        return min_v;
    if (value > max_v)
        return max_v;
    return (int)value;
}

static void apply_stat_delta_to_block(BattleStats *stats, CheatStatId stat, int member_id, int delta) {
    const int max_v = stat_max_for_member(stat, member_id);
    const int cur = stat_read_from_block(stats, stat);
    const int next = clamp_i64_range((int64_t)cur + (int64_t)delta, 1, max_v);

    stat_write_to_block(stats, stat, next);
}

static bool stat_ptr_seen(BattleStats *const *seen, int count, const BattleStats *ptr) {
    int i;

    for (i = 0; i < count; i++) {
        if (seen[i] == ptr)
            return true;
    }
    return false;
}

static bool es_battle_hud_active(void) {
    return (x3_gBattleRequest.battleFlags & 1) != 0 && x3_gMainGlobals[0].sequenceEnable != 0 &&
           (x3_gMainGlobals[0].sequenceFlags & 8) != 0;
}

static void sync_live_battle_stat(int member_id, CheatStatId stat, int actual_delta) {
    BattleStats *synced[16];
    int synced_count = 0;
    BattleUnit **units = 0;
    BattleStats *pool;
    int count;
    int i;
    bool es_updated = false;

    if (!x3_debug_in_battle() || actual_delta == 0)
        return;

    count = x3_unitTblGet(0, &units);
    for (i = 0; i < count; i++) {
        BattleUnit *u = units[i];

        if (!u || !u->stats || u->stats->lookupKey != member_id)
            continue;
        if (!stat_ptr_seen(synced, synced_count, u->stats)) {
            apply_stat_delta_to_block(u->stats, stat, member_id, actual_delta);
            if (synced_count < (int)(sizeof(synced) / sizeof(synced[0])))
                synced[synced_count++] = u->stats;
        }
    }

    for (i = 0; i < ROBO_BATTLE_PLAYER_COUNT; i++) {
        BattleActor *actor = x3_roboBattleUnitGet((u32)i, __FILE__, __LINE__);

        if (!actor || !x3_battleActorHasUnitHandle(actor) || actor->battleKey != member_id)
            continue;
        if (!actor->battleUnit || !actor->battleUnit->stats)
            continue;
        if (!stat_ptr_seen(synced, synced_count, actor->battleUnit->stats)) {
            apply_stat_delta_to_block(actor->battleUnit->stats, stat, member_id, actual_delta);
            if (synced_count < (int)(sizeof(synced) / sizeof(synced[0])))
                synced[synced_count++] = actor->battleUnit->stats;
        }
        es_updated = true;
    }

    pool = x3_battleEntryFindByKey(member_id);
    if (pool && !stat_ptr_seen(synced, synced_count, pool)) {
        apply_stat_delta_to_block(pool, stat, member_id, actual_delta);
        if (synced_count < (int)(sizeof(synced) / sizeof(synced[0])))
            synced[synced_count++] = pool;
    }

    if (es_updated && es_battle_hud_active())
        x3_publishEntryRecords();
}

/* ---- Execution on main turn ---- */

static void apply_mutation(const CheatMutation *mut) {
    switch (mut->kind) {
    case CHEAT_MUT_GOLD: {
        int64_t cur = (int64_t)x3_itemCountGet(INVENTORY_KIND_MONEY, 0);
        int64_t next = cur + mut->delta;

        if (next < 0)
            next = 0;
        if (next > X3_CHEAT_GOLD_MAX)
            next = X3_CHEAT_GOLD_MAX;
        x3_itemCountSet(INVENTORY_KIND_MONEY, 0, (s32)next);
        break;
    }
    case CHEAT_MUT_EXP: {
        BattleStats *slot;
        int before[CHEAT_STAT_COUNT];
        int before_crit;
        int before_break;
        int start_lv;
        int gained;
        int lv;
        int i;
        int64_t add = mut->delta;

        if (!member_is_char(mut->member_id) || add <= 0)
            break;
        if (add > X3_CHEAT_EXP_STEP_MAX)
            add = X3_CHEAT_EXP_STEP_MAX;
        slot = x3_battleEntrySlot(mut->member_id);
        if (!slot)
            break;
        for (i = 0; i < CHEAT_STAT_COUNT; i++)
            before[i] = stat_read_from_block(slot, (CheatStatId)i);
        before_crit = (int)(s8)slot->critRate;
        before_break = (int)slot->maxBreak;
        start_lv = (int)(u8)slot->expLevel;
        gained = x3_expAdd(mut->member_id, (s32)add);
        for (lv = start_lv + 1; lv <= start_lv + gained; lv++)
            x3_groupEntryApply(mut->member_id, lv);
        if (gained > 0 && x3_debug_in_battle()) {
            BattleStats *synced_exp[8];
            int synced_exp_count = 0;
            BattleUnit **units = 0;
            BattleStats *pool;
            int count = x3_unitTblGet(0, &units);
            const int d_crit = (int)(s8)slot->critRate - before_crit;
            const int d_break = (int)slot->maxBreak - before_break;

            for (i = 0; i < count; i++) {
                BattleUnit *u = units[i];

                if (u && u->stats && u->stats->lookupKey == mut->member_id &&
                    !stat_ptr_seen(synced_exp, synced_exp_count, u->stats)) {
                    u->stats->expLevel = slot->expLevel;
                    if (d_crit != 0)
                        u->stats->critRate = (s8)clamp_i64_range((int64_t)u->stats->critRate + d_crit, 0, PERCENT_MAX);
                    if (d_break != 0)
                        u->stats->maxBreak = (s16)clamp_i64_range((int64_t)u->stats->maxBreak + d_break, 1, STAT_MAX);
                    if (synced_exp_count < (int)(sizeof(synced_exp) / sizeof(synced_exp[0])))
                        synced_exp[synced_exp_count++] = u->stats;
                }
            }
            pool = x3_battleEntryFindByKey(mut->member_id);
            if (pool && !stat_ptr_seen(synced_exp, synced_exp_count, pool)) {
                pool->expLevel = slot->expLevel;
                if (d_crit != 0)
                    pool->critRate = (s8)clamp_i64_range((int64_t)pool->critRate + d_crit, 0, PERCENT_MAX);
                if (d_break != 0)
                    pool->maxBreak = (s16)clamp_i64_range((int64_t)pool->maxBreak + d_break, 1, STAT_MAX);
            }
            for (i = 0; i < CHEAT_STAT_COUNT; i++) {
                const int after = stat_read_from_block(slot, (CheatStatId)i);
                if (after != before[i])
                    sync_live_battle_stat(mut->member_id, (CheatStatId)i, after - before[i]);
            }
        }
        break;
    }
    case CHEAT_MUT_SP: {
        ExpRecord *rec;
        int64_t cur;
        int64_t next;

        if (!member_is_char(mut->member_id))
            break;
        rec = x3_expRecordGet(mut->member_id);
        if (!rec)
            break;
        cur = (int64_t)rec->skillPoints;
        next = cur + mut->delta;
        if (next < 0)
            next = 0;
        if (next > EXP_POINTS_MAX)
            next = EXP_POINTS_MAX;
        x3_skillPointsAdd(mut->member_id, (s32)(next - cur));
        break;
    }
    case CHEAT_MUT_STAT: {
        BattleStats *slot;
        int max_v;
        int old_v;
        int new_v;
        int actual_delta;

        if (!member_is_valid(mut->member_id))
            break;
        slot = x3_battleEntrySlot(mut->member_id);
        if (!slot)
            break;
        if (member_is_es(mut->member_id) &&
            ((mut->stat == CHEAT_STAT_MAX_HP && slot->frame != 0) ||
             (mut->stat == CHEAT_STAT_MAX_EP && slot->generator != 0)))
            break;
        max_v = stat_max_for_member(mut->stat, mut->member_id);
        old_v = stat_read_from_block(slot, mut->stat);
        new_v = clamp_i64_range((int64_t)old_v + mut->delta, 1, max_v);
        actual_delta = new_v - old_v;
        switch (mut->stat) {
        case CHEAT_STAT_MAX_HP: slot->maxHp = new_v; break;
        case CHEAT_STAT_MAX_EP: slot->maxEp = (short)new_v; break;
        default: stat_write_to_block(slot, mut->stat, new_v); break;
        }
        /* Clamp persistent hp/ep against true equipment+skill-adjusted maxima. */
        if (mut->stat == CHEAT_STAT_MAX_HP || mut->stat == CHEAT_STAT_MAX_EP)
            (void)x3_unitGetValueById(mut->member_id);
        sync_live_battle_stat(mut->member_id, mut->stat, actual_delta);
        break;
    }
    case CHEAT_MUT_HEAL_PARTY: {
        BattleStats *seen[16];
        int seen_count = 0;
        BattleUnit **units = 0;
        int count;
        int i;

        x3_battleEntriesResetToMax(0, 0);
        if (!x3_debug_in_battle())
            break;
        count = x3_unitTblGet(0, &units);
        for (i = 0; i < count; i++) {
            BattleUnit *u = units[i];

            if (!u || !u->stats)
                continue;
            if (!member_is_char(u->stats->lookupKey))
                continue;
            if (!stat_ptr_seen(seen, seen_count, u->stats) && seen_count < (int)(sizeof(seen) / sizeof(seen[0])))
                seen[seen_count++] = u->stats;
            if ((u->targetingFlags & BATTLE_UNIT_UNTARGETABLE) || u->stats->hp <= 0)
                continue;
            u->stats->hp = u->stats->maxHp;
            u->stats->ep = u->stats->maxEp;
        }
        {
            bool es_healed = false;
            for (i = 0; i < ROBO_BATTLE_PLAYER_COUNT; i++) {
                BattleActor *actor = x3_roboBattleUnitGet((u32)i, __FILE__, __LINE__);

                if (!actor || !x3_battleActorHasUnitHandle(actor))
                    continue;
                if (actor->battleKey <= 0 || actor->battleKey >= BATTLE_UNIT_COUNT)
                    continue;
                if (!actor->battleUnit || !actor->battleUnit->stats)
                    continue;
                if (!stat_ptr_seen(seen, seen_count, actor->battleUnit->stats) &&
                    seen_count < (int)(sizeof(seen) / sizeof(seen[0])))
                    seen[seen_count++] = actor->battleUnit->stats;
                if (actor->sequencePhase != 0)
                    continue;
                if ((actor->battleUnit->targetingFlags & BATTLE_UNIT_UNTARGETABLE) || actor->battleUnit->stats->hp <= 0)
                    continue;
                actor->battleUnit->stats->hp = actor->battleUnit->stats->maxHp;
                actor->battleUnit->stats->ep = actor->battleUnit->stats->maxEp;
                es_healed = true;
            }
            /* Also heal swapped-out (benched) party members still tracked in x3_gBattlePoolA. */
            for (i = X3_CHEAT_CHAR_FIRST; i < BATTLE_UNIT_COUNT; i++) {
                BattleStats *pool = x3_battleEntryFindByKey(i);

                if (!pool || stat_ptr_seen(seen, seen_count, pool) || pool->hp <= 0)
                    continue;
                pool->hp = pool->maxHp;
                pool->ep = pool->maxEp;
            }
            if (es_healed && es_battle_hud_active())
                x3_publishEntryRecords();
        }
        break;
    }
    }
}

static void cheats_turn_drain(void) {
    CheatMutation mut;

    if (!x3_debug_in_game() || (GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_ABORT) != 0) {
        queue_lock();
        s_queue_head = 0;
        s_queue_tail = 0;
        s_queue_count = 0;
        queue_unlock();
        return;
    }
    if (!cheats_values_ready())
        return;
    while (queue_pop(&mut))
        apply_mutation(&mut);
}

/* ---- Public queue/read helpers (also used by unit tests) ---- */

static bool find_stat_id(const char *stat_id, CheatStatId *out) {
    static const char *const kIds[CHEAT_STAT_COUNT] = {
        "max_hp", "max_ep", "str", "vit", "eatk", "edef", "dex", "eva", "agl",
    };
    int i;

    if (!stat_id)
        return false;
    for (i = 0; i < CHEAT_STAT_COUNT; i++) {
        if (strcmp(stat_id, kIds[i]) == 0) {
            *out = (CheatStatId)i;
            return true;
        }
    }
    return false;
}

bool x3_cheats_queue_gold(int64_t delta) {
    CheatMutation mut;

    if (!cheats_values_ready())
        return false;
    memset(&mut, 0, sizeof(mut));
    mut.kind = CHEAT_MUT_GOLD;
    mut.delta = delta;
    return queue_push(&mut);
}

bool x3_cheats_queue_exp(int member_id, int64_t delta) {
    CheatMutation mut;

    if (!cheats_values_ready() || !member_is_char(member_id) || delta <= 0)
        return false;
    memset(&mut, 0, sizeof(mut));
    mut.kind = CHEAT_MUT_EXP;
    mut.member_id = member_id;
    mut.delta = delta;
    return queue_push(&mut);
}

bool x3_cheats_queue_sp(int member_id, int64_t delta) {
    CheatMutation mut;

    if (!cheats_values_ready() || !member_is_char(member_id))
        return false;
    memset(&mut, 0, sizeof(mut));
    mut.kind = CHEAT_MUT_SP;
    mut.member_id = member_id;
    mut.delta = delta;
    return queue_push(&mut);
}

bool x3_cheats_queue_stat(int member_id, const char *stat_id, int delta) {
    CheatStatId stat;
    CheatMutation mut;
    const BattleStats *slot;

    if (!cheats_values_ready() || !member_is_valid(member_id) || !find_stat_id(stat_id, &stat))
        return false;
    slot = x3_battleEntrySlot(member_id);
    if (!slot)
        return false;
    if (member_is_es(member_id) &&
        ((stat == CHEAT_STAT_MAX_HP && slot->frame != 0) || (stat == CHEAT_STAT_MAX_EP && slot->generator != 0)))
        return false;
    memset(&mut, 0, sizeof(mut));
    mut.kind = CHEAT_MUT_STAT;
    mut.member_id = member_id;
    mut.stat = stat;
    mut.delta = (int64_t)delta;
    return queue_push(&mut);
}

bool x3_cheats_queue_heal_party(void) {
    CheatMutation mut;

    if (!cheats_values_ready())
        return false;
    memset(&mut, 0, sizeof(mut));
    mut.kind = CHEAT_MUT_HEAL_PARTY;
    return queue_push(&mut);
}

bool x3_cheats_read_member_value(int member_id, const char *value_id, int64_t *out_value) {
    const ExpRecord *rec;

    if (!out_value || !value_id || !cheats_values_ready() || !member_is_char(member_id))
        return false;
    rec = x3_expRecordGet(member_id);
    if (!rec)
        return false;
    if (strcmp(value_id, "exp") == 0) {
        *out_value = (int64_t)rec->exp;
        return true;
    }
    if (strcmp(value_id, "sp") == 0) {
        *out_value = (int64_t)rec->skillPoints;
        return true;
    }
    return false;
}

bool x3_cheats_read_stat(int member_id, const char *stat_id, int *out_value) {
    CheatStatId stat;
    const BattleStats *slot;

    if (!out_value || !cheats_values_ready() || !member_is_valid(member_id) || !find_stat_id(stat_id, &stat))
        return false;
    slot = x3_battleEntrySlot(member_id);
    if (!slot)
        return false;
    if (member_is_es(member_id) &&
        ((stat == CHEAT_STAT_MAX_HP && slot->frame != 0) || (stat == CHEAT_STAT_MAX_EP && slot->generator != 0)))
        return false;
    *out_value = stat_read_from_block(slot, stat);
    return true;
}

/* ---- ZdbgCheatsBackend callbacks ---- */

#define DEFINE_TOGGLE_CB(name)                                                                                         \
    static bool cb_get_##name(void *user) {                                                                            \
        (void)user;                                                                                                    \
        return x3_cheat_##name();                                                                                      \
    }                                                                                                                  \
    static void cb_set_##name(void *user, bool enabled) {                                                              \
        (void)user;                                                                                                    \
        x3_cheat_set_##name(enabled);                                                                                  \
    }

DEFINE_TOGGLE_CB(no_damage)
DEFINE_TOGGLE_CB(no_break)
DEFINE_TOGGLE_CB(infinite_ep)
DEFINE_TOGGLE_CB(max_boost)
DEFINE_TOGGLE_CB(max_anima)
DEFINE_TOGGLE_CB(always_crit)
DEFINE_TOGGLE_CB(one_hit_kill)
DEFINE_TOGGLE_CB(guaranteed_drops)
DEFINE_TOGGLE_CB(guaranteed_steal)
DEFINE_TOGGLE_CB(no_item_consume)
DEFINE_TOGGLE_CB(enemies_ignore)
DEFINE_TOGGLE_CB(no_encounters)

#define DEFINE_MULT_CB(name)                                                                                           \
    static int cb_get_##name##_mult(void *user) {                                                                      \
        (void)user;                                                                                                    \
        return x3_cheat_##name##_mult();                                                                               \
    }                                                                                                                  \
    static void cb_set_##name##_mult(void *user, int value) {                                                          \
        (void)user;                                                                                                    \
        x3_cheat_set_##name##_mult(value);                                                                             \
    }

DEFINE_MULT_CB(exp)
DEFINE_MULT_CB(sp)
DEFINE_MULT_CB(gold)

static bool cb_read_gold(void *user, int64_t *out_value) {
    (void)user;
    if (!cheats_values_ready() || !out_value)
        return false;
    *out_value = (int64_t)x3_itemCountGet(INVENTORY_KIND_MONEY, 0);
    return true;
}

static bool cb_adjust_gold(void *user, int64_t delta) {
    (void)user;
    return x3_cheats_queue_gold(delta);
}

static char s_member_names[16][64];

static int cb_list_members(void *user, ZdbgCheatMember *out, int max) {
    int count = 0;
    int roster;
    int i;
    (void)user;

    if (!cheats_values_ready() || !out || max <= 0)
        return 0;

    for (roster = 0; roster < 2; roster++) {
        int n = x3_battleRosterEntryIdCountGet(roster);

        for (i = 0; i < n && count < max && count < 16; i++) {
            int id = x3_battleRosterEntryIdGet(i, roster);

            if (!member_is_valid(id))
                continue;
            if (!x3_debug_member_name(id, s_member_names[count], sizeof(s_member_names[count]))[0])
                snprintf(s_member_names[count], sizeof(s_member_names[count]), "#%d", id);
            out[count].id = id;
            out[count].name = s_member_names[count];
            out[count].in_party = true;
            count++;
        }
    }
    return count;
}

static bool cb_read_exp(void *user, int member_id, int64_t *out_value) {
    (void)user;
    return x3_cheats_read_member_value(member_id, "exp", out_value);
}

static bool cb_adjust_exp(void *user, int member_id, int64_t delta) {
    (void)user;
    return x3_cheats_queue_exp(member_id, delta);
}

static bool cb_read_sp(void *user, int member_id, int64_t *out_value) {
    (void)user;
    return x3_cheats_read_member_value(member_id, "sp", out_value);
}

static bool cb_adjust_sp(void *user, int member_id, int64_t delta) {
    (void)user;
    return x3_cheats_queue_sp(member_id, delta);
}

#define DEFINE_STAT_CB(name, key)                                                                                      \
    static bool cb_read_stat_##name(void *user, int member_id, int *out_value) {                                       \
        (void)user;                                                                                                    \
        return x3_cheats_read_stat(member_id, key, out_value);                                                         \
    }                                                                                                                  \
    static bool cb_adjust_stat_##name(void *user, int member_id, int delta) {                                          \
        (void)user;                                                                                                    \
        return x3_cheats_queue_stat(member_id, key, delta);                                                            \
    }

DEFINE_STAT_CB(max_hp, "max_hp")
DEFINE_STAT_CB(max_ep, "max_ep")
DEFINE_STAT_CB(str, "str")
DEFINE_STAT_CB(vit, "vit")
DEFINE_STAT_CB(eatk, "eatk")
DEFINE_STAT_CB(edef, "edef")
DEFINE_STAT_CB(dex, "dex")
DEFINE_STAT_CB(eva, "eva")
DEFINE_STAT_CB(agl, "agl")

static bool cb_heal_party(void *user) {
    (void)user;
    return x3_cheats_queue_heal_party();
}

void x3_cheats_register(void) {
    static const ZdbgCheatToggle kToggles[] = {
        {"no_damage", "cheats.toggle.no_damage", "cheats.toggle.no_damage.help", ZDBG_CHEAT_COMBAT, cb_get_no_damage,
         cb_set_no_damage},
        {"no_break", "cheats.toggle.no_break", "cheats.toggle.no_break.help", ZDBG_CHEAT_COMBAT, cb_get_no_break,
         cb_set_no_break},
        {"infinite_ep", "cheats.toggle.infinite_ep_es", "cheats.toggle.infinite_ep_es.help", ZDBG_CHEAT_COMBAT,
         cb_get_infinite_ep, cb_set_infinite_ep},
        {"max_boost", "cheats.toggle.max_boost", "cheats.toggle.max_boost.help", ZDBG_CHEAT_COMBAT, cb_get_max_boost,
         cb_set_max_boost},
        {"max_anima", "cheats.toggle.max_anima", "cheats.toggle.max_anima.help", ZDBG_CHEAT_COMBAT, cb_get_max_anima,
         cb_set_max_anima},
        {"always_crit", "cheats.toggle.always_crit", "cheats.toggle.always_crit.help", ZDBG_CHEAT_COMBAT,
         cb_get_always_crit, cb_set_always_crit},
        {"one_hit_kill", "cheats.toggle.one_hit_kill", "cheats.toggle.one_hit_kill.help", ZDBG_CHEAT_COMBAT,
         cb_get_one_hit_kill, cb_set_one_hit_kill},
        {"guaranteed_drops", "cheats.toggle.guaranteed_drops", "cheats.toggle.guaranteed_drops.help", ZDBG_CHEAT_LOOT,
         cb_get_guaranteed_drops, cb_set_guaranteed_drops},
        {"guaranteed_steal", "cheats.toggle.guaranteed_steal", "cheats.toggle.guaranteed_steal.help", ZDBG_CHEAT_LOOT,
         cb_get_guaranteed_steal, cb_set_guaranteed_steal},
        {"no_item_consume", "cheats.toggle.no_item_consume", "cheats.toggle.no_item_consume.help", ZDBG_CHEAT_LOOT,
         cb_get_no_item_consume, cb_set_no_item_consume},
        {"enemies_ignore", "cheats.toggle.enemies_ignore", "cheats.toggle.enemies_ignore.help", ZDBG_CHEAT_FIELD,
         cb_get_enemies_ignore, cb_set_enemies_ignore},
        {"no_encounters", "cheats.toggle.no_encounters", "cheats.toggle.no_encounters.help", ZDBG_CHEAT_FIELD,
         cb_get_no_encounters, cb_set_no_encounters},
    };
    static const ZdbgCheatMultiplier kMultipliers[] = {
        {"exp", "cheats.mult.exp", "cheats.mult.exp.help", 1, 10, cb_get_exp_mult, cb_set_exp_mult},
        {"sp", "cheats.mult.sp", "cheats.mult.sp.help", 1, 10, cb_get_sp_mult, cb_set_sp_mult},
        {"gold", "cheats.mult.gold", "cheats.mult.gold.help", 1, 10, cb_get_gold_mult, cb_set_gold_mult},
    };
    static const ZdbgCheatGlobalValue kGlobals[] = {
        {"gold", "cheats.value.gold", "cheats.value.gold.help", 0, X3_CHEAT_GOLD_MAX, 1000, cb_read_gold,
         cb_adjust_gold},
    };
    static const ZdbgCheatMemberValue kMemberValues[] = {
        {"exp", "cheats.value.exp", "cheats.value.exp.help", true, 0, X3_CHEAT_EXP_STEP_MAX, 1000, cb_read_exp,
         cb_adjust_exp},
        {"sp", "cheats.value.sp", 0, false, 0, EXP_POINTS_MAX, 100, cb_read_sp, cb_adjust_sp},
    };
    static const ZdbgCheatStat kStats[] = {
        {"max_hp", "cheats.stat.max_hp", 1, X3_CHEAT_ES_HP_MAX, 100, cb_read_stat_max_hp, cb_adjust_stat_max_hp},
        {"max_ep", "cheats.stat.max_ep", 1, STAT_MAX, 10, cb_read_stat_max_ep, cb_adjust_stat_max_ep},
        {"str", "cheats.stat.str", 1, STAT_MAX, 10, cb_read_stat_str, cb_adjust_stat_str},
        {"vit", "cheats.stat.vit", 1, STAT_MAX, 10, cb_read_stat_vit, cb_adjust_stat_vit},
        {"eatk", "cheats.stat.eatk", 1, STAT_MAX, 10, cb_read_stat_eatk, cb_adjust_stat_eatk},
        {"edef", "cheats.stat.edef", 1, STAT_MAX, 10, cb_read_stat_edef, cb_adjust_stat_edef},
        {"dex", "cheats.stat.dex", 1, PERCENT_MAX, 5, cb_read_stat_dex, cb_adjust_stat_dex},
        {"eva", "cheats.stat.eva", 1, PERCENT_MAX, 5, cb_read_stat_eva, cb_adjust_stat_eva},
        {"agl", "cheats.stat.agl", 1, PERCENT_MAX, 5, cb_read_stat_agl, cb_adjust_stat_agl},
    };
    ZdbgCheatsBackend backend;

    memset(&backend, 0, sizeof(backend));
    backend.panel_id = "x3.cheats";
    backend.title_key = "cheats.panel.title";
    backend.help_key = "cheats.panel.help";
    backend.toggles = kToggles;
    backend.toggle_count = (int)(sizeof(kToggles) / sizeof(kToggles[0]));
    backend.multipliers = kMultipliers;
    backend.multiplier_count = (int)(sizeof(kMultipliers) / sizeof(kMultipliers[0]));
    backend.values_unavailable = values_unavailable;
    backend.globals = kGlobals;
    backend.global_count = (int)(sizeof(kGlobals) / sizeof(kGlobals[0]));
    backend.list_members = cb_list_members;
    backend.member_values = kMemberValues;
    backend.member_value_count = (int)(sizeof(kMemberValues) / sizeof(kMemberValues[0]));
    backend.stats = kStats;
    backend.stat_count = (int)(sizeof(kStats) / sizeof(kStats[0]));
    backend.heal_party = cb_heal_party;

    s_queue_head = 0;
    s_queue_tail = 0;
    s_queue_count = 0;
    x3_cheats_set_turn_hook(cheats_turn_drain);
    zdbg_cheats_register(&backend);
}
