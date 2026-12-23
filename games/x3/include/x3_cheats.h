/* Episode III runtime Cheats state and registration (F1 -> Cheats). */
#ifndef X3_CHEATS_H
#define X3_CHEATS_H

#include "zohar/zbase.h"

ZOHAR_EXTERN_C_BEGIN

/* Resets every toggle to off and every multiplier to x1. Safe from any thread. */
void x3_cheats_reset(void);

/* Installs the per-frame drain hook called by x3_cheats_turn() (registered by x3_cheats_register). */
void x3_cheats_set_turn_hook(void (*fn)(void));

/* Drains queued cheat value mutations on the main thread when the game state is ready. */
void x3_cheats_turn(void);

/* Registers the Episode III Cheats panel with zdbg_cheats and installs the turn hook. */
void x3_cheats_register(void);

/* ---- Toggles (atomic reads, safe from any thread) ---- */
bool x3_cheat_no_damage(void);
void x3_cheat_set_no_damage(bool enabled);

bool x3_cheat_no_break(void);
void x3_cheat_set_no_break(bool enabled);

bool x3_cheat_infinite_ep(void);
void x3_cheat_set_infinite_ep(bool enabled);

bool x3_cheat_max_boost(void);
void x3_cheat_set_max_boost(bool enabled);

bool x3_cheat_max_anima(void);
void x3_cheat_set_max_anima(bool enabled);

bool x3_cheat_always_crit(void);
void x3_cheat_set_always_crit(bool enabled);

bool x3_cheat_one_hit_kill(void);
void x3_cheat_set_one_hit_kill(bool enabled);

bool x3_cheat_guaranteed_drops(void);
void x3_cheat_set_guaranteed_drops(bool enabled);

bool x3_cheat_guaranteed_steal(void);
void x3_cheat_set_guaranteed_steal(bool enabled);

bool x3_cheat_no_item_consume(void);
void x3_cheat_set_no_item_consume(bool enabled);

bool x3_cheat_enemies_ignore(void);
void x3_cheat_set_enemies_ignore(bool enabled);

bool x3_cheat_no_encounters(void);
void x3_cheat_set_no_encounters(bool enabled);

/* ---- Multipliers (1..10, default 1; atomic reads) ---- */
int x3_cheat_exp_mult(void);
void x3_cheat_set_exp_mult(int mult);

int x3_cheat_sp_mult(void);
void x3_cheat_set_sp_mult(int mult);

int x3_cheat_gold_mult(void);
void x3_cheat_set_gold_mult(int mult);

/* ---- Queued value-edit helpers (implemented in x3_cheats.c) ---- */
bool x3_cheats_queue_gold(int64_t delta);
bool x3_cheats_queue_exp(int member_id, int64_t delta);
bool x3_cheats_queue_sp(int member_id, int64_t delta);
bool x3_cheats_queue_stat(int member_id, const char *stat_id, int delta);
bool x3_cheats_queue_heal_party(void);
bool x3_cheats_read_member_value(int member_id, const char *value_id, int64_t *out_value);
bool x3_cheats_read_stat(int member_id, const char *stat_id, int *out_value);

ZOHAR_EXTERN_C_END

#endif /* X3_CHEATS_H */
