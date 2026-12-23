#include "zohar/zi.h"
#include "ztest.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static void event(int type, int a = 0, int b = 0, int c = 0) {
    ZpEvent e = {};
    e.type = type;
    e.a = a;
    e.b = b;
    e.c = c;
    zi_handle_event(&e);
}

static void pad_added(int device, const char *model, int player_index = -1) {
    ZpEvent e = {};
    e.type = ZP_EVENT_GAMEPAD_ADDED;
    e.a = device;
    e.b = player_index >= 0 ? player_index + 1 : 0;
    std::snprintf(e.text, sizeof(e.text), "%s", model);
    zi_handle_event(&e);
}

/* Platform player-index ordering (e.g. Steam Input virtual pad slots on a docked Steam Deck),
 * fallback to connection order when unknown, explicit model rules, and disconnect/reconnect. */
static void check_player_index_ordering() {
    enum { PAD_SOUTH = 0, PAD_START = 6 };
    const char kSteam[] = "pad-28de-11ff";
    const char kXbox[] = "pad-045e-028e";
    const char kShapes[] = "pad-054c-0ce6";
    ZiPadState s;

    /* Reversed connection order: Steam slot 1 connects before slot 0. */
    zi_init();
    ZTEST_CHECK_EQ(zi_gamepad_port(9999), -1);
    pad_added(8, kSteam, 1); /* alone: still drives pad 1 */
    ZTEST_CHECK_EQ(zi_gamepad_port(8), 0);
    pad_added(9, kSteam, 0); /* slot 0 arrives: takes pad 1, slot 1 moves to pad 2 */
    ZTEST_CHECK_EQ(zi_gamepad_port(9), 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(8), 1);

    ZiDeviceInfo info[4];
    ZTEST_CHECK_EQ(zi_gamepad_list(info, 4), 2);
    ZTEST_CHECK_EQ(info[0].device, 8);
    ZTEST_CHECK_EQ(info[0].port, 1);
    ZTEST_CHECK_EQ(info[0].player_index, 1);
    ZTEST_CHECK_EQ(info[1].device, 9);
    ZTEST_CHECK_EQ(info[1].port, 0);
    ZTEST_CHECK_EQ(info[1].player_index, 0);

    event(ZP_EVENT_GAMEPAD_BUTTON, 9, PAD_SOUTH, 1);
    event(ZP_EVENT_GAMEPAD_BUTTON, 8, PAD_START, 1);
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK_EQ(s.buttons, ZI_CROSS);
    zi_pad_poll(1, &s);
    ZTEST_CHECK(s.connected && s.buttons == ZI_START);
    event(ZP_EVENT_GAMEPAD_BUTTON, 9, PAD_SOUTH, 0);
    event(ZP_EVENT_GAMEPAD_BUTTON, 8, PAD_START, 0);

    /* Disconnect primary pad (undocking), press button on remaining pad to claim empty auto pad 1,
     * then reconnect slot 0 (redocking) to restore slot 0 on pad 1 and slot 1 on pad 2. */
    event(ZP_EVENT_GAMEPAD_REMOVED, 9);
    ZTEST_CHECK_EQ(zi_gamepad_port(9), -1);
    ZTEST_CHECK_EQ(zi_gamepad_port(8), 1); /* stays on pad 2 until used */
    event(ZP_EVENT_GAMEPAD_BUTTON, 8, PAD_SOUTH, 1);
    ZTEST_CHECK_EQ(zi_gamepad_port(8), 0); /* claimed empty auto pad 1 */
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK_EQ(s.buttons, ZI_CROSS);
    event(ZP_EVENT_GAMEPAD_BUTTON, 8, PAD_SOUTH, 0);
    pad_added(19, kSteam, 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(19), 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(8), 1);

    /* Button symbols follow the displaced/promoted pad 1 device immediately. */
    zi_init();
    pad_added(21, kShapes, 1);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    pad_added(22, kXbox, 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(22), 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(21), 1);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);

    /* Three controllers arriving in descending player-index order cascade cleanly. */
    zi_init();
    pad_added(30, kSteam, 2);
    ZTEST_CHECK_EQ(zi_gamepad_port(30), 0);
    pad_added(31, kSteam, 1);
    ZTEST_CHECK_EQ(zi_gamepad_port(31), 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(30), 1);
    pad_added(32, kSteam, 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(32), 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(31), 1);
    ZTEST_CHECK_EQ(zi_gamepad_port(30), -1);

    /* Unknown player index (-1) falls back to connection order; slot 1 does not displace an
     * unknown pad on pad 1, while slot 0 does. */
    zi_init();
    pad_added(40, kXbox, -1);
    pad_added(41, kShapes, -1);
    ZTEST_CHECK_EQ(zi_gamepad_port(40), 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(41), 1);
    zi_init();
    pad_added(42, kXbox, -1);
    pad_added(43, kShapes, 1);
    ZTEST_CHECK_EQ(zi_gamepad_port(42), 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(43), 1);
    pad_added(44, kSteam, 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(44), 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(43), 1);
    ZTEST_CHECK_EQ(zi_gamepad_port(42), -1);

    /* Explicit model rule on pad 1 is preserved even when another model has player_index == 0;
     * switching back to auto restores player-index priority. */
    zi_init();
    ZTEST_CHECK_EQ(zi_port_set_gamepad(0, kShapes), Z_OK);
    pad_added(50, kXbox, 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(50), 1);
    pad_added(51, kShapes, 1);
    ZTEST_CHECK_EQ(zi_gamepad_port(51), 0);
    ZTEST_CHECK_EQ(zi_port_set_gamepad(0, "auto"), Z_OK);
    ZTEST_CHECK_EQ(zi_gamepad_port(50), 0);
    ZTEST_CHECK_EQ(zi_gamepad_port(51), 1);

    /* Pad 1 set to "none": pressing a button on pad 2 or an unassigned pad never claims pad 1. */
    ZTEST_CHECK_EQ(zi_port_set_gamepad(0, "none"), Z_OK);
    ZTEST_CHECK_EQ(zi_gamepad_port(51), 1);
    ZTEST_CHECK_EQ(zi_gamepad_port(50), -1);
    event(ZP_EVENT_GAMEPAD_BUTTON, 51, PAD_SOUTH, 1);
    event(ZP_EVENT_GAMEPAD_BUTTON, 50, PAD_SOUTH, 1);
    ZTEST_CHECK_EQ(zi_gamepad_port(51), 1);
    ZTEST_CHECK_EQ(zi_gamepad_port(50), -1);
    event(ZP_EVENT_GAMEPAD_BUTTON, 51, PAD_SOUTH, 0);
    event(ZP_EVENT_GAMEPAD_BUTTON, 50, PAD_SOUTH, 0);

    zi_shutdown();
}

/* Which button symbols the games show: the setting, and auto following the device that last gave
 * input to pad 1. */
static void check_button_symbols(const std::string &path) {
    enum { KEY_Z = 29, PAD_SOUTH = 0, AXIS_LEFT_X = 0 };
    const char kXbox[] = "pad-045e-028e", kShapes[] = "pad-054c-0ce6", kNintendo[] = "pad-057e-2009",
               kGeneric[] = "pad-1234-5678";

    /* Without a gamepad: the console's set, whatever the keyboard does. */
    zi_init();
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    event(ZP_EVENT_KEY_DOWN, KEY_Z);
    event(ZP_EVENT_KEY_UP, KEY_Z);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);

    /* An Xbox gamepad that takes pad 1 shows its set at once, also after the keyboard was used, and
     * the keyboard used beside it does not take the set back. */
    pad_added(10, kXbox);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);
    event(ZP_EVENT_KEY_DOWN, KEY_Z);
    event(ZP_EVENT_KEY_UP, KEY_Z);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);
    event(ZP_EVENT_GAMEPAD_AXIS, 10, AXIS_LEFT_X, -30000);
    event(ZP_EVENT_GAMEPAD_BUTTON, 10, PAD_SOUTH, 1);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);
    /* A gamepad of pad 2 does not change the symbols of pad 1. */
    pad_added(11, kShapes);
    event(ZP_EVENT_GAMEPAD_BUTTON, 11, PAD_SOUTH, 1);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);
    /* The gamepad leaves: the shapes gamepad takes pad 1 and decides. */
    event(ZP_EVENT_GAMEPAD_REMOVED, 10);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    event(ZP_EVENT_GAMEPAD_REMOVED, 11);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);

    /* Each family. */
    const struct {
        const char *model;
        int symbols;
    } kFamilies[] = {{kXbox, ZI_SYMBOLS_XBOX},
                     {kGeneric, ZI_SYMBOLS_XBOX},
                     {kShapes, ZI_SYMBOLS_ORIGINAL},
                     {kNintendo, ZI_SYMBOLS_ORIGINAL}};
    for (const auto &f : kFamilies) {
        zi_init();
        pad_added(20, f.model);
        ZTEST_CHECK_EQ(zi_button_symbols(), f.symbols);
        event(ZP_EVENT_GAMEPAD_REMOVED, 20);
        ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    }

    /* A gamepad that drives no pad, or pad 2, does not count. */
    zi_init();
    zi_port_set_gamepad(1, "none");
    pad_added(30, kShapes);
    pad_added(31, kXbox);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL); /* the first one placed */
    event(ZP_EVENT_GAMEPAD_BUTTON, 31, PAD_SOUTH, 1);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL); /* 31 has no pad: pad 2 takes none */
    zi_port_set_gamepad(1, "auto");
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL); /* now on pad 2 */
    /* The rule of pad 1 changes which gamepad drives it. */
    zi_port_set_gamepad(0, kXbox);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);

    zi_init();
    pad_added(40, kXbox);

    /* A forced set wins over every device, and auto follows them again. */
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);
    zi_set_button_symbols(ZI_SYMBOLS_ORIGINAL);
    event(ZP_EVENT_GAMEPAD_BUTTON, 40, PAD_SOUTH, 1);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    zi_set_button_symbols(ZI_SYMBOLS_AUTO);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);
    /* A run whose pads stay at rest does not follow the devices, unless a set is forced. */
    zi_set_symbols_follow_devices(false);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);
    zi_set_button_symbols(ZI_SYMBOLS_AUTO);
    zi_set_symbols_follow_devices(true);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);

    /* A replay shows the console's set whatever the devices do, unless a set is forced, and the
     * symbols never enter the recording. */
    ZTEST_CHECK_EQ(zi_record_start(path.c_str(), "x1", 29970, "symbols"), Z_OK);
    ZiPadState s;
    std::vector<ZiPadState> recorded;
    for (int frame = 0; frame < 4; frame++) {
        zi_set_button_symbols(frame % 2 ? ZI_SYMBOLS_XBOX : ZI_SYMBOLS_ORIGINAL);
        zi_frame_advance();
        zi_pad_poll(0, &s);
        recorded.push_back(s);
    }
    zi_set_button_symbols(ZI_SYMBOLS_AUTO);
    ZTEST_CHECK_EQ(zi_record_stop(), Z_OK);
    ZTEST_CHECK(std::memcmp(&recorded[0], &recorded[1], sizeof(ZiPadState)) == 0);
    ZTEST_CHECK_EQ(zi_replay_start(path.c_str()), Z_OK);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    event(ZP_EVENT_GAMEPAD_BUTTON, 40, PAD_SOUTH, 1);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
    zi_set_button_symbols(ZI_SYMBOLS_XBOX);
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX);
    zi_set_button_symbols(ZI_SYMBOLS_AUTO);
    for (int frame = 0; frame < 4; frame++)
        zi_frame_advance();
    ZTEST_CHECK(!zi_replay_active());
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_XBOX); /* live again */
    std::remove(path.c_str());
    zi_shutdown();
    ZTEST_CHECK_EQ(zi_button_symbols(), ZI_SYMBOLS_ORIGINAL);
}

int main(int argc, char **argv) {
    std::string path = std::string(argc > 1 ? argv[1] : ".") + "/test_zi.zrec";
    zi_init();
    ZiPadState s;

    /* At rest: port 1 is there (the keyboard), port 2 is not. */
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK(s.connected && s.buttons == 0 && s.sticks[0] == 128 && s.sticks[3] == 128);
    zi_pad_poll(1, &s);
    ZTEST_CHECK(!s.connected && s.kind == ZI_KIND_NONE);

    /* Keys: a state changes at the frame latch, not when the event arrives. */
    event(ZP_EVENT_KEY_DOWN, 29); /* Z: cross */
    event(ZP_EVENT_KEY_DOWN, 82); /* up arrow */
    zi_pad_poll(0, &s);
    ZTEST_CHECK_EQ(s.buttons, 0);
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK_EQ(s.buttons, ZI_CROSS | ZI_UP);
    event(ZP_EVENT_KEY_UP, 29);
    event(ZP_EVENT_KEY_DOWN, 4); /* A: left stick left */
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK_EQ(s.buttons, ZI_UP);
    ZTEST_CHECK_EQ(s.sticks[2], 0); /* the console's full range */
    event(ZP_EVENT_KEY_DOWN, 7); /* D as well: both directions cancel */
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK_EQ(s.sticks[2], 128);

    /* Losing the focus releases everything. */
    event(ZP_EVENT_FOCUS_LOST);
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK(s.buttons == 0 && s.sticks[2] == 128);

    /* Gamepads take the free ports in order. */
    event(ZP_EVENT_GAMEPAD_ADDED, 77);
    event(ZP_EVENT_GAMEPAD_ADDED, 78);
    event(ZP_EVENT_GAMEPAD_BUTTON, 77, 0, 1);    /* south: cross */
    event(ZP_EVENT_GAMEPAD_AXIS, 77, 0, 32767);  /* left stick right */
    event(ZP_EVENT_GAMEPAD_AXIS, 77, 3, -32768); /* right stick up */
    event(ZP_EVENT_GAMEPAD_AXIS, 77, 4, 30000);  /* left trigger: L2 */
    event(ZP_EVENT_GAMEPAD_AXIS, 77, 5, 5000);   /* right trigger barely touched */
    event(ZP_EVENT_GAMEPAD_BUTTON, 78, 6, 1);    /* start on the second pad */
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK_EQ(s.buttons, ZI_CROSS | ZI_L2);
    ZTEST_CHECK_EQ(s.sticks[2], 255);
    ZTEST_CHECK_EQ(s.sticks[1], 0);
    zi_pad_poll(1, &s);
    ZTEST_CHECK(s.connected && s.buttons == ZI_START);
    event(ZP_EVENT_GAMEPAD_REMOVED, 78);
    zi_frame_advance();
    zi_pad_poll(1, &s);
    ZTEST_CHECK(!s.connected && s.buttons == 0);

    /* Blocked: the game sees pads at rest. */
    zi_set_blocked(true);
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK(s.buttons == 0 && s.sticks[2] == 128 && s.connected);
    zi_set_blocked(false);

    /* Remapping: cross moves to another key. */
    ZiBinding bindings[128];
    ZiTuning tuning;
    int count = zi_profile_get(ZI_PROFILE_KEYBOARD, bindings, 128, &tuning);
    ZTEST_CHECK(count >= 24 && count <= 128);
    for (int i = 0; i < count; i++) {
        if (bindings[i].source == ZI_SOURCE_KEY && bindings[i].code == 29)
            bindings[i].code = 44; /* space */
    }
    ZTEST_CHECK_EQ(zi_profile_set(ZI_PROFILE_KEYBOARD, bindings, count, &tuning), Z_OK);
    event(ZP_EVENT_GAMEPAD_BUTTON, 77, 0, 0);
    event(ZP_EVENT_GAMEPAD_AXIS, 77, 4, 0);
    event(ZP_EVENT_KEY_DOWN, 29);
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK_EQ(s.buttons & ZI_CROSS, 0);
    event(ZP_EVENT_KEY_DOWN, 44);
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK(s.buttons & ZI_CROSS);
    ZiBinding bad = {200, ZI_SOURCE_KEY, 1, 0, 0, 0, 0, 0};
    ZTEST_CHECK_EQ(zi_profile_set(ZI_PROFILE_KEYBOARD, &bad, 1, nullptr), Z_ERROR_INVALID_ARGUMENT);

    /* Record a scripted sequence, then replay it without any device input. */
    zi_init();
    event(ZP_EVENT_GAMEPAD_ADDED, 5);
    ZTEST_CHECK_EQ(zi_record_start(path.c_str(), "x1", 29970, "new game"), Z_OK);
    std::vector<ZiPadState> recorded;
    for (int frame = 0; frame < 300; frame++) {
        if (frame % 7 == 0)
            event(ZP_EVENT_GAMEPAD_BUTTON, 5, frame % 15, (frame / 7) % 2);
        if (frame % 3 == 0)
            event(ZP_EVENT_GAMEPAD_AXIS, 5, frame % 4, (frame * 977) % 65536 - 32768);
        if (frame % 50 == 10) {
            zi_anchor(static_cast<uint32_t>(1000 + frame));
            zi_anchor(static_cast<uint32_t>(2000 + frame));
        }
        zi_frame_advance();
        zi_pad_poll(0, &s);
        recorded.push_back(s);
    }
    ZTEST_CHECK_EQ(zi_record_stop(), Z_OK);
    zi_init();
    ZTEST_CHECK_EQ(zi_replay_start(path.c_str()), Z_OK);
    ZTEST_CHECK(zi_replay_active());
    ZTEST_CHECK_EQ(zi_replay_frames_left(), 300);
    ZiReplayInfo info;
    ZTEST_CHECK_EQ(zi_replay_info(&info), Z_OK);
    ZTEST_CHECK_STR(info.game_id, "x1");
    ZTEST_CHECK_EQ(info.rate_millihertz, 29970);
    ZTEST_CHECK_STR(info.start_state, "new game");
    ZTEST_CHECK_EQ(info.frames, 300);
    int mismatches = 0;
    for (int frame = 0; frame < 300; frame++) {
        event(ZP_EVENT_KEY_DOWN, 29); /* live input is ignored during a replay */
        zi_frame_advance();
        zi_pad_poll(0, &s);
        mismatches += s.buttons != recorded[static_cast<size_t>(frame)].buttons ||
                      std::memcmp(s.sticks, recorded[static_cast<size_t>(frame)].sticks, 4) != 0 ||
                      s.connected != recorded[static_cast<size_t>(frame)].connected;
    }
    ZTEST_CHECK_EQ(mismatches, 0);
    ZTEST_CHECK(!zi_replay_active());
    /* After the replay the devices are live again. */
    zi_frame_advance();
    zi_pad_poll(0, &s);
    ZTEST_CHECK(s.buttons & ZI_CROSS);

    /* A recording cut inside its last frame record is refused. */
    {
        std::FILE *f = std::fopen(path.c_str(), "rb");
        std::vector<char> whole(1 << 20);
        whole.resize(std::fread(whole.data(), 1, whole.size(), f));
        std::fclose(f);
        f = std::fopen(path.c_str(), "wb");
        std::fwrite(whole.data(), 1, whole.size() - 5, f);
        std::fclose(f);
        ZTEST_CHECK_EQ(zi_replay_start(path.c_str()), Z_ERROR_CORRUPT);
        ZTEST_CHECK(!zi_replay_active());
    }
    ZTEST_CHECK_EQ(zi_replay_start("/nonexistent/file.zrec"), Z_ERROR_NOT_FOUND);
    {
        std::FILE *f = std::fopen(path.c_str(), "wb");
        std::fputs("not a recording", f);
        std::fclose(f);
        ZTEST_CHECK_EQ(zi_replay_start(path.c_str()), Z_ERROR_FORMAT);
    }
    std::remove(path.c_str());
    check_button_symbols(path);
    check_player_index_ordering();
    zi_shutdown();
    ZTEST_END();
}
