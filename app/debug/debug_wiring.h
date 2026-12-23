/* The debugging facilities of a session: the debug overlay with the program's panels, the game's
 * debug content, the requests of --debug-action, the layout file of the panels and the setting
 * that lets the overlay change the game. All calls are for the main thread. */
#ifndef ZOHAR_APP_DEBUG_WIRING_H
#define ZOHAR_APP_DEBUG_WIRING_H

#include "perf_stats.h"

#include "zohar/zcfg.h"
#include "zohar/zgame.h"

#include <string>
#include <vector>

struct DebugOptions {
    ZcfgOption *tester_tools = nullptr; /* debug.tester_tools: the overlay may change the game */
    ZcfgOption *play_log = nullptr;     /* debug.play_log: the play log (play_log.h) */
};
/* Registers the debugging options and their interface strings. */
void debug_register_options(ZcfgRegistry *r, DebugOptions *out);

struct DebugStart {
    ZpWindow *window = nullptr;
    ZrContext *render = nullptr;
    bool has_surface = false;   /* the window can show the overlay */
    bool shown = false;         /* --overlay: the panels are shown from the start */
    std::string panels;         /* --overlay-panels */
    bool keep_layout = false;   /* read and write the layout file (never in automated runs) */
    std::string layout_file;    /* --debug-layout: this layout file whatever the run */
    const ZGameModule *game = nullptr;
    PerfStats *stats = nullptr; /* for the Performance panel */
    ZcfgRegistry *settings = nullptr; /* for the problem report */
    bool marks = true;          /* the problems' notice and mark are drawn (never in automated runs) */
    DebugOptions options;
    int log = 0;
};

struct DebugWiring;

/* Creates the overlay when the window has a surface, registers the program's panels and actions
 * and the game's debug content (also without a window). */
DebugWiring *debug_start(const DebugStart &start);
/* Null in a session without a window. */
ZdbgOverlay *debug_overlay(const DebugWiring *d);
/* Queues the requests of --debug-action. Returns false, with the reason in the log, when one of
 * them is not valid. */
bool debug_submit_command_line(DebugWiring *d, const std::vector<std::string> &lines);
/* Once per main turn: follows the setting, the game speed and its status line, runs the detectors.
 * settings_open: the settings over the game hold the person's attention. */
void debug_turn(DebugWiring *d, bool deterministic, bool unfocused, bool settings_open);
/* Whether the game must be held at this turn: it is paused and the frames of a step have run. */
bool debug_holding(DebugWiring *d);
/* Once per round of the wait while the game is held: follows the setting, runs the requests that
 * touch no game record (a resume or a step among them) and updates the status line. */
void debug_hold_turn(DebugWiring *d);
/* The keys of the game speed: F5 pauses or resumes, F6 runs one frame, F7 and F8 make the game
 * slower and faster. They work while the tester tools are on, outside a deterministic run.
 * Returns true when the key was used. */
enum DebugSpeedKey { DEBUG_KEY_PAUSE, DEBUG_KEY_STEP, DEBUG_KEY_SLOWER, DEBUG_KEY_FASTER };
bool debug_speed_key(DebugWiring *d, DebugSpeedKey key);
/* At the end of the session: writes the layout file. */
void debug_end(DebugWiring *d);

#endif
