/* Episode II runtime cheats state and F1 Cheats panel backend.
 *
 * State getters/setters and x2_cheats_turn() live in x2_cheats_state.c with zero overlay or
 * game-record dependencies so lightweight port tests do not pull in ov01. The panel registration,
 * value-edit queue, and live battle/field mutations live in x2_cheats.c. */
#ifndef X2_CHEATS_H
#define X2_CHEATS_H

#include "zohar/zbase.h"

ZOHAR_EXTERN_C_BEGIN

struct ZdbgCheatsBackend;

/* Combat toggles */
bool x2_cheat_no_damage(void);
void x2_cheat_set_no_damage(bool enabled);

bool x2_cheat_infinite_ep(void);
void x2_cheat_set_infinite_ep(bool enabled);

bool x2_cheat_max_boost(void);
void x2_cheat_set_max_boost(bool enabled);

bool x2_cheat_max_stock(void);
void x2_cheat_set_max_stock(bool enabled);

bool x2_cheat_always_crit(void);
void x2_cheat_set_always_crit(bool enabled);

bool x2_cheat_one_hit_kill(void);
void x2_cheat_set_one_hit_kill(bool enabled);

bool x2_cheat_anyone_escape(void);
void x2_cheat_set_anyone_escape(bool enabled);

/* Loot & item toggles */
bool x2_cheat_guaranteed_drops(void);
void x2_cheat_set_guaranteed_drops(bool enabled);

bool x2_cheat_guaranteed_rare_steal(void);
void x2_cheat_set_guaranteed_rare_steal(bool enabled);

bool x2_cheat_no_item_consume(void);
void x2_cheat_set_no_item_consume(bool enabled);

/* Exploration toggles */
bool x2_cheat_enemies_ignore(void);
void x2_cheat_set_enemies_ignore(bool enabled);

bool x2_cheat_no_encounters(void);
void x2_cheat_set_no_encounters(bool enabled);

/* Reward multipliers (1..10, default 1) */
int x2_cheat_exp_multiplier(void);
void x2_cheat_set_exp_multiplier(int value);

int x2_cheat_sp_multiplier(void);
void x2_cheat_set_sp_multiplier(int value);

int x2_cheat_cp_multiplier(void);
void x2_cheat_set_cp_multiplier(int value);

/* Resets every toggle to false and every multiplier to 1. */
void x2_cheats_reset(void);

/* Installs the per-frame main_turn callback (implemented by x2_cheats.c). */
void x2_cheats_set_turn_hook(void (*fn)(void));

/* Runs the installed turn hook on main_turn (no-op if none installed). */
void x2_cheats_turn(void);

/* Registers the Episode II Cheats panel under F1 -> Cheats and installs the turn hook. */
void x2_cheats_register(void);

/* Returns the registered backend descriptor (for unit tests). */
const struct ZdbgCheatsBackend *x2_cheats_backend(void);

ZOHAR_EXTERN_C_END

#endif
