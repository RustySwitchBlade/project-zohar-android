/* Shared field quick-heal planner for the series: heals every party member to maximum HP using
 * field-usable medicinal items and party healing skills in the configured priority order. */
#ifndef ZOHAR_ENGINE_ZGS_QUICK_HEAL_H
#define ZOHAR_ENGINE_ZGS_QUICK_HEAL_H

#include "zohar/zbase.h"
#include "zohar/zgame.h"

ZOHAR_EXTERN_C_BEGIN

enum {
    ZGS_QUICK_HEAL_MAX_MEMBERS = 16,
    ZGS_QUICK_HEAL_MAX_ITEMS = 64,
    ZGS_QUICK_HEAL_MAX_SKILLS = 128,
    ZGS_QUICK_HEAL_MAX_STEPS = 256,
};

typedef struct ZgsQuickHealMember {
    int id;
    int hp;
    int max_hp;
    int ep;
    int reserve; /* nonzero for bench/reserve members, 0 for active frontline members */
} ZgsQuickHealMember;

typedef struct ZgsQuickHealItem {
    int id;
    int count;
    int all_party;  /* nonzero when the item heals every party member at once */
    int tier;       /* 0 for pure-HP medicinal items, 1 for combo HP+EP / full-restore items */
    int no_consume; /* nonzero when using the item does not decrement inventory stock */
} ZgsQuickHealItem;

typedef struct ZgsQuickHealSkill {
    int caster_index; /* index in the array returned by read_party */
    int caster_id;
    int skill_id;
    int ep_cost;
    int all_party; /* nonzero when the skill heals every party member at once */
    int self_only; /* nonzero when the skill can target only its caster */
} ZgsQuickHealSkill;

typedef struct ZgsQuickHealOps {
    /* Reads the current party members (effective HP, max HP, EP). Returns the member count. */
    int (*read_party)(void *ctx, ZgsQuickHealMember *out, int capacity);
    /* Lists currently held field-usable medicinal HP items (count > 0). Returns the item count. */
    int (*list_items)(void *ctx, ZgsQuickHealItem *out, int capacity);
    /* Predicts the raw HP restored by item_id on target_id without modifying state. */
    int (*predict_item_heal)(void *ctx, int item_id, int target_id);
    /* Applies item_id (single or party) and consumes one from inventory. Returns nonzero if applied. */
    int (*use_item)(void *ctx, int item_id, int target_id);
    /* Lists field-usable HP healing skills that a party member currently has enough EP to cast. */
    int (*list_skills)(void *ctx, const ZgsQuickHealMember *members, int member_count, ZgsQuickHealSkill *out,
                       int capacity);
    /* Predicts the raw HP restored by caster_id using skill_id on target_id without modifying state. */
    int (*predict_skill_heal)(void *ctx, int caster_id, int skill_id, int target_id);
    /* Casts skill_id from caster_id on target_id (single or party) and deducts EP. Returns nonzero if applied. */
    int (*use_skill)(void *ctx, int caster_id, int skill_id, int target_id);
} ZgsQuickHealOps;

typedef struct ZgsQuickHealResult {
    int outcome; /* ZGAME_QUICK_HEAL_* */
    int items_used;
    int skills_used;
    int ep_spent;
    int hp_restored;
} ZgsQuickHealResult;

typedef struct ZgsQuickHealPlanItem {
    int item_id;
    int used;
    int stock_before;
    int stock_after;
} ZgsQuickHealPlanItem;

typedef struct ZgsQuickHealPlanSkill {
    int caster_id;
    int skill_id;
    int casts;
    int ep_cost;
    int caster_ep_before;
    int caster_ep_after;
} ZgsQuickHealPlanSkill;

typedef struct ZgsQuickHealPlanMember {
    int member_id;
    int hp_before;
    int hp_after;
    int max_hp;
} ZgsQuickHealPlanMember;

typedef struct ZgsQuickHealPlan {
    int outcome; /* ZGAME_QUICK_HEAL_* */
    int items_used;
    int skills_used;
    int ep_spent;
    int hp_restored;
    int item_count;
    ZgsQuickHealPlanItem items[ZGAME_QUICK_HEAL_PREVIEW_MAX_ITEMS];
    int skill_count;
    ZgsQuickHealPlanSkill skills[ZGAME_QUICK_HEAL_PREVIEW_MAX_SKILLS];
    int member_count;
    ZgsQuickHealPlanMember members[ZGAME_QUICK_HEAL_PREVIEW_MAX_MEMBERS];
} ZgsQuickHealPlan;

/* Runs the two-phase field quick heal in the requested order (priority: ZGAME_QUICK_HEAL_ITEMS_FIRST
 * or ZGAME_QUICK_HEAL_SKILLS_FIRST) and writes the summary into out (when non-null). Returns the
 * ZGAME_QUICK_HEAL_* outcome. */
int zgs_quick_heal_run(const ZgsQuickHealOps *ops, void *ctx, int priority, ZgsQuickHealResult *out);

/* Simulates the same two-phase field quick heal without mutating game state (never calls use_item
 * or use_skill) and writes the per-item, per-skill, and per-member breakdown into out. Returns the
 * predicted ZGAME_QUICK_HEAL_* outcome. */
int zgs_quick_heal_plan(const ZgsQuickHealOps *ops, void *ctx, int priority, ZgsQuickHealPlan *out);

ZOHAR_EXTERN_C_END

#endif
