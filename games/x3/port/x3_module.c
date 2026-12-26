/* The game module descriptor and the session entry of Episode III.
 *
 * The game has no threads of its own: one cooperative thread runs its entry point, and the
 * program gets its turn at every frame boundary (x3_xglSleep). */
#include "x3_module.h"
#include "x3_achievements.h"
#include "x3_autosave.h"
#include "x3_boot.h"
#include "x3_cheats.h"
#include "x3_files.h"
#include "x3_frame.h"
#include "x3_options.h"
#include "x3_minimap.h"
#include "x3_overlay.h"
#include "x3_port.h"
#include "x3_release.h"
#include "x3_save_card.h"
#include "x3_saves.h"
#include "x3_text.h"
#include "main/control_entry.h"
#include "main/optionsSceneReturn.h"
#include "main/xgl_thread.h"

#include <stdio.h>

#include "zohar/zdbg_content.h"
#include "zohar/zlog.h"
#include "zohar/zrt.h"
#include "zohar/zsettings_page.h"

/* The port's tools that are not in every build (the debug content, the run report, the automatic save, the mod
 * support): weak references, null when the program links without them. The module leaves out what is null. */
__attribute__((weak)) void x3_debug_register(void);
__attribute__((weak)) void x3_debug_where_text(char *buffer, int size);
__attribute__((weak)) void x3_debug_state_text(char *buffer, int size, int detail);
__attribute__((weak)) void x3_debug_stats_text(char *buffer, int size);
__attribute__((weak)) bool x3_debug_in_battle(void);
__attribute__((weak)) bool x3_debug_in_cutscene(void);
__attribute__((weak)) bool x3_debug_in_cutscene_view(void);
__attribute__((weak)) int x3_debug_tools_read_option(void);
__attribute__((weak)) void x3_script_debug_reset(void);
__attribute__((weak)) int x3_script_debug_set_break(const char *text);
__attribute__((weak)) void x3_run_report_start(const char *path);
__attribute__((weak)) void x3_run_report_frame(void);
__attribute__((weak)) void x3_battle_report_frame(void);
__attribute__((weak)) void x3_battle_tools_main_turn(void);
__attribute__((weak)) void x3_battle_tools_battle_start(void);
extern const ZGameModding x3_game_modding;

static const ZGameRunArgs *session;

const ZGameRunArgs *x3_session(void) {
    return session;
}

/* The program's turn, once per frame of the game, on the thread that runs the game's. */
static void main_turn(void *user) {
    (void)user;
    /* How long the frame of the next round lasts is decided here, before the program latches
     * the pads for it. */
    x3_xglStepRound();
    /* The reports count logic frames: they run when the frame that the game has just built (the
     * one the render step hands over in this round) holds the start of a logic frame, and see the
     * state that the logic frame left. What they start in the game starts on the boundary of a
     * logic frame: the battle of battle= is decided there and begins before the frame that holds
     * the next start of a logic frame (x3_xglStepRoundTick), after the pictures of the rest of
     * the logic frame. */
    if (x3_xglStepHandedSpan().ticks) {
        if (x3_battle_report_frame)
            x3_battle_report_frame();
        if (x3_battle_tools_main_turn)
            x3_battle_tools_main_turn();
    }
    if (x3_xglStepRoundTick()) {
        if (x3_battle_tools_battle_start)
            x3_battle_tools_battle_start();
    }
    if (x3_xglStepHandedSpan().ticks) {
        if (x3_run_report_frame)
            x3_run_report_frame();
    }
    if (session && session->service && !session->service(session->service_user))
        zrt_coop_request_exit(Z_EXIT_QUIT);
    /* The game waits for this turn to end: the debug actions that touch no game record run here. */
    zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
    x3_cheats_turn();
    /* The program's settings the player changed in that page. */
    zsettings_page_main_turn();
    /* The options of the game's options page: what the game changed goes to the settings, and a setting the
     * player changed in the program's page goes to the game. */
    if (x3_system_options_main_turn())
        x3_xglMcOptionsApply();
}

static void game_thread(void) {
    x3_gameBootAndScreenLoop(session->argc, (char **)session->argv);
}

static int run(const ZGameRunArgs *args) {
    static void (*const entries[1])(void) = {game_thread};
    ZrtCoop *threads;

    session = args;
    x3_cheats_reset();
    /* The bytes of the game's text that start a code: $ a markup ($zoom13;), & an icon (&07), a
     * backslash a line break. The settings in the game's options page leave them out of their texts. */
    zsettings_page_set_reserved("$&\\");
    /* The setting first, so that the game argument debug= overrides it for this run. */
    if (x3_debug_tools_read_option && x3_debug_tools_read_option())
        zlog_write(zlog_channel("x3"), ZLOG_INFO, "the debug option is on (game.x3.debug.menus)");
    x3_boot_read_arguments(args->argc, args->argv);
    if (x3_script_debug_reset)
        x3_script_debug_reset();
    if (args->debug_break) {
        if (!x3_script_debug_set_break)
            zlog_write(zlog_channel("x3"), ZLOG_WARN,
                       "the script debugger is not in this build: --debug-break is ignored");
        else if (x3_script_debug_set_break(args->debug_break) < 0)
            zlog_write(zlog_channel("x3"), ZLOG_WARN, "the breakpoint '%s' is not understood", args->debug_break);
    }
    if (x3_run_report_start)
        x3_run_report_start(args->report_path);
    x3_release_set(args->program);
    x3_saves_set_program(args->program);
    x3_files_set_disc_service(args->look_for_discs, args->wait_for_disc, args->service_user);
    x3_files_set_system(args->files);
    x3_minimap_init(args->files);
    /* The game text, before the overlays keep the initial values of their data. */
    x3_text_mount(args->files, X3_TEXT_LANGUAGE);
    x3_overlay_init();
    threads = zrt_coop_create(1, entries, 0);
    zrt_coop_set_main_turn(threads, main_turn, 0);
    /* The game's own entry never returns: the thread stops when the game is asked to exit. */
    return zrt_coop_run(threads);
}

/* The game's counters for the program's statistics line: whether the play session runs (the
 * state, before the bar) and how many sessions returned to the title. */
static void stats_text(char *buffer, int size) {
    if (x3_debug_stats_text)
        x3_debug_stats_text(buffer, size);
    else
        snprintf(buffer, (size_t)size, "%s | sessions=%u", x3_boot_in_game() ? "game" : "title",
                 x3_boot_session_ends());
}

/* The game's converter (games/x3/convert): the program converts the discs through it. */
extern const ZGameConverter x3_game_converter;

/* The two discs boot the same program under two names. */
static const ZGameDiscSpec discs[] = {
    {"disc 1", "SLUS_213.89", "SLUS-21389", 59940, "disc1.zpk", "render1.zpk", "SLPS-25640"},
    {"disc 2", "SLUS_214.17", "SLUS-21417", 59940, "disc2.zpk", "render2.zpk", "SLPS-25641"},
};

static const char argument_help[] =
    "  scene=ID[,ENTRY]       start the play session in a place instead of the logos and the title.\n"
    "                         ID is the number of the place (7000 is the first place of a new\n"
    "                         game), ENTRY the entry key of the place, -1 for none (default). The\n"
    "                         game state is that of New Game\n"
    "  minigame=1|hakox       start the HaKox minigame directly instead of the logos and the title\n"
    "                         (alias for scene=5010)\n"
    "  debug=1|0              switch on the original's debug text (the font's debug print, which\n"
    "                         the retail build masks off) for the developers' test programs. The\n"
    "                         setting game.x3.debug.menus starts every session this way, and debug=0\n"
    "                         turns it off for one run\n"
    "  test=NAME|INDEX        run a test program of the developers once, after the logos in place of\n"
    "                         the first title screen: 0 or launcher for the developers' launcher, 1\n"
    "                         to 16 or a row's name for one of its scenes (EVENT VIEWER, MOVIE\n"
    "                         VIEWER, MOTION VIEWER, GLOW, WATER, BLEND, CULLING, BRAVE STORY, XST\n"
    "                         ANIM, SCIS, NARR, AMURO, AMURO 2, GUNDAM, MODEL VIEWER, CF LIGHT). The\n"
    "                         title comes back when the program returns. Switches the debug text on\n"
    "  sound=SPEC             play one sound for a step run with --audio-out, in place of the logos and\n"
    "                         the title: number,N[,MODE[,REPEAT]][,repeat=N][,reverb=N] (sound number N\n"
    "                         of the master bank in layout mode MODE, 0 by default) | bank,PATH[,SLOT[,FRAMES]]\n"
    "                         (install bank PATH at SLOT, 16 by default, then play every sound of its slots\n"
    "                         for FRAMES frames each, 45 by default, one log line each) | music,NAME (play\n"
    "                         snd\\adx\\NAME.adx on sound slot 0) | stream,PATH (play an ADX file by its\n"
    "                         game path on sound slot 1) | movie,NAME (play mov\\NAME.sfd)\n"
    "  battle=N[,KEY=VALUE...]\n"
    "                         start a battle with the enemy formation N (1 to 400) the first time the\n"
    "                         field gives the player control, as a place script's encounter starts.\n"
    "                         Keys of a battle (also arguments of their own, KEY=VALUE): pilot=1 (the\n"
    "                         battle pilot plays the party through the pad, so that an unattended run\n"
    "                         finishes a battle), turns=N (end the program when N turns are done),\n"
    "                         party=A+B+C (the characters of the party, 1 to 10, or E.S. units 13 to\n"
    "                         16, 0 for an empty slot), level=N (raise the party to level N),\n"
    "                         invincible=party|enemy|both|off (hit points do not fall), ichigeki=1 (the\n"
    "                         party's hits take all the hit points), defeat=1 (a hit on a party member\n"
    "                         takes all its hit points: the party loses), stock=1 (the Boost stock is\n"
    "                         full), learn=1 (unlock every skill board node, level-up ether, tech,\n"
    "                         special attack, skill and consumable item), quit=1 (end the program when\n"
    "                         the battle is over). With --report every battle has a section with its\n"
    "                         turns, commands, damage, effects, result and end\n"
    "  effect=LIST[,wait=N,slot=N,gap=N,from=party|enemy,quit=1]\n"
    "                         in a battle, play effects one after another through the game's own effect\n"
    "                         calls, with one log line each (channel x3.effect_probe). LIST is\n"
    "                         CATEGORY.EVENT, CATEGORY or A-B joined by +\n"
    "  end=1[,stall=N,settle=N]\n"
    "                         with --report, end the program when the place's event ends and say how\n"
    "                         in the report's end section: a jump to another place, a battle, the\n"
    "                         field giving the player control (not before settle frames in the place,\n"
    "                         60 by default), an abort, returning to the title, or a stall (no fade,\n"
    "                         load, event or runnable script for stall frames, 1800 by default)\n";

/* The controls the game reads through xglPadRead: the console pad's sixteen buttons (by their
 * bit in the logical pad, which xgl_pad.c turns into the game's button word) and the two sticks,
 * for the remapping screen and the settings file. */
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

const ZGameModule x3_game_module = {
    "x3",
    "Episode III",
    discs,
    2,
    "main.zpk",
    run,
    x3_options_register,
    argument_help,
    input_actions,
    (int)(sizeof(input_actions) / sizeof(input_actions[0])),
    stats_text,
    x3_debug_register,
    x3_debug_where_text,
    x3_debug_state_text,
    2,
    &x3_game_converter,
    x3_debug_in_battle,
    x3_debug_in_cutscene,
    x3_autosave_wait_reason,
    x3_autosave_write,
    &x3_game_modding,
    &x3_save_transfer,
    ZGAME_PICTURE_REFLECTIONS | ZGAME_PICTURE_GLOW,
    &x3_achievements,
    x3_debug_in_cutscene_view,
};
