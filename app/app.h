/* Shared by the program's entry, the launcher and the game session. */
#ifndef ZOHAR_APP_H
#define ZOHAR_APP_H

#include "input_options.h"

#include "zohar/zcfg.h"
#include "zohar/zgame.h"

#include <string>
#include <vector>

struct AppArgs {
    std::string game;            /* id of the game to run, empty for the launcher */
    std::string pack;            /* main pack to mount instead of the one in the data folder */
    std::string backend;         /* graphics backend name, empty for the setting */
    int frame_limit = 0;         /* stop after this many frames and check the run */
    bool overlay = false;        /* open with the debug overlay shown */
    bool hidden = false;         /* do not show the window (automated runs) */
    bool no_present = false;     /* draw every frame but present none (measuring the throughput) */
    int launcher_frames = 0;     /* show the launcher for this many frames, then check and quit */
    std::string launcher_open;   /* the launcher's screen at the start, by name (--launcher-open) */
    bool settings_page = false;    /* open the settings over the game at the start (--overlay-settings) */
    std::string settings_category; /* at this category */
    std::string achievements_dump;     /* the achievement set's definitions are written to this file (--achievements-dump) */
    bool from_launcher = false;    /* the launcher started this session (--from-launcher) */
    /* Captures of the game target, PPM or PNG by the extension. A %d in the path (or %05d and
     * the like) becomes the frame number. */
    std::string capture_path;
    int capture_frame = -1;             /* the frame of a single capture, -1 when not given */
    int capture_every = 0;              /* a capture every this many frames, 0 for none */
    std::vector<int> capture_frames;    /* listed frames to capture */
    int skip_render_until = 0;          /* hidden runs: skip GPU drawing before this frame */
    std::string data_dir;               /* root of the user folders, empty for the system's */
    std::string replay;                 /* input recording (.zrec) to play instead of the devices */
    bool step = false;                  /* deterministic run: the frame clock steps, nothing waits for the wall clock */
    std::string audio_out;              /* with step: write the mixed sound to this WAV file */
    std::string overlay_panels;         /* panels open at the start, by words of their names (implies --overlay) */
    std::string script_break;           /* the game's debugger stops at this script method */
    bool capture_window = false;        /* captures hold the window (with the overlay), not the game picture */
    bool capture_outputs = false;       /* hidden runs: each capture also writes the game target's extra outputs */
    bool state_hash = false;            /* print a hash of the observable state at exit */
    bool replay_every_frame = false;    /* a replayed recording has a record per rendered frame */
    std::string picture_hashes;         /* a file that gets one line per frame: frames, logic frames, picture hash */
    std::vector<std::string> game_args; /* the game's own arguments, KEY=VALUE (--game-arg) */
    std::string report;                 /* the game writes what the run met to this file at exit */
    bool float_trap = false;            /* report the float operations that differ from the console's */
    bool no_input = false;              /* the game sees the pads at rest for the whole run */
    std::vector<std::string> settings;  /* KEY=VALUE settings for this run only (--set and the display options) */
    std::vector<std::string> mods;      /* mods mounted above the active ones for this run (--mod) */
    int stats_every = 0;                /* a statistics line in the log every this many seconds, 0 for none */
    std::vector<std::string> debug_actions; /* debug action requests queued at the start (--debug-action) */
    std::string debug_layout;         /* the debug panels' layout file, also in a hidden run (--debug-layout) */
    /* Start data of a program the game's code does not follow (--start-unsupported, for experts). */
    bool start_unsupported = false;
    /* The launcher's update check (update.h): none at this start even when it is on (--no-update-check),
     * and a file in place of GitHub for tests (--update-source). */
    bool no_update_check = false;
    std::string update_source;
};

/* The game modules linked into the program. */
const std::vector<const ZGameModule *> &app_games();
const ZGameModule *app_find_game(const std::string &id);
/* The game modules as the input options know them: each may choose its control profile. */
std::vector<InputGame> app_input_games();
/* Where a game's main pack is expected: custom files.data.<id> when set in settings,
 * otherwise <user data>/<id>/<pack name>. */
std::string app_pack_path(const ZGameModule *game, const ZcfgRegistry *settings = nullptr);

int app_run_session(const AppArgs &args);
int app_run_launcher(const AppArgs &args);

#endif
