/* The speed of the game that the player asks for: how the layers combine, the fast-forward
 * control's sources fed with synthetic events, and the session's layer driving the frame clock. */
#include "speed_control.h"

#include "program_controls.h"

#include "zohar/za.h"
#include "zohar/za_dev.h"
#include "zohar/zcfg.h"
#include "zohar/zp.h"
#include "zohar/zrt.h"

#include <cmath>
#include <cstdio>
#include "zohar/zstr.h"
#include "ztest.h"

#include <cstdio>
#include <cstring>

namespace {

bool g_battle = false;
bool in_battle() {
    return g_battle;
}
bool g_cutscene = false;
bool in_cutscene() {
    return g_cutscene;
}

ZpEvent key(int type, int scancode, int repeat = 0) {
    ZpEvent e = {};
    e.type = type;
    e.a = scancode;
    e.b = repeat;
    return e;
}
ZpEvent pad_button(int button, int down) {
    ZpEvent e = {};
    e.type = ZP_EVENT_GAMEPAD_BUTTON;
    e.a = 0;
    e.b = button;
    e.c = down;
    return e;
}
ZpEvent pad_axis(int axis, int value) {
    ZpEvent e = {};
    e.type = ZP_EVENT_GAMEPAD_AXIS;
    e.a = 0;
    e.b = axis;
    e.c = value;
    return e;
}
const int kTab = 43;          /* the scancode of Tab */
const int kTouchpad = 20;     /* the platform library's number of the touchpad button */
const int kRightTrigger = 5;  /* axis index for righttrigger */

void test_resolve() {
    SpeedLayers l;
    SpeedSource by = SPEED_SOURCE_DEBUG;
    ZTEST_CHECK_EQ(speed_resolve(l, &by), 100);
    ZTEST_CHECK_EQ(by, SPEED_SOURCE_NONE);
    l.fast_forward = true;
    l.fast_forward_percent = 200;
    ZTEST_CHECK_EQ(speed_resolve(l, &by), 200);
    ZTEST_CHECK_EQ(by, SPEED_SOURCE_FAST_FORWARD);
    /* The battle speed applies only in a battle, and the faster of the two counts. */
    l = SpeedLayers();
    l.battle_percent = 300;
    ZTEST_CHECK_EQ(speed_resolve(l, &by), 100);
    l.in_battle = true;
    ZTEST_CHECK_EQ(speed_resolve(l, &by), 300);
    ZTEST_CHECK_EQ(by, SPEED_SOURCE_BATTLE);
    l.fast_forward = true;
    l.fast_forward_percent = 200;
    ZTEST_CHECK_EQ(speed_resolve(l, &by), 300);
    ZTEST_CHECK_EQ(by, SPEED_SOURCE_BATTLE);
    l.fast_forward_percent = 400;
    ZTEST_CHECK_EQ(speed_resolve(l, &by), 400);
    ZTEST_CHECK_EQ(by, SPEED_SOURCE_FAST_FORWARD);
    l.fast_forward_percent = 300;
    speed_resolve(l, &by);
    ZTEST_CHECK_EQ(by, SPEED_SOURCE_FAST_FORWARD); /* the same speed: the key the player uses */
    /* The panel's speed wins while it is set, whatever the player asks, even a slower one. */
    l.debug_percent = 50;
    ZTEST_CHECK_EQ(speed_resolve(l, &by), 50);
    ZTEST_CHECK_EQ(by, SPEED_SOURCE_DEBUG);
    l.debug_percent = 100;
    ZTEST_CHECK_EQ(speed_resolve(l, nullptr), 300);
    ZTEST_CHECK_EQ(speed_factor_percent(0), 150);
    ZTEST_CHECK_EQ(speed_factor_percent(3), 400);
    ZTEST_CHECK_EQ(speed_battle_percent(0), 0);
    ZTEST_CHECK_EQ(speed_battle_percent(2), 200);
}

/* The fast forward is a program control: its handler is the speed module's. */
ProgramControls *g_controls = nullptr;
bool fast_forward_handler(void *, bool down) {
    speed_fast_forward_control(down);
    return down;
}
/* A press or release of a source, as the platform sends it. Returns whether a press was used. */
bool send(const ZpEvent &e, bool overlay_used = false) {
    return program_controls_event(g_controls, &e, overlay_used);
}
void press_tab() { send(key(ZP_EVENT_KEY_DOWN, kTab)); }
void release_tab() { send(key(ZP_EVENT_KEY_UP, kTab)); }

void test_options_and_layer() {
    zstr_add("speed.indicator.fast", "Fast forward x{1}");
    zstr_add("speed.indicator.battle", "Battle speed x{1}");
    ZcfgRegistry *r = zcfg_registry_create();
    SpeedOptions o;
    speed_register_options(r, &o);
    /* The control's own sources: the table gives them their defaults. */
    std::vector<ZcfgOption *> program;
    int count = 0;
    const ProgramControlDef *defs = program_control_defs(&count);
    for (int i = 0; i < count; i++)
        program.push_back(zcfg_register_string(r, (std::string("input.program.") + defs[i].name).c_str(), defs[i].defaults, nullptr));
    ZcfgOption *sources = program[static_cast<size_t>(program_control_index("fast_forward"))];
    ZTEST_CHECK_STR(zcfg_get_string(sources), "key:Tab pad:misc1 pad:touchpad");
    g_controls = program_controls_create(program);
    program_controls_on(g_controls, "fast_forward", fast_forward_handler, nullptr);
    /* What the player gets before choosing anything. */
    ZTEST_CHECK_EQ(speed_factor_percent(zcfg_get_int(o.factor)), 200);
    ZTEST_CHECK_EQ(zcfg_get_int(o.mode), SPEED_MODE_HOLD);
    ZTEST_CHECK(zcfg_get_bool(o.indicator));
    ZTEST_CHECK_EQ(speed_battle_percent(zcfg_get_int(o.battle)), 0);
    ZTEST_CHECK_EQ(zcfg_set_from_text(o.factor, "3"), Z_OK);
    ZTEST_CHECK_EQ(speed_factor_percent(zcfg_get_int(o.factor)), 300);
    zcfg_reset(o.factor);

    zrt_clock_set_mode(ZRT_CLOCK_TIMER);
    zrt_clock_set_speed(ZRT_SPEED_NORMAL);
    ZGameModule game = {};
    game.in_battle = in_battle;
    game.in_cutscene = in_cutscene;
    SpeedStart start;
    start.options = o;
    start.game = &game;
    start.player_layers = true;
    speed_start(start);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100); /* nothing used: the normal speed */
    ZTEST_CHECK(speed_indicator_text().empty());

    /* Hold the key: double speed, and the normal speed again when it is let go. */
    press_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    ZTEST_CHECK_EQ(speed_source(), SPEED_SOURCE_FAST_FORWARD);
    ZTEST_CHECK_STR(speed_indicator_text().c_str(), "Fast forward x2");
    zcfg_set_bool(o.indicator, false);
    ZTEST_CHECK(speed_indicator_text().empty());
    zcfg_set_bool(o.indicator, true);
    release_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);

    /* The gamepad's touchpad button and a press that the overlay took (no fast forward) and a lost focus. */
    send(pad_button(kTouchpad, 1));
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    send(pad_button(kTouchpad, 0));
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    send(key(ZP_EVENT_KEY_DOWN, kTab), true);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    send(key(ZP_EVENT_KEY_UP, kTab));
    press_tab();
    ZpEvent lost = {};
    lost.type = ZP_EVENT_FOCUS_LOST;
    send(lost);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);

    /* A movie (audio clock mode) scales with fast-forward and shows the indicator. */
    press_tab();
    zrt_clock_set_mode(ZRT_CLOCK_AUDIO);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    ZTEST_CHECK(za_dev_speed_scale() == 2.0);
    ZTEST_CHECK_STR(speed_indicator_text().c_str(), "Fast forward x2");
    release_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    ZTEST_CHECK(speed_indicator_text().empty());
    zrt_clock_set_mode(ZRT_CLOCK_TIMER);
    speed_control_turn();

    /* Toggle mode: a press turns it on, the next one off, the release does nothing. */
    zcfg_set_from_text(o.mode, "toggle");
    speed_control_turn();
    press_tab();
    release_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    press_tab();
    release_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    zcfg_reset(o.mode);
    speed_control_turn();

    /* Switching hold -> toggle while holding fast-forward clears held state so releasing the key
     * in toggle mode never leaves fast-forward permanently stuck on. */
    press_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    zcfg_set_from_text(o.mode, "toggle");
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    release_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    zcfg_reset(o.mode);
    speed_control_turn();

    /* Trigger-bound fast-forward: focus loss zeroes gamepad axes so it releases cleanly, and an
     * overlay-suppressed press does not latch down[] so holding the trigger right after the menu
     * closes engages cleanly. */
    zcfg_set_string(sources, "key:Tab pad:misc1 pad:touchpad axis:righttrigger+");
    send(pad_axis(kRightTrigger, 32767));
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    send(lost);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    /* Suppressed by menu/overlay, then next axis event after menu closes engages immediately. */
    send(pad_axis(kRightTrigger, 32767), true);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    send(pad_axis(kRightTrigger, 32760), false);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    send(pad_axis(kRightTrigger, 0), false);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    /* With background gamepad events enabled, focus loss clears keyboard/mouse state but keeps
     * held gamepad controls active. */
    zp_gamepad_set_background_events(true);
    press_tab();
    send(pad_axis(kRightTrigger, 32767));
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    send(lost);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    send(pad_axis(kRightTrigger, 0));
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    zp_gamepad_set_background_events(false);
    zcfg_reset(sources);

    /* The battle speed applies while the game says a battle runs, and only then. */
    zcfg_set_from_text(o.battle, "3");
    g_battle = false;
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    g_battle = true;
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 300);
    ZTEST_CHECK_EQ(speed_source(), SPEED_SOURCE_BATTLE);
    ZTEST_CHECK_STR(speed_indicator_text().c_str(), "Battle speed x3");
    /* The key in the battle: the faster of the two. */
    speed_fast_forward_command(1);
    ZTEST_CHECK_EQ(zrt_clock_speed(), 300);
    zcfg_set_from_text(o.battle, "1.5");
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    speed_fast_forward_command(0);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 150);
    g_battle = false;
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);

    /* The panel's layer wins and gives the speed back to the others. */
    speed_fast_forward_command(1);
    speed_set_debug(400);
    ZTEST_CHECK_EQ(zrt_clock_speed(), 400);
    ZTEST_CHECK_EQ(speed_source(), SPEED_SOURCE_DEBUG);
    ZTEST_CHECK(speed_debug_set());
    speed_set_debug(ZRT_SPEED_NORMAL);
    ZTEST_CHECK(!speed_debug_set());
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200); /* the fast forward is still on */
    speed_fast_forward_command(-1);
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);

    /* Default speed.audio=cutscenes: audio scales only during in-game cutscenes and pre-rendered
     * movies, keeping normal 1.0x speed in field exploration, menus, and battles (including battle
     * speed). */
    ZTEST_CHECK_EQ(zcfg_get_int(o.audio), SPEED_AUDIO_CUTSCENES);
    g_cutscene = false;
    g_battle = false;
    press_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    g_cutscene = true;
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 2.0);
    zcfg_set_from_text(o.factor, "4");
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 400);
    ZTEST_CHECK(za_dev_speed_scale() == 4.0);
    /* Pre-rendered movie (audio clock mode) scales audio speed with fast-forward even outside in_cutscene. */
    zrt_clock_set_mode(ZRT_CLOCK_AUDIO);
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 4.0);
    g_cutscene = false;
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 4.0);
    ZTEST_CHECK_STR(speed_indicator_text().c_str(), "Fast forward x4");
    /* Returning to timer clock outside a cutscene restores 1.0x audio even while FFW is still held. */
    zrt_clock_set_mode(ZRT_CLOCK_TIMER);
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    /* Leaving a cutscene or releasing fast-forward restores normal audio speed. */
    g_cutscene = true;
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 4.0);
    g_cutscene = false;
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    release_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    /* Battle speed keeps audio at 1.0x under default cutscenes mode. */
    zcfg_set_from_text(o.battle, "3");
    g_battle = true;
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 300);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    g_battle = false;
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);

    /* speed.audio=fast_forward: scales audio during cutscenes, movies, and fast-forward (including
     * field and battle FFW), while keeping automatic battle speed at 1.0x. */
    zcfg_set_from_text(o.audio, "fast_forward");
    g_cutscene = false;
    g_battle = false;
    press_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 400);
    ZTEST_CHECK(za_dev_speed_scale() == 4.0);
    release_tab();
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    g_battle = true;
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 300);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    press_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 400);
    ZTEST_CHECK(za_dev_speed_scale() == 4.0);
    release_tab();
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 300);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    g_battle = false;
    speed_control_turn();

    /* speed.audio=always: scales audio across ALL game states (field, battle speed, menus,
     * cutscenes, and movies) and restores 1.0 when ended or switched back to cutscenes. */
    zcfg_set_from_text(o.audio, "always");
    g_battle = true;
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 300);
    ZTEST_CHECK(za_dev_speed_scale() == 3.0);
    zcfg_set_from_text(o.audio, "cutscenes");
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    zcfg_set_from_text(o.audio, "always");
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 3.0);
    g_battle = false;
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    zcfg_reset(o.battle);
    /* Slow-motion scales audio across all states under always, and only cutscenes/movies under cutscenes. */
    speed_set_debug(50);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 50);
    ZTEST_CHECK(za_dev_speed_scale() == 0.5);
    zcfg_set_from_text(o.audio, "cutscenes");
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    g_cutscene = true;
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 0.5);
    g_cutscene = false;
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    zrt_clock_set_mode(ZRT_CLOCK_AUDIO);
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 0.5);
    speed_set_debug(0);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    zrt_clock_set_mode(ZRT_CLOCK_TIMER);
    /* speed_stop resets audio speed even if stopped mid-fast-forward outside cutscenes. */
    zcfg_set_from_text(o.audio, "always");
    press_tab();
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 4.0);
    speed_stop();
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    release_tab();
    zcfg_reset(o.audio);
    zcfg_reset(o.factor);

    /* Without the player's layers (a deterministic run, a recording) nothing of it acts. */
    start.player_layers = false;
    speed_start(start);
    g_battle = true;
    press_tab();
    speed_fast_forward_command(1);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    speed_set_debug(50);
    ZTEST_CHECK_EQ(zrt_clock_speed(), 50); /* the panel is not the player's */
    speed_stop();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 100);
    zcfg_registry_destroy(r);
}

void test_closed_loop_audio_sync() {
    /* Exercise the real-time closed-loop audio governor with an actual SDL dummy audio stream. */
    za_dev_set_silent(true);
    ZaBank *bank = za_bank_create(65536, 4);
    ZTEST_CHECK(bank != nullptr);
    ZaDevice *dev = za_dev_open(bank);
    ZTEST_CHECK(dev != nullptr);
    if (!dev) {
        za_bank_destroy(bank);
        return;
    }

    /* Wait briefly until the SDL dummy audio thread starts pulling frames. */
    const uint64_t wait_limit = zp_time_ns() + 500000000ull;
    while (za_dev_rendered_ns() == 0 && zp_time_ns() < wait_limit)
        zp_sleep_until_ns(zp_time_ns() + 2000000ull);
    ZTEST_CHECK(za_dev_rendered_ns() > 0);

    ZcfgRegistry *r = zcfg_registry_create();
    SpeedOptions o = {};
    speed_register_options(r, &o);
    zcfg_set_from_text(o.factor, "4");
    zrt_clock_set_mode(ZRT_CLOCK_TIMER);
    zrt_clock_set_field_period_ns(16683333ull);
    zrt_clock_set_speed(ZRT_SPEED_NORMAL);
    ZGameModule game = {};
    game.in_battle = in_battle;
    game.in_cutscene = in_cutscene;
    SpeedStart start;
    start.options = o;
    start.game = &game;
    start.player_layers = true;
    speed_start(start);

    /* Case 1: Request 4x during an in-game cutscene while the game thread is GPU-bound at ~2x
     * (~16.68 ms per 30 fps logic frame). Without closed-loop control, audio would race ~1.2 s
     * ahead over 0.6 s of wall time. With closed-loop control, audio throttles to ~2x and stays
     * closely locked to logic time. */
    g_cutscene = true;
    g_battle = false;
    speed_fast_forward_command(1);
    speed_control_turn();
    ZTEST_CHECK_EQ(zrt_clock_speed(), 400);
    const uint64_t logic_start = zrt_clock_logic_ns();
    const uint64_t audio_start = za_dev_rendered_ns();
    for (int i = 0; i < 36; i++) {
        const uint64_t t0 = zp_time_ns();
        zrt_clock_wait_frame(2, nullptr);
        speed_control_turn();
        /* Simulate GPU/CPU stall forcing each logic frame to take ~16.68 ms (2x instead of 4x). */
        zp_sleep_until_ns(t0 + 16683333ull);
    }
    const uint64_t logic_delta = zrt_clock_logic_ns() - logic_start;
    const uint64_t audio_delta = za_dev_rendered_ns() - audio_start;
    const double drift_ms =
        (static_cast<double>(logic_delta) - static_cast<double>(audio_delta)) / 1e6;
    const double throttled_scale = za_dev_speed_scale();
    std::printf("closed-loop throttled 4x->2x: logic=%.1f ms, audio=%.1f ms, drift=%.1f ms, scale=%.2f\n",
                static_cast<double>(logic_delta) / 1e6, static_cast<double>(audio_delta) / 1e6, drift_ms,
                throttled_scale);
    ZTEST_CHECK(throttled_scale > 1.4 && throttled_scale < 2.6);
    ZTEST_CHECK(std::fabs(drift_ms) < 150.0);

    /* Case 2: Releasing fast-forward mid-cutscene restores normal speed and converges cleanly
     * without extreme pitch warping (always staying within [0.85, 1.15]). */
    speed_fast_forward_command(0);
    double min_conv_scale = za_dev_speed_scale();
    double max_conv_scale = za_dev_speed_scale();
    for (int i = 0; i < 30; i++) {
        zrt_clock_wait_frame(2, nullptr);
        speed_control_turn();
        const double s = za_dev_speed_scale();
        if (s < min_conv_scale)
            min_conv_scale = s;
        if (s > max_conv_scale)
            max_conv_scale = s;
    }
    const double final_drift_ms = (static_cast<double>(zrt_clock_logic_ns() - logic_start) -
                                   static_cast<double>(za_dev_rendered_ns() - audio_start)) /
                                  1e6;
    std::printf("after releasing fast-forward: drift=%.1f ms, scale=%.2f (range %.2f..%.2f)\n", final_drift_ms,
                za_dev_speed_scale(), min_conv_scale, max_conv_scale);
    ZTEST_CHECK(min_conv_scale >= 0.85 && max_conv_scale <= 1.15);
    ZTEST_CHECK(std::fabs(final_drift_ms) < 80.0);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);

    /* Case 3: Repeated normal <-> FFW toggling mid-cutscene (60 FPS half-frame cadence) keeps
     * a single continuous anchor and avoids cumulative A/V desync or severe rate warping. */
    zcfg_set_from_text(o.factor, "3");
    speed_stop();
    zrt_clock_restart();
    speed_start(start);
    g_cutscene = true;
    speed_control_turn();
    zrt_clock_wait_frame(2, nullptr);
    const uint64_t toggle_logic_start = zrt_clock_logic_ns();
    const uint64_t toggle_audio_start = za_dev_rendered_ns();
    for (int cycle = 0; cycle < 4; cycle++) {
        speed_fast_forward_command(1);
        speed_control_turn();
        for (int f = 0; f < 12; f++) {
            zrt_clock_wait_span(2, 1, 2, (f & 1) == 0, nullptr);
            speed_control_turn();
            ZTEST_CHECK(za_dev_speed_scale() >= 0.5);
        }
        speed_fast_forward_command(0);
        speed_control_turn();
        for (int f = 0; f < 10; f++) {
            zrt_clock_wait_span(2, 1, 2, (f & 1) == 0, nullptr);
            speed_control_turn();
        }
    }
    /* Settle briefly at 1x so residual convergence completes. */
    for (int f = 0; f < 30; f++) {
        zrt_clock_wait_span(2, 1, 2, (f & 1) == 0, nullptr);
        speed_control_turn();
    }
    const double toggle_drift_ms = (static_cast<double>(zrt_clock_logic_ns() - toggle_logic_start) -
                                    static_cast<double>(za_dev_rendered_ns() - toggle_audio_start)) /
                                   1e6;
    std::printf("after 4x 60fps FFW toggles: drift=%.1f ms, scale=%.2f\n", toggle_drift_ms, za_dev_speed_scale());
    ZTEST_CHECK(std::fabs(toggle_drift_ms) < 55.0);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);

    /* Case 4: 240 FPS (1/8 spans) with slow GPU frames (~11 ms > 4.2 ms budget), FFW 2x toggling,
     * and back-to-back cutscenes (in_cutscene staying true across a synchronous 350 ms load stall
     * and subsequent normal-speed playback with slow frames). Audio must stay synced without
     * warping at 1x speed. */
    zcfg_set_from_text(o.factor, "2");
    speed_stop();
    zrt_clock_restart();
    speed_start(start);
    g_cutscene = true;
    speed_control_turn();
    zrt_clock_wait_frame(2, nullptr);
    /* Short 2x FFW burst at 240 FPS followed by returning to 1x. */
    speed_fast_forward_command(1);
    speed_control_turn();
    for (int lf = 0; lf < 6; lf++) {
        for (int sf = 0; sf < 8; sf++) {
            zrt_clock_wait_span(2, 1, 8, sf == 0, nullptr);
            speed_control_turn();
        }
    }
    speed_fast_forward_command(0);
    speed_control_turn();
    /* Settle at 1x for ~0.5 s while slow 11 ms frames occur (3 rendered frames per 33.4 ms logic
     * frame, matching 240 FPS + frame.slow in ev1190/ev1200). */
    const uint64_t slow240_logic_start = zrt_clock_logic_ns();
    const uint64_t slow240_audio_start = za_dev_rendered_ns();
    for (int lf = 0; lf < 15; lf++) {
        for (int sf = 0; sf < 3; sf++) {
            zp_sleep_until_ns(zp_time_ns() + 11100000ull);
            zrt_clock_wait_span(2, 1, 8, sf == 0, nullptr);
            speed_control_turn();
            ZTEST_CHECK(za_dev_speed_scale() >= 0.85 && za_dev_speed_scale() <= 1.15);
        }
    }
    const double slow240_drift_ms = (static_cast<double>(zrt_clock_logic_ns() - slow240_logic_start) -
                                     static_cast<double>(za_dev_rendered_ns() - slow240_audio_start)) /
                                    1e6;
    std::printf("240fps slow frames at 1x after FFW: drift=%.1f ms, scale=%.2f\n", slow240_drift_ms,
                za_dev_speed_scale());
    ZTEST_CHECK(std::fabs(slow240_drift_ms) < 80.0);
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);

    /* Simulate a back-to-back cutscene transition (in_cutscene stays true!) with a 350 ms
     * synchronous load stall while audio keeps running, followed by normal-speed playback with
     * slow frames (like ev1200 -> ev1210): audio speed must remain strictly 1.0 throughout. */
    zp_sleep_until_ns(zp_time_ns() + 350000000ull);
    zrt_clock_wait_span(2, 1, 8, true, nullptr);
    speed_control_turn();
    ZTEST_CHECK(za_dev_speed_scale() == 1.0);
    for (int lf = 0; lf < 10; lf++) {
        for (int sf = 0; sf < 3; sf++) {
            zp_sleep_until_ns(zp_time_ns() + 11100000ull);
            zrt_clock_wait_span(2, 1, 8, sf == 0, nullptr);
            speed_control_turn();
            ZTEST_CHECK(za_dev_speed_scale() == 1.0);
        }
    }

    /* Case 5: FMV (ZRT_CLOCK_AUDIO) at 4x fast-forward with 240 FPS (1/4 field spans) on a
     * 60 Hz FIFO-limited display (16.7 ms present every ~16.7 ms, intermediate frames skipped).
     * Audio speed must stay steady near 4.0x (no 4x -> 0.5x stuttering) and video logic must stay
     * tightly synced with audio. */
    {
        struct AudioOrigin {
            uint64_t base = 0;
        } origin;
        origin.base = za_dev_rendered_ns();
        auto audio_src = [](void *u) -> uint64_t {
            const uint64_t now = za_dev_rendered_ns();
            const uint64_t base = static_cast<AudioOrigin *>(u)->base;
            return now > base ? now - base : 0;
        };
        zcfg_set_from_text(o.factor, "4");
        g_cutscene = false;
        zrt_clock_set_audio_source(audio_src, &origin);
        zrt_clock_set_mode(ZRT_CLOCK_AUDIO);
        zrt_clock_wait_span(1, 250000, 1000000, true, nullptr);
        speed_control_turn();

        speed_fast_forward_command(1);
        speed_control_turn();
        const uint64_t fmv_logic_start = zrt_clock_logic_ns();
        const uint64_t fmv_audio_start = za_dev_rendered_ns();
        uint64_t last_present_wall = zp_time_ns();
        uint32_t late_budget = 0;
        double min_fmv_scale = 4.0;
        uint64_t fmv_ticks = 0;
        const uint64_t fmv_wall_end = last_present_wall + 600000000ull;
        while (zp_time_ns() < fmv_wall_end) {
            const uint64_t now_w = zp_time_ns();
            if (now_w - last_present_wall >= 16666667ull) {
                zp_sleep_until_ns(now_w + 16666667ull);
                last_present_wall = zp_time_ns();
            }
            const bool tick = late_budget >= 750000u || (fmv_ticks & 3u) == 0;
            if (late_budget >= 750000u)
                late_budget -= 750000u;
            const uint32_t actual = zrt_clock_wait_span(1, 250000, 1000000, tick, nullptr);
            if (actual > 250000u) {
                late_budget += actual - 250000u;
                if (late_budget > 1000000u)
                    late_budget = 1000000u;
            }
            fmv_ticks++;
            speed_control_turn();
            const double sc = za_dev_speed_scale();
            if (sc < min_fmv_scale)
                min_fmv_scale = sc;
        }
        const double fmv_logic_ms = static_cast<double>(zrt_clock_logic_ns() - fmv_logic_start) / 1e6;
        const double fmv_audio_ms = static_cast<double>(za_dev_rendered_ns() - fmv_audio_start) / 1e6;
        const double fmv_drift_ms = fmv_logic_ms - fmv_audio_ms;
        std::printf("FMV 4x at 240fps/60Hz FIFO: logic=%.1f ms, audio=%.1f ms, drift=%.1f ms, min_scale=%.2f\n",
                    fmv_logic_ms, fmv_audio_ms, fmv_drift_ms, min_fmv_scale);
        ZTEST_CHECK(min_fmv_scale >= 3.5);
        ZTEST_CHECK(std::fabs(fmv_drift_ms) < 80.0);

        speed_fast_forward_command(0);
        zrt_clock_set_mode(ZRT_CLOCK_TIMER);
        zrt_clock_set_audio_source(nullptr, nullptr);
        speed_control_turn();
    }

    /* Case 6: With real SDL audio active, default speed.audio=cutscenes keeps field and battle
     * audio at 1.0x, while speed.audio=always scales outside cutscenes cleanly, handles Ep II
     * 60 Hz X2_RENDER_PACE_FIELD whole-field uncounted spans without false async_logic_freeze,
     * and keeps a decayed audio rate (<= 1.0) on real logic_freeze instead of burst-warping. */
    {
        g_cutscene = false;
        g_battle = false;
        zcfg_set_from_text(o.audio, "cutscenes");
        zcfg_set_from_text(o.factor, "2");
        zcfg_set_from_text(o.battle, "2");
        zrt_clock_set_mode(ZRT_CLOCK_TIMER);
        zrt_clock_set_field_period_ns(16683333ull);
        /* Restart speed state cleanly for a fresh anchor. */
        speed_stop();
        zrt_clock_restart();
        speed_start(start);
        /* Field FFW and battle speed stay at 1.0x audio under cutscenes mode. */
        speed_fast_forward_command(1);
        speed_control_turn();
        ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
        ZTEST_CHECK(za_dev_speed_scale() == 1.0);
        speed_fast_forward_command(0);
        g_battle = true;
        speed_control_turn();
        ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
        ZTEST_CHECK(za_dev_speed_scale() == 1.0);
        g_battle = false;
        zcfg_reset(o.battle);

        /* Switch to speed.audio=always for field FFW scaling and Ep II 60 Hz / freeze checks. */
        zcfg_set_from_text(o.audio, "always");
        speed_fast_forward_command(1);
        speed_control_turn();
        ZTEST_CHECK_EQ(zrt_clock_speed(), 200);
        ZTEST_CHECK(za_dev_speed_scale() == 2.0);

        /* Prime frame_start at 2x before measuring drift. */
        zrt_clock_wait_span(1, 1, 1, false, nullptr);
        speed_control_turn();

        /* Simulate ~400 ms wall time of Ep II 60 Hz screen (X2_RENDER_PACE_FIELD): frame_count
         * does NOT advance, only zrt_clock_wait_span(1, 1, 1, false, nullptr) runs. logic_ns
         * must advance by 1 field per call and audio_speed must stay near 2.0 (no false freeze). */
        const uint64_t frames_before = zrt_clock_frame_count();
        const uint64_t field_logic_start = zrt_clock_logic_ns();
        const uint64_t field_audio_start = za_dev_rendered_ns();
        for (int i = 0; i < 48; i++) {
            zrt_clock_wait_span(1, 1, 1, false, nullptr);
            speed_control_turn();
            ZTEST_CHECK(za_dev_speed_scale() > 1.4 && za_dev_speed_scale() < 2.5);
        }
        ZTEST_CHECK_EQ(zrt_clock_frame_count(), frames_before);
        ZTEST_CHECK_EQ(zrt_clock_logic_ns() - field_logic_start, 48ull * 16683333ull);
        const double field_drift_ms = (static_cast<double>(zrt_clock_logic_ns() - field_logic_start) -
                                       static_cast<double>(za_dev_rendered_ns() - field_audio_start)) /
                                      1e6;
        ZTEST_CHECK(std::fabs(field_drift_ms) < 120.0);

        /* Now simulate a real async freeze (>350 ms with no logic progress) while 4x FFW is on:
         * audio_speed must decay down and MUST NOT snap back up to 4.0 when async_logic_freeze
         * re-anchors. */
        zcfg_set_from_text(o.factor, "4");
        speed_control_turn();
        const uint64_t freeze_end = zp_time_ns() + 400000000ull;
        double max_after_200ms = 0.0;
        const uint64_t freeze_start = zp_time_ns();
        while (zp_time_ns() < freeze_end) {
            zp_sleep_until_ns(zp_time_ns() + 20000000ull);
            speed_control_turn();
            if (zp_time_ns() - freeze_start >= 200000000ull) {
                const double sc = za_dev_speed_scale();
                if (sc > max_after_200ms)
                    max_after_200ms = sc;
            }
        }
        ZTEST_CHECK(max_after_200ms <= 1.25);
        ZTEST_CHECK(za_dev_speed_scale() <= 1.0);
        speed_fast_forward_command(0);
        speed_control_turn();
    }

    speed_stop();
    g_cutscene = false;
    zcfg_registry_destroy(r);
    za_dev_close(dev);
    za_bank_destroy(bank);
}

void test_mark_span_catchup() {
    /* Unlimited FPS (zrt_clock_mark_span) catch-up during fast-forward: a slow presented frame
     * (~25 ms at 4x where 1 sped-up 2-field logic frame is 8.34 ms) must retain its overrun in
     * frame_start so subsequent fast skipped-draw frames report saturated 1,000,000 millionths
     * and catch back up instead of discarding the overrun. */
    zrt_clock_set_mode(ZRT_CLOCK_TIMER);
    zrt_clock_set_field_period_ns(16683333ull);
    zrt_clock_set_speed(400);
    zrt_clock_restart();

    /* Prime frame_start. */
    zrt_clock_mark_span(2, true);
    /* Simulate a 28 ms slow presented frame (> 3x the 8.34 ms sped-up frame budget). */
    zp_sleep_until_ns(zp_time_ns() + 28000000ull);
    const uint32_t m0 = zrt_clock_mark_span(2, true);
    ZTEST_CHECK_EQ(m0, 1000000u);
    /* Next two fast skipped-draw frames (0 ms work) must still report 1,000,000 millionths
     * as frame_start advances by 8.34 ms per call to catch up to wall time. */
    const uint32_t m1 = zrt_clock_mark_span(2, true);
    const uint32_t m2 = zrt_clock_mark_span(2, true);
    ZTEST_CHECK_EQ(m1, 1000000u);
    ZTEST_CHECK_EQ(m2, 1000000u);
    /* After draining the overrun, a subsequent immediate frame reports a small partial span. */
    uint32_t m_tail = 1000000u;
    for (int i = 0; i < 4 && m_tail == 1000000u; i++)
        m_tail = zrt_clock_mark_span(2, true);
    ZTEST_CHECK(m_tail < 1000000u);

    zrt_clock_set_speed(ZRT_SPEED_NORMAL);
}

} // namespace

int main() {
    zp_init("zohar-test");
    test_resolve();
    test_options_and_layer();
    test_closed_loop_audio_sync();
    test_mark_span_catchup();
    ZTEST_END();
}
