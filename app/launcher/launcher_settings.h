/* The launcher's settings screen: the categories in a row of tabs, the settings of one category in a
 * list with their values between two arrows, and beside it a text for the few that need one. It is a
 * part of the main screen's document (ui/launcher.rml), and launcher_home.cpp gives it the input.
 *
 * Up and Down move along the rows that can be chosen, Left and Right change the value, and every change
 * is in the registry at once. The rows themselves are settings_rows.h. */
#ifndef ZOHAR_APP_LAUNCHER_SETTINGS_H
#define ZOHAR_APP_LAUNCHER_SETTINGS_H

#include "launcher_home.h"
#include "settings_rows.h"

#include <cstdint>
#include <map>

namespace Rml {
class ElementDocument;
class Event;
}

/* What the keys and buttons mean on the launcher's screens. */
enum HomeMove {
    MOVE_NONE = 0,
    MOVE_UP,
    MOVE_DOWN,
    MOVE_LEFT,
    MOVE_RIGHT,
    MOVE_SELECT,
    MOVE_BACK,
    MOVE_DATA,      /* main screen: the game data */
    MOVE_RESET,     /* settings: the focused row's default */
    MOVE_CLEAR,     /* settings: unbind/clear a binding row */
    MOVE_PAGE_UP,   /* settings: jump one page up */
    MOVE_PAGE_DOWN, /* settings: jump one page down */
    MOVE_PREV,      /* settings: the category before */
    MOVE_NEXT,      /* and the one after */
    MOVE_MENU       /* over a game: back to it from any page */
};

/* Cursor and scroll position remembered per category across tab switches and reopenings. */
struct SettingsCategoryPlace {
    int focus = 0;
    float scroll = 0.0f;
    bool has_row = false;
    SettingsRow row;
};
struct SettingsMemory {
    int last_category = 0;
    std::map<int, SettingsCategoryPlace> categories;
};

struct LauncherSettings;

LauncherSettings *launcher_settings_create(Rml::ElementDocument *document, const SettingsRows &rows);
void launcher_settings_destroy(LauncherSettings *s);

/* Shows a category, restoring its remembered row and scroll position if visited before. */
void launcher_settings_show(LauncherSettings *s, int category);
int launcher_settings_category(const LauncherSettings *s);
/* Saves the current category's cursor and scroll position when closing the settings screen. */
void launcher_settings_hide(LauncherSettings *s);
/* The last category shown (0 before any). */
int launcher_settings_last_category(const LauncherSettings *s);
/* Exports or restores the per-category cursor memory (e.g. when the in-game menu is torn down and recreated). */
SettingsMemory launcher_settings_memory(const LauncherSettings *s);
void launcher_settings_set_memory(LauncherSettings *s, const SettingsMemory &memory);
/* Opens one of the pages of the category that shows. */
void launcher_settings_open(LauncherSettings *s, const SettingsPage &page);
/* Leaves a page for the row that opened it. Returns false when a category shows: Back is then the caller's. */
bool launcher_settings_back(LauncherSettings *s);
/* Whether Back would leave a page. */
bool launcher_settings_on_page(const LauncherSettings *s);
/* What the page lists may have changed: reads it again and keeps the place. */
void launcher_settings_reload(LauncherSettings *s);
/* The window has the focus again: the same for a page of files. */
void launcher_settings_returned(LauncherSettings *s);
/* The words of the bar for the focused row: what choosing it does, its default, and clear, "" for none. */
std::string launcher_settings_select_text(const LauncherSettings *s);
std::string launcher_settings_reset_text(const LauncherSettings *s);
std::string launcher_settings_clear_text(LauncherSettings *s);
/* MOVE_BACK is the caller's. size: the step that Left and Right take in a number (settings_row_step). */
void launcher_settings_move(LauncherSettings *s, HomeMove move, int size = 1);
/* The index of the row with the focus, -1 for none. */
int launcher_settings_row(const LauncherSettings *s);
/* Whether the focused row is a long scale, which a held Left or Right runs through faster. */
bool launcher_settings_long(const LauncherSettings *s);
/* Over a game, the button under the list: whether Down goes on to it, that it has the focus now (the text
 * beside the list is then empty), and the way back up, to the last row. */
bool launcher_settings_at_end(const LauncherSettings *s);
void launcher_settings_leave(LauncherSettings *s, bool left);
void launcher_settings_to_end(LauncherSettings *s);
/* Over a game, choosing a setting of the picture leaves it alone on the screen: its name and value, until
 * launcher_settings_end_live. Left, Right and the default still go to launcher_settings_move. */
bool launcher_settings_live(LauncherSettings *s, std::string *name, std::string *value);
/* Whether the focused setting has another value in a direction. */
bool launcher_settings_can_step(LauncherSettings *s, int direction);
void launcher_settings_end_live(LauncherSettings *s);
/* An event of the pointer inside the document. Returns MOVE_LEFT or MOVE_RIGHT when it pressed an arrow of the
 * focused row, which the caller then moves for as long as it is held. */
HomeMove launcher_settings_pointer(LauncherSettings *s, Rml::Event &event);
/* Gives the focus back to its row: after a click beside the rows, a dialog or another page. */
void launcher_settings_keep_focus(LauncherSettings *s);
/* The window has another size, or something outside the screen changed a setting. */
void launcher_settings_refresh(LauncherSettings *s);
/* Brings the document up to date, before each frame that shows the screen. */
void launcher_settings_update(LauncherSettings *s, uint64_t now_ns);
/* Whether the next frame is different without any input. */
bool launcher_settings_moving(const LauncherSettings *s);

/* Whether a row waits for the key or button to bind: every event is then the input module's alone. */
bool launcher_settings_capturing(const LauncherSettings *s);
/* The screen's own question: about a key or button that another control already has, or about the control
 * profiles. text is what was typed into the dialog's field. */
bool launcher_settings_question(LauncherSettings *s, HomeDialog *dialog);
/* RetroAchievements sign-in: checks the kept sign-in once at the start, and says whether a sign-in dialog is up. */
void launcher_settings_check_account(LauncherSettings *s);
bool launcher_settings_account_asks(LauncherSettings *s);
/* Whether a sign-in dialog is up, not only the check behind the screen. */
bool launcher_settings_account_dialog(const LauncherSettings *s);
void launcher_settings_answer(LauncherSettings *s, int choice, const std::string &text);
/* The SETTINGS_LINK_ chosen since the last call, once, with its row. */
int launcher_settings_take_link(LauncherSettings *s, SettingsRow *row);

#endif
