/* The launcher: lists the games of the program, converts a disc into a game's data and
 * starts a session in a new process. */
#include "achievement_account.h"
#include "achievement_options.h"
#include "achievements_module.h"
#include "app.h"
#include "autosave.h"
#include "conversion.h"
#include "debug_wiring.h"
#include "disc_choice.h"
#include "game_files.h"
#include "problem_report.h"
#include "audio_options.h"
#include "data_folder.h"
#include "display.h"
#include "field_options.h"
#include "input_options.h"
#include "launcher_art.h"
#include "ui_art.h"
#include "launcher_home.h"
#include "launcher_mods.h"
#include "mods.h"
#include "path_pick.h"
#include "program_controls.h"
#include "mods_rows.h"
#include "perf_stats.h"
#include "saves_pick.h"
#include "settings_rows.h"
#include "settings_autosave.h"
#include "speed_control.h"
#include "texture_dump.h"
#include "ui_strings.h"
#include "update.h"
#include "update_options.h"

#include "zohar/zcfg.h"
#include "zohar/zd.h"
#include "zohar/zi.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zstr.h"
#include "zohar/zr.h"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace {

const char *const kPiedPiperUrl = "https://cyclonefox.itch.io/xenosaga-pied-piper";

/* A conversion on its own thread: a disc into a game's data, or the render pack alone. One runs
 * at a time. */
struct Conversion {
    std::thread thread;
    std::atomic<bool> running{false}, cancel{false};
    std::atomic<uint64_t> bytes_done{0}, bytes_total{0};
    std::atomic<int> art_picture{0}, art_pictures{0}; /* the stage "art": the picture drawn, of how many */
    std::mutex mutex;
    std::string stage;
    const ZGameModule *game = nullptr; /* the game whose data it makes, null until the disc says it */
    int disc = -1;                     /* the disc being converted, -1 while not known */
    /* The outcome of the last run: a key of the strings, its arguments and the converter's own
     * words for a failure, shown after it. */
    std::string message;
    std::vector<std::string> message_args;
    std::string detail;
    bool succeeded = false;
    bool checking = false; /* it reads the packs that are there and writes nothing. The main thread's */
};

/* What the main screen's dialog shows of a game. */
enum SetupView {
    SETUP_VIEW_STEP = 0, /* the step the game is at */
    SETUP_VIEW_DATA,     /* its data: their size, checking and deleting them */
    SETUP_VIEW_DELETE,   /* the question before they are deleted */
    SETUP_VIEW_DEST      /* choosing where converted data are stored */
};

/* The settings screen: every option of the settings file, read when the launcher opens and
 * written at each change. A session started later reads them. */
struct SettingsScreen {
    ZcfgRegistry *registry = nullptr;
    DisplayOptions display;
    AudioOptions audio;
    InputOptions input;
    UiOptions ui;
    UpdateOptions update;
    InputRuntime *input_runtime = nullptr;
    SettingsAutosave *autosave = nullptr;
    std::string path;
};

/* The mods: for each game, those its folder holds, read again when the Mods screen opens, and the
 * conflicts of the enabled ones, worked out again when the list of enabled mods changes. */
struct ModsGame {
    ModsFound found;
    bool scanned = false;
    std::vector<ModsConflictRow> conflicts;
    std::string conflicts_for; /* the enabled ids the conflicts were worked out for */
    bool conflicts_stale = true;
};
/* What a system dialog of the page chose. The dialog's callback may run on another thread, so it
 * only leaves the path here, and the page takes it at its next frame. */
struct ModsDialog {
    std::mutex mutex;
    bool open = false;  /* a dialog is on the screen */
    bool ready = false; /* it ended: path is its choice, empty when cancelled */
    std::string path;
    size_t game = 0;
};
/* What the page waits for besides the user's next click. */
enum ModsStage {
    MODS_STAGE_IDLE = 0,
    MODS_STAGE_ASK_REPLACE, /* the question of replacing an installed mod */
    MODS_STAGE_COPYING,     /* a mod is being copied on a thread of its own */
    MODS_STAGE_ASK_REMOVE,  /* the question of deleting an installed mod */
    MODS_STAGE_ASK_KIND     /* the Mods screen's question of a folder or a pack */
};
struct ModsScreen {
    std::vector<std::unique_ptr<ModsGame>> games; /* in the order of app_games() */
    std::string message;
    bool failed = false; /* the message says what went wrong: the Mods screen shows it in a dialog */
    /* Heap-allocated so an async OS dialog callback never use-after-frees on launcher exit. */
    ModsDialog *dialog = new ModsDialog;
    int stage = MODS_STAGE_IDLE;
    size_t stage_game = 0; /* the game the stage is about */
    ModsAddPlan plan;      /* the mod being added */
    std::unique_ptr<ModsAddJob> job;
    std::string remove_path, remove_id, remove_name; /* the mod the user asked to delete */
    /* A test only: --launcher-open add=PATH adds that path as if the dialog had chosen it,
     * remove=ID asks to remove the mod with that id, and yes answers a question with its yes
     * button (Replace, Remove). */
    std::string test_add, test_remove;
    bool test_yes = false;
};

/* A disc or save folder chosen in the system's dialog, whose callback may run on another thread. */
enum SetupPickKind { SETUP_PICK_DISC = 0, SETUP_PICK_DEST };
struct SetupPick {
    std::mutex mutex;
    bool open = false;  /* the dialog is on the screen */
    bool ready = false; /* it ended: path is its choice, empty when cancelled */
    SetupPickKind kind = SETUP_PICK_DISC;
    std::string path;
    size_t game = 0; /* the game it was opened for */
};
/* Which disc a chosen path is, read on a thread of its own. The results are the main thread's once
 * running is false. */
struct SetupCheck {
    std::thread thread;
    std::atomic<bool> running{false}, cancel{false}; /* cancel: the player went back, or the launcher ends */
    bool started = false; /* running, or its results not taken yet */
    size_t game = 0;
    bool any_game = false; /* chosen for a launcher that ended meanwhile: the disc tells which game it is for */
    std::string path;
    bool readable = false;
    bool packed = false; /* not readable: a packed file (DiscMatch.packed) */
    int open_error = Z_OK;
    uint64_t partial = 0; /* the size of a packed image of which only the beginning was read (DiscMatch.partial) */
    int owner = -1;       /* the game the disc is of, -1 for none */
    ZGameDiscIdentity identity = {};
};
/* Setting a game up from the main screen: the discs chosen for each game, by its index in
 * app_games(), and the dialog that asks for them and converts them. */
struct SetupScreen {
    std::vector<std::vector<std::string>> chosen; /* the path of each disc, empty for none (disc_choice.h) */
    std::vector<std::vector<DiscLook>> looks;     /* and whether it is there now */
    bool open = false;                            /* the dialog shows */
    size_t game = 0;                              /* for this game */
    std::string message;                          /* what went wrong in the last step, or a warning */
    std::string good; /* the last message that says something went well: shown as such while it is the message */
    std::string notice;                           /* what the discs converted one after the other had to say */
    bool converting = false;                      /* a conversion started here has not been reported */
    size_t converting_game = 0;
    SetupView view = SETUP_VIEW_STEP;
    SetupView dest_return = SETUP_VIEW_STEP; /* view to return to after SETUP_VIEW_DEST */
    std::vector<uint64_t> bytes; /* the size of each game's converted data (game_files.h) */
    uint64_t bytes_free = 0;     /* on the drive of the dialog's game, 0 when not known */
    int64_t test_free = -1;      /* tests only, --launcher-open free=BYTES: the room a conversion finds */
    int waiting_before = 0; /* the discs that waited when the last one was started */
    /* Heap-allocated so an async OS dialog callback never use-after-frees on launcher exit. */
    SetupPick *pick = new SetupPick;
    SetupCheck check;
};

/* The picture of an episode's main screen (launcher_art.h), drawn in the background when the data are
 * there and the picture is missing or of an older recipe. A conversion draws it itself, in its dialog. */
struct ArtJob {
    std::thread thread;
    std::atomic<bool> running{false};
    std::atomic<bool> stop{false};
    std::vector<std::vector<bool>> tried; /* by game and picture: drawn once since the start, done or not */
    bool compressed = false;              /* the pictures drawn before were given compressed copies */
    const char *waiting = nullptr;        /* why the drawing waits, logged once when it changes */
    std::vector<std::string> pictures; /* by game: the picture to show, "" for none */
    std::vector<int> shown;            /* and its recipe */
    std::vector<std::vector<HomeArt>> all; /* every drawn picture of each game, for the turn of pictures */
    std::vector<uint64_t> stamps;      /* and when it was written */
};

struct Launcher {
    ZpWindow *window = nullptr;
    ZrContext *render = nullptr;
    AppArgs args;
    Conversion conversion;
    ArtJob art;
    /* What of each game's data is there, read again after a conversion and every few seconds. */
    std::vector<GameDataState> data;
    uint64_t data_read_ns = 0;
    bool data_stale = false; /* a conversion ran since the data were read */
    bool play_requested = false;
    bool layer_started = false; /* the generated layer of the mods of play_game is being looked for */
    const ZGameModule *play_game = nullptr;
    /* The game that plays now, in a process of its own. The launcher's window is hidden meanwhile, but not
     * for a game that lacks a disc: the one it waits for can be converted from here. */
    ZpProcess *session = nullptr;
    uint64_t session_ns = 0;     /* when it was started */
    bool hide_for_game = false;  /* the window is to be hidden once the game's is there */
    bool hidden_for_game = false;
    bool quit = false;
    int log = 0;
    SavesScreen saves;
    int typing = ZP_TYPING_NONE; /* the text that the system gives as it is typed, for the field of a dialog */
    std::string notice, notice_title; /* what went wrong on the settings screen, in its dialog until it is closed */
    bool unsaved_told = false; /* that the settings cannot be written, once until they can */
    /* Tests only: --launcher-open mouse=XxY holds the pointer at that point of the window, so that
     * a hidden run's picture shows what the pointer's hover does. */
    float test_mouse_x = -1.0f, test_mouse_y = -1.0f;
    bool test_click = false; /* click=XxY: and clicks there once, on the main screen */
    ModsScreen mods;
    SettingsScreen settings;
    int frames = 0;                  /* drawn so far */
    int width = 0, height = 0;       /* of the window, in pixels, as it was last drawn */
    uint64_t drawn_ns = 0;           /* when that was */
    uint64_t memory_checked_ns = 0;  /* watch_memory */
    uint64_t memory_limit_mib = 512; /* the size that watch_memory reports next */
    /* A conversion asked for on the command line (--launcher-open convert=DISC or render): the
     * launcher shows its progress alone and quits when it ends, with its outcome as the exit status. */
    bool automatic = false;
    /* The launcher's screens. Null only for an automatic conversion, when their files are missing. */
    LauncherHome *home = nullptr;
    SetupScreen setup;
    /* Heap-allocated so an async OS dialog callback never use-after-frees on launcher exit. */
    PathPick *path_pick = new PathPick;
    ProgramControls *controls = nullptr; /* only Window mode does something here */
    bool capturing = false;              /* the event being handled is one of a binding's capture */
    int open_episode = -1;               /* --launcher-open episode=ID: selected once the list is there */
    bool pied_piper_prompt = false;      /* the question before the fan recreation's page is opened */
    std::string display;                 /* display_setting as the window followed it last */
    bool always_fullscreen = false;      /* there is no desktop to have a window on */
    /* The look for a new release (update.h), null when it is off for this start. */
    Updater *updater = nullptr;
    bool update_shown = false;    /* its dialog was on the screen at the last frame */
    bool update_answered = false; /* the last check's dialog was closed */
    bool update_manual = false;   /* the last check was asked for on the Settings screen */
};

/* The game's data folder, where its packs are. */
std::string game_folder(const Launcher *l, const ZGameModule *game) {
    return data_folder_resolve(game, l ? l->settings.registry : nullptr);
}

std::string game_pack_path(const Launcher *l, const ZGameModule *game) {
    return app_pack_path(game, l ? l->settings.registry : nullptr);
}

std::vector<const ZGameConverter *> game_converters() {
    std::vector<const ZGameConverter *> converters;
    for (const ZGameModule *game : app_games())
        converters.push_back(game->converter);
    return converters;
}

/* "Disc 2": discs are named by their number in the interface. */
std::string disc_name(int disc) {
    return ui_format("launcher.disc_number", {std::to_string(disc + 1)});
}

/* The text of a key with {1}, {2} and on replaced by the arguments. */
std::string message_text(const std::string &key, const std::vector<std::string> &args) {
    return ui_format(key.c_str(), args);
}

/* Reads again what of each game's data is there: after a conversion, at the start and every few
 * seconds, for packs that were put in place by hand. Returns whether it read them. */
bool read_data_state(Launcher *l, bool now) {
    const uint64_t t = zp_time_ns();
    if (l->data_stale && !l->conversion.running.load()) {
        l->data_stale = false;
        now = true;
    }
    if (!now && l->data_read_ns != 0 && t - l->data_read_ns < 3000000000ull)
        return false;
    l->data_read_ns = t;
    l->data.clear();
    l->art.pictures.clear();
    l->art.stamps.clear();
    l->art.shown.clear();
    l->art.all.clear();
    for (const ZGameModule *game : app_games()) {
        const std::string folder = game_folder(l, game);
        l->data.push_back(game_data_state(game, folder));
        /* The picture is shown only once it is whole: art_draw writes its note last. */
        const int shown = art_shown(game, folder);
        const bool art = shown >= 0;
        const std::string picture = art ? art_picture_path(folder, shown) : std::string();
        std::error_code ec;
        const auto written = art ? std::filesystem::last_write_time(
                                       std::filesystem::path(std::u8string(picture.begin(), picture.end())), ec)
                                 : std::filesystem::file_time_type();
        l->art.shown.push_back(shown);
        l->art.pictures.push_back(picture);
        l->art.stamps.push_back(static_cast<uint64_t>(written.time_since_epoch().count()));
        std::vector<HomeArt> all;
        for (int k = 0; art && k < art_count(game); k++)
            if (art_current(game, folder, k))
                all.push_back({art_picture_path(folder, k), art_recipe(game, k)->shift, art_recipe(game, k)->keep});
        l->art.all.push_back(std::move(all));
    }
    return true;
}

/* Whether a picture's scene has its converted disc (and render packs) ready to be drawn. Never on Android: a
 * second run of the program draws the pictures (art_draw_batch), and an app there cannot start itself again. */
bool art_recipe_ready(const GameDataState &state, const ArtRecipe *r) {
#ifdef __ANDROID__
    return false;
#endif
    if (!r || !state.can_start())
        return false;
    const size_t disc = static_cast<size_t>(std::max(r->disc, 1) - 1);
    return disc < state.discs.size() && state.discs[disc];
}

/* Draws the missing pictures in the background, one at a time, while nothing else runs; each is tried
 * once a start. A game, a conversion or the deletion of the data stop it; what is left is drawn at a
 * later start. */
void art_poll(Launcher *l) {
    ArtJob &a = l->art;
    if (a.thread.joinable() && !a.running.load()) {
        a.thread.join();
        read_data_state(l, true);
    }
    const bool other = l->session || l->play_requested || l->conversion.running.load() || l->automatic;
    const char *waiting = other ? "a game or a conversion runs" : nullptr;
    if (waiting != a.waiting && !l->automatic) {
        zlog_write(l->log, ZLOG_INFO, "artwork: background drawing %s%s", waiting ? "waits: " : "goes on",
                   waiting ? waiting : "");
        a.waiting = waiting;
    }
    if (a.running.load()) {
        if (other)
            a.stop.store(true);
        return;
    }
    if (other || !l->home)
        return;
    const std::vector<const ZGameModule *> &games = app_games();
    a.tried.resize(games.size());
    for (size_t i = 0; i < games.size() && i < l->data.size(); i++) {
        if (!l->data[i].can_start())
            continue;
        a.tried[i].resize(static_cast<size_t>(art_count(games[i])), false);
        for (size_t k = 0; k < a.tried[i].size(); k++) {
            const int index = static_cast<int>(k);
            if (a.tried[i][k] || !art_recipe_ready(l->data[i], art_recipe(games[i], index)))
                continue;
            a.tried[i][k] = true;
            const ZGameModule *game = games[i];
            const std::string folder = game_folder(l, game);
            const std::string pack = game_pack_path(l, game);
            if (art_current(game, folder, index))
                continue;
            std::vector<int> batch = {index};
            const char *scene = art_recipe(game, index)->scene;
            for (size_t m = k + 1; m < a.tried[i].size(); m++) {
                const int other_idx = static_cast<int>(m);
                const ArtRecipe *r = art_recipe(game, other_idx);
                if (!a.tried[i][m] && art_recipe_ready(l->data[i], r) && std::strcmp(r->scene, scene) == 0 &&
                    !art_current(game, folder, other_idx)) {
                    a.tried[i][m] = true;
                    batch.push_back(other_idx);
                }
            }
            zlog_write(l->log, ZLOG_INFO, "artwork: drawing %zu picture(s) of %s in the background", batch.size(),
                       game->id);
            a.stop.store(false);
            a.running.store(true);
            a.thread = std::thread([l, game, folder, pack, batch]() {
                zp_thread_set_name("artwork");
                std::string error;
                art_draw_batch(game, folder, pack, batch, true, [l]() { return l->art.stop.load(); },
                               nullptr, l->log, &error);
                l->art.running.store(false);
            });
            return;
        }
    }
    /* Pictures drawn by an older launcher get their compressed copies (ui_art_compress). */
    if (!a.compressed) {
        a.compressed = true;
        std::vector<std::string> missing;
        for (size_t i = 0; i < games.size(); i++)
            for (int k = 0; k < art_count(games[i]); k++) {
                const std::string folder = game_folder(l, games[i]);
                if (art_current(games[i], folder, k) && !ui_art_compressed(art_picture_path(folder, k)))
                    missing.push_back(art_picture_path(folder, k));
            }
        if (missing.empty())
            return;
        a.stop.store(false);
        a.running.store(true);
        a.thread = std::thread([l, missing]() {
            zp_thread_set_name("artwork");
            for (const std::string &picture : missing)
                if (!l->art.stop.load())
                    ui_art_compress(picture);
            l->art.running.store(false);
        });
    }
}

void art_stop(Launcher *l) {
    l->art.stop.store(true);
    if (l->art.thread.joinable())
        l->art.thread.join();
}

/* A size in MiB or GiB. On Android in MB or GB, as the phone's own settings count: who makes room there reads both. */
std::string size_text(uint64_t bytes) {
    char text[32];
#if defined(__ANDROID__)
    if (bytes >= 1000000000ull)
        std::snprintf(text, sizeof(text), "%.2f GB", static_cast<double>(bytes) / 1e9);
    else
        std::snprintf(text, sizeof(text), "%.0f MB", static_cast<double>(bytes) / 1e6);
    return text;
#endif
    if (bytes >= (1ull << 30))
        std::snprintf(text, sizeof(text), "%.2f GiB", static_cast<double>(bytes) / static_cast<double>(1ull << 30));
    else
        std::snprintf(text, sizeof(text), "%.1f MiB", static_cast<double>(bytes) / static_cast<double>(1ull << 20));
    return text;
}

/* What to say about a file that is no disc for the program. */
const char *refused_file_key(bool packed, int open_error) {
    if (open_error == Z_ERROR_IO || open_error == Z_ERROR_NOT_FOUND)
        return "launcher.convert.unreadable";
    if (!packed)
        return "launcher.convert.not_a_disc";
    return open_error == Z_ERROR_CORRUPT ? "launcher.convert.damaged" : "launcher.convert.packed_file";
}

/* Converts a disc into the data of its game, or with an empty disc path builds the render pack
 * of the game alone. game is the game whose section asked for it, or null for the game the disc
 * belongs to (--launcher-open convert=DISC). The steps are those of app/conversion.h: the disc's
 * packs, a check of each pack written, the render pack when the one there is not current. A
 * stopped conversion continues where it stopped, a stopped build of the render pack starts again
 * from the beginning. */
void convert_thread(Launcher *l, const ZGameModule *game, std::string disc_path,
                    std::vector<std::string> folders_snapshot) {
    auto folder_of = [&](const ZGameModule *target) -> std::string {
        const std::vector<const ZGameModule *> &games = app_games();
        for (size_t i = 0; i < games.size() && i < folders_snapshot.size(); i++) {
            if (games[i] == target)
                return folders_snapshot[i];
        }
        return data_folder_default(target ? target->id : "");
    };
    auto pack_of = [&](const ZGameModule *target) -> std::string {
        const std::string folder = folder_of(target);
        if (folder.empty())
            return target->main_pack;
        const char last = folder.back();
        return (last == '/' || last == '\\') ? folder + target->main_pack : folder + "/" + target->main_pack;
    };
    Conversion &c = l->conversion;
    ConvertControl control;
    control.test_free_bytes = l->setup.test_free;
    control.stop_requested = [&c]() { return c.cancel.load(); };
    control.progress = [&c](const ZGameConvertProgress &p) {
        c.bytes_done.store(p.bytes_done);
        c.bytes_total.store(p.bytes_total);
        std::lock_guard<std::mutex> lock(c.mutex);
        c.stage = p.stage;
    };
    std::string outcome, detail;
    std::vector<std::string> args;
    bool ok = false;
    std::vector<std::string> notices;
    auto finish = [&](const ConvertResult &result, int disc, const ZGameDiscIdentity *identity) {
        switch (result.outcome) {
        case ConvertOutcome::Ready:
            ok = true;
            /* A game of several discs names the disc, the list beside it says which are missing. */
            if (disc >= 0 && game->disc_count > 1) {
                outcome = "launcher.convert.disc_ready";
                args = {disc_name(disc)};
            } else {
                outcome = "launcher.convert.ready";
            }
            /* Data the catalog does not name are untested, and data of another program are
             * converted but not started. */
            if (identity && identity->variant[0] == '\0')
                notices.push_back(ui_text("launcher.convert.untested"));
            if (identity && !identity->supported)
                notices.push_back(message_text("launcher.convert.unsupported", {identity->release}));
            break;
        case ConvertOutcome::Incomplete:
            outcome = "launcher.convert.incomplete";
            args = {disc_name(disc)};
            break;
        case ConvertOutcome::Stopped: outcome = "launcher.convert.stopped"; break;
        case ConvertOutcome::Failed: outcome = "launcher.convert.failed"; break;
        case ConvertOutcome::NotVerified: outcome = "launcher.convert.not_verified"; break;
        case ConvertOutcome::RenderStopped: outcome = "launcher.convert.render_stopped"; break;
        case ConvertOutcome::RenderFailed: outcome = "launcher.convert.render_failed"; break;
        case ConvertOutcome::NoSpace:
            outcome = "launcher.convert.no_space";
            args = {size_text(result.bytes_needed), size_text(result.bytes_free)};
            break;
        case ConvertOutcome::Damaged: outcome = "launcher.convert.damaged"; break;
        }
        if (!ok && result.outcome != ConvertOutcome::Stopped && result.outcome != ConvertOutcome::RenderStopped)
            detail = result.detail;
    };
    if (disc_path.empty()) {
        if (!game) {
            outcome = "launcher.convert.no_game";
        } else {
            std::string folder = folder_of(game);
            finish(build_game_render_pack(game->converter, folder, control), -1, nullptr);
        }
    } else {
        DiscMatch match;
        /* Where a packed image has to be unpacked before the converter comes to the next file: until the disc is
         * recognised, and up to the place where a stopped conversion goes on. */
        match_disc(disc_path, game_converters(), match, false, [&c](uint64_t done, uint64_t total) {
            if (total) {
                c.bytes_done.store(done);
                c.bytes_total.store(total);
                std::lock_guard<std::mutex> lock(c.mutex);
                c.stage = "unpack";
            }
            return !c.cancel.load();
        });
        const ZGameModule *owner = match.game >= 0 ? app_games()[static_cast<size_t>(match.game)] : nullptr;
        if (!game)
            game = owner ? owner : app_games().front();
        {
            std::lock_guard<std::mutex> lock(c.mutex);
            c.game = game;
        }
        if (c.cancel.load()) {
            outcome = "launcher.convert.stopped";
        } else if (!match.disc) {
            outcome = refused_file_key(match.packed, match.open_error);
        } else if (!owner) {
            outcome = "launcher.convert.no_game";
        } else if (owner != game) {
            /* A disc of another game is not converted from this game's section. */
            outcome = "launcher.convert.other_game";
            args = {disc_name(match.identity.disc), owner->label};
        } else {
            {
                std::lock_guard<std::mutex> lock(c.mutex);
                c.disc = match.identity.disc;
            }
            std::string folder = folder_of(game);
            const std::filesystem::path folder_path(std::u8string(folder.begin(), folder.end()));
            std::error_code ec;
            std::filesystem::create_directories(folder_path, ec);
            if (ec || !std::filesystem::is_directory(folder_path, ec)) {
                outcome = "launcher.convert.failed";
                detail = ec ? ec.message() : "cannot create destination folder";
            } else {
                finish(convert_game_disc(match, game->converter, folder, control), match.identity.disc, &match.identity);
            }
        }
    }
    /* Draw the main screen pictures whose disc is converted, while the player waits anyway. They are
     * not needed to play: when one cannot be drawn the screen keeps the others or its plain
     * background. What a stop leaves (or another disc later provides) is drawn in the background. */
    if (ok && game && art_recipe(game) && !c.cancel.load()) {
        const std::string folder = folder_of(game);
        const std::string pack = pack_of(game);
        const GameDataState state = game_data_state(game, folder);
        std::vector<int> missing;
        for (int k = 0; k < art_count(game); k++)
            if (art_recipe_ready(state, art_recipe(game, k)) && !art_current(game, folder, k))
                missing.push_back(k);
        if (!missing.empty()) {
            {
                std::lock_guard<std::mutex> lock(c.mutex);
                c.stage = "art";
            }
            const int count = static_cast<int>(missing.size());
            c.art_pictures.store(count);
            c.bytes_total.store(1000);
            c.bytes_done.store(0);
            /* Group missing pictures that share the same scene so each scene runs once. */
            std::vector<std::vector<int>> batches;
            for (int idx : missing) {
                const char *scene = art_recipe(game, idx)->scene;
                auto it = std::find_if(batches.begin(), batches.end(), [&](const std::vector<int> &b) {
                    return std::strcmp(art_recipe(game, b[0])->scene, scene) == 0;
                });
                if (it != batches.end())
                    it->push_back(idx);
                else
                    batches.push_back({idx});
            }
            int done = 0;
            for (const std::vector<int> &batch : batches) {
                if (c.cancel.load())
                    break;
                const int size = static_cast<int>(batch.size());
                c.art_picture.store(done + 1);
                std::string error;
                art_draw_batch(game, folder, pack, batch, false, [&c]() { return c.cancel.load(); },
                               [&c, done, size, count](float part) {
                                   c.art_picture.store(std::min(done + size, done + 1 + static_cast<int>(part * size)));
                                   c.bytes_done.store(static_cast<uint64_t>((static_cast<float>(done) + part * size) *
                                                                            1000.0f / static_cast<float>(count)));
                               },
                               l->log, &error);
                done += size;
            }
        }
    }
    std::lock_guard<std::mutex> lock(c.mutex);
    c.message = outcome;
    c.message_args = args;
    for (const std::string &notice : notices)
        detail += (detail.empty() ? "" : " ") + notice;
    c.detail = detail;
    c.succeeded = ok;
    c.running.store(false);
}

/* ---- Moving saves in and out, from the settings screen ---- */

const ZGameModule *game_by_id(const std::string &id) {
    for (const ZGameModule *game : app_games())
        if (id == game->id)
            return game;
    return nullptr;
}

/* The program of the game's converted data, whose saves are meant. Returns false without data. */
bool saves_program(const Launcher *l, const ZGameModule *game, std::string *program) {
    for (size_t i = 0; i < app_games().size() && i < l->data.size(); i++) {
        if (app_games()[i] != game || !l->data[i].can_start())
            continue;
        *program = l->data[i].identified ? l->data[i].identity.program : "";
        return true;
    }
    return false;
}

std::vector<SettingsSaves> saves_list(Launcher *l) {
    read_data_state(l, false);
    std::vector<SettingsSaves> list;
    for (const ZGameModule *game : app_games()) {
        if (!game->save_transfer)
            continue;
        SettingsSaves saves;
        saves.id = game->id;
        saves.label = game->label;
        std::string program;
        saves.ready = saves_program(l, game, &program);
        saves.readable = saves.ready && save_files_list(game->save_transfer, program, &saves.slots);
        list.push_back(std::move(saves));
    }
    return list;
}

SavesTarget saves_target(const Launcher *l) {
    SavesTarget target;
    target.program = [l](const ZGameModule *game, std::string *program) { return saves_program(l, game, program); };
    target.main_pack = [l](const ZGameModule *game) { return game_pack_path(l, game); };
    return target;
}

void settings_open(SettingsScreen &screen, int log) {
    char folder[1024];
    if (zp_path(ZP_PATH_CONFIG, folder, sizeof(folder)) == Z_OK)
        screen.path = std::string(folder) + "settings.toml";
    screen.registry = zcfg_registry_create();
    display_register_options(screen.registry, &screen.display);
    audio_register_options(screen.registry, &screen.audio);
    ui_register_options(screen.registry, &screen.ui);
    /* The bindings are named by the controls of the first game. */
    const ZGameModule *first = app_games().front();
    zi_set_actions(first->input_actions, first->input_action_count);
    input_register_options(screen.registry, screen.path.c_str(), &screen.input, app_input_games());
    SpeedOptions speed;
    speed_register_options(screen.registry, &speed);
    std::vector<std::string> game_ids;
    for (const ZGameModule *game : app_games())
        game_ids.push_back(game->id);
    mods_register_options(screen.registry, game_ids);
    data_folder_register_options(screen.registry, game_ids);
    texture_dump_register_option(screen.registry);
    DebugOptions debug;
    debug_register_options(screen.registry, &debug);
    AutosaveOptions autosave;
    autosave_register_options(screen.registry, &autosave);
    FieldOptions field;
    field_register_options(screen.registry, &field);
    AchievementOptions achievements;
    achievement_register_options(screen.registry, &achievements);
    update_register_options(screen.registry, &screen.update);
    /* Every game's options too, so that the screen shows them and writing the file keeps them. */
    for (const ZGameModule *game : app_games()) {
        if (game->register_options)
            game->register_options(screen.registry);
    }
    if (!screen.path.empty())
        zcfg_load(screen.registry, screen.path.c_str());
    /* The input module runs in the launcher for the remapping screen: it knows the gamepads and
     * captures new sources. */
    screen.input_runtime = input_start(&screen.input, log);
    /* Each change is written to the file at once, whichever part of the screen made it. */
    screen.autosave = settings_autosave_start(screen.registry, screen.path);
    ui_register_option_strings(screen.registry);
}

/* A word of --launcher-open, WORD or WORD=VALUE. */
bool open_word(const std::string &list, const std::string &word, std::string *value) {
    size_t at = 0;
    while (at <= list.size()) {
        size_t end = list.find(',', at);
        std::string item = list.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? list.size() + 1 : end + 1;
        size_t eq = item.find('=');
        if (item.substr(0, eq) != word)
            continue;
        if (value)
            *value = eq == std::string::npos ? "" : item.substr(eq + 1);
        return true;
    }
    return false;
}

/* The third-party components, from the index of licenses/ (app/CMakeLists.txt). */
const SettingsComponent kComponents[] = {
#include "about_components.inc"
};

/* Opens a component's folder of licenses beside the program, the whole of them for "". */
void open_licenses(Launcher *l, const std::string &folder) {
    char base[1024];
    std::error_code ec;
    const std::string path =
        zp_path(ZP_PATH_EXECUTABLE, base, sizeof(base)) == Z_OK ? std::string(base) + "licenses/" + folder : "";
    if (!std::filesystem::is_directory(path, ec) || !zp_open_folder(path.c_str())) {
        l->notice_title = ui_text("launcher.about_notices");
        l->notice = ui_format("launcher.about_no_folder", {path});
    }
}

/* The index in app_games() of the game a word names, the first game for another value or no word. */
size_t open_game(const Launcher *l, const char *word) {
    std::string id;
    open_word(l->args.launcher_open, word, &id);
    for (size_t i = 0; i < app_games().size(); i++)
        if (id == app_games()[i]->id)
            return i;
    return 0;
}

/* The words of --launcher-open for pictures and tests, read before the first draw. open_screen follows those
 * that name a screen. */
void apply_open_words(Launcher *l) {
    if (open_word(l->args.launcher_open, "add", &l->mods.test_add) ||
        open_word(l->args.launcher_open, "remove", &l->mods.test_remove)) {
        l->mods.dialog->game = open_game(l, "mods");
        l->mods.test_yes = open_word(l->args.launcher_open, "yes", nullptr);
    }
    std::string mouse;
    if (open_word(l->args.launcher_open, "mouse", &mouse))
        std::sscanf(mouse.c_str(), "%fx%f", &l->test_mouse_x, &l->test_mouse_y);
    if (open_word(l->args.launcher_open, "click", &mouse))
        l->test_click = std::sscanf(mouse.c_str(), "%fx%f", &l->test_mouse_x, &l->test_mouse_y) == 2;
    if (open_word(l->args.launcher_open, "pied_piper", nullptr))
        l->pied_piper_prompt = true;
    std::string room;
    if (open_word(l->args.launcher_open, "free", &room))
        l->setup.test_free = std::atoll(room.c_str());
    std::string setup_game;
    if (open_word(l->args.launcher_open, "setup", &setup_game)) {
        for (size_t i = 0; i < app_games().size(); i++) {
            if (setup_game == app_games()[i]->id) {
                l->setup.open = true;
                l->setup.game = l->setup.pick->game = i;
            }
        }
        if (l->setup.open && !folder_bytes_free(game_folder(l, app_games()[l->setup.game]), l->setup.bytes_free))
            l->setup.bytes_free = 0;
        if (open_word(l->args.launcher_open, "data", nullptr))
            l->setup.view = SETUP_VIEW_DATA;
        std::string dest;
        if (open_word(l->args.launcher_open, "dest", &dest)) {
            l->setup.pick->kind = SETUP_PICK_DEST;
            l->setup.pick->path = dest;
            l->setup.pick->ready = l->setup.pick->open = true;
        } else {
            l->setup.pick->kind = SETUP_PICK_DISC;
            l->setup.pick->ready = l->setup.pick->open = open_word(l->args.launcher_open, "disc", &l->setup.pick->path);
        }
    }
}

void start_conversion(Launcher *l, const ZGameModule *game, std::string disc) {
    art_stop(l);
    Conversion &c = l->conversion;
    if (c.thread.joinable())
        c.thread.join();
    c.checking = false;
    c.cancel.store(false);
    c.bytes_done.store(0);
    c.bytes_total.store(0);
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        c.stage.clear();
        c.game = game;
        c.disc = -1;
        c.message.clear();
        c.message_args.clear();
        c.detail.clear();
    }
    std::vector<std::string> folders_snapshot;
    for (const ZGameModule *known : app_games())
        folders_snapshot.push_back(game_folder(l, known));
    c.running.store(true);
    l->data_stale = true;
    c.thread = std::thread([l, game, disc = std::move(disc), folders_snapshot = std::move(folders_snapshot)]() mutable {
        zp_thread_set_name("convert");
        convert_thread(l, game, std::move(disc), std::move(folders_snapshot));
    });
}

/* Reads every pack of the game's data back on the conversion's thread, as a conversion does with the
 * packs it wrote. */
void start_data_check(Launcher *l, const ZGameModule *game) {
    Conversion &c = l->conversion;
    if (c.thread.joinable())
        c.thread.join();
    c.checking = true;
    c.cancel.store(false);
    c.bytes_done.store(0);
    c.bytes_total.store(0);
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        c.stage = "verify";
        c.game = game;
        c.disc = -1;
        c.message.clear();
        c.message_args.clear();
        c.detail.clear();
    }
    const std::string folder = game_folder(l, game);
    c.running.store(true);
    c.thread = std::thread([l, game, folder]() {
        zp_thread_set_name("data check");
        Conversion &c = l->conversion;
        /* One bar for all the packs, each as long as its file. */
        std::vector<std::pair<std::string, uint64_t>> packs;
        uint64_t total = 0, before = 0;
        for (const std::string &name : game_pack_names(game)) {
            std::error_code ec;
            const std::string path = folder + "/" + name;
            const std::filesystem::path file_path(std::u8string(path.begin(), path.end()));
            const uintmax_t size = std::filesystem::file_size(file_path, ec);
            if (!ec) {
                packs.emplace_back(path, static_cast<uint64_t>(size));
                total += static_cast<uint64_t>(size);
            }
        }
        c.bytes_total.store(total);
        int result = packs.empty() ? Z_ERROR_NOT_FOUND : Z_OK;
        std::string error;
        for (size_t i = 0; i < packs.size() && result == Z_OK; i++) {
            const uint64_t size = packs[i].second;
            ConvertControl control;
            control.stop_requested = [&c]() { return c.cancel.load(); };
            control.progress = [&c, before, size](const ZGameConvertProgress &p) {
                const double part =
                    p.bytes_total ? static_cast<double>(p.bytes_done) / static_cast<double>(p.bytes_total) : 1.0;
                c.bytes_done.store(before + static_cast<uint64_t>(part * static_cast<double>(size)));
            };
            result = verify_pack(packs[i].first, control, error);
            before += size;
        }
        std::lock_guard<std::mutex> lock(c.mutex);
        c.succeeded = result == Z_OK;
        if (result != Z_ERROR_BUSY) {
            c.message = result == Z_OK ? "launcher.setup.data_good" : "launcher.setup.data_bad";
            c.detail = error;
        }
        c.running.store(false);
    });
}

/* Before a game starts: the generated layer of its active mods (mods.h), on the conversion's thread,
 * built when the cache folder does not have it so that the game does not build it at its start.
 * Its progress shows in the game's section like a conversion's. */
void start_mod_layer(Launcher *l, const ZGameModule *game) {
    const ZcfgOption *option = l->settings.registry ? mods_active_option(l->settings.registry, game->id) : nullptr;
    const std::string active = option ? zcfg_get_string(option) : "";
    const std::string pack = l->args.pack.empty() ? game_pack_path(l, game) : l->args.pack;
    const std::vector<std::string> extra = l->args.mods;
    Conversion &c = l->conversion;
    if (c.thread.joinable())
        c.thread.join();
    c.checking = false;
    c.cancel.store(false);
    c.bytes_done.store(0);
    c.bytes_total.store(0);
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        c.stage = "mods";
        c.game = game;
        c.disc = -1;
        c.message.clear();
        c.message_args.clear();
        c.detail.clear();
    }
    c.running.store(true);
    c.thread = std::thread([l, game, active, pack, extra]() {
        zp_thread_set_name("mods");
        Conversion &c = l->conversion;
        ZmodList *mods = mods_active(game, active.c_str(), extra, l->log);
        ZmodLayerJob job = {};
        int result = Z_OK;
        if (zmod_list_count(mods) > 0) {
            auto progress = [&c](const ZGameConvertProgress &p) {
                c.bytes_done.store(p.files_done);
                c.bytes_total.store(p.files_total);
            };
            result = mods_prepare_layer(game, mods, pack, job, progress, [&c]() { return c.cancel.load(); });
        }
        zmod_list_destroy(mods);
        {
            std::lock_guard<std::mutex> lock(c.mutex);
            c.succeeded = result == Z_OK;
            if (result != Z_OK && result != Z_ERROR_BUSY) {
                c.message = "launcher.mods.failed";
                c.detail = job.error;
            }
        }
        if (job.built)
            zlog_write(l->log, ZLOG_INFO, "mods: the generated layer of %s was built in %.2f s", game->id, job.seconds);
        c.running.store(false);
    });
}

/* The question of deleting a mod of the game at index. */
void mods_ask_remove(ModsScreen &screen, size_t index, const ZmodInfo &mod) {
    screen.stage = MODS_STAGE_ASK_REMOVE;
    screen.stage_game = index;
    screen.remove_path = mod.path;
    screen.remove_id = mod.manifest.id;
    screen.remove_name = mods_manifest_name(mod.manifest);
}

void mods_dialog_chosen(void *user, const char *path) {
    ModsDialog *dialog = static_cast<ModsDialog *>(user);
    std::lock_guard<std::mutex> lock(dialog->mutex);
    dialog->path = path ? path : "";
    dialog->ready = true;
}

/* Opens the system's chooser of a mod folder or of a .zpk pack for the game at index. */
void mods_choose(Launcher *l, size_t index, bool pack) {
    ModsDialog &dialog = *l->mods.dialog;
    {
        std::lock_guard<std::mutex> lock(dialog.mutex);
        dialog.open = true;
        dialog.ready = false;
        dialog.game = index;
    }
    if (pack)
        zp_open_file_dialog_filtered(l->window, ui_text("launcher.mods.add_pack_dialog"), ui_text("launcher.mods.pack_filter"),
                                     "zpk", mods_dialog_chosen, &dialog);
    else
        zp_open_folder_dialog(l->window, ui_text("launcher.mods.add_folder_dialog"), mods_dialog_chosen, &dialog);
}

/* The message for a check that found the mod cannot be added. */
std::string mods_add_refusal(const ModsAddPlan &plan, const ZGameModule *game) {
    const std::string source = std::filesystem::path(plan.source).filename().string();
    switch (plan.status) {
    case MODS_ADD_NOT_FOUND: return ui_format("launcher.mods.add.not_found", {plan.source});
    case MODS_ADD_NOT_A_MOD: return ui_format("launcher.mods.add.not_a_mod", {source, plan.detail});
    case MODS_ADD_OTHER_GAME: {
        const ZGameModule *made_for = app_find_game(plan.manifest.game);
        return ui_format("launcher.mods.add.other_game", {source, made_for ? made_for->label : plan.manifest.game, game->label});
    }
    case MODS_ADD_ALREADY_HERE: return ui_format("launcher.mods.add.already_here", {source});
    case MODS_ADD_INSIDE: return ui_format("launcher.mods.add.inside", {plan.source});
    default:
        return ui_format("launcher.mods.add.name_taken", {std::filesystem::path(plan.target).filename().string(),
                                                          plan.manifest.id});
    }
}

void mods_start_copy(Launcher *l, size_t index) {
    ModsScreen &screen = l->mods;
    screen.stage = MODS_STAGE_COPYING;
    screen.stage_game = index;
    screen.message.clear();
    screen.job = std::make_unique<ModsAddJob>(screen.plan, mods_folder(app_games()[index]));
}

/* A path was chosen for the game at index: reads and checks the mod, then copies it, asks about
 * replacing an installed one or says why it cannot be added. */
void mods_begin_add(Launcher *l, size_t index, const std::string &path) {
    ModsScreen &screen = l->mods;
    const ZGameModule *game = app_games()[index];
    ModsGame &g = *screen.games[index];
    g.found.scan(game);
    g.scanned = true;
    g.conflicts_stale = true;
    screen.plan = mods_add_check(mods_folder(game), game->id, g.found, path);
    screen.stage_game = index;
    if (screen.plan.status == MODS_ADD_OK || (screen.plan.status == MODS_ADD_REPLACE && screen.test_yes))
        mods_start_copy(l, index);
    else if (screen.plan.status == MODS_ADD_REPLACE) {
        screen.stage = MODS_STAGE_ASK_REPLACE;
        screen.message.clear();
    } else {
        screen.message = mods_add_refusal(screen.plan, game);
        screen.failed = true;
    }
}

/* The end of a copy: rescans, enables the mod (a replaced one that was enabled keeps its place) and
 * says what happened. */
void mods_finish_add(Launcher *l) {
    ModsScreen &screen = l->mods;
    const size_t index = screen.stage_game;
    const ZGameModule *game = app_games()[index];
    ModsAddJob &job = *screen.job;
    job.wait();
    const ZmodManifest &m = job.plan.manifest;
    if (job.result == MODS_COPY_OK) {
        ZcfgOption *option = l->settings.registry ? mods_active_option(l->settings.registry, game->id) : nullptr;
        bool was_enabled = false;
        if (option) {
            std::vector<std::string> ids = mods_split_ids(zcfg_get_string(option));
            was_enabled = std::find(ids.begin(), ids.end(), m.id) != ids.end();
            if (mods_set_enabled(ids, m.id, true))
                zcfg_set_string(option, mods_join_ids(ids).c_str());
        }
        screen.message = ui_format(was_enabled ? "launcher.mods.add.replaced" : "launcher.mods.add.done",
                                   {mods_manifest_name(m), m.version});
        zlog_write(l->log, ZLOG_INFO, "mods: added %s to %s", m.id, job.plan.target.c_str());
    } else if (job.result == MODS_COPY_CANCELLED) {
        screen.message = ui_text("launcher.mods.add.cancelled");
    } else {
        screen.message = ui_format("launcher.mods.add.failed", {job.error});
        screen.failed = true;
        zlog_write(l->log, ZLOG_ERROR, "mods: adding %s failed: %s", m.id, job.error.c_str());
    }
    screen.games[index]->scanned = false;
    if (LauncherMods *shown = l->home ? home_mods(l->home) : nullptr) {
        launcher_mods_reload(shown, job.result == MODS_COPY_OK ? m.id : "");
        if (job.result == MODS_COPY_OK)
            launcher_mods_changed(shown);
    }
    screen.job.reset();
    screen.stage = MODS_STAGE_IDLE;
}

/* The user confirmed deleting the mod asked for: deletes it, and takes its id off the list of the
 * enabled mods when no other mod of the folder has it. */
void mods_do_remove(Launcher *l) {
    ModsScreen &screen = l->mods;
    const size_t index = screen.stage_game;
    const ZGameModule *game = app_games()[index];
    ModsGame &g = *screen.games[index];
    std::string error;
    if (!mods_remove(mods_folder(game), screen.remove_path, error)) {
        screen.message = ui_format("launcher.mods.delete_failed", {screen.remove_name, error});
        screen.failed = true;
        zlog_write(l->log, ZLOG_ERROR, "mods: removing %s failed: %s", screen.remove_path.c_str(), error.c_str());
        return;
    }
    zlog_write(l->log, ZLOG_INFO, "mods: removed %s", screen.remove_path.c_str());
    g.found.scan(game);
    g.scanned = true;
    g.conflicts_stale = true;
    ZcfgOption *option = l->settings.registry ? mods_active_option(l->settings.registry, game->id) : nullptr;
    if (option && !g.found.find(screen.remove_id)) {
        std::vector<std::string> ids = mods_split_ids(zcfg_get_string(option));
        if (mods_set_enabled(ids, screen.remove_id, false))
            zcfg_set_string(option, mods_join_ids(ids).c_str());
    }
    screen.message = ui_format("launcher.mods.delete_done", {screen.remove_name});
    if (LauncherMods *shown = l->home ? home_mods(l->home) : nullptr) {
        launcher_mods_reload(shown, "");
        launcher_mods_changed(shown);
    }
}

/* Every frame, whatever screen is shown: takes what a dialog chose, and ends a copy that is done. */
void mods_poll(Launcher *l) {
    ModsScreen &screen = l->mods;
    while (screen.games.size() < app_games().size())
        screen.games.push_back(std::make_unique<ModsGame>());
    std::string chosen;
    bool have = false;
    {
        std::lock_guard<std::mutex> lock(screen.dialog->mutex);
        if (screen.dialog->ready) {
            screen.dialog->ready = false;
            screen.dialog->open = false;
            chosen = std::move(screen.dialog->path);
            have = !chosen.empty();
        }
    }
    if (!have && !screen.test_add.empty()) {
        chosen = std::move(screen.test_add);
        screen.test_add.clear();
        have = true;
    }
    if (have && screen.stage == MODS_STAGE_IDLE)
        mods_begin_add(l, screen.dialog->game, chosen);
    if (!screen.test_remove.empty() && screen.stage == MODS_STAGE_IDLE) {
        ModsGame &g = *screen.games[screen.dialog->game];
        g.found.scan(app_games()[screen.dialog->game]);
        g.scanned = true;
        g.conflicts_stale = true;
        const ZmodInfo *mod = g.found.find(screen.test_remove);
        screen.test_remove.clear();
        if (mod) {
            mods_ask_remove(screen, screen.dialog->game, *mod);
            if (screen.test_yes) {
                screen.stage = MODS_STAGE_IDLE;
                mods_do_remove(l);
            }
        }
    }
    if (screen.stage == MODS_STAGE_COPYING && screen.job && screen.job->finished())
        mods_finish_add(l);
}

/* Reads a game's folder and works out the conflicts of its enabled mods, where either is out of date. */
void mods_look(Launcher *l, size_t index, const std::vector<std::string> &ids, bool conflicts) {
    const ZGameModule *game = app_games()[index];
    ModsGame &g = *l->mods.games[index];
    if (!g.scanned) {
        g.found.scan(game);
        g.scanned = true;
        g.conflicts_stale = true;
    }
    const std::string enabled = mods_join_ids(ids);
    if (conflicts && (g.conflicts_stale || g.conflicts_for != enabled)) {
        const std::string pack = l->args.pack.empty() ? game_pack_path(l, game) : l->args.pack;
        g.conflicts = mods_conflict_rows(game, pack, g.found, ids);
        g.conflicts_for = enabled;
        g.conflicts_stale = false;
    }
}

/* The mods for the Mods screen, with the setting files.mods.GAME behind it. */
ModsSource mods_source(Launcher *l) {
    const auto option = [l](int game) {
        return mods_active_option(l->settings.registry, app_games()[static_cast<size_t>(game)]->id);
    };
    const auto enabled = [option](int game) { return mods_split_ids(zcfg_get_string(option(game))); };
    ModsSource source;
    for (const ZGameModule *game : app_games())
        source.games.push_back(game->label);
    source.scan = [l]() {
        while (l->mods.games.size() < app_games().size())
            l->mods.games.push_back(std::make_unique<ModsGame>());
        for (std::unique_ptr<ModsGame> &g : l->mods.games)
            g->scanned = false;
    };
    source.rows = [l, enabled](int game, bool settled) {
        const std::vector<std::string> ids = enabled(game);
        mods_look(l, static_cast<size_t>(game), ids, settled);
        const ModsGame &g = *l->mods.games[static_cast<size_t>(game)];
        return mods_rows_list(g.found, ids, g.conflicts, [](const char *id) -> std::string {
            const ZGameModule *made_for = app_find_game(id);
            return made_for ? made_for->label : id;
        });
    };
    source.enable = [option, enabled](int game, const std::string &id, bool on) {
        std::vector<std::string> ids = enabled(game);
        if (!mods_set_enabled(ids, id, on))
            return false;
        zcfg_set_string(option(game), mods_join_ids(ids).c_str());
        return true;
    };
    source.move = [option, enabled](int game, int order, int step) {
        std::vector<std::string> ids = enabled(game);
        if (order < 0 || !mods_move(ids, static_cast<size_t>(order), step))
            return false;
        zcfg_set_string(option(game), mods_join_ids(ids).c_str());
        return true;
    };
    return source;
}

/* The buttons of the Mods screen's dialogs. */
enum { MODS_BUTTON_NO = 1, MODS_BUTTON_YES, MODS_BUTTON_FOLDER, MODS_BUTTON_PACK };

/* What the Mods screen asks or tells, in the main screen's dialog. Returns false for nothing. */
bool mods_dialog(Launcher *l, HomeDialog *d) {
    ModsScreen &screen = l->mods;
    const ModsAddPlan &plan = screen.plan;
    switch (screen.stage) {
    case MODS_STAGE_ASK_KIND:
        d->title = ui_text("launcher.mods.add_title");
        d->text = ui_text("launcher.mods.add_text");
        d->buttons = {{MODS_BUTTON_FOLDER, ui_text("launcher.mods.add_folder")},
                      {MODS_BUTTON_PACK, ui_text("launcher.mods.add_pack")},
                      {MODS_BUTTON_NO, ui_text("launcher.mods.add.cancel")}};
        return true;
    case MODS_STAGE_ASK_REPLACE: {
        const int order = mods_compare_versions(plan.manifest.version, plan.installed.manifest.version);
        d->title = ui_text("launcher.mods.add.replace_title");
        d->text = ui_format("launcher.mods.add.replace_text", {plan.manifest.id}) + " " +
                  ui_format("launcher.mods.add.installed",
                            {mods_manifest_name(plan.installed.manifest), plan.installed.manifest.version}) +
                  ". " + ui_format("launcher.mods.add.new", {mods_manifest_name(plan.manifest), plan.manifest.version}) +
                  ".";
        d->message = ui_text(order > 0   ? "launcher.mods.add.newer"
                             : order < 0 ? "launcher.mods.add.older"
                                         : "launcher.mods.add.same");
        d->message_good = order > 0;
        d->buttons = {{MODS_BUTTON_NO, ui_text("launcher.mods.add.cancel")},
                      {MODS_BUTTON_YES, ui_text("launcher.mods.add.replace")}};
        return true;
    }
    case MODS_STAGE_COPYING: {
        const uint64_t done = screen.job->state.done.load(), total = screen.job->state.total.load();
        d->title = ui_text("launcher.mods.add_title");
        d->text = ui_format("launcher.mods.add.copying",
                            {mods_manifest_name(screen.job->plan.manifest), size_text(done), size_text(total)});
        d->progress = total ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 0.0f;
        d->buttons = {{MODS_BUTTON_NO, ui_text("launcher.mods.add.cancel")}};
        return true;
    }
    case MODS_STAGE_ASK_REMOVE:
        /* Cancel first: the focus starts on it. */
        d->title = ui_text("launcher.mods.delete_title");
        d->text = ui_format("launcher.mods.delete_text", {screen.remove_name, screen.remove_path});
        d->message = ui_text("launcher.mods.delete_note");
        d->buttons = {{MODS_BUTTON_NO, ui_text("launcher.mods.add.cancel")},
                      {MODS_BUTTON_YES, ui_text("launcher.mods.remove")}};
        return true;
    default: break;
    }
    if (!screen.failed)
        return false;
    d->title = ui_text("launcher.mods");
    d->text = screen.message;
    d->buttons = {{MODS_BUTTON_NO, ui_text("launcher.mods.ok")}};
    return true;
}

/* The answer to it. */
void mods_answer(Launcher *l, int choice) {
    ModsScreen &screen = l->mods;
    if (choice == HOME_DIALOG_NONE)
        return;
    const int asked = screen.stage;
    if (asked == MODS_STAGE_COPYING) {
        screen.job->stop(); /* mods_poll ends it */
        return;
    }
    screen.stage = MODS_STAGE_IDLE;
    screen.failed = false;
    screen.message.clear();
    if (choice == MODS_BUTTON_FOLDER || choice == MODS_BUTTON_PACK)
        mods_choose(l, screen.stage_game, choice == MODS_BUTTON_PACK);
    else if (choice == MODS_BUTTON_YES && asked == MODS_STAGE_ASK_REPLACE)
        mods_start_copy(l, screen.stage_game);
    else if (choice == MODS_BUTTON_YES && asked == MODS_STAGE_ASK_REMOVE)
        mods_do_remove(l);
}

/* What was chosen on the Mods screen. */
void mods_request(Launcher *l, LauncherMods *shown) {
    ModsScreen &screen = l->mods;
    ModsRow row;
    const ModsRequest request = launcher_mods_take_request(shown, &row);
    bool dialog_open;
    {
        std::lock_guard<std::mutex> lock(screen.dialog->mutex);
        dialog_open = screen.dialog->open;
    }
    if (request == MODS_REQUEST_NONE || dialog_open || screen.stage != MODS_STAGE_IDLE || l->play_requested)
        return;
    const size_t index = static_cast<size_t>(launcher_mods_game(shown));
    if (request == MODS_REQUEST_ADD) {
        screen.stage = MODS_STAGE_ASK_KIND;
        screen.stage_game = index;
    } else if (request == MODS_REQUEST_REMOVE) {
        screen.stage = MODS_STAGE_ASK_REMOVE;
        screen.stage_game = index;
        screen.remove_path = row.path;
        screen.remove_id = row.id;
        screen.remove_name = row.name;
    } else {
        const std::string folder = mods_folder(app_games()[index]);
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        screen.failed = !zp_open_folder(folder.c_str());
        screen.message = screen.failed ? ui_text("launcher.mods.open_failed") : "";
    }
}

/* Writes what the window shows, as PNG, for checking the launcher by its picture. */
void capture_window(ZrContext *render, const std::string &path, int log) {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
    if (zr_context_read_window(render, &width, &height, nullptr) == Z_OK && width > 0 && height > 0) {
        rgba.resize(static_cast<size_t>(width) * height * 4);
        if (zr_context_read_window(render, &width, &height, rgba.data()) != Z_OK)
            rgba.clear();
    }
    if (rgba.empty() || !stbi_write_png(path.c_str(), width, height, 4, rgba.data(), width * 4))
        zlog_write(log, ZLOG_WARN, "the capture '%s' could not be written", path.c_str());
}

/* The launcher needs a few hundred megabytes at most. Its resident memory is read twice a
 * minute, and a size that passes a limit is logged once per limit, each twice the one before, so
 * that a growth leaves its trace in the log with the time it took. */
void watch_memory(Launcher *l) {
    const uint64_t now = zp_time_ns();
    if (l->memory_checked_ns != 0 && now - l->memory_checked_ns < 30000000000ull)
        return;
    l->memory_checked_ns = now;
    const uint64_t mib = perf_resident_kib() / 1024;
    if (mib < l->memory_limit_mib)
        return;
    zlog_write(l->log, ZLOG_WARN, "memory: the launcher holds %llu MiB after %llu frames, more than it should",
               static_cast<unsigned long long>(mib), static_cast<unsigned long long>(l->frames));
    while (l->memory_limit_mib <= mib)
        l->memory_limit_mib *= 2;
}

/* Starts the game's session in a new process. With wait, returns when it has ended, with its exit
 * status; without, returns at once with Z_EXIT_QUIT, and the loop sees the session end. */
int start_session(Launcher *l, const ZGameModule *game, bool wait) {
    if (l->settings.autosave)
        settings_autosave_flush(l->settings.autosave);
    std::vector<std::string> strings = {"--game", game->id, "--from-launcher"};
    if (l->args.frame_limit > 0) {
        strings.push_back("--frames");
        strings.push_back(std::to_string(l->args.frame_limit));
    }
    if (l->args.hidden)
        strings.push_back("--hidden");
    if (l->args.overlay)
        strings.push_back("--overlay");
    if (!l->args.backend.empty()) {
        strings.push_back("--backend");
        strings.push_back(l->args.backend);
    }
    if (!l->args.data_dir.empty()) {
        strings.push_back("--data-dir");
        strings.push_back(l->args.data_dir);
    }
    if (!l->args.pack.empty()) {
        strings.push_back("--pack");
        strings.push_back(l->args.pack);
    }
    if (l->args.start_unsupported)
        strings.push_back("--start-unsupported");
    for (const std::string &setting : l->args.settings) {
        strings.push_back("--set");
        strings.push_back(setting);
    }
    for (const std::string &path : l->args.mods) {
        strings.push_back("--mod");
        strings.push_back(path);
    }
    std::vector<const char *> argv;
    for (const std::string &text : strings)
        argv.push_back(text.c_str());
    argv.push_back(nullptr);
    int exit_code = 0;
    if (!wait) {
        l->session = zp_spawn_self_start(argv.data());
        l->session_ns = zp_time_ns();
        l->hide_for_game = false;
#if !defined(__ANDROID__)
        /* Not on Android: the game's activity covers the launcher, whose surface the system takes away
         * (surface_changed) and whose thread it holds until the game has ended. A hide would only be
         * carried out then, over the picture the launcher has just got back. */
        for (size_t i = 0; l->session && !l->args.hidden && i < l->data.size(); i++)
            if (app_games()[i] == game)
                l->hide_for_game = l->data[i].every_disc();
#endif
        return l->session ? Z_EXIT_QUIT : Z_EXIT_ERROR;
    }
    if (zp_spawn_self(argv.data(), &exit_code) != Z_OK)
        return Z_EXIT_ERROR;
    zlog_write(l->log, ZLOG_INFO, "the session ended with reason %d", exit_code);
    return exit_code;
}

/* ---- Setting a game up from the main screen ----
 *
 * A game without data asks for the player's disc, then offers to convert it, shows the conversion
 * and what went wrong, and then plays. The dialog of the main screen shows the step the selected
 * game is at: the step follows from its data, the discs chosen and the conversion, and is worked out
 * again every frame. */

/* How far a game is. */
enum SetupStep {
    SETUP_CONVERTING = 0, /* its data are being made, or its mods prepared */
    SETUP_READY,
    SETUP_UNSUPPORTED,   /* the data are of a release the game does not start from */
    SETUP_GRAPHICS,      /* only the render pack is missing or old */
    SETUP_NOT_CONVERTED, /* a disc was chosen and not converted */
    SETUP_LOOKING,       /* a disc was chosen, and its drive has not said yet whether it is there */
    SETUP_NO_DISC        /* no data and no disc: greyed in the list */
};

enum SetupButton {
    SETUP_BUTTON_FILE = 1,
    SETUP_BUTTON_FOLDER,
    SETUP_BUTTON_DEST,
    SETUP_BUTTON_DEST_PROGRAM,
    SETUP_BUTTON_DEST_CUSTOM,
    SETUP_BUTTON_DEST_DEFAULT,
    SETUP_BUTTON_DEST_BACK,
    SETUP_BUTTON_CONVERT,
    SETUP_BUTTON_GRAPHICS,
    SETUP_BUTTON_PLAY,
    SETUP_BUTTON_STOP,
    SETUP_BUTTON_CHECK,
    SETUP_BUTTON_OPEN_FOLDER,
    SETUP_BUTTON_DELETE, /* asks first */
    SETUP_BUTTON_DELETE_YES,
    SETUP_BUTTON_DELETE_NO,
    SETUP_BUTTON_HIDE, /* Close, while a conversion goes on */
    SETUP_BUTTON_CLOSE
};

/* The data are there and the game does not start from them. */
bool setup_refused(const Launcher *l, size_t index) {
    const GameDataState &state = l->data[index];
    return state.can_start() && state.unsupported() && !l->args.start_unsupported;
}

bool setup_disc_converted(const Launcher *l, size_t index, int disc) {
    return l->data[index].discs[static_cast<size_t>(disc)] && !setup_refused(l, index);
}

/* The chosen discs that are there and not converted, in their order, or those still looked for. */
std::vector<int> setup_waiting_discs(Launcher *l, size_t index, DiscPresence presence = DISC_THERE) {
    std::vector<int> discs;
    for (int disc = 0; disc < app_games()[index]->disc_count; disc++)
        if (!setup_disc_converted(l, index, disc) &&
            l->setup.looks[index][static_cast<size_t>(disc)].state() == presence)
            discs.push_back(disc);
    return discs;
}

/* The game whose data are being made now, null for none. A disc asked for on the command line has
 * no game until it was read. */
const ZGameModule *setup_converting_game(Launcher *l) {
    if (!l->conversion.running.load())
        return nullptr;
    std::lock_guard<std::mutex> lock(l->conversion.mutex);
    return l->conversion.game;
}

SetupStep setup_step(Launcher *l, size_t index) {
    const GameDataState &state = l->data[index];
    if (setup_converting_game(l) == app_games()[index])
        return SETUP_CONVERTING;
    if (state.can_start() && !setup_refused(l, index))
        return SETUP_READY;
    if (!setup_waiting_discs(l, index).empty())
        return SETUP_NOT_CONVERTED;
    if (state.can_start())
        return SETUP_UNSUPPORTED;
    if (state.main && state.any_disc())
        return SETUP_GRAPHICS;
    return setup_waiting_discs(l, index, DISC_CHECKING).empty() ? SETUP_NO_DISC : SETUP_LOOKING;
}

/* The discs of a game of several that are not converted: "Disc 2", empty for none. */
std::string setup_missing_discs(const Launcher *l, size_t index) {
    std::string missing;
    for (int disc = 0; disc < app_games()[index]->disc_count; disc++)
        if (!setup_disc_converted(l, index, disc))
            missing += (missing.empty() ? "" : ", ") + disc_name(disc);
    return missing;
}

/* The part of the conversion's present stage that is done, 0 to 1. */
float setup_progress(const Conversion &c) {
    const uint64_t done = c.bytes_done.load(), total = c.bytes_total.load();
    return total ? std::min(1.0f, static_cast<float>(static_cast<double>(done) / static_cast<double>(total))) : 0.0f;
}

std::string setup_percent(const Conversion &c) {
    return std::to_string(static_cast<int>(setup_progress(c) * 100.0f)) + "%";
}

const char *setup_stage_key(const std::string &stage) {
    return stage == "verify"   ? "launcher.convert.verifying"
           : stage == "unpack" ? "launcher.convert.unpacking"
           : stage == "render" ? "launcher.convert.rendering"
           : stage == "mods"   ? "launcher.mods.building"
           : stage == "art"    ? "launcher.convert.artwork"
                               : "launcher.convert.reading";
}

/* Whether a conversion was begun that goes on when the disc is converted again. */
bool setup_begun(const Launcher *l, size_t index) {
    return index < l->setup.bytes.size() && l->setup.bytes[index] != 0 && !l->data[index].any_disc();
}

/* The line of the bar for a game. */
std::string setup_status(Launcher *l, size_t index) {
    const ZGameModule *game = app_games()[index];
    const bool several = game->disc_count > 1;
    const std::string missing = setup_missing_discs(l, index);
    switch (setup_step(l, index)) {
    case SETUP_CONVERTING: {
        if (l->play_requested)
            return ui_text("launcher.mods.building");
        return std::string(ui_text(l->conversion.checking ? "launcher.home.checking" : "launcher.home.converting")) + " " + setup_percent(l->conversion);
    }
    case SETUP_READY:
        if (l->session && l->play_game == game)
            return ui_text("launcher.home.playing");
        return missing.empty() ? ui_text("launcher.home.ready") : ui_format("launcher.home.ready_missing", {missing});
    case SETUP_UNSUPPORTED: return ui_text("launcher.home.unsupported");
    case SETUP_GRAPHICS: return ui_text("launcher.home.not_finished");
    case SETUP_NOT_CONVERTED:
        if (setup_begun(l, index))
            return ui_text("launcher.home.not_finished");
        return ui_text(several ? "launcher.home.not_converted_discs" : "launcher.home.not_converted");
    case SETUP_LOOKING: return ui_text("launcher.setup.checking");
    case SETUP_NO_DISC: break;
    }
    return ui_text(several ? "launcher.home.no_discs" : "launcher.home.no_disc");
}

/* Asks which of the chosen discs are there now, and reads the room the data take. A converted disc is not
 * needed, so its drive is left alone. */
void setup_look(Launcher *l) {
    SetupScreen &s = l->setup;
    for (size_t i = 0; i < s.chosen.size(); i++)
        for (size_t disc = 0; disc < s.chosen[i].size(); disc++)
            if (!setup_disc_converted(l, i, static_cast<int>(disc)))
                s.looks[i][disc].ask(s.chosen[i][disc]);
    s.bytes.clear();
    for (const ZGameModule *game : app_games())
        s.bytes.push_back(game_files_bytes(game, game_folder(l, game)));
    if (!folder_bytes_free(game_folder(l, app_games()[s.game]), s.bytes_free))
        s.bytes_free = 0;
}

void setup_start(Launcher *l) {
    SetupScreen &s = l->setup;
    for (const ZGameModule *game : app_games()) {
        s.chosen.push_back(disc_choices_read(data_folder_default(game->id), game->disc_count));
        s.looks.emplace_back(static_cast<size_t>(game->disc_count));
    }
    read_data_state(l, true);
    setup_look(l);
    /* A drive that is awake answers at once, before the first picture. */
    for (int wait = 0; wait < 20; wait++) {
        bool looking = false;
        for (size_t i = 0; i < s.looks.size(); i++)
            looking = looking || !setup_waiting_discs(l, i, DISC_CHECKING).empty();
        if (!looking)
            break;
        zp_sleep_until_ns(zp_time_ns() + 5000000ull);
    }
}

void setup_open(Launcher *l, size_t index) {
    SetupScreen &s = l->setup;
    if (!s.open || s.game != index)
        s.message.clear();
    s.view = SETUP_VIEW_STEP;
    s.open = true;
    s.game = index;
    if (!folder_bytes_free(game_folder(l, app_games()[s.game]), s.bytes_free))
        s.bytes_free = 0;
}

/* The game plays from its data now. */
bool setup_playing(const Launcher *l, size_t index) {
    return l->session && l->play_game == app_games()[index];
}

void setup_open_data(Launcher *l, size_t index) {
    setup_open(l, index);
    l->setup.view = SETUP_VIEW_DATA;
    setup_look(l);
}

/* Deletes the converted data of the dialog's game. The dialog then shows what the game needs next: its
 * disc, or the conversion of the one chosen before. */
void setup_delete(Launcher *l) {
    SetupScreen &s = l->setup;
    const ZGameModule *game = app_games()[s.game];
    s.view = SETUP_VIEW_DATA;
    if (l->conversion.running.load() || l->play_requested || setup_playing(l, s.game))
        return;
    std::string failed;
    art_stop(l);
    const std::string folder = game_folder(l, game);
    art_remove(folder);
    const bool removed = game_files_remove(game, folder, failed);
    read_data_state(l, true);
    setup_look(l);
    if (removed) {
        s.view = SETUP_VIEW_STEP;
        s.message = s.good = ui_text("launcher.setup.delete_done");
        zlog_write(l->log, ZLOG_INFO, "setup: the data of %s were deleted", game->id);
    } else {
        s.message = ui_format("launcher.setup.delete_failed", {failed});
        zlog_write(l->log, ZLOG_WARN, "setup: %s of %s could not be deleted", failed.c_str(), game->id);
    }
}

/* The system's dialog may answer on another thread: it leaves the path for setup_poll. */
void setup_chosen(void *user, const char *path) {
    SetupPick *pick = static_cast<SetupPick *>(user);
    std::lock_guard<std::mutex> lock(pick->mutex);
    pick->path = path ? path : "";
    pick->ready = true;
}

void setup_choose(Launcher *l, bool folder) {
    SetupPick &pick = *l->setup.pick;
    {
        std::lock_guard<std::mutex> lock(pick.mutex);
        if (pick.open)
            return;
        pick.open = true;
        pick.ready = false;
        pick.kind = SETUP_PICK_DISC;
        pick.game = l->setup.game;
    }
    if (folder)
        zp_open_folder_dialog(l->window, ui_text("launcher.disc_dialog"), setup_chosen, &pick);
    else
        zp_open_disc_dialog(l->window, ui_text("launcher.disc_dialog"), ui_text("launcher.setup.filter"),
                            "iso;chd;cso;zso;7z;zip", setup_chosen, &pick);
}

void setup_choose_dest(Launcher *l) {
    SetupPick &pick = *l->setup.pick;
    {
        std::lock_guard<std::mutex> lock(pick.mutex);
        if (pick.open)
            return;
        pick.open = true;
        pick.ready = false;
        pick.kind = SETUP_PICK_DEST;
        pick.game = l->setup.game;
    }
    zp_open_folder_dialog(l->window, ui_text("launcher.setup.dest_dialog"), setup_chosen, &pick);
}

void setup_take_dest(Launcher *l, size_t index, const std::string &path) {
    SetupScreen &s = l->setup;
    const std::vector<const ZGameModule *> &games = app_games();
    if (index >= games.size())
        return;
    const ZGameModule *game = games[index];
    std::vector<std::string> others;
    for (size_t i = 0; i < games.size(); i++) {
        if (i != index)
            others.push_back(game_folder(l, games[i]));
    }
    const std::string chosen = data_folder_choose_path(game, path, others);
    if (ZcfgOption *opt = data_folder_option(l->settings.registry, game->id)) {
        art_stop(l);
        zcfg_set_string(opt, chosen.c_str());
        if (l->settings.autosave)
            settings_autosave_flush(l->settings.autosave);
        if (index < l->art.tried.size())
            std::fill(l->art.tried[index].begin(), l->art.tried[index].end(), false);
        read_data_state(l, true);
        setup_look(l);
        s.message.clear();
        s.good.clear();
        if (l->data[index].can_start())
            s.message = s.good = ui_text("launcher.setup.dest_found");
        zlog_write(l->log, ZLOG_INFO, "setup: data folder of %s set to '%s'", game->id,
                   game_folder(l, game).c_str());
    }
}

/* Reads on a thread of its own which disc the path is: a drive or a network folder can be slow. */
void setup_check(Launcher *l, size_t index, const std::string &path, bool any_game = false) {
    SetupCheck &check = l->setup.check;
    if (check.thread.joinable())
        check.thread.join();
    check.game = index;
    check.any_game = any_game;
    check.path = path;
    check.started = true;
    l->setup.message.clear(); /* of the file chosen before */
    check.cancel.store(false);
    check.running.store(true);
    check.thread = std::thread([&check]() {
        zp_thread_set_name("disc check");
        DiscMatch match;
        match_disc(check.path, game_converters(), match, true,
                   [&check](uint64_t, uint64_t) { return !check.cancel.load(); });
        check.readable = match.disc != nullptr;
        check.packed = match.packed;
        check.open_error = match.open_error;
        ZdDiscInfo info = {};
        if (match.partial)
            zd_info(match.disc, &info);
        check.partial = info.sector_count * ZD_SECTOR_SIZE;
        check.owner = match.game;
        check.identity = match.identity;
        check.running.store(false);
    });
}

/* The converter's words, at a length the dialog holds. The log has all of them. */
std::string setup_detail(const Launcher *l, std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == ' '))
        text.pop_back();
    if (text.empty())
        return text;
    zlog_write(l->log, ZLOG_WARN, "setup: %s", text.c_str());
    const size_t kLongest = 240;
    if (text.size() > kLongest) {
        size_t end = kLongest;
        while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
            end--;
        text = text.substr(0, end) + "\xE2\x80\xA6";
    }
    std::replace(text.begin(), text.end(), '\n', ';');
    return " (" + text + ")";
}

/* Takes the disc that was read when it is one of the game's, and says why not otherwise. */
void setup_take_disc(Launcher *l) {
    SetupScreen &s = l->setup;
    const SetupCheck &check = s.check;
    const ZGameModule *game = app_games()[check.game];
    const ZGameDiscIdentity &identity = check.identity;
    setup_open(l, check.game);
    bool taken = false;
    if (!check.readable) {
        s.message = ui_text(refused_file_key(check.packed, check.open_error));
    } else if (check.owner < 0) {
        s.message = ui_text("launcher.convert.no_game");
    } else if (check.owner != static_cast<int>(check.game)) {
        const ZGameModule *owner = app_games()[static_cast<size_t>(check.owner)];
        s.message = ui_format("launcher.setup.other_game", {disc_name(identity.disc), owner->label, game->label});
    } else if (!identity.complete && !check.partial) {
        s.message =
            ui_format("launcher.setup.incomplete", {disc_name(identity.disc)}) + setup_detail(l, identity.notes);
    } else if (!identity.supported && !l->args.start_unsupported) {
        s.message = ui_format("launcher.setup.unsupported", {identity.release});
    } else {
        const size_t disc = static_cast<size_t>(identity.disc);
        taken = true;
        s.chosen[check.game][disc] = check.path;
        s.looks[check.game][disc].found(check.path);
        setup_look(l);
        s.message = identity.variant[0] == '\0' && !check.partial ? ui_text("launcher.convert.untested") : "";
        /* The conversion counts the room exactly, but for a packed image only after minutes. */
        const uint64_t needed = check.partial + check.partial / 20;
        const GameDataState &state = l->data[check.game];
        const uint64_t reused =
            game_files_reused(game, game_folder(l, game), identity.disc,
                              state.identified && std::strcmp(state.identity.program, identity.program) == 0);
        if (check.partial && s.bytes_free != 0 && needed > s.bytes_free + reused)
            s.message = ui_format("launcher.convert.no_space", {size_text(needed - reused), size_text(s.bytes_free)});
        if (!disc_choices_write(data_folder_default(game->id), s.chosen[check.game]))
            zlog_write(l->log, ZLOG_WARN, "setup: the chosen disc of %s could not be remembered", game->id);
        if (setup_disc_converted(l, check.game, identity.disc))
            s.message = ui_format("launcher.setup.already", {disc_name(identity.disc)});
    }
    /* The dialog goes on showing a disc chosen before, so the message says which file it is about. */
    const auto &shown = s.chosen[check.game];
    if (!taken && std::any_of(shown.begin(), shown.end(),
                              [&check](const std::string &path) { return !path.empty() && path != check.path; }))
        s.message = disc_choice_name(check.path, 44) + ": " + s.message;
}

/* Converts the chosen discs of the game one after the other. */
void setup_convert(Launcher *l, size_t index) {
    SetupScreen &s = l->setup;
    const std::vector<int> waiting = setup_waiting_discs(l, index);
    if (l->conversion.running.load() || l->play_requested || waiting.empty())
        return;
    s.message.clear();
    s.converting = true;
    s.converting_game = index;
    start_conversion(l, app_games()[index], s.chosen[index][static_cast<size_t>(waiting.front())]);
}

/* What happened since the last frame, on whichever screen: a disc was chosen, read or converted. */
void setup_poll(Launcher *l) {
    SetupScreen &s = l->setup;
    std::string path;
    size_t game = 0;
    SetupPickKind kind = SETUP_PICK_DISC;
    {
        std::lock_guard<std::mutex> lock(s.pick->mutex);
        if (s.pick->ready && !s.check.started) {
            s.pick->ready = s.pick->open = false;
            path.swap(s.pick->path);
            game = s.pick->game;
            kind = s.pick->kind;
        }
    }
    if (!path.empty()) {
        if (kind == SETUP_PICK_DEST)
            setup_take_dest(l, game, path);
        else
            setup_check(l, game, path);
    }
    char lost[4096];
    if (!s.check.started && zp_take_lost_document(lost, sizeof(lost)))
        setup_check(l, 0, lost, true);
    if (s.check.started && !s.check.running.load()) {
        s.check.thread.join();
        s.check.started = false;
        if (!s.check.cancel.load()) {
            if (s.check.any_game && s.check.owner >= 0)
                s.check.game = static_cast<size_t>(s.check.owner);
            read_data_state(l, true);
            setup_take_disc(l);
        }
    }
    if (!s.converting || l->conversion.running.load())
        return;
    s.converting = false;
    bool succeeded = false;
    std::string message, detail;
    {
        std::lock_guard<std::mutex> lock(l->conversion.mutex);
        succeeded = l->conversion.succeeded;
        if (!l->conversion.message.empty())
            message = message_text(l->conversion.message, l->conversion.message_args);
        detail = l->conversion.detail;
    }
    read_data_state(l, true);
    setup_look(l);
    if (l->conversion.checking) {
        /* A check that was stopped says nothing. */
        if (message.empty() && !s.open)
            return;
        setup_open_data(l, s.converting_game);
        s.message = message + setup_detail(l, detail);
        s.good = succeeded ? s.message : "";
        return;
    }
    if (!succeeded) {
        s.message.clear();
        setup_open(l, s.converting_game);
        s.message = message + setup_detail(l, detail) + (s.notice.empty() ? "" : " " + s.notice);
        s.notice.clear();
        /* Stopped when nothing was left to do but a check of the data. */
        if (l->conversion.cancel.load() && setup_step(l, s.converting_game) == SETUP_READY &&
            setup_waiting_discs(l, s.converting_game).empty())
            s.message.clear();
        return;
    }
    /* A version that was not tested. Of a packed image that is only known now. */
    if (s.notice.find(detail) == std::string::npos)
        s.notice += (s.notice.empty() ? "" : " ") + detail;
    /* The next disc, when it was not this one that stays unconverted. */
    const std::vector<int> waiting = setup_waiting_discs(l, s.converting_game);
    if (!waiting.empty() && static_cast<int>(waiting.size()) < s.waiting_before) {
        s.waiting_before = static_cast<int>(waiting.size());
        setup_convert(l, s.converting_game);
        return;
    }
    if (!s.notice.empty()) {
        setup_open(l, s.converting_game);
        s.message.swap(s.notice);
        s.notice.clear();
    }
}

/* The progress of the conversion that runs, without its buttons. */
HomeDialog conversion_dialog(Launcher *l) {
    Conversion &c = l->conversion;
    const ZGameModule *game = nullptr;
    std::string stage;
    int disc = -1;
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        game = c.game;
        stage = c.stage;
        disc = c.disc;
    }
    /* A disc given on the command line has no game until it was read. */
    HomeDialog d;
    d.title = game ? ui_format(c.checking ? "launcher.setup.data_checking" : "launcher.setup.converting", {game->label})
                   : ui_text("launcher.setup.checking");
    d.text = ui_text(c.checking ? "launcher.setup.data_checking_text" : "launcher.setup.converting_text");
    d.progress = setup_progress(c);
    d.step = (stage == "art" && c.art_pictures.load() > 1
                  ? ui_format("launcher.convert.artwork_count",
                              {std::to_string(c.art_picture.load()), std::to_string(c.art_pictures.load())})
                  : std::string(ui_text(setup_stage_key(stage)))) +
             "  " + setup_percent(c);
    if (game && game->disc_count > 1 && disc >= 0)
        d.step = disc_name(disc) + "  " + d.step;
    return d;
}

/* The dialog for the step the game is at. */
HomeDialog setup_dialog(Launcher *l) {
    SetupScreen &s = l->setup;
    Conversion &c = l->conversion;
    const ZGameModule *game = app_games()[s.game];
    const GameDataState &state = l->data[s.game];
    const bool several = game->disc_count > 1;
    HomeDialog d;
    const auto button = [&d](int id, const char *key) {
#if defined(__ANDROID__)
        /* The program reaches only its own folder there: no disc as a folder, no other place for the data, and no
         * program that shows the folder. */
        if (id == SETUP_BUTTON_FOLDER || id == SETUP_BUTTON_DEST || id == SETUP_BUTTON_OPEN_FOLDER)
            return;
#endif
        d.buttons.push_back({id, ui_text(key)});
    };
    const SetupStep step = setup_step(l, s.game);
    if (step == SETUP_CONVERTING) {
        d = conversion_dialog(l);
        d.buttons = {{SETUP_BUTTON_HIDE, ui_text("launcher.setup.hide")},
                     {SETUP_BUTTON_STOP, ui_text("launcher.convert.stop")}};
        return d;
    }
    d.message = s.message;
    d.message_good = !s.message.empty() && s.message == s.good;
    if (s.check.started) {
        d.title = ui_text("launcher.setup.checking");
        d.message.clear();
        return d;
    }
    const bool busy = c.running.load() || l->play_requested, playing = setup_playing(l, s.game);
    if (s.view == SETUP_VIEW_DELETE) {
        /* Cancel first: the focus starts on it. */
        d.title = ui_format("launcher.setup.delete_title", {game->label});
        d.text = ui_format("launcher.setup.delete_text", {size_text(s.bytes[s.game])});
        button(SETUP_BUTTON_DELETE_NO, "launcher.setup.delete_no");
        if (!busy && !playing)
            button(SETUP_BUTTON_DELETE_YES, "launcher.setup.delete_yes");
        return d;
    }
    if (s.view == SETUP_VIEW_DEST) {
        const std::string current = game_folder(l, game);
        const std::string program_dir = data_folder_program(game->id);
        const std::string default_dir = data_folder_default(game->id);
        const bool writable = data_folder_program_writable();
        d.title = ui_format("launcher.setup.dest_title", {game->label});
        d.text = ui_text("launcher.setup.dest_text");
        d.rows.push_back({ui_text("launcher.setup.save_to"), data_folder_display(current), false});
        if (writable)
            d.rows.push_back({ui_text("launcher.setup.dest_program_row"), data_folder_display(program_dir),
                              data_folder_same(current, program_dir)});
        if (writable && !data_folder_same(current, program_dir))
            button(SETUP_BUTTON_DEST_PROGRAM, "launcher.setup.dest_program");
        button(SETUP_BUTTON_DEST_CUSTOM, "launcher.setup.dest_custom");
        if (!data_folder_same(current, default_dir))
            button(SETUP_BUTTON_DEST_DEFAULT, "launcher.setup.dest_default");
        button(SETUP_BUTTON_DEST_BACK, "launcher.setup.delete_no");
        return d;
    }
    if (s.view == SETUP_VIEW_DATA) {
        d.title = ui_format("launcher.setup.data", {game->label});
        d.text = ui_text("launcher.setup.data_text");
        for (int disc = 0; several && disc < game->disc_count; disc++) {
            const bool there = state.discs[static_cast<size_t>(disc)];
            d.rows.push_back(
                {disc_name(disc), ui_text(there ? "launcher.disc_converted" : "launcher.disc_missing"), there});
        }
        d.rows.push_back({ui_text("launcher.setup.save_to"), data_folder_display(game_folder(l, game)), false});
        d.rows.push_back({ui_text("launcher.setup.data_size"), size_text(s.bytes[s.game]), false});
        if (s.bytes_free)
            d.rows.push_back({ui_text("launcher.setup.data_free"), size_text(s.bytes_free), false});
        if (d.message.empty() && playing)
            d.message = ui_text("launcher.setup.data_playing");
        else if (d.message.empty() && c.running.load())
            d.message = ui_text("launcher.setup.other_running");
        if (!busy && state.main)
            button(SETUP_BUTTON_CHECK, "launcher.setup.data_check");
        button(SETUP_BUTTON_OPEN_FOLDER, "launcher.setup.data_folder");
        if (!busy && !playing)
            button(SETUP_BUTTON_DEST, "launcher.setup.dest_change");
        if (!busy && !playing && s.bytes[s.game])
            button(SETUP_BUTTON_DELETE, "launcher.setup.data_delete");
        button(SETUP_BUTTON_CLOSE, "launcher.setup.close");
        return d;
    }
    const std::vector<int> waiting = setup_waiting_discs(l, s.game);
    const std::string missing = setup_missing_discs(l, s.game);
    if (several || !waiting.empty() || step == SETUP_LOOKING) {
        for (int disc = 0; disc < game->disc_count; disc++) {
            const size_t i = static_cast<size_t>(disc);
            HomeDialogRow row;
            row.name = several ? disc_name(disc) : ui_text("launcher.disc");
            const std::string name = disc_choice_name(s.chosen[s.game][i], 44);
            if (setup_disc_converted(l, s.game, disc)) {
                row.value = ui_text("launcher.disc_converted");
                row.good = true;
            } else if (s.looks[s.game][i].state() == DISC_THERE) {
                row.value = name;
            } else if (s.looks[s.game][i].state() == DISC_CHECKING) {
                row.value = ui_format("launcher.setup.looking", {name});
            } else {
                row.value = s.chosen[s.game][i].empty() ? std::string(ui_text("launcher.setup.not_chosen"))
                                                        : ui_format("launcher.setup.not_found", {name});
            }
            d.rows.push_back(row);
        }
    }
    const bool other_running = c.running.load();
    switch (step) {
    case SETUP_READY:
        d.title = ui_format("launcher.setup.ready", {game->label});
        if (!missing.empty())
            d.text = ui_format("launcher.setup.missing_text", {missing});
        else
            d.rows.clear();
        if (!l->session && !other_running)
            button(SETUP_BUTTON_PLAY, "launcher.play");
        break;
    case SETUP_NOT_CONVERTED:
        d.title = ui_format(several ? "launcher.setup.convert_discs" : "launcher.setup.convert_disc", {game->label});
        d.text = ui_text("launcher.setup.convert_text");
        /* Also for a launcher that was ended meanwhile, as a phone does with a program in the background. */
        if (d.message.empty() && !other_running && setup_begun(l, s.game))
            d.message = ui_text("launcher.convert.stopped");
        break;
    case SETUP_GRAPHICS:
        d.title = ui_format("launcher.setup.graphics", {game->label});
        d.text = ui_text(state.render ? "launcher.render_pack_old" : "launcher.no_render_pack");
        d.rows.clear();
        if (!other_running)
            button(SETUP_BUTTON_GRAPHICS, "launcher.build_render_pack");
        break;
    case SETUP_LOOKING:
        d.title = ui_text("launcher.setup.checking");
        d.text = ui_text("launcher.setup.looking_text");
        break;
    case SETUP_UNSUPPORTED:
    case SETUP_NO_DISC:
    case SETUP_CONVERTING: {
        d.title = ui_format(several ? "launcher.setup.choose_discs" : "launcher.setup.choose_disc", {game->label});
        /* The North American discs, then the Japanese ones of the game that has them. */
        std::string codes, japanese;
        for (int disc = 0; disc < game->disc_count; disc++) {
            codes += std::string(disc ? ", " : "") + game->discs[disc].product_code;
            if (game->discs[disc].jp_product_code && game->discs[disc].jp_product_code[0])
                japanese += std::string(japanese.empty() ? "" : ", ") + game->discs[disc].jp_product_code;
        }
        std::string programs = game->discs[0].product_code;
        if (!japanese.empty()) {
            codes += " / " + japanese;
            programs += std::string(" / ") + game->discs[0].jp_product_code;
        }
        d.text = step == SETUP_UNSUPPORTED
                     ? ui_format("launcher.unsupported_program", {state.identity.program, programs})
                     : ui_format(several ? "launcher.setup.choose_discs_text" : "launcher.setup.choose_disc_text", {codes});
        /* A disc chosen before that is gone. */
        const std::string &before = s.chosen[s.game][0];
        if (!several && step == SETUP_NO_DISC && !before.empty() && d.message.empty())
            d.message = ui_format("launcher.setup.not_found", {disc_choice_name(before, 44)});
        break;
    }
    }
    if (step != SETUP_READY || !missing.empty()) {
        d.rows.push_back({ui_text("launcher.setup.save_to"), data_folder_display(game_folder(l, game)), false});
        if (s.bytes_free)
            d.rows.push_back({ui_text("launcher.setup.data_free"), size_text(s.bytes_free), false});
    }
    if (!waiting.empty() && !other_running)
        button(SETUP_BUTTON_CONVERT, waiting.size() > 1 ? "launcher.setup.convert_all" : "launcher.convert");
    if (other_running && d.message.empty())
        d.message = ui_text("launcher.setup.other_running");
    /* A finished game asks for no disc, and one whose graphics are missing has its discs. */
    if (step != SETUP_GRAPHICS && (step != SETUP_READY || !missing.empty())) {
        button(SETUP_BUTTON_FILE, waiting.empty() ? "launcher.setup.choose_file" : "launcher.setup.choose_another");
        button(SETUP_BUTTON_FOLDER, "launcher.setup.choose_folder");
    }
    if (!other_running && !playing && (step != SETUP_READY || !missing.empty()))
        button(SETUP_BUTTON_DEST, "launcher.setup.dest_change");
    button(SETUP_BUTTON_CLOSE, "launcher.setup.close");
    return d;
}

void setup_play(Launcher *l, size_t index) {
    l->setup.open = false;
    l->play_requested = true;
    l->play_game = app_games()[index];
}

/* Play on the main screen: starts a game that is ready and opens the dialog of one that is not. */
void setup_press_play(Launcher *l, size_t index) {
    if (l->play_requested || l->mods.stage == MODS_STAGE_COPYING)
        return;
    const bool ready = setup_step(l, index) == SETUP_READY;
    if (ready && setup_missing_discs(l, index).empty()) {
        if (l->session)
            return;
        /* One conversion at a time, and the mods of a game are prepared on its thread. */
        if (!l->conversion.running.load()) {
            setup_play(l, index);
            return;
        }
    }
    setup_open(l, index);
}

void setup_button(Launcher *l, int id) {
    SetupScreen &s = l->setup;
    switch (id) {
    case SETUP_BUTTON_FILE: setup_choose(l, false); break;
    case SETUP_BUTTON_FOLDER: setup_choose(l, true); break;
    case SETUP_BUTTON_DEST:
        if (!l->conversion.running.load() && !l->play_requested && !setup_playing(l, s.game)) {
            s.dest_return = s.view == SETUP_VIEW_DATA ? SETUP_VIEW_DATA : SETUP_VIEW_STEP;
            s.message.clear();
            s.view = SETUP_VIEW_DEST;
        }
        break;
    case SETUP_BUTTON_DEST_PROGRAM:
        s.view = s.dest_return;
        setup_take_dest(l, s.game, data_folder_program(app_games()[s.game]->id));
        break;
    case SETUP_BUTTON_DEST_CUSTOM:
        s.view = s.dest_return;
        setup_choose_dest(l);
        break;
    case SETUP_BUTTON_DEST_DEFAULT:
        s.view = s.dest_return;
        setup_take_dest(l, s.game, data_folder_default(app_games()[s.game]->id));
        break;
    case SETUP_BUTTON_DEST_BACK: s.view = s.dest_return; break;
    case SETUP_BUTTON_CONVERT:
        s.waiting_before = static_cast<int>(setup_waiting_discs(l, s.game).size());
        setup_convert(l, s.game);
        break;
    case SETUP_BUTTON_GRAPHICS:
        if (l->conversion.running.load() || l->play_requested)
            break;
        s.message.clear();
        s.converting = true;
        s.waiting_before = 0;
        s.converting_game = s.game;
        start_conversion(l, app_games()[s.game], std::string());
        break;
    case SETUP_BUTTON_PLAY:
        if (!l->session && !l->play_requested && !l->conversion.running.load() && l->mods.stage != MODS_STAGE_COPYING)
            setup_play(l, s.game);
        break;
    case SETUP_BUTTON_STOP: l->conversion.cancel.store(true); break;
    case SETUP_BUTTON_CHECK:
        if (l->conversion.running.load() || l->play_requested)
            break;
        s.message.clear();
        s.converting = true;
        s.converting_game = s.game;
        start_data_check(l, app_games()[s.game]);
        break;
    case SETUP_BUTTON_OPEN_FOLDER:
        s.message =
            zp_open_folder(game_folder(l, app_games()[s.game]).c_str()) ? "" : ui_text("launcher.setup.data_no_folder");
        break;
    case SETUP_BUTTON_DELETE:
        s.message.clear();
        s.view = SETUP_VIEW_DELETE;
        break;
    case SETUP_BUTTON_DELETE_YES: setup_delete(l); break;
    case SETUP_BUTTON_DELETE_NO: s.view = SETUP_VIEW_DATA; break;
    case SETUP_BUTTON_HIDE:
    case SETUP_BUTTON_CLOSE:
    case HOME_DIALOG_BACK:
        if (id == HOME_DIALOG_BACK && s.check.started) {
            s.check.cancel.store(true);
            break;
        }
        /* Back from the question goes to the data it was asked from. */
        if (id == HOME_DIALOG_BACK && s.view == SETUP_VIEW_DELETE)
            s.view = SETUP_VIEW_DATA;
        else if (id == HOME_DIALOG_BACK && s.view == SETUP_VIEW_DEST)
            s.view = s.dest_return;
        else
            s.open = false;
        break;
    default: break;
    }
}

} // namespace

/* Tests only (click=XxY): the pointer's events of one click, a frame apart, once the screen is laid out. */
void test_click(Launcher *l) {
    const int step = l->frames - 30;
    if (!l->test_click || step < 0 || step > 2)
        return;
    ZpEvent event = {};
    event.type = step == 0 ? ZP_EVENT_MOUSE_MOVE : ZP_EVENT_MOUSE_BUTTON;
    event.x = l->test_mouse_x;
    event.y = l->test_mouse_y;
    if (step > 0) {
        event.a = 1;
        event.b = step == 1;
    }
    home_event(l->home, &event);
}

/* What a row of the settings screen asks for: a file or folder, a save to move, or a folder to
 * look at. */
void update_check_now(Launcher *l);

void follow_link(Launcher *l, int link, const SettingsRow &row) {
    if (path_pick_open(l->path_pick, link, l->settings.registry, l->window))
        return;
    if (saves_pick_open(&l->saves, link, game_by_id(row.game), row.slot, l->window))
        return;
    switch (link) {
    case SETTINGS_LINK_LICENSES: open_licenses(l, row.folder); return;
    case SETTINGS_LINK_CHECK_UPDATES: update_check_now(l); return;
    case SETTINGS_LINK_PORTABLE:
        if (portable_mode_set(!portable_mode_marker_exists())) {
            zlog_write(l->log, ZLOG_INFO, "portable mode marker %s (takes effect on next launch)",
                       portable_mode_marker_exists() ? "created" : "removed");
            home_reload_settings(l->home);
        }
        return;
    default: return;
    }
}

/* The main screen's frame: its list of episodes from the games' data, the dialog that sets a game up,
 * and what was chosen on them. */
/* ---- The update check (update.h) ---- */

enum { UPDATE_BUTTON_PAGE = 1, UPDATE_BUTTON_LATER, UPDATE_BUTTON_SKIP, UPDATE_BUTTON_CLOSE };

/* This program's version as its releases are called: the Android version counts its own. */
std::string update_own_version(void) {
    char version[64];
    return zp_package_version(version, sizeof(version)) ? version : ZOHAR_VERSION;
}

void update_begin(Launcher *l) {
    if (!l->updater) {
        UpdateSetup setup;
        setup.version = update_own_version();
        setup.user_agent = achievements_product();
        setup.source = l->args.update_source;
        setup.log = l->log;
        l->updater = update_create(setup);
    }
    l->update_answered = false;
    update_check(l->updater);
}

/* At the start: looks for a new release only when the user turned the check on. Tests and automated
 * runs look only when they ask for it, with --update-source or the word update of --launcher-open. */
void update_start(Launcher *l) {
    const bool test = !l->args.update_source.empty() || open_word(l->args.launcher_open, "update", nullptr);
    const bool plain_start = l->args.launcher_open.empty() && l->args.launcher_frames == 0 && !l->args.hidden;
    if (l->automatic || l->args.no_update_check || !zcfg_get_bool(l->settings.update.check) || (!plain_start && !test))
        return;
    update_begin(l);
}

/* Check for updates on the Settings screen: the answer shows whatever it is, over the settings. */
void update_check_now(Launcher *l) {
    l->update_manual = true;
    if (update_busy(l->updater)) {
        l->update_answered = false; /* the dialog follows the check that runs, from the start or before */
        return;
    }
    update_begin(l);
}

/* Whether another of the launcher's dialogs or screens is in front: the question of a check at the
 * start waits for it. */
bool update_waits(Launcher *l) {
    return l->pied_piper_prompt || saves_pick_active(&l->saves) || !l->notice.empty() ||
           l->mods.stage != MODS_STAGE_IDLE || l->mods.failed || home_settings_shown(l->home) ||
           home_account_asks(l->home) || home_mods(l->home) || l->setup.open;
}

/* The check's dialog, when one is to show. */
bool update_dialog(Launcher *l, HomeDialog *d) {
    if (!l->updater || !l->home || l->update_answered)
        return false;
    const UpdateState s = update_state(l->updater);
    if (!l->update_manual &&
        (s.stage != UPDATE_FOUND || update_waits(l) || s.version == zcfg_get_string(l->settings.update.skipped)))
        return false;
    d->title = ui_text("launcher.update.title");
    switch (s.stage) {
    case UPDATE_CHECKING:
        d->text = ui_text("launcher.update.checking");
        d->buttons = {{UPDATE_BUTTON_CLOSE, ui_text("launcher.update.close")}};
        return true;
    case UPDATE_FOUND:
        d->text = message_text("launcher.update.text", {s.version, update_own_version()});
        d->buttons = {{UPDATE_BUTTON_PAGE, ui_text("launcher.update.page")},
                      {UPDATE_BUTTON_LATER, ui_text("launcher.update.later")},
                      {UPDATE_BUTTON_SKIP, ui_text("launcher.update.skip")}};
        return true;
    case UPDATE_CURRENT:
        d->text = message_text("launcher.update.current", {update_own_version()});
        d->buttons = {{UPDATE_BUTTON_CLOSE, ui_text("launcher.update.close")}};
        return true;
    case UPDATE_FAILED:
        d->text = ui_text("launcher.update.failed");
        d->message = s.why;
        d->buttons = {{UPDATE_BUTTON_CLOSE, ui_text("launcher.update.close")}};
        return true;
    default: return false;
    }
}

void update_answer(Launcher *l, int choice) {
    if (choice == HOME_DIALOG_NONE)
        return;
    const UpdateState s = update_state(l->updater);
    static const char *const kChoices[] = {"", "open the release page", "later", "skip this version", "close"};
    zlog_write(l->log, ZLOG_INFO, "update check: answered %s",
               choice >= UPDATE_BUTTON_PAGE && choice <= UPDATE_BUTTON_CLOSE ? kChoices[choice] : "by leaving");
    if (choice == UPDATE_BUTTON_PAGE && !zp_open_url(s.page.c_str())) {
        zlog_write(l->log, ZLOG_WARN, "the browser could not be opened for '%s'", s.page.c_str());
        l->notice_title = ui_text("launcher.update.title");
        l->notice = message_text("launcher.update.open_failed", {s.page});
    }
    if (choice == UPDATE_BUTTON_SKIP)
        zcfg_set_string(l->settings.update.skipped, s.version.c_str());
    l->update_answered = true;
    l->update_manual = false;
}

/* --launcher-open update=page|later|skip answers the question for tests (page logs the address
 * instead of opening the browser). */
void update_poll(Launcher *l) {
    std::string answer;
    if (!l->updater || l->update_answered || !open_word(l->args.launcher_open, "update", &answer))
        return;
    const UpdateState s = update_state(l->updater);
    if (s.stage != UPDATE_FOUND && s.stage != UPDATE_CURRENT && s.stage != UPDATE_FAILED)
        return;
    if (s.stage == UPDATE_FOUND && answer == "page") {
        zlog_write(l->log, ZLOG_INFO, "update check: the test would open %s", s.page.c_str());
        l->update_answered = true;
    } else {
        update_answer(l, s.stage == UPDATE_FOUND && answer == "skip" ? UPDATE_BUTTON_SKIP : UPDATE_BUTTON_LATER);
    }
}

void home_frame(Launcher *l) {
    /* Not while the window's size changes: reading the data takes longer than a frame. */
    if (!home_resizing(l->home) && read_data_state(l, false))
        setup_look(l);
    const std::vector<const ZGameModule *> &games = app_games();
    std::vector<HomeEpisode> episodes;
    for (size_t i = 0; i < games.size(); i++) {
        const std::string subtitle_key = std::string("launcher.home.subtitle.") + games[i]->id;
        const std::string subtitle = zstr_known(subtitle_key.c_str()) ? ui_text(subtitle_key.c_str()) : "";
        HomeEpisode episode;
        episode.id = games[i]->id;
        episode.title = games[i]->label;
        episode.subtitle = subtitle;
        episode.greyed = setup_step(l, i) == SETUP_NO_DISC;
        if (i < l->art.pictures.size() && !l->art.pictures[i].empty()) {
            episode.art = l->art.pictures[i];
            episode.art_stamp = l->art.stamps[i];
            episode.art_shift = art_recipe(games[i], l->art.shown[i])->shift;
            episode.art_keep = art_recipe(games[i], l->art.shown[i])->keep;
            episode.arts = l->art.all[i];
        }
        episodes.push_back(std::move(episode));
    }
    /* After the episodes, the fan recreation of Pied Piper: a link to its page, opened after a question. */
    HomeEpisode pied_piper;
    pied_piper.id = "pied_piper";
    pied_piper.title = ui_text("launcher.pied_piper.title");
    pied_piper.subtitle = ui_text("launcher.pied_piper.note");
    episodes.push_back(std::move(pied_piper));
    const int pied_piper_index = static_cast<int>(games.size());
    /* The bar at the bottom shows the state of the selected episode. */
    const int selected = home_selected(l->home);
    const bool listed = selected >= 0 && selected < static_cast<int>(games.size());
    const size_t index = listed ? static_cast<size_t>(selected) : 0;
    home_update(l->home, episodes, listed ? setup_status(l, index) : std::string(),
                listed && l->setup.bytes[index] > 0);
    if (l->open_episode >= 0) {
        home_select(l->home, l->open_episode);
        l->open_episode = -1;
    }

    const int choice = home_take_dialog(l->home);
    std::string typed = home_dialog_text(l->home);
    /* Dispatch the user's answer to the dialog that was on screen before polling async OS dialogs,
     * so a newly finished picker cannot hijack a button click meant for another dialog. */
    if (l->automatic) {
        if (choice == SETUP_BUTTON_STOP)
            l->conversion.cancel.store(true);
    } else if (l->update_shown) {
        update_answer(l, choice);
    } else if (l->pied_piper_prompt) {
        if (choice == 1 && !zp_open_url(kPiedPiperUrl)) {
            zlog_write(l->log, ZLOG_WARN, "the browser could not be opened for '%s'", kPiedPiperUrl);
            l->notice_title = ui_text("launcher.pied_piper.title");
            l->notice = ui_text("launcher.pied_piper.open_failed");
        }
        if (choice != HOME_DIALOG_NONE)
            l->pied_piper_prompt = false;
    } else if (saves_pick_active(&l->saves)) {
        if (saves_pick_answer(&l->saves, choice, l->window, saves_target(l)))
            home_reload_settings(l->home);
    } else if (!l->notice.empty())
        l->notice = choice == HOME_DIALOG_NONE ? l->notice : "";
    else if (l->mods.stage != MODS_STAGE_IDLE || l->mods.failed)
        mods_answer(l, choice);
    else if (home_settings_shown(l->home) || home_account_asks(l->home))
        home_settings_answer(l->home, choice, typed);
    else if (home_mods(l->home))
        mods_answer(l, choice);
    else
        setup_button(l, choice);
    wipe_secret(typed);
    mods_poll(l);
    update_poll(l);
    bool saves_reload = false;
    saves_pick_poll(&l->saves, saves_target(l), &saves_reload);
    if (saves_reload)
        home_reload_settings(l->home);
    path_pick_take(l->path_pick);
    SettingsRow row;
    const int link = home_take_link(l->home, &row);
    follow_link(l, link, row);
    if (LauncherMods *shown = home_mods(l->home))
        mods_request(l, shown);
    switch (home_take_action(l->home)) {
    case HOME_PLAY:
        if (listed)
            setup_press_play(l, index);
        l->pied_piper_prompt = l->pied_piper_prompt || selected == pied_piper_index;
        break;
    case HOME_EPISODE:
        l->pied_piper_prompt = l->pied_piper_prompt || selected == pied_piper_index;
        /* A click on a game that is not finished setting up (including a missing disc) opens its setup dialog. */
        if (listed && (setup_step(l, index) != SETUP_READY || !setup_missing_discs(l, index).empty()))
            setup_open(l, index);
        break;
    case HOME_DATA:
        if (listed)
            setup_open_data(l, index);
        break;
    case HOME_QUIT: l->quit = true; break;
    case HOME_RESUME:
    case HOME_NONE: break;
    }
    HomeDialog question;
    bool update_now = false;
    if (l->automatic) {
        question = conversion_dialog(l);
        question.text.clear(); /* it speaks of Hide */
        question.buttons = {{SETUP_BUTTON_STOP, ui_text("launcher.convert.stop")}};
        home_set_dialog(l->home, &question);
    } else if ((update_now = update_dialog(l, &question))) {
        home_set_dialog(l->home, &question);
    } else if (l->pied_piper_prompt) {
        question.title = ui_text("launcher.pied_piper.modal_title");
        question.text = std::string(ui_text("launcher.pied_piper.modal_text")) + "\n" + kPiedPiperUrl;
        question.buttons = {{1, ui_text("launcher.pied_piper.accept")}, {2, ui_text("launcher.pied_piper.cancel")}};
        home_set_dialog(l->home, &question);
    } else if (saves_pick_dialog(&l->saves, &question)) {
        home_set_dialog(l->home, &question);
    } else if (!l->notice.empty()) {
        question.title = l->notice_title;
        question.message = l->notice;
        question.buttons = {{1, ui_text("launcher.setup.close")}};
        home_set_dialog(l->home, &question);
    } else if (mods_dialog(l, &question)) {
        home_set_dialog(l->home, &question);
    } else if (home_settings_shown(l->home) || home_account_asks(l->home)) {
        home_set_dialog(l->home, home_settings_question(l->home, &question) ? &question : nullptr);
    } else if (home_mods(l->home)) {
        home_set_dialog(l->home, nullptr);
    } else if (l->setup.open) {
        home_select(l->home, static_cast<int>(l->setup.game));
        const HomeDialog dialog = setup_dialog(l);
        home_set_dialog(l->home, &dialog);
    } else {
        home_set_dialog(l->home, nullptr);
    }
    l->update_shown = update_now;
    const bool tapped = home_take_field_tap(l->home);
    const int typing = home_typing(l->home);
    if (typing != l->typing || (tapped && typing != ZP_TYPING_NONE)) {
        l->typing = typing;
        zp_window_text_input(l->window, typing);
    }
    if (settings_autosave_flush(l->settings.autosave)) {
        const bool failed = settings_autosave_result(l->settings.autosave) != Z_OK;
        if (failed && !l->unsaved_told) {
            l->notice_title = ui_text("problem.save.settings");
            l->notice = ui_text("launcher.options.not_saved");
        }
        l->unsaved_told = failed;
    }
}

/* Draws the launcher at the size the window has now. */
void draw_frame(Launcher *l) {
    if (!l->render)
        return;
    int w = 0, h = 0;
    zp_window_get_drawable(l->window, &w, &h, nullptr);
    if (w <= 0 || h <= 0)
        return;
    if (w != l->width || h != l->height) {
        l->width = w;
        l->height = h;
        zr_context_resize_quietly(l->render, w, h);
        if (l->home)
            home_resize(l->home, w, h);
    }
    if (l->home) {
        test_click(l);
        home_frame(l);
        zr_context_set_interface(l->render, home_build(l->home));
    }
    ZrFrame *frame = zr_frame_begin(l->render);
    zr_clear(frame, 1, 1, 0x00181410u);
    zr_frame_submit(frame); /* waits for the display, so the loop does not spin */
    l->drawn_ns = zp_time_ns();
}

/* zp_set_window_redraw_callback: the window has a new size, or Windows holds this thread while the user
 * drags the window. The frame is on the screen before this returns, so that the system never shows the
 * window's new size with a picture of the old one. */
void redraw_held(void *user) {
    Launcher *l = static_cast<Launcher *>(user);
    if ((!l->args.hidden && !zp_window_shown(l->window)) || !l->render)
        return;
    int w = 0, h = 0;
    zp_window_get_drawable(l->window, &w, &h, nullptr);
    /* With the same size it is only the animation and a conversion's progress that go on. */
    if (w == l->width && h == l->height && zp_time_ns() - l->drawn_ns < 1000000000ull / 60)
        return;
    setup_poll(l);
    draw_frame(l);
    zr_context_finish(l->render);
}

/* zp_set_surface_callback: Android takes the window's surface away while the launcher is not in front (also
 * while a game it started plays, whose activity lies over it) and holds this thread until it is back. The
 * launcher lets go of the surface and takes the window's new one afterwards. Without a device (hidden for a
 * game) there is nothing to do: the device that session_ended makes takes the window's surface of then. */
void surface_changed(void *user, bool present) {
    Launcher *l = static_cast<Launcher *>(user);
    if (!l->render)
        return;
    if (!present) {
        zr_context_set_window(l->render, nullptr, 0, 0);
        return;
    }
    ZpNativeHandle native = {};
    int w = 0, h = 0;
    zp_window_get_drawable(l->window, &w, &h, nullptr);
    if (zp_window_native_handle(l->window, &native) != Z_OK || !zr_context_set_window(l->render, &native, w, h))
        zlog_write(l->log, ZLOG_ERROR, "the window's surface did not come back");
    l->width = l->height = 0; /* the next frame lays the screen out again */
}

/* The program control Window mode, and Alt+Enter: the launcher's full screen on or off. A press that is being
 * captured for a binding is not one. */
bool switch_fullscreen(void *user, bool down) {
    Launcher *l = static_cast<Launcher *>(user);
    if (!down || l->automatic || l->always_fullscreen || l->capturing)
        return false;
    ZcfgOption *option = l->settings.ui.launcher_window;
    zcfg_set_int(option, zcfg_get_int(option) == UI_LAUNCHER_FULLSCREEN ? UI_LAUNCHER_WINDOWED : UI_LAUNCHER_FULLSCREEN);
    if (l->home)
        home_reload_settings(l->home);
    return true;
}

bool alt_enter(const ZpEvent &event) {
    ZiBinding enter = {}, keypad = {};
    return event.type == ZP_EVENT_KEY_DOWN && (event.c & ZP_KEY_MOD_ALT) &&
           zi_source_parse("key:Return", &enter) == Z_OK && zi_source_parse("key:KeypadEnter", &keypad) == Z_OK &&
           (event.a == enter.code || event.a == keypad.code);
}

/* The setting Display, as a text that changes with it. The window follows a change of the setting only, so
 * that it stays where the user drags it. */
std::string display_setting(const Launcher *l) {
    const DisplayOptions &o = l->settings.display;
    return std::to_string(zcfg_get_int(o.display)) + " " + zcfg_get_string(o.display_name);
}

int wanted_window_mode(const Launcher *l) {
    const bool full = l->always_fullscreen ||
                      (!l->automatic && zcfg_get_int(l->settings.ui.launcher_window) == UI_LAUNCHER_FULLSCREEN);
    return full ? ZP_BORDERLESS : ZP_WINDOWED;
}

/* The graphics device of the window. */
bool start_graphics(Launcher *l) {
    int w = 0, h = 0;
    zp_window_get_drawable(l->window, &w, &h, nullptr);
    ZpNativeHandle native = {};
    if (zp_window_native_handle(l->window, &native) != Z_OK)
        return false;
    ZrContextDesc render_desc = {};
    render_desc.window = &native;
    render_desc.window_width = w;
    render_desc.window_height = h;
    render_desc.menus_only = true;
    l->render = zr_context_create(&render_desc);
    return l->render != nullptr;
}

/* While the game plays, the launcher holds no graphics device: its memory on the graphics card, and the
 * driver's beside it in the launcher's own, are the game's. The screens keep their state and make their
 * textures and letters again with the next device. */
void stop_graphics(Launcher *l) {
    if (!l->render)
        return;
    if (l->home)
        home_set_gpu(l->home, nullptr);
    zr_context_destroy(l->render);
    l->render = nullptr;
    zlog_write(l->log, ZLOG_INFO, "the launcher let go of its graphics device while the game plays");
}

/* Hides the window for the game that was started, when its window has taken the focus. Until then the launcher
 * stays, so that the screen is never empty and the system lets the new window come to the front. A system that
 * does not tell of the focus gets the time that a first start needs, which builds the shaders. */
void hide_for_game(Launcher *l, bool focus_lost) {
    const uint64_t kLongestWaitNs = 15000000000ull;
    if (!l->session || !l->hide_for_game || (!focus_lost && zp_time_ns() - l->session_ns < kLongestWaitNs))
        return;
    bool picker_open = l->path_pick->option != nullptr;
    if (!picker_open) {
        std::lock_guard<std::mutex> lock(l->setup.pick->mutex);
        picker_open = l->setup.pick->open;
    }
    if (!picker_open) {
        std::lock_guard<std::mutex> lock(l->mods.dialog->mutex);
        picker_open = l->mods.dialog->open;
    }
    if (!picker_open) {
        std::lock_guard<std::mutex> lock(l->saves.pick->mutex);
        picker_open = l->saves.pick->open;
    }
    if (picker_open)
        return;
    l->hide_for_game = false;
    if (l->conversion.running.load() || l->mods.stage == MODS_STAGE_COPYING || l->setup.check.started)
        return;
    l->hidden_for_game = true;
    zp_window_hide(l->window);
    stop_graphics(l);
}

/* The game has ended, in whatever way: the launcher is back in front if it was hidden or asked for. */
void session_ended(Launcher *l, int reason) {
    if (reason == Z_EXIT_TO_DESKTOP) {
        l->quit = true;
        return;
    }
    const bool back = l->hidden_for_game || reason == Z_EXIT_TO_LAUNCHER;
    if (!l->render) {
        /* The device again, and a first frame drawn before the window shows, so that it never shows empty. */
        const uint64_t start = zp_time_ns();
        if (!start_graphics(l)) {
            zlog_write(l->log, ZLOG_ERROR, "%s", ui_gpu_failure_text(true).c_str());
            l->quit = true;
            return;
        }
        if (l->home)
            home_set_gpu(l->home, zr_context_gpu(l->render));
        l->width = l->height = 0;
        draw_frame(l);
        zr_context_finish(l->render);
        zlog_write(l->log, ZLOG_INFO, "the launcher's graphics device is back after %.2f s",
                   static_cast<double>(zp_time_ns() - start) / 1e9);
    }
    if (l->hidden_for_game)
        zp_window_show(l->window);
    l->hidden_for_game = l->hide_for_game = false;
    if (back && !l->args.hidden)
        zp_window_raise(l->window);
    /* A session that ends with an error has said which. A crash could not. */
    if (reason != Z_EXIT_QUIT && reason != Z_EXIT_TO_LAUNCHER && reason != Z_EXIT_ERROR) {
        l->notice_title = ui_text("launcher.crashed.title");
        l->notice = ui_text("launcher.crashed");
    }
}

/* The index of a category of the settings screen by its id, the first one for another word. */
int category_index(const std::string &id) {
    for (int i = 0; settings_rows_category(i); i++)
        if (id == settings_rows_category(i))
            return i;
    return 0;
}

/* --launcher-open saves: the page of the saves. Tests only: import=PATH, export=SLOT:PATH and export=all:PATH act on
 * the saves of saves=ID, the first game without it, as if the system's dialog had chosen that file. */
void open_saves(Launcher *l) {
    SettingsPage page;
    page.kind = SETTINGS_PAGE_SAVES;
    home_show_settings(l->home, category_index("saves"));
    home_open_page(l->home, page);
    std::string path;
    const ZGameModule *game = app_games()[open_game(l, "saves")];
    const bool import = open_word(l->args.launcher_open, "import", &path);
    const bool exporting = !import && open_word(l->args.launcher_open, "export", &path);
    const size_t colon = path.find(':');
    if (!import && (!exporting || colon == std::string::npos))
        return;
    bool all = false;
    int slot = 0;
    if (exporting) {
        all = path.substr(0, colon) == "all";
        slot = std::atoi(path.substr(0, colon).c_str());
        path = path.substr(colon + 1);
    }
    saves_pick_inject(&l->saves, game, exporting, all, slot, path);
}

/* The screen that --launcher-open names: settings=CATEGORY, mods=ID, or a page of the settings (saves, controls,
 * about). down=N moves N rows down, pad=shapes|xbox|nintendo shows that controller's button prompts. */
void open_screen(Launcher *l) {
    std::string category, down, pad;
    SettingsPage page;
    bool opened = true;
    if (open_word(l->args.launcher_open, "settings", &category)) {
        home_show_settings(l->home, category_index(category));
    } else if (open_word(l->args.launcher_open, "mods", nullptr)) {
        home_show_mods(l->home, static_cast<int>(open_game(l, "mods")));
    } else if (open_word(l->args.launcher_open, "saves", nullptr)) {
        open_saves(l);
    } else if (open_word(l->args.launcher_open, "controls", nullptr)) {
        page.kind = SETTINGS_PAGE_CONTROLS;
        home_show_settings(l->home, category_index("controls"));
        home_open_page(l->home, page);
    } else if (open_word(l->args.launcher_open, "about", nullptr)) {
        page.kind = SETTINGS_PAGE_LICENSES;
        home_show_settings(l->home, category_index("advanced"));
        home_open_page(l->home, page);
    } else {
        opened = false;
    }
    ZiBinding key = {};
    if (opened && open_word(l->args.launcher_open, "down", &down) && zi_source_parse("key:Down", &key) == Z_OK) {
        ZpEvent event = {};
        event.type = ZP_EVENT_KEY_DOWN;
        event.a = key.code;
        for (int i = 0; i < std::atoi(down.c_str()); i++)
            home_event(l->home, &event);
    }
    if (open_word(l->args.launcher_open, "pad", &pad)) {
        if (pad == "shapes" || pad == "ps")
            home_set_pad_family(l->home, ZP_GAMEPAD_SHAPES);
        else if (pad == "xbox")
            home_set_pad_family(l->home, ZP_GAMEPAD_XBOX);
        else if (pad == "nintendo")
            home_set_pad_family(l->home, ZP_GAMEPAD_NINTENDO);
        else if (pad == "touch")
            home_set_pad_family(l->home, HOME_FAMILY_TOUCH);
    }
}

/* convert=DISC converts into the data of the game the disc belongs to, or for the game game=ID names as a
 * person would; render[=ID] builds the render pack of that game or of the first game whose main pack is there. */
void start_automatic(Launcher *l) {
    std::string disc, id;
    if (open_word(l->args.launcher_open, "convert", &disc)) {
        start_conversion(l, open_word(l->args.launcher_open, "game", &id) ? app_find_game(id) : nullptr, disc);
        return;
    }
    open_word(l->args.launcher_open, "render", &id);
    read_data_state(l, true);
    const ZGameModule *target = id.empty() ? nullptr : app_find_game(id);
    for (size_t i = 0; i < app_games().size() && !target && id.empty(); i++)
        if (l->data[i].main)
            target = app_games()[i];
    start_conversion(l, target ? target : app_games().front(), std::string());
}

#ifdef __ANDROID__
/* Makes the folder of each game's data, for a computer to copy into (android/README.md): adb push copies files into a
 * folder of the application, but fails when it has to make the folder itself. */
void make_data_folders(int log) {
    for (const ZGameModule *game : app_games()) {
        const std::string folder = data_folder_resolve(game, nullptr);
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        if (ec)
            zlog_write(log, ZLOG_WARN, "the folder %s cannot be made: %s", folder.c_str(), ec.message().c_str());
    }
}
#endif

int app_run_launcher(const AppArgs &args) {
    Launcher l;
    l.args = args;
    l.log = zlog_channel("launcher");
    if (zp_init("zohar") != Z_OK)
        return Z_EXIT_ERROR;
    if (args.data_dir.empty())
        display_own_shader_cache();
    log_file_start("launcher", l.log);
#ifdef __ANDROID__
    make_data_folders(l.log);
#endif

    l.automatic = open_word(args.launcher_open, "convert", nullptr) || open_word(args.launcher_open, "render", nullptr);
    /* An automated run has no one to press Play: it starts the first game that has data. */
    if (!l.automatic && args.launcher_frames == 0 && (args.frame_limit > 0 || args.hidden)) {
        ZcfgRegistry *probe = zcfg_registry_create();
        std::vector<std::string> game_ids;
        for (const ZGameModule *game : app_games())
            game_ids.push_back(game->id);
        data_folder_register_options(probe, game_ids);
        char cfg_folder[1024];
        if (zp_path(ZP_PATH_CONFIG, cfg_folder, sizeof(cfg_folder)) == Z_OK)
            zcfg_load(probe, (std::string(cfg_folder) + "settings.toml").c_str());
        for (const ZGameModule *game : app_games()) {
            if (!args.pack.empty() || game_data_state(game, data_folder_resolve(game, probe)).main) {
                zcfg_registry_destroy(probe);
                return start_session(&l, game, true) == Z_EXIT_ERROR ? Z_EXIT_ERROR : Z_EXIT_QUIT;
            }
        }
        zcfg_registry_destroy(probe);
        zlog_write(l.log, ZLOG_ERROR, "no game data was found");
        return Z_EXIT_ERROR;
    }

    /* The settings come before the window, which opens the way they say. */
    zi_init();
    ui_strings_register();
    settings_open(l.settings, l.log);
    /* The main screen's picture is read while the window and the graphics card start, so that it
     * shows with the first frame. */
    if (!l.automatic)
        for (const ZGameModule *game : app_games()) {
            const std::string folder = game_folder(&l, game);
            if (const int shown = art_shown(game, folder); shown >= 0) {
                ui_art_preload(art_picture_path(folder, shown));
                break;
            }
        }
    l.controls = program_controls_create(l.settings.input.program);
    program_controls_on(l.controls, "window_mode", switch_fullscreen, &l);
    ZpWindowDesc desc = {};
    desc.title = kProgramName;
    desc.width = 900;
    desc.height = 600;
    /* window=WxH: another size, to see the screens in a small window. */
    std::string size;
    if (open_word(args.launcher_open, "window", &size))
        std::sscanf(size.c_str(), "%dx%d", &desc.width, &desc.height);
    l.always_fullscreen = !args.hidden && zp_in_gamescope();
    desc.mode = wanted_window_mode(&l);
    desc.display = display_chosen(l.settings.display);
    l.display = display_setting(&l);
    desc.hidden = args.hidden;
    l.window = zp_window_create(&desc);
    if (!l.window)
        return Z_EXIT_ERROR;
    int w = 0, h = 0;
    zp_window_get_drawable(l.window, &w, &h, nullptr);
    if (!start_graphics(&l)) {
        const std::string english = ui_gpu_failure_text(true);
        zlog_write(l.log, ZLOG_ERROR, "%s", english.c_str());
        if (!args.hidden) {
            ui_apply_language_from_settings(l.log);
            zp_message_box(kProgramName, ui_gpu_failure_text(false).c_str(), true);
        }
        return Z_EXIT_ERROR;
    }
    setup_start(&l);
    apply_open_words(&l);
    /* The interface language, followed from now on. */
    ui_start(l.settings.ui, nullptr, l.log);
    l.home = home_create(zr_context_gpu(l.render), w, h, l.log);
    if (!l.home && !l.automatic) {
        zlog_write(l.log, ZLOG_ERROR, "the launcher's screens cannot be loaded");
        if (!args.hidden)
            zp_message_box(kProgramName, ui_text("launcher.no_screens"), true);
        l.quit = true;
    }
    if (open_word(args.launcher_open, "episode", nullptr))
        l.open_episode = static_cast<int>(open_game(&l, "episode")); /* episode=x2: for pictures */
    if (l.home) {
        SettingsRows rows;
        rows.registry = l.settings.registry;
        rows.input = l.settings.input_runtime;
        for (const ZGameModule *game : app_games()) {
            rows.games.push_back({game->id, game->label});
            if (game->achievements)
                rows.achievement_games.push_back(game->id);
        }
        rows.components.assign(std::begin(kComponents), std::end(kComponents));
        rows.saves = [&l]() { return saves_list(&l); };
        home_set_settings(l.home, rows);
        home_check_account(l.home);
        home_set_mods(l.home, mods_source(&l));
        if (!l.automatic)
            open_screen(&l);
    }
    if (l.automatic)
        start_automatic(&l);
    else if (l.home)
        update_start(&l);

    l.width = w;
    l.height = h;
    zp_set_window_redraw_callback(l.window, redraw_held, &l);
    zp_set_surface_callback(surface_changed, &l);

    int status = l.quit ? Z_EXIT_ERROR : Z_EXIT_QUIT;
    /* The launcher draws when something can have changed: for the first second, after an event
     * for a few frames that let the interface settle (hover, an opened list), and all the time
     * while a conversion goes on or the main screen moves (its highlight and shine). Otherwise it sleeps
     * until an event comes, and draws twice a second for what moves with time alone. It never draws more
     * often than 60 times a second, so a hidden window or a display that does not wait cannot make it spin. */
    const uint64_t kIdleRedrawNs = 500000000ull, kShortestFrameNs = 1000000000ull / 60;
    const uint64_t kHiddenWaitNs = 200000000ull; /* hidden for a game it only looks whether the game has ended */
    const int kSettleFrames = 6, kStartFrames = 60;
    int settle = kStartFrames;
    uint64_t last_draw_ns = 0;
    uint64_t log_written_ns = 0;
    while (!l.quit) {
        /* The log reaches the disk while the launcher runs, as a game's does: a report reads it there. */
        if (const uint64_t now = zp_time_ns(); now - log_written_ns >= 2000000000ull) {
            zlog_flush();
            log_written_ns = now;
        }
        int session_exit = 0;
        if (l.session && zp_process_finished(l.session, &session_exit)) {
            zlog_write(l.log, ZLOG_INFO, "the session ended with reason %d", session_exit);
            zp_process_free(l.session);
            l.session = nullptr;
            /* The settings changed over the game. */
            settings_autosave_flush(l.settings.autosave);
            if (zcfg_refresh(l.settings.registry, l.settings.path.c_str()) == Z_OK && l.home && !home_capturing(l.home))
                home_reload_settings(l.home);
            session_ended(&l, session_exit);
            settle = std::max(settle, kSettleFrames);
        }
        const bool home_moves = l.home && home_moving(l.home);
        bool busy = l.automatic || l.conversion.running.load() || l.play_requested ||
                    l.mods.stage == MODS_STAGE_COPYING || l.setup.check.started || home_moves || update_busy(l.updater);
        if (l.hidden_for_game)
            zp_wait_event(kHiddenWaitNs);
        else if (!busy && settle == 0)
            zp_wait_event(kIdleRedrawNs);
        if (last_draw_ns)
            zp_sleep_until_ns(last_draw_ns + kShortestFrameNs);
        last_draw_ns = zp_time_ns();
        if (settle > 0)
            settle--;
        ZpEvent event;
        bool focus_lost = false;
        while (zp_poll_event(&event)) {
            settle = std::max(settle, kSettleFrames);
            focus_lost |= event.type == ZP_EVENT_FOCUS_LOST;
            if (event.type == ZP_EVENT_QUIT)
                l.quit = true;
            /* The input module follows the devices for the settings screen. It comes first: the press that
             * starts a capture of a new binding is not the one captured, and those of a capture are its alone. */
            l.capturing = l.home && home_capturing(l.home);
            zi_handle_event(&event);
            bool used = program_controls_event(l.controls, &event, false);
            if (!l.capturing && alt_enter(event)) {
                if (!event.b)
                    switch_fullscreen(&l, true);
                used = true;
            }
            if (l.home && !l.capturing && !used && !l.hidden_for_game)
                home_event(l.home, &event);
        }
        hide_for_game(&l, focus_lost);
        if (l.home)
            home_pause_art(l.home, l.hidden_for_game || !zp_window_shown(l.window));
        if (!l.hidden_for_game && l.display != display_setting(&l)) {
            l.display = display_setting(&l);
            zp_window_move_to_display(l.window, display_chosen(l.settings.display));
            settle = std::max(settle, kSettleFrames);
        }
        if (!l.hidden_for_game && zp_window_get_mode(l.window) != wanted_window_mode(&l)) {
            zp_window_set_mode(l.window, wanted_window_mode(&l), -1, 0, 0, 0);
            settle = std::max(settle, kSettleFrames);
        }
        setup_poll(&l);
        art_poll(&l);
        watch_memory(&l);
        /* Nothing is drawn while the window cannot be seen: it is minimised, or wholly covered. */
        if (args.hidden || zp_window_shown(l.window)) {
            draw_frame(&l);
            ++l.frames;
        } else {
            settle = 0;
        }
        if (l.automatic && !l.conversion.running.load()) {
            std::lock_guard<std::mutex> lock(l.conversion.mutex);
            status = l.conversion.succeeded ? Z_EXIT_QUIT : Z_EXIT_ERROR;
            zlog_write(l.log, l.conversion.succeeded ? ZLOG_INFO : ZLOG_ERROR, "conversion: %s%s%s",
                       message_text(l.conversion.message, l.conversion.message_args).c_str(),
                       l.conversion.detail.empty() ? "" : " ", l.conversion.detail.c_str());
            l.quit = true;
            if (!args.capture_path.empty() && l.render)
                capture_window(l.render, args.capture_path, l.log);
        }
        if (!l.automatic && args.launcher_frames > 0 && l.frames >= args.launcher_frames) {
            l.quit = true;
            if (!args.capture_path.empty() && l.render)
                capture_window(l.render, args.capture_path, l.log);
        }
        if (l.play_requested && !l.conversion.running.load()) {
            if (!l.layer_started) {
                /* The mods' generated layer first, then the game. */
                l.layer_started = true;
                start_mod_layer(&l, l.play_game);
            } else {
                l.layer_started = false;
                l.play_requested = false;
                bool layer_ok = true;
                std::string layer_error;
                {
                    std::lock_guard<std::mutex> lock(l.conversion.mutex);
                    layer_ok = l.conversion.succeeded;
                    if (!layer_ok && !l.conversion.message.empty()) {
                        layer_error = message_text(l.conversion.message, l.conversion.message_args);
                        if (!l.conversion.detail.empty())
                            layer_error += "\n" + l.conversion.detail;
                    }
                }
                /* The launcher's window stays open beside the game and works: a disc that the game waits
                 * for can be converted here, and the game goes on by itself. A stopped or failed build of the
                 * layer starts no game. */
                if (!l.conversion.cancel.load()) {
                    if (!layer_ok) {
                        l.notice_title = ui_text("launcher.mods");
                        l.notice = layer_error.empty() ? ui_text("launcher.mods.failed") : layer_error;
                    } else if (start_session(&l, l.play_game, false) == Z_EXIT_ERROR) {
                        l.notice_title = ui_text("launcher.start_failed.title");
                        l.notice = ui_text("launcher.start_failed");
                    }
                }
            }
        }
    }
    zp_set_window_redraw_callback(nullptr, nullptr, nullptr);
    zp_set_surface_callback(nullptr, nullptr);
    if (args.launcher_frames > 0 && l.render && zr_gpu_error_count(zr_context_gpu(l.render)) != 0)
        status = Z_EXIT_ERROR;
    l.conversion.cancel.store(true);
    if (l.conversion.thread.joinable())
        l.conversion.thread.join();
    art_stop(&l);
    update_destroy(l.updater);
    l.setup.check.cancel.store(true);
    if (l.setup.check.thread.joinable())
        l.setup.check.thread.join();
    /* A game still playing goes on without the launcher. */
    if (l.session)
        zp_process_free(l.session);
    settings_autosave_flush(l.settings.autosave);
    input_stop(l.settings.input_runtime);
    home_destroy(l.home);
    if (l.render)
        zr_context_destroy(l.render);
    zp_window_destroy(l.window);
    /* Async OS file dialogs that are still open write their answer into these structs on another thread:
     * only free the ones that have no dialog open. */
    {
        bool open = false;
        {
            std::lock_guard<std::mutex> lock(l.setup.pick->mutex);
            open = l.setup.pick->open;
        }
        if (!open)
            delete l.setup.pick;
    }
    {
        bool open = false;
        {
            std::lock_guard<std::mutex> lock(l.mods.dialog->mutex);
            open = l.mods.dialog->open;
        }
        if (!open)
            delete l.mods.dialog;
    }
    saves_pick_destroy(&l.saves);
    if (!l.path_pick->option)
        delete l.path_pick;
    zp_shutdown();
    return status;
}
