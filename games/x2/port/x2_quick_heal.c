/* Optional field quick-heal for Episode II (x2_quick_heal.h). */
#include "x2_quick_heal.h"

#include "x2_cheats.h"
#include "x2_debug_data.h"
#include "x2_module.h"
#include "x2_release.h"
#include "main/game_data.h"
#include "main/interp_update.h"
#include "main/menu_scene.h"
#include "main/menu_selection.h"
#include "main/msg_slot_core.h"
#include "main/msg_slot_start.h"
#include "main/msg_state.h"
#include "main/msg_window_close.h"
#include "main/msg_window_layout.h"
#include "main/msg_window_move.h"
#include "main/msg_window_open.h"
#include "main/msg_window_scroll.h"
#include "main/msg_window_text.h"
#include "main/pad.h"
#include "main/pt_member.h"
#include "main/se_bank_load.h"
#include "main/talk_scan.h"
#include "main/talk_script.h"
#include "main/xenoActor.h"
#include "main/ytachi_test.h"
#include "ov01/calc.h"
#include "ov01/data_box.h"
#include "ov01/data_record_get.h"

#include "zohar/zlog.h"

#include <stdio.h>
#include <string.h>

/* Selection flags of x2_selectionFlagTable (main/menu_selection.c). */
enum {
    X2_SEL_RESTORE_HP = 0x001,
    X2_SEL_RESTORE_EP = 0x002,
    X2_SEL_WHOLE_PARTY = 0x004,
    X2_SEL_RESTRICTED = 0x008,
    X2_SEL_DISABLED = 0x010,
    X2_SEL_SPLIT_ONLY = 0x020,
    X2_SEL_ANY_MODE = 0x040,
    X2_SEL_CLASS_POINTS = 0x080,
    X2_SEL_SKILL_POINTS = 0x100,
};

#define X2_USABLE_ITEM_COUNT 40
#define X2_RESTRICTED_STATE_FIRST 7u
#define X2_RESTRICTED_STATE_COUNT 2u
#define X2_ES_ZEBULUN_ID 12
#define X2_MOMO_ID 6
#define X2_SE_CURSOR 0x01000001
#define X2_SE_CONFIRM 0x01000002
#define X2_SE_REFUSE 0x01000003
#define X2_SE_OPEN 0x01000006
#define X2_SE_CANCEL 0x01000008

/* ov01/calc.c */
BattleUnit *x2_calcTotalParaMenuSub(int key, int contextIndex);
/* main/msg_state.c */
extern MsgWindow x2_msgWindow;
extern int x2_msgSlotIndex;
/* main/msg_window_scroll.c */
int x2_msgWindowAllInactive(MsgWindow *window);
/* main/msg_slot_start.c */
extern const char x2_textSlotStylePrefix[40];

/* Native Episode II in-game confirmation dialog state (stacked 2-slot x2_msgWindow). */
enum {
    X2_QH_DIALOG_IDLE = 0,
    X2_QH_DIALOG_ACTIVE = 1,
    X2_QH_DIALOG_CLOSING = 2,
};

#define X2_QH_WIN_SLIDE 0x20u
#define X2_QH_WIN_SWEEP 0x100u

/* Color tags in BBGGRR byte order with strictly lowercase hex (x2_xglFontParseHex rejects uppercase). */
#define X2_QH_COL_WHITE "$colffffff;"
#define X2_QH_COL_GOLD "$col78d0e8;"
#define X2_QH_COL_CYAN "$colf0e080;"

static int s_qh_state = X2_QH_DIALOG_IDLE;
static int s_qh_priority = ZGAME_QUICK_HEAL_ITEMS_FIRST;
static char s_qh_summary[512];
static char s_qh_choices[] = "Yes\nNo";

static int x2_qh_read_party(void *ctx, ZgsQuickHealMember *out, int capacity) {
    int split = x2_ptState.splitMode != 0;
    int start = split ? PARTY_FRONT_SLOTS : 0;
    int slot_count = split ? PARTY_BACK_SLOTS : PARTY_FRONT_SLOTS;
    int active_limit = split ? 2 : 3;
    int written = 0;
    int i;
    (void)ctx;

    for (i = 0; i < slot_count && written < capacity; i++) {
        const PartyMember *member = x2_ptState.slots[start + i];
        StatBlock *total;

        if (!member || member->id <= 0)
            continue;
        total = x2_calcTotalParaMenu(member->id);
        if (!total)
            continue;
        out[written].id = member->id;
        out[written].hp = total->hp;
        out[written].max_hp = total->maxHp;
        out[written].ep = total->ep;
        out[written].reserve = i >= active_limit;
        written++;
    }
    return written;
}

static int x2_qh_list_items(void *ctx, ZgsQuickHealItem *out, int capacity) {
    int split = x2_ptState.splitMode != 0;
    int written = 0;
    int id;
    (void)ctx;

    if (x2_selectionFlagTable[0] == 0)
        x2_selectionFlagTableInit();

    for (id = 1; id <= X2_USABLE_ITEM_COUNT && written < capacity; id++) {
        int count = x2_dataBoxChkCategory1(id);
        u16 flags;
        UsableItemRecord *item;
        TecRecord *tec;
        unsigned char eff;
        int all_party;
        int tier;

        if (count <= 0)
            continue;
        flags = x2_selectionFlagTable[id];
        if ((flags & X2_SEL_DISABLED) != 0)
            continue;
        if ((flags & X2_SEL_RESTRICTED) != 0 &&
            (unsigned int)(x2_ptState.nearbySearchType - X2_RESTRICTED_STATE_FIRST) >= X2_RESTRICTED_STATE_COUNT) {
            continue;
        }
        if ((flags & X2_SEL_ANY_MODE) == 0) {
            if (split) {
                if ((flags & X2_SEL_SPLIT_ONLY) == 0)
                    continue;
            } else if ((flags & X2_SEL_SPLIT_ONLY) != 0) {
                continue;
            }
        }
        if ((flags & (X2_SEL_SKILL_POINTS | X2_SEL_CLASS_POINTS)) != 0)
            continue;

        item = x2_usableItemRecordGet(id);
        if (!item || item->entry <= 0)
            continue;
        tec = x2_tecRecordGet(item->entry);
        if (!tec)
            continue;
        eff = tec->kindBits.effectFlags;
        if ((eff & (0x10u | 0x20u)) != 0)
            continue;

        if ((flags & X2_SEL_RESTORE_HP) != 0 && (eff & 0x01u) != 0 && item->amount > 0) {
            all_party = ((flags & X2_SEL_WHOLE_PARTY) != 0) || ((tec->flags & TEC_TARGET_ALL) != 0);
            tier = ((flags & X2_SEL_RESTORE_EP) != 0 || (eff & 0x02u) != 0) ? 1 : 0;
        } else if ((eff & 0x40u) != 0 && item->amount == 1) {
            /* Full-party restore item (x2_battleSlotsRestoreAll). */
            all_party = 1;
            tier = 1;
        } else {
            continue;
        }

        out[written].id = id;
        out[written].count = count;
        out[written].all_party = all_party;
        out[written].tier = tier;
        out[written].no_consume = x2_cheat_no_item_consume();
        written++;
    }
    return written;
}

static int x2_qh_predict_item_heal(void *ctx, int item_id, int target_id) {
    UsableItemRecord *item = x2_usableItemRecordGet(item_id);
    TecRecord *tec;
    BattleUnit *unit;
    int amount;
    int bonus;
    (void)ctx;

    if (!item || item->entry <= 0)
        return 0;
    tec = x2_tecRecordGet(item->entry);
    unit = x2_calcTotalParaMenuSub(target_id, 0);
    if (!tec || !unit || !unit->stats)
        return 0;
    if ((tec->kindBits.effectFlags & 0x40u) != 0 && item->amount == 1)
        return unit->stats->maxHp;
    if ((tec->kindBits.effectFlags & 0x01u) == 0 || item->amount <= 0)
        return 0;
    /* Mirrors x2_calcDmgItem (ov01/calc.c). */
    amount = (unit->stats->maxHp * item->amount) / 4;
    bonus = x2_calcSkill(unit, 0x800, 0x8000);
    if (bonus > 0)
        amount += (unit->stats->maxHp * bonus) / 100;
    if (amount > unit->stats->maxHp)
        amount = unit->stats->maxHp;
    return amount > 0 ? amount : 0;
}

static int x2_qh_use_item(void *ctx, int item_id, int target_id) {
    (void)ctx;
    if (x2_dataBoxChkCategory1(item_id) <= 0)
        return 0;
    return x2_calcUseItemMenu(target_id, item_id) != 0;
}

static int x2_qh_list_skills(void *ctx, const ZgsQuickHealMember *members, int member_count, ZgsQuickHealSkill *out,
                             int capacity) {
    int split = x2_ptState.splitMode != 0;
    int written = 0;
    int i, ether_id;
    (void)ctx;

    for (i = 0; i < member_count && written < capacity; i++) {
        int caster_id = members[i].id;
        int learn_owner = caster_id;

        /* In E.S. mode, only E.S. Zebulun (12) can cast field healing ethers, using MOMO's (6) learned list. */
        if (split) {
            if (caster_id != X2_ES_ZEBULUN_ID)
                continue;
            learn_owner = X2_MOMO_ID;
        }
        for (ether_id = 1; ether_id <= 3 && written < capacity; ether_id++) {
            EtherRecord *eth;
            TecRecord *tec;
            int cost;

            if (x2_dataSkillLearnGet(learn_owner, ether_id) == 0)
                continue;
            eth = x2_etherRecordGet(ether_id);
            if (!eth || eth->tecIndex <= 0)
                continue;
            tec = x2_tecRecordGet(eth->tecIndex);
            if (!tec || (tec->kindBits.kind != 2 && tec->kindBits.kind != 3))
                continue;
            if (tec->kindBits.kind == 2 && (tec->hitFlags & 0x20u) != 0)
                continue;
            cost = x2_cheat_infinite_ep() ? 0 : x2_calcTakeEpGetMenu(caster_id, ether_id);
            if (cost < 0 || members[i].ep < cost)
                continue;
            out[written].caster_index = i;
            out[written].caster_id = caster_id;
            out[written].skill_id = ether_id;
            out[written].ep_cost = cost;
            out[written].all_party = (ether_id == 3) || ((tec->flags & TEC_TARGET_ALL) != 0);
            out[written].self_only = 0;
            written++;
        }
    }
    return written;
}

static int x2_qh_predict_skill_heal(void *ctx, int caster_id, int skill_id, int target_id) {
    EtherRecord *eth = x2_etherRecordGet(skill_id);
    TecRecord *tec;
    BattleUnit *caster;
    BattleUnit *target;
    int amount;
    int damage;
    int factor;
    (void)ctx;

    if (!eth || eth->tecIndex <= 0)
        return 0;
    tec = x2_tecRecordGet(eth->tecIndex);
    caster = x2_calcTotalParaMenuSub(caster_id, 0);
    target = x2_calcTotalParaMenuSub(target_id, 1);
    if (!tec || !caster || !caster->stats || !target || !target->stats)
        return 0;
    if (tec->kindBits.kind != 2 && tec->kindBits.kind != 3)
        return 0;
    if (tec->kindBits.kind == 2 && (tec->hitFlags & 0x20u) != 0)
        return 0;
    /* Mirrors x2_calcUseEtherMenu -> x2_calcHitDmg -> x2_calcDmg (ov01/calc.c). */
    if ((tec->hitFlags & 0x400u) != 0)
        amount = (target->stats->maxHp * (int)tec->power) / 20;
    else
        amount = (int)caster->stats->magAttack * (int)tec->power;
    damage = 0;
    factor = x2_calcSkill(target, 0x800, 0x8000);
    if (factor > 0)
        damage += (amount * factor) / 100;
    if (tec->type == 1 && x2_actStepCounterValue() == 4)
        damage += amount / 2;
    damage += amount;
    return damage > 0 ? damage : 0;
}

static int x2_qh_use_skill(void *ctx, int caster_id, int skill_id, int target_id) {
    (void)ctx;
    return x2_calcUseEtherMenu(caster_id, target_id, skill_id) != 0;
}

int x2_quick_heal_on(void) {
    const ZGameRunArgs *session = x2_session();

    return session && session->quick_heal_on && session->quick_heal_on(session->service_user);
}

int x2_quick_heal_priority(void) {
    const ZGameRunArgs *session = x2_session();

    if (session && session->quick_heal_priority)
        return session->quick_heal_priority(session->service_user);
    return ZGAME_QUICK_HEAL_ITEMS_FIRST;
}

static const ZgsQuickHealOps x2_qh_ops = {
    x2_qh_read_party,  x2_qh_list_items,         x2_qh_predict_item_heal, x2_qh_use_item,
    x2_qh_list_skills, x2_qh_predict_skill_heal, x2_qh_use_skill,
};

int x2_quick_heal_run(int priority, ZgsQuickHealResult *out) {
    return zgs_quick_heal_run(&x2_qh_ops, 0, priority, out);
}

static void x2_qh_build_preview(int priority, ZGameQuickHealPreview *out) {
    ZgsQuickHealPlan plan;
    int ready = x2_debug_data_ready();
    int i;

    memset(out, 0, sizeof(*out));
    zgs_quick_heal_plan(&x2_qh_ops, 0, priority, &plan);
    out->outcome = plan.outcome;
    out->priority = priority;
    out->items_used = plan.items_used;
    out->skills_used = plan.skills_used;
    out->ep_spent = plan.ep_spent;
    out->hp_restored = plan.hp_restored;

    out->item_count = plan.item_count;
    for (i = 0; i < plan.item_count; i++) {
        const char *name = ready ? x2_debug_item_name(1, plan.items[i].item_id, out->items[i].name,
                                                      sizeof(out->items[i].name))
                                 : 0;
        if (!name || !name[0])
            snprintf(out->items[i].name, sizeof(out->items[i].name), "Item #%d", plan.items[i].item_id);
        out->items[i].used = plan.items[i].used;
        out->items[i].stock_before = plan.items[i].stock_before;
        out->items[i].stock_after = plan.items[i].stock_after;
    }

    out->skill_count = plan.skill_count;
    for (i = 0; i < plan.skill_count; i++) {
        const char *caster = ready ? x2_debug_member_name(plan.skills[i].caster_id, out->skills[i].caster,
                                                          sizeof(out->skills[i].caster))
                                   : 0;
        const char *skill = ready ? x2_debug_ether_name(plan.skills[i].skill_id, out->skills[i].name,
                                                        sizeof(out->skills[i].name))
                                  : 0;
        if (!caster || !caster[0])
            snprintf(out->skills[i].caster, sizeof(out->skills[i].caster), "Member #%d", plan.skills[i].caster_id);
        if (!skill || !skill[0])
            snprintf(out->skills[i].name, sizeof(out->skills[i].name), "Ether #%d", plan.skills[i].skill_id);
        out->skills[i].casts = plan.skills[i].casts;
        out->skills[i].ep_cost = plan.skills[i].ep_cost;
        out->skills[i].caster_ep_before = plan.skills[i].caster_ep_before;
        out->skills[i].caster_ep_after = plan.skills[i].caster_ep_after;
    }

    out->member_count = plan.member_count;
    for (i = 0; i < plan.member_count; i++) {
        const char *name = ready ? x2_debug_member_name(plan.members[i].member_id, out->members[i].name,
                                                        sizeof(out->members[i].name))
                                 : 0;
        if (!name || !name[0])
            snprintf(out->members[i].name, sizeof(out->members[i].name), "Member #%d", plan.members[i].member_id);
        out->members[i].hp_before = plan.members[i].hp_before;
        out->members[i].hp_after = plan.members[i].hp_after;
        out->members[i].max_hp = plan.members[i].max_hp;
    }
}

static int x2_quick_heal_confirm_on(void) {
    const ZGameRunArgs *session = x2_session();

    return session && session->quick_heal_confirm_on && session->quick_heal_confirm_on(session->service_user);
}

static void x2_qh_apply(int priority) {
    const ZGameRunArgs *session = x2_session();
    ZGameQuickHealPreview detail;
    ZgsQuickHealResult result;
    int outcome;

    x2_qh_build_preview(priority, &detail);
    outcome = x2_quick_heal_run(priority, &result);
    detail.outcome = outcome;
    detail.items_used = result.items_used;
    detail.skills_used = result.skills_used;
    detail.ep_spent = result.ep_spent;
    detail.hp_restored = result.hp_restored;

    zlog_write(zlog_channel("x2"), ZLOG_INFO, "quick heal (%s, %s): outcome=%d items=%d skills=%d ep=%d hp=%d",
               priority == ZGAME_QUICK_HEAL_SKILLS_FIRST ? "skills" : "items",
               x2_ptState.splitMode != 0 ? "es" : "foot", outcome, result.items_used, result.skills_used,
               result.ep_spent, result.hp_restored);
    if (outcome == ZGAME_QUICK_HEAL_FULL || outcome == ZGAME_QUICK_HEAL_PARTIAL)
        x2_seVoiceStartDefault(X2_SE_CONFIRM);
    else if (outcome == ZGAME_QUICK_HEAL_UNAVAILABLE)
        x2_seVoiceStartDefault(X2_SE_REFUSE);
    if (session && session->quick_heal_notice_detail)
        session->quick_heal_notice_detail(session->service_user, &detail);
    else if (session && session->quick_heal_notice)
        session->quick_heal_notice(session->service_user, outcome, result.items_used, result.ep_spent);
}

typedef struct X2QhBuf {
    char *dst;
    size_t cap;
    size_t len;
} X2QhBuf;

static void x2_qh_buf_init(X2QhBuf *b, char *dst, size_t cap) {
    b->dst = dst;
    b->cap = cap;
    b->len = 0;
    if (cap > 0)
        dst[0] = '\0';
}

static void x2_qh_buf_raw(X2QhBuf *b, const char *s) {
    while (*s && b->len + 1 < b->cap)
        b->dst[b->len++] = *s++;
    if (b->cap > 0)
        b->dst[b->len] = '\0';
}

static void x2_qh_buf_int(X2QhBuf *b, int value) {
    char tmp[16];
    snprintf(tmp, sizeof(tmp), "%d", value);
    x2_qh_buf_raw(b, tmp);
}

/* Appends a game name safely for x2_talkDrawTextBox (plain ASCII, no %, $, \, escape # -> ## on JP). */
static void x2_qh_buf_name(X2QhBuf *b, const char *name) {
    int jp = x2_release_is_japanese();

    if (!name)
        return;
    for (; *name && b->len + 1 < b->cap; name++) {
        unsigned char ch = (unsigned char)*name;
        if (ch < 0x20u || ch > 0x7eu)
            continue;
        if (ch == '%' || ch == '$' || ch == '\\')
            ch = ' ';
        if (ch == '#' && jp) {
            if (b->len + 2 >= b->cap)
                break;
            b->dst[b->len++] = '#';
            b->dst[b->len++] = '#';
        } else {
            b->dst[b->len++] = (char)ch;
        }
    }
    if (b->cap > 0)
        b->dst[b->len] = '\0';
}

static int x2_qh_format_summary(const ZGameQuickHealPreview *preview) {
    X2QhBuf b;
    int lines = 1;
    int i;
    int shown;

    x2_qh_buf_init(&b, s_qh_summary, sizeof(s_qh_summary));
    x2_qh_buf_raw(&b, "[Quick Heal]" X2_QH_COL_WHITE);
    x2_qh_buf_raw(&b, preview->outcome == ZGAME_QUICK_HEAL_PARTIAL ? "Partially heal the party?" : "Heal the party?");

    if (preview->item_count > 0) {
        lines++;
        x2_qh_buf_raw(&b, "\n" X2_QH_COL_GOLD "Uses: " X2_QH_COL_CYAN);
        shown = preview->item_count < 2 ? preview->item_count : 2;
        for (i = 0; i < shown; i++) {
            if (i > 0)
                x2_qh_buf_raw(&b, ", ");
            x2_qh_buf_name(&b, preview->items[i].name);
            if (preview->items[i].used > 1) {
                x2_qh_buf_raw(&b, " x");
                x2_qh_buf_int(&b, preview->items[i].used);
            }
        }
        if (preview->item_count > shown) {
            x2_qh_buf_raw(&b, ", +");
            x2_qh_buf_int(&b, preview->item_count - shown);
            x2_qh_buf_raw(&b, " more");
        }
    }

    if (preview->skill_count > 0) {
        lines++;
        if (preview->item_count == 0)
            x2_qh_buf_raw(&b, "\n" X2_QH_COL_GOLD "Uses: " X2_QH_COL_CYAN);
        else
            x2_qh_buf_raw(&b, "\n" X2_QH_COL_CYAN "      ");
        shown = preview->skill_count < 2 ? preview->skill_count : 2;
        for (i = 0; i < shown; i++) {
            if (i > 0)
                x2_qh_buf_raw(&b, ", ");
            x2_qh_buf_name(&b, preview->skills[i].caster);
            x2_qh_buf_raw(&b, "'s ");
            x2_qh_buf_name(&b, preview->skills[i].name);
            if (preview->skills[i].casts > 1) {
                x2_qh_buf_raw(&b, " x");
                x2_qh_buf_int(&b, preview->skills[i].casts);
            }
            x2_qh_buf_raw(&b, " (");
            x2_qh_buf_int(&b, preview->skills[i].ep_cost);
            x2_qh_buf_raw(&b, " EP)");
        }
        if (preview->skill_count > shown) {
            x2_qh_buf_raw(&b, ", +");
            x2_qh_buf_int(&b, preview->skill_count - shown);
            x2_qh_buf_raw(&b, " more");
        }
    }

    return lines;
}

static int x2_qh_text_slot_h(int lines) {
    int rows = lines < 2 ? 2 : (lines > 5 ? 5 : lines);
    return 64 + rows * 30;
}

static int x2_qh_text_slot_y(int lines) {
    return 448 - x2_qh_text_slot_h(lines) + 6;
}

static void x2_qh_position_choice_slot(int text_y) {
    MsgSlot *choice_slot = &x2_msgWindow.slots[1];
    int choice_y;

    if (choice_slot->extent_x < 128) {
        choice_slot->extent_x = 128;
        choice_slot->x = 256 - choice_slot->extent_x / 2;
    }
    choice_y = text_y - choice_slot->extent_y - 16;
    if (choice_y < 32)
        choice_y = 32;
    x2_msgWindowMoveCurrent(&x2_msgWindow, choice_slot->x, choice_y);
}

static int x2_qh_open_dialog(int priority, const ZGameQuickHealPreview *preview) {
    int lines;
    int text_h;
    int text_y;

    s_qh_priority = priority;
    lines = x2_qh_format_summary(preview);

    if (x2_uwamonoCurrentIndex >= 0 && x2_uwamonoCurrentIndex < MAP_RECORD_COUNT) {
        struct XenoActor *actor = x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor;
        if (actor) {
            x2_XenoActorSetBlendLocal(actor);
            x2_XenoActorSetMode(actor, 0);
        }
    }

    x2_msgSlotIndex = -1;
    x2_gameWork.control |= CONTROL_SCRIPTED;
    x2_textOutputReset();

    if (!x2_msgWindowOpenNextTextSlot(&x2_msgWindow)) {
        x2_gameWork.control &= ~CONTROL_SCRIPTED;
        return 0;
    }
    text_h = x2_qh_text_slot_h(lines);
    text_y = x2_qh_text_slot_y(lines);
    x2_msgWindowResizeCurrent(&x2_msgWindow, 520, text_h);
    x2_msgWindowMoveCurrent(&x2_msgWindow, -5, text_y);
    x2_msgWindowFeedCurrentText(&x2_msgWindow, s_qh_summary);
    if (x2_msgWindow.slots[0].u.text.line_count > lines) {
        lines = x2_msgWindow.slots[0].u.text.line_count;
        text_h = x2_qh_text_slot_h(lines);
        text_y = x2_qh_text_slot_y(lines);
        x2_msgWindowResizeCurrent(&x2_msgWindow, 520, text_h);
        x2_msgWindowMoveCurrent(&x2_msgWindow, -5, text_y);
    }
    x2_talkSeekToLimit(&x2_msgWindow.slots[0]);

    if (!x2_msgWindowOpenNextSlot(&x2_msgWindow)) {
        x2_msgWindowCloseAll(&x2_msgWindow);
        s_qh_state = X2_QH_DIALOG_CLOSING;
        return 1;
    }
    x2_msgWindowSetCurrentText(&x2_msgWindow, s_qh_choices);
    x2_qh_position_choice_slot(text_y);

    s_qh_state = X2_QH_DIALOG_ACTIVE;
    x2_seVoiceStartDefault(X2_SE_OPEN);
    return 1;
}

int x2_quick_heal_dialog_active(void) {
    return s_qh_state != X2_QH_DIALOG_IDLE;
}

void x2_quick_heal_dialog_reset(void) {
    if (s_qh_state != X2_QH_DIALOG_IDLE)
        x2_gameWork.control &= ~CONTROL_SCRIPTED;
    s_qh_state = X2_QH_DIALOG_IDLE;
}

void x2_quick_heal_dialog_update(void) {
    MsgSlot *text_slot;
    MsgSlot *choice_slot;
    unsigned short pressed;
    unsigned short dir_rep;

    if (s_qh_state == X2_QH_DIALOG_IDLE)
        return;

    if (x2_msgWindowAllInactive(&x2_msgWindow)) {
        s_qh_state = X2_QH_DIALOG_IDLE;
        x2_gameWork.control &= ~CONTROL_SCRIPTED;
        x2_msgSlotIndex = -1;
        return;
    }

    /* Hide the bobbing page-advance arrow on Slot 0 while open or closing. */
    x2_talkSetActive();

    if (s_qh_state != X2_QH_DIALOG_ACTIVE)
        return;

    text_slot = &x2_msgWindow.slots[0];
    if (text_slot->flags & MSG_SLOT_OPEN) {
        x2_talkSeekToLimit(text_slot);
        text_slot->flags &= ~INTERP_FLAG_SCAN;
    }

    choice_slot = &x2_msgWindow.slots[1];
    if (!(choice_slot->flags & MSG_SLOT_OPEN) ||
        (choice_slot->flags & (MSG_SLOT_OPENING | MSG_SLOT_CLOSING | X2_QH_WIN_SLIDE | X2_QH_WIN_SWEEP))) {
        return;
    }

    pressed = x2_PadData[0].pressed;
    dir_rep = x2_PadData[0].directionRepeated;
    if (pressed & PAD_CIRCLE) {
        int sel = x2_msgWindowGetCurrentItemIndex(&x2_msgWindow);
        if (sel == 0) {
            x2_qh_apply(s_qh_priority);
        } else {
            x2_seVoiceStartDefault(X2_SE_CANCEL);
        }
        x2_msgWindowCloseAll(&x2_msgWindow);
        s_qh_state = X2_QH_DIALOG_CLOSING;
    } else if (pressed & PAD_CROSS) {
        x2_seVoiceStartDefault(X2_SE_CANCEL);
        x2_msgWindowCloseAll(&x2_msgWindow);
        s_qh_state = X2_QH_DIALOG_CLOSING;
    } else if (dir_rep & PAD_UP) {
        int prev = x2_msgWindowGetCurrentItemIndex(&x2_msgWindow);
        x2_msgWindowMoveSelection(&x2_msgWindow, -1);
        if (x2_msgWindowGetCurrentItemIndex(&x2_msgWindow) != prev)
            x2_seVoiceStartDefault(X2_SE_CURSOR);
    } else if (dir_rep & PAD_DOWN) {
        int prev = x2_msgWindowGetCurrentItemIndex(&x2_msgWindow);
        x2_msgWindowMoveSelection(&x2_msgWindow, 1);
        if (x2_msgWindowGetCurrentItemIndex(&x2_msgWindow) != prev)
            x2_seVoiceStartDefault(X2_SE_CURSOR);
    }
}

void x2_quick_heal_trigger(void) {
    const ZGameRunArgs *session = x2_session();
    int priority = x2_quick_heal_priority();
    ZGameQuickHealPreview preview;

    if (s_qh_state != X2_QH_DIALOG_IDLE)
        return;

    x2_qh_build_preview(priority, &preview);
    if (preview.outcome == ZGAME_QUICK_HEAL_ALREADY_FULL || preview.outcome == ZGAME_QUICK_HEAL_UNAVAILABLE) {
        if (preview.outcome == ZGAME_QUICK_HEAL_UNAVAILABLE)
            x2_seVoiceStartDefault(X2_SE_REFUSE);
        if (session && session->quick_heal_notice)
            session->quick_heal_notice(session->service_user, preview.outcome, 0, 0);
        return;
    }
    if (x2_quick_heal_confirm_on() && x2_msgWindowAllInactive(&x2_msgWindow)) {
        if (x2_qh_open_dialog(priority, &preview))
            return;
    }
    x2_qh_apply(priority);
}
