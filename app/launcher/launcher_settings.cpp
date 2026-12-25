#include "launcher_settings.h"

#include "achievement_account.h"
#include "achievement_lists.h"
#include "launcher_list.h"
#include "zohar/zlog.h"
#include "ui_strings.h"

#include "zohar/zi.h"

#include <RmlUi/Core.h>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace {

/* What can change by itself (a gamepad that is connected, a setting of a running game) is read again
 * this often, when the launcher draws at all. */
const uint64_t kReadAgainNs = 500000000ull;
/* The widths of a value and of a binding, in rem (ui/launcher.rcss). */
const float kValueWidth = 18.6f, kValueWidthInGame = 16.6f, kBindWidth = 13.0f, kItemWidth = 34.0f,
            kPathWidth = 13.0f, kFontWidth = 9.8f, kPathLessInGame = 2.0f;

/* What the screen asks in a dialog besides the conflict of a binding. */
enum Ask {
    ASK_NOTHING = 0,
    ASK_PROFILES, /* what to do with the control profile that is edited */
    ASK_NEW,
    ASK_COPY,
    ASK_RENAME,
    ASK_DELETE,
    ASK_RESTORE, /* the default profile as it came */
    ASK_DEVICE,  /* the bindings of the device as they came */
    ASK_PROGRAM, /* the program's controls as they came */
    ASK_ACCOUNT_NAME,     /* RetroAchievements: the user name */
    ASK_ACCOUNT_PASSWORD, /* and the password */
    ASK_ACCOUNT_WAIT,     /* the server is asked */
    ASK_ACCOUNT_OUT       /* signing out */
};
const int kAskYes = 100, kAskNo = 101, kAskShow = 102;

/* Where Back goes from a page. */
struct Place {
    SettingsPage page;
    int focus = -1;
    float scroll = 0.0f;
    bool has_row = false;
    SettingsRow row;
};

/* A row as the document has it. */
struct Shown {
    SettingsRow row;
    Rml::Element *element = nullptr, *name = nullptr;
    Rml::Element *value = nullptr; /* the value, or the keys of a binding */
    Rml::Element *pad = nullptr;   /* the gamepad buttons of a binding, or what clears a folder */
    std::string texts[3];          /* what those three say */
    bool enabled = false;
};

} // namespace

struct LauncherSettings {
    Rml::ElementDocument *document = nullptr;
    LauncherList list;
    Rml::Element *tabs = nullptr, *pane = nullptr;
    SettingsRows rows;
    std::vector<Shown> shown;
    SettingsPage page;
    std::vector<Place> before; /* the pages it was opened from */
    SettingsMemory memory;     /* remembered row and scroll per category */
    bool shown_category = false;
    int focus = -1; /* the index in shown of the row with the focus */
    int link = SETTINGS_LINK_NONE;
    SettingsRow link_row;
    bool stale = true;
    uint64_t read_ns = 0;
    int pressed = -1;
    uint64_t pressed_until = 0;
    int listening = -1; /* the row that waits for a key or button */
    std::string pane_title, pane_text;
    int ask = ASK_NOTHING;
    std::string ask_name, ask_error; /* the name the dialog's field starts with, and why it was refused */
    std::string account_user;        /* the user name typed, while the password is asked */
    bool account_checking = false;   /* the kept sign-in is checked, as the launcher opens */
    bool lists_wanted = false;       /* the Achievements screen was entered: fetch once the account is free */
    bool account_shown = false;      /* the password is shown as typed */
    std::string account_typed;       /* the password typed, kept while it is shown or hidden */
    bool left = false; /* the button under the list has the focus */
    bool live = false; /* the focused setting is alone on the screen */
    std::vector<std::string> gamepads; /* those that the page of the controls lists */
};

namespace {

/* Writes a text of a row where it changed. width: in rem, 0 for as long as it is. */
void write(LauncherSettings *s, Shown &shown, int which, Rml::Element *element, const std::string &text, float width,
           bool again) {
    if (!element || (!again && shown.texts[which] == text))
        return;
    shown.texts[which] = text;
    element->SetInnerRML(launcher_encode(width > 0.0f ? launcher_fitted(element, text, width * launcher_rem(s->document)) : text));
}

/* Turns plain lines and "- Key: text" items into structured RML blocks for the help pane. */
std::string format_pane_rml(const std::string &text) {
    std::string out;
    size_t pos = 0;
    bool gap = false;
    while (pos <= text.size()) {
        const size_t nl = text.find('\n', pos);
        const std::string line = nl == std::string::npos ? text.substr(pos) : text.substr(pos, nl - pos);
        if (line.empty()) {
            gap = !out.empty();
        } else {
            const char *space = gap ? " has-gap" : "";
            gap = false;
            if (line.size() > 2 && line[0] == '-' && line[1] == ' ') {
                const std::string body = line.substr(2);
                const size_t colon = body.find(": ");
                out += std::string("<div class=\"pane-item") + space + "\">";
                if (colon != std::string::npos && colon > 0 && colon < 32) {
                    out += "<span class=\"pane-key\">" + launcher_encode(body.substr(0, colon + 1)) + "</span> " +
                           launcher_encode(body.substr(colon + 2));
                } else {
                    out += launcher_encode(body);
                }
                out += "</div>";
            } else {
                out += std::string("<div class=\"pane-p") + space + "\">" + launcher_encode(line) + "</div>";
            }
        }
        if (nl == std::string::npos)
            break;
        pos = nl + 1;
    }
    return out;
}

void write_pane(LauncherSettings *s) {
    std::string title, text;
    if (s->focus >= 0 && !s->left) {
        const SettingsRow &row = s->shown[static_cast<size_t>(s->focus)].row;
        if (row.kind != SETTINGS_ROW_ACHIEVEMENT) /* its box holds it */
            text = settings_row_description(&s->rows, row);
        title = text.empty() ? "" : settings_row_name(row);
    }
    if (title == s->pane_title && text == s->pane_text)
        return;
    s->pane_title = title;
    s->pane_text = text;
    s->document->GetElementById("pane-title")->SetInnerRML(launcher_encode(title));
    s->document->GetElementById("pane-text")->SetInnerRML(format_pane_rml(text));
    s->pane->SetScrollTop(0.0f);
    s->pane->SetClass("is-shown", !text.empty());
}

/* Brings every text and the greyed rows up to date. again: also the texts that are the same, because
 * the letters have another size. */
void write_rows(LauncherSettings *s, bool again) {
    for (int i = 0; i < s->tabs->GetNumChildren(); i++) {
        Rml::Element *label = s->tabs->GetChild(i)->GetLastChild();
        const std::string title = launcher_encode(settings_rows_category_title(s->rows, i));
        if (label->GetInnerRML() != title)
            label->SetInnerRML(title);
    }
    for (size_t i = 0; i < s->shown.size(); i++) {
        Shown &r = s->shown[i];
        const std::string name = settings_row_name(r.row);
        write(s, r, 0, r.name, r.row.kind == SETTINGS_ROW_HEAD ? launcher_accents_up(name) : name, 0.0f, false);
        if (r.row.kind == SETTINGS_ROW_VALUE) {
            write(s, r, 1, r.value, settings_row_value(&s->rows, r.row),
                  s->rows.in_game ? kValueWidthInGame : kValueWidth, again);
            launcher_mark_arrows(r.value->GetParentNode(), settings_row_can_step(&s->rows, r.row, -1),
                                 settings_row_can_step(&s->rows, r.row, 1));
        } else if (r.row.kind == SETTINGS_ROW_PATH) {
            const bool font = r.row.link == SETTINGS_LINK_FONT;
            write(s, r, 1, r.value, settings_row_value(&s->rows, r.row),
                  (font ? kFontWidth : kPathWidth) - (s->rows.in_game ? kPathLessInGame : 0.0f), again);
            write(s, r, 2, r.pad, ui_text(font ? "launcher.options.default" : "launcher.controls.clear"), 0.0f, false);
            r.element->SetClass("is-either", font); /* both boxes show, and the one in use is lit */
            r.element->SetClass("has-path", zcfg_get_string(r.row.option)[0] != 0);
        } else if (r.row.kind == SETTINGS_ROW_ITEM) {
            const bool waits = static_cast<int>(i) == s->listening;
            write(s, r, 1, r.value,
                  waits ? std::string(ui_text("launcher.options.press")) : settings_row_value(&s->rows, r.row),
                  kItemWidth, again);
        } else if (r.row.kind == SETTINGS_ROW_BIND) {
            const bool waits = static_cast<int>(i) == s->listening;
            const std::string press = waits ? ui_text("launcher.options.press") : "";
            write(s, r, 1, r.value, waits ? press : settings_row_binding(&s->rows, r.row, true), kBindWidth, again);
            write(s, r, 2, r.pad, waits ? press : settings_row_binding(&s->rows, r.row, false), kBindWidth, again);
        } else if (r.row.kind == SETTINGS_ROW_BIND_HEAD) {
            write(s, r, 1, r.value, launcher_accents_up(ui_text("launcher.options.keyboard")), 0.0f, false);
            write(s, r, 2, r.pad, launcher_accents_up(ui_text("launcher.options.gamepad")), 0.0f, false);
        }
        const bool enabled = settings_row_enabled(&s->rows, r.row);
        if (enabled != r.enabled) {
            r.enabled = enabled;
            r.element->SetClass("disabled", !enabled && r.element->IsClassSet("row"));
        }
    }
    write_pane(s);
}

void set_focus(LauncherSettings *s, int index) {
    s->focus = index;
    if (index >= 0)
        s->shown[static_cast<size_t>(index)].element->Focus();
    write_pane(s);
}

void focus_step(LauncherSettings *s, int step) {
    const int count = static_cast<int>(s->shown.size());
    for (int i = s->focus + step; i >= 0 && i < count; i += step) {
        if (s->shown[static_cast<size_t>(i)].enabled) {
            set_focus(s, i);
            launcher_list_reveal(s->list, s->shown[static_cast<size_t>(i)].element);
            return;
        }
    }
}

void focus_page(LauncherSettings *s, int direction) {
    const int count = static_cast<int>(s->shown.size());
    if (s->focus < 0 || s->focus >= count)
        return;
    s->list.document->UpdateDocument();
    const float page = std::max(1.0f, s->list.rows->GetClientHeight() * 0.85f);
    const float start_y = s->shown[static_cast<size_t>(s->focus)].element->GetAbsoluteOffset(Rml::BoxArea::Border).y;
    int target = -1;
    for (int i = s->focus + direction; i >= 0 && i < count; i += direction) {
        if (!s->shown[static_cast<size_t>(i)].enabled)
            continue;
        target = i;
        const float y = s->shown[static_cast<size_t>(i)].element->GetAbsoluteOffset(Rml::BoxArea::Border).y;
        if (std::fabs(y - start_y) >= page)
            break;
    }
    if (target >= 0) {
        set_focus(s, target);
        launcher_list_reveal(s->list, s->shown[static_cast<size_t>(target)].element);
        launcher_list_mark_edges(s->list);
    }
}

const char *row_markup(const SettingsRow &row) {
    switch (row.kind) {
    case SETTINGS_ROW_VALUE: return LAUNCHER_ROW_START LAUNCHER_ROW_VALUE;
    case SETTINGS_ROW_BIND: return LAUNCHER_ROW_START "<span class=\"bind-cell\"/><span class=\"bind-cell\"/>";
    case SETTINGS_ROW_LINK: return LAUNCHER_ROW_START;
    case SETTINGS_ROW_PATH:
        return LAUNCHER_ROW_START "<div class=\"value is-path\"><span class=\"path-clear\"/><span class=\"path-box\"/></div>";
    case SETTINGS_ROW_ITEM: return LAUNCHER_ROW_START "<div class=\"value\"><span class=\"item-text\"/></div>";
    case SETTINGS_ROW_ACHIEVEMENT:
        return "<div class=\"rim\"/><div class=\"plate\"/><div class=\"ach-picture\"/><div class=\"ach-main\"><span class=\"row-name\"/>"
               "<span class=\"ach-about\"/></div><div class=\"ach-side\"><span class=\"ach-points\"/><span class=\"ach-note\"/></div>";
    case SETTINGS_ROW_BIND_HEAD:
        return "<span class=\"row-name\"/><span class=\"bind-cell\"/><span class=\"bind-cell\"/>";
    default: return "";
    }
}

void build_rows(LauncherSettings *s) {
    s->shown.clear();
    while (s->list.rows->GetNumChildren() > 0)
        s->list.rows->RemoveChild(s->list.rows->GetChild(0));
    for (const SettingsRow &row : settings_rows_page(&s->rows, s->page)) {
        Rml::ElementPtr made = s->document->CreateElement("div");
        const bool chosen = row.kind == SETTINGS_ROW_VALUE || row.kind == SETTINGS_ROW_BIND ||
                            row.kind == SETTINGS_ROW_LINK || row.kind == SETTINGS_ROW_ITEM ||
                            row.kind == SETTINGS_ROW_PATH || row.kind == SETTINGS_ROW_ACHIEVEMENT;
        made->SetClassNames(row.kind == SETTINGS_ROW_ACHIEVEMENT ? (row.locked ? "row achievement is-locked" : "row achievement")
                            : chosen                                ? "row"
                            : row.kind == SETTINGS_ROW_HEAD      ? "rows-head"
                            : row.kind == SETTINGS_ROW_BIND_HEAD ? "bind-head"
                                                                 : "about");
        made->SetInnerRML(row_markup(row));
        Shown r;
        r.row = row;
        r.enabled = true;
        r.element = s->list.rows->AppendChild(std::move(made));
        if (chosen)
            r.name = r.element->GetChild(2);
        else if (row.kind != SETTINGS_ROW_BIND_HEAD)
            r.name = r.element;
        if (row.kind == SETTINGS_ROW_ACHIEVEMENT) {
            r.name = r.element->GetChild(3)->GetChild(0);
            r.element->GetChild(3)->GetChild(1)->SetInnerRML(launcher_encode(row.about));
            r.element->GetChild(4)->GetChild(0)->SetInnerRML(launcher_encode(row.text));
            std::string note = launcher_encode(row.note);
            for (size_t at = note.find('\n'); at != std::string::npos; at = note.find('\n', at))
                note.replace(at, 1, "<br/>");
            r.element->GetChild(4)->GetChild(1)->SetInnerRML(note);
            /* A picture that is not there yet leaves its place empty. */
            std::error_code none;
            if (std::filesystem::exists(std::filesystem::path(std::u8string(row.picture.begin(), row.picture.end())), none))
            {
                /* The path is set as an attribute, not written into markup. */
                Rml::Element *frame = r.element->GetChild(2);
                Rml::ElementPtr image = frame->GetOwnerDocument()->CreateElement("img");
                image->SetAttribute("src", row.picture);
                frame->SetInnerRML("");
                frame->AppendChild(std::move(image));
            }
        }
        if (row.kind == SETTINGS_ROW_VALUE) {
            r.value = r.element->GetChild(3)->GetChild(1);
        } else if (row.kind == SETTINGS_ROW_PATH) {
            r.pad = r.element->GetChild(3)->GetChild(0);
            r.value = r.element->GetChild(3)->GetChild(1);
        } else if (row.kind == SETTINGS_ROW_ITEM) {
            r.value = r.element->GetChild(3)->GetChild(0);
        } else if (row.kind == SETTINGS_ROW_BIND || row.kind == SETTINGS_ROW_BIND_HEAD) {
            const int first = row.kind == SETTINGS_ROW_BIND ? 3 : 1;
            r.value = r.element->GetChild(first);
            r.pad = r.element->GetChild(first + 1);
        }
        s->shown.push_back(std::move(r));
    }
}

/* What makes a row the same one after the list was read again. */
bool same_row(const SettingsRow &a, const SettingsRow &b) {
    return a.kind == b.kind && a.option == b.option && a.name == b.name && a.link == b.link &&
           a.setting == b.setting && a.game == b.game && a.slot == b.slot && a.program == b.program &&
           a.control == b.control;
}

/* Builds the rows of the page and puts the focus on the first one that can be chosen from index focus on,
 * else on the last one before it. */
void show_page(LauncherSettings *s, int focus, float scroll) {
    s->pressed = s->listening = s->focus = -1;
    s->left = s->live = false;
    build_rows(s);
    /* Laid out once before the focus, so that the plate fades in and the widths are known. */
    s->document->UpdateDocument();
    write_rows(s, true);
    s->document->UpdateDocument();
    s->list.rows->SetScrollTop(scroll);
    s->focus = std::clamp(focus, 0, static_cast<int>(s->shown.size())) - 1;
    const int before = s->focus;
    focus_step(s, 1);
    if (s->focus == before) {
        s->focus = static_cast<int>(s->shown.size());
        focus_step(s, -1);
        if (s->focus == static_cast<int>(s->shown.size()))
            s->focus = -1;
    }
    launcher_list_mark_edges(s->list);
}

void press(LauncherSettings *s, int index, uint64_t until) {
    if (s->pressed >= 0 && s->pressed < static_cast<int>(s->shown.size()))
        s->shown[static_cast<size_t>(s->pressed)].element->SetClass("is-pressed", false);
    s->pressed = index;
    s->pressed_until = until;
    if (index >= 0)
        s->shown[static_cast<size_t>(index)].element->SetClass("is-pressed", true);
}

bool adjusts_live(const LauncherSettings *s, const SettingsRow &row) {
    return s->rows.in_game && settings_row_live(row);
}

/* Whether choosing the row does something. A value only changes with its arrows, and its row never dips. */
bool activates(const LauncherSettings *s, const SettingsRow &row) {
    return adjusts_live(s, row) || row.kind != SETTINGS_ROW_VALUE || row.link != SETTINGS_LINK_NONE || row.page != SETTINGS_PAGE_CATEGORY;
}

void listen(LauncherSettings *s, int index) {
    if (s->listening >= 0)
        s->shown[static_cast<size_t>(s->listening)].element->SetClass("is-listening", false);
    s->listening = index;
    if (index >= 0)
        s->shown[static_cast<size_t>(index)].element->SetClass("is-listening", true);
    s->stale = true;
}

void ask(LauncherSettings *s, int what, const std::string &name = "") {
    s->ask = what;
    s->ask_name = name;
    s->ask_error.clear();
}

/* What a row of the pages of the controls does. Returns false for any other row. */
bool controls_link(LauncherSettings *s, const SettingsRow &row) {
    InputRuntime *rt = s->rows.input;
    const SettingsPage &page = s->page;
    switch (row.link) {
    case SETTINGS_LINK_PROFILES: ask(s, ASK_PROFILES); return true;
    case SETTINGS_LINK_TOUCH: zp_touch_controls_edit(); return true;
    case SETTINGS_LINK_ADD:
    case SETTINGS_LINK_COMBINATION: {
        const bool pair = row.link == SETTINGS_LINK_COMBINATION;
        const int begun = page.program.empty()
                              ? input_capture_begin(rt, s->rows.device, page.control, false, zp_time_ns(), pair)
                              : input_capture_begin_program(rt, page.program, false, zp_time_ns(), pair);
        if (begun == Z_OK)
            listen(s, s->focus);
        return true;
    }
    case SETTINGS_LINK_CLEAR:
        if (page.program.empty())
            input_clear(rt, s->rows.device, page.control);
        else
            input_program_clear(rt, page.program);
        break;
    case SETTINGS_LINK_DEFAULT:
        if (page.kind != SETTINGS_PAGE_SOURCES) {
            ask(s, row.program.empty() ? ASK_DEVICE : ASK_PROGRAM);
            return true;
        }
        if (page.program.empty())
            input_reset_control(rt, s->rows.device, page.control);
        else
            input_program_reset(rt, page.program);
        break;
    default: return false;
    }
    launcher_settings_reload(s);
    return true;
}

ZcfgOption *account_option(LauncherSettings *s);

void choose(LauncherSettings *s) {
    if (s->focus < 0)
        return;
    const SettingsRow row = s->shown[static_cast<size_t>(s->focus)].row;
    if (row.page != SETTINGS_PAGE_CATEGORY) {
        SettingsPage page;
        page.kind = row.page;
        page.control = row.control;
        page.program = row.program;
        launcher_settings_open(s, page);
        return;
    }
    if (!activates(s, row))
        return;
    if (adjusts_live(s, row)) {
        s->live = true;
        return;
    }
    press(s, s->focus, zp_time_ns() + kRowPressNs);
    if (row.kind == SETTINGS_ROW_BIND) {
        if (input_capture_begin_either(s->rows.input, row.control, row.program, zp_time_ns()) == Z_OK)
            listen(s, s->focus);
    } else if (controls_link(s, row)) {
        return;
    } else if (row.link == SETTINGS_LINK_ACCOUNT) {
        const ZcfgOption *user = account_option(s);
        ask(s, user && zcfg_get_string(user)[0] ? ASK_ACCOUNT_OUT : ASK_ACCOUNT_NAME);
    } else if (row.link != SETTINGS_LINK_NONE) {
        s->link = row.link;
        s->link_row = row;
    }
}

void step_value(LauncherSettings *s, int direction) {
    if (s->focus < 0)
        return;
    const SettingsRow row = s->shown[static_cast<size_t>(s->focus)].row;
    const int link = settings_row_step(&s->rows, row, direction);
    if (link != SETTINGS_LINK_NONE) {
        s->link = link;
        s->link_row = row;
    }
    s->stale = true;
    /* Another profile or device has other rows under it. */
    if (row.setting == SETTINGS_CONTROL_DEVICE || row.setting == SETTINGS_CONTROL_EDIT)
        launcher_settings_reload(s);
}

/* The default of the focused row. Among the keys and buttons of a control it takes one away. */
void reset_row(LauncherSettings *s) {
    if (s->focus < 0)
        return;
    const SettingsRow row = s->shown[static_cast<size_t>(s->focus)].row;
    if (s->page.kind == SETTINGS_PAGE_SOURCES && row.setting == SETTINGS_CONTROL_MODE) {
        settings_remove_source(&s->rows, s->page, row.slot);
        launcher_settings_reload(s);
        return;
    }
    settings_row_reset(&s->rows, row);
    s->stale = true;
    if (row.setting == SETTINGS_CONTROL_DEVICE || row.setting == SETTINGS_CONTROL_EDIT)
        launcher_settings_reload(s);
}

/* Clears/unbinds the focused binding row (all sources, or keyboard/gamepad side only). */
void clear_row(LauncherSettings *s, int scope) {
    if (s->focus < 0)
        return;
    const SettingsRow row = s->shown[static_cast<size_t>(s->focus)].row;
    if (s->page.kind == SETTINGS_PAGE_SOURCES && row.setting == SETTINGS_CONTROL_MODE) {
        settings_remove_source(&s->rows, s->page, row.slot);
        launcher_settings_reload(s);
        return;
    }
    if (!settings_row_can_clear(&s->rows, row))
        return;
    settings_row_clear(&s->rows, row, scope);
    press(s, s->focus, zp_time_ns() + kRowPressNs);
    s->stale = true;
}

bool is_inside(Rml::Element *node, Rml::Element *ancestor) {
    for (; node && ancestor; node = node->GetParentNode())
        if (node == ancestor)
            return true;
    return false;
}

void save_category_place(LauncherSettings *s) {
    if (!s->shown_category)
        return;
    SettingsCategoryPlace place;
    int category = s->page.category;
    if (s->before.empty()) {
        place.focus = std::max(0, s->focus);
        place.scroll = s->list.rows ? s->list.rows->GetScrollTop() : 0.0f;
        if (s->focus >= 0 && s->focus < static_cast<int>(s->shown.size())) {
            place.has_row = true;
            place.row = s->shown[static_cast<size_t>(s->focus)].row;
        }
    } else {
        const Place &root = s->before.front();
        category = root.page.category;
        place.focus = std::max(0, root.focus);
        place.scroll = root.scroll;
        place.has_row = root.has_row;
        place.row = root.row;
    }
    /* The Achievements tabs are a screen of their own: the Settings screen opens on a Settings tab. */
    if (category < settings_rows_achievements())
        s->memory.last_category = category;
    s->memory.categories[category] = place;
}

std::string owner_name(const InputOwner &owner) {
    if (owner.program)
        return ui_text(("input.program." + owner.id).c_str());
    const ZiAction *action = zi_action_of_control(owner.control);
    return action ? ui_text((std::string("input.action.") + action->name).c_str())
                  : ui_format("input.control_number", {std::to_string(owner.control)});
}

/* The first "Profile N" that no profile is called yet. */
std::string free_name(InputRuntime *rt) {
    const std::vector<std::string> ids = input_scheme_ids(rt);
    for (size_t n = ids.size() + 1;; n++) {
        const std::string name = ui_format("launcher.controls.new_name", {std::to_string(n)});
        if (std::none_of(ids.begin(), ids.end(), [&](const std::string &id) { return input_scheme_label(rt, id) == name; }))
            return name;
    }
}

ZcfgOption *account_option(LauncherSettings *s) {
    return zcfg_find(s->rows.registry, "achievements.user");
}

bool is_account_ask(int ask) {
    return ask >= ASK_ACCOUNT_NAME && ask <= ASK_ACCOUNT_OUT;
}

void account_dialog(LauncherSettings *s, HomeDialog *d) {
    const auto button = [d](int id, const char *key) { d->buttons.push_back({id, ui_text(key)}); };
    switch (s->ask) {
    case ASK_ACCOUNT_NAME:
    case ASK_ACCOUNT_PASSWORD:
        d->title = ui_text("launcher.achievements.sign_in");
        d->text = ui_text(s->ask == ASK_ACCOUNT_NAME ? "launcher.achievements.user" : "launcher.achievements.password");
        d->has_field = true;
        d->secret = s->ask == ASK_ACCOUNT_PASSWORD && !s->account_shown;
        d->typing = s->ask == ASK_ACCOUNT_NAME ? ZP_TYPING_USER_NAME
                    : s->account_shown         ? ZP_TYPING_PASSWORD_SHOWN
                                               : ZP_TYPING_PASSWORD;
        d->field = s->ask == ASK_ACCOUNT_NAME ? s->ask_name : s->account_typed;
        d->message = s->ask_error;
        button(kAskYes, s->ask == ASK_ACCOUNT_NAME ? "launcher.achievements.next" : "launcher.achievements.sign_in");
        if (s->ask == ASK_ACCOUNT_PASSWORD)
            button(kAskShow, s->account_shown ? "launcher.achievements.hide" : "launcher.achievements.show");
        button(kAskNo, "input.profile.cancel");
        return;
    case ASK_ACCOUNT_WAIT:
        d->title = ui_text("launcher.achievements.sign_in");
        d->text = ui_text("launcher.achievements.signing_in");
        button(kAskNo, "input.profile.cancel");
        return;
    default:
        d->title = ui_text("launcher.achievements.sign_out");
        d->text = ui_format("launcher.achievements.sign_out_text", {zcfg_get_string(account_option(s))});
        button(kAskNo, "input.profile.cancel");
        button(kAskYes, "launcher.achievements.sign_out");
        return;
    }
}

void account_answer(LauncherSettings *s, int choice, const std::string &text) {
    const int asked = s->ask;
    if (choice == kAskShow && asked == ASK_ACCOUNT_PASSWORD) {
        s->account_typed = text;
        s->account_shown = !s->account_shown;
        return;
    }
    if (choice == kAskYes && (asked == ASK_ACCOUNT_NAME || asked == ASK_ACCOUNT_PASSWORD) && text.empty()) {
        wipe_secret(s->account_typed);
        return;
    }
    /* The password is forgotten whatever the answer. */
    wipe_secret(s->account_typed);
    s->account_shown = false;
    if (choice != kAskYes) {
        if (asked == ASK_ACCOUNT_WAIT)
            account_cancel();
        ask(s, ASK_NOTHING);
        s->account_user.clear();
        return;
    }
    switch (asked) {
    case ASK_ACCOUNT_NAME:
        s->account_user = text;
        ask(s, ASK_ACCOUNT_PASSWORD);
        return;
    case ASK_ACCOUNT_PASSWORD:
        account_sign_in(account_option(s), s->account_user, text, zlog_channel("achievements"));
        ask(s, ASK_ACCOUNT_WAIT);
        return;
    case ASK_ACCOUNT_OUT:
        account_sign_out(account_option(s), zlog_channel("achievements"));
        ask(s, ASK_NOTHING);
        launcher_settings_reload(s);
        return;
    default: return;
    }
}

/* The answer of the server to a sign-in, when it is in. */
void account_update(LauncherSettings *s) {
    if (s->account_checking) {
        const int state = account_turn();
        if (state == ACCOUNT_WORKING)
            return;
        s->account_checking = false;
        if (state == ACCOUNT_EXPIRED) {
            ZcfgOption *user_opt = account_option(s);
            const std::string saved_user = user_opt ? zcfg_get_string(user_opt) : "";
            /* Clear the stale user name and cached lists now so cancelling leaves the signed-out state clean. */
            account_sign_out(user_opt, zlog_channel("achievements"));
            if (s->shown_category)
                launcher_settings_reload(s);
            if (s->ask == ASK_NOTHING) {
                ask(s, ASK_ACCOUNT_NAME, saved_user);
                s->ask_error = ui_text("launcher.achievements.expired");
            }
        }
        return;
    }
    if (s->ask != ASK_ACCOUNT_WAIT)
        return;
    const int state = account_turn();
    if (state == ACCOUNT_SIGNED_IN) {
        ask(s, ASK_NOTHING);
        s->account_user.clear();
        launcher_settings_reload(s);
    } else if (state == ACCOUNT_FAILED) {
        const std::string why = account_message();
        ask(s, ASK_ACCOUNT_NAME, s->account_user);
        s->ask_error = why;
    }
}

void profiles_dialog(LauncherSettings *s, HomeDialog *d) {
    InputRuntime *rt = s->rows.input;
    const std::string edited = input_scheme_edited(rt), label = input_scheme_label(rt, edited);
    const auto button = [d](int id, const char *key) { d->buttons.push_back({id, ui_text(key)}); };
    const char *yes = "input.profile.ok";
    switch (s->ask) {
    case ASK_PROFILES:
        d->title = label;
        button(ASK_NEW, "input.profile.new");
        button(ASK_COPY, "input.profile.copy");
        if (edited == INPUT_SCHEME_DEFAULT) {
            button(ASK_RESTORE, "launcher.controls.restore");
        } else {
            button(ASK_RENAME, "input.profile.rename");
            button(ASK_DELETE, "input.profile.delete");
        }
        button(kAskNo, "launcher.setup.close");
        return;
    case ASK_NEW:
    case ASK_COPY:
    case ASK_RENAME:
        d->title = ui_text(s->ask == ASK_NEW    ? "launcher.controls.new"
                           : s->ask == ASK_COPY ? "launcher.controls.copy"
                                                : "launcher.controls.rename");
        d->has_field = true;
        d->field = s->ask_name;
        d->message = s->ask_error;
        button(kAskYes, yes);
        button(kAskNo, "input.profile.cancel");
        return;
    case ASK_DELETE:
        d->title = ui_text("launcher.controls.delete");
        d->text = ui_format("launcher.controls.delete_text", {label});
        yes = "input.profile.delete";
        break;
    case ASK_RESTORE:
        d->title = label;
        d->text = ui_format("launcher.controls.restore_text", {label});
        yes = "launcher.controls.restore";
        break;
    case ASK_DEVICE: {
        const bool model = s->rows.device != ZI_PROFILE_KEYBOARD && s->rows.device != ZI_PROFILE_GAMEPAD;
        d->title = ui_text(model ? "input.use_gamepad_profile" : "launcher.controls.default_device");
        d->text = ui_format(model ? "launcher.controls.default_model_text" : "launcher.controls.default_device_text",
                            {input_profile_label(rt, s->rows.device), label});
        yes = "launcher.controls.restore";
        break;
    }
    default:
        d->title = ui_text("input.program.reset_all");
        d->text = ui_text("launcher.controls.default_program_text");
        yes = "launcher.controls.restore";
        break;
    }
    /* Cancel first: the focus starts on it. */
    button(kAskNo, "input.profile.cancel");
    button(kAskYes, yes);
}

void profiles_answer(LauncherSettings *s, int choice, const std::string &text) {
    InputRuntime *rt = s->rows.input;
    const std::string edited = input_scheme_edited(rt);
    const int asked = s->ask;
    if (asked == ASK_PROFILES && choice > ASK_PROFILES && choice <= ASK_RESTORE) {
        const std::string label = input_scheme_label(rt, edited);
        ask(s, choice,
            choice == ASK_NEW    ? free_name(rt)
            : choice == ASK_COPY ? ui_format("input.profile.copy_of", {label})
                                 : label);
        return;
    }
    if (choice != kAskYes) {
        /* Back from a step goes to what it was chosen from. */
        ask(s, asked > ASK_PROFILES && asked <= ASK_RESTORE ? ASK_PROFILES : ASK_NOTHING);
        return;
    }
    int result = Z_OK;
    std::string made;
    switch (asked) {
    case ASK_NEW: result = input_scheme_create(rt, text, "", &made); break;
    case ASK_COPY: result = input_scheme_create(rt, text, edited, &made); break;
    case ASK_RENAME: result = input_scheme_rename(rt, edited, text); break;
    case ASK_DELETE:
        input_scheme_delete(rt, edited);
        input_scheme_edit(rt, "");
        break;
    case ASK_RESTORE: input_scheme_restore_default(rt); break;
    case ASK_DEVICE: input_reset_profile(rt, s->rows.device); break;
    case ASK_PROGRAM: input_program_reset_all(rt); break;
    default: break;
    }
    if (result != Z_OK) {
        s->ask_error = ui_text(result == Z_ERROR_BUSY ? "input.profile.error.taken" : "input.profile.error.invalid");
        return;
    }
    if (!made.empty())
        input_scheme_edit(rt, made); /* a new profile is the one to edit */
    ask(s, ASK_NOTHING);
    launcher_settings_reload(s);
}

} // namespace

LauncherSettings *launcher_settings_create(Rml::ElementDocument *document, const SettingsRows &rows) {
    LauncherSettings *s = new LauncherSettings;
    s->document = document;
    s->rows = rows;
    s->tabs = document->GetElementById("categories");
    s->list.document = document;
    s->list.rows = document->GetElementById("rows");
    s->list.box = document->GetElementById("rows-box");
    s->pane = document->GetElementById("pane");
    for (int i = 0; settings_rows_category(i); i++)
        launcher_add_tab(document, s->tabs);
    return s;
}

void launcher_settings_destroy(LauncherSettings *s) {
    if (s) {
        wipe_secret(s->account_typed);
        if (s->rows.input)
            input_capture_cancel(s->rows.input);
    }
    /* A request still running must not outlive the settings it answers to. */
    account_cancel();
    achievement_lists_cancel();
    delete s;
}

int launcher_settings_category(const LauncherSettings *s) {
    return s->page.category;
}

void launcher_settings_show(LauncherSettings *s, int category) {
    if (!settings_rows_category_present(s->rows, category))
        return;
    save_category_place(s);
    /* Each entering of the screen, and each return to its list, fetches anew; between two episodes' lists nothing is fetched again. */
    const bool between_lists = s->shown_category && settings_rows_achievement_list(s->page.category) &&
                               settings_rows_achievement_list(category);
    s->page = SettingsPage();
    s->page.category = category;
    s->before.clear();
    if (settings_rows_achievement_list(category) && !s->rows.in_game && !between_lists)
        s->lists_wanted = true;
    s->shown_category = true;
    if (category < settings_rows_achievements())
        s->memory.last_category = category;
    /* The settings and the Achievements screen each show their own tabs. */
    const bool achievements = category >= settings_rows_achievements();
    /* The list's boxes take the whole width, with nothing beside them. */
    s->list.box->GetParentNode()->SetClass("is-boxes", settings_rows_achievement_list(category));
    for (int i = 0; i < s->tabs->GetNumChildren(); i++) {
        s->tabs->GetChild(i)->SetClass("is-current", i == category);
        s->tabs->GetChild(i)->SetClass("is-other", (i >= settings_rows_achievements()) != achievements ||
                                                  !settings_rows_category_present(s->rows, i));
    }
    const auto it = s->memory.categories.find(category);
    if (it != s->memory.categories.end()) {
        show_page(s, it->second.focus, it->second.scroll);
        if (it->second.has_row) {
            for (size_t i = 0; i < s->shown.size(); i++) {
                if (s->shown[i].enabled && same_row(s->shown[i].row, it->second.row)) {
                    set_focus(s, static_cast<int>(i));
                    break;
                }
            }
        }
        if (s->focus >= 0)
            launcher_list_reveal(s->list, s->shown[static_cast<size_t>(s->focus)].element);
        launcher_list_mark_edges(s->list);
    } else {
        show_page(s, 0, 0.0f);
    }
}

void launcher_settings_hide(LauncherSettings *s) {
    if (!s)
        return;
    save_category_place(s);
    s->shown_category = false;
    /* Nothing pumps a fetch once the screen is left, and the next entering fetches anew. */
    if (s->rows.lists_fetching || s->lists_wanted) {
        achievement_lists_cancel();
        s->rows.lists_fetching = false;
        s->lists_wanted = false;
    }
}

int launcher_settings_last_category(const LauncherSettings *s) {
    if (!s)
        return 0;
    return settings_rows_category(s->memory.last_category) ? s->memory.last_category : 0;
}

SettingsMemory launcher_settings_memory(const LauncherSettings *s) {
    return s ? s->memory : SettingsMemory{};
}

void launcher_settings_set_memory(LauncherSettings *s, const SettingsMemory &memory) {
    if (s)
        s->memory = memory;}

void launcher_settings_open(LauncherSettings *s, const SettingsPage &page) {
    Place place;
    place.page = s->page;
    place.focus = s->focus;
    place.scroll = s->list.rows->GetScrollTop();
    if (s->focus >= 0 && s->focus < static_cast<int>(s->shown.size())) {
        place.has_row = true;
        place.row = s->shown[static_cast<size_t>(s->focus)].row;
    }
    s->before.push_back(place);
    const int category = s->page.category;
    s->page = page;
    s->page.category = category;
    show_page(s, 0, 0.0f);
}

bool launcher_settings_back(LauncherSettings *s) {
    if (s->before.empty())
        return false;
    const Place place = s->before.back();
    s->before.pop_back();
    s->page = place.page;
    show_page(s, place.focus, place.scroll);
    return true;
}

bool launcher_settings_on_page(const LauncherSettings *s) {
    return !s->before.empty();
}

void launcher_settings_reload(LauncherSettings *s) {
    const int focus = s->focus;
    const SettingsRow row = focus >= 0 ? s->shown[static_cast<size_t>(focus)].row : SettingsRow();
    show_page(s, focus, s->list.rows->GetScrollTop());
    /* The same row, where there are more or fewer before it now. */
    for (size_t i = 0; focus >= 0 && i < s->shown.size(); i++) {
        if (s->shown[i].enabled && same_row(s->shown[i].row, row)) {
            set_focus(s, static_cast<int>(i));
            launcher_list_reveal(s->list, s->shown[i].element);
            break;
        }
    }
    launcher_list_mark_edges(s->list);
}

void launcher_settings_returned(LauncherSettings *s) {
    if (s->page.kind == SETTINGS_PAGE_SAVES)
        launcher_settings_reload(s);
}

/* Whether a gamepad other than the one drawn on the phone's screen is there, to take a new button from. */
static bool real_gamepad() {
    ZiDeviceInfo pads[16];
    const int count = std::min(zi_gamepad_list(pads, 16), 16);
    for (int i = 0; i < count; i++)
        if (!launcher_touch_pad(pads[i].device))
            return true;
    return false;
}

std::string launcher_settings_select_text(const LauncherSettings *s) {
    if (s->left)
        return ui_text("launcher.home.select");
    if (s->focus < 0)
        return "";
    const SettingsRow &row = s->shown[static_cast<size_t>(s->focus)].row;
    if (row.kind == SETTINGS_ROW_ACHIEVEMENT)
        return ""; /* there is nothing to choose */
    if (row.kind == SETTINGS_ROW_BIND && launcher_touch(s->document) && real_gamepad())
        return ui_text("launcher.controls.change");
    const int link = row.link;
    return ui_text(link == SETTINGS_LINK_EXPORT     ? "launcher.saves.export"
                   : link == SETTINGS_LINK_LICENSES ? "launcher.setup.data_folder"
                                                    : "launcher.home.select");
}

std::string launcher_settings_reset_text(const LauncherSettings *s) {
    if (s->left || s->focus < 0)
        return "";
    const SettingsRow &row = s->shown[static_cast<size_t>(s->focus)].row;
    if (s->page.kind == SETTINGS_PAGE_SOURCES) {
        return row.setting == SETTINGS_CONTROL_MODE ? ui_text("launcher.mods.remove") : "";
    }
    if (row.kind == SETTINGS_ROW_ACHIEVEMENT)
        return ""; /* its box holds it */
    if (row.kind == SETTINGS_ROW_PATH)
        return !zcfg_get_string(row.option)[0]       ? ""
               : row.link == SETTINGS_LINK_FONT ? ui_text("launcher.options.default")
                                                : ui_text("launcher.controls.clear");
    if (row.kind == SETTINGS_ROW_LINK || row.link != SETTINGS_LINK_NONE)
        return "";
    const bool defaults = s->page.kind != SETTINGS_PAGE_SAVES && s->page.kind != SETTINGS_PAGE_LICENSES;
    return defaults ? ui_text("launcher.options.default") : "";
}

std::string launcher_settings_clear_text(LauncherSettings *s) {
    if (s->focus < 0 || s->left || s->page.kind == SETTINGS_PAGE_SOURCES)
        return "";
    return settings_row_can_clear(&s->rows, s->shown[static_cast<size_t>(s->focus)].row)
               ? ui_text("launcher.controls.clear")
               : "";
}

void launcher_settings_move(LauncherSettings *s, HomeMove move, int size) {
    launcher_settings_keep_focus(s);
    switch (move) {
    case MOVE_UP: focus_step(s, -1); break;
    case MOVE_DOWN: focus_step(s, 1); break;
    case MOVE_PAGE_UP: focus_page(s, -1); break;
    case MOVE_PAGE_DOWN: focus_page(s, 1); break;
    case MOVE_LEFT: step_value(s, -size); break;
    case MOVE_RIGHT: step_value(s, size); break;
    case MOVE_SELECT: choose(s); break;
    case MOVE_RESET: reset_row(s); break;
    case MOVE_CLEAR: clear_row(s, SETTINGS_CLEAR_ALL); break;
    case MOVE_PREV:
    case MOVE_NEXT: {
        int count = 0;
        while (settings_rows_category(count))
            count++;
        /* The Settings tabs and the Achievements tabs wrap on their own, past the ones not there. */
        const int split = settings_rows_achievements();
        const bool achievements = s->page.category >= split;
        const int first = achievements ? split : 0, size = achievements ? count - split : split;
        for (int step = 1; step < size; step++) {
            const int offset = (s->page.category - first + (move == MOVE_PREV ? size - step : step)) % size;
            if (settings_rows_category_present(s->rows, first + offset)) {
                launcher_settings_show(s, first + offset);
                break;
            }
        }
        break;
    }
    default: break;
    }
}

int launcher_settings_row(const LauncherSettings *s) {
    return s->focus;
}

bool launcher_settings_long(const LauncherSettings *s) {
    return s->focus >= 0 && settings_row_long(s->shown[static_cast<size_t>(s->focus)].row);
}

bool launcher_settings_at_end(const LauncherSettings *s) {
    for (size_t i = static_cast<size_t>(s->focus + 1); i < s->shown.size(); i++)
        if (s->shown[i].enabled)
            return false;
    return true;
}

void launcher_settings_leave(LauncherSettings *s, bool left) {
    s->left = left;
    write_pane(s);
}

void launcher_settings_to_end(LauncherSettings *s) {
    s->left = false;
    s->focus = static_cast<int>(s->shown.size());
    focus_step(s, -1);
    if (s->focus == static_cast<int>(s->shown.size()))
        s->focus = -1;
}

bool launcher_settings_live(LauncherSettings *s, std::string *name, std::string *value) {
    if (!s->live || s->focus < 0)
        return false;
    const SettingsRow &row = s->shown[static_cast<size_t>(s->focus)].row;
    if (name)
        *name = settings_row_name(row);
    if (value)
        *value = settings_row_value(&s->rows, row);
    return true;
}

bool launcher_settings_can_step(LauncherSettings *s, int direction) {
    return s->focus >= 0 && settings_row_can_step(&s->rows, s->shown[static_cast<size_t>(s->focus)].row, direction);
}

void launcher_settings_end_live(LauncherSettings *s) {
    s->live = false;
}

HomeMove launcher_settings_pointer(LauncherSettings *s, Rml::Event &event) {
    Rml::Element *target = event.GetTargetElement();
    if (event == Rml::EventId::Click) {
        if (Rml::Element *prompt = launcher_with_class(target, "prompt-action")) {
            if (prompt->GetId() == "prompt-clear-box") {
                clear_row(s, SETTINGS_CLEAR_ALL);
                return MOVE_NONE;
            }
            if (prompt->GetId() == "prompt-reset-box") {
                reset_row(s);
                return MOVE_NONE;
            }
        }
    }
    if (Rml::Element *tab = launcher_with_class(target, "category")) {
        for (int i = 0; event == Rml::EventId::Click && i < s->tabs->GetNumChildren(); i++)
            if (s->tabs->GetChild(i) == tab)
                launcher_settings_show(s, i);
        return MOVE_NONE;
    }
    Rml::Element *element = launcher_with_class(target, "row");
    int index = -1;
    for (size_t i = 0; element && i < s->shown.size(); i++)
        if (s->shown[i].element == element && s->shown[i].enabled)
            index = static_cast<int>(i);
    if (index < 0)
        return MOVE_NONE;
    /* Only a pointer that really moves takes the focus: a list that scrolls under it does not. */
    if (event == Rml::EventId::Mousemove || event == Rml::EventId::Mousedown) {
        if (index != s->focus)
            set_focus(s, index);
        if (event != Rml::EventId::Mousedown || launcher_with_class(target, "path-clear"))
            return MOVE_NONE;
        const int button = event.GetParameter("button", 0);
        if (button == 1) {
            const Shown &shown = s->shown[static_cast<size_t>(index)];
            if (shown.row.kind == SETTINGS_ROW_BIND) {
                const int scope = is_inside(target, shown.value) ? SETTINGS_CLEAR_KEYBOARD
                                  : is_inside(target, shown.pad) ? SETTINGS_CLEAR_GAMEPAD
                                                                 : SETTINGS_CLEAR_ALL;
                clear_row(s, scope);
            } else if ((shown.row.kind == SETTINGS_ROW_ITEM && shown.row.page == SETTINGS_PAGE_SOURCES) ||
                       (s->page.kind == SETTINGS_PAGE_SOURCES && shown.row.setting == SETTINGS_CONTROL_MODE)) {
                clear_row(s, SETTINGS_CLEAR_ALL);
            }
            return MOVE_NONE;
        }
        if (Rml::Element *arrow = launcher_with_class(target, "arrow")) {
            if (button == 0)
                return arrow->IsClassSet("arrow-left") ? MOVE_LEFT : MOVE_RIGHT;
        } else if (button == 0 && activates(s, s->shown[static_cast<size_t>(index)].row)) {
            press(s, index, zp_time_ns() + kRowPressNs);
        }
    } else if (event == Rml::EventId::Click) {
        set_focus(s, index);
        if (launcher_with_class(target, "path-clear"))
            reset_row(s);
        else if (!launcher_with_class(target, "arrow") &&
                 !(s->shown[static_cast<size_t>(index)].row.kind == SETTINGS_ROW_BIND && launcher_touch(s->document)))
            choose(s); /* by touch, a control's row only takes the focus: Clear, Default and Change are buttons */
    }
    return MOVE_NONE;
}

void launcher_settings_keep_focus(LauncherSettings *s) {
    if (s->focus >= 0) {
        Rml::Element *row = s->shown[static_cast<size_t>(s->focus)].element;
        if (!row->IsPseudoClassSet("focus"))
            row->Focus();
    } else if (Rml::Context *ctx = s->document->GetContext()) {
        if (Rml::Element *focused = ctx->GetFocusElement())
            focused->Blur();
    }
}

void launcher_settings_refresh(LauncherSettings *s) {
    /* The widths follow from the size of the letters, which is known after a layout. */
    s->document->UpdateDocument();
    write_rows(s, true);
    if (s->focus >= 0)
        launcher_list_reveal(s->list, s->shown[static_cast<size_t>(s->focus)].element);
    launcher_list_mark_edges(s->list);
}

/* The achievement lists, fetched while the Achievements screen wants them. */
static void lists_update(LauncherSettings *s) {
    bool changed = false;
    if (s->lists_wanted && !s->account_checking && s->ask == ASK_NOTHING) {
        s->lists_wanted = false;
        s->rows.lists_fetching = achievement_lists_fetch(zlog_channel("achievements"));
        changed = s->rows.lists_fetching;
    }
    if (achievement_lists_turn())
        changed = true;
    if (s->rows.lists_fetching && !achievement_lists_busy()) {
        s->rows.lists_fetching = false;
        changed = true;
    }
    if (changed && settings_rows_achievement_list(s->page.category))
        launcher_settings_reload(s);
}

void launcher_settings_update(LauncherSettings *s, uint64_t now_ns) {
    account_update(s);
    lists_update(s);
    if (s->listening >= 0 && input_capture_update(s->rows.input, now_ns) != ZI_CAPTURE_WAITING) {
        listen(s, -1);
        if (s->page.kind == SETTINGS_PAGE_SOURCES)
            launcher_settings_reload(s);
    }
    if (s->pressed >= 0 && now_ns >= s->pressed_until)
        press(s, -1, 0);
    if (s->stale || now_ns - s->read_ns >= kReadAgainNs) {
        s->stale = false;
        s->read_ns = now_ns;
        if (s->page.kind == SETTINGS_PAGE_CONTROLS && s->listening < 0) {
            std::vector<std::string> gamepads = settings_gamepads(&s->rows);
            if (gamepads != s->gamepads) {
                s->gamepads.swap(gamepads);
                launcher_settings_reload(s);
            }
        }
        write_rows(s, false);
    }
    launcher_list_mark_edges(s->list);
}

bool launcher_settings_moving(const LauncherSettings *s) {
    if (s->ask == ASK_ACCOUNT_WAIT || s->account_checking)
        return true; /* the answer arrives in a later frame */
    if (!s->shown_category)
        return false;
    return s->lists_wanted || s->rows.lists_fetching || s->stale || s->pressed >= 0 || s->listening >= 0 ||
           launcher_list_scrolled(s->list);
}

bool launcher_settings_capturing(const LauncherSettings *s) {
    return s->listening >= 0;
}

/* At the launcher's start: the kept sign-in is checked, when achievements are on. */
void launcher_settings_check_account(LauncherSettings *s) {
    const ZcfgOption *enabled = zcfg_find(s->rows.registry, "achievements.enabled");
    if (!enabled || !zcfg_get_bool(enabled))
        return;
    account_check(account_option(s), zlog_channel("achievements"));
    s->account_checking = true;
}

bool launcher_settings_account_asks(LauncherSettings *s) {
    account_update(s);
    return is_account_ask(s->ask) || s->account_checking;
}

bool launcher_settings_account_dialog(const LauncherSettings *s) {
    return is_account_ask(s->ask);
}

bool launcher_settings_question(LauncherSettings *s, HomeDialog *dialog) {
    if (is_account_ask(s->ask)) {
        account_dialog(s, dialog);
        return true;
    }
    if (s->ask != ASK_NOTHING) {
        profiles_dialog(s, dialog);
        return true;
    }
    InputPending pending;
    if (!s->rows.input || !input_pending(s->rows.input, &pending))
        return false;
    InputOwner target;
    target.program = pending.program;
    target.id = pending.id;
    target.control = pending.control;
    std::string others;
    for (const InputOwner &owner : pending.others)
        others += (others.empty() ? "" : ", ") + owner_name(owner);
    const int family =
        input_profile_family(s->rows.input, pending.program ? std::string(ZI_PROFILE_GAMEPAD) : pending.id);
    dialog->title = owner_name(target);
    dialog->text = ui_format("input.conflict.question",
                             {settings_source_text(pending.source, family), others, owner_name(target)});
    dialog->buttons = {{INPUT_SWAP + 1, ui_text("input.conflict.swap")},
                       {INPUT_KEEP_BOTH + 1, ui_text("input.conflict.both")},
                       {INPUT_CANCEL + 1, ui_text("input.conflict.cancel")}};
    return true;
}

void launcher_settings_answer(LauncherSettings *s, int choice, const std::string &text) {
    if (is_account_ask(s->ask)) {
        account_answer(s, choice, text);
        return;
    }
    if (s->ask != ASK_NOTHING) {
        profiles_answer(s, choice, text);
        return;
    }
    input_resolve(s->rows.input, choice == HOME_DIALOG_BACK ? INPUT_CANCEL : choice - 1);
    s->stale = true;
    if (s->page.kind == SETTINGS_PAGE_SOURCES)
        launcher_settings_reload(s);
}

int launcher_settings_take_link(LauncherSettings *s, SettingsRow *row) {
    const int link = s->link;
    if (link != SETTINGS_LINK_NONE)
        *row = s->link_row;
    s->link = SETTINGS_LINK_NONE;
    return link;
}
