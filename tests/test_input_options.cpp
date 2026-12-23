/* The program's input options: registration with descriptions, defaults, the settings file round
 * trip with model profiles, changes that reach the input module at once, the remapping
 * operations, capture with cancel and time-out, conflicts, pad assignment and command line
 * overrides. Devices are synthetic events. */
#include "strings/english.h"
#include "display.h"
#include "input_options.h"
#include "program_controls.h"
#include "zohar/zcfg.h"
#include "zohar/zi.h"
#include "zohar/zlog.h"
#include "ztest.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#define CHECK_TEXT(a, b) ZTEST_CHECK_STR(std::string(a).c_str(), std::string(b).c_str())

namespace {

enum { KEY_Z = 29, KEY_X = 27, KEY_SPACE = 44, KEY_ESCAPE = 41, KEY_Q = 20, KEY_C = 6 };
const int kCross = 14, kCircle = 13, kSquare = 15;
const char kModel[] = "pad-054c-0ce6";

std::string read_file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}

void event(int type, int a = 0, int b = 0, int c = 0) {
    ZpEvent e = {};
    e.type = type;
    e.a = a;
    e.b = b;
    e.c = c;
    zi_handle_event(&e);
}

void pad_added(int device, const char *model) {
    ZpEvent e = {};
    e.type = ZP_EVENT_GAMEPAD_ADDED;
    e.a = device;
    std::snprintf(e.text, sizeof(e.text), "%s", model);
    zi_handle_event(&e);
}

ZiPadState latch(int port) {
    zi_frame_advance();
    ZiPadState s;
    zi_pad_poll(port, &s);
    return s;
}

ZiBinding source(int kind, int code) {
    ZiBinding b = {};
    b.source = static_cast<uint8_t>(kind);
    b.code = static_cast<uint16_t>(code);
    return b;
}

int count_of(InputRuntime *rt, const std::string &id, int control) {
    int n = 0;
    for (const ZiBinding &b : input_bindings(rt, id))
        n += b.control == control;
    return n;
}

} // namespace

int main(int argc, char **argv) {
    std::string path = std::string(argc > 1 ? argv[1] : ".") + "/test_input_options.toml";
    std::remove(path.c_str());
    int log = zlog_channel("test");

    /* ---- Registration and defaults ---- */
    zi_init();
    ZcfgRegistry *r = zcfg_registry_create();
    InputOptions o;
    input_register_options(r, path.c_str(), &o, {{"x1", "Game one"}, {"x2", "Game two"}});
    ZTEST_CHECK_EQ(o.schemes.size(), 1u);
    ZTEST_CHECK_EQ(o.schemes[0]->profiles.size(), 2u);
    ZTEST_CHECK(zcfg_find(r, "input.keyboard.pad") && zcfg_find(r, "input.pad1.gamepad") &&
                zcfg_find(r, "input.pad2.gamepad"));
    lang_english_register();
    for (const char *key : {"input.profiles.default.keyboard.bindings", "input.profiles.default.gamepad.bindings",
                            "input.profiles.default.gamepad.dead_zone", "input.profiles.default.gamepad.threshold",
                            "input.profiles.default.gamepad.sensitivity", "input.profiles.default.gamepad.swap_sticks",
                            "input.profiles.default.name", "input.profiles.default.turbo_frames", "input.active_profile",
                            "input.game.x1.profile", "input.program.overlay", "input.keyboard.pad", "input.pad1.gamepad",
                            "input.button_symbols", "input.swap_confirm", "input.launcher_swap_confirm",
                            "input.background_gamepad"}) {
        ZcfgOption *option = zcfg_find(r, key);
        ZTEST_CHECK(option && zcfg_description(option) && zcfg_description_key(option));
    }
    ZTEST_CHECK(contains(zcfg_get_string(o.schemes[0]->profiles[1]->bindings), "cross=pad:south"));
    ZTEST_CHECK_EQ(zcfg_get_int(o.schemes[0]->profiles[1]->tuning[INPUT_THRESHOLD]), 50);
    InputRuntime *rt = input_start(&o, log, "x1");
    input_set_save_path(rt, path);
    ZTEST_CHECK_EQ(input_profile_ids(rt).size(), 2u);
    ZTEST_CHECK(input_conflicts(rt, ZI_PROFILE_KEYBOARD).empty());
    ZTEST_CHECK(input_conflicts(rt, ZI_PROFILE_GAMEPAD).empty());
    event(ZP_EVENT_KEY_DOWN, KEY_Z);
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
    event(ZP_EVENT_KEY_UP, KEY_Z);

    /* ---- Operations take effect at the next latch and are saved ---- */
    ZTEST_CHECK_EQ(input_bind(rt, ZI_PROFILE_KEYBOARD, kCross, source(ZI_SOURCE_KEY, KEY_SPACE), false), Z_OK);
    ZTEST_CHECK_EQ(input_last_save(rt), Z_OK);
    ZTEST_CHECK_EQ(count_of(rt, ZI_PROFILE_KEYBOARD, kCross), 2);
    event(ZP_EVENT_KEY_DOWN, KEY_SPACE);
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
    event(ZP_EVENT_KEY_UP, KEY_SPACE);
    ZTEST_CHECK(contains(read_file(path), "cross=key:Z key:Space"));
    /* The same source twice is one binding. */
    input_bind(rt, ZI_PROFILE_KEYBOARD, kCross, source(ZI_SOURCE_KEY, KEY_SPACE), false);
    ZTEST_CHECK_EQ(count_of(rt, ZI_PROFILE_KEYBOARD, kCross), 2);
    /* A wrong kind of source is refused. */
    ZTEST_CHECK_EQ(input_bind(rt, ZI_PROFILE_KEYBOARD, kCross, source(ZI_SOURCE_PAD_BUTTON, 0), false),
                   Z_ERROR_INVALID_ARGUMENT);
    /* Replace, unbind one, clear. */
    ZTEST_CHECK_EQ(input_bind(rt, ZI_PROFILE_KEYBOARD, kCircle, source(ZI_SOURCE_MOUSE_BUTTON, 3), true), Z_OK);
    ZTEST_CHECK_EQ(count_of(rt, ZI_PROFILE_KEYBOARD, kCircle), 1);
    event(ZP_EVENT_KEY_DOWN, KEY_X);
    ZTEST_CHECK_EQ(latch(0).buttons, 0); /* X no longer presses circle */
    event(ZP_EVENT_KEY_UP, KEY_X);
    ZTEST_CHECK_EQ(input_unbind(rt, ZI_PROFILE_KEYBOARD, kCross, 0), Z_OK); /* key:Z */
    ZTEST_CHECK_EQ(input_bindings(rt, ZI_PROFILE_KEYBOARD)[0].code, KEY_SPACE);
    ZTEST_CHECK_EQ(input_unbind(rt, ZI_PROFILE_KEYBOARD, kCross, 5), Z_ERROR_NOT_FOUND);
    ZTEST_CHECK_EQ(input_clear(rt, ZI_PROFILE_KEYBOARD, kSquare), Z_OK);
    ZTEST_CHECK_EQ(count_of(rt, ZI_PROFILE_KEYBOARD, kSquare), 0);
    ZTEST_CHECK(!contains(zcfg_get_string(o.schemes[0]->profiles[0]->bindings), "square="));

    /* ---- Conflicts are shown, not forbidden ---- */
    ZTEST_CHECK_EQ(input_bind(rt, ZI_PROFILE_KEYBOARD, kSquare, source(ZI_SOURCE_KEY, KEY_SPACE), false), Z_OK);
    std::vector<InputConflict> conflicts = input_conflicts(rt, ZI_PROFILE_KEYBOARD);
    ZTEST_CHECK_EQ(conflicts.size(), 1u);
    ZTEST_CHECK(conflicts[0].source.code == KEY_SPACE && conflicts[0].controls.size() == 2);
    ZiBinding space = source(ZI_SOURCE_KEY, KEY_SPACE);
    space.control = kSquare;
    std::vector<int> others = input_conflicts_of(rt, ZI_PROFILE_KEYBOARD, space);
    ZTEST_CHECK(others.size() == 1 && others[0] == kCross);
    event(ZP_EVENT_KEY_DOWN, KEY_SPACE);
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS | ZI_SQUARE);
    event(ZP_EVENT_KEY_UP, KEY_SPACE);

    /* ---- Capture: bound on the press, cancelled by Escape, or ended by the time limit ---- */
    ZTEST_CHECK_EQ(input_capture_begin(rt, ZI_PROFILE_KEYBOARD, kCircle, true, 1000), Z_OK);
    std::string id;
    int control = -1;
    uint64_t left = 0;
    ZTEST_CHECK(input_capturing(rt, &id, &control, 2000, &left));
    ZTEST_CHECK(id == ZI_PROFILE_KEYBOARD && control == kCircle && left == kInputCaptureNs - 1000);
    ZTEST_CHECK_EQ(input_capture_update(rt, 3000), ZI_CAPTURE_WAITING);
    event(ZP_EVENT_KEY_DOWN, KEY_Q);
    ZTEST_CHECK_EQ(input_capture_update(rt, 4000), ZI_CAPTURE_DONE);
    ZTEST_CHECK(!input_capturing(rt, nullptr, nullptr, 0, nullptr));
    /* Q already drives L1: the capture asks before it binds, and keeping both binds it. */
    InputPending pending;
    ZTEST_CHECK(input_pending(rt, &pending));
    ZTEST_CHECK(!pending.program && pending.control == kCircle && pending.others.size() == 1 && pending.others[0].control == 10);
    ZTEST_CHECK_EQ(count_of(rt, ZI_PROFILE_KEYBOARD, kCircle), 1); /* not bound yet: still the mouse button */
    ZTEST_CHECK_EQ(input_resolve(rt, INPUT_KEEP_BOTH), Z_OK);
    ZTEST_CHECK(!input_pending(rt, nullptr));
    ZTEST_CHECK_EQ(input_capture_update(rt, 5000), ZI_CAPTURE_IDLE);
    ZTEST_CHECK(latch(0).buttons & ZI_CIRCLE); /* held Q now presses circle at once */
    event(ZP_EVENT_KEY_UP, KEY_Q);
    ZTEST_CHECK(contains(read_file(path), "circle=key:Q"));
    std::string before = zcfg_get_string(o.schemes[0]->profiles[0]->bindings);
    input_capture_begin(rt, ZI_PROFILE_KEYBOARD, kCircle, true, 0);
    event(ZP_EVENT_KEY_DOWN, KEY_ESCAPE);
    ZTEST_CHECK_EQ(input_capture_update(rt, 10), ZI_CAPTURE_CANCELLED);
    event(ZP_EVENT_KEY_UP, KEY_ESCAPE);
    input_capture_begin(rt, ZI_PROFILE_KEYBOARD, kCircle, true, 0);
    input_capture_cancel(rt);
    ZTEST_CHECK_EQ(input_capture_update(rt, 10), ZI_CAPTURE_CANCELLED);
    input_capture_begin(rt, ZI_PROFILE_KEYBOARD, kCircle, true, 0);
    ZTEST_CHECK_EQ(input_capture_update(rt, kInputCaptureNs - 1), ZI_CAPTURE_WAITING);
    ZTEST_CHECK_EQ(input_capture_update(rt, kInputCaptureNs), ZI_CAPTURE_TIMED_OUT);
    CHECK_TEXT(std::string(zcfg_get_string(o.schemes[0]->profiles[0]->bindings)), before);

    /* A capture of either kind of device: a key takes the place of the control's keys alone. */
    const int pad_sources = count_of(rt, ZI_PROFILE_GAMEPAD, kCircle);
    ZTEST_CHECK_EQ(input_capture_begin_either(rt, kCircle, "", 0), Z_OK);
    event(ZP_EVENT_KEY_DOWN, KEY_Z); /* free since cross lost it */
    ZTEST_CHECK_EQ(input_capture_update(rt, 10), ZI_CAPTURE_DONE);
    event(ZP_EVENT_KEY_UP, KEY_Z);
    ZTEST_CHECK(!input_pending(rt, nullptr));
    ZTEST_CHECK(count_of(rt, ZI_PROFILE_KEYBOARD, kCircle) == 1 && count_of(rt, ZI_PROFILE_GAMEPAD, kCircle) == pad_sources);
    ZTEST_CHECK(contains(read_file(path), "circle=key:Z"));
    ZTEST_CHECK_EQ(zcfg_set_string(o.schemes[0]->profiles[0]->bindings, before.c_str()), Z_OK);

    /* ---- Gamepads: tuning, a model's own profile, hot plug ---- */
    pad_added(5, kModel);
    pad_added(6, "pad-045e-028e");
    ZTEST_CHECK_EQ(input_profile_ids(rt).size(), 4u); /* the connected models are listed */
    ZTEST_CHECK(!input_profile_is_own(rt, kModel));
    ZTEST_CHECK_EQ(input_set_threshold(rt, ZI_PROFILE_GAMEPAD, 20), Z_OK);
    event(ZP_EVENT_GAMEPAD_AXIS, 5, 4, 8000); /* the left trigger at 24% */
    ZTEST_CHECK(latch(0).buttons & ZI_L2);
    event(ZP_EVENT_GAMEPAD_AXIS, 5, 4, 0);
    ZTEST_CHECK_EQ(input_set_dead_zone(rt, ZI_PROFILE_KEYBOARD, 10), Z_ERROR_INVALID_ARGUMENT);
    ZTEST_CHECK_EQ(input_set_sensitivity(rt, ZI_PROFILE_GAMEPAD, 5), Z_ERROR_RANGE);
    /* A capture on the model's profile: the press of the other model's pad does not count. */
    ZTEST_CHECK_EQ(input_capture_begin(rt, kModel, kCross, true, 0), Z_OK);
    event(ZP_EVENT_GAMEPAD_BUTTON, 6, 3, 1);
    ZTEST_CHECK_EQ(input_capture_update(rt, 10), ZI_CAPTURE_WAITING);
    event(ZP_EVENT_GAMEPAD_BUTTON, 5, 3, 1); /* north */
    ZTEST_CHECK_EQ(input_capture_update(rt, 20), ZI_CAPTURE_DONE);
    ZTEST_CHECK(input_pending(rt, &pending)); /* north is triangle too */
    ZTEST_CHECK_EQ(input_resolve(rt, INPUT_KEEP_BOTH), Z_OK);
    ZTEST_CHECK(input_profile_is_own(rt, kModel));
    ZTEST_CHECK_EQ(input_profile_ids(rt).size(), 4u);
    ZTEST_CHECK_EQ(o.schemes[0]->profiles.size(), 3u);
    /* The model now has north on cross, and still on triangle, from the gamepad profile it started
     * from: a conflict, shown. The other pad keeps the gamepad profile (north is triangle). */
    ZiPadState s = latch(0);
    ZTEST_CHECK_EQ(s.buttons, ZI_CROSS | ZI_TRIANGLE);
    ZTEST_CHECK_EQ(input_conflicts(rt, kModel).size(), 1u);
    ZTEST_CHECK(input_conflicts(rt, ZI_PROFILE_GAMEPAD).empty());
    zi_pad_poll(1, &s);
    ZTEST_CHECK_EQ(s.buttons, ZI_TRIANGLE);
    event(ZP_EVENT_GAMEPAD_BUTTON, 5, 3, 0);
    event(ZP_EVENT_GAMEPAD_BUTTON, 6, 3, 0);
    /* The model takes what it does not set from the gamepad profile, at once. */
    ZTEST_CHECK_EQ(input_tuning(rt, kModel).threshold, 20);
    input_set_threshold(rt, ZI_PROFILE_GAMEPAD, 60);
    ZiTuning t;
    zi_profile_get(kModel, nullptr, 0, &t);
    ZTEST_CHECK_EQ(t.threshold, 60);
    input_set_sensitivity(rt, kModel, 150);
    zi_profile_get(kModel, nullptr, 0, &t);
    ZTEST_CHECK(t.threshold == 60 && t.stick_sensitivity == 150);
    /* Pad assignment: the second pad's model on pad 1. */
    ZTEST_CHECK_EQ(input_set_pad_gamepad(rt, 0, "pad-045e-028e"), Z_OK);
    ZiDeviceInfo pads[4];
    zi_gamepad_list(pads, 4);
    ZTEST_CHECK(pads[0].port == 1 && pads[1].port == 0);
    ZTEST_CHECK_EQ(input_set_pad_gamepad(rt, 0, "bad id!"), Z_ERROR_INVALID_ARGUMENT);
    ZTEST_CHECK_EQ(input_set_keyboard_pad(rt, 1), Z_OK);
    ZTEST_CHECK_EQ(zi_keyboard_port(), 1);
    ZTEST_CHECK_EQ(input_keyboard_pad(rt), 1);
    input_set_pad_gamepad(rt, 0, "auto");
    input_set_keyboard_pad(rt, 0);
    /* Hot plug: the model's pad goes and comes back, with its profile. */
    event(ZP_EVENT_GAMEPAD_REMOVED, 5);
    pad_added(9, kModel);
    event(ZP_EVENT_GAMEPAD_BUTTON, 9, 3, 1);
    ZTEST_CHECK(latch(0).buttons & ZI_CROSS);
    event(ZP_EVENT_GAMEPAD_BUTTON, 9, 3, 0);
    /* A model with no binding at all. */
    for (int c = 0; c < ZI_CONTROL_COUNT; c++)
        input_clear(rt, kModel, c);
    CHECK_TEXT(std::string(zcfg_get_string(o.schemes[0]->profiles[2]->bindings)), std::string(INPUT_NO_BINDINGS));
    ZTEST_CHECK(input_bindings(rt, kModel).empty());
    ZTEST_CHECK_EQ(zi_profile_get(kModel, nullptr, 0, nullptr), 0);
    input_bind(rt, kModel, kCross, source(ZI_SOURCE_PAD_BUTTON, 3), false);
    std::string saved = read_file(path);
    input_stop(rt);
    zcfg_registry_destroy(r);

    /* ---- The file: descriptions, only what differs, model profiles read back ---- */
    ZTEST_CHECK(contains(saved, "# Keys and mouse buttons for each control"));
    ZTEST_CHECK(contains(saved, "input.profiles.default.gamepad.threshold = 60"));
    ZTEST_CHECK(contains(saved, std::string("input.profiles.default.model.") + kModel + ".bindings = \"cross=pad:north\""));
    ZTEST_CHECK(contains(saved, std::string("input.profiles.default.model.") + kModel + ".sensitivity = 150"));
    ZTEST_CHECK(contains(saved, "# input.pad1.gamepad = \"auto\""));
    zi_init();
    r = zcfg_registry_create();
    InputOptions o2;
    input_register_options(r, path.c_str(), &o2, {{"x1", "Game one"}, {"x2", "Game two"}});
    ZTEST_CHECK_EQ(o2.schemes[0]->profiles.size(), 3u); /* the model's profile from the file */
    ZTEST_CHECK_EQ(zcfg_load(r, path.c_str()), Z_OK);
    rt = input_start(&o2, log, "x1");
    ZTEST_CHECK(input_profile_is_own(rt, kModel));
    zi_profile_get(kModel, nullptr, 0, &t);
    ZTEST_CHECK(t.threshold == 60 && t.stick_sensitivity == 150);
    ZTEST_CHECK_EQ(input_conflicts(rt, ZI_PROFILE_KEYBOARD).size(), 2u); /* Space twice, and Q on circle and L1 */
    pad_added(1, kModel); /* loaded at start, applied when the pad connects */
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 1);
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 0);

    /* ---- Command line overrides reach the module and are taken back before the file ---- */
    DisplayOverrides overridden;
    ZTEST_CHECK_EQ(display_apply_overrides(
                       r, {"input.profiles.default.keyboard.bindings=cross=key:X", "input.keyboard.pad=none"}, &overridden, log),
                   0);
    ZTEST_CHECK_EQ(zi_keyboard_port(), -1);
    input_set_keyboard_pad(rt, 0); /* nothing is saved: no path for this runtime */
    event(ZP_EVENT_KEY_DOWN, KEY_X);
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
    event(ZP_EVENT_KEY_UP, KEY_X);
    display_restore_overrides(&overridden);
    ZTEST_CHECK_EQ(zi_keyboard_port(), 0);

    /* ---- The button symbols: auto by default, forced from the command line and the screen at once ---- */
    ZTEST_CHECK_EQ(input_button_symbols(rt), INPUT_SYMBOLS_AUTO);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    ZTEST_CHECK_EQ(display_apply_overrides(r, {"input.button_symbols=xbox"}, &overridden, log), 0);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);
    display_restore_overrides(&overridden);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    ZTEST_CHECK_EQ(input_set_button_symbols(rt, INPUT_SYMBOLS_XBOX), Z_OK);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);
    ZTEST_CHECK_EQ(input_set_button_symbols(rt, INPUT_SYMBOLS_COUNT), Z_ERROR_INVALID_ARGUMENT);
    ZTEST_CHECK_EQ(input_set_button_symbols(rt, INPUT_SYMBOLS_AUTO), Z_OK);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    ZTEST_CHECK(contains(zcfg_get_string(o2.schemes[0]->profiles[0]->bindings), "circle=key:Q"));

    /* ---- Confirm/Cancel swap (in-game & launcher) and background gamepad ---- */
    ZTEST_CHECK(!input_swap_confirm(rt));
    ZTEST_CHECK(!zi_swap_confirm());
    ZTEST_CHECK(!input_launcher_swap_confirm(rt));
    ZTEST_CHECK(!input_background_gamepad(rt));
    ZTEST_CHECK_EQ(input_set_launcher_swap_confirm(rt, true), Z_OK);
    ZTEST_CHECK(input_launcher_swap_confirm(rt));
    ZTEST_CHECK_EQ(input_set_launcher_swap_confirm(rt, false), Z_OK);
    ZTEST_CHECK(!input_launcher_swap_confirm(rt));
    ZTEST_CHECK_EQ(input_set_background_gamepad(rt, true), Z_OK);
    ZTEST_CHECK(input_background_gamepad(rt));
    ZTEST_CHECK_EQ(input_set_background_gamepad(rt, false), Z_OK);
    ZTEST_CHECK(!input_background_gamepad(rt));
    /* In-game swap: swaps Cross and Circle for keyboard, gamepad, and model profiles without altering saved bindings. */
    const std::string kb_before_swap = zcfg_get_string(o2.schemes[0]->profiles[0]->bindings);
    ZTEST_CHECK_EQ(input_set_swap_confirm(rt, true), Z_OK);
    ZTEST_CHECK(input_swap_confirm(rt));
    ZTEST_CHECK(zi_swap_confirm());
    CHECK_TEXT(std::string(zcfg_get_string(o2.schemes[0]->profiles[0]->bindings)), kb_before_swap);
    /* Model profile (device 1, kModel) has cross=pad:north: with swap_confirm on, north presses circle. */
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 1);
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CIRCLE);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 0);
    /* Keyboard has key:Space on cross and key:Q on circle: with swap_confirm on, Q presses cross. */
    event(ZP_EVENT_KEY_DOWN, KEY_Q);
    ZTEST_CHECK(latch(0).buttons & ZI_CROSS);
    event(ZP_EVENT_KEY_UP, KEY_Q);
    /* Command-line override restores cleanly too. */
    ZTEST_CHECK_EQ(input_set_swap_confirm(rt, false), Z_OK);
    ZTEST_CHECK(!input_swap_confirm(rt));
    ZTEST_CHECK(!zi_swap_confirm());
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 1);
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 0);
    ZTEST_CHECK_EQ(display_apply_overrides(r, {"input.swap_confirm=true"}, &overridden, log), 0);
    ZTEST_CHECK(zi_swap_confirm());
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 1);
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CIRCLE);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 0);
    display_restore_overrides(&overridden);
    ZTEST_CHECK(!zi_swap_confirm());
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 1);
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 0);

    /* ---- Reset: the built-in profiles, a model back to the gamepad profile ---- */
    ZTEST_CHECK_EQ(input_reset_profile(rt, ZI_PROFILE_KEYBOARD), Z_OK);
    ZTEST_CHECK(zcfg_is_default(o2.schemes[0]->profiles[0]->bindings));
    ZTEST_CHECK(input_conflicts(rt, ZI_PROFILE_KEYBOARD).empty());
    ZTEST_CHECK_EQ(input_reset_profile(rt, kModel), Z_OK);
    ZTEST_CHECK(!input_profile_is_own(rt, kModel));
    ZTEST_CHECK_EQ(zi_profile_get(kModel, nullptr, 0, nullptr), Z_ERROR_NOT_FOUND);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 1);
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_TRIANGLE);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 3, 0);
    input_reset_profile(rt, ZI_PROFILE_GAMEPAD);
    ZTEST_CHECK_EQ(input_tuning(rt, ZI_PROFILE_GAMEPAD).threshold, 50);
    /* With default keyboard and generic gamepad profiles, swap_confirm swaps south/east and Z/X. */
    ZTEST_CHECK_EQ(input_set_swap_confirm(rt, true), Z_OK);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 0, 1); /* south -> circle */
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CIRCLE);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 0, 0);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 1, 1); /* east -> cross */
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
    event(ZP_EVENT_GAMEPAD_BUTTON, 1, 1, 0);
    event(ZP_EVENT_KEY_DOWN, KEY_Z); /* Z -> circle */
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CIRCLE);
    event(ZP_EVENT_KEY_UP, KEY_Z);
    event(ZP_EVENT_KEY_DOWN, KEY_X); /* X -> cross */
    ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
    event(ZP_EVENT_KEY_UP, KEY_X);
    ZTEST_CHECK_EQ(input_set_swap_confirm(rt, false), Z_OK);
    CHECK_TEXT(input_source_label(source(ZI_SOURCE_KEY, KEY_SPACE)), std::string("Key Space"));
    CHECK_TEXT(input_source_label(source(ZI_SOURCE_PAD_AXIS_MINUS, 1)), std::string("Pad left stick up"));
    CHECK_TEXT(input_source_label(source(ZI_SOURCE_MOUSE_WHEEL, ZI_WHEEL_DOWN)), std::string("Mouse wheel down"));
    ZTEST_CHECK(input_profile_options(&o2, "not a key") == nullptr);

    /* ---- Profiles: make, copy, rename, delete, choose per game, saved and read back ---- */
    {
        const std::string dir = argc > 1 ? argv[1] : ".";
        std::string file2 = dir + "/test_input_profiles.toml";
        std::remove(file2.c_str());
        zi_set_swap_confirm(true);
        ZTEST_CHECK(zi_swap_confirm());
        zi_init();
        ZTEST_CHECK(!zi_swap_confirm());
        ZcfgRegistry *r3 = zcfg_registry_create();
        InputOptions p;
        input_register_options(r3, file2.c_str(), &p, {{"x1", "Game one"}, {"x2", "Game two"}});
        InputRuntime *prt = input_start(&p, log, "x1");
        input_set_save_path(prt, file2);
        ZTEST_CHECK_EQ(input_scheme_ids(prt).size(), 1u);
        CHECK_TEXT(input_scheme_label(prt, INPUT_SCHEME_DEFAULT), "Default");
        CHECK_TEXT(input_scheme_active(prt), INPUT_SCHEME_DEFAULT);
        std::string one;
        ZTEST_CHECK_EQ(input_scheme_create(prt, "One hand", "", &one), Z_OK);
        CHECK_TEXT(one, "one-hand");
        ZTEST_CHECK_EQ(input_scheme_create(prt, "one HAND", "", nullptr), Z_ERROR_BUSY);
        ZTEST_CHECK_EQ(input_scheme_create(prt, "Default", "", nullptr), Z_ERROR_BUSY);
        ZTEST_CHECK_EQ(input_scheme_create(prt, "  ", "", nullptr), Z_ERROR_INVALID_ARGUMENT);
        ZTEST_CHECK_EQ(input_scheme_create(prt, std::string(60, 'a'), "", nullptr), Z_ERROR_INVALID_ARGUMENT);
        ZTEST_CHECK_EQ(input_scheme_ids(prt).size(), 2u);
        /* Editing a profile that is not in effect changes nothing the game reads. */
        ZTEST_CHECK_EQ(input_scheme_edit(prt, one), Z_OK);
        ZTEST_CHECK_EQ(input_bind(prt, ZI_PROFILE_KEYBOARD, kCross, source(ZI_SOURCE_KEY, KEY_Q), true), Z_OK);
        ZTEST_CHECK_EQ(input_set_tuning(prt, ZI_PROFILE_GAMEPAD, INPUT_SWAP_STICKS, 1), Z_OK);
        ZTEST_CHECK_EQ(input_set_turbo_frames(prt, 5), Z_OK);
        event(ZP_EVENT_KEY_DOWN, KEY_Z);
        ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
        event(ZP_EVENT_KEY_UP, KEY_Z);
        ZiTuning applied;
        zi_profile_get(ZI_PROFILE_GAMEPAD, nullptr, 0, &applied);
        ZTEST_CHECK(applied.swap_sticks == 0 && applied.turbo_frames == 2);
        /* Choosing it for the running game applies it at once: Z no longer presses cross, Q does. */
        ZTEST_CHECK_EQ(input_scheme_set_game(prt, "x1", one), Z_OK);
        CHECK_TEXT(input_scheme_active(prt), one);
        CHECK_TEXT(input_scheme_of_game(prt, "x2"), "");
        event(ZP_EVENT_KEY_DOWN, KEY_Z);
        ZTEST_CHECK_EQ(latch(0).buttons, 0);
        event(ZP_EVENT_KEY_UP, KEY_Z);
        event(ZP_EVENT_KEY_DOWN, KEY_Q);
        ZTEST_CHECK(latch(0).buttons & ZI_CROSS);
        event(ZP_EVENT_KEY_UP, KEY_Q);
        zi_profile_get(ZI_PROFILE_GAMEPAD, nullptr, 0, &applied);
        ZTEST_CHECK(applied.swap_sticks == 1 && applied.turbo_frames == 5);
        /* The next profile wraps round; with the running game it is the game's choice that moves. */
        CHECK_TEXT(input_scheme_next(prt), INPUT_SCHEME_DEFAULT);
        CHECK_TEXT(input_scheme_of_game(prt, "x1"), INPUT_SCHEME_DEFAULT);
        CHECK_TEXT(input_scheme_next(prt), one);
        /* A copy, a rename and a deletion. */
        std::string copy;
        ZTEST_CHECK_EQ(input_scheme_create(prt, "Copy", one, &copy), Z_OK);
        ZTEST_CHECK_EQ(input_scheme_edit(prt, copy), Z_OK);
        ZTEST_CHECK(zcfg_get_int(input_scheme_profile_options(&p, copy, ZI_PROFILE_GAMEPAD)->tuning[INPUT_SWAP_STICKS]) == 1);
        bool q_on_cross = false;
        for (const ZiBinding &b : input_bindings(prt, ZI_PROFILE_KEYBOARD))
            q_on_cross |= b.control == kCross && b.code == KEY_Q;
        ZTEST_CHECK(q_on_cross);
        ZTEST_CHECK_EQ(input_scheme_rename(prt, copy, "Spare"), Z_OK);
        ZTEST_CHECK_EQ(input_scheme_rename(prt, copy, "One hand"), Z_ERROR_BUSY);
        ZTEST_CHECK_EQ(input_scheme_rename(prt, INPUT_SCHEME_DEFAULT, "Mine"), Z_ERROR_INVALID_ARGUMENT);
        CHECK_TEXT(input_scheme_label(prt, copy), "Spare");
        ZTEST_CHECK_EQ(input_scheme_set_global(prt, copy), Z_OK);
        ZTEST_CHECK_EQ(input_scheme_delete(prt, copy), Z_OK);
        CHECK_TEXT(input_scheme_global(prt), INPUT_SCHEME_DEFAULT); /* whoever chose it goes back */
        CHECK_TEXT(input_scheme_edited(prt), input_scheme_active(prt));
        ZTEST_CHECK_EQ(input_scheme_ids(prt).size(), 2u);
        ZTEST_CHECK_EQ(input_scheme_delete(prt, INPUT_SCHEME_DEFAULT), Z_ERROR_INVALID_ARGUMENT);
        ZTEST_CHECK_EQ(input_scheme_delete(prt, "nothing"), Z_ERROR_NOT_FOUND);
        ZTEST_CHECK_EQ(input_scheme_set_game(prt, "x9", one), Z_ERROR_NOT_FOUND);
        ZTEST_CHECK_EQ(input_scheme_set_global(prt, "nothing"), Z_ERROR_NOT_FOUND);
        /* The name of a deleted profile is free again. */
        ZTEST_CHECK_EQ(input_scheme_create(prt, "Spare", "", &copy), Z_OK);
        ZTEST_CHECK_EQ(input_scheme_edit(prt, copy), Z_OK);
        ZTEST_CHECK(zcfg_get_int(input_scheme_profile_options(&p, copy, ZI_PROFILE_GAMEPAD)->tuning[INPUT_SWAP_STICKS]) == 0);
        ZTEST_CHECK_EQ(input_scheme_delete(prt, copy), Z_OK);
        std::string saved3 = read_file(file2);
        ZTEST_CHECK(contains(saved3, "input.profiles.one-hand.name = \"One hand\""));
        ZTEST_CHECK(contains(saved3, "input.game.x1.profile = \"one-hand\""));
        ZTEST_CHECK(contains(saved3, "input.profiles.one-hand.turbo_frames = 5"));
        ZTEST_CHECK(contains(saved3, "input.profiles.one-hand.gamepad.swap_sticks = 1"));
        ZTEST_CHECK(!contains(saved3, "spare"));
        ZTEST_CHECK(!contains(saved3, "input.profiles.copy"));
        ZTEST_CHECK(contains(saved3, "# input.profiles.default.name = \"\""));
        input_stop(prt);
        zcfg_registry_destroy(r3);
        /* Read back: the profile, its bindings and the game's choice come from the file. */
        zi_init();
        r3 = zcfg_registry_create();
        InputOptions p2;
        input_register_options(r3, file2.c_str(), &p2, {{"x1", "Game one"}, {"x2", "Game two"}});
        ZTEST_CHECK_EQ(zcfg_load(r3, file2.c_str()), Z_OK);
        prt = input_start(&p2, log, "x1");
        CHECK_TEXT(input_scheme_active(prt), one);
        CHECK_TEXT(input_scheme_label(prt, one), "One hand");
        zi_profile_get(ZI_PROFILE_GAMEPAD, nullptr, 0, &applied);
        ZTEST_CHECK(applied.swap_sticks == 1 && applied.turbo_frames == 5);
        event(ZP_EVENT_KEY_DOWN, KEY_Q);
        ZTEST_CHECK(latch(0).buttons & ZI_CROSS);
        event(ZP_EVENT_KEY_UP, KEY_Q);
        /* The other game has no choice of its own: the profile for all games, the default. */
        InputRuntime *other = input_start(&p2, log, "x2");
        CHECK_TEXT(input_scheme_active(other), INPUT_SCHEME_DEFAULT);
        input_stop(other);
        zi_init();
        input_stop(prt);
        prt = input_start(&p2, log, "x1");
        /* Deleting the profile in effect sends the game back, and restoring the default undoes edits to it. */
        ZTEST_CHECK_EQ(input_scheme_delete(prt, one), Z_OK);
        CHECK_TEXT(input_scheme_active(prt), INPUT_SCHEME_DEFAULT);
        CHECK_TEXT(input_scheme_of_game(prt, "x1"), "");
        zi_profile_get(ZI_PROFILE_GAMEPAD, nullptr, 0, &applied);
        ZTEST_CHECK(applied.swap_sticks == 0 && applied.turbo_frames == 2);
        ZTEST_CHECK_EQ(input_bind(prt, ZI_PROFILE_KEYBOARD, kCross, source(ZI_SOURCE_KEY, KEY_SPACE), true), Z_OK);
        ZTEST_CHECK(!zcfg_is_default(p2.schemes[0]->profiles[0]->bindings));
        ZTEST_CHECK_EQ(input_scheme_restore_default(prt), Z_OK);
        ZTEST_CHECK(zcfg_is_default(p2.schemes[0]->profiles[0]->bindings));
        event(ZP_EVENT_KEY_DOWN, KEY_Z);
        ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
        event(ZP_EVENT_KEY_UP, KEY_Z);
        /* Only the default exists: the next profile has nowhere to go. */
        CHECK_TEXT(input_scheme_next(prt), "");
        input_stop(prt);
        zcfg_registry_destroy(r3);
        std::remove(file2.c_str());
    }

    /* ---- Behaviours and one source at a time: modes, one control reset, tuning, the turbo speed ---- */
    {
        zi_init();
        ZcfgRegistry *r3 = zcfg_registry_create();
        InputOptions p;
        input_register_options(r3, nullptr, &p);
        InputRuntime *prt = input_start(&p, log);
        ZTEST_CHECK_EQ(input_set_mode(prt, ZI_PROFILE_KEYBOARD, kCross, 0, ZI_MODE_TOGGLE), Z_OK);
        ZTEST_CHECK_EQ(input_set_mode(prt, ZI_PROFILE_KEYBOARD, kCross, 3, ZI_MODE_TOGGLE), Z_ERROR_NOT_FOUND);
        ZTEST_CHECK_EQ(input_set_mode(prt, ZI_PROFILE_KEYBOARD, kCross, 0, 7), Z_ERROR_INVALID_ARGUMENT);
        ZTEST_CHECK(contains(zcfg_get_string(p.schemes[0]->profiles[0]->bindings), "cross=key:Z/toggle"));
        CHECK_TEXT(input_source_label(input_bindings(prt, ZI_PROFILE_KEYBOARD)[0]), "Key Z (toggle)");
        event(ZP_EVENT_KEY_DOWN, KEY_Z);
        ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS);
        event(ZP_EVENT_KEY_UP, KEY_Z);
        ZTEST_CHECK_EQ(latch(0).buttons, ZI_CROSS); /* hold-to-toggle: still on */
        event(ZP_EVENT_KEY_DOWN, KEY_Z);
        ZTEST_CHECK_EQ(latch(0).buttons, 0);
        event(ZP_EVENT_KEY_UP, KEY_Z);
        /* One control back to the program's layout. */
        ZTEST_CHECK_EQ(input_bind(prt, ZI_PROFILE_KEYBOARD, kCross, source(ZI_SOURCE_KEY, KEY_SPACE), true), Z_OK);
        ZTEST_CHECK_EQ(input_reset_control(prt, ZI_PROFILE_KEYBOARD, kCross), Z_OK);
        ZTEST_CHECK_EQ(count_of(prt, ZI_PROFILE_KEYBOARD, kCross), 1);
        ZTEST_CHECK(contains(zcfg_get_string(p.schemes[0]->profiles[0]->bindings), "cross=key:Z"));
        ZTEST_CHECK(!contains(zcfg_get_string(p.schemes[0]->profiles[0]->bindings), "Space"));
        ZTEST_CHECK(zcfg_is_default(p.schemes[0]->profiles[0]->bindings)); /* the same text again: nothing to save */
        /* A combination from a capture, then used. */
        input_capture_begin(prt, ZI_PROFILE_KEYBOARD, kCircle, true, 0, true);
        event(ZP_EVENT_KEY_DOWN, 225); /* left shift */
        event(ZP_EVENT_KEY_DOWN, KEY_SPACE);
        ZTEST_CHECK_EQ(input_capture_update(prt, 10), ZI_CAPTURE_DONE);
        ZTEST_CHECK(!input_pending(prt, nullptr)); /* space is nobody's */
        event(ZP_EVENT_KEY_UP, KEY_SPACE);
        event(ZP_EVENT_KEY_UP, 225);
        ZTEST_CHECK(contains(zcfg_get_string(p.schemes[0]->profiles[0]->bindings), "circle=key:LeftShift&key:Space"));
        CHECK_TEXT(input_source_label(input_bindings(prt, ZI_PROFILE_KEYBOARD)[1]), "Key LeftShift + Key Space");
        event(ZP_EVENT_KEY_DOWN, KEY_SPACE);
        ZTEST_CHECK_EQ(latch(0).buttons, 0);
        event(ZP_EVENT_KEY_DOWN, 225);
        ZTEST_CHECK_EQ(latch(0).buttons, ZI_CIRCLE);
        event(ZP_EVENT_KEY_UP, 225);
        event(ZP_EVENT_KEY_UP, KEY_SPACE);
        /* The stick behaviours and the turbo speed reach the module, and a model follows the gamepad profile's. */
        pad_added(3, kModel);
        ZTEST_CHECK_EQ(input_set_tuning(prt, ZI_PROFILE_GAMEPAD, INPUT_INVERT_LEFT_Y, 1), Z_OK);
        ZTEST_CHECK_EQ(input_set_tuning(prt, ZI_PROFILE_GAMEPAD, INPUT_ROUND_RIGHT, 1), Z_OK);
        ZTEST_CHECK_EQ(input_set_turbo_frames(prt, 4), Z_OK);
        ZTEST_CHECK_EQ(input_set_turbo_frames(prt, 0), Z_ERROR_RANGE);
        ZiTuning tt = input_tuning(prt, kModel);
        ZTEST_CHECK(tt.invert == ZI_INVERT_LEFT_Y && tt.round_sticks == ZI_ROUND_RIGHT && tt.turbo_frames == 4);
        ZTEST_CHECK(input_tuning_value(prt, kModel, INPUT_INVERT_LEFT_Y) == 1 && !input_tuning_is_own(prt, kModel, INPUT_INVERT_LEFT_Y));
        ZTEST_CHECK_EQ(input_set_tuning(prt, kModel, INPUT_INVERT_LEFT_Y, 0), Z_OK); /* the model says otherwise */
        ZTEST_CHECK(input_tuning_value(prt, kModel, INPUT_INVERT_LEFT_Y) == 0 && input_tuning_is_own(prt, kModel, INPUT_INVERT_LEFT_Y));
        ZTEST_CHECK_EQ(input_tuning(prt, kModel).invert, 0);
        ZTEST_CHECK_EQ(input_set_tuning(prt, ZI_PROFILE_KEYBOARD, INPUT_SWAP_STICKS, 1), Z_ERROR_INVALID_ARGUMENT);
        /* The names of the buttons follow the make of the gamepad. */
        CHECK_TEXT(input_source_label(source(ZI_SOURCE_PAD_BUTTON, 0), ZI_FAMILY_GENERIC), "Pad south button");
        CHECK_TEXT(input_source_label(source(ZI_SOURCE_PAD_BUTTON, 0), ZI_FAMILY_XBOX), "A button");
        CHECK_TEXT(input_source_label(source(ZI_SOURCE_PAD_BUTTON, 0), ZI_FAMILY_SHAPES), "Cross button");
        CHECK_TEXT(input_source_label(source(ZI_SOURCE_PAD_BUTTON, 0), ZI_FAMILY_NINTENDO), "B button");
        CHECK_TEXT(input_source_label(source(ZI_SOURCE_PAD_AXIS_PLUS, 4), ZI_FAMILY_SHAPES), "L2 trigger");
        CHECK_TEXT(input_source_label(source(ZI_SOURCE_PAD_BUTTON, 11), ZI_FAMILY_SHAPES), "Pad d-pad up");
        ZTEST_CHECK_EQ(input_profile_family(prt, ZI_PROFILE_KEYBOARD), ZI_FAMILY_GENERIC);
        ZTEST_CHECK_EQ(input_profile_family(prt, "pad-054c-0ce6"), ZI_FAMILY_SHAPES);
        input_stop(prt);
        zcfg_registry_destroy(r3);
    }

    /* ---- The program's own controls: bindings, conflicts, combinations and the events ---- */
    {
        zi_init();
        ZcfgRegistry *r3 = zcfg_registry_create();
        InputOptions p;
        input_register_options(r3, nullptr, &p);
        InputRuntime *prt = input_start(&p, log);
        CHECK_TEXT(program_sources_format(input_program_sources(prt, "overlay")), "key:F1 pad:leftshoulder&pad:back");
        CHECK_TEXT(program_sources_format(input_program_sources(prt, "settings")),
                   "key:Escape pad:guide pad:rightshoulder&pad:start");
        ZTEST_CHECK(input_program_sources(prt, "next_profile").empty());
        ZTEST_CHECK_EQ(input_program_bind(prt, "nothing", source(ZI_SOURCE_KEY, 1), false), Z_ERROR_NOT_FOUND);
        /* A capture for a program control takes any device, and a source that the game uses asks first. */
        ZTEST_CHECK_EQ(input_capture_begin_program(prt, "next_profile", false, 0), Z_OK);
        event(ZP_EVENT_KEY_DOWN, KEY_Z);
        ZTEST_CHECK_EQ(input_capture_update(prt, 5), ZI_CAPTURE_DONE);
        InputPending pending;
        ZTEST_CHECK(input_pending(prt, &pending));
        ZTEST_CHECK(pending.program && pending.id == "next_profile" && pending.others.size() == 1 &&
                    !pending.others[0].program && pending.others[0].control == kCross);
        ZTEST_CHECK_EQ(input_resolve(prt, INPUT_CANCEL), Z_OK);
        ZTEST_CHECK(input_program_sources(prt, "next_profile").empty());
        event(ZP_EVENT_KEY_UP, KEY_Z);
        /* A source that another program control has: swapped, the other takes what this one had. */
        ZTEST_CHECK_EQ(input_capture_begin_program(prt, "overlay", true, 0), Z_OK);
        event(ZP_EVENT_KEY_DOWN, 68); /* F11 */
        ZTEST_CHECK_EQ(input_capture_update(prt, 5), ZI_CAPTURE_DONE);
        ZTEST_CHECK(input_pending(prt, &pending) && pending.others.size() == 1 && pending.others[0].program &&
                    pending.others[0].id == "window_mode");
        ZTEST_CHECK_EQ(input_resolve(prt, INPUT_SWAP), Z_OK);
        event(ZP_EVENT_KEY_UP, 68);
        CHECK_TEXT(program_sources_format(input_program_sources(prt, "overlay")), "key:F11");
        CHECK_TEXT(program_sources_format(input_program_sources(prt, "window_mode")),
                   "key:F1 pad:leftshoulder&pad:back");
        ZTEST_CHECK_EQ(input_program_reset_all(prt), Z_OK);
        CHECK_TEXT(program_sources_format(input_program_sources(prt, "overlay")), "key:F1 pad:leftshoulder&pad:back");
        /* A game control that takes a program control's key: asked, and swapped with the program control. */
        ZTEST_CHECK_EQ(input_capture_begin(prt, ZI_PROFILE_KEYBOARD, kSquare, true, 0), Z_OK);
        event(ZP_EVENT_KEY_DOWN, 58); /* F1 */
        ZTEST_CHECK_EQ(input_capture_update(prt, 5), ZI_CAPTURE_DONE);
        ZTEST_CHECK(input_pending(prt, &pending) && !pending.program && pending.others.size() == 1 && pending.others[0].program &&
                    pending.others[0].id == "overlay");
        ZTEST_CHECK_EQ(input_resolve(prt, INPUT_SWAP), Z_OK);
        event(ZP_EVENT_KEY_UP, 58);
        ZTEST_CHECK(input_program_sources(prt, "overlay").size() == 2 && input_program_sources(prt, "overlay")[1].code == KEY_C);
        ZTEST_CHECK_EQ(count_of(prt, ZI_PROFILE_KEYBOARD, kSquare), 1);
        ZTEST_CHECK_EQ(input_resolve(prt, INPUT_SWAP), Z_ERROR_NOT_FOUND); /* nothing waits */
        input_program_reset_all(prt);
        input_reset_profile(prt, ZI_PROFILE_KEYBOARD);
        /* The runtime: a key with its handler, a combination over a single key, a button held, the yield. */
        ProgramControls *pc = program_controls_create(p.program);
        struct Counts {
            int overlay = 0, pause = 0, pause_up = 0, settings = 0;
            bool yield = false;
        } n;
        program_controls_on(pc, "overlay", [](void *u, bool down) { static_cast<Counts *>(u)->overlay += down; return true; }, &n);
        program_controls_on(pc, "pause", [](void *u, bool down) { (down ? static_cast<Counts *>(u)->pause : static_cast<Counts *>(u)->pause_up)++; return true; }, &n);
        program_controls_on(pc, "settings", [](void *u, bool down) { static_cast<Counts *>(u)->settings += down; return true; }, &n);
        program_controls_set_yield(pc, [](void *u, int, const ZiBinding &) { return static_cast<Counts *>(u)->yield; }, &n);
        auto key = [&](int code, bool down, bool repeat = false, bool used = false) {
            ZpEvent e = {};
            e.type = down ? ZP_EVENT_KEY_DOWN : ZP_EVENT_KEY_UP;
            e.a = code;
            e.b = repeat;
            return program_controls_event(pc, &e, used);
        };
        ZTEST_CHECK(key(58, true)); /* F1 */
        ZTEST_CHECK(!key(58, true, true)); /* a repeat does nothing */
        key(58, false);
        ZTEST_CHECK(key(58, true));
        key(58, false);
        ZTEST_CHECK_EQ(n.overlay, 2);
        ZTEST_CHECK(!key(KEY_Z, true)); /* a key of the game is not the program's */
        key(KEY_Z, false);
        ZTEST_CHECK(key(62, true)); /* F5: pause, held then let go */
        ZTEST_CHECK_EQ(n.pause, 1);
        ZTEST_CHECK_EQ(n.pause_up, 0);
        key(62, false);
        ZTEST_CHECK_EQ(n.pause_up, 1);
        /* A combination wins over the single key it contains. */
        input_program_bind(prt, "overlay", [] { ZiBinding b = {}; b.source = ZI_SOURCE_KEY; b.code = 62; b.source2 = ZI_SOURCE_KEY; b.code2 = 225; return b; }(), false);
        n = Counts();
        key(225, true);
        ZTEST_CHECK(key(62, true));
        ZTEST_CHECK(n.overlay == 1 && n.pause == 0);
        key(62, false);
        key(225, false);
        key(62, true);
        ZTEST_CHECK(n.overlay == 1 && n.pause == 1); /* alone, F5 is the pause again */
        key(62, false);
        /* While the overlay has the key, only a control that says so acts. */
        ZTEST_CHECK(key(58, true, false, true)); /* overlay: always */
        key(58, false, false, true);
        input_program_bind(prt, "next_profile", source(ZI_SOURCE_KEY, 17), false);
        int next = 0;
        program_controls_on(pc, "next_profile", [](void *u, bool down) { *static_cast<int *>(u) += down; return true; }, &next);
        ZTEST_CHECK(!key(17, true, false, true));
        key(17, false, false, true);
        ZTEST_CHECK(key(17, true));
        key(17, false);
        ZTEST_CHECK_EQ(next, 1);
        /* A gamepad button of a control that yields to the game does not act while the game uses it. */
        ZpEvent added = {};
        added.type = ZP_EVENT_GAMEPAD_ADDED;
        added.a = 7;
        program_controls_event(pc, &added, false);
        ZpEvent button = {};
        button.type = ZP_EVENT_GAMEPAD_BUTTON;
        button.a = 7;
        button.b = 5; /* guide */
        button.c = 1;
        n = Counts();
        n.yield = true;
        ZTEST_CHECK(!program_controls_event(pc, &button, false));
        button.c = 0;
        program_controls_event(pc, &button, false);
        n.yield = false;
        button.c = 1;
        ZTEST_CHECK(program_controls_event(pc, &button, false));
        ZTEST_CHECK_EQ(n.settings, 1);
        button.c = 0;
        program_controls_event(pc, &button, false);
        /* Right shoulder and start, also while the game uses both: in that order and alone, so that the game gets no
         * start from it and keeps its own longer combinations. */
        auto pad_button = [&](const char *name, bool down) {
            ZiBinding b = {};
            zi_source_parse(name, &b);
            button.b = b.code;
            button.c = down;
            return program_controls_event(pc, &button, false);
        };
        n = Counts();
        n.yield = true;
        ZTEST_CHECK(!pad_button("pad:rightshoulder", true));
        ZTEST_CHECK(pad_button("pad:start", true));
        ZTEST_CHECK_EQ(n.settings, 1);
        pad_button("pad:start", false);
        pad_button("pad:rightshoulder", false);
        ZTEST_CHECK(!pad_button("pad:start", true));
        ZTEST_CHECK(!pad_button("pad:rightshoulder", true));
        pad_button("pad:start", false);
        ZTEST_CHECK(!pad_button("pad:leftshoulder", true));
        ZTEST_CHECK(!pad_button("pad:back", true));
        ZTEST_CHECK(!pad_button("pad:start", true));
        ZTEST_CHECK_EQ(n.settings, 1);
        for (const char *name : {"pad:start", "pad:back", "pad:leftshoulder", "pad:rightshoulder"})
            pad_button(name, false);
        /* Left shoulder and back opens the F1 overlay in that order and alone, without colliding with soft reset. */
        ZTEST_CHECK_EQ(n.overlay, 0);
        ZTEST_CHECK(!pad_button("pad:leftshoulder", true));
        ZTEST_CHECK(pad_button("pad:back", true));
        ZTEST_CHECK_EQ(n.overlay, 1);
        pad_button("pad:back", false);
        pad_button("pad:leftshoulder", false);
        ZTEST_CHECK(!pad_button("pad:back", true));
        ZTEST_CHECK(!pad_button("pad:leftshoulder", true));
        ZTEST_CHECK_EQ(n.overlay, 1);
        pad_button("pad:leftshoulder", false);
        pad_button("pad:back", false);
        ZTEST_CHECK(program_controls_trigger(pc, "overlay", true));
        ZTEST_CHECK(!program_controls_trigger(pc, "faster", true)); /* no handler */
        input_stop(prt);
        zcfg_registry_destroy(r3);
    }

    /* ---- The older settings file: one set of device profiles moves into the default profile, once ---- */
    {
        const std::string dir = argc > 1 ? argv[1] : ".";
        std::string file2 = dir + "/test_input_legacy.toml";
        {
            std::ofstream out(file2);
            out << "input.profile.keyboard.bindings = \"cross=key:X\"\n"
                   "input.profile.gamepad.threshold = 70\n"
                   "input.profile.pad-054c-0ce6.bindings = \"cross=pad:north\"\n"
                   "input.profile.pad-054c-0ce6.sensitivity = 150\n"
                   "input.keyboard.pad = \"pad2\"\n";
        }
        zi_init();
        ZcfgRegistry *r3 = zcfg_registry_create();
        InputOptions p;
        input_register_options(r3, file2.c_str(), &p, {{"x1", "Game one"}});
        ZTEST_CHECK_EQ(zcfg_load(r3, file2.c_str()), Z_OK);
        InputRuntime *prt = input_start(&p, log, "x1");
        ZTEST_CHECK(input_migrated(prt));
        input_set_save_path(prt, file2);
        ZTEST_CHECK(contains(zcfg_get_string(p.schemes[0]->profiles[0]->bindings), "cross=key:X"));
        ZTEST_CHECK_EQ(zcfg_get_int(p.schemes[0]->profiles[1]->tuning[INPUT_THRESHOLD]), 70);
        ZTEST_CHECK(input_profile_is_own(prt, "pad-054c-0ce6"));
        ZTEST_CHECK_EQ(input_tuning(prt, "pad-054c-0ce6").stick_sensitivity, 150);
        ZTEST_CHECK_EQ(zi_keyboard_port(), 1);
        event(ZP_EVENT_KEY_DOWN, KEY_X);
        ZTEST_CHECK_EQ(latch(1).buttons, ZI_CROSS);
        event(ZP_EVENT_KEY_UP, KEY_X);
        input_set_keyboard_pad(prt, 0); /* a save: the old keys are gone from the file */
        std::string saved4 = read_file(file2);
        ZTEST_CHECK(!contains(saved4, "input.profile.keyboard") && !contains(saved4, "input.profile.gamepad"));
        ZTEST_CHECK(contains(saved4, "input.profiles.default.keyboard.bindings = \"cross=key:X\""));
        ZTEST_CHECK(contains(saved4, "input.profiles.default.gamepad.threshold = 70"));
        ZTEST_CHECK(contains(saved4, "input.profiles.default.model.pad-054c-0ce6.sensitivity = 150"));
        input_stop(prt);
        zcfg_registry_destroy(r3);
        /* A second start reads the new form and moves nothing. */
        zi_init();
        r3 = zcfg_registry_create();
        InputOptions p2;
        input_register_options(r3, file2.c_str(), &p2, {{"x1", "Game one"}});
        zcfg_load(r3, file2.c_str());
        prt = input_start(&p2, log, "x1");
        ZTEST_CHECK(!input_migrated(prt));
        ZTEST_CHECK(contains(zcfg_get_string(p2.schemes[0]->profiles[0]->bindings), "cross=key:X"));
        ZTEST_CHECK(p2.legacy.empty());
        input_stop(prt);
        zcfg_registry_destroy(r3);
        std::remove(file2.c_str());
    }

    /* ---- Clearing a program control per-device or completely persists across restarts ---- */
    {
        std::string clear_path = std::string(argc > 1 ? argv[1] : ".") + "/test_input_clear.toml";
        std::remove(clear_path.c_str());
        zi_init();
        ZcfgRegistry *rc = zcfg_registry_create();
        InputOptions oc;
        input_register_options(rc, clear_path.c_str(), &oc, {{"x1", "Game one"}});
        InputRuntime *rtc = input_start(&oc, log, "x1");
        input_set_save_path(rtc, clear_path);
        ZTEST_CHECK_EQ(input_program_clear_device(rtc, "fast_forward", false), Z_OK);
        {
            const std::vector<ZiBinding> kept = input_program_sources(rtc, "fast_forward");
            ZTEST_CHECK_EQ(kept.size(), 1u);
            ZTEST_CHECK_EQ(kept[0].source, ZI_SOURCE_KEY);
        }
        input_stop(rtc);
        zcfg_registry_destroy(rc);

        /* Reload: only keyboard source remains, gamepad sources stay unbound. */
        zi_init();
        rc = zcfg_registry_create();
        InputOptions oc2;
        input_register_options(rc, clear_path.c_str(), &oc2, {{"x1", "Game one"}});
        ZTEST_CHECK_EQ(zcfg_load(rc, clear_path.c_str()), Z_OK);
        rtc = input_start(&oc2, log, "x1");
        input_set_save_path(rtc, clear_path);
        {
            const std::vector<ZiBinding> kept = input_program_sources(rtc, "fast_forward");
            ZTEST_CHECK_EQ(kept.size(), 1u);
            ZTEST_CHECK_EQ(kept[0].source, ZI_SOURCE_KEY);
        }
        /* Clear all sources and verify empty binding persists across reload. */
        ZTEST_CHECK_EQ(input_program_clear(rtc, "fast_forward"), Z_OK);
        ZTEST_CHECK(input_program_sources(rtc, "fast_forward").empty());
        input_stop(rtc);
        zcfg_registry_destroy(rc);

        zi_init();
        rc = zcfg_registry_create();
        InputOptions oc3;
        input_register_options(rc, clear_path.c_str(), &oc3, {{"x1", "Game one"}});
        ZTEST_CHECK_EQ(zcfg_load(rc, clear_path.c_str()), Z_OK);
        rtc = input_start(&oc3, log, "x1");
        ZTEST_CHECK(input_program_sources(rtc, "fast_forward").empty());
        input_stop(rtc);
        zcfg_registry_destroy(rc);
        std::remove(clear_path.c_str());
    }

    /* ---- A replay replaces the devices whatever the bindings ---- */
    std::string recording = std::string(argc > 1 ? argv[1] : ".") + "/test_input_options.zrec";
    zi_init();
    ZTEST_CHECK_EQ(zi_record_start(recording.c_str(), "x1", 29970, ""), Z_OK);
    event(ZP_EVENT_KEY_DOWN, KEY_Z);
    zi_frame_advance();
    event(ZP_EVENT_KEY_UP, KEY_Z);
    zi_frame_advance();
    zi_record_stop();
    ZiBinding odd = {kCircle, ZI_SOURCE_KEY, KEY_Z, 0, 0, 0, 0, 0};
    zi_profile_set(ZI_PROFILE_KEYBOARD, &odd, 1, nullptr);
    zi_keyboard_set_port(1);
    ZTEST_CHECK_EQ(zi_replay_start(recording.c_str()), Z_OK);
    event(ZP_EVENT_KEY_DOWN, KEY_Z);
    s = latch(0);
    ZTEST_CHECK(s.connected && s.buttons == ZI_CROSS);
    s = latch(0);
    ZTEST_CHECK(s.connected && s.buttons == 0);
    std::remove(recording.c_str());

    input_stop(rt);
    zcfg_registry_destroy(r);
    std::remove(path.c_str());
    zi_shutdown();
    ZTEST_END();
}
