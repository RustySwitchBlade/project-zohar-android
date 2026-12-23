/* Episode I F1 Cheats panel backend, mutation queue, and value editors (x1_cheats.h).
 *
 * Toggle/multiplier state lives in x1_cheats_state.c; this file registers the shared
 * zdbg_cheats panel ("x1.cheats"), installs the main-turn drain hook, and implements
 * guarded currency, EXP, points, base stat, and full party heal mutations. */
#include "x1_cheats.h"

#include "x1_debug_actions.h"
#include "x1_overlay.h"
#include "main/data.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/menu_1.h"
#include "main/party.h"
#include "main/save_block.h"
#include "ov01/actor.h"
#include "ov01/battle_init.h"
#include "ov01/calc.h"
#include "ov01/unit_cmd.h"

#include "zohar/zdbg_cheats.h"

#include <string.h>

/* main/seisan_count_init1.c, main/window_tex_load.c */
extern int x1_SeisanDrawable(void);
extern void x1_CharactorAllRecovery(void);
extern void x1_AgwsAllRecovery(void);

/* ov01 */
extern int x1_unitAgwsPilotGet(int agwsId);
extern void *x1_dataUnitOrgGet(int unitOrgId);
extern struct PlCharacter *x1_dataPlChaGet(int cid);
extern int x1_calcLvUp(int cid, int exp, char *res);
extern void *x1_calcTotalParaMenu(int charaId, int *attack, int *defense);

#define X1_OVERLAY_FIELD 1
#define X1_OVERLAY_CASINO 11

#define X1_MEMBER_FIRST 1
#define X1_MEMBER_LAST 11
#define X1_MEMBER_UNUSED 4
#define X1_AGWS_FIRST 17

#define X1_EXP_MAX 9999999
#define X1_POINTS_MAX 9999
#define X1_CASINO_COIN_OFFSET 0x50
#define X1_CASINO_COIN_MAX 9999999
#define X1_LEVEL_UP_RESULT_WORDS 15

#define X1_CHEAT_QUEUE_CAPACITY 64

typedef enum X1CheatOpKind {
    X1_OP_GOLD = 1,
    X1_OP_CASINO_COINS,
    X1_OP_EXP,
    X1_OP_POINTS,
    X1_OP_STAT,
    X1_OP_HEAL_PARTY
} X1CheatOpKind;

typedef struct X1CheatOp {
    X1CheatOpKind kind;
    int member_id;
    int sub_index;
    int64_t delta;
} X1CheatOp;

static X1CheatOp s_queue[X1_CHEAT_QUEUE_CAPACITY];
static int s_queue_count;

/* ---- Readiness helpers ---- */

static bool in_ov01_game(void) {
    if (x1_overlay_current() != X1_OVERLAY_FIELD)
        return false;
    if ((x1_GameLoopState.flags & (GAME_FLAG_QUIT | GAME_FLAG_GAME_OVER | GAME_FLAG_EXIT)) != 0)
        return false;
    switch (x1_GameLoopState.kind) {
    case GAME_MODE_CF_MAIN:
    case GAME_MODE_CF_EVENT:
    case GAME_MODE_PAUSE:
    case GAME_MODE_BATTLE: break;
    default: return false;
    }
    if (x1_SeisanDrawable() != 0)
        return false;
    return true;
}

static bool in_casino(void) {
    return x1_overlay_current() == X1_OVERLAY_CASINO;
}

static bool in_game_any(void) {
    return in_ov01_game() || in_casino();
}

static bool valid_member_id(int id) {
    return id >= X1_MEMBER_FIRST && id <= X1_MEMBER_LAST && id != X1_MEMBER_UNUSED;
}

static int clamp_int(int64_t v, int lo, int hi) {
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return (int)v;
}

/* ---- Live battle sync helpers ---- */

static void apply_stat_delta_to_up(CalcUnitParam *up, int stat_index, int delta) {
    int v;

    if (!up || delta == 0)
        return;
    switch (stat_index) {
    case X1_CHEAT_STAT_MAX_HP:
        /* Keep maxHp >= 10: x1_calcDmg divides by (maxHp / 10) for low-HP ATK boost (7, 0x400). */
        v = clamp_int((int64_t)up->maxHp + delta, 10, 9999);
        up->maxHp = (short)v;
        if (up->currentHp > up->maxHp)
            up->currentHp = up->maxHp;
        break;
    case X1_CHEAT_STAT_MAX_EP:
        v = clamp_int((int64_t)up->maxEp + delta, 1, 99);
        up->maxEp = (short)v;
        if (up->currentEp > up->maxEp)
            up->currentEp = up->maxEp;
        break;
    case X1_CHEAT_STAT_STR:
        up->baseAtk = (short)clamp_int((int64_t)up->baseAtk + delta, 1, 999);
        break;
    case X1_CHEAT_STAT_VIT:
        up->phyDefense = (short)clamp_int((int64_t)up->phyDefense + delta, 1, 999);
        break;
    case X1_CHEAT_STAT_EATK:
        up->magAttack = (short)clamp_int((int64_t)up->magAttack + delta, 1, 999);
        break;
    case X1_CHEAT_STAT_EDEF:
        up->magDefense = (short)clamp_int((int64_t)up->magDefense + delta, 1, 999);
        break;
    case X1_CHEAT_STAT_DEX:
        up->hitStat = (signed char)clamp_int((int64_t)up->hitStat + delta, 1, 99);
        break;
    case X1_CHEAT_STAT_EVA:
        up->evadeStat = (signed char)clamp_int((int64_t)up->evadeStat + delta, 1, 99);
        break;
    case X1_CHEAT_STAT_AGL:
        up->agility = (signed char)clamp_int((int64_t)up->agility + delta, 1, 99);
        break;
    default:
        break;
    }
}

static void sync_battle_unit_stat(int member_id, int stat_index, int delta, int new_level) {
    BattleUnit **table = 0;
    int count;
    int i;

    if (x1_GameLoopState.kind != GAME_MODE_BATTLE)
        return;
    count = X1_OVERLAY_CALL(1, x1_unitTblGet)(0, &table);
    if (!table)
        return;
    for (i = 0; i < count; i++) {
        BattleUnit *u = table[i];
        CalcUnitParam *up;
        if (!u || !u->work || !u->work->up)
            continue;
        up = u->work->up;
        if (up->charaId == member_id) {
            if (stat_index >= 0)
                apply_stat_delta_to_up(up, stat_index, delta);
            if (new_level > 0)
                up->level = (signed char)new_level;
        }
        if (up->linkedUnit && up->linkedUnit->charaId == member_id) {
            if (stat_index >= 0) {
                apply_stat_delta_to_up(up->linkedUnit, stat_index, delta);
                if ((up->flags & CALC_UNIT_FLAG_IS_AGWS) &&
                    (stat_index == X1_CHEAT_STAT_MAX_EP || stat_index == X1_CHEAT_STAT_EATK ||
                     stat_index == X1_CHEAT_STAT_EDEF || stat_index == X1_CHEAT_STAT_DEX ||
                     stat_index == X1_CHEAT_STAT_EVA)) {
                    apply_stat_delta_to_up(up, stat_index, delta);
                }
            }
            if (new_level > 0)
                up->linkedUnit->level = (signed char)new_level;
        }
    }
}

/* ---- Direct value operations (called by drain hook and unit tests) ---- */

bool x1_cheats_read_gold(int64_t *out_value) {
    if (!in_game_any() || !out_value)
        return false;
    *out_value = (int64_t)x1_dataMoneyBoxChk();
    return true;
}

bool x1_cheats_apply_gold(int64_t delta) {
    int now;
    int64_t target;

    if (!in_game_any())
        return false;
    now = x1_dataMoneyBoxChk();
    target = (int64_t)now + delta;
    if (target < 0)
        target = 0;
    if (target > MONEY_BOX_MAX)
        target = MONEY_BOX_MAX;
    if (target > now)
        x1_dataMoneyBoxInc((int)(target - now));
    else if (target < now)
        x1_dataMoneyBoxDec((int)(now - target));
    return true;
}

bool x1_cheats_read_casino_coins(int64_t *out_value) {
    int balance = 0;

    if (!in_game_any() || !out_value)
        return false;
    memcpy(&balance, x1_SaveData + X1_SAVE_MINIGAME_1 + X1_CASINO_COIN_OFFSET, sizeof(balance));
    *out_value = (int64_t)balance;
    return true;
}

bool x1_cheats_apply_casino_coins(int64_t delta) {
    int balance = 0;
    int64_t target;

    if (!in_game_any())
        return false;
    memcpy(&balance, x1_SaveData + X1_SAVE_MINIGAME_1 + X1_CASINO_COIN_OFFSET, sizeof(balance));
    target = (int64_t)balance + delta;
    if (target < 0)
        target = 0;
    if (target > X1_CASINO_COIN_MAX)
        target = X1_CASINO_COIN_MAX;
    balance = (int)target;
    memcpy(x1_SaveData + X1_SAVE_MINIGAME_1 + X1_CASINO_COIN_OFFSET, &balance, sizeof(balance));
    return true;
}

bool x1_cheats_apply_exp(int member_id, int64_t delta) {
    MenuUnitOrg *org;
    MenuPlayerRecord *player;
    int learned[X1_LEVEL_UP_RESULT_WORDS];
    int add_exp;
    int64_t next_exp;
    int before[X1_CHEAT_STAT_COUNT];
    int after[X1_CHEAT_STAT_COUNT];
    int i;

    if (!in_ov01_game() || !valid_member_id(member_id) || delta <= 0)
        return false;
    org = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(member_id);
    player = (MenuPlayerRecord *)(void *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(member_id);
    if (!org || !player)
        return false;

    before[X1_CHEAT_STAT_MAX_HP] = org->maxHp;
    before[X1_CHEAT_STAT_MAX_EP] = org->maxEp;
    before[X1_CHEAT_STAT_STR] = org->attack;
    before[X1_CHEAT_STAT_VIT] = org->phyDefense;
    before[X1_CHEAT_STAT_EATK] = org->magAttack;
    before[X1_CHEAT_STAT_EDEF] = org->magDefense;
    before[X1_CHEAT_STAT_DEX] = org->hitStat;
    before[X1_CHEAT_STAT_EVA] = org->evadeStat;
    before[X1_CHEAT_STAT_AGL] = org->agility;

    add_exp = delta > X1_EXP_MAX ? X1_EXP_MAX : (int)delta;
    next_exp = (int64_t)player->exp + add_exp;
    if (next_exp > X1_EXP_MAX)
        next_exp = X1_EXP_MAX;
    add_exp = (int)(next_exp - (int64_t)player->exp);
    player->exp = (int)next_exp;

    if (add_exp > 0) {
        memset(learned, 0, sizeof(learned));
        X1_OVERLAY_CALL(1, x1_calcLvUp)(member_id, add_exp, (char *)learned);
    }

    after[X1_CHEAT_STAT_MAX_HP] = org->maxHp;
    after[X1_CHEAT_STAT_MAX_EP] = org->maxEp;
    after[X1_CHEAT_STAT_STR] = org->attack;
    after[X1_CHEAT_STAT_VIT] = org->phyDefense;
    after[X1_CHEAT_STAT_EATK] = org->magAttack;
    after[X1_CHEAT_STAT_EDEF] = org->magDefense;
    after[X1_CHEAT_STAT_DEX] = org->hitStat;
    after[X1_CHEAT_STAT_EVA] = org->evadeStat;
    after[X1_CHEAT_STAT_AGL] = org->agility;

    if (x1_GameLoopState.kind == GAME_MODE_BATTLE) {
        for (i = 0; i < X1_CHEAT_STAT_COUNT; i++) {
            if (after[i] != before[i])
                sync_battle_unit_stat(member_id, i, after[i] - before[i], org->level);
        }
        sync_battle_unit_stat(member_id, -1, 0, org->level);
    }
    return true;
}

bool x1_cheats_apply_points(int member_id, int kind, int64_t delta) {
    MenuPlayerRecord *player;
    int *slot;

    if (!in_ov01_game() || !valid_member_id(member_id))
        return false;
    player = (MenuPlayerRecord *)(void *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(member_id);
    if (!player)
        return false;
    switch (kind) {
    case X1_CHEAT_PTS_TP: slot = &player->points; break;
    case X1_CHEAT_PTS_EP: slot = &player->etherPoints; break;
    case X1_CHEAT_PTS_SP: slot = &player->skillPoints; break;
    default: return false;
    }
    *slot = clamp_int((int64_t)(*slot) + delta, 0, X1_POINTS_MAX);
    return true;
}

bool x1_cheats_read_stat(int member_id, int stat_index, int *out_value) {
    const MenuUnitOrg *org;

    if (!in_ov01_game() || !valid_member_id(member_id) || !out_value)
        return false;
    org = (const MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(member_id);
    if (!org)
        return false;
    switch (stat_index) {
    case X1_CHEAT_STAT_MAX_HP: *out_value = org->maxHp; return true;
    case X1_CHEAT_STAT_MAX_EP: *out_value = org->maxEp; return true;
    case X1_CHEAT_STAT_STR: *out_value = org->attack; return true;
    case X1_CHEAT_STAT_VIT: *out_value = org->phyDefense; return true;
    case X1_CHEAT_STAT_EATK: *out_value = org->magAttack; return true;
    case X1_CHEAT_STAT_EDEF: *out_value = org->magDefense; return true;
    case X1_CHEAT_STAT_DEX: *out_value = org->hitStat; return true;
    case X1_CHEAT_STAT_EVA: *out_value = org->evadeStat; return true;
    case X1_CHEAT_STAT_AGL: *out_value = org->agility; return true;
    default: return false;
    }
}

bool x1_cheats_apply_stat(int member_id, int stat_index, int delta) {
    MenuUnitOrg *org;
    int old_val;
    int new_val;

    if (!in_ov01_game() || !valid_member_id(member_id))
        return false;
    org = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(member_id);
    if (!org)
        return false;

    switch (stat_index) {
    case X1_CHEAT_STAT_MAX_HP:
        old_val = org->maxHp;
        new_val = clamp_int((int64_t)old_val + delta, 10, 9999);
        org->maxHp = (short)new_val;
        (void)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(member_id, 0, 0);
        break;
    case X1_CHEAT_STAT_MAX_EP:
        old_val = org->maxEp;
        new_val = clamp_int((int64_t)old_val + delta, 1, 99);
        org->maxEp = (short)new_val;
        (void)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(member_id, 0, 0);
        break;
    case X1_CHEAT_STAT_STR:
        old_val = org->attack;
        new_val = clamp_int((int64_t)old_val + delta, 1, 999);
        org->attack = (short)new_val;
        break;
    case X1_CHEAT_STAT_VIT:
        old_val = org->phyDefense;
        new_val = clamp_int((int64_t)old_val + delta, 1, 999);
        org->phyDefense = (short)new_val;
        break;
    case X1_CHEAT_STAT_EATK:
        old_val = org->magAttack;
        new_val = clamp_int((int64_t)old_val + delta, 1, 999);
        org->magAttack = (short)new_val;
        break;
    case X1_CHEAT_STAT_EDEF:
        old_val = org->magDefense;
        new_val = clamp_int((int64_t)old_val + delta, 1, 999);
        org->magDefense = (short)new_val;
        break;
    case X1_CHEAT_STAT_DEX:
        old_val = org->hitStat;
        new_val = clamp_int((int64_t)old_val + delta, 1, 99);
        org->hitStat = (signed char)new_val;
        break;
    case X1_CHEAT_STAT_EVA:
        old_val = org->evadeStat;
        new_val = clamp_int((int64_t)old_val + delta, 1, 99);
        org->evadeStat = (signed char)new_val;
        break;
    case X1_CHEAT_STAT_AGL:
        old_val = org->agility;
        new_val = clamp_int((int64_t)old_val + delta, 1, 99);
        org->agility = (signed char)new_val;
        break;
    default:
        return false;
    }

    if (new_val != old_val)
        sync_battle_unit_stat(member_id, stat_index, new_val - old_val, 0);
    return true;
}

bool x1_cheats_apply_heal_party(void) {
    if (!in_ov01_game())
        return false;
    x1_CharactorAllRecovery();
    x1_AgwsAllRecovery();

    if (x1_GameLoopState.kind == GAME_MODE_BATTLE) {
        BattleUnit **table = 0;
        int count = X1_OVERLAY_CALL(1, x1_unitTblGet)(0, &table);
        int i;

        for (i = 0; table && i < count; i++) {
            BattleUnit *u = table[i];
            CalcUnitParam *up;
            if (!u || !u->work || !u->work->up)
                continue;
            if (u->work->flags & ACTOR_FLAG_DEAD)
                continue;
            up = u->work->up;
            if (up->currentHp <= 0)
                continue;
            up->currentHp = up->maxHp;
            up->currentEp = up->maxEp;
            if (up->linkedUnit && up->linkedUnit->currentHp > 0) {
                up->linkedUnit->currentHp = up->linkedUnit->maxHp;
                up->linkedUnit->currentEp = up->linkedUnit->maxEp;
            }
        }
    }
    return true;
}

/* ---- Mutation queue drained on x1_cheats_turn() ---- */

static bool enqueue_op(X1CheatOpKind kind, int member_id, int sub_index, int64_t delta) {
    if (s_queue_count >= X1_CHEAT_QUEUE_CAPACITY)
        return false;
    s_queue[s_queue_count].kind = kind;
    s_queue[s_queue_count].member_id = member_id;
    s_queue[s_queue_count].sub_index = sub_index;
    s_queue[s_queue_count].delta = delta;
    s_queue_count++;
    return true;
}

static void drain_queue(void) {
    int i;
    int count = s_queue_count;

    if (count == 0)
        return;
    s_queue_count = 0;
    for (i = 0; i < count; i++) {
        const X1CheatOp *op = &s_queue[i];
        switch (op->kind) {
        case X1_OP_GOLD: x1_cheats_apply_gold(op->delta); break;
        case X1_OP_CASINO_COINS: x1_cheats_apply_casino_coins(op->delta); break;
        case X1_OP_EXP: x1_cheats_apply_exp(op->member_id, op->delta); break;
        case X1_OP_POINTS: x1_cheats_apply_points(op->member_id, op->sub_index, op->delta); break;
        case X1_OP_STAT: x1_cheats_apply_stat(op->member_id, op->sub_index, (int)op->delta); break;
        case X1_OP_HEAL_PARTY: x1_cheats_apply_heal_party(); break;
        }
    }
}

/* ---- ZdbgCheatsBackend callbacks ---- */

#define TOGGLE_CB(name)                                                                                                \
    static bool cb_get_##name(void *user) {                                                                            \
        (void)user;                                                                                                    \
        return x1_cheat_##name();                                                                                      \
    }                                                                                                                  \
    static void cb_set_##name(void *user, bool enabled) {                                                              \
        (void)user;                                                                                                    \
        x1_cheat_set_##name(enabled);                                                                                  \
    }

TOGGLE_CB(no_damage)
TOGGLE_CB(infinite_ep)
TOGGLE_CB(max_ap)
TOGGLE_CB(max_boost)
TOGGLE_CB(always_crit)
TOGGLE_CB(one_hit_kill)
TOGGLE_CB(guaranteed_drops)
TOGGLE_CB(guaranteed_rare_steal)
TOGGLE_CB(no_item_consume)
TOGGLE_CB(enemies_ignore)
TOGGLE_CB(no_encounters)
#undef TOGGLE_CB

#define MULT_CB(name)                                                                                                  \
    static int cb_get_##name##_mult(void *user) {                                                                      \
        (void)user;                                                                                                    \
        return x1_cheat_##name##_mult();                                                                               \
    }                                                                                                                  \
    static void cb_set_##name##_mult(void *user, int mult) {                                                           \
        (void)user;                                                                                                    \
        x1_cheat_set_##name##_mult(mult);                                                                              \
    }

MULT_CB(exp)
MULT_CB(tp)
MULT_CB(ep_pts)
MULT_CB(sp)
MULT_CB(gold)
#undef MULT_CB

static const char *cb_values_unavailable(void *user) {
    (void)user;
    return in_game_any() ? 0 : "cheats.values.unavailable";
}

static bool cb_read_gold(void *user, int64_t *out_value) {
    (void)user;
    return x1_cheats_read_gold(out_value);
}

static bool cb_adjust_gold(void *user, int64_t delta) {
    (void)user;
    if (!in_game_any())
        return false;
    return enqueue_op(X1_OP_GOLD, 0, 0, delta);
}

static bool cb_read_casino_coins(void *user, int64_t *out_value) {
    (void)user;
    return x1_cheats_read_casino_coins(out_value);
}

static bool cb_adjust_casino_coins(void *user, int64_t delta) {
    (void)user;
    if (!in_game_any())
        return false;
    return enqueue_op(X1_OP_CASINO_COINS, 0, 0, delta);
}

static int cb_list_members(void *user, ZdbgCheatMember *out, int max) {
    int ids[16];
    int total;
    int written = 0;
    int i, j;
    (void)user;

    if (!in_ov01_game() || !out || max <= 0)
        return 0;
    total = x1_PartyAllPartyGet(ids, 0);
    for (i = 0; i < total && written < max; i++) {
        int id = ids[i];
        const MenuUnitOrg *org;
        const char *name;
        bool dup = false;

        if (id >= X1_AGWS_FIRST)
            id = X1_OVERLAY_CALL(1, x1_unitAgwsPilotGet)(id);
        if (!valid_member_id(id))
            continue;
        for (j = 0; j < written; j++) {
            if (out[j].id == id) {
                dup = true;
                break;
            }
        }
        if (dup)
            continue;
        org = (const MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(id);
        if (!org || org->maxHp <= 0)
            continue;
        name = x1_debug_member_name(id);
        out[written].id = id;
        out[written].name = name ? name : "?";
        out[written].in_party = true;
        written++;
    }
    return written;
}

static bool cb_read_exp(void *user, int member_id, int64_t *out_value) {
    const MenuPlayerRecord *player;
    (void)user;

    if (!in_ov01_game() || !valid_member_id(member_id) || !out_value)
        return false;
    player = (const MenuPlayerRecord *)(const void *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(member_id);
    if (!player)
        return false;
    *out_value = (int64_t)player->exp;
    return true;
}

static bool cb_adjust_exp(void *user, int member_id, int64_t delta) {
    (void)user;
    if (!in_ov01_game() || !valid_member_id(member_id) || delta <= 0)
        return false;
    return enqueue_op(X1_OP_EXP, member_id, 0, delta);
}

#define PTS_CB(suffix, field, kind_const)                                                                              \
    static bool cb_read_##suffix(void *user, int member_id, int64_t *out_value) {                                      \
        const MenuPlayerRecord *player;                                                                                \
        (void)user;                                                                                                    \
        if (!in_ov01_game() || !valid_member_id(member_id) || !out_value)                                              \
            return false;                                                                                              \
        player = (const MenuPlayerRecord *)(const void *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(member_id);               \
        if (!player)                                                                                                   \
            return false;                                                                                              \
        *out_value = (int64_t)player->field;                                                                           \
        return true;                                                                                                   \
    }                                                                                                                  \
    static bool cb_adjust_##suffix(void *user, int member_id, int64_t delta) {                                         \
        (void)user;                                                                                                    \
        if (!in_ov01_game() || !valid_member_id(member_id))                                                            \
            return false;                                                                                              \
        return enqueue_op(X1_OP_POINTS, member_id, (kind_const), delta);                                               \
    }

PTS_CB(tp, points, X1_CHEAT_PTS_TP)
PTS_CB(ep_pts, etherPoints, X1_CHEAT_PTS_EP)
PTS_CB(sp, skillPoints, X1_CHEAT_PTS_SP)
#undef PTS_CB

#define STAT_CB(suffix, idx)                                                                                           \
    static bool cb_read_stat_##suffix(void *user, int member_id, int *out_value) {                                     \
        (void)user;                                                                                                    \
        return x1_cheats_read_stat(member_id, (idx), out_value);                                                       \
    }                                                                                                                  \
    static bool cb_adjust_stat_##suffix(void *user, int member_id, int delta) {                                        \
        (void)user;                                                                                                    \
        if (!in_ov01_game() || !valid_member_id(member_id))                                                            \
            return false;                                                                                              \
        return enqueue_op(X1_OP_STAT, member_id, (idx), (int64_t)delta);                                               \
    }

STAT_CB(max_hp, X1_CHEAT_STAT_MAX_HP)
STAT_CB(max_ep, X1_CHEAT_STAT_MAX_EP)
STAT_CB(str, X1_CHEAT_STAT_STR)
STAT_CB(vit, X1_CHEAT_STAT_VIT)
STAT_CB(eatk, X1_CHEAT_STAT_EATK)
STAT_CB(edef, X1_CHEAT_STAT_EDEF)
STAT_CB(dex, X1_CHEAT_STAT_DEX)
STAT_CB(eva, X1_CHEAT_STAT_EVA)
STAT_CB(agl, X1_CHEAT_STAT_AGL)
#undef STAT_CB

static bool cb_heal_available(void *user) {
    (void)user;
    return in_ov01_game();
}

static bool cb_heal_party(void *user) {
    (void)user;
    if (!in_ov01_game())
        return false;
    return enqueue_op(X1_OP_HEAL_PARTY, 0, 0, 0);
}

void x1_cheats_register(void) {
    static const ZdbgCheatToggle toggles[] = {
        {"no_damage", "cheats.toggle.no_damage", "cheats.toggle.no_damage.help", ZDBG_CHEAT_COMBAT, cb_get_no_damage,
         cb_set_no_damage},
        {"infinite_ep", "cheats.toggle.infinite_ep", "cheats.toggle.infinite_ep.help", ZDBG_CHEAT_COMBAT,
         cb_get_infinite_ep, cb_set_infinite_ep},
        {"max_ap", "cheats.toggle.max_ap", "cheats.toggle.max_ap.help", ZDBG_CHEAT_COMBAT, cb_get_max_ap,
         cb_set_max_ap},
        {"max_boost", "cheats.toggle.max_boost", "cheats.toggle.max_boost.help", ZDBG_CHEAT_COMBAT, cb_get_max_boost,
         cb_set_max_boost},
        {"always_crit", "cheats.toggle.always_crit", "cheats.toggle.always_crit.help", ZDBG_CHEAT_COMBAT,
         cb_get_always_crit, cb_set_always_crit},
        {"one_hit_kill", "cheats.toggle.one_hit_kill", "cheats.toggle.one_hit_kill.help", ZDBG_CHEAT_COMBAT,
         cb_get_one_hit_kill, cb_set_one_hit_kill},
        {"guaranteed_drops", "cheats.toggle.guaranteed_drops", "cheats.toggle.guaranteed_drops.help", ZDBG_CHEAT_LOOT,
         cb_get_guaranteed_drops, cb_set_guaranteed_drops},
        {"guaranteed_rare_steal", "cheats.toggle.guaranteed_rare_steal", "cheats.toggle.guaranteed_rare_steal.help",
         ZDBG_CHEAT_LOOT, cb_get_guaranteed_rare_steal, cb_set_guaranteed_rare_steal},
        {"no_item_consume", "cheats.toggle.no_item_consume", "cheats.toggle.no_item_consume.help", ZDBG_CHEAT_LOOT,
         cb_get_no_item_consume, cb_set_no_item_consume},
        {"enemies_ignore", "cheats.toggle.enemies_ignore", "cheats.toggle.enemies_ignore.help", ZDBG_CHEAT_FIELD,
         cb_get_enemies_ignore, cb_set_enemies_ignore},
        {"no_encounters", "cheats.toggle.no_encounters", "cheats.toggle.no_encounters.help", ZDBG_CHEAT_FIELD,
         cb_get_no_encounters, cb_set_no_encounters},
    };
    static const ZdbgCheatMultiplier multipliers[] = {
        {"exp", "cheats.mult.exp", "cheats.mult.exp.help", 1, 10, cb_get_exp_mult, cb_set_exp_mult},
        {"tp", "cheats.mult.tp", "cheats.mult.tp.help", 1, 10, cb_get_tp_mult, cb_set_tp_mult},
        {"ep_pts", "cheats.mult.ep_pts", "cheats.mult.ep_pts.help", 1, 10, cb_get_ep_pts_mult, cb_set_ep_pts_mult},
        {"sp", "cheats.mult.sp", "cheats.mult.sp.help", 1, 10, cb_get_sp_mult, cb_set_sp_mult},
        {"gold", "cheats.mult.gold", "cheats.mult.gold.help", 1, 10, cb_get_gold_mult, cb_set_gold_mult},
    };
    static const ZdbgCheatGlobalValue globals[] = {
        {"gold", "cheats.value.gold", "cheats.value.gold.help", 0, MONEY_BOX_MAX, 1000, cb_read_gold, cb_adjust_gold},
        {"casino_coins", "cheats.value.casino_coins", "cheats.value.casino_coins.help", 0, X1_CASINO_COIN_MAX, 1000,
         cb_read_casino_coins, cb_adjust_casino_coins},
    };
    static const ZdbgCheatMemberValue member_values[] = {
        {"exp", "cheats.value.exp", "cheats.value.exp.help", true, 0, X1_EXP_MAX, 1000, cb_read_exp, cb_adjust_exp},
        {"tp", "cheats.value.tp", 0, false, 0, X1_POINTS_MAX, 100, cb_read_tp, cb_adjust_tp},
        {"ep_pts", "cheats.value.ep_pts", 0, false, 0, X1_POINTS_MAX, 100, cb_read_ep_pts, cb_adjust_ep_pts},
        {"sp", "cheats.value.sp", 0, false, 0, X1_POINTS_MAX, 100, cb_read_sp, cb_adjust_sp},
    };
    static const ZdbgCheatStat stats[] = {
        {"max_hp", "cheats.stat.max_hp", 10, 9999, 100, cb_read_stat_max_hp, cb_adjust_stat_max_hp},
        {"max_ep", "cheats.stat.max_ep", 1, 99, 10, cb_read_stat_max_ep, cb_adjust_stat_max_ep},
        {"str", "cheats.stat.str", 1, 999, 10, cb_read_stat_str, cb_adjust_stat_str},
        {"vit", "cheats.stat.vit", 1, 999, 10, cb_read_stat_vit, cb_adjust_stat_vit},
        {"eatk", "cheats.stat.eatk", 1, 999, 10, cb_read_stat_eatk, cb_adjust_stat_eatk},
        {"edef", "cheats.stat.edef", 1, 999, 10, cb_read_stat_edef, cb_adjust_stat_edef},
        {"dex", "cheats.stat.dex", 1, 99, 5, cb_read_stat_dex, cb_adjust_stat_dex},
        {"eva", "cheats.stat.eva", 1, 99, 5, cb_read_stat_eva, cb_adjust_stat_eva},
        {"agl", "cheats.stat.agl", 1, 99, 5, cb_read_stat_agl, cb_adjust_stat_agl},
    };
    ZdbgCheatsBackend backend;

    s_queue_count = 0;
    x1_cheats_set_turn_hook(drain_queue);

    memset(&backend, 0, sizeof(backend));
    backend.panel_id = "x1.cheats";
    backend.title_key = "cheats.panel.title";
    backend.help_key = "cheats.panel.help";
    backend.toggles = toggles;
    backend.toggle_count = (int)(sizeof(toggles) / sizeof(toggles[0]));
    backend.multipliers = multipliers;
    backend.multiplier_count = (int)(sizeof(multipliers) / sizeof(multipliers[0]));
    backend.values_unavailable = cb_values_unavailable;
    backend.globals = globals;
    backend.global_count = (int)(sizeof(globals) / sizeof(globals[0]));
    backend.list_members = cb_list_members;
    backend.member_values = member_values;
    backend.member_value_count = (int)(sizeof(member_values) / sizeof(member_values[0]));
    backend.stats = stats;
    backend.stat_count = (int)(sizeof(stats) / sizeof(stats[0]));
    backend.heal_available = cb_heal_available;
    backend.heal_party = cb_heal_party;

    zdbg_cheats_register(&backend);
}
