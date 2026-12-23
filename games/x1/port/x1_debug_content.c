/* The game's debug content, declared once per session (the module's register_debug). Each
 * part of it registers its panels, actions, watch values and detectors from here. */
#include "x1_debug_content.h"
#include "x1_cheats.h"
#include "x1_debug_actions.h"
#include "x1_debug_panels.h"
#include "x1_detectors.h"
#include "x1_freecam.h"
#include "x1_pick.h"

#include "zohar/zdbg_content.h"

void x1_debug_register(void) {
    x1_debug_panels_register();
    x1_debug_actions_register();
    x1_debug_tester_register();
    x1_cheats_register();
    x1_detectors_register();
    x1_debug_world_register();
    x1_debug_light_register();
    x1_freecam_register();
    x1_debug_pick_register();
    /* The script panels together, from the overlay's Layout menu. */
    zdbg_add_layout("scripts", "overlay.layout.scripts", "x1.script_threads,x1.script_debugger,x1.script_calls");
}
