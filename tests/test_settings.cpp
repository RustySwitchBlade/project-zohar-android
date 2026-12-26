/* The settings lists and the program's interface strings: the category and section of each kind of
 * option, the options left out or without effect, the save at each change, the run's command line settings that a save keeps
 * out of the file, the language files (the shipped Spanish file is complete and switches the
 * strings), and every key the program's sources look up has an English text. */
#include "autosave.h"
#include "debug_wiring.h"
#include "display.h"
#include "achievement_options.h"
#include "field_options.h"
#include "input_options.h"
#include "mods.h"
#include "settings_autosave.h"
#include "speed_control.h"
#include "ui_strings.h"

#include "zohar/zcfg.h"
#include "zohar/zgame.h"
#include "zohar/zi.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zr_scene.h"
#include "zohar/zsettings.h"
#include "zohar/zsettings_page.h"
#include "zohar/zstr.h"
#include "ztest.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>

namespace {

std::string read_file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool contains(const std::string &text, const char *part) {
    return text.find(part) != std::string::npos;
}

/* The category and the section of an option, "graphics/quality". */
std::string place(const ZcfgOption *o) {
    char section[128];
    const std::string group = zsettings_group(o, section, sizeof(section));
    return group + "/" + section;
}

/* The file also carries the texts of the options that a game module registers. This test links
 * no game module, so those keys are unknown to it and are not counted: the program's own check
 * (zohar --check-language) covers them with the game linked. */
void count_problem(void *user, int, const char *key, int, const char *message) {
    if (std::strncmp(key, "settings.game.", 14) == 0 && std::strncmp(key, "settings.game.test.", 19) != 0)
        return;
    ++*static_cast<int *>(user);
    std::fprintf(stderr, "language file: %s: %s\n", key, message);
}

} // namespace

int main(int argc, char **argv) {
    std::string build = argc > 1 ? argv[1] : ".";
    std::string source = argc > 2 ? argv[2] : "..";
    std::string root = build + "/test_settings_root/";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    zp_set_data_root(root.c_str());
    int log = zlog_channel("test");

    ui_strings_register();
    ZcfgRegistry *r = zcfg_registry_create();
    DisplayOptions display;
    display_register_options(r, &display);
    UiOptions ui;
    ui_register_options(r, &ui);
    InputOptions input;
    input_register_options(r, nullptr, &input);
    SpeedOptions speed;
    speed_register_options(r, &speed);
    mods_register_options(r, {"x1", "x2"});
    DebugOptions debug;
    debug_register_options(r, &debug);
    AutosaveOptions autosave_options;
    autosave_register_options(r, &autosave_options);
    FieldOptions field_options;
    field_register_options(r, &field_options);
    AchievementOptions achievement_options;
    achievement_register_options(r, &achievement_options);
    ZTEST_CHECK(!zcfg_get_bool(debug.tester_tools)); /* the tools that change the game are off at first */
    /* Options of the kinds a game registers. */
    ZcfgMeta now = {"settings.game.test.fix.a", ZCFG_APPLY_NEXT_SCENE};
    ZcfgOption *game_bool = zcfg_register_bool(r, "game.test.fix.a", false, &now);
    (void)game_bool;
    zstr_add("settings.game.test.fix.a", "A fix of the test game.");
    ZcfgOption *game_float = zcfg_register_float(r, "game.test.limit.b", 1.0f, 0.0f, 4.0f, nullptr);
    ZcfgOption *odd = zcfg_register_int(r, "zz.other", 5, 0, 10, nullptr);
    ui_register_option_strings(r);

    /* ---- The category and section of each option ---- */
    const char *const order[] = {"display", "graphics", "audio", "input", "game", "ui", "mods", "advanced", "achievements"};
    for (int i = 0; i < 9; i++)
        ZTEST_CHECK_STR(zsettings_group_id(i), order[i]);
    ZTEST_CHECK(zsettings_group_id(9) == nullptr);
    /* The texture levels and the anisotropy: choices beside the other graphics options, both off by default. */
    ZTEST_CHECK_STR(place(display.mipmaps).c_str(), "graphics/quality");
    ZTEST_CHECK_STR(place(display.anisotropy).c_str(), "graphics/quality");
    ZTEST_CHECK_EQ(zcfg_get_int(display.mipmaps), 0);
    ZTEST_CHECK_STR(zcfg_enum_name(display.anisotropy, zcfg_get_int(display.anisotropy)), "off");
    ZTEST_CHECK_STR(zcfg_enum_name(display.mipmaps, 1), "scenery");
    ZTEST_CHECK_STR(zcfg_enum_name(display.anisotropy, 4), "16x");
    ZTEST_CHECK_STR(place(display.vsync).c_str(), "display/frames");
    ZTEST_CHECK_STR(place(display.aspect).c_str(), "display/picture");
    ZTEST_CHECK_STR(place(display.cutscene_aspect).c_str(), "display/picture");
    ZTEST_CHECK_EQ(zcfg_get_int(display.cutscene_aspect), 0);
    ZTEST_CHECK_STR(zcfg_enum_name(display.cutscene_aspect, 0), "match");
    ZTEST_CHECK_STR(zcfg_enum_name(display.cutscene_aspect, 1), "4:3");
    ZTEST_CHECK_STR(zcfg_enum_name(display.cutscene_aspect, 3), "16:9");
    ZTEST_CHECK_STR(zcfg_enum_name(display.cutscene_aspect, 5), "32:9");
    {
        /* Cutscene aspect ratio override: applies only during cutscenes and only when not "match". */
        zcfg_set_int(display.aspect, 3);          /* 21:9 */
        zcfg_set_int(display.cutscene_aspect, 0); /* match */
        ZrPresentOptions gameplay = display_present_options(display, 59940, false, false);
        ZrPresentOptions cutscene_match = display_present_options(display, 59940, false, true);
        ZTEST_CHECK_EQ(gameplay.picture_width, zr_picture_width_for(64, 27));
        ZTEST_CHECK_EQ(cutscene_match.picture_width, zr_picture_width_for(64, 27));

        zcfg_set_int(display.cutscene_aspect, 1); /* 4:3 */
        ZrPresentOptions gameplay_still_wide = display_present_options(display, 59940, false, false);
        ZrPresentOptions cutscene_4_3 = display_present_options(display, 59940, false, true);
        ZTEST_CHECK_EQ(gameplay_still_wide.picture_width, zr_picture_width_for(64, 27));
        ZTEST_CHECK_EQ(cutscene_4_3.picture_width, 0);

        zcfg_set_int(display.cutscene_aspect, 3); /* 16:9 */
        ZrPresentOptions cutscene_16_9 = display_present_options(display, 59940, false, true);
        ZTEST_CHECK_EQ(cutscene_16_9.picture_width, zr_picture_width_for(16, 9));

        zcfg_reset(display.aspect);
        zcfg_reset(display.cutscene_aspect);
    }
    ZTEST_CHECK_STR(place(input.keyboard_pad).c_str(), "input/");
    ZTEST_CHECK_STR(place(ui.font).c_str(), "ui/");
    ZTEST_CHECK_STR(place(autosave_options.minutes).c_str(), "game/saves");
    /* A game's options are under its id, its debugging tools with the other tools, and the options of
     * a namespace the lists do not know in a section of their own. */
    ZcfgOption *game_debug = zcfg_register_bool(r, "game.test.debug.menus", false, nullptr);
    ZTEST_CHECK_STR(place(game_bool).c_str(), "game/game.test");
    ZTEST_CHECK(place(game_debug).rfind("advanced/", 0) == 0);
    ZTEST_CHECK_STR(place(odd).c_str(), "advanced/other.zz");
    /* Every option is in a category that the lists have. */
    for (int i = 0; i < zcfg_count(r); i++) {
        char section[128];
        const std::string group = zsettings_group(zcfg_at(r, i), section, sizeof(section));
        bool known = false;
        for (const char *id : order)
            known = known || group == id;
        ZTEST_CHECK(known);
    }

    /* ---- Options left out of the lists, and options that wait for another's choice ---- */
    /* The older key and button settings of the fast forward are not listed: the program control is. */
    ZTEST_CHECK(!zsettings_listed(zcfg_find(r, "input.fast_forward.key")));
    ZTEST_CHECK(!zsettings_listed(zcfg_find(r, "input.fast_forward.pad")));
    /* The automatic save: on every 10 minutes by default, its interval and notice without effect while
     * it is off, the interval for tests not shown. */
    ZTEST_CHECK(zcfg_get_bool(autosave_options.enabled));
    ZTEST_CHECK_STR(zcfg_enum_name(autosave_options.minutes, zcfg_get_int(autosave_options.minutes)), "10");
    ZTEST_CHECK(!zsettings_listed(autosave_options.test_seconds));
    ZTEST_CHECK(!zcfg_get_bool(autosave_options.save_anywhere)); /* saving at the save points only, as the original */
    ZTEST_CHECK(zsettings_listed(autosave_options.save_anywhere));
    ZTEST_CHECK(zsettings_listed(autosave_options.minutes));
    ZTEST_CHECK(zsettings_enabled(r, autosave_options.minutes));
    ZTEST_CHECK(!zcfg_get_bool(field_options.quick_heal)); /* off by default, as the original */
    ZTEST_CHECK(!zcfg_get_bool(field_options.fast_text));  /* off by default, as the original */
    ZTEST_CHECK(zcfg_get_bool(field_options.quick_heal_notice));
    ZTEST_CHECK(zcfg_get_bool(field_options.quick_heal_confirm));
    ZTEST_CHECK_STR(zcfg_enum_name(field_options.quick_heal_priority, zcfg_get_int(field_options.quick_heal_priority)),
                    "items");
    for (ZcfgOption *o : {field_options.fast_text, field_options.quick_heal, field_options.quick_heal_priority,
                          field_options.quick_heal_notice, field_options.quick_heal_confirm}) {
        ZTEST_CHECK(zsettings_listed(o));
        ZTEST_CHECK_STR(place(o).c_str(), "game/field");
    }
    ZTEST_CHECK(!zsettings_dependent(field_options.fast_text) && zsettings_enabled(r, field_options.fast_text));
    for (ZcfgOption *o :
         {field_options.quick_heal_priority, field_options.quick_heal_notice, field_options.quick_heal_confirm}) {
        ZTEST_CHECK(zsettings_dependent(o) && !zsettings_enabled(r, o));
        zcfg_set_bool(field_options.quick_heal, true);
        ZTEST_CHECK(zsettings_enabled(r, o));
        zcfg_reset(field_options.quick_heal);
    }
    /* The dependent options of the HDR output and the materials (from main). */
    ZTEST_CHECK(zsettings_dependent(display.hdr_paper_white));
    ZTEST_CHECK(!zsettings_enabled(r, display.hdr_paper_white));
    zcfg_set_int(display.hdr, ZR_HDR_AUTO);
    ZTEST_CHECK(zsettings_enabled(r, display.hdr_paper_white));
    zcfg_set_int(display.hdr, ZR_HDR_ON);
    ZTEST_CHECK(zsettings_enabled(r, display.hdr_paper_white));
    zcfg_reset(display.hdr);
    ZTEST_CHECK(!zsettings_enabled(r, display.hdr_paper_white));
    ZTEST_CHECK(zsettings_dependent(display.materials));
    ZTEST_CHECK(!zsettings_enabled(r, display.materials));
    zcfg_set_int(display.lighting, ZR_LIGHTING_PIXEL);
    ZTEST_CHECK(zsettings_enabled(r, display.materials));
    zcfg_reset(display.lighting);
    ZTEST_CHECK(!zsettings_enabled(r, display.materials));
    /* The game's own options screen: its Gameplay tab has the field options (the dependent ones while
     * they act), and no option of a game. */
    {
        ZcfgOption *rows[64];
        auto has_row = [](ZcfgOption *const *list, int n, const ZcfgOption *target) {
            for (int i = 0; i < n; i++)
                if (list[i] == target)
                    return true;
            return false;
        };
        int gameplay_tab = -1;
        for (int t = 0; t < ZSETTINGS_PAGE_TAB_COUNT; t++)
            if (!std::strcmp(zsettings_page_tab_name(t), "Gameplay"))
                gameplay_tab = t;
        ZTEST_CHECK(gameplay_tab > ZSETTINGS_PAGE_TAB_GAME);
        zcfg_set_bool(field_options.quick_heal, true);
        int n = zsettings_page_rows(r, gameplay_tab, rows, 64);
        ZTEST_CHECK(has_row(rows, n, field_options.fast_text));
        ZTEST_CHECK(has_row(rows, n, field_options.quick_heal));
        ZTEST_CHECK(has_row(rows, n, field_options.quick_heal_priority));
        ZTEST_CHECK(has_row(rows, n, field_options.quick_heal_notice));
        ZTEST_CHECK(has_row(rows, n, field_options.quick_heal_confirm));
        ZTEST_CHECK(!has_row(rows, n, game_bool));
        zcfg_reset(field_options.quick_heal);
        n = zsettings_page_rows(r, gameplay_tab, rows, 64);
        ZTEST_CHECK(has_row(rows, n, field_options.fast_text));
        ZTEST_CHECK(has_row(rows, n, field_options.quick_heal));
        ZTEST_CHECK(!has_row(rows, n, field_options.quick_heal_priority));
        ZTEST_CHECK(!has_row(rows, n, field_options.quick_heal_notice));
        ZTEST_CHECK(!has_row(rows, n, field_options.quick_heal_confirm));
    }
    zcfg_set_bool(autosave_options.enabled, false);
    ZTEST_CHECK(!zsettings_enabled(r, autosave_options.minutes) && !zsettings_enabled(r, autosave_options.notice));
    zcfg_reset(autosave_options.enabled);

    /* ---- Achievements: category, unlisted user, and chained enable rules ---- */
    ZTEST_CHECK(!zcfg_get_bool(achievement_options.enabled));
    ZTEST_CHECK_STR(place(achievement_options.enabled).c_str(), "achievements/");
    ZTEST_CHECK(!zsettings_listed(achievement_options.user));
    ZTEST_CHECK(zsettings_listed(achievement_options.enabled));
    ZTEST_CHECK(!ui_option_description(achievement_options.enabled).empty());
    for (ZcfgOption *o : {achievement_options.popups, achievement_options.position, achievement_options.indicators,
                          achievement_options.indicator_position, achievement_options.progress,
                          achievement_options.progress_position, achievement_options.sound}) {
        ZTEST_CHECK(zsettings_listed(o));
        ZTEST_CHECK_STR(place(o).c_str(), "achievements/show");
        ZTEST_CHECK(!ui_option_description(o).empty());
        ZTEST_CHECK(zsettings_dependent(o) && !zsettings_enabled(r, o));
    }
    zcfg_set_bool(achievement_options.enabled, true);
    for (ZcfgOption *o : {achievement_options.popups, achievement_options.position, achievement_options.indicators,
                          achievement_options.indicator_position, achievement_options.progress,
                          achievement_options.progress_position, achievement_options.sound})
        ZTEST_CHECK(zsettings_enabled(r, o));
    /* Turning off popups disables both popup_position and sound; indicators and progress stay enabled. */
    zcfg_set_bool(achievement_options.popups, false);
    ZTEST_CHECK(!zsettings_enabled(r, achievement_options.position));
    ZTEST_CHECK(!zsettings_enabled(r, achievement_options.sound));
    ZTEST_CHECK(zsettings_enabled(r, achievement_options.indicator_position));
    ZTEST_CHECK(zsettings_enabled(r, achievement_options.progress_position));
    zcfg_set_bool(achievement_options.indicators, false);
    ZTEST_CHECK(!zsettings_enabled(r, achievement_options.indicator_position));
    zcfg_set_bool(achievement_options.progress, false);
    ZTEST_CHECK(!zsettings_enabled(r, achievement_options.progress_position));
    zcfg_reset(achievement_options.popups);
    zcfg_reset(achievement_options.indicators);
    zcfg_reset(achievement_options.progress);
    zcfg_reset(achievement_options.enabled);
    for (ZcfgOption *o : {achievement_options.popups, achievement_options.position, achievement_options.indicators,
                          achievement_options.indicator_position, achievement_options.progress,
                          achievement_options.progress_position, achievement_options.sound})
        ZTEST_CHECK(!zsettings_enabled(r, o));

    /* ---- Labels, descriptions and choices in English ---- */
    ZTEST_CHECK_STR(ui_option_label(display.vsync).c_str(), "VSync");
    ZTEST_CHECK_STR(ui_option_label(game_bool).c_str(), "game.test.fix.a"); /* no label: the key */
    ZTEST_CHECK_STR(ui_option_description(game_bool).c_str(), "A fix of the test game.");
    ZTEST_CHECK(ui_option_description(game_float).empty());
    ZTEST_CHECK_STR(ui_option_choice(display.vsync, ZR_VSYNC_ADAPTIVE).c_str(), "adaptive");
    ZTEST_CHECK_STR(ui_option_text_key(game_float).c_str(), "settings.game.test.limit.b");

    /* ---- The picture additions of a game ---- */
    ZTEST_CHECK(!zsettings_listed(display.window_x) && !zsettings_listed(display.scale));
    ZTEST_CHECK(zsettings_listed(display.vsync));
    /* A game that does not call for a picture addition does not list its options. */
    ZTEST_CHECK(zsettings_listed(display.reflections) && zsettings_listed(display.glow_light));
    zsettings_set_picture_additions(ZGAME_PICTURE_GLOW);
    ZTEST_CHECK(!zsettings_listed(display.reflections) && !zsettings_listed(display.reflection_strength));
    ZTEST_CHECK(zsettings_listed(display.glow) && zsettings_listed(display.glow_bloom));
    zsettings_set_picture_additions(0);
    ZTEST_CHECK(!zsettings_listed(display.glow) && zsettings_listed(display.occlusion));
    zsettings_set_picture_additions(~0u);
    ZcfgOption *exclusive = zcfg_find(r, "video.exclusive_resolution");
    ZTEST_CHECK(exclusive && !zsettings_enabled(r, exclusive));
    ZTEST_CHECK(zsettings_enabled(r, display.vsync));

    /* ---- Save at each change, at the next flush ---- */
    char config[1024];
    ZTEST_CHECK_EQ(zp_path(ZP_PATH_CONFIG, config, sizeof(config)), Z_OK);
    std::string settings_path = std::string(config) + "settings.toml";
    /* SettingsAutosave and UiRuntime have no stop API (process-lifetime callbacks); keep pointers
     * reachable for LeakSanitizer while destroying the registry itself. */
    static SettingsAutosave *autosave = nullptr;
    autosave = settings_autosave_start(r, settings_path);
    ZTEST_CHECK(!settings_autosave_flush(autosave)); /* nothing changed */
    ZTEST_CHECK_EQ(settings_autosave_result(autosave), Z_ERROR_NOT_FOUND);
    zcfg_set_int(display.vsync, ZR_VSYNC_OFF);
    ZTEST_CHECK(settings_autosave_flush(autosave));
    ZTEST_CHECK_EQ(settings_autosave_result(autosave), Z_OK);
    ZTEST_CHECK(contains(read_file(settings_path), "\nvideo.vsync = \"off\"\n"));
    ZTEST_CHECK(!settings_autosave_flush(autosave));
    /* An option registered later (a new gamepad model's) is followed from the next flush. */
    InputProfileOptions *model = input_profile_options(&input, "pad-1234-abcd");
    ZTEST_CHECK(!settings_autosave_flush(autosave));
    zcfg_set_int(model->tuning[INPUT_DEAD_ZONE], 12);
    ZTEST_CHECK(settings_autosave_flush(autosave));
    ZTEST_CHECK(contains(read_file(settings_path), "input.profiles.default.model.pad-1234-abcd.dead_zone = 12"));
    ZTEST_CHECK_EQ(settings_autosave_writes(autosave), 2);
    /* One that has a value before that flush, as a new control profile has its name, is written by it. */
    zcfg_set_string(zcfg_register_string(r, "input.profiles.later.name", "", nullptr), "Later");
    ZTEST_CHECK(settings_autosave_flush(autosave));
    ZTEST_CHECK(contains(read_file(settings_path), "input.profiles.later.name = \"Later\""));

    /* ---- The run's command line settings never reach a file written during the run ---- */
    DisplayOverrides overridden;
    ZTEST_CHECK_EQ(display_apply_overrides(r, {"video.scale=integer", "video.filter=sharp", "video.filter=nearest"},
                                           &overridden, log),
                   0);
    ZTEST_CHECK(zcfg_held_for_run(display.scale) && zcfg_held_for_run(display.filter));
    zcfg_set_bool(display.pause_unfocused, false); /* some other change writes the file */
    ZTEST_CHECK(settings_autosave_flush(autosave));
    std::string text = read_file(settings_path);
    ZTEST_CHECK(!contains(text, "\nvideo.scale = "));
    ZTEST_CHECK(!contains(text, "\nvideo.filter = "));
    ZTEST_CHECK(contains(text, "\nvideo.pause_unfocused = false\n"));
    /* A setting changed on the page during the run is the user's: saved, and kept at the end. */
    zcfg_set_int(display.scale, ZR_SCALE_STRETCH);
    ZTEST_CHECK(!zcfg_held_for_run(display.scale));
    ZTEST_CHECK(settings_autosave_flush(autosave));
    ZTEST_CHECK(contains(read_file(settings_path), "\nvideo.scale = \"stretch\"\n"));
    display_restore_overrides(&overridden);
    ZTEST_CHECK_EQ(zcfg_get_int(display.scale), ZR_SCALE_STRETCH);
    ZTEST_CHECK_EQ(zcfg_get_int(display.filter), ZR_PRESENT_NEAREST); /* from before both entries */
    ZTEST_CHECK(!zcfg_held_for_run(display.filter));
    ZTEST_CHECK_EQ(zcfg_hold_for_run(display.filter, "blurry"), Z_ERROR_FORMAT);
    ZTEST_CHECK(!zcfg_held_for_run(display.filter));

    /* ---- Languages: English, the files found, the system's choice ---- */
    std::vector<UiLanguage> languages = ui_languages();
    ZTEST_CHECK(!languages.empty() && languages[0].code == "en");
    std::string lang_folder = std::string(config) + "lang/";
    std::filesystem::create_directories(lang_folder, ec);
    std::filesystem::copy_file(source + "/app/lang/es.toml", lang_folder + "es.toml",
                               std::filesystem::copy_options::overwrite_existing, ec);
    ZTEST_CHECK(!ec);
    languages = ui_languages();
    bool spanish = false;
    for (const UiLanguage &l : languages)
        spanish = spanish || (l.code == "es" && l.name == "Español");
    ZTEST_CHECK(spanish);
    ZTEST_CHECK_STR(ui_resolve_language("auto", "fr_FR,es_MX,en_US").code.c_str(), "es");
    ZTEST_CHECK_STR(ui_resolve_language("auto", "fr_FR,de").code.c_str(), "en");
    ZTEST_CHECK_STR(ui_resolve_language("auto", "").code.c_str(), "en");
    ZTEST_CHECK_STR(ui_resolve_language("en", "es").code.c_str(), "en");
    ZTEST_CHECK_STR(ui_resolve_language("es", "").code.c_str(), "es");
    ZTEST_CHECK_STR(ui_resolve_language("../es", "").code.c_str(), "en"); /* not a code: no file */

    /* ---- The Spanish file is complete for every key of the program's own options ---- */
    zi_set_actions(nullptr, 0); /* the console pad's controls, which the game module's equal */
    ui_register_option_strings(r);
    /* The test's own options are not the program's: their keys are the only ones allowed to lack. */
    /* The English texts of the program, as the app loads them (app/strings/english.cpp): without them
     * every key of the program would be unknown here, and only the test's own would be known. */
    int english_problems = 0;
    std::string english = read_file(source + "/app/lang/en.toml");
    ZTEST_CHECK(!english.empty());
    zstr_add_text(english.data(), english.size(), count_problem, &english_problems);
    ZTEST_CHECK_EQ(english_problems, 0);
    int problems = 0;
    zstr_check_file((source + "/app/lang/es.toml").c_str(), count_problem, &problems);
    int test_keys = 0;
    for (int i = 0; i < zstr_count(); i++) {
        const char *key = zstr_key_at(i);
        test_keys += std::strncmp(key, "settings.game.test.", 19) == 0;
    }
    ZTEST_CHECK_EQ(problems, test_keys);

    /* ---- Switching the language changes the strings, a missing key stays English ---- */
    ZcfgOption *language = ui.language;
    static UiRuntime *ui_runtime = nullptr;
    ui_runtime = ui_start(ui, nullptr, log);
    ZTEST_CHECK(ui_runtime != nullptr);
    zcfg_set_string(language, "es");
    ZTEST_CHECK_STR(zstr_language(), "es");
    ZTEST_CHECK_STR(ui_text("launcher.play"), "Jugar");
    ZTEST_CHECK_STR(ui_option_label(display.vsync).c_str(), "VSync");
    ZTEST_CHECK_STR(ui_option_choice(display.vsync, ZR_VSYNC_ADAPTIVE).c_str(), "adaptativo");
    ZTEST_CHECK(contains(ui_option_description(display.scale), "Cómo llena la imagen la ventana"));
    ZTEST_CHECK_STR(ui_format("launcher.disc_number", {"12"}).c_str(), "Disco 12");
    ZTEST_CHECK_STR(ui_format("launcher.saves.slot_name", {"3", "12"}).c_str(), "Ranura 3");
    ZTEST_CHECK_STR(input_profile_label(nullptr, ZI_PROFILE_KEYBOARD).c_str(), "Teclado y ratón");
    ZTEST_CHECK_STR(ui_option_description(game_bool).c_str(), "A fix of the test game.");
    ZTEST_CHECK_STR(ui_text("settings.group.display"), "Pantalla");
    ZTEST_CHECK_STR(ui_text("settings.group.graphics"), "Gráficos");
    ZTEST_CHECK_STR(ui_option_label(input.swap_confirm).c_str(), "Intercambiar Aceptar y Cancelar en el juego");
    ZTEST_CHECK_STR(ui_option_label(input.launcher_swap_confirm).c_str(),
                    "Intercambiar Aceptar y Cancelar en el lanzador");
    ZTEST_CHECK_STR(ui_option_label(input.background_gamepad).c_str(), "Mando en segundo plano");
    zcfg_set_string(language, "en");
    ZTEST_CHECK_STR(ui_text("launcher.play"), "Play");
    ZTEST_CHECK_STR(ui_option_label(input.swap_confirm).c_str(), "Swap Confirm and Cancel in-game");
    ZTEST_CHECK_STR(ui_option_label(input.launcher_swap_confirm).c_str(), "Swap Confirm and Cancel in launcher");
    ZTEST_CHECK_STR(ui_option_label(input.background_gamepad).c_str(), "Gamepad in the background");
    /* A language file of the user's with a damaged line: English stays. */
    {
        std::ofstream out(lang_folder + "xx.toml");
        out << "\"launcher.play\" = \"broken\n";
    }
    zcfg_set_string(language, "xx");
    ZTEST_CHECK_STR(zstr_language(), "en");
    ZTEST_CHECK_STR(ui_text("launcher.play"), "Play");

    /* ---- Every key the program's sources look up has an English text ---- */
    const char *const sources[] = {"launcher/launcher.cpp",        "session.cpp",
                                   "launcher/game_menu.cpp",       "launcher/launcher_mods.cpp",
                                   "settings/input_options.cpp",   "settings/autosave.cpp",
                                   "debug/debug_wiring.cpp",       "debug/perf_stats.cpp",
                                   "launcher/settings_rows.cpp",   "launcher/launcher_settings.cpp",
                                   "launcher/launcher_home.cpp",   "mods/mods_rows.cpp",
                                   "launcher/save_files.cpp",      "achievements/achievements.cpp",
                                   "achievements/achievement_account.cpp"};
    std::regex lookup(R"re((?:ui_text|ui_format|ui_label|zstr_get|text)\(\s*"([a-z0-9_.]+)")re");
    std::regex choice(R"re(\?\s*"((?:launcher|settings|input|achievements)\.[a-z0-9_.]+)"\s*:)re");
    int looked_up = 0;
    for (const char *file : sources) {
        std::string code = read_file(source + "/app/" + file);
        ZTEST_CHECK(!code.empty());
        for (const std::regex &re : {lookup, choice}) {
            for (auto it = std::sregex_iterator(code.begin(), code.end(), re); it != std::sregex_iterator(); ++it) {
                std::string key = (*it)[1].str();
                looked_up++;
                if (!zstr_known(key.c_str())) {
                    std::fprintf(stderr, "%s: the key '%s' has no English text\n", file, key.c_str());
                    ZTEST_CHECK(zstr_known(key.c_str()));
                }
            }
        }
    }
    ZTEST_CHECK(looked_up > 100);
    zcfg_registry_destroy(r);
    ZTEST_END();
}
