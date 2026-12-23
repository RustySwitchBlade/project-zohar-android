#include "saves_pick.h"

#include "settings_rows.h"
#include "ui_strings.h"

#include "zohar/zsv_transfer.h"

namespace {

enum SavesButton {
    SAVES_BUTTON_FILE = 1,
    SAVES_BUTTON_FOLDER,
    SAVES_BUTTON_PSU,
    SAVES_BUTTON_CARD,
    SAVES_BUTTON_REPLACE,
    SAVES_BUTTON_CLOSE
};

void saves_chosen(void *user, const char *path) {
    SavesPick *pick = static_cast<SavesPick *>(user);
    std::lock_guard<std::mutex> lock(pick->mutex);
    pick->path = path ? path : "";
    pick->ready = true;
}

void saves_target_chosen(void *user, const char *path, int) {
    saves_chosen(user, path);
}

/* Whether a system dialog may open now: one at a time. */
bool saves_pick_begin(SavesPick &pick) {
    std::lock_guard<std::mutex> lock(pick.mutex);
    if (pick.open)
        return false;
    pick.open = true;
    pick.ready = false;
    return true;
}

/* Whether the saves are free for a new question: no other one is shown and no system dialog is open. */
bool saves_free(const SavesScreen &s) {
    std::lock_guard<std::mutex> lock(s.pick->mutex);
    return s.stage == SAVES_IDLE && !s.pick->open;
}

/* Opens the system's dialog for the file of an export. The kind is known by then: some systems do not say which
 * one was chosen in their dialog. */
void saves_choose_target(SavesScreen *s, ZpWindow *window) {
    if (!saves_pick_begin(*s->pick))
        return;
    std::string file = s->game->label;
    if (!s->all) {
        char folder[33];
        zsv_transfer_folder_name(s->game->save_transfer, s->slot, folder);
        file = folder;
    }
    file += s->card ? ".ps2" : ".psu";
    const char *const name = ui_text(s->card ? "launcher.saves.filter_card" : "launcher.saves.filter_psu");
    const char *const extensions = s->card ? "ps2;mcd;mc2;bin" : "psu";
    zp_save_file_dialog(window, ui_text(s->all ? "launcher.saves.export_all" : "launcher.saves.export_dialog"),
                        file.c_str(), &name, &extensions, 1, saves_target_chosen, s->pick);
}

/* Imports the chosen source. Saves whose slots are in use are asked about after the others are in. */
bool saves_import(SavesScreen *s, const SavesTarget &target, bool replace) {
    std::string program;
    s->stage = SAVES_IDLE;
    if (!s->game || !s->game->save_transfer || !target.program || !target.program(s->game, &program))
        return false;
    s->result = save_files_import(s->game->save_transfer, program, s->source, replace);
    s->stage = s->result.in_use ? SAVES_ASK_REPLACE : SAVES_RESULT;
    return true;
}

} // namespace

SavesScreen::~SavesScreen() {
    saves_pick_destroy(this);
}

void saves_pick_destroy(SavesScreen *s) {
    if (!s || !s->pick)
        return;
    bool open = false;
    {
        std::lock_guard<std::mutex> lock(s->pick->mutex);
        open = s->pick->open;
    }
    if (!open)
        delete s->pick;
    s->pick = nullptr;
}

bool saves_pick_open(SavesScreen *s, int link, const ZGameModule *game, int slot, ZpWindow *window) {
    if (link != SETTINGS_LINK_IMPORT && link != SETTINGS_LINK_EXPORT && link != SETTINGS_LINK_EXPORT_ALL)
        return false;
    if (!s || !s->pick || !game || !game->save_transfer || !saves_free(*s))
        return true;
    switch (link) {
    case SETTINGS_LINK_IMPORT:
        s->game = game;
        s->exporting = false;
        s->stage = SAVES_ASK_SOURCE;
        break;
    case SETTINGS_LINK_EXPORT:
        s->game = game;
        s->exporting = true;
        s->all = false;
        s->slot = slot;
        s->stage = SAVES_ASK_KIND;
        break;
    case SETTINGS_LINK_EXPORT_ALL:
        s->game = game;
        s->exporting = s->all = s->card = true;
        saves_choose_target(s, window);
        break;
    default: break;
    }
    return true;
}

bool saves_pick_active(const SavesScreen *s) {
    return s && s->stage != SAVES_IDLE;
}

void saves_pick_clear(SavesScreen *s) {
    if (s)
        s->stage = SAVES_IDLE;
}

bool saves_pick_dialog(const SavesScreen *s, HomeDialog *d) {
    if (!s || s->stage == SAVES_IDLE)
        return false;
    d->title = !s->exporting ? ui_format("launcher.saves.import_title", {s->game->label})
               : s->all      ? ui_text("launcher.saves.export_all")
                             : ui_text("launcher.saves.export_dialog");
    switch (s->stage) {
    case SAVES_ASK_SOURCE:
        d->text = ui_text("launcher.saves.import_help");
        d->buttons = {{SAVES_BUTTON_FILE, ui_text("launcher.setup.choose_file")},
                      {SAVES_BUTTON_FOLDER, ui_text("launcher.setup.choose_folder")},
                      {SAVES_BUTTON_CLOSE, ui_text("launcher.setup.close")}};
        break;
    case SAVES_ASK_KIND:
        d->text = ui_text("launcher.saves.export_help");
        d->buttons = {{SAVES_BUTTON_PSU, ui_text("launcher.saves.filter_psu")},
                      {SAVES_BUTTON_CARD, ui_text("launcher.saves.filter_card")},
                      {SAVES_BUTTON_CLOSE, ui_text("launcher.setup.close")}};
        break;
    case SAVES_ASK_REPLACE:
        d->text = ui_format("launcher.saves.replace_text", {std::to_string(s->result.in_use)});
        d->buttons = {{SAVES_BUTTON_CLOSE, ui_text("launcher.saves.keep")},
                      {SAVES_BUTTON_REPLACE, ui_text("launcher.saves.replace")}};
        break;
    default:
        d->message = s->result.message;
        d->message_good = s->result.good;
        d->buttons = {{SAVES_BUTTON_CLOSE, ui_text("launcher.setup.close")}};
        break;
    }
    return true;
}

bool saves_pick_answer(SavesScreen *s, int choice, ZpWindow *window, const SavesTarget &target) {
    if (!s || !s->pick)
        return false;
    switch (choice) {
    case HOME_DIALOG_NONE: return false;
    case SAVES_BUTTON_FILE:
    case SAVES_BUTTON_FOLDER:
        s->stage = SAVES_IDLE;
        if (!saves_pick_begin(*s->pick))
            return false;
        if (choice == SAVES_BUTTON_FILE)
            zp_open_file_dialog(window, ui_text("launcher.saves.source_dialog"), saves_chosen, s->pick);
        else
            zp_open_folder_dialog(window, ui_text("launcher.saves.source_dialog"), saves_chosen, s->pick);
        return false;
    case SAVES_BUTTON_PSU:
    case SAVES_BUTTON_CARD:
        s->stage = SAVES_IDLE;
        s->card = choice == SAVES_BUTTON_CARD;
        saves_choose_target(s, window);
        return false;
    case SAVES_BUTTON_REPLACE: return saves_import(s, target, true);
    default:
        /* With the saves in use kept, the rest of the import is still to be told. */
        s->stage = s->stage == SAVES_ASK_REPLACE ? SAVES_RESULT : SAVES_IDLE;
        return false;
    }
}

bool saves_pick_poll(SavesScreen *s, const SavesTarget &target, bool *reload) {
    if (reload)
        *reload = false;
    if (!s || !s->pick)
        return false;
    std::string path;
    {
        std::lock_guard<std::mutex> lock(s->pick->mutex);
        if (!s->pick->ready)
            return false;
        s->pick->ready = s->pick->open = false;
        path.swap(s->pick->path);
    }
    std::string program;
    if (path.empty() || !s->game || !s->game->save_transfer || !target.program || !target.program(s->game, &program))
        return true;
    if (s->exporting) {
        const std::string pack = target.main_pack ? target.main_pack(s->game) : std::string();
        s->result = s->all ? save_files_export_all(s->game->save_transfer, program, path, pack)
                           : save_files_export(s->game->save_transfer, program, s->slot, path, s->card, pack);
        s->stage = SAVES_RESULT;
    } else {
        s->source = path;
        if (saves_import(s, target, false) && reload)
            *reload = true;
    }
    return true;
}

void saves_pick_inject(SavesScreen *s, const ZGameModule *game, bool exporting, bool all, int slot,
                       const std::string &path) {
    if (!s || !s->pick || !game)
        return;
    s->game = game;
    s->exporting = exporting;
    s->all = all;
    s->card = false;
    s->slot = slot;
    if (!saves_pick_begin(*s->pick))
        return;
    saves_chosen(s->pick, path.c_str());
}
