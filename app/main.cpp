/* Program entry: the launcher, or one game session when a game is named. */
#include "app.h"
#include "autosave.h"
#include "debug_wiring.h"
#include "audio_options.h"
#include "achievement_options.h"
#include "data_folder.h"
#include "display.h"
#include "field_options.h"
#include "input_options.h"
#include "mods.h"
#include "texture_dump.h"
#include "speed_control.h"
#include "ui_strings.h"
#include "update_options.h"

#include "x1_module.h"
#include "x2_module.h"
#include "x3_module.h"
#include "zohar/zcfg.h"
#include "zohar/zdbg.h"
#include "zohar/zi.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef __ANDROID__
/* On Android the program is the library libmain.so, and the activity of the platform library's Java
 * part calls its main under the name SDL_main, which this header gives it. */
#include <SDL3/SDL_main.h>
#endif

const std::vector<const ZGameModule *> &app_games() {
    static const std::vector<const ZGameModule *> games = {&x1_game_module, &x2_game_module, &x3_game_module};
    return games;
}

std::vector<InputGame> app_input_games() {
    std::vector<InputGame> games;
    for (const ZGameModule *game : app_games())
        games.push_back({game->id, game->label});
    return games;
}

const ZGameModule *app_find_game(const std::string &id) {
    for (const ZGameModule *game : app_games()) {
        if (id == game->id)
            return game;
    }
    return nullptr;
}

std::string app_pack_path(const ZGameModule *game, const ZcfgRegistry *settings) {
    return data_folder_pack_path(game, settings);
}

namespace {

/* Every interface string of the program, the descriptions of every game's options included, for
 * --strings and --check-language. */
void register_all_strings() {
    ui_strings_register();
    ZcfgRegistry *r = zcfg_registry_create();
    DisplayOptions display;
    display_register_options(r, &display);
    AudioOptions audio;
    audio_register_options(r, &audio);
    UiOptions ui;
    ui_register_options(r, &ui);
    InputOptions input;
    input_register_options(r, nullptr, &input, app_input_games());
    input_profile_options(&input, "pad-0000-0000"); /* a model's options, whose words every model shares */
    SpeedOptions speed;
    speed_register_options(r, &speed);
    std::vector<std::string> game_ids;
    for (const ZGameModule *game : app_games())
        game_ids.push_back(game->id);
    mods_register_options(r, game_ids);
    data_folder_register_options(r, game_ids);
    texture_dump_register_option(r);
    DebugOptions debug;
    debug_register_options(r, &debug);
    AutosaveOptions autosave;
    autosave_register_options(r, &autosave);
    FieldOptions field;
    field_register_options(r, &field);
    AchievementOptions achievements;
    achievement_register_options(r, &achievements);
    UpdateOptions update;
    update_register_options(r, &update);
    for (const ZGameModule *game : app_games()) {
        if (game->register_options)
            game->register_options(r);
        zi_set_actions(game->input_actions, game->input_action_count);
        ui_register_option_strings(r);
    }
    zcfg_registry_destroy(r); /* the strings were copied */
}

/* The display options that have a switch of their own, by switch. */
const char *display_option_key(const char *flag) {
    static const char *const kFlags[][2] = {
        {"--window-mode", "video.window_mode"},
        {"--display", "video.display"},
        {"--vsync", "video.vsync"},
        {"--field-rate", "video.field_rate"},
        {"--scale", "video.scale"},
        {"--integer-aspect", "video.integer_aspect"},
        {"--filter", "video.filter"},
        {"--line-blend", "video.line_blend"},
        {"--resolution", "video.resolution"},
    };
    for (const auto &entry : kFlags) {
        if (!std::strcmp(flag, entry[0]))
            return entry[1];
    }
    return nullptr;
}

const char kHelp[] = "Usage: zohar [options]\n"
                     "Without --game the launcher opens.\n"
                     "\n"
                     "  --game ID              run the game ID (x1, x2, x3) instead of the launcher\n"
                     "  --pack FILE            mount this main pack instead of the one in the data folder\n"
                     "  --start-unsupported    start the game from data of a release whose program the game's\n"
                     "                         code does not follow (a Japanese disc, for one), which is\n"
                     "                         otherwise refused: for experts, the game may fail\n"
                     "  --data-dir DIR         root of the user folders (settings, saves, data)\n"
                     "  --backend NAME         graphics backend: default, vulkan, metal, dx12\n"
                     "  --overlay              open with the debug overlay shown (F1 toggles it)\n"
                     "  --overlay-panels LIST  open the panels whose names contain a word of LIST (comma separated,\n"
                     "                         for example scene,script,audio,flags) and show the overlay\n"
                     "  --script-break NAME    stop the game's script machine in the method NAME or Class.NAME\n"
                     "  --debug-action LINE    queue a debug action, as the overlay's console takes it, for example\n"
                     "                         --debug-action \"@ready base.note text=here\". \"@N\" first waits for\n"
                     "                         logic frame N, \"@ready\" until the action can run. May be given\n"
                     "                         several times; the results go to the log (channel debug.action).\n"
                     "                         An action that changes the game does not need debug.tester_tools\n"
                     "                         here. A line that is not valid ends the run with an error\n"
                     "  --debug-layout FILE    keep the places of the debug panels and which are open in FILE,\n"
                     "                         also in a hidden run (by default a session with a visible window\n"
                     "                         keeps them in debug_layout.ini beside the settings)\n"
                     "  --log CHANNEL=LEVEL    the level a log channel writes from (trace, debug, info, warn,\n"
                     "                         error, off), several separated by commas, * for every channel\n"
                     "                         that exists then. The log of each run is also written to\n"
                     "                         logs/zohar.log in the data folder (logs/launcher.log for the\n"
                     "                         launcher), and the three before it are kept as zohar.1.log and on\n"
                     "  --capture-window       captures hold the whole window with the overlay, not only the game\n"
                     "                         picture\n"
                     "  --hidden               do not show the window\n"
                     "  --no-present           draw every frame without presenting it, as for a covered\n"
                     "                         window (to measure what the program draws a second)\n"
                     "  --frames N             stop after N frames and check the run: the exit status is an\n"
                     "                         error when fewer frames ran or graphics errors were counted\n"
                     "  --launcher-frames N    show the launcher for N frames, then check and quit (with\n"
                     "                         --capture FILE.png the window is written at the end)\n"
                     "  --launcher-open LIST   the launcher's screen shown at the start: settings[=CATEGORY]\n"
                     "                         (display, graphics, sound, controls, gameplay, saves,\n"
                     "                         advanced), mods[=GAME], or a page of the settings: saves,\n"
                     "                         controls, about. window=WxH gives the window that size,\n"
                     "                         episode=ID selects that episode in the list.\n"
                     "                         convert=DISC converts that disc image into the data of\n"
                     "                         the game it belongs to (with game=ID: for that game, which\n"
                     "                         refuses a disc of another), and render[=ID] builds the\n"
                     "                         render pack of that game (the first game with a main\n"
                     "                         pack) from its packs; both then quit with the outcome as\n"
                     "                         the exit status (also with --hidden). Tests of the mods:\n"
                     "                         add=PATH adds that mod folder or pack as if the system's\n"
                     "                         chooser had returned it, remove=ID asks to remove that\n"
                     "                         mod, yes answers the question that follows with Replace\n"
                     "                         or Remove\n"
                     "  --no-update-check      do not look for a new release when the launcher opens, even\n"
                     "                         with the setting launcher.check_updates on\n"
                     "  --update-source FILE   tests of the update check: FILE's first line is taken as the\n"
                     "                         address GitHub's latest release redirects to\n"
                     "  --overlay-settings L   open the settings over the game at the start (Escape or a gamepad's\n"
                     "                         guide button opens and closes them) at the category L: display,\n"
                     "                         graphics, sound, controls, gameplay, saves, advanced, an older\n"
                     "                         word (audio, input, game, ui, video, files, debug, speed), or -\n"
                     "  --strings              print every interface string with its English text, as a language\n"
                     "                         file to start a translation from, and quit\n"
                     "  --check-language FILE  list the keys a language file lacks and those the program does\n"
                     "                         not have, and the texts it cannot use, and quit (status 1 when any)\n"
                     "  --replay FILE          play an input recording (.zrec) instead of the devices\n"
                     "  --step                 deterministic run: every frame is on time and nothing waits for\n"
                     "                         the wall clock, so a hidden run goes as fast as it can. The sound\n"
                     "                         is mixed one frame's worth per frame and not played, file reads\n"
                     "                         finish at their first poll and the date is fixed\n"
                     "  --audio-out FILE.wav   with --step: write the mixed sound to a WAV file\n"
                     "  --capture FILE         write the game picture to FILE, PPM or PNG by the extension.\n"
                     "                         A %d in FILE (or %05d and the like) becomes the frame number\n"
                     "  --capture-frame N      the frame of a single capture (0 for the first)\n"
                     "  --capture-every N      a capture every N frames\n"
                     "  --capture-frames A,B   captures of the listed frames\n"
                     "  --capture-outputs      hidden runs: each capture also writes a picture of each extra\n"
                     "                         output of the game target beside it: NAME.motion.png (red and\n"
                     "                         green 128 plus 8 per pixel of motion in x and y, blue 128),\n"
                     "                         NAME.normal.png (the world normal's x, y, z from -1 to 1 as 0\n"
                     "                         to 254, black for none), NAME.base.png (the color before\n"
                     "                         light), NAME.id.png (a color per object, black for none)\n"
                     "  --replay-every-frame   with --replay and a frame rate above the game's: take a record of the\n"
                     "                         recording on every rendered frame, not once per logic frame, to\n"
                     "                         replay presses made between two logic frames\n"
                     "  --picture-hashes FILE  write one line per frame to FILE: the frames drawn, the logic frames\n"
                     "                         a hash of the game picture and the mean of its colour bytes, to\n"
                     "                         find where two runs part, which frames repeat the picture before\n"
                     "                         them and how fast a fade goes\n"
                     "  --state-hash           print at exit one line with the frame count, a hash of the last\n"
                     "                         picture and a hash of the game memory, to compare runs\n"
                     "  --game-arg KEY=VALUE   an argument for the game itself, may be given several times (the\n"
                     "                         arguments of each game are listed below)\n"
                     "  --report FILE.json     at exit write to FILE what the run met, as one JSON object:\n"
                     "                         assertion reports, problems, stand-ins and missing parts that\n"
                     "                         were reached, warnings of the log, debug actions that ran, what\n"
                     "                         the last frame drew, and the game's own section\n"
                     "  --float-trap           report every float operation of the game that divides by zero or\n"
                     "                         makes a not-a-number, with its place (the report's float_trap;\n"
                     "                         Linux on x86-64, in a build with ZOHAR_FLOAT_TRAP)\n"
                     "  --no-input             the game sees the pads at rest for the whole run\n"
                     "  --stats-every SECONDS  write a statistics line to the log every SECONDS of wall time:\n"
                     "                         the time between frames, the work time of the frames (average,\n"
                     "                         median, 99th percentile, longest), the processor time, the\n"
                     "                         resident and the game memory, the draws and uploads per frame,\n"
                     "                         the pack reads (count, KiB read and expanded, expand-ms and\n"
                     "                         read-ms: the time spent expanding and in pack reads as a\n"
                     "                         whole, summed over threads) and the game's own counters\n"
                     "  --set KEY=VALUE        a setting for this run only, not written to the settings file,\n"
                     "                         for example --set video.scale=integer. May be given several times\n"
                     "  --mod PATH             mount a mod (a folder or a pack with a mod.toml) for this run, above\n"
                     "                         the active mods of the setting files.mods.GAME. May be given\n"
                     "                         several times, the last one on top\n"
                     "  --dump-textures DIR    write every image the game makes from the twins' pixels below DIR,\n"
                     "                         once each, as textures/PATH/NN.png (the file the image comes from\n"
                     "                         and its number) with an index.txt in each folder (the setting\n"
                     "                         files.dump_textures for this run)\n"
                     "\n"
                     "Display settings for this run only (the settings file describes each):\n"
                     "  --window-mode M        windowed, borderless or exclusive (video.window_mode)\n"
                     "  --window-size WxH      size of the window in the windowed mode\n"
                     "  --display N            the display for full screen and new windows, -1 the primary\n"
                     "  --vsync M              off, on or adaptive (video.vsync)\n"
                     "  --field-rate R         console (59.94 fields per second) or 60 (video.field_rate)\n"
                     "  --scale M              fit, integer, square-pixels or stretch (video.scale)\n"
                     "  --integer-aspect A     4:3, square, 640x448 or whole-pair (video.integer_aspect)\n"
                     "  --filter F             nearest, linear or sharp (video.filter)\n"
                     "  --line-blend M         game, off or on (video.line_blend)\n"
                     "  --resolution R         internal resolution: 240p, original, 480p, 720p, 1080p, 1440p, 4k\n"
                     "                         or window (video.resolution)\n"
                     "  --achievements-dump FILE\n"
                     "                         with achievements on, write the definitions of the disc's\n"
                     "                         achievement set to FILE when it loads (for developers)\n"
                     "  --help                 show this text\n"
                     "\n"
                     "Example of a fast check of a recording:\n"
                     "  zohar --game x1 --pack out/x1/main.zpk --data-dir /tmp/run --hidden --step --frames 8000\n"
                     "        --replay run.zrec --capture /tmp/run/f%05d.png --capture-every 200 --state-hash\n";

} // namespace

int main(int argc, char **argv) {
    zp_attach_console();
    zlog_add_console_sink();
    AppArgs args;
    for (int i = 1; i < argc; i++) {
        auto value = [&]() -> const char * { return i + 1 < argc ? argv[++i] : ""; };
        if (!std::strcmp(argv[i], "--game"))
            args.game = value();
        else if (!std::strcmp(argv[i], "--pack"))
            args.pack = value();
        else if (!std::strcmp(argv[i], "--start-unsupported"))
            args.start_unsupported = true;
        else if (!std::strcmp(argv[i], "--backend"))
            args.backend = value();
        else if (!std::strcmp(argv[i], "--frames"))
            args.frame_limit = std::atoi(value());
        else if (!std::strcmp(argv[i], "--data-dir")) {
            args.data_dir = value();
            zp_set_data_root(args.data_dir.c_str());
        } else if (!std::strcmp(argv[i], "--launcher-frames"))
            args.launcher_frames = std::atoi(value());
        else if (!std::strcmp(argv[i], "--launcher-open"))
            args.launcher_open = value();
        else if (!std::strcmp(argv[i], "--from-launcher")) /* the launcher's own, not in the help */
            args.from_launcher = true;
        else if (!std::strcmp(argv[i], "--no-update-check"))
            args.no_update_check = true;
        else if (!std::strcmp(argv[i], "--update-source"))
            args.update_source = value();
        else if (!std::strcmp(argv[i], "--overlay-settings")) {
            args.settings_page = true;
            args.settings_category = value();
        } else if (!std::strcmp(argv[i], "--strings")) {
            register_all_strings();
            ui_print_template();
            return 0;
        } else if (!std::strcmp(argv[i], "--check-language")) {
            const char *path = value();
            register_all_strings();
            return ui_check_language_file(path) == 0 ? 0 : 1;
        } else if (!std::strcmp(argv[i], "--capture"))
            args.capture_path = value();
        else if (!std::strcmp(argv[i], "--capture-frame"))
            args.capture_frame = std::atoi(value());
        else if (!std::strcmp(argv[i], "--skip-render-until"))
            args.skip_render_until = std::atoi(value());
        else if (!std::strcmp(argv[i], "--overlay"))
            args.overlay = true;
        else if (!std::strcmp(argv[i], "--overlay-panels")) {
            args.overlay_panels = value();
            args.overlay = true;
        } else if (!std::strcmp(argv[i], "--debug-layout"))
            args.debug_layout = value();
        else if (!std::strcmp(argv[i], "--debug-action"))
            args.debug_actions.push_back(value());
        else if (!std::strcmp(argv[i], "--log")) {
            const char *levels = value();
            if (zlog_apply_levels(levels) != Z_OK)
                std::fprintf(stderr, "--log '%s' is not CHANNEL=LEVEL[,CHANNEL=LEVEL...], see --help\n", levels);
        } else if (!std::strcmp(argv[i], "--script-break"))
            args.script_break = value();
        else if (!std::strcmp(argv[i], "--capture-window"))
            args.capture_window = true;
        else if (!std::strcmp(argv[i], "--capture-outputs"))
            args.capture_outputs = true;
        else if (!std::strcmp(argv[i], "--hidden"))
            args.hidden = true;
        else if (!std::strcmp(argv[i], "--no-present"))
            args.no_present = true;
#ifdef __ANDROID__
        else if (!std::strcmp(argv[i], "--env")) {
            /* An app is started without an environment: --env ZOHAR_NAME=VALUE stands in for the switches the
             * renderer reads from it. No other names. */
            const std::string entry = value();
            const size_t eq = entry.find('=');
            if (entry.rfind("ZOHAR_", 0) == 0 && eq != std::string::npos)
                setenv(entry.substr(0, eq).c_str(), entry.c_str() + eq + 1, 1);
        }
#endif
        else if (!std::strcmp(argv[i], "--replay"))
            args.replay = value();
        else if (!std::strcmp(argv[i], "--capture-every"))
            args.capture_every = std::atoi(value());
        else if (!std::strcmp(argv[i], "--capture-frames")) {
            const char *list = value();
            while (*list) {
                char *end = nullptr;
                long frame = std::strtol(list, &end, 10);
                if (end == list)
                    break;
                args.capture_frames.push_back(static_cast<int>(frame));
                list = *end == ',' ? end + 1 : end;
            }
        } else if (!std::strcmp(argv[i], "--step"))
            args.step = true;
        else if (!std::strcmp(argv[i], "--audio-out"))
            args.audio_out = value();
        else if (!std::strcmp(argv[i], "--state-hash"))
            args.state_hash = true;
        else if (!std::strcmp(argv[i], "--replay-every-frame"))
            args.replay_every_frame = true;
        else if (!std::strcmp(argv[i], "--picture-hashes"))
            args.picture_hashes = value();
        else if (!std::strcmp(argv[i], "--game-arg"))
            args.game_args.push_back(value());
        else if (!std::strcmp(argv[i], "--report"))
            args.report = value();
        else if (!std::strcmp(argv[i], "--float-trap"))
            args.float_trap = true;
        else if (!std::strcmp(argv[i], "--no-input"))
            args.no_input = true;
        else if (!std::strcmp(argv[i], "--stats-every"))
            args.stats_every = std::max(0, std::atoi(value()));
        else if (!std::strcmp(argv[i], "--set"))
            args.settings.push_back(value());
        else if (!std::strcmp(argv[i], "--mod"))
            args.mods.push_back(value());
        else if (!std::strcmp(argv[i], "--dump-textures"))
            args.settings.push_back(std::string("files.dump_textures=") + value());
        else if (!std::strcmp(argv[i], "--window-size")) {
            std::string size = value();
            size_t x = size.find_first_of("xX");
            args.settings.push_back("video.window_width=" + size.substr(0, x));
            args.settings.push_back("video.window_height=" + (x == std::string::npos ? "" : size.substr(x + 1)));
        } else if (const char *key = display_option_key(argv[i]))
            args.settings.push_back(std::string(key) + "=" + value());
        else if (!std::strcmp(argv[i], "--achievements-dump"))
            args.achievements_dump = value();
        else if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h")) {
            std::fputs(kHelp, stdout);
            for (const ZGameModule *game : app_games()) {
                if (game->argument_help)
                    std::printf("\nArguments of the game %s (--game-arg):\n%s", game->id, game->argument_help);
            }
            return 0;
        } else
            std::fprintf(stderr, "unknown option '%s' is ignored, see --help\n", argv[i]);
    }
    const int status = args.game.empty() ? app_run_launcher(args) : app_run_session(args);
    zp_report_exit_status(status);
    return status;
}
