/* The game's debug content, declared once per session (the module's register_debug): the panels, the typed
 * actions, the tester's tools, the places, the battle tools, the world layers, the free camera, picking, the script
 * debugger and the detectors. */
#include "x3_debug_content.h"

#include "x3_battle_tools.h"
#include "x3_cheats.h"
#include "x3_debug_actions.h"
#include "x3_debug_panels.h"
#include "x3_debug_places.h"
#include "x3_debug_tester.h"
#include "x3_debug_world.h"
#include "x3_detectors.h"
#include "x3_freecam.h"
#include "x3_pick.h"
#include "x3_script_debug.h"

#include "zohar/zdbg_content.h"

void x3_debug_register(void) {
    x3_debug_panels_register();
    x3_script_debug_register();
    x3_detectors_register();
    x3_detectors_set_game_view(x3_debug_detector_game_view());
    x3_debug_actions_register();
    x3_debug_tester_register();
    x3_debug_places_register();
    x3_battle_tools_register();
    x3_cheats_register();
    x3_debug_world_register();
    x3_freecam_register();
    x3_pick_register();
    zdbg_add_layout("tester", 0,
                    "x3.where,x3.travel,x3.tester,x3.party,x3.battle_start,x3.battle_units,x3.members,x3.items,"
                    "x3.time_save");
    zdbg_add_layout("scripts", "overlay.layout.scripts",
                    "x3.script_threads,x3.script_debugger,x3.script_calls,x3.script_memory");
}
