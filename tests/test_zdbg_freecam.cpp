/* The free camera's controller without a game or a window: events in, pose out. Mouse look,
 * movement on the wall clock at two frame rates, fast and slow, the wheel, the field of view,
 * home, the player, orbiting, the release of everything on focus loss and when the settings page
 * takes the input, which events are taken from the game's input, the gamepad's sticks given back,
 * the refusal during a recording, and the actions. */
#include "zohar/zdbg_content.h"
#include "zohar/zdbg_freecam.h"
#include "zohar/zi.h"
#include "ztest.h"

#include <cmath>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

const float kPi = 3.14159265358979f;

/* The game camera: at (1, 2, 3) looking along -z, a field of view of 40 degrees. */
bool game_pose(void *, ZdbgFreecamPose *out) {
    *out = {};
    out->position[0] = 1;
    out->position[1] = 2;
    out->position[2] = 3;
    out->fov = 40.0f * kPi / 180.0f;
    return true;
}

bool player_point(void *, float out[3]) {
    out[0] = 10;
    out[1] = 1;
    out[2] = -4;
    return true;
}

std::vector<ZpEvent> g_game_input; /* what the controller sent to the game's input */
void game_input(const ZpEvent *event) {
    g_game_input.push_back(*event);
}

bool near(float a, float b, float tolerance = 1e-4f) {
    return std::fabs(a - b) <= tolerance;
}

ZpEvent key(int type, int scancode) {
    ZpEvent e = {};
    e.type = type;
    e.a = scancode;
    return e;
}

ZpEvent button(int which, bool down) {
    ZpEvent e = {};
    e.type = ZP_EVENT_MOUSE_BUTTON;
    e.a = which;
    e.b = down ? 1 : 0;
    return e;
}

ZpEvent motion(float dx, float dy) {
    ZpEvent e = {};
    e.type = ZP_EVENT_MOUSE_MOVE;
    e.dx = dx;
    e.dy = dy;
    return e;
}

ZpEvent wheel(float notches) {
    ZpEvent e = {};
    e.type = ZP_EVENT_MOUSE_WHEEL;
    e.y = notches;
    return e;
}

/* An event as the program gives it: before the overlay, then after it. True when taken. */
bool feed(const ZpEvent &e) {
    return zdbg_freecam_event(&e, ZDBG_FREECAM_BEFORE_OVERLAY) || zdbg_freecam_event(&e, ZDBG_FREECAM_AFTER_OVERLAY);
}

ZdbgFreecamPose pose() {
    ZdbgFreecamPose p = {};
    zdbg_freecam_current_pose(&p);
    return p;
}

/* Runs the turns of `seconds` of wall time at `rate` turns per second, from time `start` (ns). */
uint64_t run(uint64_t start, float seconds, int rate) {
    const uint64_t step = 1000000000ull / static_cast<uint64_t>(rate);
    const int turns = static_cast<int>(seconds * static_cast<float>(rate) + 0.5f);
    uint64_t now = start;
    for (int i = 0; i < turns; i++) {
        now += step;
        zdbg_freecam_turn(now, false);
    }
    return now;
}

void setup() {
    zdbg_freecam_reset();
    ZdbgFreecamGame game = {};
    game.game_pose = game_pose;
    game.player_point = player_point;
    zdbg_freecam_set_game(&game);
    zdbg_freecam_set_platform(nullptr, game_input);
    g_game_input.clear();
}

/* Distance flown forward with W held for one second at a rate of turns. */
float fly_forward(int rate, int modifier) {
    setup();
    zdbg_freecam_enable(true, false, nullptr, 0);
    uint64_t t = 1000;
    zdbg_freecam_turn(t, false);
    if (modifier)
        feed(key(ZP_EVENT_KEY_DOWN, modifier));
    feed(key(ZP_EVENT_KEY_DOWN, 26 /* W */));
    t = run(t, 1.0f, rate);
    feed(key(ZP_EVENT_KEY_UP, 26));
    if (modifier)
        feed(key(ZP_EVENT_KEY_UP, modifier));
    t = run(t, 1.0f, rate); /* it comes to rest */
    return 3.0f - pose().position[2];
}

} // namespace

int main() {
    zi_init();
    setup();

    /* Off: nothing is taken, and nothing to draw with. */
    ZTEST_CHECK(!zdbg_freecam_active());
    ZTEST_CHECK(!feed(key(ZP_EVENT_KEY_DOWN, 26)));
    ZTEST_CHECK(!feed(button(3, true)));
    feed(button(3, false));
    ZTEST_CHECK(!feed(wheel(1)));
    ZdbgFreecamView view;
    ZTEST_CHECK(!zdbg_freecam_view(&view));
    ZTEST_CHECK_EQ(zdbg_freecam_switches(), 0);

    /* On: attached to the game camera until something moves it. */
    ZTEST_CHECK_EQ(zdbg_freecam_enable(true, false, nullptr, 0), Z_OK);
    ZTEST_CHECK(zdbg_freecam_view(&view) && view.attached);
    ZTEST_CHECK(near(pose().position[2], 3.0f));

    /* Mouse look: the right button takes the mouse; the motion turns the view at once, with no
     * easing: right turns right (yaw goes down), down looks down. */
    ZTEST_CHECK(feed(button(3, true)));
    ZTEST_CHECK(zdbg_freecam_mouse_held());
    ZTEST_CHECK(zdbg_freecam_view(&view) && !view.attached);
    ZTEST_CHECK(feed(motion(100, 50)));
    ZTEST_CHECK(near(pose().yaw, -0.22f));
    ZTEST_CHECK(near(pose().pitch, -0.11f));
    ZTEST_CHECK(feed(motion(-100, -50)));
    ZTEST_CHECK(near(pose().yaw, 0.0f) && near(pose().pitch, 0.0f));
    /* The pitch stops short of straight down. */
    feed(motion(0, 5000));
    ZTEST_CHECK(near(pose().pitch, -89.0f * kPi / 180.0f));
    feed(motion(0, -5000));
    ZTEST_CHECK(feed(button(3, false)));
    ZTEST_CHECK(!zdbg_freecam_mouse_held());
    /* Without the button the motion is not the camera's. */
    ZTEST_CHECK(!feed(motion(100, 0)));

    /* Home: back to the game camera. */
    zdbg_freecam_home();
    ZTEST_CHECK(zdbg_freecam_view(&view) && view.attached);

    /* Movement on the wall clock: one second of W goes about the speed's distance, the same at
     * 30 and at 60 turns a second; Shift five times, Ctrl a fifth. */
    const float d30 = fly_forward(30, 0), d60 = fly_forward(60, 0), d144 = fly_forward(144, 0);
    std::printf("one second forward: %.4f at 30, %.4f at 60, %.4f at 144 turns a second\n", d30, d60, d144);
    ZTEST_CHECK(near(d30, 15.0f, 0.45f));
    ZTEST_CHECK(near(d30, d60, 0.18f));
    ZTEST_CHECK(near(d60, d144, 0.09f));
    const float fast = fly_forward(60, 225 /* left Shift */), slow = fly_forward(60, 224 /* left Ctrl */);
    ZTEST_CHECK(near(fast / d60, 5.0f, 0.01f));
    ZTEST_CHECK(near(slow / d60, 0.2f, 0.01f));
    /* A long gap between two turns (a load) moves no further than a tenth of a second. */
    setup();
    zdbg_freecam_enable(true, false, nullptr, 0);
    zdbg_freecam_turn(1000, false);
    feed(key(ZP_EVENT_KEY_DOWN, 26));
    run(1000, 1.0f, 60);
    float before = pose().position[2];
    zdbg_freecam_turn(1000 + 1000000000ull + 5000000000ull, false);
    ZTEST_CHECK(before - pose().position[2] <= 1.5f + 1e-3f);
    /* The speed stays the same however long the flight is held: three more seconds cover three times
     * the speed. */
    uint64_t held = run(1000 + 1000000000ull + 5000000000ull, 1.0f, 60);
    before = pose().position[2];
    held = run(held, 3.0f, 60);
    ZTEST_CHECK(near(before - pose().position[2], 45.0f, 0.1f));
    feed(key(ZP_EVENT_KEY_UP, 26));
    held = run(held, 1.0f, 60);
    /* The wheel's change of the speed is shown for a moment. */
    char notice[96];
    ZTEST_CHECK(!zdbg_freecam_notice(held, notice, sizeof(notice)));

    /* Focus loss lets go of everything: no more movement, the mouse given back. */
    feed(button(3, true));
    ZTEST_CHECK(zdbg_freecam_mouse_held());
    ZpEvent lost = {};
    lost.type = ZP_EVENT_FOCUS_LOST;
    ZTEST_CHECK(!feed(lost)); /* the game's input sees it too */
    ZTEST_CHECK(!zdbg_freecam_mouse_held());
    uint64_t t = run(6000001000ull, 1.0f, 60);
    before = pose().position[2];
    run(t, 1.0f, 60);
    ZTEST_CHECK(near(before, pose().position[2]));

    /* The settings page taking the input lets go of the keys too. */
    feed(key(ZP_EVENT_KEY_DOWN, 26));
    t = run(t + 2000000000ull, 0.5f, 60);
    zdbg_freecam_turn(t + 16000000ull, true);
    t = run(t + 16000000ull, 1.0f, 60);
    before = pose().position[2];
    run(t, 1.0f, 60);
    ZTEST_CHECK(near(before, pose().position[2]));

    /* Which events are taken while the camera is on: its keys and buttons, not the others, and
     * never a release. */
    setup();
    zdbg_freecam_enable(true, false, nullptr, 0);
    ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 26)));  /* W */
    ZTEST_CHECK(!feed(key(ZP_EVENT_KEY_UP, 26)));   /* released for the game too */
    ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 20)));  /* Q */
    ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 225))); /* Shift */
    feed(key(ZP_EVENT_KEY_UP, 20));
    feed(key(ZP_EVENT_KEY_UP, 225));
    ZTEST_CHECK(!feed(key(ZP_EVENT_KEY_DOWN, 29))); /* Z: the game's cross */
    ZTEST_CHECK(!feed(key(ZP_EVENT_KEY_DOWN, 6)));  /* C: the game's square */
    ZTEST_CHECK(!feed(key(ZP_EVENT_KEY_DOWN, 40))); /* Return */
    ZTEST_CHECK(!feed(button(1, true)));            /* the left button without Alt */
    feed(button(1, false));
    ZTEST_CHECK(feed(wheel(1)));
    ZTEST_CHECK(near(zdbg_freecam_speed(), 22.5f));
    {
        /* The new speed is shown for a second and a half from the next turn. */
        const uint64_t at = 900000000000ull;
        char shown[96];
        zdbg_freecam_turn(at, false);
        ZTEST_CHECK(zdbg_freecam_notice(at + 1000000000ull, shown, sizeof(shown)));
        ZTEST_CHECK(std::strstr(shown, "22.50") != nullptr);
        ZTEST_CHECK(!zdbg_freecam_notice(at + 2000000000ull, shown, sizeof(shown)));
    }
    feed(wheel(-2));
    ZTEST_CHECK(near(zdbg_freecam_speed(), 10.0f));
    for (int i = 0; i < 100; i++)
        feed(wheel(1));
    ZTEST_CHECK(near(zdbg_freecam_speed(), 1000.0f));
    zdbg_freecam_set_speed(5.0f);
    /* Alt and the wheel, and [ and ], change the field of view within its limits. */
    feed(key(ZP_EVENT_KEY_DOWN, 226));
    feed(wheel(-2));
    ZTEST_CHECK(near(pose().fov, 45.0f * kPi / 180.0f));
    feed(key(ZP_EVENT_KEY_UP, 226));
    ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 47)));
    feed(key(ZP_EVENT_KEY_UP, 47));
    ZTEST_CHECK(near(pose().fov, 42.5f * kPi / 180.0f));
    zdbg_freecam_set_fov(3.0f);
    ZTEST_CHECK(near(pose().fov, 100.0f * kPi / 180.0f));
    /* Comma and period held lean the camera left and right, 30 degrees a second, / levels it. */
    {
        uint64_t t = 1000000000000ull;
        zdbg_freecam_turn(t, false);
        ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 54)));
        t = run(t, 1.0f, 60);
        feed(key(ZP_EVENT_KEY_UP, 54));
        ZTEST_CHECK(near(pose().roll, 30.0f * kPi / 180.0f));
        ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 55)));
        t = run(t, 2.0f, 60);
        feed(key(ZP_EVENT_KEY_UP, 55));
        ZTEST_CHECK(near(pose().roll, -30.0f * kPi / 180.0f));
        ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 56)));
        feed(key(ZP_EVENT_KEY_UP, 56));
        ZTEST_CHECK(near(pose().roll, 0.0f));
        /* The arrow keys turn and tilt, with Ctrl at a fifth of the speed. */
        const ZdbgFreecamPose from = pose();
        ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 80))); /* Left */
        ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 82))); /* Up */
        t = run(t, 0.5f, 60);
        feed(key(ZP_EVENT_KEY_UP, 80));
        feed(key(ZP_EVENT_KEY_UP, 82));
        ZTEST_CHECK(near(pose().yaw, from.yaw + 15.0f * kPi / 180.0f));
        ZTEST_CHECK(near(pose().pitch, from.pitch + 15.0f * kPi / 180.0f));
        feed(key(ZP_EVENT_KEY_DOWN, 224)); /* Ctrl */
        ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 79))); /* Right */
        ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 81))); /* Down */
        t = run(t, 0.5f, 60);
        feed(key(ZP_EVENT_KEY_UP, 79));
        feed(key(ZP_EVENT_KEY_UP, 81));
        feed(key(ZP_EVENT_KEY_UP, 224));
        ZTEST_CHECK(near(pose().yaw, from.yaw + 12.0f * kPi / 180.0f));
        ZTEST_CHECK(near(pose().pitch, from.pitch + 12.0f * kPi / 180.0f));
    }
    /* The keys that the program uses for itself are not the camera's. */
    ZTEST_CHECK(!feed(key(ZP_EVENT_KEY_DOWN, ZDBG_FREECAM_TOGGLE_SCANCODE)));
    ZTEST_CHECK(g_game_input.empty());

    /* Through the game's input as the program routes events: what the camera takes never
     * reaches it. W drives the left stick up in the built-in keyboard profile, and Z the cross. */
    {
        auto route = [](const ZpEvent &e) {
            if (!feed(e))
                zi_handle_event(&e);
        };
        ZiPadState pad;
        route(key(ZP_EVENT_KEY_DOWN, 26));
        route(key(ZP_EVENT_KEY_DOWN, 29));
        zi_frame_advance();
        zi_pad_poll(0, &pad);
        ZTEST_CHECK_EQ(pad.sticks[3], 128); /* the left stick rests */
        ZTEST_CHECK((pad.buttons & ZI_CROSS) != 0);
        route(key(ZP_EVENT_KEY_UP, 26));
        route(key(ZP_EVENT_KEY_UP, 29));
        /* A key the game held before the camera came on is let go for it. */
        zdbg_freecam_enable(false, false, nullptr, 0);
        route(key(ZP_EVENT_KEY_DOWN, 26));
        zdbg_freecam_enable(true, false, nullptr, 0);
        zi_frame_advance();
        zi_pad_poll(0, &pad);
        ZTEST_CHECK(pad.sticks[3] < 128);
        route(key(ZP_EVENT_KEY_UP, 26));
        zi_frame_advance();
        zi_pad_poll(0, &pad);
        ZTEST_CHECK_EQ(pad.sticks[3], 128);
        ZTEST_CHECK((pad.buttons & ZI_CROSS) == 0);
    }

    /* The keyboard left to the game: F10 switches it, W then walks the player and does not move
     * the camera, and the mouse still looks. F10 again takes the keyboard back. */
    {
        auto route = [](const ZpEvent &e) {
            if (!feed(e))
                zi_handle_event(&e);
        };
        ZiPadState pad;
        ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 67)));
        feed(key(ZP_EVENT_KEY_UP, 67));
        ZTEST_CHECK(zdbg_freecam_game_keys());
        const ZdbgFreecamPose before = pose();
        route(key(ZP_EVENT_KEY_DOWN, 26));
        zi_frame_advance();
        zi_pad_poll(0, &pad);
        ZTEST_CHECK(pad.sticks[3] < 128);
        zdbg_freecam_turn(zp_time_ns(), false);
        zdbg_freecam_turn(zp_time_ns() + 50000000ull, false);
        ZTEST_CHECK(near(pose().position[0], before.position[0]));
        ZTEST_CHECK(near(pose().position[2], before.position[2]));
        ZTEST_CHECK(feed(button(3, true)));
        feed(motion(40.0f, 0.0f));
        ZTEST_CHECK(!near(pose().yaw, before.yaw));
        feed(button(3, false));
        route(key(ZP_EVENT_KEY_UP, 26));
        zi_frame_advance();
        zi_pad_poll(0, &pad);
        ZTEST_CHECK_EQ(pad.sticks[3], 128);
        ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 67)));
        feed(key(ZP_EVENT_KEY_UP, 67));
        ZTEST_CHECK(!zdbg_freecam_game_keys());
        ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 26)));
        feed(key(ZP_EVENT_KEY_UP, 26));
    }

    /* Home and P as keys. */
    feed(key(ZP_EVENT_KEY_DOWN, 74));
    feed(key(ZP_EVENT_KEY_UP, 74));
    ZTEST_CHECK(zdbg_freecam_view(&view) && view.attached);
    ZTEST_CHECK(feed(key(ZP_EVENT_KEY_DOWN, 19)));
    feed(key(ZP_EVENT_KEY_UP, 19));
    {
        /* The camera looks at the player's point from five units away. */
        ZdbgFreecamPose p = pose();
        const float f[3] = {-std::sin(p.yaw) * std::cos(p.pitch), std::sin(p.pitch),
                            -std::cos(p.yaw) * std::cos(p.pitch)};
        const float to[3] = {10 - p.position[0], 1 - p.position[1], -4 - p.position[2]};
        ZTEST_CHECK(near(to[0], f[0] * 5, 1e-3f) && near(to[1], f[1] * 5, 1e-3f) && near(to[2], f[2] * 5, 1e-3f));
    }

    /* Orbit around a point given from outside: Alt and the left button, then the motion turns the
     * camera around the point, keeps its distance and keeps looking at it. */
    const float pivot[3] = {0, 0, -10};
    zdbg_freecam_set_orbit_point(pivot);
    zdbg_freecam_home();
    feed(key(ZP_EVENT_KEY_DOWN, 226));
    ZTEST_CHECK(feed(button(1, true)));
    ZTEST_CHECK(zdbg_freecam_mouse_held());
    feed(key(ZP_EVENT_KEY_UP, 226));
    for (int i = 0; i < 10; i++)
        ZTEST_CHECK(feed(motion(70, -20)));
    ZTEST_CHECK(feed(button(1, false)));
    {
        ZdbgFreecamPose p = pose();
        const float to[3] = {pivot[0] - p.position[0], pivot[1] - p.position[1], pivot[2] - p.position[2]};
        const float distance = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
        const float start = std::sqrt(1.0f + 4.0f + 169.0f);
        ZTEST_CHECK(near(distance, start, 1e-3f));
        const float f[3] = {-std::sin(p.yaw) * std::cos(p.pitch), std::sin(p.pitch),
                            -std::cos(p.yaw) * std::cos(p.pitch)};
        ZTEST_CHECK(near(to[0] / distance, f[0], 1e-3f) && near(to[2] / distance, f[2], 1e-3f));
        ZTEST_CHECK(!near(p.yaw, 0.0f, 0.5f));
    }
    zdbg_freecam_set_orbit_point(nullptr);

    /* Off gives everything back. */
    feed(button(3, true));
    zdbg_freecam_enable(false, false, nullptr, 0);
    ZTEST_CHECK(!zdbg_freecam_mouse_held());
    ZTEST_CHECK(!feed(key(ZP_EVENT_KEY_DOWN, 26)));

    /* The gamepad: with the pad mode on, the sticks are the camera's. The game is told that a
     * stick held when the camera took it rests, and gets it back as it is when it is given back. */
    setup();
    ZpEvent axis = {};
    axis.type = ZP_EVENT_GAMEPAD_AXIS;
    axis.a = 7;
    axis.b = 1; /* left stick y */
    axis.c = -32767;
    ZTEST_CHECK(!feed(axis)); /* the camera is off: the game's */
    zdbg_freecam_set_pad(true);
    zdbg_freecam_enable(true, false, nullptr, 0);
    ZTEST_CHECK_EQ(static_cast<int>(g_game_input.size()), 1);
    ZTEST_CHECK(g_game_input[0].type == ZP_EVENT_GAMEPAD_AXIS && g_game_input[0].b == 1 && g_game_input[0].c == 0);
    ZTEST_CHECK(feed(axis)); /* the camera's now */
    zdbg_freecam_turn(1000, false);
    run(1000, 1.0f, 60);
    ZTEST_CHECK(pose().position[2] < -1.0f); /* forward, nearly the speed in a second */
    ZpEvent pad_button = {};
    pad_button.type = ZP_EVENT_GAMEPAD_BUTTON;
    pad_button.b = 0;
    pad_button.c = 1;
    ZTEST_CHECK(!feed(pad_button)); /* the buttons stay the game's */
    zdbg_freecam_enable(false, false, nullptr, 0);
    ZTEST_CHECK_EQ(static_cast<int>(g_game_input.size()), 2);
    ZTEST_CHECK(g_game_input[1].c == -32767);

    /* Refused while a recording is made, unless forced. */
    setup();
    const std::string path = (std::filesystem::temp_directory_path() / "test_zdbg_freecam.rec").string();
    ZTEST_CHECK_EQ(zi_record_start(path.c_str(), "x1", 29970, ""), Z_OK);
    ZTEST_CHECK(zdbg_freecam_refusal() != nullptr);
    char why[256] = "";
    ZTEST_CHECK_EQ(zdbg_freecam_enable(true, false, why, sizeof(why)), Z_ERROR_BUSY);
    ZTEST_CHECK(!zdbg_freecam_active());
    ZTEST_CHECK(std::string(why).find("force=1") != std::string::npos);
    ZTEST_CHECK_EQ(zdbg_freecam_enable(true, true, why, sizeof(why)), Z_OK);
    ZTEST_CHECK(zdbg_freecam_active());
    zdbg_freecam_enable(false, false, nullptr, 0);
    zi_record_stop();
    std::remove(path.c_str());
    ZTEST_CHECK(zdbg_freecam_refusal() == nullptr);

    /* The actions. */
    setup();
    zdbg_content_clear();
    zdbg_freecam_register(false);
    char error[256];
    ZTEST_CHECK_EQ(
        zdbg_action_submit("freecam.set pos=4,5,6 yaw=90 pitch=-10 fov=50", ZDBG_FROM_OVERLAY, error, sizeof(error)),
        Z_OK);
    ZTEST_CHECK_EQ(zdbg_action_submit("freecam.no_culling on=1", ZDBG_FROM_OVERLAY, error, sizeof(error)), Z_OK);
    zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
    ZTEST_CHECK(zdbg_freecam_active());
    ZdbgFreecamPose p = pose();
    ZTEST_CHECK(near(p.position[0], 4) && near(p.position[1], 5) && near(p.position[2], 6));
    ZTEST_CHECK(near(p.yaw, kPi / 2) && near(p.pitch, -10 * kPi / 180) && near(p.fov, 50 * kPi / 180));
    ZTEST_CHECK_EQ(zdbg_freecam_switches(), ZDBG_FREECAM_NO_CULLING);
    /* K gives the pose to what keeps the shots. */
    ZdbgFreecamPose kept = {};
    zdbg_freecam_set_save(
        [](void *user, const ZdbgFreecamPose *drawn, char *, size_t) {
            *static_cast<ZdbgFreecamPose *>(user) = *drawn;
            return static_cast<int>(Z_OK);
        },
        &kept);
    ZpEvent press = {};
    press.type = ZP_EVENT_KEY_DOWN;
    press.a = 14;
    ZTEST_CHECK(zdbg_freecam_event(&press, ZDBG_FREECAM_AFTER_OVERLAY));
    zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
    ZTEST_CHECK(near(kept.position[0], 4) && near(kept.yaw, kPi / 2) && near(kept.fov, 50 * kPi / 180));
    zdbg_freecam_set_save(nullptr, nullptr);
    zdbg_action_submit("freecam.home", ZDBG_FROM_OVERLAY, error, sizeof(error));
    zdbg_action_submit("freecam.off", ZDBG_FROM_OVERLAY, error, sizeof(error));
    zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
    ZTEST_CHECK(!zdbg_freecam_active());
    ZTEST_CHECK_EQ(zdbg_freecam_switches(), 0); /* kept for the next time, but none while off */
    ZTEST_CHECK(zdbg_action_submit("freecam.set pos=1,2", ZDBG_FROM_OVERLAY, error, sizeof(error)) == Z_OK);
    zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
    ZdbgActionRecord record;
    ZTEST_CHECK(zdbg_action_record(zdbg_action_record_count() - 1, &record) && record.status != Z_OK);

    /* Gamepad sticks do not move the free camera while input is blocked (settings / bug note). */
    setup();
    zdbg_freecam_set_pad(true);
    zdbg_freecam_enable(true, false, nullptr, 0);
    zdbg_freecam_turn(1000, false);
    ZpEvent blocked_axis = {};
    blocked_axis.type = ZP_EVENT_GAMEPAD_AXIS;
    blocked_axis.a = 7;
    blocked_axis.b = 1;
    blocked_axis.c = -32767;
    zdbg_freecam_event(&blocked_axis, ZDBG_FREECAM_BEFORE_OVERLAY);
    const ZdbgFreecamPose before_blocked = pose();
    zdbg_freecam_turn(1000 + 500000000ull, true);
    const ZdbgFreecamPose after_blocked = pose();
    ZTEST_CHECK(near(before_blocked.position[0], after_blocked.position[0]) &&
                near(before_blocked.position[2], after_blocked.position[2]));

    /* Background gamepad events hint toggles cleanly. */
    zp_gamepad_set_background_events(true);
    ZTEST_CHECK(zp_gamepad_background_events());
    zp_gamepad_set_background_events(false);
    ZTEST_CHECK(!zp_gamepad_background_events());

    zi_shutdown();
    ZTEST_END();
}
