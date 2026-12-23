/* Episode I runtime cheats atomic state and turn-hook indirection (x1_cheats.h).
 *
 * Kept intentionally free of overlay and game-record dependencies so tests linking
 * zohar_x1_port without ov01 never pull in battle-overlay symbols. */
#include "x1_cheats.h"

#define X1_CHEAT_MULT_MIN 1
#define X1_CHEAT_MULT_MAX 10

static int s_no_damage;
static int s_infinite_ep;
static int s_max_ap;
static int s_max_boost;
static int s_always_crit;
static int s_one_hit_kill;
static int s_guaranteed_drops;
static int s_guaranteed_rare_steal;
static int s_no_item_consume;
static int s_enemies_ignore;
static int s_no_encounters;

static int s_exp_mult = 1;
static int s_tp_mult = 1;
static int s_ep_pts_mult = 1;
static int s_sp_mult = 1;
static int s_gold_mult = 1;

static void (*s_turn_hook)(void);

static int clamp_mult(int value) {
    if (value < X1_CHEAT_MULT_MIN)
        return X1_CHEAT_MULT_MIN;
    if (value > X1_CHEAT_MULT_MAX)
        return X1_CHEAT_MULT_MAX;
    return value;
}

static bool load_flag(const int *slot) {
    return __atomic_load_n(slot, __ATOMIC_RELAXED) != 0;
}

static void store_flag(int *slot, bool enabled) {
    __atomic_store_n(slot, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

static int load_mult(const int *slot) {
    return clamp_mult(__atomic_load_n(slot, __ATOMIC_RELAXED));
}

static void store_mult(int *slot, int mult) {
    __atomic_store_n(slot, clamp_mult(mult), __ATOMIC_RELAXED);
}

bool x1_cheat_no_damage(void) {
    return load_flag(&s_no_damage);
}
void x1_cheat_set_no_damage(bool enabled) {
    store_flag(&s_no_damage, enabled);
}

bool x1_cheat_infinite_ep(void) {
    return load_flag(&s_infinite_ep);
}
void x1_cheat_set_infinite_ep(bool enabled) {
    store_flag(&s_infinite_ep, enabled);
}

bool x1_cheat_max_ap(void) {
    return load_flag(&s_max_ap);
}
void x1_cheat_set_max_ap(bool enabled) {
    store_flag(&s_max_ap, enabled);
}

bool x1_cheat_max_boost(void) {
    return load_flag(&s_max_boost);
}
void x1_cheat_set_max_boost(bool enabled) {
    store_flag(&s_max_boost, enabled);
}

bool x1_cheat_always_crit(void) {
    return load_flag(&s_always_crit);
}
void x1_cheat_set_always_crit(bool enabled) {
    store_flag(&s_always_crit, enabled);
}

bool x1_cheat_one_hit_kill(void) {
    return load_flag(&s_one_hit_kill);
}
void x1_cheat_set_one_hit_kill(bool enabled) {
    store_flag(&s_one_hit_kill, enabled);
}

bool x1_cheat_guaranteed_drops(void) {
    return load_flag(&s_guaranteed_drops);
}
void x1_cheat_set_guaranteed_drops(bool enabled) {
    store_flag(&s_guaranteed_drops, enabled);
}

bool x1_cheat_guaranteed_rare_steal(void) {
    return load_flag(&s_guaranteed_rare_steal);
}
void x1_cheat_set_guaranteed_rare_steal(bool enabled) {
    store_flag(&s_guaranteed_rare_steal, enabled);
}

bool x1_cheat_no_item_consume(void) {
    return load_flag(&s_no_item_consume);
}
void x1_cheat_set_no_item_consume(bool enabled) {
    store_flag(&s_no_item_consume, enabled);
}

bool x1_cheat_enemies_ignore(void) {
    return load_flag(&s_enemies_ignore);
}
void x1_cheat_set_enemies_ignore(bool enabled) {
    store_flag(&s_enemies_ignore, enabled);
}

bool x1_cheat_no_encounters(void) {
    return load_flag(&s_no_encounters);
}
void x1_cheat_set_no_encounters(bool enabled) {
    store_flag(&s_no_encounters, enabled);
}

int x1_cheat_exp_mult(void) {
    return load_mult(&s_exp_mult);
}
void x1_cheat_set_exp_mult(int mult) {
    store_mult(&s_exp_mult, mult);
}

int x1_cheat_tp_mult(void) {
    return load_mult(&s_tp_mult);
}
void x1_cheat_set_tp_mult(int mult) {
    store_mult(&s_tp_mult, mult);
}

int x1_cheat_ep_pts_mult(void) {
    return load_mult(&s_ep_pts_mult);
}
void x1_cheat_set_ep_pts_mult(int mult) {
    store_mult(&s_ep_pts_mult, mult);
}

int x1_cheat_sp_mult(void) {
    return load_mult(&s_sp_mult);
}
void x1_cheat_set_sp_mult(int mult) {
    store_mult(&s_sp_mult, mult);
}

int x1_cheat_gold_mult(void) {
    return load_mult(&s_gold_mult);
}
void x1_cheat_set_gold_mult(int mult) {
    store_mult(&s_gold_mult, mult);
}

void x1_cheats_reset(void) {
    x1_cheat_set_no_damage(false);
    x1_cheat_set_infinite_ep(false);
    x1_cheat_set_max_ap(false);
    x1_cheat_set_max_boost(false);
    x1_cheat_set_always_crit(false);
    x1_cheat_set_one_hit_kill(false);
    x1_cheat_set_guaranteed_drops(false);
    x1_cheat_set_guaranteed_rare_steal(false);
    x1_cheat_set_no_item_consume(false);
    x1_cheat_set_enemies_ignore(false);
    x1_cheat_set_no_encounters(false);

    x1_cheat_set_exp_mult(1);
    x1_cheat_set_tp_mult(1);
    x1_cheat_set_ep_pts_mult(1);
    x1_cheat_set_sp_mult(1);
    x1_cheat_set_gold_mult(1);
}

void x1_cheats_set_turn_hook(void (*fn)(void)) {
    __atomic_store_n(&s_turn_hook, fn, __ATOMIC_RELEASE);
}

void x1_cheats_turn(void) {
    void (*fn)(void) = __atomic_load_n(&s_turn_hook, __ATOMIC_ACQUIRE);
    if (fn != 0)
        fn();
}
