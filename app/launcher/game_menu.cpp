#include "game_menu.h"

#include "achievement_account.h"
#include "launcher_home.h"
#include "launcher_settings.h"
#include "path_pick.h"
#include "saves_pick.h"
#include "ui_strings.h"

#include "zohar/zlog.h"

#include <algorithm>

namespace {

enum { BUTTON_QUIT = 1, BUTTON_DESKTOP, BUTTON_CANCEL };

/* After an event the window is drawn for a few turns, which lets it settle, and otherwise not: each drawing waits
 * for the render thread, which a slower computer shows as a hitch of the game behind. What changes by itself (a
 * gamepad that came, a setting changed by a key) comes with an event. */
const int kSettleTurns = 6;
/* How long a closed window is kept, so that opening it again soon does not load it again. */
const uint64_t kKeepClosedNs = 30000000000ull;

/* The older words of --overlay-settings. */
const struct {
    const char *word, *category;
} kWords[] = {{"audio", "sound"},   {"input", "controls"}, {"game", "gameplay"},  {"speed", "gameplay"},
              {"ui", "display"},    {"video", "display"},  {"debug", "advanced"}, {"files", "advanced"},
              {"mods", "advanced"}};

int category_of(std::string word) {
    word = word.substr(0, word.find(','));
    if (word.compare(0, 5, "game.") == 0)
        word = "gameplay";
    for (const auto &w : kWords)
        if (word == w.word)
            word = w.category;
    for (int i = 0; settings_rows_category(i); i++)
        if (word == settings_rows_category(i))
            return i;
    return 0;
}

} // namespace

struct GameMenu {
    ZpWindow *window = nullptr;
    ZrContext *render = nullptr;
    SettingsRows rows;
    int log = 0;
    LauncherHome *home = nullptr; /* from an opening until it has been closed for a while */
    bool open = false, shown = false;
    int category = 0; /* where it opens */
    SettingsMemory memory; /* remembered category, focused row, and scroll across reopenings */
    bool asks = false; /* the question before quitting */
    bool quits = false;
    bool desktop = false; /* and to the desktop */
    int typing = ZP_TYPING_NONE;
    int width = 0, height = 0;
    int settle = 0;
    uint64_t built_ns = 0, closed_ns = 0;
    PathPick *pick = new PathPick;
    GameMenuSaves save_context;
    SavesScreen saves;
};

GameMenu *game_menu_create(ZpWindow *window, ZrContext *render, const SettingsRows &rows, const GameMenuSaves &saves,
                           int log) {
    GameMenu *m = new GameMenu;
    m->window = window;
    m->render = render;
    m->rows = rows;
    m->rows.in_game = true;
    m->save_context = saves;
    m->log = log;
    return m;
}

void game_menu_destroy(GameMenu *m) {
    if (!m)
        return;
    zr_context_set_interface(m->render, nullptr);
    home_destroy(m->home);
    /* A system dialog that is still open writes its answer into it. */
    if (!m->pick->option)
        delete m->pick;
    saves_pick_destroy(&m->saves);
    delete m;
}

void game_menu_open(GameMenu *m, const std::string &category) {
    if (m->open)
        return;
    m->open = true;
    m->category = category.empty() ? m->memory.last_category : category_of(category);
}

bool game_menu_is_open(const GameMenu *m) {
    return m && m->open;
}

void game_menu_press(GameMenu *m) {
    if (!m->open)
        game_menu_open(m, "");
    else if (m->shown)
        home_menu(m->home);
    m->settle = kSettleTurns;
}

bool game_menu_capturing(const GameMenu *m) {
    return m && m->shown && home_capturing(m->home);
}

bool game_menu_event(GameMenu *m, const ZpEvent *event) {
    if (!m->shown)
        return false;
    const bool used = home_event(m->home, event);
    /* A stick's travel comes many times a second, also from a stick at rest (the Steam Deck's): it redraws
     * the window only when it moved something. */
    if (used || event->type != ZP_EVENT_GAMEPAD_AXIS)
        m->settle = kSettleTurns;
    return used;
}

bool game_menu_quits(const GameMenu *m) {
    return m && m->quits;
}

bool game_menu_quits_to_desktop(const GameMenu *m) {
    return m && m->desktop;
}

static void set_typing(GameMenu *m, int typing) {
    if (typing != m->typing)
        zp_window_text_input(m->window, typing);
    m->typing = typing;
}

static SavesTarget saves_target(const GameMenu *m) {
    SavesTarget target;
    target.program = [m](const ZGameModule *game, std::string *program) {
        if (!m->save_context.game || game != m->save_context.game)
            return false;
        *program = m->save_context.program;
        return true;
    };
    target.main_pack = [m](const ZGameModule *game) {
        return m->save_context.game && game == m->save_context.game ? m->save_context.main_pack : std::string();
    };
    return target;
}

static void close_menu(GameMenu *m) {
    m->open = m->shown = m->asks = false;
    saves_pick_clear(&m->saves);
    m->closed_ns = zp_time_ns();
    set_typing(m, ZP_TYPING_NONE);
    zp_set_cursor(ZP_CURSOR_DEFAULT);
    home_set_dialog(m->home, nullptr);
    home_show_settings(m->home, -1);
    home_settings_memory(m->home, &m->memory);
    zr_context_set_interface(m->render, nullptr);
}

/* Loads the window if need be and shows it at its category. */
static bool show_menu(GameMenu *m) {
    if (!m->home) {
        const uint64_t start = zp_time_ns();
        m->home = home_create(zr_context_gpu(m->render), m->width, m->height, m->log, true);
        if (!m->home) {
            zlog_write(m->log, ZLOG_ERROR, "the settings window cannot be loaded");
            m->open = false;
            return false;
        }
        home_set_settings(m->home, m->rows);
        home_set_settings_memory(m->home, &m->memory);
        zlog_write(m->log, ZLOG_INFO, "the settings window was loaded in %.1f ms",
                   static_cast<double>(zp_time_ns() - start) / 1e6);
    }
    home_show_settings(m->home, m->category);
    m->shown = true;
    m->settle = kSettleTurns;
    return true;
}

/* What was chosen in the window since the last turn. */
static void take_choices(GameMenu *m, bool saves_polled) {
    const int choice = home_take_dialog(m->home);
    if (m->asks) {
        m->quits = m->quits || choice == BUTTON_QUIT || choice == BUTTON_DESKTOP;
        m->desktop = m->desktop || choice == BUTTON_DESKTOP;
        m->asks = choice == HOME_DIALOG_NONE;
    } else if (!saves_polled && saves_pick_active(&m->saves)) {
        if (saves_pick_answer(&m->saves, choice, m->window, saves_target(m))) {
            home_reload_settings(m->home);
            m->settle = kSettleTurns;
        }
    } else {
        std::string typed = home_dialog_text(m->home);
        home_settings_answer(m->home, choice, typed);
        wipe_secret(typed);
    }
    SettingsRow row;
    const int link = home_take_link(m->home, &row);
    if (!path_pick_open(m->pick, link, m->rows.registry, m->window)) {
        const ZGameModule *game =
            m->save_context.game && row.game == m->save_context.game->id ? m->save_context.game : nullptr;
        saves_pick_open(&m->saves, link, game, row.slot, m->window);
    }
    const HomeAction action = home_take_action(m->home);
    if (action == HOME_RESUME) {
        close_menu(m);
        return;
    }
    if (action == HOME_QUIT)
        m->asks = true;
    HomeDialog dialog;
    if (m->asks) {
        dialog.title = ui_text("launcher.game.quit_text");
        dialog.buttons = {{BUTTON_QUIT, ui_text("launcher.game.quit")},
                          {BUTTON_DESKTOP, ui_text("launcher.game.quit_desktop")},
                          {BUTTON_CANCEL, ui_text("launcher.mods.add.cancel")}};
        dialog.focus = 1;
        dialog.small = true;
        home_set_dialog(m->home, &dialog);
    } else if (saves_pick_dialog(&m->saves, &dialog)) {
        home_set_dialog(m->home, &dialog);
    } else {
        home_set_dialog(m->home, home_settings_question(m->home, &dialog) ? &dialog : nullptr);
    }
    set_typing(m, home_typing(m->home));
    if (home_take_field_tap(m->home) && m->typing != ZP_TYPING_NONE)
        zp_window_text_input(m->window, m->typing);
}

void game_menu_turn(GameMenu *m) {
    if (!m)
        return;
    if (path_pick_take(m->pick)) {
        if (m->home)
            home_reload_settings(m->home);
        m->settle = kSettleTurns;
    }
    bool saves_reload = false;
    const bool saves_polled = saves_pick_poll(&m->saves, saves_target(m), &saves_reload);
    if (saves_polled) {
        if (saves_reload && m->home)
            home_reload_settings(m->home);
        m->settle = kSettleTurns;
    }
    if (!m->open && m->home && zp_time_ns() - m->closed_ns > kKeepClosedNs) {
        zr_context_finish(m->render);
        home_destroy(m->home);
        m->home = nullptr;
    }
    if (!m->open)
        return;
    int w = 0, h = 0;
    zp_window_get_drawable(m->window, &w, &h, nullptr);
    if (w <= 0 || h <= 0)
        return;
    const uint64_t now = zp_time_ns();
    const bool resized = w != m->width || h != m->height;
    if (m->shown && !resized && m->settle == 0 && !home_moving(m->home))
        return;
    /* The window's textures change only while the render thread is idle. */
    zr_context_finish(m->render);
    m->width = w;
    m->height = h;
    if (resized && m->home)
        home_resize(m->home, w, h);
    if (!m->shown && !show_menu(m))
        return;
    m->settle = std::max(m->settle - 1, 0);
    m->built_ns = now;
    take_choices(m, saves_polled);
    if (!m->open)
        return;
    home_update(m->home, {}, "", false);
    zr_context_set_interface(m->render, home_build(m->home));
}
