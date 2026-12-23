/* Unit tests for the shared two-phase field quick-heal planner (engine/zgs_quick_heal.h). */
#include "engine/zgs_quick_heal.h"
#include "ztest.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace {

struct FakeItemDef {
    int id = 0;
    int count = 0;
    int all_party = 0;
    int tier = 0;
    int heal_amount = 0;
    int percent_quarters = 0; /* when > 0, heals max_hp * percent_quarters / 4 */
    bool no_effect = false;
};

struct FakeSkillDef {
    int caster_id = 0;
    int skill_id = 0;
    int ep_cost = 0;
    int all_party = 0;
    int self_only = 0;
    int heal_amount = 0;
    bool no_effect = false;
};

struct FakeWorld {
    std::vector<ZgsQuickHealMember> party;
    std::vector<FakeItemDef> items;
    std::vector<FakeSkillDef> skills;
    std::vector<int> used_item_log;
    std::vector<int> used_skill_log;
    bool block_hp_change = false;
};

int fake_read_party(void *ctx, ZgsQuickHealMember *out, int capacity) {
    auto *w = static_cast<FakeWorld *>(ctx);
    int n = std::min(static_cast<int>(w->party.size()), capacity);
    for (int i = 0; i < n; i++)
        out[i] = w->party[i];
    return n;
}

int fake_list_items(void *ctx, ZgsQuickHealItem *out, int capacity) {
    auto *w = static_cast<FakeWorld *>(ctx);
    int n = 0;
    for (const FakeItemDef &it : w->items) {
        if (it.count <= 0 || n >= capacity)
            continue;
        out[n].id = it.id;
        out[n].count = it.count;
        out[n].all_party = it.all_party;
        out[n].tier = it.tier;
        n++;
    }
    return n;
}

int fake_predict_item(void *ctx, int item_id, int target_id) {
    auto *w = static_cast<FakeWorld *>(ctx);
    const FakeItemDef *item = nullptr;
    for (const FakeItemDef &it : w->items) {
        if (it.id == item_id) {
            item = &it;
            break;
        }
    }
    const ZgsQuickHealMember *target = nullptr;
    for (const ZgsQuickHealMember &m : w->party) {
        if (m.id == target_id) {
            target = &m;
            break;
        }
    }
    if (!item || !target)
        return 0;
    if (item->percent_quarters > 0)
        return target->max_hp * item->percent_quarters / 4;
    return item->heal_amount;
}

int fake_use_item(void *ctx, int item_id, int target_id) {
    auto *w = static_cast<FakeWorld *>(ctx);
    FakeItemDef *item = nullptr;
    for (FakeItemDef &it : w->items) {
        if (it.id == item_id) {
            item = &it;
            break;
        }
    }
    if (!item || item->count <= 0)
        return 0;
    item->count--;
    w->used_item_log.push_back(item_id);
    if (item->no_effect || w->block_hp_change)
        return 1;
    for (ZgsQuickHealMember &m : w->party) {
        if (!item->all_party && m.id != target_id)
            continue;
        int amount = item->percent_quarters > 0 ? m.max_hp * item->percent_quarters / 4 : item->heal_amount;
        m.hp = std::min(m.max_hp, m.hp + amount);
    }
    return 1;
}

int fake_list_skills(void *ctx, const ZgsQuickHealMember *members, int member_count, ZgsQuickHealSkill *out,
                     int capacity) {
    auto *w = static_cast<FakeWorld *>(ctx);
    int n = 0;
    for (const FakeSkillDef &sk : w->skills) {
        if (n >= capacity)
            break;
        int caster_idx = -1;
        for (int i = 0; i < member_count; i++) {
            if (members[i].id == sk.caster_id) {
                caster_idx = i;
                break;
            }
        }
        if (caster_idx < 0 || members[caster_idx].ep < sk.ep_cost)
            continue;
        out[n].caster_index = caster_idx;
        out[n].caster_id = sk.caster_id;
        out[n].skill_id = sk.skill_id;
        out[n].ep_cost = sk.ep_cost;
        out[n].all_party = sk.all_party;
        out[n].self_only = sk.self_only;
        n++;
    }
    return n;
}

int fake_predict_skill(void *ctx, int caster_id, int skill_id, int target_id) {
    (void)target_id;
    auto *w = static_cast<FakeWorld *>(ctx);
    for (const FakeSkillDef &sk : w->skills) {
        if (sk.caster_id == caster_id && sk.skill_id == skill_id)
            return sk.heal_amount;
    }
    return 0;
}

int fake_use_skill(void *ctx, int caster_id, int skill_id, int target_id) {
    auto *w = static_cast<FakeWorld *>(ctx);
    const FakeSkillDef *sk = nullptr;
    for (const FakeSkillDef &s : w->skills) {
        if (s.caster_id == caster_id && s.skill_id == skill_id) {
            sk = &s;
            break;
        }
    }
    ZgsQuickHealMember *caster = nullptr;
    for (ZgsQuickHealMember &m : w->party) {
        if (m.id == caster_id) {
            caster = &m;
            break;
        }
    }
    if (!sk || !caster || caster->ep < sk->ep_cost)
        return 0;
    caster->ep -= sk->ep_cost;
    w->used_skill_log.push_back(skill_id);
    if (sk->no_effect || w->block_hp_change)
        return 1;
    for (ZgsQuickHealMember &m : w->party) {
        if (!sk->all_party && m.id != target_id)
            continue;
        m.hp = std::min(m.max_hp, m.hp + sk->heal_amount);
    }
    return 1;
}

const ZgsQuickHealOps kOps = {
    fake_read_party,  fake_list_items,    fake_predict_item, fake_use_item,
    fake_list_skills, fake_predict_skill, fake_use_skill,
};

} // namespace

int main() {
    /* 1. Already at full HP: does nothing, consumes no items or EP. */
    {
        FakeWorld w;
        w.party = {{1, 500, 500, 20, 0}, {2, 600, 600, 15, 0}};
        w.items = {{1, 5, 0, 0, 150, 0, false}};
        w.skills = {{1, 1, 4, 0, 0, 200, false}};
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res),
                       ZGAME_QUICK_HEAL_ALREADY_FULL);
        ZTEST_CHECK_EQ(res.items_used, 0);
        ZTEST_CHECK_EQ(res.skills_used, 0);
        ZTEST_CHECK_EQ(res.ep_spent, 0);
        ZTEST_CHECK_EQ(w.items[0].count, 5);
        ZTEST_CHECK_EQ(w.party[0].ep, 20);
    }

    /* 2. Single injured member: picks smallest pure-HP item that finishes, avoiding overheal and Tier-1 combo items. */
    {
        FakeWorld w;
        w.party = {{1, 380, 500, 20, 0}, {2, 600, 600, 15, 0}}; /* missing 120 */
        w.items = {
            {1, 3, 0, 0, 150, 0, false},  /* pure HP small: exact best fit */
            {2, 3, 0, 0, 600, 0, false},  /* pure HP large: wasteful */
            {3, 3, 0, 1, 9999, 0, false}, /* HP+EP combo: Tier 1 */
        };
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(res.items_used, 1);
        ZTEST_CHECK_EQ(res.hp_restored, 120);
        ZTEST_CHECK_EQ(w.party[0].hp, 500);
        ZTEST_CHECK_EQ(w.items[0].count, 2);
        ZTEST_CHECK_EQ(w.items[1].count, 3);
        ZTEST_CHECK_EQ(w.items[2].count, 3);
    }

    /* 3. Large deficit uses strongest pure-HP item first, then finishes with smallest fit. */
    {
        FakeWorld w;
        w.party = {{1, 100, 600, 20, 0}}; /* missing 500 */
        w.items = {
            {1, 5, 0, 0, 150, 0, false},
            {2, 5, 0, 0, 300, 0, false},
        };
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(w.party[0].hp, 600);
        ZTEST_CHECK_EQ(res.items_used, 2);
        ZTEST_CHECK_EQ(w.items[1].count, 3); /* 300 -> 200 left -> 300 finishes (cheaper than 2x150) */
        ZTEST_CHECK_EQ(w.items[0].count, 5);
    }

    /* 4. Multiple injured members: prefers Tier-0 all-party item over multiple singles, but never prefers Tier-1 over
     *    Tier-0. */
    {
        FakeWorld w;
        w.party = {{1, 200, 500, 10, 0}, {2, 300, 600, 10, 0}, {3, 400, 600, 10, 1}};
        w.items = {
            {1, 5, 0, 0, 150, 0, false},  /* Tier 0 single */
            {2, 2, 1, 0, 400, 0, false},  /* Tier 0 party */
            {3, 2, 1, 1, 9999, 0, false}, /* Tier 1 party HP+EP */
        };
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(res.items_used, 1);
        ZTEST_CHECK_EQ(w.items[1].count, 1);
        ZTEST_CHECK_EQ(w.items[2].count, 2);
        ZTEST_CHECK_EQ(w.party[0].hp, 500);
        ZTEST_CHECK_EQ(w.party[1].hp, 600);
        ZTEST_CHECK_EQ(w.party[2].hp, 600);
    }

    /* 5. Pure-HP Tier-0 single items are used before Tier-1 HP+EP party items. */
    {
        FakeWorld w;
        w.party = {{1, 400, 500, 10, 0}, {2, 500, 600, 10, 0}};
        w.items = {
            {1, 2, 0, 0, 150, 0, false},  /* Tier 0 single */
            {2, 1, 1, 1, 9999, 0, false}, /* Tier 1 party */
        };
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(res.items_used, 2);
        ZTEST_CHECK_EQ(w.items[0].count, 0);
        ZTEST_CHECK_EQ(w.items[1].count, 1);
    }

    /* 6. Items run out mid-heal -> falls back to healing skills to top off remaining HP. */
    {
        FakeWorld w;
        w.party = {{1, 100, 500, 12, 0}, {2, 350, 500, 4, 0}}; /* missing 400 + 150 */
        w.items = {{1, 1, 0, 0, 200, 0, false}};               /* 1 single item -> brings member 1 to 300 */
        w.skills = {
            {1, 1, 4, 0, 0, 200, false}, /* single heal: 200 HP / 4 EP = 50 HP/EP */
            {1, 2, 8, 1, 0, 250, false}, /* party heal: (200+150=350) / 8 EP = 43.75 HP/EP */
        };
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(res.items_used, 1);
        ZTEST_CHECK_EQ(res.skills_used, 2);
        ZTEST_CHECK_EQ(res.ep_spent, 8);
        ZTEST_CHECK_EQ(w.party[0].hp, 500);
        ZTEST_CHECK_EQ(w.party[1].hp, 500);
        ZTEST_CHECK_EQ(w.items[0].count, 0);
    }

    /* 7. No items: chooses party heal over multiple single heals when more EP-efficient. */
    {
        FakeWorld w;
        w.party = {{1, 300, 500, 20, 0}, {2, 300, 500, 20, 0}, {3, 300, 500, 20, 1}};
        w.skills = {
            {1, 1, 4, 0, 0, 200, false}, /* 200/4 = 50 HP/EP */
            {1, 4, 8, 1, 0, 200, false}, /* 600/8 = 75 HP/EP */
            {3, 4, 8, 1, 0, 200, false}, /* reserve caster with same 75 HP/EP -> preferred! */
        };
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(res.items_used, 0);
        ZTEST_CHECK_EQ(res.skills_used, 1);
        ZTEST_CHECK_EQ(res.ep_spent, 8);
        ZTEST_CHECK_EQ(w.party[0].ep, 20); /* active caster untouched */
        ZTEST_CHECK_EQ(w.party[2].ep, 12); /* reserve caster spent 8 EP */
    }

    /* 8. Self-only skill heals only its caster and cannot heal another injured member. */
    {
        FakeWorld w;
        w.party = {{1, 200, 500, 10, 0}, {2, 200, 500, 10, 0}};
        w.skills = {{1, 74, 4, 0, 1, 300, false}}; /* self-only on member 1 */
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res), ZGAME_QUICK_HEAL_PARTIAL);
        ZTEST_CHECK_EQ(w.party[0].hp, 500);
        ZTEST_CHECK_EQ(w.party[1].hp, 200);
        ZTEST_CHECK_EQ(res.skills_used, 1);
        ZTEST_CHECK_EQ(res.ep_spent, 4);
    }

    /* 9. Zero-EP skill is strictly preferred over EP-costing skill. */
    {
        FakeWorld w;
        w.party = {{1, 300, 500, 10, 0}};
        w.skills = {
            {1, 1, 4, 0, 0, 500, false},
            {1, 2, 0, 0, 0, 200, false},
        };
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(res.skills_used, 1);
        ZTEST_CHECK_EQ(res.ep_spent, 0);
        ZTEST_CHECK_EQ(w.party[0].ep, 10);
    }

    /* 10. Injured party with no items and insufficient EP returns UNAVAILABLE. */
    {
        FakeWorld w;
        w.party = {{1, 100, 500, 3, 0}, {2, 200, 500, 0, 0}};
        w.skills = {{1, 1, 4, 0, 0, 200, false}};
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res), ZGAME_QUICK_HEAL_UNAVAILABLE);
        ZTEST_CHECK_EQ(res.items_used, 0);
        ZTEST_CHECK_EQ(res.skills_used, 0);
        ZTEST_CHECK_EQ(res.ep_spent, 0);
        ZTEST_CHECK_EQ(w.party[0].hp, 100);
    }

    /* 11. Loop guard stops immediately if HP does not increase (e.g. god-mode / zero-effect). */
    {
        FakeWorld w;
        w.party = {{1, 100, 500, 20, 0}};
        w.items = {{1, 10, 0, 0, 150, 0, false}};
        w.skills = {{1, 1, 4, 0, 0, 200, false}};
        w.block_hp_change = true;
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &res), ZGAME_QUICK_HEAL_UNAVAILABLE);
        ZTEST_CHECK_EQ(w.used_item_log.size(), 1u);
        ZTEST_CHECK_EQ(w.used_skill_log.size(), 1u);
        ZTEST_CHECK_EQ(res.items_used, 0);
        ZTEST_CHECK_EQ(res.skills_used, 0);
    }

    /* 12. Skills-first priority: uses healing skills without touching items when EP suffices. */
    {
        FakeWorld w;
        w.party = {{1, 300, 500, 12, 0}, {2, 300, 500, 12, 0}};
        w.items = {{1, 5, 0, 0, 200, 0, false}, {2, 2, 1, 0, 250, 0, false}};
        w.skills = {{1, 4, 8, 1, 0, 200, false}}; /* party heal: 400 HP / 8 EP */
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_SKILLS_FIRST, &res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(res.skills_used, 1);
        ZTEST_CHECK_EQ(res.ep_spent, 8);
        ZTEST_CHECK_EQ(res.items_used, 0);
        ZTEST_CHECK_EQ(w.items[0].count, 5);
        ZTEST_CHECK_EQ(w.items[1].count, 2);
        ZTEST_CHECK_EQ(w.party[0].hp, 500);
        ZTEST_CHECK_EQ(w.party[1].hp, 500);
    }

    /* 13. Skills-first priority: when EP runs out mid-heal, falls back to medicinal items (pure HP before HP+EP). */
    {
        FakeWorld w;
        w.party = {{1, 100, 500, 4, 0}}; /* missing 400; 1 cast heals 200, then 0 EP left -> falls back to items */
        w.items = {{1, 3, 0, 0, 250, 0, false}, {2, 2, 0, 1, 9999, 0, false}};
        w.skills = {{1, 1, 4, 0, 0, 200, false}};
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_SKILLS_FIRST, &res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(res.skills_used, 1);
        ZTEST_CHECK_EQ(res.ep_spent, 4);
        ZTEST_CHECK_EQ(res.items_used, 1);
        ZTEST_CHECK_EQ(w.items[0].count, 2);
        ZTEST_CHECK_EQ(w.items[1].count, 2);
        ZTEST_CHECK_EQ(w.party[0].hp, 500);
        ZTEST_CHECK_EQ(w.party[0].ep, 0);
    }

    /* 14. Skills-first priority with no healing skills falls back directly to medicinal items. */
    {
        FakeWorld w;
        w.party = {{1, 350, 500, 20, 0}};
        w.items = {{1, 2, 0, 0, 150, 0, false}};
        ZgsQuickHealResult res = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_run(&kOps, &w, ZGAME_QUICK_HEAL_SKILLS_FIRST, &res), ZGAME_QUICK_HEAL_FULL);
        ZTEST_CHECK_EQ(res.skills_used, 0);
        ZTEST_CHECK_EQ(res.items_used, 1);
        ZTEST_CHECK_EQ(w.party[0].hp, 500);
    }

    /* 15. Dry-run planner (zgs_quick_heal_plan) matches run without mutating HP, EP, or inventory. */
    {
        FakeWorld w;
        w.party = {{1, 100, 500, 12, 0}, {2, 350, 500, 4, 0}};
        w.items = {{1, 1, 0, 0, 200, 0, false}};
        w.skills = {
            {1, 1, 4, 0, 0, 200, false},
            {1, 2, 8, 1, 0, 250, false},
        };
        ZgsQuickHealPlan plan = {};
        ZTEST_CHECK_EQ(zgs_quick_heal_plan(&kOps, &w, ZGAME_QUICK_HEAL_ITEMS_FIRST, &plan), ZGAME_QUICK_HEAL_FULL);
        /* World must remain completely untouched after planning. */
        ZTEST_CHECK_EQ(w.party[0].hp, 100);
        ZTEST_CHECK_EQ(w.party[0].ep, 12);
        ZTEST_CHECK_EQ(w.party[1].hp, 350);
        ZTEST_CHECK_EQ(w.items[0].count, 1);
        ZTEST_CHECK(w.used_item_log.empty());
        ZTEST_CHECK(w.used_skill_log.empty());
        /* Breakdown matches the actual run. */
        ZTEST_CHECK_EQ(plan.items_used, 1);
        ZTEST_CHECK_EQ(plan.skills_used, 2);
        ZTEST_CHECK_EQ(plan.ep_spent, 8);
        ZTEST_CHECK_EQ(plan.hp_restored, 550);
        ZTEST_CHECK_EQ(plan.item_count, 1);
        ZTEST_CHECK_EQ(plan.items[0].item_id, 1);
        ZTEST_CHECK_EQ(plan.items[0].used, 1);
        ZTEST_CHECK_EQ(plan.items[0].stock_before, 1);
        ZTEST_CHECK_EQ(plan.items[0].stock_after, 0);
        ZTEST_CHECK_EQ(plan.skill_count, 1);
        ZTEST_CHECK_EQ(plan.skills[0].caster_id, 1);
        ZTEST_CHECK_EQ(plan.skills[0].skill_id, 1);
        ZTEST_CHECK_EQ(plan.skills[0].casts, 2);
        ZTEST_CHECK_EQ(plan.skills[0].ep_cost, 8);
        ZTEST_CHECK_EQ(plan.skills[0].caster_ep_before, 12);
        ZTEST_CHECK_EQ(plan.skills[0].caster_ep_after, 4);
        ZTEST_CHECK_EQ(plan.member_count, 2);
        ZTEST_CHECK_EQ(plan.members[0].hp_before, 100);
        ZTEST_CHECK_EQ(plan.members[0].hp_after, 500);
        ZTEST_CHECK_EQ(plan.members[1].hp_before, 350);
        ZTEST_CHECK_EQ(plan.members[1].hp_after, 500);
    }

    ZTEST_END();
}
