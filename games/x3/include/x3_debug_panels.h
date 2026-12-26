/* The panels of Episode III's debug overlay that only read, the sentences of where the play is, and the watch values.
 *
 *   x3.where     where the play is (tester): the sentence of the where text and its parts
 *   x3.party     the members of the two rosters with their level, HP and EP (tester)
 *   x3.flags     the script flags of every kind, the scenario number and their changes (developer)
 *   x3.units     the map units of the place (gMapUnitTable): the player, the characters, the objects (developer)
 * Watch values: the place, the place before, the entry marker, the loop flags, the money and the map units in use.
 * The records are only read. */
#ifndef X3_DEBUG_PANELS_H
#define X3_DEBUG_PANELS_H

#include "x3_detectors.h"

#include <stdbool.h>
#include <stddef.h>

/* Declares the panels, the detector of the flag changes and the watch values. */
void x3_debug_panels_register(void);

/* The module's texts (ZGameModule): where the play is, in English for the log and the run report, and the short
 * state of the status line (detail 0, English) or of the overlay (detail 1, the reader's language). */
void x3_debug_where_text(char *buffer, int size);
void x3_debug_state_text(char *buffer, int size, int detail);
void x3_debug_stats_text(char *buffer, int size);
/* The where text in the reader's language, for the Where panel. */
void x3_debug_where_text_translated(char *buffer, size_t size);
/* True while a battle runs: the game's step is the battle's (gameRunBattle, which waits in the battle's loop) or one
 * of the steps that lead into it. */
bool x3_debug_in_battle(void);
/* True while an in-game cutscene (the XEV event player) is running. */
bool x3_debug_in_cutscene(void);
/* True while an in-engine cutscene (the XEV event player) is on screen. */
bool x3_debug_in_cutscene_view(void);
/* Game state view for the script machine detectors (x3_detectors_set_game_view). */
const X3DetectGameView *x3_debug_detector_game_view(void);

#endif
