/* Pure atomic state for Episode III runtime cheats (x3_cheats.h).
 *
 * Kept separate from x3_cheats.c with zero overlay or game-record dependencies so lightweight
 * unit tests linking zohar_x3_port without ov02 never hit undefined symbols. */
#include "x3_cheats.h"

#define X3_CHEAT_MULT_MIN 1
#define X3_CHEAT_MULT_MAX 10

static int s_no_damage;
static int s_no_break;
static int s_infinite_ep;
static int s_max_boost;
static int s_max_anima;
static int s_always_crit;
static int s_one_hit_kill;
static int s_guaranteed_drops;
static int s_guaranteed_steal;
static int s_no_item_consume;
static int s_enemies_ignore;
static int s_no_encounters;

static int s_exp_mult = 1;
static int s_sp_mult = 1;
static int s_gold_mult = 1;

static void (*s_turn_hook)(void);

static int clamp_mult(int mult) {
    if (mult < X3_CHEAT_MULT_MIN)
        return X3_CHEAT_MULT_MIN;
    if (mult > X3_CHEAT_MULT_MAX)
        return X3_CHEAT_MULT_MAX;
    return mult;
}

void x3_cheats_reset(void) {
    __atomic_store_n(&s_no_damage, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_no_break, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_infinite_ep, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_max_boost, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_max_anima, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_always_crit, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_one_hit_kill, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_guaranteed_drops, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_guaranteed_steal, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_no_item_consume, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_enemies_ignore, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_no_encounters, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_exp_mult, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&s_sp_mult, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&s_gold_mult, 1, __ATOMIC_RELAXED);
}

void x3_cheats_set_turn_hook(void (*fn)(void)) {
    __atomic_store_n(&s_turn_hook, fn, __ATOMIC_RELEASE);
}

void x3_cheats_turn(void) {
    void (*fn)(void) = __atomic_load_n(&s_turn_hook, __ATOMIC_ACQUIRE);

    if (fn)
        fn();
}

bool x3_cheat_no_damage(void) {
    return __atomic_load_n(&s_no_damage, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_no_damage(bool enabled) {
    __atomic_store_n(&s_no_damage, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_no_break(void) {
    return __atomic_load_n(&s_no_break, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_no_break(bool enabled) {
    __atomic_store_n(&s_no_break, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_infinite_ep(void) {
    return __atomic_load_n(&s_infinite_ep, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_infinite_ep(bool enabled) {
    __atomic_store_n(&s_infinite_ep, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_max_boost(void) {
    return __atomic_load_n(&s_max_boost, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_max_boost(bool enabled) {
    __atomic_store_n(&s_max_boost, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_max_anima(void) {
    return __atomic_load_n(&s_max_anima, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_max_anima(bool enabled) {
    __atomic_store_n(&s_max_anima, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_always_crit(void) {
    return __atomic_load_n(&s_always_crit, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_always_crit(bool enabled) {
    __atomic_store_n(&s_always_crit, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_one_hit_kill(void) {
    return __atomic_load_n(&s_one_hit_kill, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_one_hit_kill(bool enabled) {
    __atomic_store_n(&s_one_hit_kill, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_guaranteed_drops(void) {
    return __atomic_load_n(&s_guaranteed_drops, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_guaranteed_drops(bool enabled) {
    __atomic_store_n(&s_guaranteed_drops, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_guaranteed_steal(void) {
    return __atomic_load_n(&s_guaranteed_steal, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_guaranteed_steal(bool enabled) {
    __atomic_store_n(&s_guaranteed_steal, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_no_item_consume(void) {
    return __atomic_load_n(&s_no_item_consume, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_no_item_consume(bool enabled) {
    __atomic_store_n(&s_no_item_consume, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_enemies_ignore(void) {
    return __atomic_load_n(&s_enemies_ignore, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_enemies_ignore(bool enabled) {
    __atomic_store_n(&s_enemies_ignore, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool x3_cheat_no_encounters(void) {
    return __atomic_load_n(&s_no_encounters, __ATOMIC_RELAXED) != 0;
}
void x3_cheat_set_no_encounters(bool enabled) {
    __atomic_store_n(&s_no_encounters, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

int x3_cheat_exp_mult(void) {
    return __atomic_load_n(&s_exp_mult, __ATOMIC_RELAXED);
}
void x3_cheat_set_exp_mult(int mult) {
    __atomic_store_n(&s_exp_mult, clamp_mult(mult), __ATOMIC_RELAXED);
}

int x3_cheat_sp_mult(void) {
    return __atomic_load_n(&s_sp_mult, __ATOMIC_RELAXED);
}
void x3_cheat_set_sp_mult(int mult) {
    __atomic_store_n(&s_sp_mult, clamp_mult(mult), __ATOMIC_RELAXED);
}

int x3_cheat_gold_mult(void) {
    return __atomic_load_n(&s_gold_mult, __ATOMIC_RELAXED);
}
void x3_cheat_set_gold_mult(int mult) {
    __atomic_store_n(&s_gold_mult, clamp_mult(mult), __ATOMIC_RELAXED);
}
