/* Optional field quick-heal for Episode III (x3_quick_heal.h). */
#include "x3_quick_heal.h"

#include "x3_cheats.h"
#include "x3_debug_data.h"
#include "x3_module.h"
#include "main/equipSkill.h"
#include "main/fontQueue.h"
#include "main/fontWidth.h"
#include "main/gameLoop.h"
#include "main/gs_packet_setup.h"
#include "main/menuStatusWindows.h"
#include "main/nml_model_set.h"
#include "main/padStatus.h"
#include "main/pad_data.h"
#include "main/partyRoster.h"
#include "main/soundCommand.h"
#include "main/sound_driver.h"
#include "main/stageState.h"
#include "main/systemMessageTable.h"
#include "main/xenoActor.h"
#include "main/xglFontDraw.h"
#include "main/xgl_font.h"
#include "main/xglFontEscape.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "ov02/battle_data_records.h"
#include "ov02/battle_unit_slots.h"
#include "ov02/calc.h"
#include "ov02/calc_hit.h"
#include "ov02/exp_record.h"
#include "ov02/item_pool_bonus.h"

#include "zohar/zlog.h"

#include <stdio.h>
#include <string.h>

extern s8 x3_gVsyncsPerFrame;
void x3_padStatusMasksClear(void);
void x3_padStatusSampleGroups(void);
void x3_menuPulseAdvance(void);
void x3_soundCueUpdate(void);
void x3_VibrationEngine(void);
void x3_pxySetFieldMode(s32 enabled);
void x3_pxySetSyncMode(s32 syncMode);
void x3_pxySetColorScale(Vector4 *color);

#define X3_ITEM_READY_FIELD 0x0001u
#define X3_ITEM_READY_DISABLED 0x0004u
#define X3_ITEM_READY_CHARACTER 0x0008u
#define X3_ITEM_READY_ES 0x0010u
#define X3_ITEM_CLASS_BUFF 0x40u
#define X3_UNLOCK_ITEM_FIRST 0x39
#define X3_UNLOCK_ITEM_LAST 0x3B
#define X3_SE_CURSOR 1
#define X3_SE_CONFIRM 2
#define X3_SE_REFUSE 3
#define X3_SE_CANCEL 8
#define X3_SE_OPEN 11

static int x3_qh_read_party(void *ctx, ZgsQuickHealMember *out, int capacity) {
    s32 roster = x3_battleCurrentRosterIndexGet();
    s32 count = x3_battleRosterEntryIdCountGet(roster);
    int written = 0;
    s32 i;
    (void)ctx;

    for (i = 0; i < count && written < capacity; i++) {
        s32 id = x3_battleRosterEntryIdGet(i, roster);
        BattleStats *stats;

        if (id <= 0)
            continue;
        stats = x3_unitGetValueById(id);
        if (!stats)
            continue;
        out[written].id = id;
        out[written].hp = stats->hp;
        out[written].max_hp = stats->maxHp;
        out[written].ep = stats->ep;
        out[written].reserve = i >= 3;
        written++;
    }
    return written;
}

static int x3_qh_list_items(void *ctx, ZgsQuickHealItem *out, int capacity) {
    s32 roster = x3_battleCurrentRosterIndexGet();
    u8 held[0xC0];
    s32 held_count = x3_inventoryHeldItemsCollect(held, 0);
    int written = 0;
    s32 i;
    (void)ctx;

    for (i = 0; i < held_count && written < capacity; i++) {
        s32 id = held[i];
        s32 count = x3_inventoryCountGet(0, id);
        ItemData *item;
        const CombatCommand *cmd;
        int all_party;

        if (count <= 0 || (id >= X3_UNLOCK_ITEM_FIRST && id <= X3_UNLOCK_ITEM_LAST))
            continue;
        item = x3_itemDataGet(0, id);
        if (!item)
            continue;
        cmd = &item->consumable;
        if ((cmd->readyFlags & X3_ITEM_READY_FIELD) == 0 || (cmd->readyFlags & X3_ITEM_READY_DISABLED) != 0)
            continue;
        all_party = (cmd->flags & ITEM_TARGETS_PARTY) != 0;
        if (all_party) {
            /* x3_itemPartyUse and x3_unitUseItemOnTargets pick the roster from readyFlags bit 0x10. */
            if ((((s32)cmd->readyFlags >> 4) & 1) != roster)
                continue;
        } else {
            u16 need_flag = roster == 0 ? X3_ITEM_READY_CHARACTER : X3_ITEM_READY_ES;
            if ((cmd->readyFlags & need_flag) == 0)
                continue;
        }
        if ((cmd->classFlags & ITEM_RESTORES_HP) == 0)
            continue;
        if ((cmd->classFlags & (ITEM_RESTORES_STATS | ITEM_RESTORES_EXPERIENCE | X3_ITEM_CLASS_BUFF)) != 0)
            continue;
        if (cmd->statBits <= 0)
            continue;
        out[written].id = id;
        out[written].count = count;
        out[written].all_party = all_party;
        out[written].tier = (cmd->classFlags & ITEM_RESTORES_EP) != 0 ? 1 : 0;
        out[written].no_consume = x3_cheat_no_item_consume();
        written++;
    }
    return written;
}

static int x3_qh_predict_item_heal(void *ctx, int item_id, int target_id) {
    BattleUnit *unit = x3_unitSideGet(target_id);
    s32 amount;
    (void)ctx;

    if (!unit || !unit->stats)
        return 0;
    amount = x3_battleSlotAmountGet(0, unit, item_id, 1);
    return amount > 0 ? amount : 0;
}

static int x3_qh_use_item(void *ctx, int item_id, int target_id) {
    (void)ctx;
    if (x3_inventoryCountGet(0, item_id) <= 0)
        return 0;
    return x3_itemCharacterUse(target_id, item_id) != 0;
}

static int x3_qh_list_skills(void *ctx, const ZgsQuickHealMember *members, int member_count, ZgsQuickHealSkill *out,
                             int capacity) {
    int written = 0;
    int i;
    (void)ctx;

    /* Field ethers are available only for the character roster (roster 0). */
    if (x3_battleCurrentRosterIndexGet() != 0)
        return 0;

    for (i = 0; i < member_count && written < capacity; i++) {
        u8 learned[8];
        s32 learned_count = x3_characterSlotValuesCollect(members[i].id, learned);
        s32 j;

        for (j = 0; j < learned_count && written < capacity; j++) {
            s32 ether_id = learned[j];
            CombatCommand *cmd = x3_battleEtherEntryGet(ether_id);
            s32 cost;

            if (!cmd)
                continue;
            if ((cmd->actionKind != 2 && cmd->actionKind != 3) || (cmd->moveFlags & 0xAu) != 0 || cmd->power == 0)
                continue;
            cost = x3_cheat_infinite_ep() ? 0 : x3_unitEtherCostGet(members[i].id, ether_id);
            if (cost < 0 || members[i].ep < cost)
                continue;
            out[written].caster_index = i;
            out[written].caster_id = members[i].id;
            out[written].skill_id = ether_id;
            out[written].ep_cost = cost;
            out[written].all_party = (cmd->flags & ITEM_TARGETS_PARTY) != 0;
            out[written].self_only = 0;
            written++;
        }
    }
    return written;
}

static int x3_qh_predict_skill_heal(void *ctx, int caster_id, int skill_id, int target_id) {
    CombatCommand *cmd = x3_battleEtherEntryGet(skill_id);
    BattleUnit *acting;
    s32 atk;
    s32 dmg;
    s32 bonus = 0;
    (void)ctx;
    (void)target_id;

    if (!cmd || (cmd->actionKind != 2 && cmd->actionKind != 3) || (cmd->moveFlags & 0xAu) != 0)
        return 0;
    acting = x3_unitSideGet(caster_id);
    if (!acting || !acting->stats)
        return 0;
    /* Mirrors x3_unitUseEtherOnTargets -> x3_calcDmg (ov02/calc_hit.c). */
    atk = cmd->handlerKind == 0 ? acting->stats->physAttack : acting->stats->magAttack;
    dmg = atk * (s32)cmd->power;
    if (x3_unitPoolBonusGet(acting, 0xC, 1, &bonus) != 0)
        dmg += dmg * bonus / 100;
    dmg = dmg / (((s32)cmd->unk_0E >> 4) + 1);
    if (dmg < 0)
        dmg = 0;
    if (dmg > 99999)
        dmg = 99999;
    return dmg;
}

static int x3_qh_use_skill(void *ctx, int caster_id, int skill_id, int target_id) {
    (void)ctx;
    return x3_etherHealUse(caster_id, target_id, skill_id) != 0;
}

int x3_quick_heal_on(void) {
    const ZGameRunArgs *session = x3_session();

    return session && session->quick_heal_on && session->quick_heal_on(session->service_user);
}

int x3_quick_heal_priority(void) {
    const ZGameRunArgs *session = x3_session();

    if (session && session->quick_heal_priority)
        return session->quick_heal_priority(session->service_user);
    return ZGAME_QUICK_HEAL_ITEMS_FIRST;
}

static const ZgsQuickHealOps x3_qh_ops = {
    x3_qh_read_party,  x3_qh_list_items,         x3_qh_predict_item_heal, x3_qh_use_item,
    x3_qh_list_skills, x3_qh_predict_skill_heal, x3_qh_use_skill,
};

int x3_quick_heal_run(int priority, ZgsQuickHealResult *out) {
    return zgs_quick_heal_run(&x3_qh_ops, 0, priority, out);
}

static void x3_qh_build_preview(int priority, ZGameQuickHealPreview *out) {
    ZgsQuickHealPlan plan;
    int ready = x3_debug_data_ready();
    int i;

    memset(out, 0, sizeof(*out));
    zgs_quick_heal_plan(&x3_qh_ops, 0, priority, &plan);
    out->outcome = plan.outcome;
    out->priority = priority;
    out->items_used = plan.items_used;
    out->skills_used = plan.skills_used;
    out->ep_spent = plan.ep_spent;
    out->hp_restored = plan.hp_restored;

    out->item_count = plan.item_count;
    for (i = 0; i < plan.item_count; i++) {
        const char *name = ready ? x3_debug_item_name(0, plan.items[i].item_id, out->items[i].name,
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
        const char *caster = ready ? x3_debug_member_name(plan.skills[i].caster_id, out->skills[i].caster,
                                                          sizeof(out->skills[i].caster))
                                   : 0;
        const char *skill = ready ? x3_debug_name(X3_DEBUG_NAMES_ETHER, plan.skills[i].skill_id, out->skills[i].name,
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
        const char *name = ready ? x3_debug_member_name(plan.members[i].member_id, out->members[i].name,
                                                        sizeof(out->members[i].name))
                                 : 0;
        if (!name || !name[0])
            snprintf(out->members[i].name, sizeof(out->members[i].name), "Member #%d", plan.members[i].member_id);
        out->members[i].hp_before = plan.members[i].hp_before;
        out->members[i].hp_after = plan.members[i].hp_after;
        out->members[i].max_hp = plan.members[i].max_hp;
    }
}

/* Native Episode III modal state for the Quick Heal confirmation dialog. */
#define X3_QH_MAX_LINES 3
#define X3_QH_LINE_SIZE 160

typedef struct X3QhModalState {
    ChoicePrompt prompt;
    char title[96];
    char plain_lines[X3_QH_MAX_LINES][X3_QH_LINE_SIZE];
    char styled_lines[X3_QH_MAX_LINES][X3_QH_LINE_SIZE];
    int line_count;
    int box_width;
    int box_top;
    int prompt_y;
    int active;
} X3QhModalState;

static X3QhModalState s_qh_modal;

static void x3_qh_append_text(char *buf, size_t buf_size, size_t *pos, const char *text) {
    int n;

    if (*pos + 1 >= buf_size)
        return;
    n = snprintf(buf + *pos, buf_size - *pos, "%s", text);
    if (n > 0) {
        size_t added = (size_t)n;
        *pos = (added >= buf_size - *pos) ? (buf_size - 1) : (*pos + added);
    }
}

static void x3_qh_format_summary(const ZGameQuickHealPreview *p) {
    int i;

    snprintf(s_qh_modal.title, sizeof(s_qh_modal.title), "%s",
             p->outcome == ZGAME_QUICK_HEAL_PARTIAL ? "Quick Heal (Partial)" : "Quick Heal");
    s_qh_modal.line_count = 0;

    /* Compact items line (up to 2 items + overflow count). */
    if (p->item_count > 0 && s_qh_modal.line_count < X3_QH_MAX_LINES) {
        size_t ppos = 0;
        size_t spos = 0;
        int show = p->item_count < 2 ? p->item_count : 2;
        char part[96];
        char *plain = s_qh_modal.plain_lines[s_qh_modal.line_count];
        char *styled = s_qh_modal.styled_lines[s_qh_modal.line_count];

        plain[0] = '\0';
        styled[0] = '\0';
        x3_qh_append_text(plain, X3_QH_LINE_SIZE, &ppos, "Uses: ");
        x3_qh_append_text(styled, X3_QH_LINE_SIZE, &spos, "$col808080;Uses: $col988848;");
        for (i = 0; i < show; i++) {
            const ZGameQuickHealItemPreview *it = &p->items[i];
            if (i > 0) {
                x3_qh_append_text(plain, X3_QH_LINE_SIZE, &ppos, ", ");
                x3_qh_append_text(styled, X3_QH_LINE_SIZE, &spos, ", ");
            }
            if (it->used > 1)
                snprintf(part, sizeof(part), "%.24s x%d", it->name, it->used);
            else
                snprintf(part, sizeof(part), "%.24s", it->name);
            x3_qh_append_text(plain, X3_QH_LINE_SIZE, &ppos, part);
            x3_qh_append_text(styled, X3_QH_LINE_SIZE, &spos, part);
        }
        if (p->item_count > show) {
            snprintf(part, sizeof(part), ", +%d more", p->item_count - show);
            x3_qh_append_text(plain, X3_QH_LINE_SIZE, &ppos, part);
            x3_qh_append_text(styled, X3_QH_LINE_SIZE, &spos, part);
        }
        s_qh_modal.line_count++;
    }

    /* Compact ethers line (up to 2 ethers + overflow count). */
    if (p->skill_count > 0 && s_qh_modal.line_count < X3_QH_MAX_LINES) {
        size_t ppos = 0;
        size_t spos = 0;
        int show = p->skill_count < 2 ? p->skill_count : 2;
        char part[96];
        char *plain = s_qh_modal.plain_lines[s_qh_modal.line_count];
        char *styled = s_qh_modal.styled_lines[s_qh_modal.line_count];

        plain[0] = '\0';
        styled[0] = '\0';
        if (p->item_count == 0) {
            x3_qh_append_text(plain, X3_QH_LINE_SIZE, &ppos, "Uses: ");
            x3_qh_append_text(styled, X3_QH_LINE_SIZE, &spos, "$col808080;Uses: $col988848;");
        } else {
            x3_qh_append_text(styled, X3_QH_LINE_SIZE, &spos, "$col988848;");
        }
        for (i = 0; i < show; i++) {
            const ZGameQuickHealSkillPreview *sk = &p->skills[i];
            if (i > 0) {
                x3_qh_append_text(plain, X3_QH_LINE_SIZE, &ppos, ", ");
                x3_qh_append_text(styled, X3_QH_LINE_SIZE, &spos, ", ");
            }
            if (sk->casts > 1)
                snprintf(part, sizeof(part), "%.12s's %.16s x%d (%d EP)", sk->caster, sk->name, sk->casts, sk->ep_cost);
            else
                snprintf(part, sizeof(part), "%.12s's %.18s (%d EP)", sk->caster, sk->name, sk->ep_cost);
            x3_qh_append_text(plain, X3_QH_LINE_SIZE, &ppos, part);
            x3_qh_append_text(styled, X3_QH_LINE_SIZE, &spos, part);
        }
        if (p->skill_count > show) {
            snprintf(part, sizeof(part), ", +%d more", p->skill_count - show);
            x3_qh_append_text(plain, X3_QH_LINE_SIZE, &ppos, part);
            x3_qh_append_text(styled, X3_QH_LINE_SIZE, &spos, part);
        }
        s_qh_modal.line_count++;
    }

    if (s_qh_modal.line_count == 0) {
        snprintf(s_qh_modal.plain_lines[0], X3_QH_LINE_SIZE, "Restore party HP");
        snprintf(s_qh_modal.styled_lines[0], X3_QH_LINE_SIZE, "Restore party HP");
        s_qh_modal.line_count = 1;
    }
}

static void x3_qh_layout_modal(void) {
    int max_w = x3_xglFontGetFormattedWidth(s_qh_modal.title);
    int top_box_h = 30 + s_qh_modal.line_count * 24 + 8;
    int gap = 14;
    int total_h = top_box_h + gap + 83;
    int i;

    for (i = 0; i < s_qh_modal.line_count; i++) {
        int w = x3_xglFontGetFormattedWidth(s_qh_modal.plain_lines[i]);
        if (w > max_w)
            max_w = w;
    }
    s_qh_modal.box_width = max_w + 48;
    if (s_qh_modal.box_width < 248)
        s_qh_modal.box_width = 248;
    if (s_qh_modal.box_width > 432)
        s_qh_modal.box_width = 432;

    s_qh_modal.box_top = (448 - total_h) / 2;
    if (s_qh_modal.box_top < 24)
        s_qh_modal.box_top = 24;
    s_qh_modal.prompt_y = s_qh_modal.box_top + top_box_h + gap;
}

static void x3_qh_draw_summary_box(void) {
    FontRect rect;
    s32 title_w = x3_xglFontGetFormattedWidth(s_qh_modal.title);
    s32 width = s_qh_modal.box_width;
    s32 top_box_h = 30 + s_qh_modal.line_count * 24 + 8;
    s32 left = CELL_GS_X(256 - (width >> 1));
    s32 line_y;
    int i;

    rect.left = left;
    rect.right = left + (width << 4);
    rect.top = CELL_GS_Y(s_qh_modal.box_top);
    rect.bottom = rect.top + (top_box_h << 4);
    x3_fontQueueColorState(0x73272120);
    x3_xglFontDrawBoxBlend(&rect, 2, 0, 0);
    x3_fontQueueColorState(0x80554643);
    x3_fontQueueSprite(rect.left + 0x40, rect.top + 0x40, rect.right - 0x40, rect.top + 0x1B0);

    line_y = rect.top + 0x1E0;
    x3_fontQueueColorState(0x73423732);
    for (i = 0; i <= s_qh_modal.line_count; i++) {
        x3_fontQueueLine(rect.left + 0x20, line_y, rect.right - 0x20, line_y);
        line_y += 0x180;
    }

    x3_xglFontPrintTitle();
    x3_xglFontPrintScaleEscape(0x10);
    x3_xglFontPrintShadowEffect(0, 0, 0);
    x3_xglFontPrintAlphaCommand(0x44, 0, 0x80);
    x3_xglFontSetColor(0x2D, 0x2D, 0x56);
    x3_xglFontPrintIndexed(256 - (title_w >> 1), s_qh_modal.box_top + 4, s_qh_modal.title);

    x3_xglFontPrintScaleEscape(0xF);
    x3_xglFontSetColor(0x62, 0x62, 0x62);
    for (i = 0; i < s_qh_modal.line_count; i++) {
        s32 lw = (x3_xglFontGetFormattedWidth(s_qh_modal.plain_lines[i]) * 15) >> 4;
        x3_xglFontPrintIndexed(256 - (lw >> 1), s_qh_modal.box_top + 31 + i * 24, s_qh_modal.styled_lines[i]);
    }
}

static void x3_qh_draw_callback(XglPacket *packet) {
    int modal_alpha;
    (void)packet;

    if (!s_qh_modal.active)
        return;
    modal_alpha = ((int)(u8)s_qh_modal.prompt.fadeIn * (int)s_qh_modal.prompt.fadeOut) >> 7;
    if (modal_alpha > 0x80)
        modal_alpha = 0x80;
    if (modal_alpha <= 0)
        return;

    x3_xglFontFlush();
    x3_xglFontSetColorScale(0x80);
    x3_xglFontSetDepthIndex(1);
    /* Clear Z to 0 without overwriting the frozen 3D field RGB so 2D primitives and glyphs stay in front. */
    x3_fontQueueSpriteBlack();

    x3_xglFontSetAlphaScale(modal_alpha);
    x3_fontQueueColorState(0x38000000);
    x3_fontQueueSprite(CELL_GS_X(0), CELL_GS_Y(0), CELL_GS_X(0x200), CELL_GS_Y(0x1C0));

    x3_xglFontResetState();
    x3_qh_draw_summary_box();

    /* ChoicePrompt modulates its own fadeIn*fadeOut alpha, so draw it with full font alpha scale. */
    x3_xglFontResetState();
    x3_xglFontSetAlphaScale(0x80);
    x3_choicePromptDraw(&s_qh_modal.prompt, 0, s_qh_modal.prompt_y);
    x3_xglFontFlush();
    x3_xglFontSetColorScale(0x80);
    x3_xglFontSetAlphaScale(0x80);
}

static int x3_qh_confirm_dialog(int initial_priority, const ZGameQuickHealPreview *initial_preview,
                                int *chosen_priority) {
    int decided = 0;
    int confirmed = 0;
    s8 saved_vsyncs;
    XglRenderFadeCallback saved_game_loop_hook;
    XglRenderFadeCallback saved_frame_update_hook;

    x3_systemMessageTableEnable();
    memset(&s_qh_modal, 0, sizeof(s_qh_modal));
    x3_qh_format_summary(initial_preview);
    x3_qh_layout_modal();
    x3_choicePromptInit(&s_qh_modal.prompt, "Heal the party?", 0, 220);
    s_qh_modal.active = 1;

    saved_vsyncs = x3_gVsyncsPerFrame;
    x3_gVsyncsPerFrame = 1;
    saved_game_loop_hook = x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_GAME_LOOP];
    saved_frame_update_hook = x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_FRAME_UPDATE];
    x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_GAME_LOOP] = x3_qh_draw_callback;
    x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_FRAME_UPDATE] = 0;

    x3_seVoiceStartDefault(X3_SE_OPEN);
    x3_padStatusMasksClear();
    x3_PadData[0].pressed = 0;
    x3_PadData[0].directionPressed = 0;
    x3_PadData[0].repeated = 0;
    x3_PadData[0].directionRepeated = 0;

    for (;;) {
        x3_musicQueueUpdate();
        x3_soundCueUpdate();
        x3_VibrationEngine();

        x3_pxySetFieldMode(1);
        x3_pxySetSyncMode(2);
        x3_pxySetColorScale(&x3_stateBlockGet()->vector850);
        x3_pxyEnableFlag8();
        x3_XenoActorDisp();

        x3_padStatusSampleGroups();
        x3_menuPulseAdvance();

        if (x3_menuPadSoftReset() != 0 || (GAME_LOOP_BLOCK->loopFlags & LOOP_FLAG_ABORT) != 0) {
            if (x3_menuPadSoftReset() != 0)
                x3_gameAbortRequest();
            confirmed = 0;
            break;
        }

        if (!decided) {
            if (x3_choicePromptUpdate(&s_qh_modal.prompt, 1)) {
                decided = 1;
                confirmed = (s_qh_modal.prompt.state == 0);
                if (!confirmed)
                    x3_seVoiceStartDefault(X3_SE_CANCEL);
            }
        } else {
            x3_choicePromptUpdate(&s_qh_modal.prompt, 0);
            if (s_qh_modal.prompt.fadeOut == 0)
                break;
        }

        x3_xglSleep();
    }

    s_qh_modal.active = 0;
    x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_GAME_LOOP] = saved_game_loop_hook;
    x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_FRAME_UPDATE] = saved_frame_update_hook;
    x3_gVsyncsPerFrame = saved_vsyncs;
    x3_xglPadSetDefaults();
    x3_PadData[0].pressed = 0;
    x3_PadData[0].directionPressed = 0;
    x3_PadData[0].repeated = 0;
    x3_PadData[0].directionRepeated = 0;

    if (chosen_priority)
        *chosen_priority = initial_priority;
    return confirmed;
}

static void x3_qh_apply(int priority) {
    const ZGameRunArgs *session = x3_session();
    ZGameQuickHealPreview detail;
    ZgsQuickHealResult result;
    int outcome;

    x3_qh_build_preview(priority, &detail);
    outcome = x3_quick_heal_run(priority, &result);
    detail.outcome = outcome;
    detail.items_used = result.items_used;
    detail.skills_used = result.skills_used;
    detail.ep_spent = result.ep_spent;
    detail.hp_restored = result.hp_restored;

    zlog_write(zlog_channel("x3"), ZLOG_INFO, "quick heal (%s, roster=%d): outcome=%d items=%d skills=%d ep=%d hp=%d",
               priority == ZGAME_QUICK_HEAL_SKILLS_FIRST ? "skills" : "items", x3_battleCurrentRosterIndexGet(),
               outcome, result.items_used, result.skills_used, result.ep_spent, result.hp_restored);
    if (outcome == ZGAME_QUICK_HEAL_FULL || outcome == ZGAME_QUICK_HEAL_PARTIAL)
        x3_seVoiceStartDefault(X3_SE_CONFIRM);
    else if (outcome == ZGAME_QUICK_HEAL_UNAVAILABLE)
        x3_seVoiceStartDefault(X3_SE_REFUSE);
    if (session && session->quick_heal_notice_detail)
        session->quick_heal_notice_detail(session->service_user, &detail);
    else if (session && session->quick_heal_notice)
        session->quick_heal_notice(session->service_user, outcome, result.items_used, result.ep_spent);
}

int x3_quick_heal_trigger(void) {
    const ZGameRunArgs *session = x3_session();
    int priority = x3_quick_heal_priority();
    ZGameQuickHealPreview preview;

    x3_qh_build_preview(priority, &preview);
    if (preview.outcome == ZGAME_QUICK_HEAL_ALREADY_FULL || preview.outcome == ZGAME_QUICK_HEAL_UNAVAILABLE) {
        if (preview.outcome == ZGAME_QUICK_HEAL_UNAVAILABLE)
            x3_seVoiceStartDefault(X3_SE_REFUSE);
        if (session && session->quick_heal_notice)
            session->quick_heal_notice(session->service_user, preview.outcome, 0, 0);
        return 0;
    }
    if (session && session->quick_heal_confirm_on && session->quick_heal_confirm_on(session->service_user)) {
        int chosen_priority = priority;
        if (x3_qh_confirm_dialog(priority, &preview, &chosen_priority))
            x3_qh_apply(chosen_priority);
        return 1;
    }
    x3_qh_apply(priority);
    return 0;
}
