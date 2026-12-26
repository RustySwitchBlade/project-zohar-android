/* The debug content of Episode II for the program's debug overlay (zohar/zdbg_content.h): the
 * panels, actions, watch values, world layers, the free camera and the pick tool, declared once
 * per session through the module's register_debug.
 *
 * Episode II's code has none of the original's debug menus (the field menu, the event tools, the
 * light and wind editors of Episode I's code are not in it): what is here reads the game's own
 * records and changes them only through the actions, at the field gate (x2_debug_actions.h). */
#ifndef X2_DEBUG_CONTENT_H
#define X2_DEBUG_CONTENT_H

#include <stddef.h>
#include <stdbool.h>

/* Declares everything once per session: the module's register_debug. */
void x2_debug_register(void);
/* Where the play is, in one sentence of English for a problem report (the module's where_text). */
void x2_debug_where_text(char *buffer, int size);
/* The game's state in a sentence: detail 1 for the Performance panel, detail 0 as a short label
 * for the statistics line (the module's state_text). */
void x2_debug_state_text(char *buffer, int size, int detail);
/* ZGameModule.in_battle: a battle scene is running. */
bool x2_debug_in_battle(void);
/* ZGameModule.in_cutscene: an in-game cutscene (CFE scene) is running. */
bool x2_debug_in_cutscene(void);
/* ZGameModule.in_cutscene_view: an in-engine cutscene (CFE scene) is on screen. */
bool x2_debug_in_cutscene_view(void);
/* The same sentence of where_text in the reader's language, for the Where panel. */
void x2_debug_where_text_translated(char *buffer, size_t size);

/* A sentence of the language file, with {1} to {9} filled from args: English (the log and the run
 * report) when english is not 0, else the reader's language. */
void x2_debug_format(char *text, size_t size, int english, const char *key, const char *const *args, int count);

/* True while the play session (the field loop) runs. */
int x2_debug_in_game(void);
/* The party's member ids of the front slots as "1, 2, 5", or the sentence of nobody. */
void x2_debug_party_text(char *out, size_t size, int english);
/* The play time of the session as hours:minutes:seconds, the time the game's menus show. */
void x2_debug_play_time_text(char *out, size_t size);

#endif
