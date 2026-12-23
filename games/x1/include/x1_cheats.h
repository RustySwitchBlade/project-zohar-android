/* Episode I runtime cheats state, panel registration, and turn hook.
 *
 * State getters/setters and the turn-hook indirection live in x1_cheats_state.c
 * with zero overlay or game-record dependencies so lightweight tests linking
 * zohar_x1_port without ov01 link cleanly. The F1 Cheats panel backend and value
 * editors live in x1_cheats.c and are registered from x1_debug_register(). */
#ifndef X1_CHEATS_H
#define X1_CHEATS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Combat toggles ---- */
bool x1_cheat_no_damage(void);
void x1_cheat_set_no_damage(bool enabled);

bool x1_cheat_infinite_ep(void);
void x1_cheat_set_infinite_ep(bool enabled);

bool x1_cheat_max_ap(void);
void x1_cheat_set_max_ap(bool enabled);

bool x1_cheat_max_boost(void);
void x1_cheat_set_max_boost(bool enabled);

bool x1_cheat_always_crit(void);
void x1_cheat_set_always_crit(bool enabled);

bool x1_cheat_one_hit_kill(void);
void x1_cheat_set_one_hit_kill(bool enabled);

/* ---- Items & Loot toggles ---- */
bool x1_cheat_guaranteed_drops(void);
void x1_cheat_set_guaranteed_drops(bool enabled);

bool x1_cheat_guaranteed_rare_steal(void);
void x1_cheat_set_guaranteed_rare_steal(bool enabled);

bool x1_cheat_no_item_consume(void);
void x1_cheat_set_no_item_consume(bool enabled);

/* ---- Exploration toggles ---- */
bool x1_cheat_enemies_ignore(void);
void x1_cheat_set_enemies_ignore(bool enabled);

bool x1_cheat_no_encounters(void);
void x1_cheat_set_no_encounters(bool enabled);

/* ---- Reward multipliers (1..10, default 1) ---- */
int x1_cheat_exp_mult(void);
void x1_cheat_set_exp_mult(int mult);

int x1_cheat_tp_mult(void);
void x1_cheat_set_tp_mult(int mult);

int x1_cheat_ep_pts_mult(void);
void x1_cheat_set_ep_pts_mult(int mult);

int x1_cheat_sp_mult(void);
void x1_cheat_set_sp_mult(int mult);

int x1_cheat_gold_mult(void);
void x1_cheat_set_gold_mult(int mult);

/* Resets every toggle to false and every multiplier to 1. */
void x1_cheats_reset(void);

/* Turn-hook indirection: x1_cheats.c registers its drain callback here so
 * x1_module.c can call x1_cheats_turn() without pulling in overlay symbols. */
void x1_cheats_set_turn_hook(void (*fn)(void));
void x1_cheats_turn(void);

/* Registers the Episode I Cheats panel with zdbg_cheats (implemented in x1_cheats.c). */
void x1_cheats_register(void);

/* ---- Value-edit helpers (implemented in x1_cheats.c, useful for tests) ---- */
enum {
    X1_CHEAT_PTS_TP = 0,
    X1_CHEAT_PTS_EP = 1,
    X1_CHEAT_PTS_SP = 2
};

enum {
    X1_CHEAT_STAT_MAX_HP = 0,
    X1_CHEAT_STAT_MAX_EP = 1,
    X1_CHEAT_STAT_STR = 2,
    X1_CHEAT_STAT_VIT = 3,
    X1_CHEAT_STAT_EATK = 4,
    X1_CHEAT_STAT_EDEF = 5,
    X1_CHEAT_STAT_DEX = 6,
    X1_CHEAT_STAT_EVA = 7,
    X1_CHEAT_STAT_AGL = 8,
    X1_CHEAT_STAT_COUNT = 9
};

bool x1_cheats_read_gold(int64_t *out_value);
bool x1_cheats_apply_gold(int64_t delta);
bool x1_cheats_read_casino_coins(int64_t *out_value);
bool x1_cheats_apply_casino_coins(int64_t delta);
bool x1_cheats_apply_exp(int member_id, int64_t delta);
bool x1_cheats_apply_points(int member_id, int kind, int64_t delta);
bool x1_cheats_read_stat(int member_id, int stat_index, int *out_value);
bool x1_cheats_apply_stat(int member_id, int stat_index, int delta);
bool x1_cheats_apply_heal_party(void);

#ifdef __cplusplus
}
#endif

#endif /* X1_CHEATS_H */
