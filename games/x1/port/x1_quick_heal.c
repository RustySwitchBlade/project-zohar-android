/* Optional field quick-heal for Episode I (x1_quick_heal.h). */
#include "x1_quick_heal.h"

#include "x1_cheats.h"
#include "x1_debug_actions.h"
#include "x1_module.h"
#include "x1_port.h"
#include "main/data.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/party.h"
#include "main/twsys_init.h"
#include "main/xgl_sound.h"
#include "main/xgl_task.h"
#include "ov01/calc.h"
#include "ov01/data_unit_org_get.h"

#include "zohar/zlog.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* main/menu_1.c: MENU_ITEM_ID_END, main/menu_item.c: MENU_ITEM_SPECIAL_ID (Bio Sphere) and save/event bits. */
#define X1_ITEM_ID_END 73
#define X1_ITEM_BIO_SPHERE_ID 36
#define X1_ITEM_USE_ALLOWED 0x8000u
#define X1_ITEM_ATTR_HEAL_HP 0x0001u
#define X1_ITEM_ATTR_HEAL_EP 0x0002u
#define X1_ITEM_ATTR_NON_MEDICINAL 0x3FC0u
#define X1_BIO_SPHERE_ALLOWED_BITS 0x20400000u
#define X1_ETHER_SLOT_COUNT 12

/* Layout of batdat.bin's 0x14-byte item record (main/menu_item.c, ov01/calc.c). */
typedef struct X1ItemView {
    int price;          /* +0x00 */
    u16 use_flags;      /* +0x04: 0x8000 = usable in field menu */
    u8 unmodeled_06[2]; /* +0x06 */
    u8 trg_flags;       /* +0x08: 0x10 = all party */
    u8 use_flags_byte;  /* +0x09: 0x02 = zeroed when target flags & 0x1000 */
    u8 power;           /* +0x0A */
    u8 target_sel;      /* +0x0B */
    u16 attributes;     /* +0x0C: 0x0001 = fixed HP heal, 0x0002 = EP heal */
    u16 value;          /* +0x0E */
    short sound;        /* +0x10 */
    u8 unmodeled_12[2]; /* +0x12 */
} X1ItemView;

_Static_assert(offsetof(X1ItemView, use_flags) == 0x04, "X1ItemView layout");
_Static_assert(offsetof(X1ItemView, trg_flags) == 0x08, "X1ItemView layout");
_Static_assert(offsetof(X1ItemView, power) == 0x0A, "X1ItemView layout");
_Static_assert(offsetof(X1ItemView, attributes) == 0x0C, "X1ItemView layout");
_Static_assert(sizeof(X1ItemView) == 0x14, "X1ItemView size");

/* ov01/calc.c and ov01/data_unit_org_get.c */
void *x1_dataUnitOrgGet(int entry);
void *x1_dataItmGet(int entry);
EthRecord *x1_dataEthGet(int entry);
TecRecord *x1_dataTecGet(int entry);
void *x1_calcTotalParaMenu(int charaId, int *attack, int *defense);
int x1_calcUseItemMenu(int charaId, int itmId);
int x1_calcUseEtherMenu(int charaId, int targetCharaId, int etherId);
int x1_calcTakeEpGetMenu(int charaId, int etherId);

static int unit_stat_has(const CalcUnitParam *unit, int category, u16 bit) {
    return ((unit->statActiveMask[category] | unit->statAltMask[category]) & bit) != 0;
}

static int main_char_check(int id) {
    return (unsigned int)(id - 1) < 7u && id != 4;
}

/* Field-usable healing ethers, matching x1_MenuEtherUseCheck (main/menu_ether.c). */
enum {
    X1_ETHER_NONE = 0,
    X1_ETHER_SINGLE = 1,
    X1_ETHER_PARTY = 2,
    X1_ETHER_SELF = 3,
};

static int ether_field_use_kind(short ether_id) {
    switch ((unsigned short)ether_id) {
    case 1:
    case 8:
    case 0x25: return X1_ETHER_SINGLE;
    case 4:
    case 0x1C: return X1_ETHER_PARTY;
    case 0x4A: return X1_ETHER_SELF;
    default: return X1_ETHER_NONE;
    }
}

static int x1_qh_read_party(void *ctx, ZgsQuickHealMember *out, int capacity) {
    int ids[8];
    int attackers[8];
    int total_count = x1_PartyAllPartyGet(ids, 0);
    int attacker_count = x1_PartyAttackerGet(attackers);
    int written = 0;
    int i;
    (void)ctx;

    for (i = 0; i < total_count && written < capacity; i++) {
        int id = ids[i];
        const CalcUnitParam *origin;
        const CalcUnitParam *total;

        if (id <= 0)
            continue;
        origin = (const CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(id);
        total = (const CalcUnitParam *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(id, 0, 0);
        if (!origin || !total)
            continue;
        out[written].id = id;
        out[written].hp = origin->currentHp;
        out[written].max_hp = total->maxHp;
        out[written].ep = origin->currentEp;
        out[written].reserve = i >= attacker_count;
        written++;
    }
    return written;
}

static int x1_qh_list_items(void *ctx, ZgsQuickHealItem *out, int capacity) {
    int written = 0;
    int id;
    (void)ctx;

    for (id = 1; id < X1_ITEM_ID_END && written < capacity; id++) {
        int count = x1_dataItmBoxChk(id);
        const X1ItemView *item;
        int all_party;

        if (count <= 0)
            continue;
        item = (const X1ItemView *)X1_OVERLAY_CALL(1, x1_dataItmGet)(id);
        if (!item || (item->use_flags & X1_ITEM_USE_ALLOWED) == 0)
            continue;
        if (id == X1_ITEM_BIO_SPHERE_ID) {
            if ((x1_GameLoopState.flags_wide & X1_BIO_SPHERE_ALLOWED_BITS) == 0)
                continue;
            all_party = 1;
        } else {
            all_party = (item->trg_flags & CALC_TRG_ALL_PARTY) != 0;
        }
        if ((item->attributes & X1_ITEM_ATTR_HEAL_HP) == 0)
            continue;
        if ((item->attributes & X1_ITEM_ATTR_NON_MEDICINAL) != 0)
            continue;
        if (item->power == 0)
            continue;
        out[written].id = id;
        out[written].count = count;
        out[written].all_party = all_party;
        out[written].tier = (item->attributes & X1_ITEM_ATTR_HEAL_EP) != 0 ? 1 : 0;
        out[written].no_consume = x1_cheat_no_item_consume();
        written++;
    }
    return written;
}

static int x1_qh_predict_item_heal(void *ctx, int item_id, int target_id) {
    const X1ItemView *item = (const X1ItemView *)X1_OVERLAY_CALL(1, x1_dataItmGet)(item_id);
    const CalcUnitParam *total = (const CalcUnitParam *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(target_id, 0, 0);
    int amount;
    (void)ctx;

    if (!item || !total)
        return 0;
    /* Mirrors x1_calcDmgItem (ov01/calc.c) for recoverHp items. */
    amount = (int)item->power * 50;
    if (unit_stat_has(total, 3, 0x80u))
        amount *= 2;
    if (unit_stat_has(total, 0, 0x08u))
        amount /= 2;
    if ((total->flags & CALC_UNIT_FLAG_ITEM_REVERSED) != 0 || unit_stat_has(total, 0, 0x10u))
        amount = -amount;
    if ((item->use_flags_byte & 0x02u) != 0 && (total->flags & 0x1000u) != 0)
        amount = 0;
    if (amount < 0)
        return 0;
    if (amount > 9999)
        amount = 9999;
    return amount;
}

static int x1_qh_use_item(void *ctx, int item_id, int target_id) {
    (void)ctx;
    if (x1_dataItmBoxChk(item_id) <= 0)
        return 0;
    if (!x1_cheat_no_item_consume())
        x1_dataItmBoxDec(item_id);
    return X1_OVERLAY_CALL(1, x1_calcUseItemMenu)(target_id, item_id) != 0;
}

static int x1_qh_list_skills(void *ctx, const ZgsQuickHealMember *members, int member_count, ZgsQuickHealSkill *out,
                             int capacity) {
    int written = 0;
    int i, slot, prev;
    (void)ctx;

    for (i = 0; i < member_count && written < capacity; i++) {
        const CalcUnitParam *origin;
        int caster_id = members[i].id;

        if (!main_char_check(caster_id))
            continue;
        origin = (const CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(caster_id);
        if (!origin)
            continue;
        for (slot = 0; slot < X1_ETHER_SLOT_COUNT && written < capacity; slot++) {
            short ether_id = origin->etherId[slot];
            int kind;
            const EthRecord *eth;
            const TecRecord *tec;
            int cost;
            int duplicate = 0;

            if (ether_id == 0)
                continue;
            kind = ether_field_use_kind(ether_id);
            if (kind == X1_ETHER_NONE)
                continue;
            for (prev = 0; prev < slot; prev++) {
                if (origin->etherId[prev] == ether_id) {
                    duplicate = 1;
                    break;
                }
            }
            if (duplicate)
                continue;
            eth = X1_OVERLAY_CALL(1, x1_dataEthGet)(ether_id);
            if (!eth || eth->tecId <= 0)
                continue;
            tec = X1_OVERLAY_CALL(1, x1_dataTecGet)(eth->tecId);
            if (!tec || (tec->jobType != 1 && tec->jobType != 2) || (tec->flags & 0x40u) != 0)
                continue;
            cost = X1_OVERLAY_CALL(1, x1_calcTakeEpGetMenu)(caster_id, ether_id);
            if (x1_cheat_infinite_ep()) {
                cost = 0;
            } else if (cost < 0 || members[i].ep < cost) {
                continue;
            }
            out[written].caster_index = i;
            out[written].caster_id = caster_id;
            out[written].skill_id = ether_id;
            out[written].ep_cost = cost;
            out[written].all_party = (kind == X1_ETHER_PARTY) || ((tec->attr & CALC_TRG_ALL_PARTY) != 0);
            out[written].self_only = kind == X1_ETHER_SELF;
            written++;
        }
    }
    return written;
}

static int x1_qh_predict_skill_heal(void *ctx, int caster_id, int skill_id, int target_id) {
    const EthRecord *eth = X1_OVERLAY_CALL(1, x1_dataEthGet)(skill_id);
    const TecRecord *tec;
    const CalcUnitParam *origin;
    const CalcUnitParam *target;
    int dmg = 0;
    (void)ctx;

    if (!eth || eth->tecId <= 0)
        return 0;
    tec = X1_OVERLAY_CALL(1, x1_dataTecGet)(eth->tecId);
    origin = (const CalcUnitParam *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(caster_id);
    target = (const CalcUnitParam *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(target_id, 0, 0);
    if (!tec || !origin || !target)
        return 0;

    /* Mirrors x1_calcUseEtherMenu -> x1_calcHitDmg -> x1_calcDmg / x1_calcStat (ov01/calc.c). */
    if (tec->jobType == 1) {
        if ((tec->flags & 0x40u) != 0)
            return 0;
        dmg = (int)origin->magAttack * (int)tec->powLevBase;
        if (unit_stat_has(target, 3, 0x80u))
            dmg *= 2;
        if ((tec->flags & 0x1000u) == 0) {
            int adj = 0;
            if (unit_stat_has(target, 3, 0x08u))
                adj = -(dmg / 4);
            if (unit_stat_has(target, 3, 0x04u))
                adj += dmg / 4;
            dmg += adj;
            if (unit_stat_has(target, 6, 0x800u))
                dmg -= dmg / 4;
        }
        if ((tec->flags & 0x10u) != 0 && (target->flags & 0x1000u) != 0)
            dmg = 0;
    } else if (tec->jobType == 2) {
        dmg = (int)target->maxHp * (int)tec->powLevBase / 10;
    } else {
        return 0;
    }
    if (unit_stat_has(target, 0, 0x08u))
        dmg /= 2;
    if ((tec->flags & 0x08u) != 0)
        dmg = 9999;
    if (dmg < 0)
        dmg = 0;
    if (dmg > 9999)
        dmg = 9999;
    return dmg;
}

static int x1_qh_use_skill(void *ctx, int caster_id, int skill_id, int target_id) {
    (void)ctx;
    return X1_OVERLAY_CALL(1, x1_calcUseEtherMenu)(caster_id, target_id, skill_id) != 0;
}

int x1_quick_heal_on(void) {
    const ZGameRunArgs *session = x1_session();

    return session && session->quick_heal_on && session->quick_heal_on(session->service_user);
}

int x1_quick_heal_priority(void) {
    const ZGameRunArgs *session = x1_session();

    if (session && session->quick_heal_priority)
        return session->quick_heal_priority(session->service_user);
    return ZGAME_QUICK_HEAL_ITEMS_FIRST;
}

static const ZgsQuickHealOps x1_qh_ops = {
    x1_qh_read_party,  x1_qh_list_items,         x1_qh_predict_item_heal, x1_qh_use_item,
    x1_qh_list_skills, x1_qh_predict_skill_heal, x1_qh_use_skill,
};

int x1_quick_heal_run(int priority, ZgsQuickHealResult *out) {
    return zgs_quick_heal_run(&x1_qh_ops, 0, priority, out);
}

static void x1_qh_copy_name(char *dst, size_t size, const char *src, const char *fallback_fmt, int id) {
    if (src && src[0]) {
        snprintf(dst, size, "%s", src);
    } else {
        snprintf(dst, size, fallback_fmt, id);
    }
}

static void x1_qh_build_preview(int priority, ZGameQuickHealPreview *out) {
    ZgsQuickHealPlan plan;
    int i;

    memset(out, 0, sizeof(*out));
    zgs_quick_heal_plan(&x1_qh_ops, 0, priority, &plan);
    out->outcome = plan.outcome;
    out->priority = priority;
    out->items_used = plan.items_used;
    out->skills_used = plan.skills_used;
    out->ep_spent = plan.ep_spent;
    out->hp_restored = plan.hp_restored;

    out->item_count = plan.item_count;
    for (i = 0; i < plan.item_count; i++) {
        x1_qh_copy_name(out->items[i].name, sizeof(out->items[i].name), x1_debug_item_name(0, plan.items[i].item_id),
                        "Item #%d", plan.items[i].item_id);
        out->items[i].used = plan.items[i].used;
        out->items[i].stock_before = plan.items[i].stock_before;
        out->items[i].stock_after = plan.items[i].stock_after;
    }

    out->skill_count = plan.skill_count;
    for (i = 0; i < plan.skill_count; i++) {
        x1_qh_copy_name(out->skills[i].caster, sizeof(out->skills[i].caster),
                        x1_debug_member_name(plan.skills[i].caster_id), "Member #%d", plan.skills[i].caster_id);
        x1_qh_copy_name(out->skills[i].name, sizeof(out->skills[i].name),
                        x1_debug_ability_name(0, plan.skills[i].skill_id), "Ether #%d", plan.skills[i].skill_id);
        out->skills[i].casts = plan.skills[i].casts;
        out->skills[i].ep_cost = plan.skills[i].ep_cost;
        out->skills[i].caster_ep_before = plan.skills[i].caster_ep_before;
        out->skills[i].caster_ep_after = plan.skills[i].caster_ep_after;
    }

    out->member_count = plan.member_count;
    for (i = 0; i < plan.member_count; i++) {
        x1_qh_copy_name(out->members[i].name, sizeof(out->members[i].name),
                        x1_debug_member_name(plan.members[i].member_id), "Member #%d", plan.members[i].member_id);
        out->members[i].hp_before = plan.members[i].hp_before;
        out->members[i].hp_after = plan.members[i].hp_after;
        out->members[i].max_hp = plan.members[i].max_hp;
    }
}

/* Native Episode I TMenu confirmation dialog colors (\x0c R G B, 0x80 = 1.0). */
#define X1_QH_COL_WHITE "\x0c\x80\x80\x80"
#define X1_QH_COL_GOLD "\x0c\x8c\x84\x44"
#define X1_QH_COL_CYAN "\x0c\x48\x8e\xa4"

#define X1_QH_MAX_LINES 4
#define X1_QH_LINE_SIZE 160
#define X1_QH_MAX_CHOICES 2
#define X1_QH_CHOICE_SIZE 32
#define X1_QH_MIN_WIDTH 256
#define X1_QH_MAX_WIDTH 448

typedef struct X1QuickHealDialog {
    int active;
    int closing;
    int priority;
    TMenu *menu;
} X1QuickHealDialog;

static X1QuickHealDialog s_qh_dlg;
static char s_qh_lines[X1_QH_MAX_LINES][X1_QH_LINE_SIZE];
static char *s_qh_line_ptrs[X1_QH_MAX_LINES];
static char s_qh_choices[X1_QH_MAX_CHOICES][X1_QH_CHOICE_SIZE];

/* Escapes '#' -> '##' because x1_xglFontAscii2Euc parses '#XX' as a hex glyph escape. */
static void x1_qh_escape_text(char *dst, size_t size, const char *src) {
    size_t used = 0;

    if (size == 0)
        return;
    for (; src && *src && used + 1 < size; src++) {
        if (*src == '#') {
            if (used + 2 >= size)
                break;
            dst[used++] = '#';
            dst[used++] = '#';
        } else {
            dst[used++] = *src;
        }
    }
    dst[used] = '\0';
}

static void x1_qh_append(char *dst, size_t size, size_t *pos, const char *text) {
    int n;

    if (*pos + 1 >= size)
        return;
    n = snprintf(dst + *pos, size - *pos, "%s", text);
    if (n > 0) {
        size_t added = (size_t)n;
        *pos = (added >= size - *pos) ? (size - 1) : (*pos + added);
    }
}

static void x1_qh_apply(int priority, int play_decide_se) {
    const ZGameRunArgs *session = x1_session();
    ZGameQuickHealPreview detail;
    ZgsQuickHealResult result;
    int outcome;

    x1_qh_build_preview(priority, &detail);
    outcome = x1_quick_heal_run(priority, &result);
    detail.outcome = outcome;
    detail.items_used = result.items_used;
    detail.skills_used = result.skills_used;
    detail.ep_spent = result.ep_spent;
    detail.hp_restored = result.hp_restored;

    zlog_write(zlog_channel("x1"), ZLOG_INFO, "quick heal (%s): outcome=%d items=%d skills=%d ep=%d hp=%d",
               priority == ZGAME_QUICK_HEAL_SKILLS_FIRST ? "skills" : "items", outcome, result.items_used,
               result.skills_used, result.ep_spent, result.hp_restored);
    if (outcome == ZGAME_QUICK_HEAL_FULL || outcome == ZGAME_QUICK_HEAL_PARTIAL) {
        if (play_decide_se)
            x1_xglSoundEffectNormalID(SE_DECIDE, 0);
    } else if (outcome == ZGAME_QUICK_HEAL_UNAVAILABLE) {
        x1_xglSoundEffectNormalID(SE_BUZZER, 0);
    }
    if (session && session->quick_heal_notice_detail)
        session->quick_heal_notice_detail(session->service_user, &detail);
    else if (session && session->quick_heal_notice)
        session->quick_heal_notice(session->service_user, outcome, result.items_used, result.ep_spent);
}

static void x1_qh_populate_menu(TMenu *menu, int priority) {
    ZGameQuickHealPreview preview;
    int line_count = 0;
    int max_width = X1_QH_MIN_WIDTH;
    int i;

    x1_qh_build_preview(priority, &preview);

    snprintf(s_qh_lines[line_count++], X1_QH_LINE_SIZE, "%s%s", X1_QH_COL_WHITE,
             preview.outcome == ZGAME_QUICK_HEAL_PARTIAL ? "Partially heal the party?" : "Heal the party?");

    /* Compact items line (up to 2 items + overflow count). */
    if (preview.item_count > 0 && line_count < X1_QH_MAX_LINES) {
        size_t pos = 0;
        int show = preview.item_count < 2 ? preview.item_count : 2;
        char part[96];

        s_qh_lines[line_count][0] = '\0';
        x1_qh_append(s_qh_lines[line_count], X1_QH_LINE_SIZE, &pos, X1_QH_COL_GOLD "Uses: " X1_QH_COL_CYAN);
        for (i = 0; i < show; i++) {
            char esc_name[48];
            if (i > 0)
                x1_qh_append(s_qh_lines[line_count], X1_QH_LINE_SIZE, &pos, ", ");
            x1_qh_escape_text(esc_name, sizeof(esc_name), preview.items[i].name);
            if (preview.items[i].used > 1)
                snprintf(part, sizeof(part), "%s x%d", esc_name, preview.items[i].used);
            else
                snprintf(part, sizeof(part), "%s", esc_name);
            x1_qh_append(s_qh_lines[line_count], X1_QH_LINE_SIZE, &pos, part);
        }
        if (preview.item_count > show) {
            snprintf(part, sizeof(part), ", +%d more", preview.item_count - show);
            x1_qh_append(s_qh_lines[line_count], X1_QH_LINE_SIZE, &pos, part);
        }
        line_count++;
    }

    /* Compact skills line (up to 2 skills + overflow count). */
    if (preview.skill_count > 0 && line_count < X1_QH_MAX_LINES) {
        size_t pos = 0;
        int show = preview.skill_count < 2 ? preview.skill_count : 2;
        char part[96];

        s_qh_lines[line_count][0] = '\0';
        if (preview.item_count == 0)
            x1_qh_append(s_qh_lines[line_count], X1_QH_LINE_SIZE, &pos, X1_QH_COL_GOLD "Uses: " X1_QH_COL_CYAN);
        else
            x1_qh_append(s_qh_lines[line_count], X1_QH_LINE_SIZE, &pos, X1_QH_COL_CYAN "      ");
        for (i = 0; i < show; i++) {
            char esc_caster[24];
            char esc_skill[36];
            if (i > 0)
                x1_qh_append(s_qh_lines[line_count], X1_QH_LINE_SIZE, &pos, ", ");
            x1_qh_escape_text(esc_caster, sizeof(esc_caster), preview.skills[i].caster);
            x1_qh_escape_text(esc_skill, sizeof(esc_skill), preview.skills[i].name);
            if (preview.skills[i].casts > 1) {
                snprintf(part, sizeof(part), "%s's %s x%d (%d EP)", esc_caster, esc_skill, preview.skills[i].casts,
                         preview.skills[i].ep_cost);
            } else {
                snprintf(part, sizeof(part), "%s's %s (%d EP)", esc_caster, esc_skill, preview.skills[i].ep_cost);
            }
            x1_qh_append(s_qh_lines[line_count], X1_QH_LINE_SIZE, &pos, part);
        }
        if (preview.skill_count > show) {
            snprintf(part, sizeof(part), ", +%d more", preview.skill_count - show);
            x1_qh_append(s_qh_lines[line_count], X1_QH_LINE_SIZE, &pos, part);
        }
        line_count++;
    }

    for (i = 0; i < line_count; i++)
        s_qh_line_ptrs[i] = s_qh_lines[i];
    for (; i < X1_QH_MAX_LINES; i++)
        s_qh_line_ptrs[i] = 0;

    menu->queryLines = s_qh_line_ptrs;
    menu->queryLineCount = (unsigned char)line_count;

    snprintf(s_qh_choices[0], X1_QH_CHOICE_SIZE, "Yes");
    snprintf(s_qh_choices[1], X1_QH_CHOICE_SIZE, "No");

    for (i = 0; i < TMENU_ITEM_CAPACITY; i++)
        menu->itemTexts[i] = 0;
    menu->itemCount = 0;
    for (i = 0; i < 2; i++)
        x1_TMENU_setItem(menu, i, s_qh_choices[i]);
    menu->itemCount = 2;
    menu->visibleLineCount = 2;
    menu->firstVisibleItem = 0;
    menu->selectedItem = 0;

    /* Measure exact proportional pixel width matching x1_labelFontStyleTable (\x19\x03). */
    x1_xglFontGetStringWidth("\x19\x03");
    for (i = 0; i < line_count; i++) {
        int w = x1_xglFontGetStringWidth(s_qh_lines[i]) + 52;
        if (w > max_width)
            max_width = w;
    }
    if (max_width < X1_QH_MIN_WIDTH)
        max_width = X1_QH_MIN_WIDTH;
    if (max_width > X1_QH_MAX_WIDTH)
        max_width = X1_QH_MAX_WIDTH;

    menu->width = (short)max_width;
    menu->height = (short)(line_count * TMENU_LINE_HEIGHT + 12 + 2 * TMENU_LINE_HEIGHT + 4);
    menu->x = (float)((EW_SCREEN_WIDTH - menu->width) / 2 - 16);
    menu->y = (float)((EW_SCREEN_HEIGHT - menu->height) / 2 - 16);

    s_qh_dlg.priority = priority;
}

static int x1_qh_dialog_task(XglTaskPrefix *entry) {
    TMenu *menu = s_qh_dlg.menu;

    if (!menu || !(menu->flags & TCOMP_FLAG_ACTIVE)) {
        x1_GameLoopState.flags &= ~(GAME_FLAG_ACTOR_HOLD | GAME_FLAG_NO_TALK_POINT);
        x1_GameLoopState.status = GAME_STATUS_LOCK_SHORT;
        memset(&s_qh_dlg, 0, sizeof(s_qh_dlg));
        x1_xglTaskWaitRemove(entry);
        return 0;
    }

    x1_GameLoopState.flags |= GAME_FLAG_ACTOR_HOLD | GAME_FLAG_NO_TALK_POINT;

    if (s_qh_dlg.closing)
        return 0;

    if (menu->state == TCOMP_STATE_IDLE) {
        if (menu->selectionResult >= 0 && menu->selectedItem == 0) {
            /* tmenuDecide already played SE_DECIDE on Circle; apply without duplicating it. */
            x1_qh_apply(s_qh_dlg.priority, 0);
        }
        menu->flags &= ~TCOMP_FLAG_WAIT;
        menu->state = TCOMP_STATE_CLOSING;
        s_qh_dlg.closing = 1;
    }

    return 0;
}

static int x1_qh_open_dialog(int priority) {
    TMenu *menu;
    XglTaskPrefix *task;

    if (!x1_GameLoopState.scheduler)
        return 0;

    menu = (TMenu *)x1_TMENU_create(-1);
    if (!menu)
        return 0;

    menu->flags &= ~TCOMP_FLAG_FOLLOW_OWNER;
    menu->closePolicy = 0;
    menu->selectedItem = 0;
    menu->selectionResult = 0;
    x1_qh_populate_menu(menu, priority);
    menu->state = TCOMP_STATE_REVEAL;

    task = x1_xglTaskEntryNext(x1_GameLoopState.scheduler, x1_qh_dialog_task, x1_GameLoopState.scheduler->active_tail);
    if (!task) {
        x1_TMENU_dispose(menu);
        memset(&s_qh_dlg, 0, sizeof(s_qh_dlg));
        return 0;
    }

    s_qh_dlg.active = 1;
    s_qh_dlg.closing = 0;
    s_qh_dlg.menu = menu;
    x1_GameLoopState.flags |= GAME_FLAG_ACTOR_HOLD | GAME_FLAG_NO_TALK_POINT;
    x1_xglSoundEffectNormalID(SE_DECIDE, 0);
    return 1;
}

void x1_quick_heal_trigger(void) {
    const ZGameRunArgs *session = x1_session();
    int priority = x1_quick_heal_priority();
    ZGameQuickHealPreview preview;

    if (s_qh_dlg.active) {
        if (s_qh_dlg.menu && (s_qh_dlg.menu->flags & TCOMP_FLAG_ACTIVE))
            return;
        memset(&s_qh_dlg, 0, sizeof(s_qh_dlg));
    }

    x1_qh_build_preview(priority, &preview);
    if (preview.outcome == ZGAME_QUICK_HEAL_ALREADY_FULL || preview.outcome == ZGAME_QUICK_HEAL_UNAVAILABLE) {
        if (preview.outcome == ZGAME_QUICK_HEAL_UNAVAILABLE)
            x1_xglSoundEffectNormalID(SE_BUZZER, 0);
        if (session && session->quick_heal_notice)
            session->quick_heal_notice(session->service_user, preview.outcome, 0, 0);
        return;
    }
    if (session && session->quick_heal_confirm_on && session->quick_heal_confirm_on(session->service_user)) {
        if (x1_qh_open_dialog(priority))
            return;
    }
    x1_qh_apply(priority, 1);
}
