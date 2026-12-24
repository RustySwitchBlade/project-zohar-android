/* Where the settings show each option (zsettings.h). */
#include "zohar/zsettings.h"

#include "zohar/zgame.h"
#include "zohar/zr_scene.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

/* Where the lists show an option: its category, its section in the category and its place there.
 * The categories follow what a player looks for, not the namespaces of the keys: the keys and the
 * settings file stay as they are. An option without a row here falls to the rules of place_of. */
struct Place {
    const char *key, *group, *section;
};
const Place kPlaces[] = {
    {"video.window_mode", "display", "window"},
    {"ui.launcher_window", "display", "window"},
    {"video.exclusive_resolution", "display", "window"},
    {"video.pause_unfocused", "display", "window"},
    {"video.aspect", "display", "picture"},
    {"video.interface_width", "display", "picture"},
    {"video.hdr", "display", "picture"},
    {"video.hdr_paper_white", "display", "picture"},
    {"video.frame_rate", "display", "frames"},
    {"video.vsync", "display", "frames"},
    {"video.resolution", "graphics", "quality"},
    {"video.antialiasing", "graphics", "quality"},
    {"video.antialiasing_level", "graphics", "quality"},
    {"video.mipmaps", "graphics", "quality"},
    {"video.anisotropy", "graphics", "quality"},
    {"video.steady_60", "graphics", "quality"},
    {"video.lighting", "graphics", "lighting"},
    {"video.materials", "graphics", "lighting"},
    {"video.shadows", "graphics", "lighting"},
    {"video.shadow_quality", "graphics", "lighting"},
    {"video.shadow_strength", "graphics", "lighting"},
    {"video.shadow_softness", "graphics", "lighting"},
    {"video.occlusion", "graphics", "lighting"},
    {"video.occlusion_places", "graphics", "lighting"},
    {"video.occlusion_characters", "graphics", "lighting"},
    {"video.occlusion_radius", "graphics", "lighting"},
    {"video.bounce_light", "graphics", "lighting"},
    {"video.bounce_light_strength", "graphics", "lighting"},
    {"video.bounce_light_radius", "graphics", "lighting"},
    {"video.bounce_light_scenery", "graphics", "lighting"},
    {"video.reflections", "graphics", "effects"},
    {"video.reflection_strength", "graphics", "effects"},
    {"video.glow", "graphics", "effects"},
    {"video.glow_light", "graphics", "effects"},
    {"video.glow_bloom", "graphics", "effects"},
    {"video.tone_mapping", "graphics", "effects"},
    {"video.dof", "graphics", "effects"},
    {"video.lens_flare", "graphics", "effects"},
    {"video.dither", "graphics", "effects"},
    {"video.fmv_chroma_smoothing", "graphics", "movies"},
    {"video.fmv_deblocking", "graphics", "movies"},
    {"video.fmv_filter", "graphics", "movies"},
    {"video.filter", "graphics", "advanced"},
    {"video.line_blend", "graphics", "advanced"},
    {"video.field_rate", "graphics", "advanced"},
    {"video.vertex_stage", "graphics", "advanced"},
    {"video.backend", "graphics", "advanced"},
    {"audio.volume.master", "audio", "volume"},
    {"audio.volume.music", "audio", "volume"},
    {"audio.volume.effects", "audio", "volume"},
    {"audio.volume.voices", "audio", "volume"},
    {"audio.volume.movies", "audio", "volume"},
    {"audio.device", "audio", "output"},
    {"audio.latency", "audio", "output"},
    {"audio.mute_unfocused", "audio", "output"},
    {"speed.battle", "game", "speed"},
    {"speed.fast_forward.factor", "game", "speed"},
    {"speed.fast_forward.mode", "game", "speed"},
    {"speed.fast_forward.indicator", "game", "speed"},
    {"saves.autosave", "game", "saves"},
    {"saves.autosave_minutes", "game", "saves"},
    {"saves.autosave_notice", "game", "saves"},
    {"saves.save_anywhere", "game", "saves"},
    {"field.quick_heal", "game", "field"},
    {"field.quick_heal_priority", "game", "field"},
    {"field.quick_heal_confirm", "game", "field"},
    {"field.quick_heal_notice", "game", "field"},
    {"field.fast_text", "game", "field"},
    {"ui.language", "ui", ""},
    {"ui.font_size", "ui", ""},
    {"files.dump_textures", "mods", "tools"},
    {"debug.tester_tools", "advanced", "tools"},
    {"debug.play_log", "advanced", "tools"},
    {"launcher.check_updates", "advanced", "updates"},
    {"achievements.enabled", "achievements", ""},
    {"achievements.popups", "achievements", "show"},
    {"achievements.popup_position", "achievements", "show"},
    {"achievements.indicators", "achievements", "show"},
    {"achievements.indicator_position", "achievements", "show"},
    {"achievements.progress", "achievements", "show"},
    {"achievements.progress_position", "achievements", "show"},
    {"achievements.sound", "achievements", "show"},
};

/* The categories in the order shown, and the sections of each in their order. A section whose id is
 * "advanced" or "mod_lists" is folded until it is opened. Sections of games ("game.x1") and of other namespaces
 * come after the listed ones. */
struct GroupOrder {
    const char *id;
    const char *sections[5];
};
const GroupOrder kGroups[] = {
    {"display", {"window", "picture", "frames"}},
    {"graphics", {"quality", "lighting", "effects", "movies", "advanced"}},
    {"audio", {"volume", "output"}},
    {"input", {}},
    {"game", {"speed", "saves", "field"}},
    {"ui", {""}},
    {"mods", {"mod_lists", "tools"}},
    {"advanced", {"tools", "updates"}},
    {"achievements", {"", "show"}},
};

/* An option that only acts under one choice of another option, or under any choice but one when the
 * choice starts with '!'. The lists show it under that option. */
struct EnableRule {
    const char *key, *controller, *choice;
};
const EnableRule kEnableRules[] = {
    {"video.exclusive_resolution", "video.window_mode", "exclusive"},
    {"saves.autosave_minutes", "saves.autosave", "true"},
    {"saves.autosave_notice", "saves.autosave", "true"},
    {"field.quick_heal_priority", "field.quick_heal", "true"},
    {"field.quick_heal_confirm", "field.quick_heal", "true"},
    {"field.quick_heal_notice", "field.quick_heal", "true"},
#if defined(__ANDROID__)
    {"video.frame_rate", "video.steady_60", "!true"},
    {"video.occlusion", "video.steady_60", "!true"},
    {"video.bounce_light", "video.steady_60", "!true"},
    {"video.reflections", "video.steady_60", "!true"},
    {"video.dof", "video.steady_60", "!true"},
    {"video.lens_flare", "video.steady_60", "!true"},
#endif
    {"video.shadow_quality", "video.shadows", "dynamic"},
    {"video.shadow_strength", "video.shadows", "dynamic"},
    {"video.shadow_softness", "video.shadows", "dynamic"},
    {"video.occlusion_places", "video.occlusion", "true"},
    {"video.occlusion_characters", "video.occlusion", "true"},
    {"video.occlusion_radius", "video.occlusion", "true"},
    {"video.glow_light", "video.glow", "true"},
    {"video.glow_bloom", "video.glow", "true"},
    {"video.reflection_strength", "video.reflections", "true"},
    {"video.bounce_light_strength", "video.bounce_light", "true"},
    {"video.bounce_light_radius", "video.bounce_light", "true"},
    {"video.bounce_light_scenery", "video.bounce_light", "true"},
    {"video.antialiasing_level", "video.antialiasing", "!off"},
    {"video.hdr_paper_white", "video.hdr", "!off"},
    {"video.materials", "video.lighting", "pixel"},
    {"achievements.popups", "achievements.enabled", "true"},
    {"achievements.popup_position", "achievements.popups", "true"},
    {"achievements.indicators", "achievements.enabled", "true"},
    {"achievements.indicator_position", "achievements.indicators", "true"},
    {"achievements.progress", "achievements.enabled", "true"},
    {"achievements.progress_position", "achievements.progress", "true"},
    {"achievements.sound", "achievements.popups", "true"},
};

/* Settings the lists leave out: the window's place and size and the display it was on, which the
 * program keeps by itself at exit, and the way the picture fills the window, whose default suits
 * every display. They stay in the settings file and on the command line. */
const char *const kUnlisted[] = {
    "video.window_width", "video.window_height", "video.window_x", "video.window_y", "video.display",
    "video.display_name", "video.scale", "video.integer_aspect", "ui.font", "saves.autosave_test_seconds",
    /* the fast forward's older key and button, moved into the program control input.program.fast_forward */
    /* who is signed in to RetroAchievements: the Achievements category shows it in a row of its own */
    "achievements.user",
    "input.fast_forward.key", "input.fast_forward.pad",
    /* the release the user chose to skip in the launcher's update check: set by its dialog */
    "launcher.update_skipped"};

/* The options of a picture addition that needs calls of the game's own (ZGameModule.picture_additions). */
struct AdditionOption {
    const char *key;
    unsigned addition;
};
const AdditionOption kAdditionOptions[] = {
    {"video.reflections", ZGAME_PICTURE_REFLECTIONS},
    {"video.reflection_strength", ZGAME_PICTURE_REFLECTIONS},
    {"video.glow", ZGAME_PICTURE_GLOW},
    {"video.glow_light", ZGAME_PICTURE_GLOW},
    {"video.glow_bloom", ZGAME_PICTURE_GLOW},
};

/* The running game's picture additions, all of them while no game runs. */
std::atomic<unsigned> g_picture_additions{~0u};

const EnableRule *rule_of(const ZcfgOption *o) {
    for (const EnableRule &rule : kEnableRules) {
        if (!std::strcmp(rule.key, zcfg_key(o)))
            return &rule;
    }
    return nullptr;
}

} // namespace

const char *zsettings_group_id(int index) {
    const int count = static_cast<int>(sizeof(kGroups) / sizeof(kGroups[0]));
    return index >= 0 && index < count ? kGroups[index].id : nullptr;
}

const char *zsettings_group_section(int group, int index) {
    if (!zsettings_group_id(group) || index < 0 || index >= 5)
        return nullptr;
    return kGroups[group].sections[index];
}

const char *zsettings_group(const ZcfgOption *o, char *section, size_t size) {
    const std::string key = zcfg_key(o);
    const char *group = "advanced";
    std::string place;
    bool found = false;
    for (const Place &p : kPlaces) {
        if (key == p.key) {
            group = p.group;
            place = p.section;
            found = true;
            break;
        }
    }
    if (!found) {
        const size_t dot = key.find('.');
        const std::string space = key.substr(0, dot);
        if (space == "video") {
            group = "graphics";
            place = "advanced";
        } else if (space == "audio") {
            group = "audio";
            place = "output";
        } else if (space == "input") {
            group = "input";
        } else if (space == "ui") {
            group = "ui";
        } else if (space == "files") {
            /* files.mods.GAME: the lists of the Mods page, as text. */
            group = "mods";
            place = key.compare(0, 11, "files.mods.") == 0 ? "mod_lists" : "tools";
        } else if (space == "speed") {
            group = "game";
            place = "speed";
        } else if (space == "saves") {
            group = "game";
            place = "saves";
        } else if (space == "field") {
            group = "game";
            place = "field";
        } else if (space == "debug") {
            place = "tools";
        } else if (space == "game" && dot != std::string::npos) {
            /* A game's options under its name, its debugging tools with the other tools. */
            const size_t second = key.find('.', dot + 1);
            place = key.substr(0, second);
            const bool debug = second != std::string::npos && key.compare(second + 1, 6, "debug.") == 0;
            group = debug ? "advanced" : "game";
        } else {
            place = "other." + space;
        }
    }
    if (section && size > 0)
        std::snprintf(section, size, "%s", place.c_str());
    return group;
}

int zsettings_rank(const ZcfgOption *o) {
    const int count = static_cast<int>(sizeof(kPlaces) / sizeof(kPlaces[0]));
    for (int i = 0; i < count; i++) {
        if (!std::strcmp(kPlaces[i].key, zcfg_key(o)))
            return i;
    }
    return count;
}

bool zsettings_listed(const ZcfgOption *o) {
    for (const char *key : kUnlisted) {
        if (!std::strcmp(key, zcfg_key(o)))
            return false;
    }
    for (const AdditionOption &option : kAdditionOptions) {
        if (!std::strcmp(option.key, zcfg_key(o)))
            return (g_picture_additions.load(std::memory_order_relaxed) & option.addition) != 0;
    }
    return true;
}

void zsettings_set_picture_additions(unsigned additions) {
    g_picture_additions.store(additions, std::memory_order_relaxed);
}

bool zsettings_dependent(const ZcfgOption *o) {
    return rule_of(o) != nullptr;
}

bool zsettings_enabled(ZcfgRegistry *r, const ZcfgOption *o) {
    const EnableRule *rule = rule_of(o);
    if (!rule)
        return true;
    const ZcfgOption *controller = zcfg_find(r, rule->controller);
    /* A setting whose controller is off itself is off too. */
    if (controller && !zsettings_enabled(r, controller))
        return false;
    /* The choice of an enumeration by its name, of a switch as true or false. */
    const char *choice = !controller                          ? nullptr
                         : zcfg_type(controller) == ZCFG_BOOL ? (zcfg_get_bool(controller) ? "true" : "false")
                                                              : zcfg_enum_name(controller, zcfg_get_int(controller));
    if (rule->choice[0] == '!')
        return !choice || std::strcmp(choice, rule->choice + 1) != 0;
    return !choice || !std::strcmp(choice, rule->choice);
}

bool zsettings_choice_hidden(const ZcfgOption *o, int value) {
    return !std::strcmp(zcfg_key(o), "video.vertex_stage") && value == ZR_VERTEX_STAGE_COMPARE &&
           zcfg_get_int(o) != value;
}
