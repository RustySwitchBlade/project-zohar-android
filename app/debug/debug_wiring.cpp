/* The debugging facilities of a session (debug_wiring.h). */
#include "debug_wiring.h"
#include "float_trap.h"
#include "problem_report.h"
#include "speed_control.h"

#include "zohar/zdbg.h"
#include "zohar/zdbg_content.h"
#include "zohar/zdbg_freecam.h"
#include "zohar/zdbg_problems.h"
#include "zohar/zdbg_pick.h"
#include "zohar/zdbg_render_views.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zr_scene.h"
#include "zohar/zrt.h"
#include "zohar/zstr.h"

#include <atomic>
#include <cstdio>
#include <string>

/* Whether the overlay shows and accepts what changes the game (travel, battles, the party,
 * items, story flags) without the person turning the setting on: the setting's default. */
static const bool kTesterToolsDefault = false;

struct DebugWiring {
    ZdbgOverlay *overlay = nullptr;
    DebugOptions options;
    int log = 0;
    uint64_t flushed_ns = 0; /* when the log file was last written to the disk */
    ZrContext *render = nullptr;
    bool changes_allowed = false; /* the tester tools at the last turn */
    std::string status;           /* the status line shown last */
    ZdbgState status_state = ZDBG_STATE_WARNING;
};

namespace {

/* ---- Game speed ----
 *
 * Pause, one frame at a time, slow motion and fast forward, with the program's frame clock only
 * (zrt_clock_set_speed, zrt_clock_set_paused, zrt_clock_step): the game does not know. A
 * deterministic run has no speed, since nothing waits in it. While the game is paused the
 * session holds the game's threads at its turn (debug_holding) and keeps showing the last
 * picture with the overlay. The sound outputs are paused with the game, so that nothing plays
 * on and the sound's time stands still. At the other speeds the sound keeps its own pace, as the
 * console's sound processor kept its own clock: the music keeps its tempo and pitch, and the
 * effects come when the game asks for them. */

struct SpeedChoice {
    int percent;
    const char *name;      /* for the command line and the console */
    const char *button;    /* the panel's button: a factor, the same in every language */
    const char *label_key; /* the speed in words */
};

const SpeedChoice kSpeeds[] = {
    {25, "quarter", "×¼", "speed.rate.quarter"},      {50, "half", "×½", "speed.rate.half"},
    {100, "normal", "×1", "speed.rate.normal"},       {200, "double", "×2", "speed.rate.double"},
    {400, "quadruple", "×4", "speed.rate.quadruple"},
};
const int kSpeedCount = static_cast<int>(sizeof(kSpeeds) / sizeof(kSpeeds[0]));

/* The wall time at which a pause given with a duration ends, 0 for none. */
std::atomic<uint64_t> g_resume_at_ns{0};

const char *speed_unavailable(void *) {
    return zrt_clock_mode() == ZRT_CLOCK_STEP ? "speed.unavailable.step" : nullptr;
}

int speed_choices(void *, ZdbgChoice *out, int max) {
    for (int i = 0; i < max && i < kSpeedCount; i++)
        out[i] = {kSpeeds[i].percent, kSpeeds[i].name, zstr_get(kSpeeds[i].label_key)};
    return kSpeedCount;
}

int run_pause(void *, const int *values, const char *const *, char *result, size_t size) {
    zrt_clock_set_paused(true);
    g_resume_at_ns = values[0] > 0 ? zp_time_ns() + static_cast<uint64_t>(values[0]) * 1000000000ull : 0;
    if (values[0] > 0)
        std::snprintf(result, size, "the game is paused at logic frame %llu for %d seconds",
                      static_cast<unsigned long long>(zrt_clock_frame_count()), values[0]);
    else
        std::snprintf(result, size, "the game is paused at logic frame %llu",
                      static_cast<unsigned long long>(zrt_clock_frame_count()));
    return Z_OK;
}

int run_resume(void *, const int *, const char *const *, char *result, size_t size) {
    g_resume_at_ns = 0;
    zrt_clock_set_paused(false);
    std::snprintf(result, size, "the game goes on at logic frame %llu, at %g times the normal speed",
                  static_cast<unsigned long long>(zrt_clock_frame_count()), zrt_clock_speed() / 100.0);
    return Z_OK;
}

int run_step(void *, const int *values, const char *const *, char *result, size_t size) {
    zrt_clock_step(values[0]);
    std::snprintf(result, size, "the game runs %d logic frame%s from frame %llu, then waits", values[0],
                  values[0] == 1 ? "" : "s", static_cast<unsigned long long>(zrt_clock_frame_count()));
    return Z_OK;
}

int run_set_speed(void *, const int *values, const char *const *, char *result, size_t size) {
    /* The panel's layer of the one speed (speed_control.h): normal clears it, so that the player's
     * fast forward and battle speed can act again. */
    speed_set_debug(values[0]);
    std::snprintf(result, size, "the game runs at %g times the normal speed%s", zrt_clock_speed() / 100.0,
                  zrt_clock_paused() ? " once it goes on" : "");
    return Z_OK;
}

int ff_choices(void *, ZdbgChoice *out, int max) {
    static const char *const kNames[] = {"off", "on", "toggle"};
    for (int i = 0; i < 3 && i < max; i++)
        out[i] = {i == 2 ? -1 : i, kNames[i], zstr_get(i == 0 ? "speed.ff.off" : i == 1 ? "speed.ff.on" : "speed.ff.toggle")};
    return 3;
}

/* speed.fast_forward: the player's fast forward as a command, for automated runs: it acts as the
 * key does. */
int run_fast_forward(void *, const int *values, const char *const *, char *result, size_t size) {
    speed_fast_forward_command(values[0]);
    speed_control_turn();
    std::snprintf(result, size, "the game runs at %g times the normal speed (%s)", zrt_clock_speed() / 100.0,
                  speed_source() == SPEED_SOURCE_FAST_FORWARD ? "fast forward"
                  : speed_source() == SPEED_SOURCE_BATTLE     ? "battle speed"
                  : speed_source() == SPEED_SOURCE_DEBUG      ? "set with the Speed panel"
                                                              : "normal");
    return Z_OK;
}

int run_normal(void *, const int *, const char *const *, char *result, size_t size) {
    g_resume_at_ns = 0;
    speed_set_debug(0);
    zrt_clock_set_paused(false);
    std::snprintf(result, size, "the game runs at its normal speed from logic frame %llu",
                  static_cast<unsigned long long>(zrt_clock_frame_count()));
    return Z_OK;
}

/* The speed choice one step slower or faster than the speed now. */
const SpeedChoice *speed_neighbour(int direction) {
    const int now = zrt_clock_speed();
    if (direction < 0) {
        for (int i = kSpeedCount - 1; i >= 0; i--)
            if (kSpeeds[i].percent < now)
                return &kSpeeds[i];
    } else {
        for (int i = 0; i < kSpeedCount; i++)
            if (kSpeeds[i].percent > now)
                return &kSpeeds[i];
    }
    return nullptr;
}

/* The speed in one translated sentence, and the colour of the status line: empty at the normal
 * speed with the game running. */
std::string speed_sentence(bool for_status) {
    const bool paused = zrt_clock_paused();
    const int speed = zrt_clock_speed();
    if (for_status && !paused && speed == ZRT_SPEED_NORMAL)
        return std::string();
    const char *key = nullptr;
    for (const SpeedChoice &c : kSpeeds)
        if (c.percent == speed)
            key = c.label_key;
    char percent[32];
    std::snprintf(percent, sizeof(percent), "%g", speed / 100.0);
    const char *speed_text = key ? zstr_get(key) : percent;
    char text[256];
    if (paused) {
        char frame[32];
        std::snprintf(frame, sizeof(frame), "%llu", static_cast<unsigned long long>(zrt_clock_frame_count()));
        const char *args[] = {frame};
        zstr_format(text, sizeof(text), for_status ? "speed.status.paused" : "speed.state.paused", args, 1);
        return text;
    }
    if (speed == ZRT_SPEED_NORMAL)
        return for_status ? std::string() : std::string(zstr_get("speed.state.normal"));
    /* The player's own speeds have their words, and an indicator that can be turned off. */
    if (for_status && (speed_source() == SPEED_SOURCE_FAST_FORWARD || speed_source() == SPEED_SOURCE_BATTLE))
        return speed_indicator_text();
    const char *args[] = {speed_text};
    zstr_format(text, sizeof(text),
                speed < ZRT_SPEED_NORMAL ? (for_status ? "speed.status.slow" : "speed.state.slow")
                                         : (for_status ? "speed.status.fast" : "speed.state.fast"),
                args, 1);
    return text;
}

/* The Speed panel: the state in words, the buttons of the speed actions and the keys. */
void draw_speed(void *) {
    const bool changed = zrt_clock_paused() || zrt_clock_speed() != ZRT_SPEED_NORMAL;
    std::string sentence = speed_sentence(false);
    zdbg_text_state(changed ? ZDBG_STATE_WARNING : ZDBG_STATE_GOOD, "%s", sentence.c_str());
    /* Whoever set the speed, the panel shows it: here is who. */
    if (speed_source() != SPEED_SOURCE_NONE) {
        const char *who = speed_source() == SPEED_SOURCE_DEBUG          ? "speed.source.debug"
                          : speed_source() == SPEED_SOURCE_FAST_FORWARD ? "speed.source.fast_forward"
                                                                        : "speed.source.battle";
        zdbg_text_wrapped("%s", zstr_get(who));
    }
    char line[128];
    std::snprintf(line, sizeof(line), "%llu", static_cast<unsigned long long>(zrt_clock_frame_count()));
    const char *frame_args[] = {line};
    char text[256];
    zstr_format(text, sizeof(text), "speed.frame", frame_args, 1);
    zdbg_text("%s", text);
    zdbg_tooltip(zstr_get("speed.tip.frame"));
    zdbg_separator();
    if (zrt_clock_paused()) {
        if (zdbg_button(zstr_get("speed.button.resume")))
            zdbg_action_request("speed.resume");
    } else if (zdbg_button(zstr_get("speed.button.pause"))) {
        zdbg_action_request("speed.pause");
    }
    zdbg_tooltip(zstr_get("speed.tip.pause"));
    zdbg_same_line();
    if (zdbg_button(zstr_get("speed.button.step")))
        zdbg_action_request("speed.step");
    zdbg_tooltip(zstr_get("speed.tip.step"));
    zdbg_same_line();
    if (zdbg_button(zstr_get("speed.button.normal")))
        zdbg_action_request("speed.normal");
    zdbg_tooltip(zstr_get("speed.tip.normal"));
    zdbg_text("%s", zstr_get("speed.choose"));
    for (int i = 0; i < kSpeedCount; i++) {
        if (i > 0)
            zdbg_same_line();
        std::string label = std::string(kSpeeds[i].button) + "##speed" + kSpeeds[i].name;
        const bool current = zrt_clock_speed() == kSpeeds[i].percent;
        if (current)
            zdbg_badge(kSpeeds[i].button, ZDBG_STATE_GOOD);
        else if (zdbg_button(label.c_str())) {
            std::string request = std::string("speed.set speed=") + kSpeeds[i].name;
            zdbg_action_request(request.c_str());
        }
        zdbg_tooltip(zstr_get(kSpeeds[i].label_key));
    }
    zdbg_separator();
    zdbg_text_wrapped("%s", zstr_get("speed.keys"));
    zdbg_text_wrapped("%s", zstr_get("speed.sound"));
}

/* The settings of the session, for settings.set. */
ZcfgRegistry *g_settings = nullptr;

/* settings.set: an option takes a value as the settings file writes it. */
int run_settings_set(void *, const int *, const char *const *texts, char *result, size_t size) {
    ZcfgOption *option = g_settings ? zcfg_find(g_settings, texts[0]) : nullptr;
    const char *args[2] = {texts[0], texts[1]};
    if (!option) {
        zstr_format(result, size, "settings.action.set.unknown", args, 2);
        return Z_ERROR_RANGE;
    }
    if (zcfg_set_from_text(option, texts[1]) != Z_OK) {
        zstr_format(result, size, "settings.action.set.refused", args, 2);
        return Z_ERROR_RANGE;
    }
    zstr_format(result, size, "settings.action.set.done", args, 2);
    return Z_OK;
}

void register_speed_content(DebugWiring *d) {
    if (d->overlay) {
        ZdbgPanelDesc panel = {};
        panel.id = "base.speed";
        panel.title_key = "speed.title";
        panel.group = ZDBG_GROUP_TEST;
        panel.audience = ZDBG_FOR_TESTER;
        panel.help_key = "speed.help";
        panel.draw = draw_speed;
        panel.unavailable = speed_unavailable;
        panel.flags = ZDBG_CHANGES_GAME;
        zdbg_add_panel(&panel);
        zdbg_add_layout("tester", nullptr, "base.speed");
    }
    ZdbgActionDesc action = {};
    action.audience = ZDBG_FOR_TESTER;
    action.unavailable = speed_unavailable;
    action.flags = ZDBG_CHANGES_GAME;
    static const ZdbgParam kPauseParams[] = {{"seconds", ZDBG_PARAM_INT, 0, 3600, 0, nullptr}};
    action.id = "speed.pause";
    action.label_key = "speed.action.pause";
    action.help_key = "speed.action.pause.help";
    action.params = kPauseParams;
    action.param_count = 1;
    action.run = run_pause;
    zdbg_add_action(&action);
    action.id = "speed.resume";
    action.label_key = "speed.action.resume";
    action.help_key = "speed.action.resume.help";
    action.params = nullptr;
    action.param_count = 0;
    action.run = run_resume;
    zdbg_add_action(&action);
    static const ZdbgParam kStepParams[] = {{"frames", ZDBG_PARAM_INT, 1, 3600, 1, nullptr}};
    action.id = "speed.step";
    action.label_key = "speed.action.step";
    action.help_key = "speed.action.step.help";
    action.params = kStepParams;
    action.param_count = 1;
    action.run = run_step;
    zdbg_add_action(&action);
    static const ZdbgParam kSetParams[] = {{"speed", ZDBG_PARAM_CHOICE, 0, 0, 100, speed_choices}};
    action.id = "speed.set";
    action.label_key = "speed.action.set";
    action.help_key = "speed.action.set.help";
    action.params = kSetParams;
    action.param_count = 1;
    action.run = run_set_speed;
    zdbg_add_action(&action);
    action.id = "speed.normal";
    action.label_key = "speed.action.normal";
    action.help_key = "speed.action.normal.help";
    action.params = nullptr;
    action.param_count = 0;
    action.run = run_normal;
    zdbg_add_action(&action);
    static const ZdbgParam kFastForwardParams[] = {{"state", ZDBG_PARAM_CHOICE, 0, 0, 1, ff_choices}};
    action.id = "speed.fast_forward";
    action.label_key = "speed.action.fast_forward";
    action.help_key = "speed.action.fast_forward.help";
    action.params = kFastForwardParams;
    action.param_count = 1;
    action.run = run_fast_forward;
    zdbg_add_action(&action);
}

/* Once per main turn and while the game is held: a pause with a duration that has run out, the
 * tester tools switched off (the game goes back to its normal speed), and the status line. */
void speed_turn(DebugWiring *d) {
    const bool allowed = zdbg_game_changes_allowed();
    if (d->changes_allowed && !allowed && (zrt_clock_paused() || speed_debug_set())) {
        g_resume_at_ns = 0;
        speed_set_debug(0);
        zrt_clock_set_paused(false);
        zlog_write(d->log, ZLOG_INFO, "the tester tools are off: the game runs at its normal speed again");
    }
    d->changes_allowed = allowed;
    const uint64_t resume_at = g_resume_at_ns.load();
    if (resume_at && zp_time_ns() >= resume_at) {
        g_resume_at_ns = 0;
        zrt_clock_set_paused(false);
        zlog_write(d->log, ZLOG_INFO, "the timed pause ends: the game goes on at logic frame %llu",
                   static_cast<unsigned long long>(zrt_clock_frame_count()));
    }
    /* The speed of the clock: the panel's layer, the player's fast forward and the battle speed
     * are worked out together (speed_control.h), with the present interval that goes with it. */
    speed_control_turn();
    if (d->overlay) {
        std::string status = speed_sentence(true);
        /* The player's own speeds are shown quietly, the tester's as the program's mark. */
        const bool player = !zrt_clock_paused() && (speed_source() == SPEED_SOURCE_FAST_FORWARD ||
                                                    speed_source() == SPEED_SOURCE_BATTLE);
        const ZdbgState state = player ? ZDBG_STATE_PLAIN : ZDBG_STATE_WARNING;
        if (status != d->status || state != d->status_state) {
            d->status = status;
            d->status_state = state;
            zdbg_overlay_set_status(d->overlay, status.c_str(), state);
        }
    }
}

/* base.note: a line in the log at this frame, to mark a moment of a run. */
int run_note(void *, const int *, const char *const *texts, char *result, size_t size) {
    std::snprintf(result, size, "%s", texts[0][0] ? texts[0] : "(no text)");
    return Z_OK;
}

/* Where the play is, for the problems: asked at the turn after a report. */
void where_for_problems(void *user, char *out, size_t size) {
    problem_where_text(static_cast<const ZGameModule *>(user), out, size);
}

void register_program_content(DebugWiring *d, const DebugStart &start) {
    if (d->overlay) {
        ZdbgPanelDesc panel = {};
        panel.id = "base.scene";
        panel.title_key = "Scene";
        panel.group = ZDBG_GROUP_GRAPHICS;
        panel.audience = ZDBG_FOR_DEVELOPER;
        panel.help_key = "The 3D scene of the last frame: what was drawn, where its vertices were computed, and "
                         "each item with its model, block and rendering family.";
        panel.draw = zr_scene_inspector_panel;
        zdbg_add_panel(&panel);
        panel.id = "base.performance";
        panel.title_key = "perf.title";
        panel.audience = ZDBG_FOR_TESTER;
        panel.help_key = "perf.help";
        panel.draw = perf_stats_draw_panel;
        panel.user = start.stats;
        zdbg_add_panel(&panel);
    }
    register_speed_content(d);
    g_settings = start.settings;
    {
        static const ZdbgParam kSetParams[] = {{"option", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr},
                                               {"value", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr}};
        ZdbgActionDesc action = {};
        action.id = "settings.set";
        action.label_key = "settings.action.set";
        action.help_key = "settings.action.set.help";
        action.audience = ZDBG_FOR_TESTER;
        action.params = kSetParams;
        action.param_count = 2;
        action.run = run_settings_set;
        zdbg_add_action(&action);
    }
    zdbg_freecam_register(d->overlay != nullptr);
    /* The debug views of the picture: they only look, so they are there for everyone. */
    zdbg_render_views_register(start.render);
    /* The pick tool only looks too (zohar/zdbg_pick.h). */
    zdbg_pick_register(start.render);
    static const ZdbgParam kNoteParams[] = {{"text", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr}};
    ZdbgActionDesc action = {};
    action.id = "base.note";
    action.label_key = "Write a note in the log";
    action.help_key = "Writes the text in the log with the logic frame, to mark a moment of a run: "
                      "base.note text=\"the door opens here\".";
    action.audience = ZDBG_FOR_DEVELOPER;
    action.params = kNoteParams;
    action.param_count = 1;
    action.run = run_note;
    zdbg_add_action(&action);
}

} // namespace

void debug_register_options(ZcfgRegistry *r, DebugOptions *out) {
    ZcfgMeta now = {"settings.debug.tester_tools", ZCFG_APPLY_NOW};
    out->tester_tools = zcfg_register_bool(r, "debug.tester_tools", kTesterToolsDefault, &now);
    now.description_key = "settings.debug.play_log";
#if defined(__ANDROID__)
    out->play_log = zcfg_register_bool(r, "debug.play_log", true, &now);
#else
    out->play_log = zcfg_register_bool(r, "debug.play_log", false, &now);
#endif
}

DebugWiring *debug_start(const DebugStart &start) {
    DebugWiring *d = new DebugWiring();
    d->options = start.options;
    d->log = start.log;
    d->render = start.render;
    if (d->options.tester_tools)
        zdbg_set_game_changes_allowed(zcfg_get_bool(d->options.tester_tools));
    d->changes_allowed = zdbg_game_changes_allowed();
    if (start.has_surface) {
        d->overlay = zdbg_overlay_create(start.window, zr_context_gpu(start.render));
        perf_stats_set_overlay(start.stats, d->overlay);
    }
    /* The problems of the session: the log's warnings count among them, each knows where in the
     * game it happened, and a tester can save them in a report. */
    zdbg_problems_bridge_log(true);
    zdbg_problems_set_where(where_for_problems, const_cast<ZGameModule *>(start.game));
    ProblemReportSources report;
    report.game = start.game;
    report.render = start.render;
    report.settings = start.settings;
    report.log = start.log;
    problem_report_register(report);
    register_program_content(d, start);
    if (start.game && start.game->register_debug)
        start.game->register_debug();
    if (!d->overlay)
        return d;
    /* Where the panels were and which were open, kept beside the settings. A run that names
     * its panels or that nobody watches always starts from the same layout. */
    char folder[1024];
    std::string path = start.layout_file;
    if (path.empty() && start.keep_layout && start.panels.empty() &&
        zp_path(ZP_PATH_CONFIG, folder, sizeof(folder)) == Z_OK)
        path = std::string(folder) + "debug_layout.ini";
    if (!path.empty()) {
        if (zdbg_overlay_set_layout_file(d->overlay, path.c_str()) != Z_OK)
            zlog_write(d->log, ZLOG_WARN, "the layout of the debug panels in '%s' cannot be read", path.c_str());
    }
    if (!start.panels.empty())
        zdbg_overlay_open_panels(d->overlay, start.panels.c_str());
    zdbg_overlay_set_marks(d->overlay, start.marks);
    zdbg_overlay_set_visible(d->overlay, start.shown);
    return d;
}

ZdbgOverlay *debug_overlay(const DebugWiring *d) {
    return d ? d->overlay : nullptr;
}

bool debug_submit_command_line(DebugWiring *d, const std::vector<std::string> &lines) {
    for (const std::string &line : lines) {
        char error[256];
        if (zdbg_action_submit(line.c_str(), ZDBG_FROM_COMMAND_LINE, error, sizeof(error)) != Z_OK) {
            zlog_write(d->log, ZLOG_ERROR, "the debug action '%s' is not valid: %s", line.c_str(), error);
            return false;
        }
        zlog_write(d->log, ZLOG_INFO, "debug action queued: %s", line.c_str());
    }
    return true;
}

/* The pick tool's turn. The world point of the last pick becomes the point the free camera
 * orbits around, and clearing the pick forgets it. */
static void pick_turn() {
    zdbg_pick_turn();
    float point[3];
    zdbg_freecam_set_orbit_point(zdbg_pick_world_point(point) ? point : nullptr);
}

void debug_turn(DebugWiring *d, bool deterministic, bool unfocused, bool settings_open) {
    if (d->options.tester_tools)
        zdbg_set_game_changes_allowed(zcfg_get_bool(d->options.tester_tools));
    speed_turn(d);
    pick_turn();
    ZdbgDetectorContext context = {};
    context.frame = zrt_clock_frame_count();
    context.now_ns = zp_time_ns();
    context.deterministic = deterministic;
    context.settings_page_open = settings_open || (d->overlay && zdbg_overlay_page_open(d->overlay));
    context.unfocused = unfocused;
    zdbg_detectors_run(&context);
    float_trap_turn();
    zdbg_problems_turn();
    /* The log file reaches the disk every two seconds, so that little is lost when the process
     * ends abruptly. */
    if (context.now_ns - d->flushed_ns > 2000000000ull) {
        d->flushed_ns = context.now_ns;
        zlog_flush();
    }
}

bool debug_holding(DebugWiring *d) {
    speed_turn(d);
    return zrt_clock_holding();
}

void debug_hold_turn(DebugWiring *d) {
    if (d->options.tester_tools)
        zdbg_set_game_changes_allowed(zcfg_get_bool(d->options.tester_tools));
    /* Every thread of the game waits for the program's turn: the requests that touch no game
     * record run here as at any frame, so that the game can be resumed or stepped. */
    zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
    speed_turn(d);
    pick_turn();
}

bool debug_speed_key(DebugWiring *, DebugSpeedKey key) {
    if (!zdbg_game_changes_allowed() || zrt_clock_mode() == ZRT_CLOCK_STEP)
        return false;
    switch (key) {
    case DEBUG_KEY_PAUSE: zdbg_action_request(zrt_clock_paused() ? "speed.resume" : "speed.pause"); break;
    case DEBUG_KEY_STEP: zdbg_action_request("speed.step"); break;
    case DEBUG_KEY_SLOWER:
    case DEBUG_KEY_FASTER: {
        const SpeedChoice *next = speed_neighbour(key == DEBUG_KEY_SLOWER ? -1 : 1);
        if (next) {
            std::string request = std::string("speed.set speed=") + next->name;
            zdbg_action_request(request.c_str());
        }
        break;
    }
    }
    return true;
}

void debug_end(DebugWiring *d) {
    if (d->overlay)
        zdbg_overlay_save_layout(d->overlay);
}
