/* Shared field quick-heal planner (engine/zgs_quick_heal.h). */
#include "engine/zgs_quick_heal.h"

#include <stdint.h>
#include <string.h>

static int party_missing(const ZgsQuickHealMember *members, int count, int *missing, int *injured_count,
                         int *most_injured) {
    int total = 0;
    int injured = 0;
    int worst = -1;
    int worst_missing = 0;
    int i;

    for (i = 0; i < count; i++) {
        int need = members[i].max_hp - members[i].hp;
        if (need < 0)
            need = 0;
        missing[i] = need;
        if (need > 0) {
            total += need;
            injured++;
            if (need > worst_missing) {
                worst_missing = need;
                worst = i;
            }
        }
    }
    *injured_count = injured;
    *most_injured = worst;
    return total;
}

typedef struct ItemChoice {
    int valid;
    int item_id;
    int target_id;
    int finishes_all;
    int gain;
    int overheal;
    int raw_heal;
    int healed_members;
} ItemChoice;

static int party_item_better(const ItemChoice *a, const ItemChoice *b) {
    if (!b->valid)
        return 1;
    if (a->finishes_all != b->finishes_all)
        return a->finishes_all > b->finishes_all;
    if (a->finishes_all) {
        if (a->overheal != b->overheal)
            return a->overheal < b->overheal;
        if (a->raw_heal != b->raw_heal)
            return a->raw_heal < b->raw_heal;
    } else {
        if (a->gain != b->gain)
            return a->gain > b->gain;
        if (a->overheal != b->overheal)
            return a->overheal < b->overheal;
    }
    return a->item_id < b->item_id;
}

static int single_item_better(const ItemChoice *a, const ItemChoice *b) {
    if (!b->valid)
        return 1;
    if (a->finishes_all != b->finishes_all)
        return a->finishes_all > b->finishes_all;
    if (a->finishes_all) {
        if (a->raw_heal != b->raw_heal)
            return a->raw_heal < b->raw_heal;
    } else {
        if (a->raw_heal != b->raw_heal)
            return a->raw_heal > b->raw_heal;
    }
    return a->item_id < b->item_id;
}

static int choose_item_for_tier(const ZgsQuickHealOps *ops, void *ctx, const ZgsQuickHealMember *members,
                                int member_count, const int *missing, int injured_count, int most_injured,
                                const ZgsQuickHealItem *items, int item_count, int tier, ItemChoice *chosen) {
    ItemChoice best_party;
    ItemChoice best_single;
    int i, m;

    memset(&best_party, 0, sizeof(best_party));
    memset(&best_single, 0, sizeof(best_single));

    for (i = 0; i < item_count; i++) {
        if (items[i].count <= 0 || items[i].tier != tier)
            continue;
        if (items[i].all_party) {
            ItemChoice cand;
            int all_done = 1;

            memset(&cand, 0, sizeof(cand));
            cand.item_id = items[i].id;
            cand.target_id = members[most_injured].id;
            for (m = 0; m < member_count; m++) {
                int pred;
                if (missing[m] <= 0)
                    continue;
                pred = ops->predict_item_heal(ctx, items[i].id, members[m].id);
                if (pred > 0) {
                    cand.healed_members++;
                    cand.raw_heal += pred;
                    if (pred >= missing[m]) {
                        cand.gain += missing[m];
                        cand.overheal += pred - missing[m];
                    } else {
                        cand.gain += pred;
                        all_done = 0;
                    }
                } else {
                    all_done = 0;
                }
            }
            if (cand.gain > 0) {
                cand.valid = 1;
                cand.finishes_all = all_done;
                if (party_item_better(&cand, &best_party))
                    best_party = cand;
            }
        } else {
            int target_idx = -1;
            int target_missing = 0;
            int pred = 0;
            for (m = 0; m < member_count; m++) {
                int p;
                if (missing[m] <= target_missing)
                    continue;
                p = ops->predict_item_heal(ctx, items[i].id, members[m].id);
                if (p > 0) {
                    target_idx = m;
                    target_missing = missing[m];
                    pred = p;
                }
            }
            if (target_idx >= 0) {
                ItemChoice cand;
                memset(&cand, 0, sizeof(cand));
                cand.valid = 1;
                cand.item_id = items[i].id;
                cand.target_id = members[target_idx].id;
                cand.raw_heal = pred;
                cand.finishes_all = pred >= missing[target_idx];
                cand.gain = cand.finishes_all ? missing[target_idx] : pred;
                cand.overheal = cand.finishes_all ? pred - missing[target_idx] : 0;
                cand.healed_members = 1;
                if (single_item_better(&cand, &best_single))
                    best_single = cand;
            }
        }
    }

    if (injured_count >= 2 && best_party.valid && best_party.healed_members >= 2) {
        *chosen = best_party;
        return 1;
    }
    if (best_single.valid) {
        *chosen = best_single;
        return 1;
    }
    if (best_party.valid) {
        *chosen = best_party;
        return 1;
    }
    return 0;
}

typedef struct SkillChoice {
    int valid;
    int caster_index;
    int caster_id;
    int caster_reserve;
    int caster_remaining_ep;
    int skill_id;
    int target_index;
    int target_id;
    int ep_cost;
    int gain;
    int overheal;
    int finishes_all;
} SkillChoice;

static int skill_choice_better(const SkillChoice *a, const SkillChoice *b) {
    if (!b->valid)
        return 1;
    if ((a->ep_cost == 0) != (b->ep_cost == 0))
        return a->ep_cost == 0;
    if (a->ep_cost > 0) {
        int64_t lhs = (int64_t)a->gain * (int64_t)b->ep_cost;
        int64_t rhs = (int64_t)b->gain * (int64_t)a->ep_cost;
        if (lhs != rhs)
            return lhs > rhs;
    }
    if (a->finishes_all != b->finishes_all)
        return a->finishes_all > b->finishes_all;
    if (a->gain != b->gain)
        return a->gain > b->gain;
    if (a->ep_cost != b->ep_cost)
        return a->ep_cost < b->ep_cost;
    if (a->caster_reserve != b->caster_reserve)
        return a->caster_reserve > b->caster_reserve;
    if (a->caster_remaining_ep != b->caster_remaining_ep)
        return a->caster_remaining_ep > b->caster_remaining_ep;
    if (a->overheal != b->overheal)
        return a->overheal < b->overheal;
    if (a->caster_index != b->caster_index)
        return a->caster_index < b->caster_index;
    if (a->skill_id != b->skill_id)
        return a->skill_id < b->skill_id;
    return a->target_index < b->target_index;
}

static int choose_skill(const ZgsQuickHealOps *ops, void *ctx, const ZgsQuickHealMember *members, int member_count,
                        const int *missing, int injured_count, int most_injured, const ZgsQuickHealSkill *skills,
                        int skill_count, SkillChoice *chosen) {
    SkillChoice best;
    int s, m;

    memset(&best, 0, sizeof(best));
    for (s = 0; s < skill_count; s++) {
        int ci = skills[s].caster_index;
        if (ci < 0 || ci >= member_count)
            continue;
        if (skills[s].ep_cost < 0 || members[ci].ep < skills[s].ep_cost)
            continue;

        if (skills[s].all_party) {
            SkillChoice cand;
            int all_done = 1;

            memset(&cand, 0, sizeof(cand));
            cand.caster_index = ci;
            cand.caster_id = skills[s].caster_id;
            cand.caster_reserve = members[ci].reserve != 0;
            cand.caster_remaining_ep = members[ci].ep - skills[s].ep_cost;
            cand.skill_id = skills[s].skill_id;
            cand.target_index = most_injured;
            cand.target_id = members[most_injured].id;
            cand.ep_cost = skills[s].ep_cost;
            for (m = 0; m < member_count; m++) {
                int pred;
                if (missing[m] <= 0)
                    continue;
                pred = ops->predict_skill_heal(ctx, skills[s].caster_id, skills[s].skill_id, members[m].id);
                if (pred > 0) {
                    if (pred >= missing[m]) {
                        cand.gain += missing[m];
                        cand.overheal += pred - missing[m];
                    } else {
                        cand.gain += pred;
                        all_done = 0;
                    }
                } else {
                    all_done = 0;
                }
            }
            if (cand.gain > 0) {
                cand.valid = 1;
                cand.finishes_all = all_done;
                if (skill_choice_better(&cand, &best))
                    best = cand;
            }
        } else if (skills[s].self_only) {
            int pred;
            if (missing[ci] <= 0)
                continue;
            pred = ops->predict_skill_heal(ctx, skills[s].caster_id, skills[s].skill_id, members[ci].id);
            if (pred > 0) {
                SkillChoice cand;
                memset(&cand, 0, sizeof(cand));
                cand.valid = 1;
                cand.caster_index = ci;
                cand.caster_id = skills[s].caster_id;
                cand.caster_reserve = members[ci].reserve != 0;
                cand.caster_remaining_ep = members[ci].ep - skills[s].ep_cost;
                cand.skill_id = skills[s].skill_id;
                cand.target_index = ci;
                cand.target_id = members[ci].id;
                cand.ep_cost = skills[s].ep_cost;
                cand.gain = pred >= missing[ci] ? missing[ci] : pred;
                cand.overheal = pred >= missing[ci] ? pred - missing[ci] : 0;
                cand.finishes_all = injured_count == 1 && pred >= missing[ci];
                if (skill_choice_better(&cand, &best))
                    best = cand;
            }
        } else {
            for (m = 0; m < member_count; m++) {
                int pred;
                if (missing[m] <= 0)
                    continue;
                pred = ops->predict_skill_heal(ctx, skills[s].caster_id, skills[s].skill_id, members[m].id);
                if (pred > 0) {
                    SkillChoice cand;
                    memset(&cand, 0, sizeof(cand));
                    cand.valid = 1;
                    cand.caster_index = ci;
                    cand.caster_id = skills[s].caster_id;
                    cand.caster_reserve = members[ci].reserve != 0;
                    cand.caster_remaining_ep = members[ci].ep - skills[s].ep_cost;
                    cand.skill_id = skills[s].skill_id;
                    cand.target_index = m;
                    cand.target_id = members[m].id;
                    cand.ep_cost = skills[s].ep_cost;
                    cand.gain = pred >= missing[m] ? missing[m] : pred;
                    cand.overheal = pred >= missing[m] ? pred - missing[m] : 0;
                    cand.finishes_all = injured_count == 1 && pred >= missing[m];
                    if (skill_choice_better(&cand, &best))
                        best = cand;
                }
            }
        }
    }
    if (!best.valid)
        return 0;
    *chosen = best;
    return 1;
}

static int find_member_ep(const ZgsQuickHealMember *members, int count, int id) {
    int i;
    for (i = 0; i < count; i++) {
        if (members[i].id == id)
            return members[i].ep;
    }
    return 0;
}

static int run_item_phase(const ZgsQuickHealOps *ops, void *ctx, ZgsQuickHealMember *members, int *member_count,
                          int *missing, int *injured_count, int *most_injured, int *total_missing,
                          ZgsQuickHealResult *result) {
    ZgsQuickHealItem items[ZGS_QUICK_HEAL_MAX_ITEMS];
    int step;

    if (!ops->list_items || !ops->predict_item_heal || !ops->use_item)
        return 0;
    for (step = 0; step < ZGS_QUICK_HEAL_MAX_STEPS && *total_missing > 0; step++) {
        int item_count;
        ItemChoice choice;
        int found = 0;
        int tier;
        int old_missing = *total_missing;

        memset(items, 0, sizeof(items));
        item_count = ops->list_items(ctx, items, ZGS_QUICK_HEAL_MAX_ITEMS);

        if (item_count > ZGS_QUICK_HEAL_MAX_ITEMS)
            item_count = ZGS_QUICK_HEAL_MAX_ITEMS;
        for (tier = 0; tier <= 1 && !found; tier++) {
            found = choose_item_for_tier(ops, ctx, members, *member_count, missing, *injured_count, *most_injured,
                                         items, item_count, tier, &choice);
        }
        if (!found)
            break;
        if (!ops->use_item(ctx, choice.item_id, choice.target_id))
            break;
        *member_count = ops->read_party(ctx, members, ZGS_QUICK_HEAL_MAX_MEMBERS);
        if (*member_count > ZGS_QUICK_HEAL_MAX_MEMBERS)
            *member_count = ZGS_QUICK_HEAL_MAX_MEMBERS;
        *total_missing = party_missing(members, *member_count, missing, injured_count, most_injured);
        if (*total_missing >= old_missing)
            break;
        result->items_used++;
        result->hp_restored += old_missing - *total_missing;
    }
    return 1;
}

static int run_skill_phase(const ZgsQuickHealOps *ops, void *ctx, ZgsQuickHealMember *members, int *member_count,
                           int *missing, int *injured_count, int *most_injured, int *total_missing,
                           ZgsQuickHealResult *result) {
    ZgsQuickHealSkill skills[ZGS_QUICK_HEAL_MAX_SKILLS];
    int step;

    if (!ops->list_skills || !ops->predict_skill_heal || !ops->use_skill)
        return 0;
    for (step = 0; step < ZGS_QUICK_HEAL_MAX_STEPS && *total_missing > 0; step++) {
        int skill_count = ops->list_skills(ctx, members, *member_count, skills, ZGS_QUICK_HEAL_MAX_SKILLS);
        SkillChoice choice;
        int old_missing = *total_missing;
        int old_ep;
        int new_ep;

        if (skill_count > ZGS_QUICK_HEAL_MAX_SKILLS)
            skill_count = ZGS_QUICK_HEAL_MAX_SKILLS;
        if (!choose_skill(ops, ctx, members, *member_count, missing, *injured_count, *most_injured, skills, skill_count,
                          &choice)) {
            break;
        }
        old_ep = members[choice.caster_index].ep;
        if (!ops->use_skill(ctx, choice.caster_id, choice.skill_id, choice.target_id))
            break;
        *member_count = ops->read_party(ctx, members, ZGS_QUICK_HEAL_MAX_MEMBERS);
        if (*member_count > ZGS_QUICK_HEAL_MAX_MEMBERS)
            *member_count = ZGS_QUICK_HEAL_MAX_MEMBERS;
        *total_missing = party_missing(members, *member_count, missing, injured_count, most_injured);
        if (*total_missing >= old_missing)
            break;
        new_ep = find_member_ep(members, *member_count, choice.caster_id);
        result->skills_used++;
        if (old_ep > new_ep)
            result->ep_spent += old_ep - new_ep;
        result->hp_restored += old_missing - *total_missing;
    }
    return 1;
}

int zgs_quick_heal_run(const ZgsQuickHealOps *ops, void *ctx, int priority, ZgsQuickHealResult *out) {
    ZgsQuickHealResult result;
    ZgsQuickHealMember members[ZGS_QUICK_HEAL_MAX_MEMBERS];
    int missing[ZGS_QUICK_HEAL_MAX_MEMBERS];
    int member_count;
    int injured_count = 0;
    int most_injured = -1;
    int total_missing;

    memset(&result, 0, sizeof(result));
    result.outcome = ZGAME_QUICK_HEAL_ALREADY_FULL;
    if (!ops || !ops->read_party) {
        if (out)
            *out = result;
        return result.outcome;
    }

    member_count = ops->read_party(ctx, members, ZGS_QUICK_HEAL_MAX_MEMBERS);
    if (member_count > ZGS_QUICK_HEAL_MAX_MEMBERS)
        member_count = ZGS_QUICK_HEAL_MAX_MEMBERS;
    if (member_count <= 0) {
        if (out)
            *out = result;
        return result.outcome;
    }
    total_missing = party_missing(members, member_count, missing, &injured_count, &most_injured);
    if (total_missing <= 0) {
        if (out)
            *out = result;
        return result.outcome;
    }

    if (priority == ZGAME_QUICK_HEAL_SKILLS_FIRST) {
        run_skill_phase(ops, ctx, members, &member_count, missing, &injured_count, &most_injured, &total_missing,
                        &result);
        if (total_missing > 0) {
            run_item_phase(ops, ctx, members, &member_count, missing, &injured_count, &most_injured, &total_missing,
                           &result);
        }
    } else {
        run_item_phase(ops, ctx, members, &member_count, missing, &injured_count, &most_injured, &total_missing,
                       &result);
        if (total_missing > 0) {
            run_skill_phase(ops, ctx, members, &member_count, missing, &injured_count, &most_injured, &total_missing,
                            &result);
        }
    }

    if (total_missing <= 0)
        result.outcome = ZGAME_QUICK_HEAL_FULL;
    else if (result.hp_restored > 0)
        result.outcome = ZGAME_QUICK_HEAL_PARTIAL;
    else
        result.outcome = ZGAME_QUICK_HEAL_UNAVAILABLE;

    if (out)
        *out = result;
    return result.outcome;
}

static void plan_record_item(ZgsQuickHealPlan *plan, int item_id, int stock_before, int no_consume) {
    int i;
    for (i = 0; i < plan->item_count; i++) {
        if (plan->items[i].item_id == item_id) {
            plan->items[i].used++;
            if (no_consume) {
                plan->items[i].stock_after = plan->items[i].stock_before;
            } else {
                plan->items[i].stock_after = plan->items[i].stock_before - plan->items[i].used;
                if (plan->items[i].stock_after < 0)
                    plan->items[i].stock_after = 0;
            }
            return;
        }
    }
    if (plan->item_count < ZGAME_QUICK_HEAL_PREVIEW_MAX_ITEMS) {
        ZgsQuickHealPlanItem *entry = &plan->items[plan->item_count++];
        entry->item_id = item_id;
        entry->used = 1;
        entry->stock_before = stock_before;
        entry->stock_after = no_consume ? stock_before : (stock_before > 0 ? stock_before - 1 : 0);
    }
}

static void plan_record_skill(ZgsQuickHealPlan *plan, int caster_id, int skill_id, int ep_cost, int ep_before_initial,
                              int ep_after_now) {
    int i;
    for (i = 0; i < plan->skill_count; i++) {
        if (plan->skills[i].caster_id == caster_id && plan->skills[i].skill_id == skill_id) {
            plan->skills[i].casts++;
            plan->skills[i].ep_cost += ep_cost;
            plan->skills[i].caster_ep_after = ep_after_now;
            return;
        }
    }
    if (plan->skill_count < ZGAME_QUICK_HEAL_PREVIEW_MAX_SKILLS) {
        ZgsQuickHealPlanSkill *entry = &plan->skills[plan->skill_count++];
        entry->caster_id = caster_id;
        entry->skill_id = skill_id;
        entry->casts = 1;
        entry->ep_cost = ep_cost;
        entry->caster_ep_before = ep_before_initial;
        entry->caster_ep_after = ep_after_now;
    }
}

static void plan_item_phase(const ZgsQuickHealOps *ops, void *ctx, ZgsQuickHealMember *members, int member_count,
                            int *missing, int *injured_count, int *most_injured, int *total_missing,
                            ZgsQuickHealItem *items, const int *initial_stock, int item_count, ZgsQuickHealPlan *plan) {
    int step;

    if (!ops->list_items || !ops->predict_item_heal || item_count <= 0)
        return;
    for (step = 0; step < ZGS_QUICK_HEAL_MAX_STEPS && *total_missing > 0; step++) {
        ItemChoice choice;
        int found = 0;
        int tier;
        int item_idx = -1;
        int old_missing = *total_missing;
        int i, m;

        for (tier = 0; tier <= 1 && !found; tier++) {
            found = choose_item_for_tier(ops, ctx, members, member_count, missing, *injured_count, *most_injured,
                                         items, item_count, tier, &choice);
        }
        if (!found)
            break;
        for (i = 0; i < item_count; i++) {
            if (items[i].id == choice.item_id) {
                item_idx = i;
                break;
            }
        }
        if (item_idx < 0 || items[item_idx].count <= 0)
            break;

        if (items[item_idx].all_party) {
            for (m = 0; m < member_count; m++) {
                int pred;
                if (missing[m] <= 0)
                    continue;
                pred = ops->predict_item_heal(ctx, choice.item_id, members[m].id);
                if (pred > 0) {
                    members[m].hp += pred;
                    if (members[m].hp > members[m].max_hp)
                        members[m].hp = members[m].max_hp;
                }
            }
        } else {
            for (m = 0; m < member_count; m++) {
                if (members[m].id == choice.target_id) {
                    int pred = ops->predict_item_heal(ctx, choice.item_id, members[m].id);
                    if (pred > 0) {
                        members[m].hp += pred;
                        if (members[m].hp > members[m].max_hp)
                            members[m].hp = members[m].max_hp;
                    }
                    break;
                }
            }
        }

        *total_missing = party_missing(members, member_count, missing, injured_count, most_injured);
        if (*total_missing >= old_missing)
            break;
        if (!items[item_idx].no_consume)
            items[item_idx].count--;
        plan->items_used++;
        plan->hp_restored += old_missing - *total_missing;
        plan_record_item(plan, choice.item_id, initial_stock[item_idx], items[item_idx].no_consume);
    }
}

static void plan_skill_phase(const ZgsQuickHealOps *ops, void *ctx, ZgsQuickHealMember *members,
                             const ZgsQuickHealMember *orig_members, int member_count, int *missing, int *injured_count,
                             int *most_injured, int *total_missing, ZgsQuickHealPlan *plan) {
    ZgsQuickHealSkill skills[ZGS_QUICK_HEAL_MAX_SKILLS];
    int step;

    if (!ops->list_skills || !ops->predict_skill_heal)
        return;
    for (step = 0; step < ZGS_QUICK_HEAL_MAX_STEPS && *total_missing > 0; step++) {
        int skill_count = ops->list_skills(ctx, members, member_count, skills, ZGS_QUICK_HEAL_MAX_SKILLS);
        SkillChoice choice;
        int old_missing = *total_missing;
        int is_party = 0;
        int s, m;

        if (skill_count > ZGS_QUICK_HEAL_MAX_SKILLS)
            skill_count = ZGS_QUICK_HEAL_MAX_SKILLS;
        if (!choose_skill(ops, ctx, members, member_count, missing, *injured_count, *most_injured, skills, skill_count,
                          &choice)) {
            break;
        }
        for (s = 0; s < skill_count; s++) {
            if (skills[s].caster_index == choice.caster_index && skills[s].skill_id == choice.skill_id) {
                is_party = skills[s].all_party != 0;
                break;
            }
        }
        if (is_party) {
            for (m = 0; m < member_count; m++) {
                int pred;
                if (missing[m] <= 0)
                    continue;
                pred = ops->predict_skill_heal(ctx, choice.caster_id, choice.skill_id, members[m].id);
                if (pred > 0) {
                    members[m].hp += pred;
                    if (members[m].hp > members[m].max_hp)
                        members[m].hp = members[m].max_hp;
                }
            }
        } else {
            int m_idx = choice.target_index;
            if (m_idx >= 0 && m_idx < member_count) {
                int pred = ops->predict_skill_heal(ctx, choice.caster_id, choice.skill_id, members[m_idx].id);
                if (pred > 0) {
                    members[m_idx].hp += pred;
                    if (members[m_idx].hp > members[m_idx].max_hp)
                        members[m_idx].hp = members[m_idx].max_hp;
                }
            }
        }

        *total_missing = party_missing(members, member_count, missing, injured_count, most_injured);
        if (*total_missing >= old_missing)
            break;
        if (choice.ep_cost > 0 && members[choice.caster_index].ep >= choice.ep_cost)
            members[choice.caster_index].ep -= choice.ep_cost;
        plan->skills_used++;
        plan->ep_spent += choice.ep_cost;
        plan->hp_restored += old_missing - *total_missing;
        plan_record_skill(plan, choice.caster_id, choice.skill_id, choice.ep_cost, orig_members[choice.caster_index].ep,
                          members[choice.caster_index].ep);
    }
}

int zgs_quick_heal_plan(const ZgsQuickHealOps *ops, void *ctx, int priority, ZgsQuickHealPlan *out) {
    ZgsQuickHealPlan plan;
    ZgsQuickHealMember orig_members[ZGS_QUICK_HEAL_MAX_MEMBERS];
    ZgsQuickHealMember sim_members[ZGS_QUICK_HEAL_MAX_MEMBERS];
    ZgsQuickHealItem sim_items[ZGS_QUICK_HEAL_MAX_ITEMS];
    int initial_stock[ZGS_QUICK_HEAL_MAX_ITEMS];
    int missing[ZGS_QUICK_HEAL_MAX_MEMBERS];
    int member_count;
    int item_count = 0;
    int injured_count = 0;
    int most_injured = -1;
    int total_missing;
    int i;

    memset(&plan, 0, sizeof(plan));
    plan.outcome = ZGAME_QUICK_HEAL_ALREADY_FULL;
    if (!ops || !ops->read_party) {
        if (out)
            *out = plan;
        return plan.outcome;
    }

    member_count = ops->read_party(ctx, orig_members, ZGS_QUICK_HEAL_MAX_MEMBERS);
    if (member_count > ZGS_QUICK_HEAL_MAX_MEMBERS)
        member_count = ZGS_QUICK_HEAL_MAX_MEMBERS;
    if (member_count <= 0) {
        if (out)
            *out = plan;
        return plan.outcome;
    }
    memcpy(sim_members, orig_members, (size_t)member_count * sizeof(ZgsQuickHealMember));
    total_missing = party_missing(sim_members, member_count, missing, &injured_count, &most_injured);
    if (total_missing <= 0) {
        if (out)
            *out = plan;
        return plan.outcome;
    }

    if (ops->list_items) {
        memset(sim_items, 0, sizeof(sim_items));
        item_count = ops->list_items(ctx, sim_items, ZGS_QUICK_HEAL_MAX_ITEMS);
        if (item_count > ZGS_QUICK_HEAL_MAX_ITEMS)
            item_count = ZGS_QUICK_HEAL_MAX_ITEMS;
        for (i = 0; i < item_count; i++)
            initial_stock[i] = sim_items[i].count;
    }

    if (priority == ZGAME_QUICK_HEAL_SKILLS_FIRST) {
        plan_skill_phase(ops, ctx, sim_members, orig_members, member_count, missing, &injured_count, &most_injured,
                         &total_missing, &plan);
        if (total_missing > 0) {
            plan_item_phase(ops, ctx, sim_members, member_count, missing, &injured_count, &most_injured, &total_missing,
                            sim_items, initial_stock, item_count, &plan);
        }
    } else {
        plan_item_phase(ops, ctx, sim_members, member_count, missing, &injured_count, &most_injured, &total_missing,
                        sim_items, initial_stock, item_count, &plan);
        if (total_missing > 0) {
            plan_skill_phase(ops, ctx, sim_members, orig_members, member_count, missing, &injured_count, &most_injured,
                             &total_missing, &plan);
        }
    }

    /* Update caster_ep_after for every skill entry to reflect the caster's final EP after all casts. */
    for (i = 0; i < plan.skill_count; i++) {
        int m;
        for (m = 0; m < member_count; m++) {
            if (sim_members[m].id == plan.skills[i].caster_id) {
                plan.skills[i].caster_ep_after = sim_members[m].ep;
                break;
            }
        }
    }

    for (i = 0; i < member_count && plan.member_count < ZGAME_QUICK_HEAL_PREVIEW_MAX_MEMBERS; i++) {
        if (orig_members[i].hp < orig_members[i].max_hp) {
            ZgsQuickHealPlanMember *entry = &plan.members[plan.member_count++];
            entry->member_id = orig_members[i].id;
            entry->hp_before = orig_members[i].hp;
            entry->hp_after = sim_members[i].hp;
            entry->max_hp = orig_members[i].max_hp;
        }
    }

    if (total_missing <= 0)
        plan.outcome = ZGAME_QUICK_HEAL_FULL;
    else if (plan.hp_restored > 0)
        plan.outcome = ZGAME_QUICK_HEAL_PARTIAL;
    else
        plan.outcome = ZGAME_QUICK_HEAL_UNAVAILABLE;

    if (out)
        *out = plan;
    return plan.outcome;
}
