/* The settings over a running game: the launcher's settings screen (launcher_home.h) as a window in the middle of
 * the picture, with a button that quits to the launcher. The game goes on under it with its pads at rest. It is
 * loaded when it is opened and freed when it has been closed for a while, and draws only when something in it can have changed. */
#ifndef ZOHAR_APP_GAME_MENU_H
#define ZOHAR_APP_GAME_MENU_H

#include "settings_rows.h"

#include "zohar/zp.h"
#include "zohar/zr.h"

#include <string>

struct GameMenu;
struct ZGameModule;

/* The running game's save context, for importing and exporting saves from the in-game settings. */
struct GameMenuSaves {
    const ZGameModule *game = nullptr;
    std::string program;
    std::string main_pack;
};

GameMenu *game_menu_create(ZpWindow *window, ZrContext *render, const SettingsRows &rows, const GameMenuSaves &saves,
                           int log);
/* With the render thread idle (zr_context_finish). */
void game_menu_destroy(GameMenu *m);

/* Opens the window at the next turn. category: the id of a category (settings_rows_category) or one of the older
 * words of --overlay-settings, anything else for the first. */
void game_menu_open(GameMenu *m, const std::string &category);
bool game_menu_is_open(const GameMenu *m);
/* The settings control: opens the window, and closes it or ends the adjusting of one setting while it shows. */
void game_menu_press(GameMenu *m);
/* Whether a row waits for a key or button to bind: the events are then the input module's alone. */
bool game_menu_capturing(const GameMenu *m);
/* An event while the window is open. Returns true when the window used it. */
bool game_menu_event(GameMenu *m, const ZpEvent *event);
/* Once per main turn, while no frame can be submitted: does what was chosen and gives the renderer the picture of
 * the window when it changed. Costs nothing while the window is closed. */
void game_menu_turn(GameMenu *m);
/* Whether the player chose to quit to the launcher. */
bool game_menu_quits(const GameMenu *m);
bool game_menu_quits_to_desktop(const GameMenu *m);

#endif
