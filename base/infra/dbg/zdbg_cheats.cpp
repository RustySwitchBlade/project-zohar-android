/* Shared F1 Cheats panel UI for all games. See zdbg_cheats.h. */
#include "zohar/zdbg_cheats.h"

#include "zohar/zdbg.h"
#include "zohar/zlog.h"
#include "zohar/zstr.h"

#include <imgui.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

int log_channel() {
    static const int ch = zlog_channel("cheats");
    return ch;
}

std::string copy_str(const char *s) {
    return s ? std::string(s) : std::string();
}

const char *text_of(const std::string &key) {
    return key.empty() ? "" : zstr_get(key.c_str());
}

struct ToggleEntry {
    std::string id;
    std::string label_key;
    std::string help_key;
    ZdbgCheatSection section = ZDBG_CHEAT_COMBAT;
    bool (*get)(void *user) = nullptr;
    void (*set)(void *user, bool enabled) = nullptr;
};

struct MultiplierEntry {
    std::string id;
    std::string label_key;
    std::string help_key;
    int min_value = 1;
    int max_value = 10;
    int (*get)(void *user) = nullptr;
    void (*set)(void *user, int value) = nullptr;
};

struct GlobalEntry {
    std::string id;
    std::string label_key;
    std::string help_key;
    int64_t min_value = 0;
    int64_t max_value = 0;
    int step = 1000;
    bool (*read)(void *user, int64_t *out_value) = nullptr;
    bool (*adjust)(void *user, int64_t delta) = nullptr;
};

struct MemberValueEntry {
    std::string id;
    std::string label_key;
    std::string help_key;
    bool add_only = false;
    int64_t min_value = 0;
    int64_t max_value = 0;
    int step = 1000;
    bool (*read)(void *user, int member_id, int64_t *out_value) = nullptr;
    bool (*adjust)(void *user, int member_id, int64_t delta) = nullptr;
};

struct StatEntry {
    std::string id;
    std::string label_key;
    int min_value = 1;
    int max_value = 999;
    int step = 10;
    bool (*read)(void *user, int member_id, int *out_value) = nullptr;
    bool (*adjust)(void *user, int member_id, int delta) = nullptr;
};

struct CheatsPanelState {
    std::string panel_id;
    std::string title_key;
    std::string help_key;
    void *user = nullptr;
    ZdbgUnavailable values_unavailable = nullptr;
    int (*list_members)(void *user, ZdbgCheatMember *out, int max) = nullptr;
    bool (*heal_available)(void *user) = nullptr;
    bool (*heal_party)(void *user) = nullptr;

    std::vector<ToggleEntry> toggles;
    std::vector<MultiplierEntry> multipliers;
    std::vector<GlobalEntry> globals;
    std::vector<MemberValueEntry> member_values;
    std::vector<StatEntry> stats;

    int selected_member_id = -1; /* -1 = all party */
    int active_tab = 0;
    int pending_tab = -1;
};

std::unordered_map<std::string, std::unique_ptr<CheatsPanelState>> &panels_store() {
    static std::unordered_map<std::string, std::unique_ptr<CheatsPanelState>> store;
    return store;
}

void draw_help(const std::string &help_key) {
    if (!help_key.empty()) {
        ImGui::SameLine();
        zdbg_help_mark(text_of(help_key));
    }
}

void draw_toggles_tab(CheatsPanelState &st) {
    static const struct {
        ZdbgCheatSection section;
        const char *header_key;
    } kSections[] = {
        {ZDBG_CHEAT_COMBAT, "cheats.section.combat"},
        {ZDBG_CHEAT_LOOT, "cheats.section.loot"},
        {ZDBG_CHEAT_FIELD, "cheats.section.field"},
    };

    bool any_on = false;
    for (const auto &t : st.toggles) {
        if (t.get && t.get(st.user))
            any_on = true;
    }

    for (const auto &sec : kSections) {
        bool has_any = false;
        for (const auto &t : st.toggles) {
            if (t.section == sec.section) {
                has_any = true;
                break;
            }
        }
        if (!has_any)
            continue;
        ImGui::SeparatorText(zstr_get(sec.header_key));
        for (size_t i = 0; i < st.toggles.size(); i++) {
            const ToggleEntry &t = st.toggles[i];
            if (t.section != sec.section || !t.get || !t.set)
                continue;
            ImGui::PushID(static_cast<int>(i));
            bool enabled = t.get(st.user);
            if (ImGui::Checkbox(text_of(t.label_key), &enabled)) {
                t.set(st.user, enabled);
                zdbg_note_session_change();
                zlog_write(log_channel(), ZLOG_INFO, "cheat %s: %s", t.id.c_str(), enabled ? "on" : "off");
            }
            draw_help(t.help_key);
            ImGui::PopID();
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::BeginDisabled(!any_on);
    if (ImGui::Button(zstr_get("cheats.action.disable_all"))) {
        for (const auto &t : st.toggles) {
            if (t.get && t.set && t.get(st.user))
                t.set(st.user, false);
        }
        zlog_write(log_channel(), ZLOG_INFO, "cheats: all toggles disabled");
    }
    ImGui::EndDisabled();
}

void draw_multipliers_tab(CheatsPanelState &st) {
    bool any_non_one = false;
    for (size_t i = 0; i < st.multipliers.size(); i++) {
        const MultiplierEntry &m = st.multipliers[i];
        if (!m.get || !m.set)
            continue;
        const int cur = std::clamp(m.get(st.user), m.min_value, m.max_value);
        if (cur != 1)
            any_non_one = true;

        ImGui::PushID(static_cast<int>(i));
        ImGui::TextUnformatted(text_of(m.label_key));
        draw_help(m.help_key);

        int value = cur;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.5f);
        if (ImGui::SliderInt("##slider", &value, m.min_value, m.max_value, "x%d")) {
            value = std::clamp(value, m.min_value, m.max_value);
            if (value != cur) {
                m.set(st.user, value);
                zdbg_note_session_change();
                zlog_write(log_channel(), ZLOG_INFO, "cheat multiplier %s: x%d", m.id.c_str(), value);
            }
        }
        static const int kPresets[] = {1, 2, 5, 10};
        for (int p : kPresets) {
            if (p < m.min_value || p > m.max_value)
                continue;
            ImGui::SameLine();
            char btn[16];
            std::snprintf(btn, sizeof(btn), "x%d", p);
            if (ImGui::SmallButton(btn) && p != cur) {
                m.set(st.user, p);
                zdbg_note_session_change();
                zlog_write(log_channel(), ZLOG_INFO, "cheat multiplier %s: x%d", m.id.c_str(), p);
            }
        }
        ImGui::Spacing();
        ImGui::PopID();
    }

    ImGui::Separator();
    ImGui::BeginDisabled(!any_non_one);
    if (ImGui::Button(zstr_get("cheats.action.reset_multipliers"))) {
        for (const auto &m : st.multipliers) {
            if (m.get && m.set && m.get(st.user) != 1)
                m.set(st.user, 1);
        }
        zlog_write(log_channel(), ZLOG_INFO, "cheats: multipliers reset to x1");
    }
    ImGui::EndDisabled();
}

void draw_values_tab(CheatsPanelState &st) {
    if (st.values_unavailable) {
        if (const char *reason = st.values_unavailable(st.user)) {
            ImGui::TextWrapped("%s", zstr_get(reason));
            return;
        }
    }

    if (st.heal_party) {
        const bool can_heal = !st.heal_available || st.heal_available(st.user);
        ImGui::BeginDisabled(!can_heal);
        if (ImGui::Button(zstr_get("cheats.action.heal_party"))) {
            if (st.heal_party(st.user)) {
                zdbg_note_session_change();
                zlog_write(log_channel(), ZLOG_INFO, "cheat value: full party heal");
            }
        }
        ImGui::EndDisabled();
        ImGui::Spacing();
    }

    if (!st.globals.empty()) {
        ImGui::SeparatorText(zstr_get("cheats.section.global"));
        for (size_t i = 0; i < st.globals.size(); i++) {
            GlobalEntry &g = st.globals[i];
            if (!g.read || !g.adjust)
                continue;
            ImGui::PushID(static_cast<int>(i));
            int64_t current = 0;
            const bool available = g.read(st.user, &current);
            if (available)
                ImGui::Text("%s: %lld", text_of(g.label_key), static_cast<long long>(current));
            else
                ImGui::TextDisabled("%s: --", text_of(g.label_key));
            draw_help(g.help_key);

            ImGui::BeginDisabled(!available);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.5f);
            if (ImGui::InputInt("##step", &g.step, 100, 1000))
                g.step = std::clamp(g.step, 1, INT_MAX);
            ImGui::SameLine();
            if (ImGui::Button(zstr_get("cheats.action.subtract"))) {
                if (g.adjust(st.user, -static_cast<int64_t>(g.step))) {
                    zdbg_note_session_change();
                    zlog_write(log_channel(), ZLOG_INFO, "cheat value %s: -%d", g.id.c_str(), g.step);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button(zstr_get("cheats.action.add"))) {
                if (g.adjust(st.user, static_cast<int64_t>(g.step))) {
                    zdbg_note_session_change();
                    zlog_write(log_channel(), ZLOG_INFO, "cheat value %s: +%d", g.id.c_str(), g.step);
                }
            }
            static const int kQuickGlobal[] = {-1000, 1000, 10000};
            for (int q : kQuickGlobal) {
                ImGui::SameLine();
                char btn[24];
                std::snprintf(btn, sizeof(btn), "%+d", q);
                if (ImGui::SmallButton(btn)) {
                    if (g.adjust(st.user, static_cast<int64_t>(q))) {
                        zdbg_note_session_change();
                        zlog_write(log_channel(), ZLOG_INFO, "cheat value %s: %+d", g.id.c_str(), q);
                    }
                }
            }
            ImGui::EndDisabled();
            ImGui::Spacing();
            ImGui::PopID();
        }
    }

    if (st.list_members && (!st.member_values.empty() || !st.stats.empty())) {
        ZdbgCheatMember members[32] = {};
        const int member_count = std::clamp(st.list_members(st.user, members, 32), 0, 32);

        if (st.selected_member_id != -1) {
            bool found = false;
            for (int i = 0; i < member_count; i++) {
                if (members[i].id == st.selected_member_id) {
                    found = true;
                    break;
                }
            }
            if (!found)
                st.selected_member_id = -1;
        }

        ImGui::SeparatorText(zstr_get("cheats.section.party"));
        if (member_count == 0) {
            ImGui::TextDisabled("%s", zstr_get("cheats.values.no_members"));
            return;
        }

        const char *preview = zstr_get("cheats.target.all_party");
        for (int i = 0; i < member_count; i++) {
            if (members[i].id == st.selected_member_id) {
                preview = (members[i].name && members[i].name[0]) ? members[i].name : "?";
                break;
            }
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 15.0f);
        if (ImGui::BeginCombo(zstr_get("cheats.target.label"), preview)) {
            const bool all_sel = st.selected_member_id == -1;
            if (ImGui::Selectable(zstr_get("cheats.target.all_party"), all_sel))
                st.selected_member_id = -1;
            if (all_sel)
                ImGui::SetItemDefaultFocus();
            for (int i = 0; i < member_count; i++) {
                ImGui::PushID(i);
                const char *name = (members[i].name && members[i].name[0]) ? members[i].name : "?";
                const bool sel = st.selected_member_id == members[i].id;
                if (ImGui::Selectable(name, sel))
                    st.selected_member_id = members[i].id;
                if (sel)
                    ImGui::SetItemDefaultFocus();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::Spacing();

        auto apply_member_value = [&](MemberValueEntry &mv, int64_t delta) {
            bool any_ok = false;
            if (st.selected_member_id == -1) {
                for (int i = 0; i < member_count; i++) {
                    int64_t dummy = 0;
                    if (mv.read(st.user, members[i].id, &dummy) && mv.adjust(st.user, members[i].id, delta))
                        any_ok = true;
                }
            } else {
                any_ok = mv.adjust(st.user, st.selected_member_id, delta);
            }
            if (any_ok) {
                zdbg_note_session_change();
                zlog_write(log_channel(), ZLOG_INFO, "cheat value %s (target %d): %+lld", mv.id.c_str(),
                           st.selected_member_id, static_cast<long long>(delta));
            }
        };

        for (size_t i = 0; i < st.member_values.size(); i++) {
            MemberValueEntry &mv = st.member_values[i];
            if (!mv.read || !mv.adjust)
                continue;
            ImGui::PushID(1000 + static_cast<int>(i));

            int64_t current = 0;
            bool available = false;
            if (st.selected_member_id == -1) {
                for (int m = 0; m < member_count; m++) {
                    if (mv.read(st.user, members[m].id, &current)) {
                        available = true;
                        break;
                    }
                }
                if (available)
                    ImGui::Text("%s (%s)", text_of(mv.label_key), zstr_get("cheats.target.all_party"));
                else
                    ImGui::TextDisabled("%s: --", text_of(mv.label_key));
            } else {
                available = mv.read(st.user, st.selected_member_id, &current);
                if (available)
                    ImGui::Text("%s: %lld", text_of(mv.label_key), static_cast<long long>(current));
                else
                    ImGui::TextDisabled("%s: --", text_of(mv.label_key));
            }
            draw_help(mv.help_key);

            ImGui::BeginDisabled(!available);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.5f);
            if (ImGui::InputInt("##step", &mv.step, 100, 1000))
                mv.step = std::clamp(mv.step, 1, INT_MAX);
            if (!mv.add_only) {
                ImGui::SameLine();
                if (ImGui::Button(zstr_get("cheats.action.subtract")))
                    apply_member_value(mv, -static_cast<int64_t>(mv.step));
            }
            ImGui::SameLine();
            if (ImGui::Button(zstr_get("cheats.action.add")))
                apply_member_value(mv, static_cast<int64_t>(mv.step));
            if (mv.add_only) {
                static const int kQuickExp[] = {1000, 10000};
                for (int q : kQuickExp) {
                    ImGui::SameLine();
                    char btn[24];
                    std::snprintf(btn, sizeof(btn), "+%d", q);
                    if (ImGui::SmallButton(btn))
                        apply_member_value(mv, static_cast<int64_t>(q));
                }
            } else {
                static const int kQuickPts[] = {-100, 100, 1000};
                for (int q : kQuickPts) {
                    ImGui::SameLine();
                    char btn[24];
                    std::snprintf(btn, sizeof(btn), "%+d", q);
                    if (ImGui::SmallButton(btn))
                        apply_member_value(mv, static_cast<int64_t>(q));
                }
            }
            ImGui::EndDisabled();
            ImGui::Spacing();
            ImGui::PopID();
        }

        if (!st.stats.empty() && ImGui::CollapsingHeader(zstr_get("cheats.section.stats"))) {
            auto apply_stat = [&](StatEntry &se, int delta) {
                bool any_ok = false;
                if (st.selected_member_id == -1) {
                    for (int i = 0; i < member_count; i++) {
                        int dummy = 0;
                        if (se.read(st.user, members[i].id, &dummy) && se.adjust(st.user, members[i].id, delta))
                            any_ok = true;
                    }
                } else {
                    any_ok = se.adjust(st.user, st.selected_member_id, delta);
                }
                if (any_ok) {
                    zdbg_note_session_change();
                    zlog_write(log_channel(), ZLOG_INFO, "cheat stat %s (target %d): %+d", se.id.c_str(),
                               st.selected_member_id, delta);
                }
            };

            if (ImGui::BeginTable("##cheat_stats", 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit)) {
                const float em = ImGui::GetFontSize();
                ImGui::TableSetupColumn(zstr_get("cheats.stats.col_stat"), ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn(zstr_get("cheats.stats.col_value"), ImGuiTableColumnFlags_WidthFixed,
                                        em * 5.2f);
                ImGui::TableSetupColumn(zstr_get("cheats.stats.col_step"), ImGuiTableColumnFlags_WidthFixed,
                                        em * 6.3f);
                ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, em * 5.2f);
                ImGui::TableHeadersRow();

                for (size_t i = 0; i < st.stats.size(); i++) {
                    StatEntry &se = st.stats[i];
                    if (!se.read || !se.adjust)
                        continue;
                    ImGui::PushID(2000 + static_cast<int>(i));
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(text_of(se.label_key));

                    int current = 0;
                    bool available = false;
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    if (st.selected_member_id == -1) {
                        for (int m = 0; m < member_count; m++) {
                            if (se.read(st.user, members[m].id, &current)) {
                                available = true;
                                break;
                            }
                        }
                        ImGui::TextDisabled("--");
                    } else {
                        available = se.read(st.user, st.selected_member_id, &current);
                        if (available)
                            ImGui::Text("%d", current);
                        else
                            ImGui::TextDisabled("--");
                    }

                    ImGui::BeginDisabled(!available);
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(em * 5.8f);
                    if (ImGui::InputInt("##step", &se.step, 0, 0))
                        se.step = std::clamp(se.step, 1, 99999);

                    ImGui::TableNextColumn();
                    if (ImGui::SmallButton("-"))
                        apply_stat(se, -se.step);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("+"))
                        apply_stat(se, se.step);
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
        }
    }
}

void draw_cheats_panel(void *user) {
    CheatsPanelState *st = static_cast<CheatsPanelState *>(user);
    if (!st)
        return;

    const bool has_toggles = !st->toggles.empty();
    const bool has_mult = !st->multipliers.empty();
    const bool has_values =
        !st->globals.empty() || !st->member_values.empty() || !st->stats.empty() || st->heal_party;
    int tab_ids[3];
    int tab_count = 0;
    if (has_toggles)
        tab_ids[tab_count++] = 0;
    if (has_mult)
        tab_ids[tab_count++] = 1;
    if (has_values)
        tab_ids[tab_count++] = 2;

    /* Allow LB/RB tab cycling on a gamepad when focused inside the Cheats panel. */
    if (tab_count > 1 && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        const bool prev = ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) && !ImGui::IsKeyDown(ImGuiKey_GamepadBack);
        const bool next = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false);
        if (prev || next) {
            int pos = 0;
            for (int i = 0; i < tab_count; i++) {
                if (tab_ids[i] == st->active_tab) {
                    pos = i;
                    break;
                }
            }
            pos = (pos + (next ? 1 : tab_count - 1)) % tab_count;
            st->pending_tab = tab_ids[pos];
        }
    }

    auto tab_flags = [&](int id) -> ImGuiTabItemFlags {
        return st->pending_tab == id ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
    };

    if (ImGui::BeginTabBar("##cheats_tabs")) {
        if (has_toggles && ImGui::BeginTabItem(zstr_get("cheats.tab.combat_field"), nullptr, tab_flags(0))) {
            st->active_tab = 0;
            draw_toggles_tab(*st);
            ImGui::EndTabItem();
        }
        if (has_mult && ImGui::BeginTabItem(zstr_get("cheats.tab.multipliers"), nullptr, tab_flags(1))) {
            st->active_tab = 1;
            draw_multipliers_tab(*st);
            ImGui::EndTabItem();
        }
        if (has_values && ImGui::BeginTabItem(zstr_get("cheats.tab.values"), nullptr, tab_flags(2))) {
            st->active_tab = 2;
            draw_values_tab(*st);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    st->pending_tab = -1;
}

} // namespace

void zdbg_cheats_register(const ZdbgCheatsBackend *backend) {
    if (!backend || !backend->panel_id || !backend->panel_id[0])
        return;

    auto st = std::make_unique<CheatsPanelState>();
    st->panel_id = backend->panel_id;
    st->title_key = copy_str(backend->title_key ? backend->title_key : "cheats.panel.title");
    st->help_key = copy_str(backend->help_key ? backend->help_key : "cheats.panel.help");
    st->user = backend->user;
    st->values_unavailable = backend->values_unavailable;
    st->list_members = backend->list_members;
    st->heal_available = backend->heal_available;
    st->heal_party = backend->heal_party;

    for (int i = 0; i < backend->toggle_count && backend->toggles; i++) {
        const ZdbgCheatToggle &src = backend->toggles[i];
        ToggleEntry dst;
        dst.id = copy_str(src.id);
        dst.label_key = copy_str(src.label_key);
        dst.help_key = copy_str(src.help_key);
        dst.section = src.section;
        dst.get = src.get;
        dst.set = src.set;
        st->toggles.push_back(std::move(dst));
    }

    for (int i = 0; i < backend->multiplier_count && backend->multipliers; i++) {
        const ZdbgCheatMultiplier &src = backend->multipliers[i];
        MultiplierEntry dst;
        dst.id = copy_str(src.id);
        dst.label_key = copy_str(src.label_key);
        dst.help_key = copy_str(src.help_key);
        dst.min_value = src.min_value > 0 ? src.min_value : 1;
        dst.max_value = src.max_value >= dst.min_value ? src.max_value : dst.min_value;
        dst.get = src.get;
        dst.set = src.set;
        st->multipliers.push_back(std::move(dst));
    }

    for (int i = 0; i < backend->global_count && backend->globals; i++) {
        const ZdbgCheatGlobalValue &src = backend->globals[i];
        GlobalEntry dst;
        dst.id = copy_str(src.id);
        dst.label_key = copy_str(src.label_key);
        dst.help_key = copy_str(src.help_key);
        dst.min_value = src.min_value;
        dst.max_value = src.max_value;
        dst.step = src.default_step > 0 ? src.default_step : 1000;
        dst.read = src.read;
        dst.adjust = src.adjust;
        st->globals.push_back(std::move(dst));
    }

    for (int i = 0; i < backend->member_value_count && backend->member_values; i++) {
        const ZdbgCheatMemberValue &src = backend->member_values[i];
        MemberValueEntry dst;
        dst.id = copy_str(src.id);
        dst.label_key = copy_str(src.label_key);
        dst.help_key = copy_str(src.help_key);
        dst.add_only = src.add_only;
        dst.min_value = src.min_value;
        dst.max_value = src.max_value;
        dst.step = src.default_step > 0 ? src.default_step : 1000;
        dst.read = src.read;
        dst.adjust = src.adjust;
        st->member_values.push_back(std::move(dst));
    }

    for (int i = 0; i < backend->stat_count && backend->stats; i++) {
        const ZdbgCheatStat &src = backend->stats[i];
        StatEntry dst;
        dst.id = copy_str(src.id);
        dst.label_key = copy_str(src.label_key);
        dst.min_value = src.min_value;
        dst.max_value = src.max_value;
        dst.step = src.default_step > 0 ? std::clamp(src.default_step, 1, 99999) : 10;
        dst.read = src.read;
        dst.adjust = src.adjust;
        st->stats.push_back(std::move(dst));
    }

    CheatsPanelState *raw = st.get();
    panels_store()[raw->panel_id] = std::move(st);

    ZdbgPanelDesc panel = {};
    panel.id = raw->panel_id.c_str();
    panel.title_key = raw->title_key.c_str();
    panel.group = ZDBG_GROUP_CHEATS;
    panel.audience = ZDBG_FOR_TESTER;
    panel.help_key = raw->help_key.empty() ? nullptr : raw->help_key.c_str();
    panel.draw = draw_cheats_panel;
    panel.user = raw;
    panel.flags = 0; /* Player-facing: always visible in F1 -> Cheats without tester mode. */
    zdbg_add_panel(&panel);
}
