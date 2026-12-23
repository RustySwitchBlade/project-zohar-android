/* The speed of the game that the player asks for, and the one speed that the frame clock runs at.
 *
 * The program's frame clock takes one speed (zrt_clock_set_speed). Three layers ask for it, and
 * this module is the only caller that sets it, so that they never fight:
 *   - the debug overlay's Speed panel (and the speed.* debug actions), which holds the speed it
 *     was given until it is set back to normal or the tester tools are switched off;
 *   - the player's fast forward: a program control (key, button), held or switched on and off, at a
 *     factor chosen in the settings;
 *   - the battle speed: a factor applied by itself while the game module says a battle runs.
 * The debug layer wins while it is set. Otherwise the faster of the player's two layers runs.
 * The Speed panel and the status line read the speed of the clock, so they show it whoever set it.
 *
 * Nothing of the player's layers works in a deterministic run or a recording (the program starts
 * the module with them off), and with the settings unused the clock keeps its normal speed.
 * Movies follow their own sound (the clock's audio mode) and keep their pace at any speed. All
 * calls are for the main thread. */
#ifndef ZOHAR_APP_SPEED_CONTROL_H
#define ZOHAR_APP_SPEED_CONTROL_H

#include "zohar/zcfg.h"
#include "zohar/zgame.h"
#include "zohar/zi.h"
#include "zohar/zp.h"

#include <string>
#include <vector>

/* Which layer decides the speed now. */
enum SpeedSource {
    SPEED_SOURCE_NONE = 0,         /* nobody: the normal speed */
    SPEED_SOURCE_DEBUG = 1,        /* the Speed panel or a speed.* action */
    SPEED_SOURCE_FAST_FORWARD = 2, /* the player's key or button */
    SPEED_SOURCE_BATTLE = 3        /* the battle speed setting */
};

/* Settings. The key and button of the fast forward are the program control "fast_forward" (program_controls.h). */
struct SpeedOptions {
    ZcfgOption *factor = nullptr;    /* speed.fast_forward.factor: 1.5, 2, 3 or 4 */
    ZcfgOption *mode = nullptr;      /* speed.fast_forward.mode: hold or toggle */
    ZcfgOption *indicator = nullptr; /* speed.fast_forward.indicator: the mark on the picture */
    ZcfgOption *battle = nullptr;    /* speed.battle: off, 1.5, 2, 3 or 4 */
    ZcfgOption *audio = nullptr;     /* speed.audio: cutscenes, fast_forward or always */
};
enum { SPEED_MODE_HOLD = 0, SPEED_MODE_TOGGLE = 1 };
enum { SPEED_AUDIO_CUTSCENES = 0, SPEED_AUDIO_FAST_FORWARD = 1, SPEED_AUDIO_ALWAYS = 2 };

/* Registers the options (once per registry) and their interface strings. */
void speed_register_options(ZcfgRegistry *r, SpeedOptions *out);
/* The percent of the normal speed of a choice of speed.fast_forward.factor (150, 200, 300, 400),
 * and of speed.battle (0 for off, then the same). */
int speed_factor_percent(int factor_choice);
int speed_battle_percent(int battle_choice);

/* ---- The pure parts, for the tests ---- */

struct SpeedLayers {
    int debug_percent = 0;         /* the panel's speed, 0 when it asks for none */
    bool fast_forward = false;     /* the player's fast forward is on */
    int fast_forward_percent = 200;
    bool in_battle = false;
    int battle_percent = 0;        /* 0: the battle speed is off */
};
/* The speed that results, in percent, and the layer that decided it. */
int speed_resolve(const SpeedLayers &layers, SpeedSource *source);

/* ---- The session's layer ---- */

struct SpeedStart {
    SpeedOptions options;
    const ZGameModule *game = nullptr; /* for in_battle, may be null */
    ZrContext *render = nullptr;       /* its present interval follows the speed, may be null */
    ZpWindow *window = nullptr;        /* its display's refresh rate caps present pace, may be null */
    int log = 0;
    /* The player's layers work. False in a deterministic run and in a recording. */
    bool player_layers = false;
};
void speed_start(const SpeedStart &start);
void speed_stop();

/* The program control "fast_forward" (the session gives it to program_controls_on): down when it is
 * pressed, up when its last source is let go. Hold mode: the fast forward is on while it is down.
 * Toggle mode: each press switches it, the release does nothing. Does nothing when the player's
 * layers are off. */
void speed_fast_forward_control(bool down);

/* Once per main turn, also while the game is held: asks the game module whether a battle runs,
 * works out the speed of the three layers and sets the frame clock's speed and the present
 * interval that goes with it. */
void speed_control_turn();

/* The window moved to another display or display refresh rates changed: re-query the window's
 * display refresh rate the next time the fast-forward present interval is computed. */
void speed_on_display_changed();

/* The debug layer. percent 0 or ZRT_SPEED_NORMAL asks for none. Applied at once. */
void speed_set_debug(int percent);
bool speed_debug_set();

/* The fast forward as a command (the speed.fast_forward debug action, for automated runs): 1 on,
 * 0 off, -1 the other. It acts as the key does: it holds in the hold mode until switched off. */
void speed_fast_forward_command(int state);

SpeedSource speed_source();
/* The status line for the player's layers ("Fast forward ×2", "Battle speed ×2"), empty when none
 * of them acts, when the indicator is off, or while a movie plays at its own pace. */
std::string speed_indicator_text();

#endif
