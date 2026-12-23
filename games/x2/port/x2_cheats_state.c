/* Episode II runtime cheats atomic state (zero overlay or game-record dependencies). */
#include "x2_cheats.h"

#define X2_CHEAT_MULT_MIN 1
#define X2_CHEAT_MULT_MAX 10

static int s_no_damage;
static int s_infinite_ep;
static int s_max_boost;
static int s_max_stock;
static int s_always_crit;
static int s_one_hit_kill;
static int s_anyone_escape;
static int s_guaranteed_drops;
static int s_guaranteed_rare_steal;
static int s_no_item_consume;
static int s_enemies_ignore;
static int s_no_encounters;

static int s_exp_mult = 1;
static int s_sp_mult = 1;
static int s_cp_mult = 1;

static void (*s_turn_hook)(void);

static bool load_flag(const int *slot) {
    return __atomic_load_n(slot, __ATOMIC_RELAXED) != 0;
}

static void store_flag(int *slot, bool enabled) {
    __atomic_store_n(slot, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

static int clamp_mult(int value) {
    if (value < X2_CHEAT_MULT_MIN)
        return X2_CHEAT_MULT_MIN;
    if (value > X2_CHEAT_MULT_MAX)
        return X2_CHEAT_MULT_MAX;
    return value;
}

static int load_mult(const int *slot) {
    return clamp_mult(__atomic_load_n(slot, __ATOMIC_RELAXED));
}

static void store_mult(int *slot, int value) {
    __atomic_store_n(slot, clamp_mult(value), __ATOMIC_RELAXED);
}

bool x2_cheat_no_damage(void) { return load_flag(&s_no_damage); }
void x2_cheat_set_no_damage(bool enabled) { store_flag(&s_no_damage, enabled); }

bool x2_cheat_infinite_ep(void) { return load_flag(&s_infinite_ep); }
void x2_cheat_set_infinite_ep(bool enabled) { store_flag(&s_infinite_ep, enabled); }

bool x2_cheat_max_boost(void) { return load_flag(&s_max_boost); }
void x2_cheat_set_max_boost(bool enabled) { store_flag(&s_max_boost, enabled); }

bool x2_cheat_max_stock(void) { return load_flag(&s_max_stock); }
void x2_cheat_set_max_stock(bool enabled) { store_flag(&s_max_stock, enabled); }

bool x2_cheat_always_crit(void) { return load_flag(&s_always_crit); }
void x2_cheat_set_always_crit(bool enabled) { store_flag(&s_always_crit, enabled); }

bool x2_cheat_one_hit_kill(void) { return load_flag(&s_one_hit_kill); }
void x2_cheat_set_one_hit_kill(bool enabled) { store_flag(&s_one_hit_kill, enabled); }

bool x2_cheat_anyone_escape(void) { return load_flag(&s_anyone_escape); }
void x2_cheat_set_anyone_escape(bool enabled) { store_flag(&s_anyone_escape, enabled); }

bool x2_cheat_guaranteed_drops(void) { return load_flag(&s_guaranteed_drops); }
void x2_cheat_set_guaranteed_drops(bool enabled) { store_flag(&s_guaranteed_drops, enabled); }

bool x2_cheat_guaranteed_rare_steal(void) { return load_flag(&s_guaranteed_rare_steal); }
void x2_cheat_set_guaranteed_rare_steal(bool enabled) { store_flag(&s_guaranteed_rare_steal, enabled); }

bool x2_cheat_no_item_consume(void) { return load_flag(&s_no_item_consume); }
void x2_cheat_set_no_item_consume(bool enabled) { store_flag(&s_no_item_consume, enabled); }

bool x2_cheat_enemies_ignore(void) { return load_flag(&s_enemies_ignore); }
void x2_cheat_set_enemies_ignore(bool enabled) { store_flag(&s_enemies_ignore, enabled); }

bool x2_cheat_no_encounters(void) { return load_flag(&s_no_encounters); }
void x2_cheat_set_no_encounters(bool enabled) { store_flag(&s_no_encounters, enabled); }

int x2_cheat_exp_multiplier(void) { return load_mult(&s_exp_mult); }
void x2_cheat_set_exp_multiplier(int value) { store_mult(&s_exp_mult, value); }

int x2_cheat_sp_multiplier(void) { return load_mult(&s_sp_mult); }
void x2_cheat_set_sp_multiplier(int value) { store_mult(&s_sp_mult, value); }

int x2_cheat_cp_multiplier(void) { return load_mult(&s_cp_mult); }
void x2_cheat_set_cp_multiplier(int value) { store_mult(&s_cp_mult, value); }

void x2_cheats_reset(void) {
    store_flag(&s_no_damage, false);
    store_flag(&s_infinite_ep, false);
    store_flag(&s_max_boost, false);
    store_flag(&s_max_stock, false);
    store_flag(&s_always_crit, false);
    store_flag(&s_one_hit_kill, false);
    store_flag(&s_anyone_escape, false);
    store_flag(&s_guaranteed_drops, false);
    store_flag(&s_guaranteed_rare_steal, false);
    store_flag(&s_no_item_consume, false);
    store_flag(&s_enemies_ignore, false);
    store_flag(&s_no_encounters, false);
    store_mult(&s_exp_mult, 1);
    store_mult(&s_sp_mult, 1);
    store_mult(&s_cp_mult, 1);
}

void x2_cheats_set_turn_hook(void (*fn)(void)) {
    __atomic_store_n(&s_turn_hook, fn, __ATOMIC_RELEASE);
}

void x2_cheats_turn(void) {
    void (*fn)(void) = __atomic_load_n(&s_turn_hook, __ATOMIC_ACQUIRE);

    if (fn != 0)
        fn();
}
