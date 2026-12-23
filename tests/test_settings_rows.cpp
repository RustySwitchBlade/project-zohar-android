/* The rows of the launcher's settings screen (settings_rows.h): every option that the settings list is on
 * the screen once, every row has its words, and the steps, the reset and the greyed rows. */
#include "audio_options.h"
#include "autosave.h"
#include "data_folder.h"
#include "debug_wiring.h"
#include "display.h"
#include "achievement_options.h"
#include "field_options.h"
#include "input_options.h"
#include "mods.h"
#include "settings_rows.h"
#include "speed_control.h"
#include "texture_dump.h"
#include "ui_strings.h"

#include "zohar/zcfg.h"
#include "zohar/zi.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zsettings.h"
#include "zohar/zstr.h"
#include "ztest.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>

namespace {

bool starts(const std::string &text, const char *prefix) {
    return text.compare(0, std::strlen(prefix), prefix) == 0;
}

/* The row of an option, in whichever category it is. */
SettingsRow row_of(SettingsRows *s, const char *key) {
    for (int c = 0; settings_rows_category(c); c++)
        for (const SettingsRow &row : settings_rows_list(s, c))
            if (row.option && !std::strcmp(zcfg_key(row.option), key))
                return row;
    std::fprintf(stderr, "no row for %s\n", key);
    ZTEST_CHECK(false);
    return {};
}

} // namespace

int main(int argc, char **argv) {
    const std::string root = std::string(argc > 1 ? argv[1] : ".") + "/test_settings_rows_root/";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    zp_set_data_root(root.c_str());

    ui_strings_register();
    ZcfgRegistry *r = zcfg_registry_create();
    DisplayOptions display;
    display_register_options(r, &display);
    AudioOptions audio;
    audio_register_options(r, &audio);
    UiOptions ui;
    ui_register_options(r, &ui);
    InputOptions input;
    input_register_options(r, nullptr, &input, {{"test", "Test game"}});
    SpeedOptions speed;
    speed_register_options(r, &speed);
    mods_register_options(r, {"x1", "x2", "x3"});
    data_folder_register_options(r, {"x1", "x2", "x3"});
    texture_dump_register_option(r);
    DebugOptions debug;
    debug_register_options(r, &debug);
    AutosaveOptions autosave;
    autosave_register_options(r, &autosave);
    FieldOptions field;
    field_register_options(r, &field);
    AchievementOptions achievements;
    achievement_register_options(r, &achievements);
    zcfg_register_bool(r, "game.test.fix.a", false, nullptr);
    zcfg_register_bool(r, "game.test.system.b", false, nullptr);
    zcfg_register_bool(r, "game.test.debug.c", false, nullptr);
    /* Options that the screen's layout does not name, as a later version of the program may add. */
    zcfg_register_bool(r, "video.later", false, nullptr);
    zcfg_register_bool(r, "saves.later", false, nullptr);
    zcfg_register_bool(r, "zz.later", false, nullptr);
    ui_register_option_strings(r);

    SettingsRows s;
    s.registry = r;
    s.input = input_start(&input, zlog_channel("test"));
    s.games = {{"test", "Test game"}};

    /* ---- Every listed option once, every row with words ---- */
    std::map<std::string, int> seen;
    for (int c = 0; settings_rows_category(c); c++) {
        ZTEST_CHECK(!settings_rows_category_title(s, c).empty());
        for (const SettingsRow &row : settings_rows_list(&s, c)) {
            if (row.option)
                seen[zcfg_key(row.option)]++;
            const std::string name = settings_row_name(row);
            const bool raw = starts(name, "launcher.") || starts(name, "settings.") || starts(name, "input.");
            if (raw || (name.empty() && row.kind != SETTINGS_ROW_BIND_HEAD)) {
                std::fprintf(stderr, "a row of %s has no name: '%s'\n", settings_rows_category(c), name.c_str());
                ZTEST_CHECK(false);
            }
            if (row.kind == SETTINGS_ROW_VALUE)
                ZTEST_CHECK(!settings_row_value(&s, row).empty());
        }
    }
    for (int i = 0; i < zcfg_count(r); i++) {
        const std::string key = zcfg_key(zcfg_at(r, i));
        /* The controls have rows of their own, the lists of mods are the Mods page's,
         * and the data folders are chosen in each game's setup dialog. */
        const bool input_shown = key == "input.button_symbols" || key == "input.swap_confirm" ||
                                 key == "input.launcher_swap_confirm" || key == "input.background_gamepad";
        const bool elsewhere =
            (starts(key, "input.") && !input_shown) || starts(key, "files.mods.") || starts(key, "files.data.");
        if (elsewhere || !zsettings_listed(zcfg_at(r, i)))
            continue;
        if (seen[key] != 1) {
            std::fprintf(stderr, "%s is on the screen %d times\n", key.c_str(), seen[key]);
            ZTEST_CHECK_EQ(seen[key], 1);
        }
    }
    for (const auto &entry : seen)
        ZTEST_CHECK_EQ(entry.second <= 1, true);

    /* ---- Steps stop at both ends, and the reset is of that row alone ---- */
    const SettingsRow music = row_of(&s, "audio.volume.music");
    ZTEST_CHECK_STR(settings_row_value(&s, music).c_str(), "100%");
    settings_row_step(&s, music, 1);
    ZTEST_CHECK_EQ(zcfg_get_int(audio.music), 100);
    settings_row_step(&s, music, -1);
    ZTEST_CHECK_EQ(zcfg_get_int(audio.music), 99);
    settings_row_step(&s, music, -10); /* a held arrow: the next ten */
    ZTEST_CHECK_EQ(zcfg_get_int(audio.music), 90);
    zcfg_set_int(audio.music, 47);
    settings_row_step(&s, music, 5);
    ZTEST_CHECK_EQ(zcfg_get_int(audio.music), 50);
    ZTEST_CHECK(settings_row_long(music));
    zcfg_set_int(audio.effects, 30);
    settings_row_reset(&s, music);
    ZTEST_CHECK(zcfg_get_int(audio.music) == 100 && zcfg_get_int(audio.effects) == 30);

    /* ---- An arrow is lit exactly while a step in its direction changes the value ---- */
    for (int c = 0; settings_rows_category(c); c++) {
        for (const SettingsRow &row : settings_rows_list(&s, c)) {
            if (row.kind != SETTINGS_ROW_VALUE || row.link != SETTINGS_LINK_NONE || !settings_row_enabled(&s, row))
                continue;
            for (int direction : {-1, 1}) {
                int steps = 0;
                for (; steps < 1000; steps++) {
                    const std::string value = settings_row_value(&s, row);
                    const bool lit = settings_row_can_step(&s, row, direction);
                    settings_row_step(&s, row, direction);
                    if (lit != (settings_row_value(&s, row) != value)) {
                        std::fprintf(stderr, "%s at '%s': the arrow is wrong\n", settings_row_name(row).c_str(),
                                     value.c_str());
                        ZTEST_CHECK(false);
                    }
                    if (!lit)
                        break;
                }
                ZTEST_CHECK(steps < 1000); /* no value goes round */
            }
            settings_row_reset(&s, row);
        }
    }

    /* ---- A setting with a fraction has every hundredth of its range, its default among them ---- */
    zcfg_set_bool(zcfg_find(r, "video.lighting"), true);
    for (const SettingsRow &row : settings_rows_list(&s, 1)) {
        if (!row.option || zcfg_type(row.option) != ZCFG_FLOAT || !settings_row_enabled(&s, row))
            continue;
        double min = 0, max = 0;
        zcfg_range(row.option, &min, &max);
        const std::string first = settings_row_value(&s, row);
        while (settings_row_can_step(&s, row, -1))
            settings_row_step(&s, row, -1);
        int steps = 0, met = settings_row_value(&s, row) == first;
        for (; settings_row_can_step(&s, row, 1) && steps < 1000; steps++) {
            settings_row_step(&s, row, 1);
            met += settings_row_value(&s, row) == first;
        }
        ZTEST_CHECK_EQ(steps, static_cast<int>((max - min) * 100.0 + 0.5));
        ZTEST_CHECK_EQ(met, 1);
        settings_row_reset(&s, row);
    }

    /* ---- The exclusive modes: every size alone and with its refresh rates, as the program reads them ---- */
    zcfg_set_int(display.window_mode, ZP_EXCLUSIVE);
    const SettingsRow resolution = row_of(&s, "video.exclusive_resolution");
    ZTEST_CHECK(settings_row_enabled(&s, resolution));
    for (size_t i = 0; i < s.resolutions.size(); i++) {
        int width = 0, height = 0, rate = 0;
        ZTEST_CHECK_STR(zcfg_get_string(resolution.option), s.resolutions[i].c_str());
        ZTEST_CHECK(display_parse_resolution(zcfg_get_string(resolution.option), &width, &height, &rate));
        ZTEST_CHECK((rate > 0) == (s.resolutions[i].find('@') != std::string::npos));
        settings_row_step(&s, resolution, 1);
    }
    zcfg_set_string(resolution.option, "1920x1080@59.94");
    ZTEST_CHECK_STR(settings_row_value(&s, resolution).c_str(), "1920 x 1080, 59.94 Hz");
    settings_row_reset(&s, resolution);
    zcfg_reset(display.window_mode);

    /* ---- The system's language is a choice of its own ---- */
    const SettingsRow language = row_of(&s, "ui.language");
    settings_row_reset(&s, language);
    ZTEST_CHECK_STR(zcfg_get_string(language.option), "auto");
    settings_row_step(&s, language, 1);
    ZTEST_CHECK(std::strcmp(zcfg_get_string(language.option), "auto") != 0);
    settings_row_step(&s, language, -1);
    ZTEST_CHECK_STR(zcfg_get_string(language.option), "auto");

    /* ---- The launcher's own window is apart from the game's ---- */
    const SettingsRow launcher = row_of(&s, "ui.launcher_window");
    ZTEST_CHECK_EQ(zcfg_get_int(launcher.option), UI_LAUNCHER_WINDOWED);
    const int game_window = zcfg_get_int(display.window_mode);
    settings_row_step(&s, launcher, 1);
    ZTEST_CHECK_EQ(zcfg_get_int(launcher.option), UI_LAUNCHER_FULLSCREEN);
    ZTEST_CHECK_EQ(zcfg_get_int(display.window_mode), game_window);
    settings_row_step(&s, launcher, -1);
    ZTEST_CHECK_EQ(zcfg_get_int(launcher.option), UI_LAUNCHER_WINDOWED);

    const SettingsRow pause = row_of(&s, "video.pause_unfocused");
    settings_row_step(&s, pause, 1);
    ZTEST_CHECK(zcfg_get_bool(display.pause_unfocused));
    settings_row_step(&s, pause, -1);
    ZTEST_CHECK(!zcfg_get_bool(display.pause_unfocused));

    /* ---- A setting that does nothing now is greyed and keeps its value ---- */
    const SettingsRow level = row_of(&s, "video.antialiasing_level");
    const int before = zcfg_get_int(level.option);
    ZTEST_CHECK(!settings_row_enabled(&s, level));
    settings_row_step(&s, level, -1);
    settings_row_step(&s, level, 1);
    ZTEST_CHECK_EQ(zcfg_get_int(level.option), before);
    settings_row_step(&s, row_of(&s, "video.antialiasing"), 1);
    ZTEST_CHECK(settings_row_enabled(&s, level));

    /* ---- A folder: the row selects one, shows it and clears it ---- */
    const SettingsRow dump = row_of(&s, "files.dump_textures");
    ZTEST_CHECK(dump.kind == SETTINGS_ROW_PATH && dump.link == SETTINGS_LINK_DUMP);
    ZTEST_CHECK_STR(settings_row_value(&s, dump).c_str(), "Select");
    ZTEST_CHECK_STR(settings_row_description(dump).c_str(), ui_option_description(dump.option).c_str());
    zcfg_set_string(dump.option, "/some/where/pictures");
    ZTEST_CHECK_STR(settings_row_value(&s, dump).c_str(), "/some/where/pictures");
    ZTEST_CHECK_STR(settings_row_description(dump).c_str(),
                    (ui_option_description(dump.option) + "\n\n/some/where/pictures").c_str());
    settings_row_reset(&s, dump);
    ZTEST_CHECK_STR(zcfg_get_string(dump.option), "");

    /* ---- The debug tools' font: the default on the left, a file on the right ---- */
    const SettingsRow font = row_of(&s, "ui.font");
    ZTEST_CHECK_STR(settings_row_name(font).c_str(), "Debug tools font");
    ZTEST_CHECK_STR(settings_row_value(&s, font).c_str(), "Custom");
    ZTEST_CHECK_EQ(settings_row_step(&s, font, 1), SETTINGS_LINK_FONT);
    ZTEST_CHECK_STR(zcfg_get_string(font.option), ""); /* until a file is chosen */
    zcfg_set_string(font.option, "/some/where/letters.ttf");
    ZTEST_CHECK_STR(settings_row_value(&s, font).c_str(), "letters.ttf");
    ZTEST_CHECK_EQ(settings_row_step(&s, font, 1), SETTINGS_LINK_NONE);
    ZTEST_CHECK_EQ(settings_row_step(&s, font, -1), SETTINGS_LINK_NONE);
    ZTEST_CHECK_STR(zcfg_get_string(font.option), "");
    ZTEST_CHECK_STR(settings_row_value(&s, row_of(&s, "ui.font_size")).c_str(), "0");

    /* ---- The page of the saves: a game without data says so, a save that cannot be exported is greyed ---- */
    SettingsSaves ready, empty;
    ready.id = "test";
    ready.label = "Test game";
    ready.ready = ready.readable = true;
    ready.slots = {{100, "Autosave", "today", false}, {3, "Slot 3", "yesterday", true}};
    empty.label = "Other game";
    s.saves = [&]() { return std::vector<SettingsSaves>{ready, empty}; };
    SettingsPage page;
    page.kind = SETTINGS_PAGE_SAVES;
    const std::vector<SettingsRow> saves = settings_rows_page(&s, page);
    ZTEST_CHECK_EQ(saves.size(), 7);
    ZTEST_CHECK(saves[1].link == SETTINGS_LINK_IMPORT && saves[1].game == "test");
    ZTEST_CHECK(saves[2].link == SETTINGS_LINK_EXPORT_ALL && saves[2].game == "test");
    ZTEST_CHECK(settings_row_enabled(&s, saves[2]));
    ZTEST_CHECK(!settings_row_enabled(&s, saves[3]) && settings_row_enabled(&s, saves[4]));
    ZTEST_CHECK(saves[4].link == SETTINGS_LINK_EXPORT && saves[4].slot == 3);
    ZTEST_CHECK_STR(settings_row_value(&s, saves[4]).c_str(), "yesterday");
    ZTEST_CHECK(saves[6].kind == SETTINGS_ROW_TEXT && !settings_row_enabled(&s, saves[6]));
    ready.slots.pop_back(); /* the automatic save alone: there is nothing for a card */
    ZTEST_CHECK(!settings_row_enabled(&s, settings_rows_page(&s, page)[2]));

    /* ---- The page of the licenses: each component with its version, and its files beside the list ---- */
    s.components = {{"Part", "1.2", "part", "LICENSE.txt"}};
    page.kind = SETTINGS_PAGE_LICENSES;
    const std::vector<SettingsRow> licenses = settings_rows_page(&s, page);
    ZTEST_CHECK_EQ(licenses.size(), 3);
    ZTEST_CHECK_STR(settings_row_value(&s, licenses[2]).c_str(), "1.2");
    ZTEST_CHECK_STR(settings_row_description(licenses[2]).c_str(), "licenses/part: LICENSE.txt");

    /* ---- The rest of the controls' settings ---- */
    SettingsPage more, sources;
    more.kind = SETTINGS_PAGE_CONTROLS;
    sources.kind = SETTINGS_PAGE_SOURCES;
    const auto setting = [&](const SettingsPage &of, int which, int slot) {
        for (const SettingsRow &row : settings_rows_page(&s, of))
            if (row.setting == which && row.slot == slot)
                return row;
        ZTEST_CHECK(false);
        return SettingsRow();
    };
    for (const SettingsRow &row : settings_rows_page(&s, more)) {
        const std::string name = settings_row_name(row);
        ZTEST_CHECK(!name.empty() && !starts(name, "launcher.") && !starts(name, "input."));
        if (row.kind == SETTINGS_ROW_VALUE || row.kind == SETTINGS_ROW_ITEM)
            ZTEST_CHECK(!settings_row_value(&s, row).empty());
    }
    /* Each game's profile: the one for all games first. */
    std::string made;
    ZTEST_CHECK_EQ(input_scheme_create(s.input, "Mine", "", &made), Z_OK);
    const SettingsRow of_game = setting(more, SETTINGS_CONTROL_GAME, 0);
    settings_row_step(&s, of_game, 1);
    settings_row_step(&s, of_game, 1);
    ZTEST_CHECK_STR(settings_row_value(&s, of_game).c_str(), "Mine");
    settings_row_reset(&s, of_game);
    ZTEST_CHECK_STR(input_scheme_of_game(s.input, "test").c_str(), "");
    /* The pads. */
    const SettingsRow drives = setting(more, SETTINGS_CONTROL_KEYBOARD, 0);
    settings_row_step(&s, drives, 1);
    settings_row_step(&s, drives, 1);
    settings_row_step(&s, drives, 1);
    ZTEST_CHECK_EQ(input_keyboard_pad(s.input), -1);
    settings_row_reset(&s, drives);
    ZTEST_CHECK_EQ(input_keyboard_pad(s.input), 0);
    settings_row_step(&s, setting(more, SETTINGS_CONTROL_PAD, 1), 1);
    ZTEST_CHECK_STR(input_pad_gamepad(s.input, 1).c_str(), "none");
    /* The edited profile alone changes, and the category shows the chosen one again. */
    settings_row_step(&s, setting(more, SETTINGS_CONTROL_EDIT, 0), 1);
    settings_row_step(&s, setting(more, SETTINGS_CONTROL_TURBO, 0), 1);
    ZTEST_CHECK_EQ(input_turbo_frames(s.input), 3);
    row_of(&s, "input.button_symbols");
    ZTEST_CHECK_EQ(input_turbo_frames(s.input), 2);
    for (const char *key : {"input.swap_confirm", "input.launcher_swap_confirm", "input.background_gamepad"}) {
        const SettingsRow opt = row_of(&s, key);
        ZTEST_CHECK(settings_row_enabled(&s, opt));
        ZTEST_CHECK_STR(settings_row_value(&s, opt).c_str(), "Off");
        settings_row_step(&s, opt, 1);
        ZTEST_CHECK_STR(settings_row_value(&s, opt).c_str(), "On");
        settings_row_reset(&s, opt);
        ZTEST_CHECK_STR(settings_row_value(&s, opt).c_str(), "Off");
    }
    /* The keys of a control: how each acts, and one of them taken away. */
    int actions = 0;
    sources.control = zi_actions(&actions)[0].control;
    ZTEST_CHECK(actions > 0);
    ZiBinding key = {};
    ZTEST_CHECK_EQ(zi_source_parse("key:F3", &key), Z_OK);
    const size_t before_add = settings_rows_page(&s, sources).size();
    ZTEST_CHECK_EQ(input_bind(s.input, ZI_PROFILE_KEYBOARD, sources.control, key, false), Z_OK);
    ZTEST_CHECK_EQ(settings_rows_page(&s, sources).size(), before_add + 1);
    settings_row_step(&s, setting(sources, SETTINGS_CONTROL_MODE, 1), 1);
    ZTEST_CHECK_STR(settings_row_value(&s, setting(sources, SETTINGS_CONTROL_MODE, 1)).c_str(), "Toggle");
    settings_remove_source(&s, sources, 1);
    ZTEST_CHECK_EQ(settings_rows_page(&s, sources).size(), before_add);
    /* A gamepad has the sticks too, and the model of one follows any gamepad after its reset. */
    settings_row_step(&s, setting(more, SETTINGS_CONTROL_DEVICE, 0), 1);
    ZTEST_CHECK_STR(s.device.c_str(), ZI_PROFILE_GAMEPAD);
    int tuned = 0;
    for (const SettingsRow &row : settings_rows_page(&s, more))
        tuned += row.tuning >= 0;
    ZTEST_CHECK_EQ(tuned, INPUT_TUNING_COUNT);
    SettingsRow model;
    model.tuning = INPUT_DEAD_ZONE;
    model.device = "pad-1234-abcd";
    settings_row_step(&s, model, 1);
    ZTEST_CHECK(input_tuning_is_own(s.input, model.device, INPUT_DEAD_ZONE));
    settings_row_reset(&s, model);
    ZTEST_CHECK(!input_tuning_is_own(s.input, model.device, INPUT_DEAD_ZONE));

    /* ---- HDR forces ACES tone mapping by default and clears it when turned off, not vice versa ---- */
    const SettingsRow hdr = row_of(&s, "video.hdr");
    const SettingsRow tm = row_of(&s, "video.tone_mapping");
    ZTEST_CHECK_EQ(zcfg_get_int(display.hdr), ZR_HDR_OFF);
    ZTEST_CHECK_EQ(zcfg_get_int(display.tone_mapping), ZR_TONE_MAPPING_CLASSIC);
    /* Enabling tone mapping in SDR leaves HDR off. */
    settings_row_step(&s, tm, 1);
    ZTEST_CHECK_EQ(zcfg_get_int(display.tone_mapping), ZR_TONE_MAPPING_AGX);
    ZTEST_CHECK_EQ(zcfg_get_int(display.hdr), ZR_HDR_OFF);
    settings_row_step(&s, tm, -1);
    ZTEST_CHECK_EQ(zcfg_get_int(display.tone_mapping), ZR_TONE_MAPPING_CLASSIC);
    ZTEST_CHECK_EQ(zcfg_get_int(display.hdr), ZR_HDR_OFF);
    /* Turning HDR to On forces tone mapping on with ACES by default. */
    settings_row_step(&s, hdr, 1); /* auto */
    settings_row_step(&s, hdr, 1); /* on */
    ZTEST_CHECK_EQ(zcfg_get_int(display.hdr), ZR_HDR_ON);
    ZTEST_CHECK_EQ(zcfg_get_int(display.tone_mapping), ZR_TONE_MAPPING_ACES);
    /* While HDR is On, AgX is still allowed, Classic is disallowed, and reset returns ACES. */
    ZTEST_CHECK(settings_row_can_step(&s, tm, -1));
    settings_row_step(&s, tm, -1);
    ZTEST_CHECK_EQ(zcfg_get_int(display.tone_mapping), ZR_TONE_MAPPING_AGX);
    ZTEST_CHECK(!settings_row_can_step(&s, tm, -1));
    settings_row_reset(&s, tm);
    ZTEST_CHECK_EQ(zcfg_get_int(display.tone_mapping), ZR_TONE_MAPPING_ACES);
    /* Turning HDR off disables tone mapping. */
    settings_row_step(&s, hdr, -1); /* auto */
    settings_row_step(&s, hdr, -1); /* off */
    ZTEST_CHECK_EQ(zcfg_get_int(display.hdr), ZR_HDR_OFF);
    ZTEST_CHECK_EQ(zcfg_get_int(display.tone_mapping), ZR_TONE_MAPPING_CLASSIC);
    /* Resetting HDR from On also disables tone mapping. */
    settings_row_step(&s, hdr, 1);
    settings_row_step(&s, hdr, 1);
    ZTEST_CHECK_EQ(zcfg_get_int(display.tone_mapping), ZR_TONE_MAPPING_ACES);
    settings_row_reset(&s, hdr);
    ZTEST_CHECK_EQ(zcfg_get_int(display.hdr), ZR_HDR_OFF);
    ZTEST_CHECK_EQ(zcfg_get_int(display.tone_mapping), ZR_TONE_MAPPING_CLASSIC);

    /* ---- Clearing/unbinding any binding row (per-device or both) and restoring it ---- */
    {
        SettingsRow ff_row, action_row;
        for (const SettingsRow &row : settings_rows_list(&s, 3)) {
            if (row.kind == SETTINGS_ROW_BIND && row.program == "fast_forward")
                ff_row = row;
            else if (row.kind == SETTINGS_ROW_BIND && row.program.empty() && action_row.control < 0)
                action_row = row;
        }
        ZTEST_CHECK(ff_row.kind == SETTINGS_ROW_BIND && ff_row.program == "fast_forward");
        ZTEST_CHECK(settings_row_can_clear(&s, ff_row));
        /* Clear gamepad side only: keyboard remains bound, gamepad shows dash. */
        settings_row_clear(&s, ff_row, SETTINGS_CLEAR_GAMEPAD);
        ZTEST_CHECK(settings_row_binding(&s, ff_row, true) != "\xE2\x80\x94");
        ZTEST_CHECK_STR(settings_row_binding(&s, ff_row, false).c_str(), "\xE2\x80\x94");
        ZTEST_CHECK(settings_row_can_clear(&s, ff_row));
        /* Clear keyboard side too: both show dash and row can no longer be cleared. */
        settings_row_clear(&s, ff_row, SETTINGS_CLEAR_KEYBOARD);
        ZTEST_CHECK_STR(settings_row_binding(&s, ff_row, true).c_str(), "\xE2\x80\x94");
        ZTEST_CHECK_STR(settings_row_binding(&s, ff_row, false).c_str(), "\xE2\x80\x94");
        ZTEST_CHECK(!settings_row_can_clear(&s, ff_row));
        settings_row_reset(&s, ff_row);
        ZTEST_CHECK(settings_row_can_clear(&s, ff_row));
        /* Clear both sides of a game action at once. */
        ZTEST_CHECK(action_row.kind == SETTINGS_ROW_BIND && action_row.control >= 0);
        ZTEST_CHECK(settings_row_can_clear(&s, action_row));
        settings_row_clear(&s, action_row, SETTINGS_CLEAR_ALL);
        ZTEST_CHECK_STR(settings_row_binding(&s, action_row, true).c_str(), "\xE2\x80\x94");
        ZTEST_CHECK_STR(settings_row_binding(&s, action_row, false).c_str(), "\xE2\x80\x94");
        ZTEST_CHECK(!settings_row_can_clear(&s, action_row));
        settings_row_reset(&s, action_row);
        ZTEST_CHECK(settings_row_can_clear(&s, action_row));
    }

    /* ---- Achievements: dependent rows step cleanly once enabled, and account row is disabled in-game ---- */
    {
        const SettingsRow ach_enabled = row_of(&s, "achievements.enabled");
        const SettingsRow ach_popups = row_of(&s, "achievements.popups");
        const SettingsRow ach_pos = row_of(&s, "achievements.popup_position");
        const SettingsRow ach_sound = row_of(&s, "achievements.sound");
        ZTEST_CHECK(!settings_row_enabled(&s, ach_popups));
        ZTEST_CHECK(!settings_row_enabled(&s, ach_pos));
        ZTEST_CHECK(!settings_row_enabled(&s, ach_sound));
        settings_row_step(&s, ach_enabled, 1);
        ZTEST_CHECK(zcfg_get_bool(achievements.enabled));
        int ach_category = -1;
        for (int c = 0; settings_rows_category(c); c++)
            if (!std::strcmp(settings_rows_category(c), "achievements"))
                ach_category = c;
        ZTEST_CHECK(ach_category >= 0);
        int stepped_rows = 0;
        for (const SettingsRow &row : settings_rows_list(&s, ach_category)) {
            if (row.kind != SETTINGS_ROW_VALUE || !row.option || row.option == achievements.enabled)
                continue;
            ZTEST_CHECK(settings_row_enabled(&s, row));
            stepped_rows++;
            for (int direction : {-1, 1}) {
                int steps = 0;
                for (; steps < 100; steps++) {
                    const std::string value = settings_row_value(&s, row);
                    const bool lit = settings_row_can_step(&s, row, direction);
                    settings_row_step(&s, row, direction);
                    ZTEST_CHECK_EQ(lit, settings_row_value(&s, row) != value);
                    if (!lit)
                        break;
                }
                ZTEST_CHECK(steps < 100);
            }
            settings_row_reset(&s, row);
        }
        ZTEST_CHECK_EQ(stepped_rows, 7);
        settings_row_step(&s, ach_popups, -1);
        ZTEST_CHECK(!settings_row_enabled(&s, ach_pos));
        ZTEST_CHECK(!settings_row_enabled(&s, ach_sound));
        settings_row_reset(&s, ach_popups);
        ZTEST_CHECK(settings_row_enabled(&s, ach_pos));
        ZTEST_CHECK(settings_row_enabled(&s, ach_sound));
        settings_row_reset(&s, ach_enabled);
        ZTEST_CHECK(!zcfg_get_bool(achievements.enabled));
        /* In-game, the RetroAchievements account row is non-activatable and disabled. */
        s.in_game = true;
        bool found_account = false;
        for (const SettingsRow &row : settings_rows_list(&s, ach_category)) {
            if (row.name == "launcher.achievements.account") {
                found_account = true;
                ZTEST_CHECK(!settings_row_enabled(&s, row));
                ZTEST_CHECK_EQ(row.link, SETTINGS_LINK_NONE);
                ZTEST_CHECK(!settings_row_description(row).empty());
            }
        }
        ZTEST_CHECK(found_account);
        s.in_game = false;
    }

    /* ---- Every real option row carries its help text beside the list ---- */
    int options = 0, described = 0;
    for (int c = 0; settings_rows_category(c); c++) {
        for (const SettingsRow &row : settings_rows_list(&s, c)) {
            if (row.option && zcfg_description_key(row.option)) {
                options++;
                described += !settings_row_description(row).empty();
            }
        }
    }
    ZTEST_CHECK(options > 0);
    ZTEST_CHECK_EQ(described, options);

    input_stop(s.input);
    zcfg_registry_destroy(r);
    ZTEST_END();
}
