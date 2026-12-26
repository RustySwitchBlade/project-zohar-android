/* The game module descriptor and the session entry of Episode II.
 *
 * The game has no threads of its own: one cooperative thread runs its entry point, and the
 * program gets its turn at every frame boundary (x2_xglSleep). */
#include "x2_module.h"
#include "x2_achievements.h"
#include "x2_autosave.h"
#include "x2_battle_report.h"
#include "x2_battle_tools.h"
#include "x2_boot.h"
#include "x2_cheats.h"
#include "x2_debug_content.h"
#include "x2_debug_tools.h"
#include "x2_files.h"
#include "x2_frame.h"
#include "x2_options.h"
#include "x2_minimap.h"
#include "x2_overlay.h"
#include "x2_port.h"
#include "x2_release.h"
#include "x2_run_report.h"
#include "x2_save_card.h"
#include "x2_saves.h"
#include "x2_script_debug.h"
#include "x2_text.h"
#include "main/control_entry.h"
#include "main/game_data.h"
#include "main/xgl_thread.h"

#include <stdio.h>

#include "zohar/zdbg_content.h"
#include "zohar/zlog.h"
#include "zohar/zrt.h"
#include "zohar/zsettings_page.h"

static const ZGameRunArgs *session;

const ZGameRunArgs *x2_session(void) {
    return session;
}

/* The program's turn, once per frame of the game, on the thread that runs the game's. */
static void main_turn(void *user) {
    (void)user;
    /* How long the frame of the next round lasts is decided here, before the program latches
     * the pads for it. */
    x2_xglStepRound();
    /* The reports count logic frames: they run when the frame that the game has just built (the
     * one the render step hands over in this round) holds the start of a logic frame, and see the
     * state that the logic frame left. What they start in the game starts on the boundary of a
     * logic frame: the battle of battle= is decided there and begins before the frame that holds
     * the next start of a logic frame (x2_xglStepRoundTick), after the pictures of the rest of
     * the logic frame. */
    if (x2_xglStepHandedSpan().ticks) {
        x2_battle_report_frame();
        x2_battle_tools_main_turn();
        x2_run_report_battle_check();
    }
    if (x2_xglStepRoundTick())
        x2_run_report_battle_start();
    if (x2_xglStepHandedSpan().ticks)
        x2_run_report_frame();
    if (session && session->service && !session->service(session->service_user))
        zrt_coop_request_exit(Z_EXIT_QUIT);
    /* The game waits for this turn to end: the debug actions that touch no game record run here. */
    zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
    /* Runtime cheats: drain queued value edits and mid-battle toggle refreshes safely. */
    x2_cheats_turn();
    /* The options the player chose in the game's options page become settings. */
    x2_system_options_main_turn();
    /* The program's settings the player changed in that page. */
    zsettings_page_main_turn();
}

static void game_thread(void) {
    x2_main(session->argc, (char **)session->argv);
}

static int run(const ZGameRunArgs *args) {
    static void (*const entries[1])(void) = {game_thread};
    ZrtCoop *threads;

    session = args;
    /* The bytes of the game's text that start a code: $ a markup ($zoom13;), & an icon (&07), a
     * backslash a line break. The settings in the game's options page leave them out of their texts. */
    zsettings_page_set_reserved("$&\\");
    /* The setting first, so that the game argument debug= overrides it for this run. */
    if (x2_debug_tools_read_option())
        zlog_write(zlog_channel("x2"), ZLOG_INFO, "the debug option is on (game.x2.debug.menus)");
    x2_boot_read_arguments(args->argc, args->argv);
    /* The script debugger starts from its start state; --debug-break gives it a breakpoint. */
    x2_cheats_reset();
    x2_script_debug_reset();
    if (args->debug_break && x2_script_debug_set_break(args->debug_break) < 0)
        zlog_write(zlog_channel("x2"), ZLOG_WARN, "the breakpoint '%s' is not understood", args->debug_break);
    x2_run_report_start(args->report_path);
    x2_release_set(args->program);
    x2_saves_set_program(args->program);
    x2_files_set_disc_service(args->look_for_discs, args->wait_for_disc, args->service_user);
    x2_files_set_system(args->files);
    x2_minimap_init(args->files);
    /* The game text, before the overlays keep the initial values of their data. */
    x2_text_mount(args->files, X2_TEXT_LANGUAGE);
    x2_overlay_init();
    threads = zrt_coop_create(1, entries, 0);
    zrt_coop_set_main_turn(threads, main_turn, 0);
    /* The game's own entry never returns: the thread stops when the game is asked to exit. */
    return zrt_coop_run(threads);
}

/* The game's counters for the program's statistics line: the place the play session is in (the
 * state, before the bar), then the game mode word. */
static void stats_text(char *buffer, int size) {
    int in_game = x2_boot_in_game();

    snprintf(buffer, (size_t)size, "map=%d | next=%d entry=%d control=0x%x", in_game ? x2_gameWork.mapId : -1,
             in_game ? x2_gameWork.nextMap : -1, in_game ? x2_gameWork.entryKey : -1,
             in_game ? (unsigned int)x2_gameWork.control : 0u);
}

/* The game's converter (games/x2/convert): the program converts the discs through it. */
extern const ZGameConverter x2_game_converter;
extern const ZGameModding x2_game_modding;

static const ZGameDiscSpec discs[] = {
    {"disc 1", "SLUS_208.92", "SLUS-20892", 59940, "disc1.zpk", 0, "SLPS-25368"},
    {"disc 2", "SLUS_211.33", "SLUS-21133", 59940, "disc2.zpk", 0, "SLPS-25369"},
};

/* The controls the game reads through xglPadRead: the console pad's sixteen buttons (by their
 * bit in the logical pad) and the two sticks, for the remapping screen and the settings file. */
static const char argument_help[] =
    "  scene=ID[,ENTRY]       start the play session in a place instead of the logos and the title.\n"
    "                         ID is the place number the game calls nextMap (7001 is the first place\n"
    "                         of a new game), as a number, as the scene resource script's name\n"
    "                         (cf7001) or as the place script's (sc7001). ENTRY is the entry key of\n"
    "                         the place (gameWork.entryKey): -1 for none (default), -2 for the party's\n"
    "                         stored position, or a key of the map's entry points. The game state is\n"
    "                         that of New Game (flags cleared, the story at its start)\n"
    "  debug=1|0              switch on the original's debug text (the font's debug print, which\n"
    "                         the retail build masks off) for the developers' test programs and the\n"
    "                         debug lines of the field. The setting game.x2.debug.menus starts every\n"
    "                         session this way, and debug=0 turns it off for one run\n"
    "  test=NAME|INDEX        run a test program of the developers once, after the logos in place of\n"
    "                         the first title screen: an entry of the original's launcher table\n"
    "                         (YajimaTest, YamamotoTest, YosikawaTest, ItaiTest, resetWaitForPad,\n"
    "                         ... or the slot 0 to 13). The title comes back when the program\n"
    "                         returns. Switches the font's debug print on\n"
    "  battle=SET[,KEY=VALUE...]\n"
    "                         start a battle with the enemy group SET (the number the original's\n"
    "                         MONSTER SET debug row takes) the first time the field gives the\n"
    "                         player control, as an encounter without a map enemy starts. quit=1\n"
    "                         ends the program when the battle is over\n"
    "  end=1[,stall=N,settle=N]\n"
    "                         with --report, end the program when the place's event ends and say\n"
    "                         how in the report's end section: a move to another place, an\n"
    "                         encounter (not played), the field giving the player control (not\n"
    "                         before the first settle frames of the place, 60 by default), the game\n"
    "                         over, the title, or a stall (for stall frames the place showed no cut\n"
    "                         scene, fade or map change, 1800 by default)\n"
    "                         Keys of a battle (also arguments of their own, KEY=VALUE): pilot=1 (the\n"
    "                         battle pilot plays the party through the pad: chains of zone attacks,\n"
    "                         items for a member under 35 percent, a wait when a chain does not end the\n"
    "                         turn, so that an unattended run finishes a battle), turns=N (end the\n"
    "                         program when N turns are done), party=A+B+C (the characters of the\n"
    "                         party, 1 to 10, 0 for an empty place), level=N (raise the party to level\n"
    "                         N), invincible=party|enemy|both|off (hit points do not fall), ichigeki=1\n"
    "                         (the party's hits take all the hit points), defeat=1 (a hit on a party\n"
    "                         member takes all its hit points: the party loses), stock=1 (the boost stock is\n"
    "                         full), learn=1 (every skill, pair attack and item, as the original's LEARN\n"
    "                         ALL row), quit=1 (end the program when the battle is over). With --report\n"
    "                         every battle has a section with its turns, commands, damage, effects,\n"
    "                         result and end\n"
    "  effect=LIST[,wait=N,slot=N,gap=N,from=party|enemy,quit=1]\n"
    "                         in a battle (battle=, scene=6309), play effects one after another\n"
    "                         through the game's own effect calls, with one log line each (channel\n"
    "                         x2.effect_probe). LIST is GROUP.RECORD, GROUP or A-B joined by +\n"
    "  sound=SPEC             play one sound for a step run with --audio-out, in place of the logos and\n"
    "                         the title: effect,BANK[@SLOT],NOTE[,REPEAT] | music,NAME[,volume=N] |\n"
    "                         stream,NAME | movie,NAME | sweep,effect,BANK[@SLOT]+BANK...[,FRAMES] (every\n"
    "                         note of the banks, one log line each) | sweep,music,NAME+NAME...[,FRAMES]\n"
    "  Example of a place sweep run:\n"
    "    zohar --game x2 --data-dir /tmp/run --hidden --step --no-input --frames 302\n"
    "          --game-arg scene=7001 --report /tmp/run/report.json --capture /tmp/run/last.png\n"
    "          --capture-frame 302\n";

static const ZiAction input_actions[] = {
    {"cross", 14},
    {"circle", 13},
    {"square", 15},
    {"triangle", 12},
    {"up", 4},
    {"down", 6},
    {"left", 7},
    {"right", 5},
    {"l1", 10},
    {"r1", 11},
    {"l2", 8},
    {"r2", 9},
    {"l3", 1},
    {"r3", 2},
    {"start", 3},
    {"select", 0},
    {"left_stick_left", ZI_CONTROL_LEFT_STICK_LEFT},
    {"left_stick_right", ZI_CONTROL_LEFT_STICK_RIGHT},
    {"left_stick_up", ZI_CONTROL_LEFT_STICK_UP},
    {"left_stick_down", ZI_CONTROL_LEFT_STICK_DOWN},
    {"right_stick_left", ZI_CONTROL_RIGHT_STICK_LEFT},
    {"right_stick_right", ZI_CONTROL_RIGHT_STICK_RIGHT},
    {"right_stick_up", ZI_CONTROL_RIGHT_STICK_UP},
    {"right_stick_down", ZI_CONTROL_RIGHT_STICK_DOWN},
};

const ZGameModule x2_game_module = {
    "x2",
    "Episode II",
    discs,
    2,
    "main.zpk",
    run,
    x2_options_register,
    argument_help,
    input_actions,
    (int)(sizeof(input_actions) / sizeof(input_actions[0])),
    stats_text,
    x2_debug_register,
    x2_debug_where_text,
    x2_debug_state_text,
    2,
    &x2_game_converter,
    x2_debug_in_battle,
    x2_debug_in_cutscene,
    x2_autosave_wait_reason,
    x2_autosave_write,
    &x2_game_modding,
    &x2_save_transfer,
    ZGAME_PICTURE_REFLECTIONS | ZGAME_PICTURE_GLOW,
    &x2_achievements,
    x2_debug_in_cutscene_view,
};
