#include "launcher_mods.h"

#include "launcher_list.h"
#include "ui_strings.h"

#include <RmlUi/Core.h>

#include <algorithm>

namespace {

/* The conflicts are shown a few at a time, and Left and Right turn the pages. */
const int kConflictsPage = 3;

struct Shown {
    ModsRow row;
    Rml::Element *element = nullptr;
};

} // namespace

struct LauncherMods {
    ModsSource source;
    LauncherList list;
    Rml::Element *tabs = nullptr, *pane = nullptr, *folder = nullptr, *note = nullptr, *remove = nullptr, *move = nullptr;
    std::vector<Shown> shown;
    int game = 0;
    int focus = -1; /* the index in shown, or its size for the folder's button */
    bool held = false; /* the focused mod is being moved */
    int page = 0;      /* of the conflicts */
    Rml::Element *pressed = nullptr;
    uint64_t pressed_until = 0;
    ModsRequest request = MODS_REQUEST_NONE;
    ModsRow request_row;
    std::string pane_text;
};

namespace {

int count(const LauncherMods *m) {
    return static_cast<int>(m->shown.size());
}

/* The focused row, null for the folder's button. */
const ModsRow *focused(const LauncherMods *m) {
    return m->focus >= 0 && m->focus < count(m) ? &m->shown[static_cast<size_t>(m->focus)].row : nullptr;
}

Rml::Element *focus_element(const LauncherMods *m) {
    return focused(m) ? m->shown[static_cast<size_t>(m->focus)].element : m->folder;
}

int pages(const ModsRow &row) {
    return (static_cast<int>(row.about.size()) + kConflictsPage - 1) / kConflictsPage;
}

bool id_enabled(const LauncherMods *m, const std::string &id) {
    for (const Shown &s : m->shown)
        if (s.row.kind == MODS_ROW_MOD && s.row.on && s.row.id == id)
            return true;
    return false;
}

/* Whether a row has a value between arrows. */
bool has_value(const LauncherMods *m, const ModsRow &row) {
    return (row.kind == MODS_ROW_MOD &&
            (row.on || (row.problem.empty() && !row.id.empty() && !id_enabled(m, row.id)))) ||
           (row.kind == MODS_ROW_CONFLICTS && pages(row) > 1);
}

void write(Rml::Element *element, const std::string &rml) {
    if (element->GetInnerRML() != rml)
        element->SetInnerRML(rml);
}

void write_row(LauncherMods *m, size_t index) {
    const ModsRow &row = m->shown[index].row;
    Rml::Element *element = m->shown[index].element;
    if (!mods_row_chosen(row)) {
        write(element, launcher_encode(row.kind == MODS_ROW_HEAD ? launcher_accents_up(row.name) : row.name));
        return;
    }
    std::string name = launcher_encode(row.name);
    if (!row.problem.empty())
        name += "<span class=\"mod-meta is-problem\">" + launcher_encode(ui_text("launcher.mods.unusable")) + "</span>";
    else if (!row.meta.empty())
        name += "<span class=\"mod-meta\">" + launcher_encode(row.meta) + "</span>";
    write(element->GetChild(2), name);
    element->SetClass("add", row.kind == MODS_ROW_ADD);
    element->SetClass("is-off", row.kind == MODS_ROW_MOD && !row.on);
    element->SetClass("is-held", m->held && static_cast<int>(index) == m->focus);
    element->SetClass("no-value", !has_value(m, row));
    const bool conflicts = row.kind == MODS_ROW_CONFLICTS;
    launcher_mark_arrows(element->GetChild(3), conflicts ? m->page > 0 : row.on,
                         conflicts ? m->page + 1 < pages(row) : !row.on);
    write(element->GetChild(3)->GetChild(1),
          row.kind == MODS_ROW_CONFLICTS ? std::to_string(m->page + 1) + " / " + std::to_string(pages(row))
                                         : launcher_encode(ui_text(row.on ? "launcher.options.on" : "launcher.options.off")));
}

/* The text beside the list: what the focused mod says about itself and why it cannot be used, or the
 * conflicts. */
void write_pane(LauncherMods *m) {
    const ModsRow *row = focused(m);
    std::string text;
    const auto part = [&text](const char *name, const std::string &words) {
        text += std::string("<div class=\"") + name + "\">" + launcher_encode(words) + "</div>";
    };
    if (!row && m->focus == count(m)) {
        part("pane-title", ui_text("launcher.mods.open"));
        part("pane-text", ui_text("launcher.mods.open_folder_help"));
    } else if (row && row->kind == MODS_ROW_ADD) {
        part("pane-title", row->name);
        part("pane-text", ui_text("launcher.mods.add_text"));
    } else if (row && (!row->about.empty() || !row->problem.empty() || (row->kind == MODS_ROW_MOD && row->on))) {
        part("pane-title", row->name);
        if (!row->problem.empty())
            part("pane-text is-problem", row->problem);
        if (row->kind == MODS_ROW_CONFLICTS) {
            part("pane-text", ui_text("launcher.mods.conflicts_help"));
            const size_t first = static_cast<size_t>(m->page * kConflictsPage);
            for (size_t i = first; i < row->about.size() && i < first + static_cast<size_t>(kConflictsPage); i++)
                part("pane-line", row->about[i]);
        } else {
            for (const std::string &about : row->about)
                part("pane-text", about);
            if (!row->id.empty())
                part("pane-line", ui_format("launcher.mods.id", {row->id}));
            if (row->kind == MODS_ROW_MOD && row->on)
                part("pane-line", ui_text("launcher.mods.active_help"));
        }
    }
    m->remove->SetClass("is-shown", row && row->kind == MODS_ROW_MOD && !row->path.empty());
    m->move->SetClass("is-shown", row && row->kind == MODS_ROW_MOD && row->on);
    if (text == m->pane_text)
        return;
    m->pane_text = text;
    m->pane->SetInnerRML(text);
    m->pane->SetScrollTop(0.0f);
    m->pane->SetClass("is-shown", !text.empty());
}

void set_focus(LauncherMods *m, int index, bool reveal) {
    const int before = m->focus;
    m->focus = index;
    if (before >= 0 && before < count(m) && before != index)
        write_row(m, static_cast<size_t>(before));
    if (focused(m))
        write_row(m, static_cast<size_t>(index));
    focus_element(m)->Focus();
    write_pane(m);
    if (reveal && focused(m))
        launcher_list_reveal(m->list, focus_element(m));
}

/* Past the last row comes the folder's button. */
void focus_step(LauncherMods *m, int step) {
    for (int i = m->focus + step; i >= 0 && i <= count(m); i += step) {
        if (i == count(m) || mods_row_chosen(m->shown[static_cast<size_t>(i)].row)) {
            set_focus(m, i, true);
            return;
        }
    }
    /* At the first row: the heading above it comes into sight. */
    if (step < 0)
        m->list.rows->SetScrollTop(0.0f);
}

void press(LauncherMods *m, Rml::Element *element) {
    if (m->pressed)
        m->pressed->SetClass("is-pressed", false);
    m->pressed = element;
    m->pressed_until = zp_time_ns() + kRowPressNs;
    if (element)
        element->SetClass("is-pressed", true);
}

/* Takes the rows from the source. Elements are made anew only when the kinds of the rows changed, so that
 * the plate goes from one row to the next when a mod is moved. */
void read_rows(LauncherMods *m) {
    const std::vector<ModsRow> rows = m->source.rows(m->game, !m->held);
    bool same = rows.size() == m->shown.size();
    for (size_t i = 0; same && i < rows.size(); i++)
        same = rows[i].kind == m->shown[i].row.kind;
    if (!same) {
        press(m, nullptr);
        m->shown.clear();
        while (m->list.rows->GetNumChildren() > 0)
            m->list.rows->RemoveChild(m->list.rows->GetChild(0));
    }
    for (size_t i = 0; i < rows.size(); i++) {
        if (same) {
            m->shown[i].row = rows[i];
            continue;
        }
        Rml::ElementPtr made = m->list.document->CreateElement("div");
        made->SetClassNames(mods_row_chosen(rows[i]) ? "row" : rows[i].kind == MODS_ROW_HEAD ? "rows-head" : "about");
        if (mods_row_chosen(rows[i]))
            made->SetInnerRML(LAUNCHER_ROW_START LAUNCHER_ROW_VALUE "<div class=\"held\"/>");
        m->shown.push_back({rows[i], m->list.rows->AppendChild(std::move(made))});
    }
    for (const ModsRow &row : rows)
        if (row.kind == MODS_ROW_CONFLICTS)
            m->page = std::clamp(m->page, 0, pages(row) - 1);
    for (size_t i = 0; i < rows.size(); i++)
        write_row(m, i);
    if (!same)
        m->list.document->UpdateDocument(); /* laid out before the focus, so that the plate fades in */
}

/* The index of a mod's row, or -1. */
int find_mod(const LauncherMods *m, const std::string &id, const std::string &path) {
    int found = -1;
    for (int i = 0; i < count(m); i++) {
        const ModsRow &row = m->shown[static_cast<size_t>(i)].row;
        if (row.kind != MODS_ROW_MOD || row.id != id)
            continue;
        if (row.path == path)
            return i;
        if (found < 0)
            found = i;
    }
    return found;
}

/* Reads the rows again and leaves the focus on the same mod, or near its place when it is gone. */
void read_again(LauncherMods *m) {
    const bool folder = m->focus == count(m);
    const ModsRow before = focused(m) ? *focused(m) : ModsRow();
    int index = m->focus;
    read_rows(m);
    if (folder) {
        index = count(m);
    } else if (before.kind == MODS_ROW_MOD) {
        const int found = find_mod(m, before.id, before.path);
        index = found >= 0 ? found : index;
    } else {
        for (int i = 0; i < count(m); i++)
            if (m->shown[static_cast<size_t>(i)].row.kind == before.kind)
                index = i;
    }
    index = std::clamp(index, 0, count(m));
    while (index < count(m) && !mods_row_chosen(m->shown[static_cast<size_t>(index)].row))
        index++;
    set_focus(m, index, true);
}

void drop(LauncherMods *m) {
    if (!m->held)
        return;
    m->held = false;
    read_again(m); /* with the conflicts of the new order */
}

void move_held(LauncherMods *m, int step) {
    const ModsRow *row = focused(m);
    if (!row || !m->source.move(m->game, row->order, step))
        return;
    read_again(m);
    launcher_mods_changed(m);
}

void step_value(LauncherMods *m, int step) {
    const ModsRow *row = focused(m);
    if (!row || !has_value(m, *row))
        return;
    if (row->kind == MODS_ROW_CONFLICTS) {
        m->page = std::clamp(m->page + step, 0, pages(*row) - 1);
        write_row(m, static_cast<size_t>(m->focus));
        write_pane(m);
    } else if (row->on != (step > 0)) {
        if (!m->source.enable(m->game, row->id, step > 0))
            return;
        read_again(m);
        launcher_mods_changed(m);
    }
}

/* Whether choosing what has the focus does something. Turning a mod on or off never dips its row. */
bool activates(const LauncherMods *m) {
    const ModsRow *row = focused(m);
    return m->held || !row || row->kind == MODS_ROW_ADD || (row->kind == MODS_ROW_MOD && row->on);
}

void choose(LauncherMods *m) {
    if (!activates(m))
        return;
    press(m, focus_element(m));
    const ModsRow *row = focused(m);
    if (m->held) {
        drop(m);
    } else if (!row) {
        m->request = MODS_REQUEST_OPEN;
    } else if (row->kind == MODS_ROW_ADD) {
        m->request = MODS_REQUEST_ADD;
    } else if (row->kind == MODS_ROW_MOD && row->on) {
        m->held = true;
        write_row(m, static_cast<size_t>(m->focus));
    }
}

/* Shows a game's tab with the rows as they were last read. */
void show_game(LauncherMods *m, int game) {
    if (game < 0 || game >= m->tabs->GetNumChildren())
        return;
    m->game = game;
    m->held = false;
    m->page = 0;
    for (int i = 0; i < m->tabs->GetNumChildren(); i++)
        m->tabs->GetChild(i)->SetClass("is-current", i == game);
    read_rows(m);
    m->focus = -1;
    focus_step(m, 1);
    m->list.rows->SetScrollTop(0.0f);
    launcher_list_mark_edges(m->list);
}

} // namespace

LauncherMods *launcher_mods_create(Rml::ElementDocument *document, const ModsSource &source) {
    LauncherMods *m = new LauncherMods;
    m->source = source;
    m->list.document = document;
    m->list.box = document->GetElementById("mods-box");
    m->list.rows = document->GetElementById("mods-rows");
    m->tabs = document->GetElementById("mods-games");
    m->pane = document->GetElementById("mods-pane");
    m->folder = document->GetElementById("mods-folder");
    m->note = document->GetElementById("mods-note");
    m->remove = document->GetElementById("prompt-remove-box");
    m->move = document->GetElementById("prompt-move-box");
    for (const std::string &name : source.games) {
        launcher_add_tab(document, m->tabs);
        m->tabs->GetLastChild()->GetLastChild()->SetInnerRML(launcher_encode(name));
    }
    return m;
}

void launcher_mods_destroy(LauncherMods *m) {
    delete m;
}

void launcher_mods_show(LauncherMods *m, int game) {
    m->source.scan();
    m->note->SetClass("is-shown", false);
    show_game(m, std::clamp(game, 0, std::max(0, m->tabs->GetNumChildren() - 1)));
}

int launcher_mods_game(const LauncherMods *m) {
    return m->game;
}

bool launcher_mods_move(LauncherMods *m, HomeMove move) {
    launcher_mods_keep_focus(m);
    switch (move) {
    case MOVE_UP:
    case MOVE_DOWN:
        if (m->held)
            move_held(m, move == MOVE_UP ? -1 : 1);
        else
            focus_step(m, move == MOVE_UP ? -1 : 1);
        break;
    case MOVE_LEFT:
    case MOVE_RIGHT:
        if (!m->held)
            step_value(m, move == MOVE_LEFT ? -1 : 1);
        break;
    case MOVE_PREV:
    case MOVE_NEXT:
        if (!m->held)
            show_game(m, m->game + (move == MOVE_PREV ? -1 : 1));
        break;
    case MOVE_SELECT: choose(m); break;
    case MOVE_RESET:
        if (!m->held && focused(m) && focused(m)->kind == MODS_ROW_MOD && !focused(m)->path.empty()) {
            m->request = MODS_REQUEST_REMOVE;
            m->request_row = *focused(m);
        }
        break;
    case MOVE_BACK:
        if (!m->held)
            return false;
        drop(m);
        break;
    default: break;
    }
    return true;
}

void launcher_mods_pointer(LauncherMods *m, Rml::Event &event) {
    Rml::Element *target = event.GetTargetElement();
    const bool click = event == Rml::EventId::Click;
    if (Rml::Element *tab = launcher_with_class(target, "category")) {
        for (int i = 0; click && !m->held && i < m->tabs->GetNumChildren(); i++)
            if (m->tabs->GetChild(i) == tab && i != m->game)
                show_game(m, i);
        return;
    }
    if (click && !m->held && launcher_with_class(target, "prompt-remove")) {
        launcher_mods_move(m, MOVE_RESET);
        return;
    }
    int index = launcher_with_class(target, "bar-button") ? count(m) : -1;
    Rml::Element *element = launcher_with_class(target, "row");
    for (int i = 0; element && i < count(m); i++)
        if (m->shown[static_cast<size_t>(i)].element == element)
            index = i;
    if (m->held) {
        /* The mod in hand goes to the place of the enabled mod under the pointer; a click puts it down. */
        const ModsRow *over = index >= 0 && index < count(m) ? &m->shown[static_cast<size_t>(index)].row : nullptr;
        if (click) {
            drop(m);
        } else if (event == Rml::EventId::Mousemove && over && over->on && index != m->focus) {
            const ModsRow *held_row = focused(m);
            int order = held_row ? held_row->order : -1;
            const int target_order = over->order;
            const int step = target_order < order ? -1 : 1;
            bool moved = false;
            while (order >= 0 && order != target_order && m->source.move(m->game, order, step)) {
                order += step;
                moved = true;
            }
            if (moved) {
                read_again(m);
                launcher_mods_changed(m);
            }
        }
        return;
    }
    if (index < 0)
        return;
    /* Only a pointer that really moves takes the focus: a list that scrolls under it does not. */
    if (event == Rml::EventId::Mousemove || event == Rml::EventId::Mousedown) {
        if (index != m->focus)
            set_focus(m, index, false);
        if (event == Rml::EventId::Mousedown && !launcher_with_class(target, "arrow") && activates(m))
            press(m, focus_element(m));
    } else if (click) {
        if (index != m->focus)
            set_focus(m, index, false);
        if (Rml::Element *arrow = launcher_with_class(target, "arrow"))
            step_value(m, arrow->IsClassSet("arrow-left") ? -1 : 1);
        else if (const ModsRow *row = focused(m);
                 !(row && row->kind == MODS_ROW_MOD && row->on && launcher_touch(m->list.document)))
            choose(m); /* by touch, a mod in use only takes the focus: buttons move it */
    }
}

void launcher_mods_keep_focus(LauncherMods *m) {
    if (!focus_element(m)->IsPseudoClassSet("focus"))
        focus_element(m)->Focus();
}

void launcher_mods_resize(LauncherMods *m) {
    if (focused(m))
        launcher_list_reveal(m->list, focus_element(m));
    launcher_list_mark_edges(m->list);
}

void launcher_mods_reload(LauncherMods *m, const std::string &focus_id) {
    m->held = false;
    m->source.scan();
    read_again(m);
    const int index = focus_id.empty() ? -1 : find_mod(m, focus_id, "");
    if (index >= 0)
        set_focus(m, index, true);
}

void launcher_mods_changed(LauncherMods *m) {
    m->note->SetClass("is-shown", true);
}

void launcher_mods_update(LauncherMods *m, uint64_t now_ns) {
    if (m->pressed && now_ns >= m->pressed_until)
        press(m, nullptr);
    launcher_list_mark_edges(m->list);
}

bool launcher_mods_moving(const LauncherMods *m) {
    return m->pressed || launcher_list_scrolled(m->list);
}

ModsRequest launcher_mods_take_request(LauncherMods *m, ModsRow *row) {
    const ModsRequest request = m->request;
    m->request = MODS_REQUEST_NONE;
    if (request == MODS_REQUEST_REMOVE)
        *row = m->request_row;
    return request;
}
