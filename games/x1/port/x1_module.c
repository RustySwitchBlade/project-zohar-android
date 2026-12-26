/* The game module descriptor and the session entry of Episode I.
 *
 * A session runs the game's own thread module: the renderer thread, the file service thread,
 * the studio thread and the control thread, in the original order. */
#include "x1_module.h"
#include "x1_achievements.h"
#include "x1_autosave.h"
#include "x1_battle_ui.h"
#include "x1_cheats.h"
#include "x1_save_card.h"
#include "x1_boot.h"
#include "x1_debug_actions.h"
#include "x1_debug_content.h"
#include "x1_debug_tools.h"
#include "x1_files.h"
#include "x1_font.h"
#include "x1_frame.h"
#include "x1_options.h"
#include "x1_overlay.h"
#include "x1_pick.h"
#include "x1_port.h"
#include "x1_release.h"
#include "x1_run_report.h"
#include "x1_saves.h"
#include "x1_script_debug.h"
#include "x1_text.h"
#include "main/xgl_cd.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "main/game_loop_state.h"

#include <stdio.h>

#include "zohar/zdbg_content.h"
#include "zohar/zlog.h"
#include "zohar/zsettings_page.h"
#include "zohar/zrt.h"

int x1_main(int argc, char **argv);

static const ZGameRunArgs *session;

const ZGameRunArgs *x1_session(void) {
    return session;
}

/* The program's turn, once per round of the game's threads, on the thread that runs them. */
void x1_session_main_turn(void *user) {
    (void)user;
    /* How long the frame of the next round lasts is decided here, before the program latches
     * the pads for it. */
    x1_xglStepRound();
    x1_run_report_frame();
    if (session && session->service && !session->service(session->service_user))
        zrt_coop_request_exit(Z_EXIT_QUIT);
    /* Every thread of the game waits for this turn to end: the debug actions that touch no
     * game record run here. */
    zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
    /* The options the player chose in the game's options screen become settings. */
    x1_system_options_main_turn();
    /* The program's settings the player changed in that screen. */
    zsettings_page_main_turn();
    /* Whether the pick tool wants the owners of the next frames' draws. */
    x1_debug_pick_turn();
    /* Pending cheat value mutations queued from the overlay. */
    x1_cheats_turn();
}

static int run(const ZGameRunArgs *args) {
    int reason;

    session = args;
    x1_cheats_reset();
    /* The bytes of the game's font that are codes: # selects a glyph by number, a backslash starts an
     * escape. The settings in the game's options screen leave them out of their texts. */
    zsettings_page_set_reserved("#\\");
    /* The setting first, so that the game argument debug= overrides it for this run. */
    if (x1_debug_tools_read_option())
        zlog_write(zlog_channel("x1"), ZLOG_INFO, "the debug option is on (game.x1.debug.menus)");
    x1_boot_read_arguments(args->argc, args->argv);
    x1_run_report_start(args->report_path);
    x1_saves_set_program(args->program);
    x1_release_set(args->program);
    x1_files_set_system(args->files);
    /* The game text, before the overlays keep the initial values of their data. */
    x1_text_mount(args->files, X1_TEXT_LANGUAGE);
    x1_overlay_init();
    if (args->debug_break)
        x1_script_debug_set_break(args->debug_break);

    /* The game's own entry: system initialisation, then the thread module runs until the game asks to exit. */
    x1_main(args->argc, (char **)args->argv);
    reason = x1_xglThreadExitReason();
    x1_battle_ui_release();
    x1_font_twin_drop();
    /* The program writes the run report when this returns (zreport.h). */
    return reason;
}

/* The game's counters for the program's statistics line: the game mode and the current scene (the
 * state, before the bar), then the tasks of the field loop's scheduler. */
static void stats_text(char *buffer, int size) {
    int tasks = 0;
    const XglTaskPrefix *task;

    if (x1_GameLoopState.scheduler != 0) {
        for (task = x1_GameLoopState.scheduler->active_head; task != 0 && tasks < 100000; task = task->next)
            tasks++;
    }
    snprintf(buffer, (size_t)size, "mode=%u event=%d | field-tasks=%d", (unsigned int)x1_GameLoopState.kind,
             (int)x1_GameLoopState.current_event_id, tasks);
}

/* The game's converter (games/x1/convert): the program converts the discs through it, and the
 * mod support reaches the game's containers and twins through its modding hooks. */
extern const ZGameConverter x1_game_converter;
extern const ZGameModding x1_game_modding;

static const ZGameDiscSpec discs[] = {
    {"disc 1", "SLUS_204.69", "SLUS-20469", 59940, 0, 0, "SLPS-29002"},
};

static const char argument_help[] =
    "  scene=ID[,ENTRANCE]    start the play session in a scene instead of the logos and the title.\n"
    "                         ID is a scene resource script name, cfNNNN (a field place) or evNNNN\n"
    "                         (a cutscene), or the event id as a number. ENTRANCE is the entrance of\n"
    "                         a field place (the second argument of Runtime.jumpCF), 0 by default.\n"
    "                         -1 keeps the stored entrance, as the original's debug menu does.\n"
    "                         The game state is that of New Game (flags cleared) with the party of\n"
    "                         the original's battle tests (PartyDataInit2)\n"
    "  terminal=1|database    open the U.M.N. terminal (mail, database, EVS, plug-ins). The session\n"
    "                         starts as for scene= (in cf0210 when no scene is given), and the\n"
    "                         first time the field accepts Triangle it opens the main menu on its\n"
    "                         U.M.N. command. Closing the terminal leaves the menu, back to the field.\n"
    "                         database: the database is offered with the cursor on it, and every\n"
    "                         entry of it is shown as read\n"
    "  minigame=12|13|14      start a minigame in place of the logos and the title, on the state of\n"
    "                         New Game, as Runtime.minigameExec starts it: 12 the A.G.W.S. battle\n"
    "                         (overlay 12), 13 the card game (overlay 10), 14 the casino (overlay\n"
    "                         11). The title follows when it returns. scene= comes first\n"
    "  debug=1|0              switch on the original's debug tools: the font's debug text, and in the\n"
    "                         field SELECT opens the debug menu (mode 8, L1 and R1 change its page,\n"
    "                         SELECT leaves) and R3 the script debug menu (Tool: the event tools,\n"
    "                         Light: the light editor, Wind: the wind editor). These are the\n"
    "                         developers' tools of the original game and can break a play session.\n"
    "                         The setting game.x1.debug.menus starts every session this way, and\n"
    "                         debug=0 turns them off for one run\n"
    "  test=NAME|INDEX        run a test program of the developers in place of the first title\n"
    "                         screen: an entry of the original's table of test programs\n"
    "                         (EndouTest, YajimaTest, KarakamaTest, ... or the slot 0 to 20). The\n"
    "                         title comes back when the program returns. Switches the font's debug\n"
    "                         print on\n"
    "  sound=SPEC             play one sound alone in place of the logos and the title, for a step\n"
    "                         run with --audio-out: effect,BANK,INDEX[,REPEAT] (data\\sound\\sed),\n"
    "                         battle,FILE,PAIR,INDEX[,REPEAT] (data\\yamamoto\\snd\\sed),\n"
    "                         music,PATH[,swd=PATH][,env=BANK][,volume=N] (PATH.SMD),\n"
    "                         stream,ID (as Sound.streamPlay), movie,NAME (data\\movie\\mpeg2) or\n"
    "                         sweep,effect|battle,NAME+NAME...[,FRAMES] (every effect of the banks or\n"
    "                         containers in turn, each for FRAMES frames, one log line per effect)\n"
    "  battle=THINK.SET[,KEY=VALUE...]\n"
    "                         start a battle definition: the monster set SET of the think file\n"
    "                         data\\yamamoto\\think\\thinkTHINK.bin (enemies, stage, AI scripts). The\n"
    "                         session starts as for scene= (in cf2130 when no scene is given) and\n"
    "                         the first time the field gives the player control the battle starts\n"
    "                         as the original's battle test starts one. Keys: map=N (stage of a set\n"
    "                         without one, 1 by default), encount=N (cfEncount), event=N (cfEvent),\n"
    "                         party=A.B.C (party ids of the attack slots), turns=N (end the program\n"
    "                         when N turns are done), quit=1 (end the program when the battle is\n"
    "                         over), switches=P.E.I (the configuration screen's invincible party,\n"
    "                         invincible enemies and one-hit kills, 0 or 1 each), kit=1 (the items,\n"
    "                         ethers, skills and equipment the configuration screen gives), level=N\n"
    "                         (the party raised to level N by the settlement screen's level-up, 1 to\n"
    "                         99, then HP and EP restored), pilot=1 (the battle pilot plays the party\n"
    "                         through the buttons: heals, revives, guards and attacks). --report\n"
    "                         then has a battle section with a log of the rules the battle applied\n"
    "  effect=LIST[,KEY=VALUE...]\n"
    "                         with battle=, play battle effects inside that battle through the\n"
    "                         game's own effect calls, as the original's effect viewer does, one\n"
    "                         after another, with one log line per effect (x1.effect_probe: owner,\n"
    "                         start and end frames, peaks, battle effect object types). LIST is\n"
    "                         effect numbers joined by + (A-B for a range). A LIST that starts with\n"
    "                         t names techniques instead: each acting unit that owns one takes it\n"
    "                         as its action (motion, camera, effect, hit). Keys: wait=N (battle\n"
    "                         frames before the first, 600), slot=N (most frames of an effect,\n"
    "                         360), gap=N (20), from=party|enemy|auto (caster of an effect),\n"
    "                         caster=N (character that takes every technique), hit=0|1, quit=1\n"
    "                         (end the program after the last). An effect list queues no action\n"
    "  end=1[,stall=N,settle=N]\n"
    "                         with --report, end the program when the event of the scene ends and\n"
    "                         say how in the report's end section: a move to another scene, a\n"
    "                         battle (not played) or a minigame started, the field giving the player\n"
    "                         control (not before the first settle frames, 60 by default), the game\n"
    "                         over, the title, or a stall (for stall frames no script native called\n"
    "                         and no full-screen movie played, 1800 by default)\n"
    "  Example of a scene sweep run:\n"
    "    zohar --game x1 --data-dir /tmp/run --hidden --step --no-input --frames 302\n"
    "          --game-arg scene=cf0210 --report /tmp/run/report.json --capture /tmp/run/last.png\n"
    "          --capture-frame 302\n";

/* PORT: the controls the game reads through xglPadRead, the console pad's sixteen buttons (by
 * their bit in the logical pad) and the two sticks, for the remapping screen and the settings
 * file. Every one of them is read by the game, port 2 by the debug cameras. */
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

const ZGameModule x1_game_module = {
    "x1",
    "Episode I",
    discs,
    1,
    "main.zpk",
    run,
    x1_options_register,
    argument_help,
    input_actions,
    (int)(sizeof(input_actions) / sizeof(input_actions[0])),
    stats_text,
    x1_debug_register,
    x1_debug_where_text,
    x1_debug_state_text,
    2,
    &x1_game_converter,
    x1_debug_in_battle,
    x1_debug_in_cutscene,
    x1_autosave_wait_reason,
    x1_autosave_write,
    &x1_game_modding,
    &x1_save_transfer,
    ZGAME_PICTURE_REFLECTIONS,
    &x1_achievements,
    x1_debug_in_cutscene_view,
};
