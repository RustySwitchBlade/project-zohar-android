#include "settings_rows.h"

#include "achievement_lists.h"
#include "data_folder.h"
#include "display.h"
#include "program_controls.h"
#include "ui_strings.h"

#include "zohar/za_dev.h"
#include "zohar/zi.h"
#include "zohar/zp.h"
#include "zohar/zsettings.h"
#include "zohar/zstr.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <sstream>
#include <SDL3/SDL.h>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <tuple>

namespace {

enum { DISPLAY, GRAPHICS, SOUND, CONTROLS, GAMEPLAY, SAVES, ADVANCED, ACHIEVEMENT_LIST, ACHIEVEMENT_LIST_2, ACHIEVEMENT_LIST_3, ACHIEVEMENTS, CATEGORY_COUNT };
const char *const kCategories[CATEGORY_COUNT] = {"display",  "graphics", "sound",   "controls",
                                                 "gameplay", "saves",    "advanced", "achievement_list", "achievement_list_2",
                                                 "achievement_list_3", "achievements"};
const char *const kCategoryTitles[CATEGORY_COUNT] = {
    "settings.group.display", "settings.group.graphics", "settings.group.audio",   "settings.group.input",
    "settings.group.game",    "launcher.options.saves",  "settings.group.advanced", "settings.section.achievement_list", "settings.section.achievement_list",
    "settings.section.achievement_list", "settings.section.achievement_options"};

/* The layout of a category: the keys of its options, and with '#' first the text key of a section's head. */
const char *const kDisplay[] = {"#settings.section.window",
                                "video.window_mode",
                                "ui.launcher_window",
                                "video.display",
                                "video.exclusive_resolution",
                                "video.pause_unfocused",
                                "#settings.section.frames",
                                "video.vsync",
                                "video.frame_rate",
                                "video.field_rate",
                                "#settings.section.picture",
                                "video.scale",
                                "video.aspect",
                                "video.interface_width",
                                "video.filter",
                                "video.line_blend",
                                "video.hdr",
                                "video.hdr_paper_white",
                                "#settings.group.ui",
                                "ui.language",
                                "ui.font",
                                "ui.font_size",
                                nullptr};
const char *const kGraphics[] = {"#settings.section.quality",
                                 "video.steady_60",
                                 "video.resolution",
                                 "video.antialiasing",
                                 "video.antialiasing_level",
                                 "video.anisotropy",
                                 "video.mipmaps",
                                 "#settings.section.lighting",
                                 "video.lighting",
                                 "video.materials",
                                 "video.shadows",
                                 "video.shadow_quality",
                                 "video.shadow_strength",
                                 "video.shadow_softness",
                                 "video.occlusion",
                                 "video.occlusion_places",
                                 "video.occlusion_characters",
                                 "video.occlusion_radius",
                                 "video.bounce_light",
                                 "video.bounce_light_strength",
                                 "video.bounce_light_radius",
                                 "video.bounce_light_scenery",
                                 "#settings.section.effects",
                                 "video.reflections",
                                 "video.reflection_strength",
                                 "video.glow",
                                 "video.glow_light",
                                 "video.glow_bloom",
                                 "video.tone_mapping",
                                 "video.dof",
                                 "video.lens_flare",
                                 "video.dither",
                                 "#settings.section.movies",
                                 "video.fmv_chroma_smoothing",
                                 "video.fmv_deblocking",
                                 "video.fmv_filter",
                                 nullptr};
const char *const kSound[] = {"#settings.section.volume",
                              "audio.volume.master",
                              "audio.volume.music",
                              "audio.volume.effects",
                              "audio.volume.voices",
                              "audio.volume.movies",
                              "audio.mute_unfocused",
                              "#settings.section.output",
                              "audio.device",
                              "audio.latency",
                              nullptr};
const char *const kSpeed[] = {"#settings.section.speed",
                              "speed.fast_forward.factor",
                              "speed.fast_forward.mode",
                              "speed.fast_forward.indicator",
                              "speed.battle",
                              "speed.audio",
                              nullptr};
const char *const kField[] = {"#settings.section.field", "field.fast_text",          "field.quick_heal",
                              "field.quick_heal_priority", "field.quick_heal_confirm", "field.quick_heal_notice",
                              "#settings.section.cheats", "cheat.health",             "cheat.money",
                              "cheat.points",             "cheat.level",              "cheat.items",
                              nullptr};
const char *const kSaves[] = {"saves.autosave", "saves.autosave_minutes", "saves.autosave_notice",
                              "saves.save_anywhere", nullptr};
const char *const kAdvanced[] = {"#settings.group.graphics",  "video.backend",          "video.vertex_stage",
                                 "#settings.section.tools",   "debug.tester_tools",     "debug.play_log",
                                 "files.dump_textures",
                                 "#settings.section.updates", "launcher.check_updates", nullptr};

/* The Achievements category: the options that show them and the sign-in row, which add_achievements puts in. */
const char *const kAchievements[] = {"achievements.enabled",
                                     "#settings.section.achievements_show",
                                     "achievements.popups",
                                     "achievements.popup_position",
                                     "achievements.indicators",
                                     "achievements.indicator_position",
                                     "achievements.progress",
                                     "achievements.progress_position",
                                     "achievements.sound",
                                     nullptr};

/* The order of the bindings. A control that is not named here follows after them. */
const char *const kActions[] = {"cross",
                                "circle",
                                "square",
                                "triangle",
                                "up",
                                "down",
                                "left",
                                "right",
                                "l1",
                                "r1",
                                "l2",
                                "r2",
                                "l3",
                                "r3",
                                "start",
                                "select",
                                "left_stick_up",
                                "left_stick_down",
                                "left_stick_left",
                                "left_stick_right",
                                "right_stick_up",
                                "right_stick_down",
                                "right_stick_left",
                                "right_stick_right"};
const char *const kProgram[] = {"settings", "window_mode",  "fast_forward", "pause",   "step",    "slower",
                                "faster",   "next_profile", "freecam",      "overlay", "bug_note"};

/* The tuning of any gamepad: its name in the settings file, its text key and the steps offered (step 0
 * for a switch). */
struct Tuning {
    int field;
    const char *key, *name;
    int min, max, step;
};
const Tuning kTuning[] = {{INPUT_DEAD_ZONE, "dead_zone", "input.dead_zone", 0, 90, 1},
                          {INPUT_THRESHOLD, "threshold", "input.threshold", 1, 100, 1},
                          {INPUT_SENSITIVITY, "sensitivity", "input.sensitivity", 10, 400, 1},
                          {INPUT_SWAP_STICKS, "swap_sticks", "input.swap_sticks", 0, 1, 0},
                          {INPUT_INVERT_RIGHT_X, "invert_right_x", "input.invert_right_x", 0, 1, 0},
                          {INPUT_INVERT_RIGHT_Y, "invert_right_y", "input.invert_right_y", 0, 1, 0},
                          {INPUT_INVERT_LEFT_X, "invert_left_x", "input.invert_left_x", 0, 1, 0},
                          {INPUT_INVERT_LEFT_Y, "invert_left_y", "input.invert_left_y", 0, 1, 0},
                          {INPUT_ROUND_LEFT, "round_left", "input.round_left", 0, 1, 0},
                          {INPUT_ROUND_RIGHT, "round_right", "input.round_right", 0, 1, 0}};
/* Those of the Controls category, as the demo has them. Its page of more settings has them all. */
const size_t kTuningShown = 6;

/* The smallest step of a setting with a fraction: it reads with two decimals. */
const double kFraction = 0.01;

bool is(const ZcfgOption *o, const char *key) {
    return o && !std::strcmp(zcfg_key(o), key);
}

bool starts_with(const char *text, const std::string &prefix) {
    return std::strncmp(text, prefix.c_str(), prefix.size()) == 0;
}

/* The names of the choices are written small, for the middle of a sentence. */
std::string capital(std::string text) {
    if (!text.empty() && text[0] >= 'a' && text[0] <= 'z')
        text[0] = static_cast<char>(text[0] - 'a' + 'A');
    return text;
}

std::string on_off(bool on) {
    return on ? ui_text("launcher.options.on") : ui_text("launcher.options.off");
}

/* The last part of a path. */
std::string file_name(std::string path) {
    while (path.size() > 1 && (path.back() == '/' || path.back() == '\\'))
        path.pop_back();
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos || slash + 1 == path.size() ? path : path.substr(slash + 1);
}

SettingsRow named_row(int kind, const std::string &name, int link = SETTINGS_LINK_NONE) {
    SettingsRow row;
    row.kind = kind;
    row.name = name;
    row.link = link;
    return row;
}

SettingsRow option_row(ZcfgOption *o) {
    SettingsRow row;
    row.option = o;
    if (is(o, "ui.font")) {
        row.kind = SETTINGS_ROW_PATH;
        row.link = SETTINGS_LINK_FONT;
    } else if (is(o, "files.dump_textures")) {
        row.kind = SETTINGS_ROW_PATH;
        row.link = SETTINGS_LINK_DUMP;
    }
    return row;
}

void add_layout(SettingsRows *s, std::vector<SettingsRow> *rows, const char *const *layout) {
    for (; *layout; layout++) {
#if defined(__ANDROID__)
        /* No update check on Android (update_options.cpp). */
        if (!std::strcmp(*layout, "#settings.section.updates") || !std::strcmp(*layout, "launcher.check_updates"))
            continue;
#endif
        if (**layout == '#')
            rows->push_back(named_row(SETTINGS_ROW_HEAD, *layout + 1));
        else if (ZcfgOption *o = zcfg_find(s->registry, *layout)) {
            /* Respect game-specific picture additions (e.g. hide glow options in Episode I in-game). */
            if (layout == kGraphics && !zsettings_listed(o))
                continue;
            rows->push_back(option_row(o));
        }
    }
}

bool laid_out(const char *key) {
    for (const char *const *layout : {kDisplay, kGraphics, kSound, kSpeed, kField, kSaves, kAdvanced})
        for (; *layout; layout++)
            if (!std::strcmp(*layout, key))
                return true;
    return false;
}

/* The listed options of a category that no layout above names, so that an option added to the program
 * is on the screen without a change here. */
void add_others(SettingsRows *s, std::vector<SettingsRow> *rows, int category) {
    for (int i = 0; i < zcfg_count(s->registry); i++) {
        ZcfgOption *o = zcfg_at(s->registry, i);
        const char *key = zcfg_key(o);
        if (!zsettings_listed(o) || laid_out(key) || starts_with(key, "game.") || starts_with(key, "input.") ||
            starts_with(key, "achievements.") || starts_with(key, "files.mods.") || starts_with(key, "files.data."))
            continue;
        char section[64] = "";
        const std::string group = zsettings_group(o, section, sizeof(section));
        const int place = group == "display" || group == "ui"     ? DISPLAY
                          : group == "graphics"                   ? GRAPHICS
                          : group == "audio"                      ? SOUND
                          : group == "game"                       ? (!std::strcmp(section, "saves") ? SAVES : GAMEPLAY)
                                                                  : group == "achievements" ? ACHIEVEMENTS
                                                                  : ADVANCED;
        if (place == category)
            rows->push_back(option_row(o));
    }
}

/* A game's options under its label: those of its own options screen first, then the program's
 * additions to it. debug: its debugging tools instead. */
void add_game(SettingsRows *s, std::vector<SettingsRow> *rows, const std::pair<std::string, std::string> &game,
              bool debug) {
    const std::string base = "game." + game.first + ".";
    std::vector<SettingsRow> system, rest;
    for (int i = 0; i < zcfg_count(s->registry); i++) {
        ZcfgOption *o = zcfg_at(s->registry, i);
        const char *key = zcfg_key(o);
        if (!starts_with(key, base) || !zsettings_listed(o) || starts_with(key, base + "debug.") != debug)
            continue;
        (starts_with(key, base + "system.") ? system : rest).push_back(option_row(o));
    }
    if (system.empty() && rest.empty())
        return;
    rows->push_back(named_row(SETTINGS_ROW_HEAD, game.second));
    rows->insert(rows->end(), system.begin(), system.end());
    rows->insert(rows->end(), rest.begin(), rest.end());
}

template <size_t N> bool listed(const char *const (&names)[N], const char *name) {
    return std::any_of(names, names + N, [&](const char *n) { return !std::strcmp(n, name); });
}

/* Calls add for each control of the game, then for each of the program, in the screen's order. */
template <class Add> void each_action(Add add) {
    int count = 0;
    const ZiAction *actions = zi_actions(&count);
    for (const char *name : kActions)
        for (int i = 0; i < count; i++)
            if (!std::strcmp(actions[i].name, name))
                add(actions[i]);
    for (int i = 0; i < count; i++)
        if (!listed(kActions, actions[i].name))
            add(actions[i]);
}

template <class Add> void each_program_control(Add add) {
    for (const char *name : kProgram)
        if (program_control_index(name) >= 0)
            add(name);
    int count = 0;
    const ProgramControlDef *defs = program_control_defs(&count);
    for (int i = 0; i < count; i++)
        if (!listed(kProgram, defs[i].name))
            add(defs[i].name);
}

/* Whether the pages of the controls have the keyboard and the mouse: not on a phone (source_shown). */
#if defined(__ANDROID__)
const bool kKeyboardShown = false;
#else
const bool kKeyboardShown = true;
#endif

void add_controls(SettingsRows *s, std::vector<SettingsRow> *rows) {
    if (!s->input)
        return;
    input_scheme_edit(s->input, ""); /* the bindings shown are those of the profile chosen here */
#if defined(__ANDROID__)
    /* First on a phone: the pad drawn on the screen cannot be bound anew, and this is what players change. */
    rows->push_back(named_row(SETTINGS_ROW_HEAD, "launcher.controls.confirm"));
    for (const char *key : {"input.swap_confirm", "input.launcher_swap_confirm"})
        if (ZcfgOption *option = zcfg_find(s->registry, key))
            rows->push_back(option_row(option));
    rows->push_back(named_row(SETTINGS_ROW_HEAD, "launcher.controls.buttons"));
#endif
    rows->push_back(named_row(SETTINGS_ROW_VALUE, "launcher.options.profile"));
    rows->back().profile = true;

    rows->push_back(named_row(SETTINGS_ROW_BIND_HEAD, ""));
    each_action([&](const ZiAction &action) {
        rows->push_back(named_row(SETTINGS_ROW_BIND, std::string("input.action.") + action.name));
        rows->back().control = action.control;
    });
    rows->push_back(named_row(SETTINGS_ROW_HEAD, "input.program.tab"));
    each_program_control([&](const char *name) {
        rows->push_back(named_row(SETTINGS_ROW_BIND, std::string("input.program.") + name));
        rows->back().program = name;
    });

    rows->push_back(named_row(SETTINGS_ROW_HEAD, "launcher.options.sticks"));
    for (size_t i = 0; i < kTuningShown; i++) {
        rows->push_back(named_row(SETTINGS_ROW_VALUE, kTuning[i].name));
        rows->back().tuning = kTuning[i].field;
    }
    if (ZcfgOption *symbols = zcfg_find(s->registry, "input.button_symbols")) {
        rows->push_back(option_row(symbols));
        rows->back().name = "input.button_symbols"; /* the option has no label of its own */
    }
#if defined(__ANDROID__)
    for (const char *key : {"input.background_gamepad"})
#else
    for (const char *key : {"input.swap_confirm", "input.launcher_swap_confirm", "input.background_gamepad"})
#endif
        if (ZcfgOption *option = zcfg_find(s->registry, key))
            rows->push_back(option_row(option));
    rows->push_back(named_row(SETTINGS_ROW_LINK, "launcher.options.more_controls"));
    rows->back().page = SETTINGS_PAGE_CONTROLS;
}

SettingsRow control_setting(const std::string &name, int setting, int slot = 0) {
    SettingsRow row = named_row(SETTINGS_ROW_VALUE, name);
    row.setting = setting;
    row.slot = slot;
    return row;
}

/* The rest of the controls' settings: the profiles of the games, the pads, and the bindings of each device
 * with every key and button a control has. */
void add_more_controls(SettingsRows *s, std::vector<SettingsRow> *rows) {
    if (!s->input)
        return;
    rows->push_back(named_row(SETTINGS_ROW_HEAD, "input.profiles"));
    for (const InputGame &game : input_games(s->input)) {
        rows->push_back(control_setting(game.label, SETTINGS_CONTROL_GAME));
        rows->back().game = game.id;
    }
    rows->push_back(control_setting("input.profile.editing", SETTINGS_CONTROL_EDIT));
    rows->push_back(named_row(SETTINGS_ROW_LINK, "launcher.controls.manage", SETTINGS_LINK_PROFILES));

    rows->push_back(named_row(SETTINGS_ROW_HEAD, "input.pads"));
    if (kKeyboardShown)
        rows->push_back(control_setting("input.keyboard_drives", SETTINGS_CONTROL_KEYBOARD));
    for (int port = 0; port < ZI_PORTS; port++)
        rows->push_back(control_setting(ui_format("input.pad_gamepad", {std::to_string(port + 1)}),
                                        SETTINGS_CONTROL_PAD, port));
    for (const std::string &line : settings_gamepads(s))
        rows->push_back(named_row(SETTINGS_ROW_TEXT, line));

    const std::vector<std::string> devices = input_profile_ids(s->input);
    if (std::find(devices.begin(), devices.end(), s->device) == devices.end())
        s->device = kKeyboardShown ? ZI_PROFILE_KEYBOARD : ZI_PROFILE_GAMEPAD;
    const bool keyboard = s->device == ZI_PROFILE_KEYBOARD;
    rows->push_back(named_row(SETTINGS_ROW_HEAD, "input.bindings"));
    rows->push_back(control_setting("launcher.controls.device", SETTINGS_CONTROL_DEVICE));
    each_action([&](const ZiAction &action) {
        rows->push_back(named_row(SETTINGS_ROW_ITEM, std::string("input.action.") + action.name));
        rows->back().control = action.control;
        rows->back().page = SETTINGS_PAGE_SOURCES;
    });
    for (const Tuning &t : kTuning) {
        if (keyboard)
            break;
        rows->push_back(named_row(SETTINGS_ROW_VALUE, t.name));
        rows->back().tuning = t.field;
        rows->back().device = s->device;
    }
    rows->push_back(control_setting("input.turbo", SETTINGS_CONTROL_TURBO));
    rows->push_back(named_row(SETTINGS_ROW_LINK,
                              keyboard || s->device == ZI_PROFILE_GAMEPAD ? "launcher.controls.default_device"
                                                                          : "input.use_gamepad_profile",
                              SETTINGS_LINK_DEFAULT));

    rows->push_back(named_row(SETTINGS_ROW_HEAD, "input.program.tab"));
    each_program_control([&](const char *name) {
        rows->push_back(named_row(SETTINGS_ROW_ITEM, std::string("input.program.") + name));
        rows->back().program = name;
        rows->back().page = SETTINGS_PAGE_SOURCES;
    });
    rows->push_back(named_row(SETTINGS_ROW_LINK, "input.program.reset_all", SETTINGS_LINK_DEFAULT));
    rows->back().program = "*";
}

std::string action_name(int control) {
    const ZiAction *action = zi_action_of_control(control);
    return action ? ui_text((std::string("input.action.") + action->name).c_str())
                  : ui_format("input.control_number", {std::to_string(control)});
}

/* Whether the pages show a source. On a phone not the keys and the mouse, which it does not have: what is bound to
 * them stays for the player who connects some. */
bool source_shown(const ZiBinding &b) {
#if defined(__ANDROID__)
    return b.source != ZI_SOURCE_KEY && b.source != ZI_SOURCE_MOUSE_BUTTON && b.source != ZI_SOURCE_MOUSE_WHEEL;
#else
    (void)b;
    return true;
#endif
}

/* The keys and buttons of a control, as the bindings of the page's device have them. */
std::vector<ZiBinding> sources_of(SettingsRows *s, int control, const std::string &program) {
    if (!program.empty())
        return input_program_sources(s->input, program);
    std::vector<ZiBinding> sources;
    for (const ZiBinding &b : input_bindings(s->input, s->device))
        if (b.control == control)
            sources.push_back(b);
    return sources;
}

void add_sources(SettingsRows *s, std::vector<SettingsRow> *rows, const SettingsPage &page) {
    if (!s->input)
        return;
    const bool program = !page.program.empty();
    const int family = input_profile_family(s->input, program ? std::string(ZI_PROFILE_GAMEPAD) : s->device);
    rows->push_back(named_row(SETTINGS_ROW_HEAD, program ? "input.program." + page.program
                                                         : action_name(page.control) + " / " +
                                                               input_profile_label(s->input, s->device)));
    const std::vector<ZiBinding> sources = sources_of(s, page.control, page.program);
    for (size_t i = 0; i < sources.size(); i++) {
        if (!source_shown(sources[i]))
            continue;
        ZiBinding plain = sources[i];
        plain.mode = ZI_MODE_HELD;
        /* A program control acts at the press alone. */
        rows->push_back(control_setting(settings_source_text(plain, family), SETTINGS_CONTROL_MODE, static_cast<int>(i)));
        rows->back().kind = program ? SETTINGS_ROW_ITEM : SETTINGS_ROW_VALUE;
        rows->back().control = page.control;
        rows->back().program = page.program;
        if (program)
            continue;
        std::string others;
        for (int other : input_conflicts_of(s->input, s->device, sources[i]))
            others += (others.empty() ? "" : ", ") + action_name(other);
        if (!others.empty())
            rows->back().about = ui_format("launcher.controls.also", {others});
    }
    rows->push_back(named_row(SETTINGS_ROW_ITEM, "launcher.controls.add", SETTINGS_LINK_ADD));
    rows->push_back(named_row(SETTINGS_ROW_ITEM, "launcher.controls.combination", SETTINGS_LINK_COMBINATION));
    rows->back().about = ui_text("launcher.controls.combination_text");
    rows->push_back(named_row(SETTINGS_ROW_LINK, "launcher.controls.clear", SETTINGS_LINK_CLEAR));
    rows->back().off = std::none_of(sources.begin(), sources.end(), source_shown);
    rows->push_back(named_row(SETTINGS_ROW_LINK, "launcher.controls.default", SETTINGS_LINK_DEFAULT));
}

/* The choices of a setting of the controls by their ids, with the words of each. */
struct Choices {
    std::vector<std::pair<std::string, std::string>> list;
    std::string now, first; /* the present one, and the default */
};

Choices choices_of(SettingsRows *s, const SettingsRow &row) {
    Choices c;
    InputRuntime *rt = s->input;
    const auto add = [&c](const std::string &id, const std::string &words) { c.list.push_back({id, capital(words)}); };
    switch (row.setting) {
    case SETTINGS_CONTROL_GAME:
    case SETTINGS_CONTROL_EDIT:
        if (row.setting == SETTINGS_CONTROL_GAME)
            add("", ui_text("input.profile.as_global"));
        for (const std::string &id : input_scheme_ids(rt))
            c.list.push_back({id, input_scheme_label(rt, id)});
        c.now = row.setting == SETTINGS_CONTROL_GAME ? input_scheme_of_game(rt, row.game) : input_scheme_edited(rt);
        c.first = row.setting == SETTINGS_CONTROL_GAME ? "" : input_scheme_active(rt);
        break;
    case SETTINGS_CONTROL_KEYBOARD:
        add("0", ui_text("input.pad1"));
        add("1", ui_text("input.pad2"));
        add("-1", ui_text("input.none"));
        c.now = std::to_string(input_keyboard_pad(rt));
        c.first = "0";
        break;
    case SETTINGS_CONTROL_PAD:
        add("auto", ui_text("launcher.controls.automatic"));
        add("none", ui_text("input.none"));
        for (const std::string &id : input_profile_ids(rt))
            if (id != ZI_PROFILE_KEYBOARD && id != ZI_PROFILE_GAMEPAD)
                c.list.push_back({id, input_profile_label(rt, id)});
        c.now = input_pad_gamepad(rt, row.slot);
        c.first = "auto";
        break;
    case SETTINGS_CONTROL_DEVICE:
        for (const std::string &id : input_profile_ids(rt))
            if (id != ZI_PROFILE_KEYBOARD || kKeyboardShown)
                c.list.push_back({id, input_profile_label(rt, id)});
        c.now = s->device;
        c.first = kKeyboardShown ? ZI_PROFILE_KEYBOARD : ZI_PROFILE_GAMEPAD;
        break;
    case SETTINGS_CONTROL_TURBO:
        for (int frames = 1; frames <= 60; frames++)
            add(std::to_string(frames), std::to_string(frames));
        c.now = std::to_string(input_turbo_frames(rt));
        c.first = "2";
        break;
    case SETTINGS_CONTROL_MODE: {
        const char *const modes[] = {"launcher.controls.held", "launcher.controls.toggle", "launcher.controls.turbo"};
        for (int mode = 0; mode < ZI_MODE_COUNT; mode++)
            add(std::to_string(mode), ui_text(modes[mode]));
        const std::vector<ZiBinding> sources = sources_of(s, row.control, row.program);
        const size_t which = static_cast<size_t>(row.slot);
        c.now = std::to_string(which < sources.size() ? static_cast<int>(sources[which].mode) : 0);
        c.first = "0";
        break;
    }
    default: break;
    }
    return c;
}

void choose(SettingsRows *s, const SettingsRow &row, const std::string &id) {
    InputRuntime *rt = s->input;
    switch (row.setting) {
    case SETTINGS_CONTROL_GAME: input_scheme_set_game(rt, row.game, id); break;
    case SETTINGS_CONTROL_EDIT: input_scheme_edit(rt, id == input_scheme_active(rt) ? "" : id); break;
    case SETTINGS_CONTROL_KEYBOARD: input_set_keyboard_pad(rt, std::atoi(id.c_str())); break;
    case SETTINGS_CONTROL_PAD: input_set_pad_gamepad(rt, row.slot, id); break;
    case SETTINGS_CONTROL_DEVICE: s->device = id; break;
    case SETTINGS_CONTROL_TURBO: input_set_turbo_frames(rt, std::atoi(id.c_str())); break;
    case SETTINGS_CONTROL_MODE: input_set_mode(rt, s->device, row.control, row.slot, std::atoi(id.c_str())); break;
    default: break;
    }
}

/* The gamepads that a row of tuning is for. */
std::string tuned(const SettingsRow &row) {
    return row.device.empty() ? ZI_PROFILE_GAMEPAD : row.device;
}

void add_saves(SettingsRows *s, std::vector<SettingsRow> *rows) {
    if (!s->saves)
        return;
    for (const SettingsSaves &game : s->saves()) {
        rows->push_back(named_row(SETTINGS_ROW_HEAD, game.label));
        if (!game.ready || !game.readable) {
            const char *why = game.ready ? "launcher.saves.no_folder" : "launcher.saves.need_data";
            rows->push_back(named_row(SETTINGS_ROW_TEXT, why));
            continue;
        }
        rows->push_back(named_row(SETTINGS_ROW_LINK, "launcher.saves.import", SETTINGS_LINK_IMPORT));
        rows->back().game = game.id;
        rows->back().about = ui_text("launcher.saves.import_help");
        rows->push_back(named_row(SETTINGS_ROW_LINK, "launcher.saves.export_all", SETTINGS_LINK_EXPORT_ALL));
        rows->back().game = game.id;
        rows->back().about = ui_text("launcher.saves.export_all_help");
        rows->back().off = std::none_of(game.slots.begin(), game.slots.end(),
                                        [](const SaveFilesSlot &slot) { return slot.can_export; });
        for (const SaveFilesSlot &slot : game.slots) {
            rows->push_back(named_row(SETTINGS_ROW_ITEM, slot.name, SETTINGS_LINK_EXPORT));
            rows->back().text = slot.state;
            rows->back().off = !slot.can_export;
            rows->back().game = game.id;
            rows->back().slot = slot.slot;
        }
    }
}

std::string day(long long time) {
    const std::time_t seconds = static_cast<std::time_t>(time);
    std::tm local = {};
#ifdef _WIN32
    if (time <= 0 || localtime_s(&local, &seconds) != 0)
        return "";
#else
    if (time <= 0 || !localtime_r(&seconds, &local))
        return "";
#endif
    char when[32] = "";
    std::strftime(when, sizeof(when), "%Y-%m-%d", &local);
    return when;
}

/* One game's achievements, as its last run with them on left them (achievements.cpp). */
void add_game_achievements(SettingsRows *s, std::vector<SettingsRow> *rows, const std::string &id) {
    if (std::find(s->achievement_games.begin(), s->achievement_games.end(), id) == s->achievement_games.end())
        rows->push_back(named_row(SETTINGS_ROW_TEXT, "launcher.achievements.not_yet"));
    /* Signed out, the list of the last sign-in is not shown: only the sign-in asks for one. */
    const ZcfgOption *signed_in = zcfg_find(s->registry, "achievements.user");
    if (!signed_in || !zcfg_get_string(signed_in)[0]) {
        rows->push_back(named_row(SETTINGS_ROW_TEXT, "launcher.achievements.no_user"));
        return;
    }
    char folder[1024] = "";
    size_t size = 0;
    void *data = nullptr;
    if (zp_path(ZP_PATH_USER_DATA, folder, sizeof(folder)) == Z_OK)
        data = SDL_LoadFile((std::string(folder) + "achievements/" + id + ".list").c_str(), &size);
    std::istringstream file(data ? std::string(static_cast<const char *>(data), size) : std::string());
    SDL_free(data);
    std::string line;
    int unlocked = 0, total = 0, points = 0, earned = 0;
    std::vector<SettingsRow> found;
    while (std::getline(file, line)) {
        std::vector<std::string> f;
        std::istringstream parts(line);
        for (std::string part; std::getline(parts, part, '\t');)
            f.push_back(part);
        if (f.size() < 7)
            continue;
        f.resize(8); /* the description may be empty */
        const bool done = f[1] == "1";
        const int worth = std::atoi(f[2].c_str());
        SettingsRow row = named_row(SETTINGS_ROW_ACHIEVEMENT, f[6]);
        row.text = ui_format("launcher.achievements.points", {f[2]});
        row.about = f[7];
        row.locked = !done;
        const bool safe = !f[5].empty() && f[5].size() <= 64 &&
                          std::all_of(f[5].begin(), f[5].end(), [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; });
        if (safe)
            row.picture = std::string(folder) + "achievements/badges/" + f[5] + (done ? ".png" : "_lock.png");
        const std::string date = done ? day(std::atoll(f[4].c_str())) : "";
        if (done)
            row.note = date.empty() ? ui_text("launcher.achievements.done")
                                    : ui_format("launcher.achievements.done_on", {date});
        const float rarity = std::strtof(f[3].c_str(), nullptr);
        if (rarity > 0.0f) {
            char share[16];
            std::snprintf(share, sizeof(share), rarity < 10.0f ? "%.1f" : "%.0f", static_cast<double>(rarity));
            row.note += (row.note.empty() ? "" : "\n") + ui_format("launcher.achievements.rarity", {share});
        }
        found.push_back(row);
        total++;
        points += worth;
        if (done) {
            unlocked++;
            earned += worth;
        }
    }
    if (!total) {
        const ZcfgOption *user = zcfg_find(s->registry, "achievements.user");
        rows->push_back(named_row(SETTINGS_ROW_TEXT, !user || !zcfg_get_string(user)[0] ? "launcher.achievements.no_user"
                                                     : s->lists_fetching                ? "launcher.achievements.fetching"
                                                                                        : "launcher.achievements.no_list"));
        return;
    }
    rows->push_back(named_row(SETTINGS_ROW_TEXT, ui_format("launcher.achievements.count",
                                                           {std::to_string(unlocked), std::to_string(total),
                                                            std::to_string(earned), std::to_string(points)})));
    rows->insert(rows->end(), found.begin(), found.end());
}

/* The games that have a tab: in the launcher every game, over a game the running one. */
std::vector<std::pair<std::string, std::string>> listed_games(const SettingsRows &s) {
    std::vector<std::pair<std::string, std::string>> games;
    for (const auto &game : s.games)
        if (!s.in_game || game.first == s.running_game)
            games.emplace_back(game.first, game.second);
    return games;
}

void add_achievement_list(SettingsRows *s, std::vector<SettingsRow> *rows, int tab) {
    const auto games = listed_games(*s);
    if (tab < static_cast<int>(games.size()))
        add_game_achievements(s, rows, games[static_cast<size_t>(tab)].first);
}

void add_licenses(SettingsRows *s, std::vector<SettingsRow> *rows) {
    rows->push_back(named_row(SETTINGS_ROW_ITEM, kProgramName, SETTINGS_LINK_LICENSES));
    rows->back().text = ZOHAR_VERSION;
    rows->back().about = ui_text("launcher.about_text");
    rows->push_back(named_row(SETTINGS_ROW_HEAD, "launcher.about_components"));
    for (const SettingsComponent &c : s->components) {
        rows->push_back(named_row(SETTINGS_ROW_ITEM, c.name, SETTINGS_LINK_LICENSES));
        rows->back().text = c.version;
        rows->back().folder = c.folder;
        rows->back().about = std::string("licenses/") + c.folder + ": " + c.files;
    }
}

/* The display that video.display means: -1 is the primary one. */
int display_index(const SettingsRows *s, const ZcfgOption *o) {
    const int value = zcfg_get_int(o);
    return value < 0 ? s->primary_display : value;
}

/* A display mode as video.exclusive_resolution has it. */
std::string mode_text(const ZpDisplayMode &m, bool with_rate) {
    std::string text = std::to_string(m.width) + "x" + std::to_string(m.height);
    if (with_rate) {
        char rate[32];
        std::snprintf(rate, sizeof(rate), "@%.6g", m.refresh_millihertz / 1000.0);
        text += rate;
    }
    return text;
}

void read_displays(SettingsRows *s) {
    ZpDisplayInfo displays[16];
    const int display_count = std::clamp(zp_display_list(displays, 16), 0, 16);
    s->displays.clear();
    /* The primary display is the one at the desktop's origin. */
    s->primary_display = 0;
    for (int i = 0; i < display_count; i++) {
        s->displays.push_back(displays[i].name);
        if (displays[i].x == 0 && displays[i].y == 0)
            s->primary_display = i;
    }
    /* The sizes of the chosen display, the smallest first, each alone and then with its refresh rates. */
    s->resolutions = {"desktop"};
    const ZcfgOption *display = zcfg_find(s->registry, "video.display");
    const int index = display ? display_index(s, display) : -1;
    if (index < 0 || index >= display_count)
        return;
    std::vector<ZpDisplayMode> modes(static_cast<size_t>(std::max(0, displays[index].mode_count)));
    const int room = static_cast<int>(modes.size());
    const int count = room > 0 ? zp_display_modes(index, modes.data(), room) : 0;
    modes.resize(static_cast<size_t>(std::clamp(count, 0, room)));
    std::sort(modes.begin(), modes.end(), [](const ZpDisplayMode &a, const ZpDisplayMode &b) {
        return std::tie(a.width, a.height, a.refresh_millihertz) < std::tie(b.width, b.height, b.refresh_millihertz);
    });
    const auto add = [s](const std::string &text) {
        if (std::find(s->resolutions.begin(), s->resolutions.end(), text) == s->resolutions.end())
            s->resolutions.push_back(text);
    };
    for (const ZpDisplayMode &m : modes) {
        add(mode_text(m, false));
        if (m.refresh_millihertz > 0)
            add(mode_text(m, true));
    }
}

void read_devices(SettingsRows *s) {
    ZaDevOutput devices[32];
    const int count = za_dev_list_outputs(devices, 32);
    s->devices.clear();
    for (int i = 0; i < count; i++)
        s->devices.push_back(devices[i].name);
    s->devices_read = true;
}

/* The language in use: "auto" is one of them too. */
UiLanguage language_of(const ZcfgOption *o) {
    char system[256] = "";
    zp_preferred_languages(system, sizeof(system));
    return ui_resolve_language(zcfg_get_string(o), system);
}

/* The neighbour of now in a list of texts, -1 for none. A text that is not in the list goes to its first. */
int next_in_list(const std::vector<std::string> &list, const std::string &now, int direction) {
    const auto at = std::find(list.begin(), list.end(), now);
    const int index = at == list.end() ? 0 : static_cast<int>(at - list.begin()) + direction;
    return index < static_cast<int>(list.size()) ? index : -1;
}

/* The choices of an option that is a text from a list. Empty for another option. */
std::vector<std::string> list_of(const SettingsRows *s, const ZcfgOption *o) {
    std::vector<std::string> list;
    if (is(o, "video.exclusive_resolution")) {
        list = s->resolutions;
    } else if (is(o, "ui.language")) {
        list = {"auto"};
        for (const UiLanguage &l : ui_languages())
            list.push_back(l.code);
    } else if (is(o, "audio.device")) {
        list = {""};
        list.insert(list.end(), s->devices.begin(), s->devices.end());
    }
    return list;
}

/* The next multiple of step within min and max, from a value that may lie between two of them or beyond
 * the ends. Returns false when there is none in that direction. */
bool next_step(double value, double min, double max, double step, int direction, double *next) {
    const double slack = 0.01;
    const double at = value / step;
    if (direction > 0 ? value >= max - slack * step : value <= min + slack * step)
        return false;
    const double to = direction > 0 ? std::floor(at + slack) + 1.0 : std::ceil(at - slack) - 1.0;
    *next = std::clamp(to * step, min, max);
    return true;
}

bool hdr_forces_tone_mapping(const SettingsRows *s) {
    const ZcfgOption *hdr = s && s->registry ? zcfg_find(s->registry, "video.hdr") : nullptr;
    return hdr && zcfg_get_int(hdr) == ZR_HDR_ON;
}

/* Whether the list offers a choice: a graphics backend of another system is left out, and turning tone
 * mapping off is disallowed while HDR is forced on. */
bool choice_offered(const SettingsRows *s, const ZcfgOption *o, int value) {
    if (zsettings_choice_hidden(o, value))
        return false;
    if (is(o, "video.tone_mapping") && value == ZR_TONE_MAPPING_CLASSIC && hdr_forces_tone_mapping(s))
        return false;
    if (!is(o, "video.backend"))
        return true;
    const std::string name = zcfg_enum_name(o, value);
#if defined(_WIN32)
    return name != "metal";
#elif defined(__APPLE__)
    return name != "dx12";
#else
    return name != "metal" && name != "dx12";
#endif
}

/* The name of a choice, the short one when the texts have one: the value's column is narrow. */
std::string choice_text(const ZcfgOption *o, int value) {
    const char *name = zcfg_enum_name(o, value);
    const std::string brief = ui_option_text_key(o) + ".short." + (name ? name : "");
    return capital(zstr_known(brief.c_str()) ? std::string(ui_text(brief.c_str())) : ui_option_choice(o, value));
}

const Tuning *tuning_of(int field) {
    for (const Tuning &t : kTuning)
        if (t.field == field)
            return &t;
    return nullptr;
}

std::string option_value(const SettingsRows *s, const ZcfgOption *o) {
    const std::string text = zcfg_type(o) == ZCFG_STRING ? zcfg_get_string(o) : "";
    if (is(o, "video.display")) {
        const int index = zcfg_get_int(o);
        if (index < 0)
            return ui_text("settings.display.primary");
        const size_t at = static_cast<size_t>(index);
        const std::string name = at < s->displays.size() ? s->displays[at] : std::string(ui_text("settings.display.absent"));
        return ui_format("settings.display.entry", {std::to_string(index), name});
    }
    if (is(o, "video.exclusive_resolution")) {
        if (text == "desktop")
            return ui_text("launcher.options.desktop");
        const size_t x = text.find('x');
        if (x == std::string::npos)
            return text;
        const size_t rate = std::min(text.find('@'), text.size());
        const std::string size = text.substr(0, x) + " x " + text.substr(x + 1, rate - x - 1);
        return rate == text.size() ? size : size + ", " + text.substr(rate + 1) + " Hz";
    }
    if (is(o, "ui.language"))
        return text == "auto" ? ui_format("launcher.options.language_auto", {language_of(o).name}) : language_of(o).name;
    if (is(o, "ui.font"))
        return text.empty() ? std::string(ui_text("launcher.options.custom")) : file_name(text);
    if (is(o, "files.dump_textures"))
        return text.empty() ? std::string(ui_text("launcher.home.select")) : text;
    if (is(o, "audio.device")) {
        if (text.empty())
            return ui_text("settings.audio.device.default");
        const bool absent =
            s->devices_read && std::find(s->devices.begin(), s->devices.end(), text) == s->devices.end();
        return absent ? ui_format("settings.audio.device.absent", {text}) : text;
    }
#if defined(__ANDROID__)
    /* On means the other one than usual, which is Circle in the games and Cross in the menus. */
    const bool in_game = is(o, "input.swap_confirm");
    if (in_game || is(o, "input.launcher_swap_confirm"))
        return ui_text(zcfg_get_bool(o) == in_game ? "launcher.controls.confirm.cross"
                                                   : "launcher.controls.confirm.circle");
#endif
    switch (zcfg_type(o)) {
    case ZCFG_BOOL: return on_off(zcfg_get_bool(o));
    case ZCFG_ENUM: return choice_text(o, zcfg_get_int(o));
    case ZCFG_INT: return std::to_string(zcfg_get_int(o)) + (starts_with(zcfg_key(o), "audio.volume.") ? "%" : "");
    case ZCFG_FLOAT: {
        char number[64];
        if (is(o, "video.hdr_paper_white"))
            std::snprintf(number, sizeof(number), "%.0f", static_cast<double>(zcfg_get_float(o)));
        else
            std::snprintf(number, sizeof(number), "%.2f", static_cast<double>(zcfg_get_float(o)));
        return number;
    }
    default: return text;
    }
}

double float_step(const ZcfgOption *o) {
    return is(o, "video.hdr_paper_white") ? 5.0 : kFraction;
}

void step_display(SettingsRows *s, ZcfgOption *o, int direction) {
    read_displays(s);
    /* -1 is the primary display, whichever that is. Clamp an absent/unplugged index so Left can recover. */
    const int count = static_cast<int>(s->displays.size());
    const int current = std::min(std::max(-1, zcfg_get_int(o)), count);
    const int index = current + direction;
    if (index < -1 || index >= count)
        return;
    /* The name first, then the number, as display_set_display does: one change of the window. */
    if (ZcfgOption *name = zcfg_find(s->registry, "video.display_name"))
        zcfg_set_string(name, index < 0 ? "" : s->displays[static_cast<size_t>(index)].c_str());
    zcfg_set_int(o, index);
    read_displays(s);
}

/* The next choice of an enumeration that the list offers, -1 for none. */
int next_choice(const SettingsRows *s, const ZcfgOption *o, int direction) {
    int value = zcfg_get_int(o) + direction;
    while (value >= 0 && zcfg_enum_name(o, value) && !choice_offered(s, o, value))
        value += direction;
    return value >= 0 && zcfg_enum_name(o, value) ? value : -1;
}

/* The next value of a number, size times its smallest step away. Returns false when there is none in that
 * direction. */
bool next_number(const ZcfgOption *o, int direction, int size, double *next) {
    double min = 0, max = 0;
    zcfg_range(o, &min, &max);
    if (zcfg_type(o) == ZCFG_INT)
        return next_step(zcfg_get_int(o), min, max, size, direction, next);
    const double step = float_step(o);
    const double value = static_cast<double>(zcfg_get_float(o));
    if (!next_step(value / step, min / step, max / step, size, direction, next))
        return false;
    *next = std::clamp(*next * step, min, max);
    return true;
}

bool option_can_step(SettingsRows *s, const SettingsRow &row, int direction) {
    const ZcfgOption *o = row.option;
    double next = 0;
    if (is(o, "video.display")) {
        const int count = static_cast<int>(s->displays.size());
        const int current = std::min(std::max(-1, zcfg_get_int(o)), count);
        const int index = current + direction;
        return index >= -1 && index < count;
    }
    const std::vector<std::string> list = list_of(s, o);
    if (!list.empty())
        return next_in_list(list, zcfg_get_string(o), direction) >= 0;
    switch (zcfg_type(o)) {
    case ZCFG_BOOL: return zcfg_get_bool(o) != (direction > 0);
    case ZCFG_ENUM: return next_choice(s, o, direction) >= 0;
    case ZCFG_INT:
    case ZCFG_FLOAT: return next_number(o, direction, 1, &next);
    default: return false;
    }
}

int step_option(SettingsRows *s, const SettingsRow &row, int direction, int size) {
    ZcfgOption *o = row.option;
    if (is(o, "video.display")) {
        step_display(s, o, direction);
    } else if (zcfg_type(o) == ZCFG_STRING) {
        if (is(o, "audio.device"))
            read_devices(s);
        const std::vector<std::string> list = list_of(s, o);
        const int next = next_in_list(list, zcfg_get_string(o), direction);
        if (next >= 0)
            zcfg_set_string(o, list[static_cast<size_t>(next)].c_str());
    } else if (zcfg_type(o) == ZCFG_BOOL) {
        zcfg_set_bool(o, direction > 0);
    } else if (zcfg_type(o) == ZCFG_ENUM) {
        const int next = next_choice(s, o, direction);
        if (next >= 0) {
            const int prev = zcfg_get_int(o);
            zcfg_set_int(o, next);
            if (is(o, "video.hdr")) {
                if (ZcfgOption *tm = zcfg_find(s->registry, "video.tone_mapping")) {
                    if (next == ZR_HDR_ON && zcfg_get_int(tm) == ZR_TONE_MAPPING_CLASSIC)
                        zcfg_set_int(tm, ZR_TONE_MAPPING_ACES);
                    else if (prev != ZR_HDR_OFF && next == ZR_HDR_OFF)
                        zcfg_set_int(tm, ZR_TONE_MAPPING_CLASSIC);
                }
            }
        }
    } else {
        double next = 0;
        if (!next_number(o, direction, size, &next))
            return SETTINGS_LINK_NONE;
        if (zcfg_type(o) == ZCFG_INT)
            zcfg_set_int(o, static_cast<int>(std::lround(next)));
        else
            zcfg_set_float(o, static_cast<float>(next));
    }
    return SETTINGS_LINK_NONE;
}

} // namespace

const char *settings_rows_category(int index) {
    return index >= 0 && index < CATEGORY_COUNT ? kCategories[index] : nullptr;
}

int settings_rows_achievements(void) {
    return ACHIEVEMENT_LIST;
}

bool settings_rows_achievement_list(int index) {
    return index >= ACHIEVEMENT_LIST && index <= ACHIEVEMENT_LIST_3;
}

bool settings_rows_category_present(const SettingsRows &s, int index) {
    if (!settings_rows_category(index))
        return false;
#if defined(__ANDROID__)
    /* The package has neither the achievements module nor the permission to use the network. */
    if (index == ACHIEVEMENTS || settings_rows_achievement_list(index))
        return false;
#endif
    /* The first list's tab stays when there is no game to name. */
    return !settings_rows_achievement_list(index) || index == ACHIEVEMENT_LIST ||
           index - ACHIEVEMENT_LIST < static_cast<int>(listed_games(s).size());
}

std::string settings_rows_category_title(const SettingsRows &s, int index) {
    if (!settings_rows_category(index))
        return "";
    /* In the launcher a list's tab has its game's name. */
    if (settings_rows_achievement_list(index) && !s.in_game) {
        const auto games = listed_games(s);
        if (index - ACHIEVEMENT_LIST < static_cast<int>(games.size()))
            return games[static_cast<size_t>(index - ACHIEVEMENT_LIST)].second;
    }
    return ui_text(kCategoryTitles[index]);
}

std::vector<SettingsRow> settings_rows_list(SettingsRows *s, int category) {
    std::vector<SettingsRow> rows;
    switch (category) {
    case DISPLAY:
        read_displays(s);
        add_layout(s, &rows, kDisplay);
        add_others(s, &rows, category);
        break;
    case GRAPHICS:
        add_layout(s, &rows, kGraphics);
        add_others(s, &rows, category);
        break;
    case SOUND:
        read_devices(s);
        add_layout(s, &rows, kSound);
        add_others(s, &rows, category);
        break;
    case CONTROLS: add_controls(s, &rows); break;
    case GAMEPLAY:
        add_layout(s, &rows, kSpeed);
        add_layout(s, &rows, kField);
        add_others(s, &rows, category);
        for (const auto &game : s->games)
            add_game(s, &rows, game, false);
        break;
    case SAVES:
        add_layout(s, &rows, kSaves);
        add_others(s, &rows, category);
        if (s->saves) {
            rows.push_back(named_row(SETTINGS_ROW_LINK, "launcher.options.saves_files"));
            rows.back().page = SETTINGS_PAGE_SAVES;
        }
        break;
    case ACHIEVEMENT_LIST:
    case ACHIEVEMENT_LIST_2:
    case ACHIEVEMENT_LIST_3: add_achievement_list(s, &rows, category - ACHIEVEMENT_LIST); break;
    case ACHIEVEMENTS: {
        add_layout(s, &rows, kAchievements);
        add_others(s, &rows, category);
        /* Who is signed in, after the switch: choosing it signs in or out. */
        const ZcfgOption *user = zcfg_find(s->registry, "achievements.user");
        SettingsRow account = named_row(SETTINGS_ROW_ITEM, "launcher.achievements.account", SETTINGS_LINK_ACCOUNT);
        account.text = user && zcfg_get_string(user)[0] ? zcfg_get_string(user) : ui_text("launcher.achievements.signed_out");
        /* A running game holds the sign-in, so it is only changed from the launcher. */
        if (s->in_game) {
            account.link = SETTINGS_LINK_NONE;
            account.off = true;
            account.about = ui_text("launcher.achievements.account_in_game");
        }
        rows.insert(rows.begin() + (rows.empty() ? 0 : 1), account);
        if (s->in_game)
            rows.push_back(named_row(SETTINGS_ROW_TEXT, "launcher.achievements.account_in_game"));
        rows.push_back(named_row(SETTINGS_ROW_TEXT, "launcher.achievements.casual"));
        break;
    }
    case ADVANCED:
        add_layout(s, &rows, kAdvanced);
        add_others(s, &rows, category);
        if (!s->in_game) {
            rows.push_back(named_row(SETTINGS_ROW_HEAD, "settings.section.storage"));
            SettingsRow portable = named_row(SETTINGS_ROW_VALUE, "launcher.storage.portable", SETTINGS_LINK_PORTABLE);
            if (!data_folder_program_writable()) {
                portable.off = true;
                portable.about = ui_text("launcher.storage.portable_readonly");
            } else {
                portable.about = ui_text("launcher.storage.portable_help");
            }
            rows.push_back(std::move(portable));
            /* The check by hand, under the setting of the check at the start. */
            const ZcfgOption *check = zcfg_find(s->registry, "launcher.check_updates");
            for (size_t i = 0; check && i < rows.size(); i++)
                if (rows[i].option == check) {
                    rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(i) + 1,
                                named_row(SETTINGS_ROW_LINK, "launcher.update.check_now", SETTINGS_LINK_CHECK_UPDATES));
                    break;
                }
        }
        for (const auto &game : s->games)
            add_game(s, &rows, game, true);
        rows.push_back(named_row(SETTINGS_ROW_HEAD, "launcher.about"));
#if defined(__ANDROID__)
        rows.push_back(named_row(SETTINGS_ROW_TEXT, "Zohardroid (Project Zohar " ZOHAR_VERSION ")"));
#else
        rows.push_back(named_row(SETTINGS_ROW_TEXT, "Project Zohar " ZOHAR_VERSION));
#endif
        if (!s->components.empty()) {
            rows.push_back(named_row(SETTINGS_ROW_LINK, "launcher.about_notices"));
            rows.back().page = SETTINGS_PAGE_LICENSES;
        }
        break;
    default: break;
    }
    return rows;
}

std::vector<SettingsRow> settings_rows_page(SettingsRows *s, const SettingsPage &page) {
    std::vector<SettingsRow> rows;
    switch (page.kind) {
    case SETTINGS_PAGE_SAVES: add_saves(s, &rows); return rows;
    case SETTINGS_PAGE_LICENSES: add_licenses(s, &rows); return rows;
    case SETTINGS_PAGE_CONTROLS: add_more_controls(s, &rows); return rows;
    case SETTINGS_PAGE_SOURCES: add_sources(s, &rows, page); return rows;
    default: return settings_rows_list(s, page.category);
    }
}

std::string settings_row_name(const SettingsRow &row) {
    if (row.option && row.name.empty())
        return ui_option_label(row.option);
    return zstr_known(row.name.c_str()) ? ui_text(row.name.c_str()) : row.name;
}

std::string settings_row_description(const SettingsRow &row) {
    if (row.setting == SETTINGS_CONTROL_MODE && row.kind == SETTINGS_ROW_VALUE) {
        std::string text = std::string("- ") + ui_text("input.mode.held") + "\n- " + ui_text("input.mode.toggle") +
                           "\n- " + ui_text("input.mode.turbo");
        return row.about.empty() ? text : row.about + "\n\n" + text;
    }
    if (!row.about.empty())
        return row.about;
    if (row.profile || row.link == SETTINGS_LINK_PROFILES)
        return ui_text("input.profiles.help");
    switch (row.setting) {
    case SETTINGS_CONTROL_GAME: return ui_text("settings.input.game.profile");
    case SETTINGS_CONTROL_EDIT: return ui_text("input.profile.editing.help");
    case SETTINGS_CONTROL_KEYBOARD: return ui_text("settings.input.keyboard.pad");
    case SETTINGS_CONTROL_PAD:
        return ui_text(row.slot == 0 ? "settings.input.pad1.gamepad" : "settings.input.pad2.gamepad");
    case SETTINGS_CONTROL_TURBO: return ui_text("input.turbo.help");
    default: break;
    }
    switch (row.tuning) {
    case INPUT_DEAD_ZONE: return ui_text("input.dead_zone.help");
    case INPUT_THRESHOLD: return ui_text("input.threshold.help");
    case INPUT_SENSITIVITY: return ui_text("input.sensitivity.help");
    case INPUT_SWAP_STICKS: return ui_text("input.swap_sticks.help");
    case INPUT_ROUND_LEFT:
    case INPUT_ROUND_RIGHT: return ui_text("input.round.help");
    default: break;
    }
    if (!row.program.empty() && row.setting == SETTINGS_CONTROL_NONE && row.link == SETTINGS_LINK_NONE)
        return ui_text(row.program == "bug_note" ? "launcher.options.about.bug_note" : "input.program.help");
    if (row.option) {
        std::string desc = ui_option_description(row.option);
        if (row.kind == SETTINGS_ROW_PATH && *zcfg_get_string(row.option))
            return desc.empty() ? std::string(zcfg_get_string(row.option))
                                : desc + "\n\n" + zcfg_get_string(row.option);
        return desc;
    }
    return "";
}

std::string settings_row_description(const SettingsRows *s, const SettingsRow &row) {
    std::string text = settings_row_description(row);
    if (!s->in_game || !row.option)
        return text;
    if (is(row.option, "video.vertex_stage") && display_vertex_stage_replaced())
        return text + (text.empty() ? "" : "\n\n") + ui_text("settings.note.vertex_stage_replaced");
    if (zcfg_apply(row.option) == ZCFG_APPLY_NOW)
        return text;
    const bool restart = zcfg_apply(row.option) == ZCFG_APPLY_RESTART;
    return text + (text.empty() ? "" : "\n\n") + ui_text(restart ? "settings.note.restart" : "settings.note.next_scene");
}

bool settings_row_live(const SettingsRow &row) {
    if (row.kind != SETTINGS_ROW_VALUE || !row.option || zcfg_apply(row.option) != ZCFG_APPLY_NOW)
        return false;
    for (const char *key : {"video.scale", "video.aspect", "video.interface_width", "video.filter", "video.line_blend",
                            "video.hdr", "video.hdr_paper_white"})
        if (is(row.option, key))
            return true;
    char section[64] = "";
    return !std::strcmp(zsettings_group(row.option, section, sizeof(section)), "graphics");
}

std::string settings_row_value(SettingsRows *s, const SettingsRow &row) {
    if (row.kind == SETTINGS_ROW_ITEM && row.page == SETTINGS_PAGE_SOURCES) {
        const int family =
            input_profile_family(s->input, row.program.empty() ? s->device : std::string(ZI_PROFILE_GAMEPAD));
        std::string text;
        for (const ZiBinding &b : sources_of(s, row.control, row.program))
            if (source_shown(b))
                text += (text.empty() ? "" : ", ") + settings_source_text(b, family);
        return text.empty() ? "\xE2\x80\x94" : text;
    }
    if (row.kind == SETTINGS_ROW_ITEM)
        return row.text;
    if (row.link == SETTINGS_LINK_PORTABLE) {
        const bool marker = portable_mode_marker_exists();
        const bool pending_restart = marker != zp_is_portable();
        return ui_text(marker ? (pending_restart ? "launcher.storage.portable_on_restart"
                                                 : "launcher.storage.portable_on")
                              : (pending_restart ? "launcher.storage.portable_off_restart"
                                                 : "launcher.storage.portable_off"));
    }
    if (row.setting != SETTINGS_CONTROL_NONE) {
        const Choices c = choices_of(s, row);
        for (const auto &choice : c.list)
            if (choice.first == c.now)
                return choice.second;
        return c.now;
    }
    if (row.option)
        return option_value(s, row.option);
    if (row.profile) {
        const bool per_game =
            s->in_game && !s->running_game.empty() && !input_scheme_of_game(s->input, s->running_game).empty();
        return input_scheme_label(s->input, per_game ? input_scheme_active(s->input) : input_scheme_global(s->input));
    }
    if (const Tuning *t = tuning_of(row.tuning)) {
        const int value = input_tuning_value(s->input, tuned(row), t->field);
        return t->step ? std::to_string(value) + "%" : on_off(value != 0);
    }
    return "";
}

std::string settings_row_binding(SettingsRows *s, const SettingsRow &row, bool keyboard) {
    const int family = input_profile_family(s->input, ZI_PROFILE_GAMEPAD);
    const bool program = !row.program.empty();
    const std::vector<ZiBinding> bindings =
        program ? input_program_sources(s->input, row.program)
                : input_bindings(s->input, keyboard ? ZI_PROFILE_KEYBOARD : ZI_PROFILE_GAMEPAD);
    std::string text;
    for (const ZiBinding &b : bindings) {
        const bool from_keyboard =
            b.source == ZI_SOURCE_KEY || b.source == ZI_SOURCE_MOUSE_BUTTON || b.source == ZI_SOURCE_MOUSE_WHEEL;
        if (program ? from_keyboard != keyboard : b.control != row.control)
            continue;
        text += (text.empty() ? "" : ", ") + settings_source_text(b, family);
    }
    return text.empty() ? "\xE2\x80\x94" : text;
}

bool settings_row_enabled(SettingsRows *s, const SettingsRow &row) {
    if (row.kind == SETTINGS_ROW_HEAD || row.kind == SETTINGS_ROW_BIND_HEAD || row.kind == SETTINGS_ROW_TEXT ||
        row.off)
        return false;
    return !row.option || zsettings_enabled(s->registry, row.option);
}

bool settings_row_can_step(SettingsRows *s, const SettingsRow &row, int direction) {
    if (row.kind != SETTINGS_ROW_VALUE || !settings_row_enabled(s, row))
        return false;
    if (row.link == SETTINGS_LINK_PORTABLE)
        return direction > 0 ? !portable_mode_marker_exists() : portable_mode_marker_exists();
    if (row.option)
        return option_can_step(s, row, direction);
    if (row.setting != SETTINGS_CONTROL_NONE || row.profile) {
        std::vector<std::string> ids;
        std::string now;
        if (row.profile) {
            ids = input_scheme_ids(s->input);
            const bool per_game =
                s->in_game && !s->running_game.empty() && !input_scheme_of_game(s->input, s->running_game).empty();
            now = per_game ? input_scheme_active(s->input) : input_scheme_global(s->input);
        } else {
            const Choices c = choices_of(s, row);
            for (const auto &choice : c.list)
                ids.push_back(choice.first);
            now = c.now;
        }
        return next_in_list(ids, now, direction) >= 0 && !ids.empty();
    }
    const Tuning *t = tuning_of(row.tuning);
    if (!t)
        return false;
    const int value = input_tuning_value(s->input, tuned(row), t->field);
    double next = 0;
    return t->step ? next_step(value, t->min, t->max, t->step, direction, &next) : (value != 0) != (direction > 0);
}

bool settings_row_long(const SettingsRow &row) {
    const double many = 30.0; /* a shorter scale is walked through at the pace of a list */
    if (const Tuning *t = tuning_of(row.tuning))
        return t->max - t->min > many;
    const ZcfgOption *o = row.option;
    if (row.kind != SETTINGS_ROW_VALUE || !o || is(o, "video.display"))
        return false;
    const bool fraction = zcfg_type(o) == ZCFG_FLOAT;
    double min = 0, max = 0;
    if (fraction || zcfg_type(o) == ZCFG_INT)
        zcfg_range(o, &min, &max);
    return is(o, "video.exclusive_resolution") || (max - min) / (fraction ? float_step(o) : 1.0) > many;
}

int settings_row_step(SettingsRows *s, const SettingsRow &row, int direction) {
    if (row.link == SETTINGS_LINK_FONT && settings_row_enabled(s, row)) {
        /* Its two boxes: the default on the left, a file of the player's on the right. */
        if (direction > 0)
            return zcfg_get_string(row.option)[0] ? SETTINGS_LINK_NONE : row.link;
        zcfg_reset(row.option);
    }
    if (row.kind != SETTINGS_ROW_VALUE || !settings_row_enabled(s, row))
        return SETTINGS_LINK_NONE;
    if (row.link == SETTINGS_LINK_PORTABLE)
        return settings_row_can_step(s, row, direction) ? SETTINGS_LINK_PORTABLE : SETTINGS_LINK_NONE;
    const int size = std::max(1, std::abs(direction));
    direction = direction < 0 ? -1 : 1;
    if (row.option)
        return step_option(s, row, direction, size);
    if (row.setting != SETTINGS_CONTROL_NONE) {
        const Choices c = choices_of(s, row);
        int at = -1;
        for (size_t i = 0; i < c.list.size(); i++)
            at = c.list[i].first == c.now ? static_cast<int>(i) : at;
        const int next = at < 0 ? 0 : at + direction; /* a value that is not offered goes to the first */
        if (next >= 0 && next < static_cast<int>(c.list.size()))
            choose(s, row, c.list[static_cast<size_t>(next)].first);
        return SETTINGS_LINK_NONE;
    }
    if (row.profile) {
        const std::vector<std::string> ids = input_scheme_ids(s->input);
        const bool per_game =
            s->in_game && !s->running_game.empty() && !input_scheme_of_game(s->input, s->running_game).empty();
        const std::string current = per_game ? input_scheme_active(s->input) : input_scheme_global(s->input);
        const auto at = std::find(ids.begin(), ids.end(), current);
        const int index = static_cast<int>(at - ids.begin()) + direction;
        if (index >= 0 && index < static_cast<int>(ids.size())) {
            if (per_game)
                input_scheme_set_game(s->input, s->running_game, ids[static_cast<size_t>(index)]);
            else
                input_scheme_set_global(s->input, ids[static_cast<size_t>(index)]);
        }
        input_scheme_edit(s->input, ""); /* the bindings shown are those of the profile chosen */
    } else if (const Tuning *t = tuning_of(row.tuning)) {
        double next = 0;
        if (!t->step)
            input_set_tuning(s->input, tuned(row), t->field, direction > 0);
        else if (next_step(input_tuning_value(s->input, tuned(row), t->field), t->min, t->max, t->step * size, direction,
                           &next))
            input_set_tuning(s->input, tuned(row), t->field, static_cast<int>(std::lround(next)));
    }
    return SETTINGS_LINK_NONE;
}

void settings_row_reset(SettingsRows *s, const SettingsRow &row) {
    if (!settings_row_enabled(s, row))
        return;
    if (is(row.option, "video.display")) {
        if (ZcfgOption *name = zcfg_find(s->registry, "video.display_name"))
            zcfg_reset(name);
        zcfg_reset(row.option);
        read_displays(s);
    } else if (is(row.option, "video.hdr")) {
        const bool was_on = zcfg_get_int(row.option) != ZR_HDR_OFF;
        zcfg_reset(row.option);
        if (was_on)
            if (ZcfgOption *tm = zcfg_find(s->registry, "video.tone_mapping"))
                zcfg_set_int(tm, ZR_TONE_MAPPING_CLASSIC);
    } else if (is(row.option, "video.tone_mapping") && hdr_forces_tone_mapping(s)) {
        zcfg_set_int(row.option, ZR_TONE_MAPPING_ACES);
    } else if (row.option) {
        zcfg_reset(row.option);
    } else if (row.profile) {
        if (s->in_game && !s->running_game.empty() && !input_scheme_of_game(s->input, s->running_game).empty())
            input_scheme_set_game(s->input, s->running_game, "");
        else
            input_scheme_set_global(s->input, INPUT_SCHEME_DEFAULT);
        input_scheme_edit(s->input, "");
    } else if (row.setting != SETTINGS_CONTROL_NONE && row.kind == SETTINGS_ROW_VALUE) {
        choose(s, row, choices_of(s, row).first);
    } else if (const Tuning *t = tuning_of(row.tuning)) {
        const std::string key = "input.profiles." + input_scheme_edited(s->input) + "." + ZI_PROFILE_GAMEPAD + "." + t->key;
        if (tuned(row) != ZI_PROFILE_GAMEPAD)
            input_set_tuning(s->input, row.device, t->field, -1); /* a model: as any gamepad has it */
        else if (ZcfgOption *o = zcfg_find(s->registry, key.c_str()))
            zcfg_reset(o);
    } else if (row.kind == SETTINGS_ROW_LINK || row.link != SETTINGS_LINK_NONE) {
        return;
    } else if (!row.program.empty()) {
        input_program_reset(s->input, row.program);
    } else if (row.page == SETTINGS_PAGE_SOURCES) {
        input_reset_control(s->input, s->device, row.control);
    } else if (row.kind == SETTINGS_ROW_BIND) {
        input_reset_control(s->input, ZI_PROFILE_KEYBOARD, row.control);
        input_reset_control(s->input, ZI_PROFILE_GAMEPAD, row.control);
    }
}

bool settings_row_can_clear(SettingsRows *s, const SettingsRow &row) {
    if (!s || !s->input || !settings_row_enabled(s, row))
        return false;
    if (row.kind == SETTINGS_ROW_BIND) {
        if (!row.program.empty()) {
            const std::vector<ZiBinding> sources = input_program_sources(s->input, row.program);
            return std::any_of(sources.begin(), sources.end(), source_shown);
        }
        for (const char *profile : {ZI_PROFILE_KEYBOARD, ZI_PROFILE_GAMEPAD}) {
            if (!kKeyboardShown && !std::strcmp(profile, ZI_PROFILE_KEYBOARD))
                continue;
            for (const ZiBinding &b : input_bindings(s->input, profile))
                if (b.control == row.control)
                    return true;
        }
        return false;
    }
    if (row.kind == SETTINGS_ROW_ITEM && row.page == SETTINGS_PAGE_SOURCES) {
        const std::vector<ZiBinding> sources = sources_of(s, row.control, row.program);
        return std::any_of(sources.begin(), sources.end(), source_shown);
    }
    return false;
}

void settings_row_clear(SettingsRows *s, const SettingsRow &row, int scope) {
    if (!s || !s->input || !settings_row_enabled(s, row))
        return;
    if (row.kind == SETTINGS_ROW_BIND) {
        if (!row.program.empty()) {
            if (scope == SETTINGS_CLEAR_KEYBOARD)
                input_program_clear_device(s->input, row.program, true);
            else if (scope == SETTINGS_CLEAR_GAMEPAD)
                input_program_clear_device(s->input, row.program, false);
            else
                input_program_clear(s->input, row.program);
        } else {
            if (kKeyboardShown && (scope == SETTINGS_CLEAR_ALL || scope == SETTINGS_CLEAR_KEYBOARD))
                input_clear(s->input, ZI_PROFILE_KEYBOARD, row.control);
            if (scope == SETTINGS_CLEAR_ALL || scope == SETTINGS_CLEAR_GAMEPAD)
                input_clear(s->input, ZI_PROFILE_GAMEPAD, row.control);
        }
    } else if (row.kind == SETTINGS_ROW_ITEM && row.page == SETTINGS_PAGE_SOURCES) {
        if (!row.program.empty())
            input_program_clear(s->input, row.program);
        else
            input_clear(s->input, s->device, row.control);
    }
}

std::vector<std::string> settings_gamepads(SettingsRows *s) {
    ZiDeviceInfo pads[16];
    const int count = std::min(zi_gamepad_list(pads, 16), 16);
    std::vector<std::string> lines;
    for (int i = 0; s->input && i < count; i++) {
        const std::string name = pads[i].model[0] ? input_profile_label(s->input, pads[i].model)
                                                  : std::string(ui_text("input.unknown_model"));
        lines.push_back(pads[i].port >= 0
                            ? ui_format("input.gamepad_on_pad", {name, std::to_string(pads[i].port + 1)})
                            : ui_format("input.gamepad_no_pad", {name}));
    }
    if (lines.empty())
        lines.push_back(ui_text("input.no_gamepad"));
    return lines;
}

void settings_remove_source(SettingsRows *s, const SettingsPage &page, int which) {
    if (page.program.empty())
        input_unbind(s->input, s->device, page.control, which);
    else
        input_program_unbind(s->input, page.program, which);
}

namespace {

/* What is printed on the buttons of each make of gamepad, by the platform's number of the button. A name
 * with '#' first is a text key. Null: the words that every make shares. */
struct PadNames {
    const char *buttons[11];
    const char *left_trigger, *right_trigger;
};
const PadNames kXbox = {
    {"A", "B", "X", "Y", "View", "#launcher.options.source.guide", "Menu", nullptr, nullptr, "LB", "RB"}, "LT", "RT"};
const PadNames kShapes = {{"#input.action.cross", "#input.action.circle", "#input.action.square",
                           "#input.action.triangle", "#launcher.options.source.share", "PS", "Options", nullptr,
                           nullptr, "L1", "R1"},
                          "L2",
                          "R2"};
const PadNames kNintendo = {{"B", "A", "Y", "X", "-", "Home", "+", nullptr, nullptr, "L", "R"}, "ZL", "ZR"};
const char *const kButtons[] = {nullptr,
                                nullptr,
                                nullptr,
                                nullptr,
                                nullptr,
                                nullptr,
                                nullptr,
                                "#launcher.options.source.left_stick",
                                "#launcher.options.source.right_stick",
                                nullptr,
                                nullptr,
                                "#launcher.options.source.dpad_up",
                                "#launcher.options.source.dpad_down",
                                "#launcher.options.source.dpad_left",
                                "#launcher.options.source.dpad_right",
                                "#launcher.options.source.share",
                                nullptr,
                                nullptr,
                                nullptr,
                                nullptr,
                                "#launcher.options.source.touchpad"};
/* The sticks, by twice the axis and one more for its positive half. */
const char *const kSticks[] = {"input.action.left_stick_left",  "input.action.left_stick_right",
                               "input.action.left_stick_up",    "input.action.left_stick_down",
                               "input.action.right_stick_left", "input.action.right_stick_right",
                               "input.action.right_stick_up",   "input.action.right_stick_down"};

/* One source alone, without its combination or mode. */
std::string single_text(int source, int code, int family) {
    const PadNames &pad = family == ZI_FAMILY_SHAPES ? kShapes : family == ZI_FAMILY_NINTENDO ? kNintendo : kXbox;
    const size_t index = static_cast<size_t>(std::max(0, code));
    const char *name = nullptr;
    if (source == ZI_SOURCE_PAD_BUTTON) {
        name = index < std::size(pad.buttons) ? pad.buttons[index] : nullptr;
        if (!name && index < std::size(kButtons))
            name = kButtons[index];
    } else if (source == ZI_SOURCE_PAD_AXIS_PLUS || source == ZI_SOURCE_PAD_AXIS_MINUS) {
        const bool plus = source == ZI_SOURCE_PAD_AXIS_PLUS;
        if (index < std::size(kSticks) / 2)
            return ui_text(kSticks[index * 2 + (plus ? 1 : 0)]);
        if (plus)
            name = index == 4 ? pad.left_trigger : index == 5 ? pad.right_trigger : nullptr;
    }
    if (name)
        return *name == '#' ? ui_text(name + 1) : name;
    ZiBinding alone = {};
    alone.source = static_cast<decltype(alone.source)>(source);
    alone.code = static_cast<decltype(alone.code)>(code);
    if (source == ZI_SOURCE_KEY) {
        char text[64] = "";
        zi_source_format(&alone, text, sizeof(text)); /* "key:F1" */
        const char *colon = std::strchr(text, ':');
        return colon ? colon + 1 : text;
    }
    return input_source_label(alone, family);
}

} // namespace

std::string settings_source_text(const ZiBinding &b, int family) {
    std::string text = single_text(b.source, b.code, family);
    if (b.source2)
        text = ui_format("input.source.combination", {single_text(b.source2, b.code2, family), text});
    if (b.mode == ZI_MODE_TOGGLE)
        text = ui_format("input.source.mode.toggle", {text});
    else if (b.mode == ZI_MODE_TURBO)
        text = ui_format("input.source.mode.turbo", {text});
    return text;
}
