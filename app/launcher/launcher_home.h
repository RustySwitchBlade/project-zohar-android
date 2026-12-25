/* The launcher's main screen: the episodes and the menu Play, Settings, Mods and Quit, drawn with
 * RmlUi (zohar/zui.h) from ui/launcher.rml beside the program. Its settings screen (launcher_settings.h)
 * and its Mods screen (launcher_mods.h) are parts of the same document. The other pages of the launcher are still its
 * ImGui pages: the main screen asks for them through home_take_action.
 *
 * Input: Up and Down (keys, D-pad, left stick) change the episode, Left and Right move along the
 * menu, Enter or the bottom face button chooses. The pointer focuses a menu entry by pointing at it
 * and chooses it by a click; a click on an episode selects it. Tab, the left face button or a click on
 * its prompt in the bar asks for the data of the selected episode.
 *
 * A dialog over the main screen leads through setting a game up (the launcher says what it shows).
 * While it is open it takes all the input: Left and Right move along its buttons, Enter or the bottom
 * face button chooses, Escape or the right face button goes back. */
#ifndef ZOHAR_APP_LAUNCHER_HOME_H
#define ZOHAR_APP_LAUNCHER_HOME_H

#include "zohar/zp.h"
#include "zohar/zr_gpu.h"

#include <string>
#include <vector>

struct LauncherHome;
struct LauncherMods;
struct ModsSource;
struct SettingsMemory;
struct SettingsPage;
struct SettingsRow;
struct SettingsRows;

enum HomeAction {
    HOME_NONE = 0,
    HOME_PLAY,
    HOME_QUIT,
    HOME_RESUME,  /* over a game: close the window */
    HOME_EPISODE, /* an episode was clicked */
    HOME_DATA     /* the selected episode's game data */
};

/* One of an episode's pictures behind the main screen. */
struct HomeArt {
    std::string path;
    float shift = 0.0f, keep = 0.0f;
};

/* One line of the episode list. */
struct HomeEpisode {
    std::string id;       /* the game module's id */
    std::string title;    /* the game's label */
    std::string subtitle; /* the line under the title */
    bool selectable = true;
    bool greyed = false; /* drawn dim, and still selectable: the game has no data and no disc */
    std::string art;        /* the picture behind the main screen while it is selected, "" for none */
    uint64_t art_stamp = 0; /* changes when the picture is drawn again */
    float art_shift = 0.0f; /* the picture's left edge, in parts of the window's width */
    float art_keep = 0.0f;  /* what must show right of it, in parts of the window's height (ArtRecipe) */
    std::vector<HomeArt> arts; /* all its pictures that are drawn: the main screen goes through them in turn */
};

/* What the dialog shows. A part that is empty is left out. */
struct HomeDialogRow {
    std::string name, value;
    bool good = false; /* the value is in the colour of what is done */
};
struct HomeDialogButton {
    int id; /* the caller's, from 1 */
    std::string label;
};
struct HomeDialog {
    std::string title, text;
    std::vector<HomeDialogRow> rows;
    float progress = -1.0f; /* 0 to 1, less than 0 for no bar */
    std::string step;       /* beside the bar */
    std::string message;    /* what went wrong, or a warning */
    bool message_good = false; /* or what went well, in the colour of what is done */
    std::vector<HomeDialogButton> buttons;
    bool has_field = false; /* a line to type in. Enter in it chooses the first button */
    bool secret = false;    /* the field shows dots for what is typed: a password */
    int typing = ZP_TYPING_TEXT; /* what is typed into it, for the keyboard of a phone (zp.h) */
    std::string field;      /* what it says when the dialog shows it first */
    int focus = 0;          /* the index of the button that has the focus first */
    bool small = false;     /* one line and its buttons: the dialog is as wide as they are */
};
enum { HOME_DIALOG_NONE = 0, HOME_DIALOG_BACK = -1 };

/* Null when the document or its fonts cannot be loaded. in_game: the settings screen alone, as a window over
 * a running game, with a button that quits to the launcher (HOME_QUIT). Back at a category is HOME_RESUME. */
LauncherHome *home_create(ZrGpuDevice *gpu, int width, int height, int log, bool in_game = false);
void home_destroy(LauncherHome *h);
/* Gives the main screen its settings screen, which Settings opens. */
void home_set_settings(LauncherHome *h, const SettingsRows &rows);
/* Opens the settings screen at a category, the main screen again for -1. */
void home_show_settings(LauncherHome *h, int category);
/* Saves or restores the settings screen's per-category cursor memory across teardown. */
void home_settings_memory(const LauncherHome *h, SettingsMemory *out);
void home_set_settings_memory(LauncherHome *h, const SettingsMemory *memory);
/* Opens one of the pages of the category that shows. */
void home_open_page(LauncherHome *h, const SettingsPage &page);
/* Reads what the settings screen lists again, when it shows. */
void home_reload_settings(LauncherHome *h);
bool home_settings_shown(const LauncherHome *h);
/* The same for the Mods screen, which opens at a game by its index. */
void home_set_mods(LauncherHome *h, const ModsSource &source);
void home_show_mods(LauncherHome *h, int game);
/* The Mods screen while it shows, else null. */
LauncherMods *home_mods(const LauncherHome *h);
/* Whether a row of it waits for a key or button to bind: the caller gives the events to the input module
 * and not to home_event. */
bool home_capturing(const LauncherHome *h);
/* The settings screen's own question, to show with home_set_dialog, and its answer. */
bool home_account_asks(LauncherHome *h);
void home_check_account(LauncherHome *h);
bool home_settings_question(LauncherHome *h, HomeDialog *dialog);
void home_settings_answer(LauncherHome *h, int choice, const std::string &text);
/* What a row of the settings screen asks of the launcher, once: SETTINGS_LINK_ (settings_rows.h), 0 for
 * nothing. */
int home_take_link(LauncherHome *h, SettingsRow *row);
void home_resize(LauncherHome *h, int width, int height);
/* The graphics device the screens draw with; null while there is none (zui_set_gpu). */
void home_set_gpu(LauncherHome *h, ZrGpuDevice *gpu);
/* Over a game, what its settings control does while the window shows: closes it, or ends the adjusting of one
 * setting. A dialog keeps the window. */
void home_menu(LauncherHome *h);
/* Takes the event when it is the main screen's. */
bool home_event(LauncherHome *h, const ZpEvent *event);
/* Sets the list, the texts in the interface language and the line of the bar. Changes the document
 * only where something changed, so it can be called every frame. has_data shows the prompt for the
 * selected episode's data. */
void home_update(LauncherHome *h, const std::vector<HomeEpisode> &episodes, const std::string &status,
                 bool has_data);
/* The index of the selected episode in the list. */
int home_selected(const LauncherHome *h);
/* While nothing of the window shows (minimised, hidden for a game) the pictures do not change. */
void home_pause_art(LauncherHome *h, bool paused);
/* The window's size changed in the last moments. */
bool home_resizing(const LauncherHome *h);
/* The entry chosen since the last call, once. */
HomeAction home_take_action(LauncherHome *h);
/* Shows the dialog or, with null, closes it. Changes the document only where something changed, so
 * it can be called every frame. The focus stays on its button while that button is there, and goes
 * to the first one otherwise. */
void home_set_dialog(LauncherHome *h, const HomeDialog *dialog);
/* What the dialog's field says now. */
std::string home_dialog_text(const LauncherHome *h);
/* What is typed into the dialog's field (ZP_TYPING_), ZP_TYPING_NONE without one: the system gives the typed text. */
int home_typing(const LauncherHome *h);
/* Whether the field was tapped since the last call: the keyboard of a phone, which the player can close, comes back. */
bool home_take_field_tap(LauncherHome *h);
/* The id of the dialog's button chosen since the last call, once, or HOME_DIALOG_BACK. */
int home_take_dialog(LauncherHome *h);
/* The prompts while no gamepad is in use: the names of the keyboard's keys, or on a touch screen no names at all but
 * buttons to tap. */
enum { HOME_FAMILY_KEYBOARD = -1, HOME_FAMILY_TOUCH = -2 };
/* Sets the prompt button family (HOME_FAMILY_*, or ZP_GAMEPAD_*): used by --launcher-open. */
void home_set_pad_family(LauncherHome *h, int family);
/* Selects an episode by its index in the list. */
void home_select(LauncherHome *h, int index);
/* Focuses Play again, or the row of the settings screen, for when the screen shows after another page. */
void home_reset_focus(LauncherHome *h);
/* Updates and draws the document into a list for zr_context_set_interface. */
const ZrGpuStyledList *home_build(LauncherHome *h);
/* Whether something moves by itself, or waits for its time: the screen is then drawn all the time. */
bool home_moving(const LauncherHome *h);

#endif
