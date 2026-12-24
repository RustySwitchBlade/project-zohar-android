#include "zohar/zi.h"

#include "zohar/zlog.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

/* Scancodes and gamepad codes of the platform library, by their numbers. */
enum {
    KEY_A = 4,
    KEY_C = 6,
    KEY_D = 7,
    KEY_E = 8,
    KEY_F = 9,
    KEY_I = 12,
    KEY_J = 13,
    KEY_K = 14,
    KEY_L = 15,
    KEY_Q = 20,
    KEY_R = 21,
    KEY_S = 22,
    KEY_V = 25,
    KEY_W = 26,
    KEY_X = 27,
    KEY_Z = 29,
    KEY_1 = 30,
    KEY_3 = 32,
    KEY_RETURN = 40,
    KEY_ESCAPE = 41,
    KEY_BACKSPACE = 42,
    KEY_RIGHT = 79,
    KEY_LEFT = 80,
    KEY_DOWN = 81,
    KEY_UP = 82,
};
enum {
    PAD_SOUTH = 0,
    PAD_EAST = 1,
    PAD_WEST = 2,
    PAD_NORTH = 3,
    PAD_BACK = 4,
    PAD_START = 6,
    PAD_LEFT_STICK = 7,
    PAD_RIGHT_STICK = 8,
    PAD_LEFT_SHOULDER = 9,
    PAD_RIGHT_SHOULDER = 10,
    PAD_DPAD_UP = 11,
    PAD_DPAD_DOWN = 12,
    PAD_DPAD_LEFT = 13,
    PAD_DPAD_RIGHT = 14,
};
enum {
    AXIS_LEFT_X = 0,
    AXIS_LEFT_Y = 1,
    AXIS_RIGHT_X = 2,
    AXIS_RIGHT_Y = 3,
    AXIS_LEFT_TRIGGER = 4,
    AXIS_RIGHT_TRIGGER = 5
};

const int kAxisCount = 6;
const int kPadButtonCount = 26;
const int kAxisFull = 32767;
const int kCaptureTravel = 16384;    /* an axis pushed half way is a press for a capture */
const uint32_t kMagic = 0x3143525Au; /* "ZRC1" */
const uint32_t kVersion = 1;
const size_t kHeaderSize = 4 + 4 + 8 + 4 + 64;
const ZiTuning kDefaultTuning = {0, 50, 100, 0, 0, 0, 0};
const int kDefaultTurboFrames = 2;

/* The console pad's controls, in the order a remapping screen lists them. */
const ZiAction kConsoleActions[] = {
    {"cross", 14},
    {"circle", 13},
    {"square", 15},
    {"triangle", 12},
    {"up", 4},
    {"down", 6},
    {"left", 7},
    {"right", 5},
    {"l1", 10},
    {"r1", 11},
    {"l2", 8},
    {"r2", 9},
    {"l3", 1},
    {"r3", 2},
    {"start", 3},
    {"select", 0},
    {"left_stick_left", ZI_CONTROL_LEFT_STICK_LEFT},
    {"left_stick_right", ZI_CONTROL_LEFT_STICK_RIGHT},
    {"left_stick_up", ZI_CONTROL_LEFT_STICK_UP},
    {"left_stick_down", ZI_CONTROL_LEFT_STICK_DOWN},
    {"right_stick_left", ZI_CONTROL_RIGHT_STICK_LEFT},
    {"right_stick_right", ZI_CONTROL_RIGHT_STICK_RIGHT},
    {"right_stick_up", ZI_CONTROL_RIGHT_STICK_UP},
    {"right_stick_down", ZI_CONTROL_RIGHT_STICK_DOWN},
};
const int kConsoleActionCount = static_cast<int>(sizeof(kConsoleActions) / sizeof(kConsoleActions[0]));

/* Names of the platform library's scancodes (USB usage ids) in the settings file. */
struct KeyName {
    uint16_t code;
    const char *name;
};
const KeyName kKeyNames[] = {
    {40, "Return"},      {41, "Escape"},       {42, "Backspace"},      {43, "Tab"},          {44, "Space"},
    {45, "Minus"},       {46, "Equals"},       {47, "LeftBracket"},    {48, "RightBracket"}, {49, "Backslash"},
    {51, "Semicolon"},   {52, "Apostrophe"},   {53, "Grave"},          {54, "Comma"},        {55, "Period"},
    {56, "Slash"},       {57, "CapsLock"},     {70, "PrintScreen"},    {71, "ScrollLock"},   {72, "Pause"},
    {73, "Insert"},      {74, "Home"},         {75, "PageUp"},         {76, "Delete"},       {77, "End"},
    {78, "PageDown"},    {79, "Right"},        {80, "Left"},           {81, "Down"},         {82, "Up"},
    {83, "NumLock"},     {84, "KeypadDivide"}, {85, "KeypadMultiply"}, {86, "KeypadMinus"},  {87, "KeypadPlus"},
    {88, "KeypadEnter"}, {99, "KeypadPeriod"}, {224, "LeftCtrl"},      {225, "LeftShift"},   {226, "LeftAlt"},
    {227, "LeftGui"},    {228, "RightCtrl"},   {229, "RightShift"},    {230, "RightAlt"},    {231, "RightGui"},
};
const char *const kPadButtonNames[kPadButtonCount] = {
    "south",        "east",          "west",     "north",  "back",   "guide",   "start", "leftstick",    "rightstick",
    "leftshoulder", "rightshoulder", "dpup",     "dpdown", "dpleft", "dpright", "misc1", "rightpaddle1", "leftpaddle1",
    "rightpaddle2", "leftpaddle2",   "touchpad", "misc2",  "misc3",  "misc4",   "misc5", "misc6"};
const char *const kAxisNames[kAxisCount] = {"leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger"};
const char *const kMouseNames[6] = {nullptr, "left", "middle", "right", "x1", "x2"};
const char *const kWheelNames[4] = {"wheelup", "wheeldown", "wheelleft", "wheelright"};

int bit_index(int mask) {
    int index = 0;
    while (mask > 1) {
        mask >>= 1;
        index++;
    }
    return index;
}

constexpr size_t kKeyBitsetSize = 512;
constexpr size_t kMouseBitsetSize = 64;
constexpr size_t kPadButtonBitsetSize = 64;

struct Profile {
    std::vector<ZiBinding> bindings;
    ZiTuning tuning = kDefaultTuning;
};

struct Gamepad {
    int device = -1;
    int family = ZI_FAMILY_GENERIC;
    int player_index = -1; /* platform player slot (0 = player 1), -1 when unknown */
    std::string model;
    int port = -1;
    std::bitset<kPadButtonBitsetSize> buttons;
    int axes[kAxisCount] = {};
    const Profile *profile = nullptr;
};

struct Port {
    std::string rule = "auto";
    uint8_t motors[2] = {};
    uint64_t rumble_ns = 0; /* when the motors were last sent to the devices */
    ZiPadState latched = {};
};

struct Capture {
    int state = ZI_CAPTURE_IDLE;
    std::string profile;
    uint64_t deadline = 0;
    ZiBinding found = {};
    int flags = 0;
    /* A combination's first source, held while the capture waits for a second one. */
    bool pending = false;
    ZiBinding first = {};
    int first_device = -1; /* the gamepad that pressed it, -1 for the keyboard and mouse */
};

/* What a binding in a mode remembers between logic frames. */
struct ModeState {
    bool prev = false;      /* the source was pressed at the last latch */
    bool on = false;        /* toggle: the control is switched on */
    uint32_t frames = 0;    /* turbo: logic frames the source has been held */
};

struct State {
    std::mutex mutex;
    Port ports[ZI_PORTS];
    std::vector<Gamepad> pads; /* in the order they connected */
    std::map<std::string, Profile> profiles;
    const Profile *keyboard_profile = nullptr;
    const Profile *gamepad_profile = nullptr;
    std::map<uint64_t, ModeState> modes; /* by pad, device and binding, cleared when a profile changes */
    const ZiAction *actions = kConsoleActions;
    int action_count = kConsoleActionCount;
    int keyboard_port = 0;
    std::bitset<kKeyBitsetSize> keys;
    std::bitset<kMouseBitsetSize> mouse_buttons;
    int wheel[4] = {}; /* turns since the last latch */
    Capture capture;
    bool blocked = false;
    uint64_t frames = 0;
    std::vector<uint32_t> anchors;
    std::FILE *record = nullptr;
    std::vector<uint8_t> replay;
    size_t replay_pos = 0;
    bool replaying = false;
    bool replay_info_valid = false;
    ZiReplayInfo replay_info = {};
    /* Button symbols (zi_button_symbols): the setting, and whether auto follows the devices. */
    int symbols_choice = ZI_SYMBOLS_AUTO;
    bool symbols_follow = true;
};

State g;
/* The answer of zi_button_symbols, worked out under the mutex whenever something it depends on
 * changes, so that reading it takes no lock. */
std::atomic<int> g_symbols{ZI_SYMBOLS_ORIGINAL};
/* Whether Cross and Circle (or Xbox A and B) are swapped in-game (zi_swap_confirm). */
std::atomic<bool> g_swap_confirm{false};

ZiPadState rest_state(bool connected) {
    ZiPadState s = {};
    s.sticks[0] = s.sticks[1] = s.sticks[2] = s.sticks[3] = 128;
    s.connected = connected ? 1 : 0;
    s.kind = connected ? ZI_KIND_ANALOG : ZI_KIND_NONE;
    return s;
}

/* How far a source is pushed: 0 to 32767. */
int amount_of(int source, int code, const Gamepad *pad) {
    switch (source) {
    case ZI_SOURCE_KEY:
        return !pad && code >= 0 && static_cast<size_t>(code) < kKeyBitsetSize &&
                       g.keys.test(static_cast<size_t>(code))
                   ? kAxisFull
                   : 0;
    case ZI_SOURCE_MOUSE_BUTTON:
        return !pad && code >= 0 && static_cast<size_t>(code) < kMouseBitsetSize &&
                       g.mouse_buttons.test(static_cast<size_t>(code))
                   ? kAxisFull
                   : 0;
    case ZI_SOURCE_MOUSE_WHEEL: return !pad && code >= 0 && code < 4 && g.wheel[code] > 0 ? kAxisFull : 0;
    case ZI_SOURCE_PAD_BUTTON:
        return pad && code >= 0 && static_cast<size_t>(code) < kPadButtonBitsetSize &&
                       pad->buttons.test(static_cast<size_t>(code))
                   ? kAxisFull
                   : 0;
    case ZI_SOURCE_PAD_AXIS_PLUS: return pad && code >= 0 && code < kAxisCount ? std::clamp(pad->axes[code], 0, kAxisFull) : 0;
    case ZI_SOURCE_PAD_AXIS_MINUS: return pad && code >= 0 && code < kAxisCount ? std::clamp(-pad->axes[code], 0, kAxisFull) : 0;
    default: return 0;
    }
}

bool is_axis_source(int source) {
    return source == ZI_SOURCE_PAD_AXIS_PLUS || source == ZI_SOURCE_PAD_AXIS_MINUS;
}

void refresh_profile_cache() {
    auto kb = g.profiles.find(ZI_PROFILE_KEYBOARD);
    auto gp = g.profiles.find(ZI_PROFILE_GAMEPAD);
    g.keyboard_profile = kb != g.profiles.end() ? &kb->second : nullptr;
    g.gamepad_profile = gp != g.profiles.end() ? &gp->second : nullptr;
    for (Gamepad &pad : g.pads) {
        auto it = g.profiles.find(pad.model);
        pad.profile = it != g.profiles.end() ? &it->second : g.gamepad_profile;
    }
}

const Profile &profile_of(const Gamepad *pad) {
    if (pad) {
        if (pad->profile)
            return *pad->profile;
        if (g.gamepad_profile)
            return *g.gamepad_profile;
    } else if (g.keyboard_profile) {
        return *g.keyboard_profile;
    }
    auto it = g.profiles.find(pad ? pad->model : std::string(ZI_PROFILE_KEYBOARD));
    if (it == g.profiles.end())
        it = g.profiles.find(ZI_PROFILE_GAMEPAD);
    return it->second;
}

/* The stick directions of the left stick are controls 16 to 19, of the right stick 20 to 23: left,
 * right, up, down of each. */
int swapped_stick(int control) {
    if (control >= ZI_CONTROL_LEFT_STICK_LEFT && control < ZI_CONTROL_RIGHT_STICK_LEFT)
        return control + 4;
    if (control >= ZI_CONTROL_RIGHT_STICK_LEFT && control < ZI_CONTROL_COUNT)
        return control - 4;
    return control;
}

uint64_t mode_key(int port, const Gamepad *pad, size_t index) {
    return (static_cast<uint64_t>(port) << 56) | ((static_cast<uint64_t>(pad ? pad->device + 1 : 0) & 0xffffff) << 32) |
           index;
}

/* Adds what a device's profile makes of its sources to the pressed buttons and the stick amounts.
 * Bindings in a mode keep their state between latches: it moves only when advance is set, at the
 * latch of a logic frame, and a refresh in between only reads it. */
void evaluate(int port, const Gamepad *pad, uint16_t &buttons, int amount[ZI_CONTROL_COUNT], bool advance) {
    const Profile &profile = profile_of(pad);
    const ZiTuning &tuning = profile.tuning;
    int stick[ZI_CONTROL_COUNT] = {};   /* the stick directions, before they join the pad's */
    int raw_axis[ZI_CONTROL_COUNT] = {}; /* an axis on a round stick, before its dead zone */
    for (size_t i = 0; i < profile.bindings.size(); i++) {
        const ZiBinding &b = profile.bindings[i];
        if (b.control >= ZI_CONTROL_COUNT)
            continue;
        const int control = tuning.swap_sticks ? swapped_stick(b.control) : b.control;
        int raw = amount_of(b.source, b.code, pad);
        bool axis = is_axis_source(b.source);
        if (raw > 0 && b.source2) {
            /* A combination presses only while its other source is held too. */
            int second = amount_of(b.source2, b.code2, pad);
            if (is_axis_source(b.source2) ? second * 100 < tuning.threshold * kAxisFull : second <= 0)
                raw = 0;
        }
        if (b.mode != ZI_MODE_HELD && b.mode < ZI_MODE_COUNT) {
            int threshold = b.threshold ? b.threshold : tuning.threshold;
            bool pressed = raw > 0 && (!axis || raw * 100 >= threshold * kAxisFull);
            ModeState &state = g.modes[mode_key(port, pad, i)];
            bool on;
            if (b.mode == ZI_MODE_TOGGLE) {
                if (advance && pressed && !state.prev)
                    state.on = !state.on;
                on = state.on;
            } else {
                if (advance)
                    state.frames = pressed ? state.frames + 1 : 0;
                int half = tuning.turbo_frames ? tuning.turbo_frames : kDefaultTurboFrames;
                uint32_t n = state.frames ? state.frames - 1 : 0;
                on = pressed && (n / static_cast<uint32_t>(half)) % 2 == 0;
            }
            if (advance)
                state.prev = pressed;
            raw = on ? kAxisFull : 0;
            axis = false; /* what it gives is a press, whatever the source was */
        }
        if (raw == 0)
            continue;
        if (control < 16) {
            int threshold = b.threshold ? b.threshold : tuning.threshold;
            if (!axis || raw * 100 >= threshold * kAxisFull)
                buttons |= static_cast<uint16_t>(1u << control);
            continue;
        }
        int value = raw; /* a digital source drives the stick fully */
        if (axis) {
            const int round = control < ZI_CONTROL_RIGHT_STICK_LEFT ? ZI_ROUND_LEFT : ZI_ROUND_RIGHT;
            if (tuning.round_sticks & round) {
                raw_axis[control] = std::max(raw_axis[control], raw);
                continue;
            }
            int dead_zone = b.dead_zone ? b.dead_zone : tuning.dead_zone;
            int dead = dead_zone * kAxisFull / 100;
            value = raw <= dead ? 0 : (raw - dead) * kAxisFull / (kAxisFull - dead);
            value = std::min(kAxisFull, value * tuning.stick_sensitivity / 100);
        }
        stick[control] = std::max(stick[control], value);
    }
    /* A round stick: the dead zone and the sensitivity act on the length of the push of both axes. */
    for (int s = 0; s < 2; s++) {
        const int first = ZI_CONTROL_LEFT_STICK_LEFT + 4 * s;
        if (!(tuning.round_sticks & (s == 0 ? ZI_ROUND_LEFT : ZI_ROUND_RIGHT)))
            continue;
        double x = raw_axis[first + 1] - raw_axis[first], y = raw_axis[first + 3] - raw_axis[first + 2];
        double length = std::sqrt(x * x + y * y);
        double dead = tuning.dead_zone * kAxisFull / 100.0;
        if (length <= dead || length <= 0.0)
            continue;
        double scale = (length - dead) / (kAxisFull - dead) * tuning.stick_sensitivity / 100.0 * kAxisFull / length;
        x = std::clamp(x * scale, -static_cast<double>(kAxisFull), static_cast<double>(kAxisFull));
        y = std::clamp(y * scale, -static_cast<double>(kAxisFull), static_cast<double>(kAxisFull));
        stick[first] = std::max(stick[first], x < 0 ? static_cast<int>(-x) : 0);
        stick[first + 1] = std::max(stick[first + 1], x > 0 ? static_cast<int>(x) : 0);
        stick[first + 2] = std::max(stick[first + 2], y < 0 ? static_cast<int>(-y) : 0);
        stick[first + 3] = std::max(stick[first + 3], y > 0 ? static_cast<int>(y) : 0);
    }
    /* An inverted axis swaps its two directions. */
    static const struct {
        int bit, first;
    } kAxes[] = {{ZI_INVERT_RIGHT_X, ZI_CONTROL_RIGHT_STICK_LEFT}, {ZI_INVERT_RIGHT_Y, ZI_CONTROL_RIGHT_STICK_UP},
                 {ZI_INVERT_LEFT_X, ZI_CONTROL_LEFT_STICK_LEFT},   {ZI_INVERT_LEFT_Y, ZI_CONTROL_LEFT_STICK_UP}};
    for (const auto &a : kAxes) {
        if (tuning.invert & a.bit)
            std::swap(stick[a.first], stick[a.first + 1]);
    }
    for (int c = ZI_CONTROL_LEFT_STICK_LEFT; c < ZI_CONTROL_COUNT; c++)
        amount[c] = std::max(amount[c], stick[c]);
}

/* A stick axis on the console's range: 0 fully one way, 128 at rest, 255 fully the other way. */
uint8_t stick_byte(int negative, int positive) {
    int v = std::clamp(positive - negative, -kAxisFull, kAxisFull);
    return static_cast<uint8_t>((128 * 2 * kAxisFull + v * 255) / (2 * kAxisFull));
}

ZiPadState compute(int index, bool advance) {
    bool keyboard = g.keyboard_port == index;
    bool any_pad = false;
    for (const Gamepad &pad : g.pads)
        any_pad |= pad.port == index;
    ZiPadState s = rest_state(keyboard || any_pad);
    if (g.blocked)
        return s;
    int amount[ZI_CONTROL_COUNT] = {};
    if (keyboard)
        evaluate(index, nullptr, s.buttons, amount, advance);
    for (const Gamepad &pad : g.pads) {
        if (pad.port == index)
            evaluate(index, &pad, s.buttons, amount, advance);
    }
    s.sticks[0] = stick_byte(amount[ZI_CONTROL_RIGHT_STICK_LEFT], amount[ZI_CONTROL_RIGHT_STICK_RIGHT]);
    s.sticks[1] = stick_byte(amount[ZI_CONTROL_RIGHT_STICK_UP], amount[ZI_CONTROL_RIGHT_STICK_DOWN]);
    s.sticks[2] = stick_byte(amount[ZI_CONTROL_LEFT_STICK_LEFT], amount[ZI_CONTROL_LEFT_STICK_RIGHT]);
    s.sticks[3] = stick_byte(amount[ZI_CONTROL_LEFT_STICK_UP], amount[ZI_CONTROL_LEFT_STICK_DOWN]);
    return s;
}

const uint32_t kRumbleMs = 1000;
const uint64_t kRumbleRenewNs = 500000000;

void apply_rumble(int index) {
    const Port &port = g.ports[index];
    for (const Gamepad &pad : g.pads) {
        if (pad.port != index)
            continue;
        /* The small motor is the high-frequency one. The effect is renewed while it lasts (zi_pad_rumble). */
        zp_gamepad_rumble(pad.device, static_cast<uint16_t>(port.motors[1] * 257),
                          static_cast<uint16_t>(port.motors[0] * 257), port.motors[0] || port.motors[1] ? kRumbleMs : 0);
    }
}

Gamepad *pad_on_port(int index) {
    for (Gamepad &other : g.pads) {
        if (other.port == index)
            return &other;
    }
    return nullptr;
}

/* Whether candidate should take port from current based on platform player indices (e.g. Steam
 * Input virtual gamepad slots or XInput user indices). Exact match for port wins first, then a
 * strictly lower known player index. Never displaces an exact match or breaks ties. */
bool better_for_port(const Gamepad &candidate, const Gamepad &current, int port) {
    if (current.player_index == port)
        return false;
    if (candidate.player_index == port)
        return true;
    return candidate.player_index >= 0 && current.player_index >= 0 && candidate.player_index < current.player_index;
}

/* Gives a gamepad without a pad the best matching pad: first a pad whose rule names its model,
 * else an "auto" pad. When a pad is held by a gamepad with a worse platform player index, the
 * better match takes it and the displaced gamepad is placed again. */
void place(Gamepad *pad) {
    for (int step = 0; pad && pad->port < 0 && step <= ZI_PORTS * 2; step++) {
        Gamepad *displaced = nullptr;
        for (int pass = 0; pass < 2 && pad->port < 0; pass++) {
            for (int i = 0; i < ZI_PORTS; i++) {
                const std::string &rule = g.ports[i].rule;
                const bool takes = pass == 0 ? (!pad->model.empty() && rule == pad->model) : rule == "auto";
                if (!takes)
                    continue;
                Gamepad *current = pad_on_port(i);
                if (!current) {
                    pad->port = i;
                    break;
                }
                if (better_for_port(*pad, *current, i)) {
                    if (g.ports[i].motors[0] || g.ports[i].motors[1])
                        zp_gamepad_rumble(current->device, 0, 0, 0);
                    current->port = -1;
                    pad->port = i;
                    displaced = current;
                    break;
                }
            }
        }
        pad = displaced;
    }
}

void place_unassigned() {
    for (Gamepad &pad : g.pads) {
        if (pad.port < 0)
            place(&pad);
    }
}

Gamepad *find_pad(int device) {
    for (Gamepad &pad : g.pads) {
        if (pad.device == device)
            return &pad;
    }
    return nullptr;
}

/* A capture takes a source of its profile's kind of device. */
bool capture_takes(const Gamepad *pad) {
    if (g.capture.state != ZI_CAPTURE_WAITING)
        return false;
    if (g.capture.profile == ZI_PROFILE_ANY)
        return true;
    if (!pad)
        return g.capture.profile == ZI_PROFILE_KEYBOARD;
    return g.capture.profile == ZI_PROFILE_GAMEPAD || g.capture.profile == pad->model;
}

/* A source was pressed for the capture: the end of it, or the first half of a combination. device is
 * the gamepad that pressed it, -1 for the keyboard and mouse. */
void capture_found(int source, int code, int device) {
    Capture &c = g.capture;
    c.found.source2 = 0;
    c.found.code2 = 0;
    if (c.flags & ZI_CAPTURE_COMBINATION) {
        if (!c.pending && source != ZI_SOURCE_MOUSE_WHEEL) {
            c.pending = true;
            c.first.source = static_cast<uint8_t>(source);
            c.first.code = static_cast<uint16_t>(code);
            c.first_device = device;
            return;
        }
        if (c.pending) {
            /* The second source must come from the same device, and be another one. */
            if (device != c.first_device || (source == c.first.source && code == c.first.code))
                return;
            c.found.source2 = c.first.source;
            c.found.code2 = c.first.code;
        }
    }
    c.found.source = static_cast<uint8_t>(source);
    c.found.code = static_cast<uint16_t>(code);
    c.state = ZI_CAPTURE_DONE;
}

/* Whether the first source of a combination is still held. */
bool capture_first_held(const Capture &c) {
    const Gamepad *pad = c.first_device >= 0 ? find_pad(c.first_device) : nullptr;
    if (c.first_device >= 0 && !pad)
        return false;
    int amount = amount_of(c.first.source, c.first.code, pad);
    return is_axis_source(c.first.source) ? amount >= kCaptureTravel / 2 : amount > 0;
}

void set_builtin_profiles() {
    g.profiles.clear();
    Profile keyboard, gamepad;
    keyboard.bindings.resize(ZI_MAX_BINDINGS);
    keyboard.bindings.resize(
        static_cast<size_t>(zi_profile_defaults(true, keyboard.bindings.data(), ZI_MAX_BINDINGS, &keyboard.tuning)));
    gamepad.bindings.resize(ZI_MAX_BINDINGS);
    gamepad.bindings.resize(
        static_cast<size_t>(zi_profile_defaults(false, gamepad.bindings.data(), ZI_MAX_BINDINGS, &gamepad.tuning)));
    g.profiles[ZI_PROFILE_KEYBOARD] = keyboard;
    g.profiles[ZI_PROFILE_GAMEPAD] = gamepad;
    refresh_profile_cache();
}

void pack_state(const ZiPadState &s, uint8_t out[16]) {
    out[0] = static_cast<uint8_t>(s.buttons);
    out[1] = static_cast<uint8_t>(s.buttons >> 8);
    std::memcpy(out + 2, s.sticks, 4);
    std::memcpy(out + 6, s.pressure, 8);
    out[14] = s.connected;
    out[15] = s.kind;
}

void unpack_state(const uint8_t in[16], ZiPadState &s) {
    s.buttons = static_cast<uint16_t>(in[0] | (in[1] << 8));
    std::memcpy(s.sticks, in + 2, 4);
    std::memcpy(s.pressure, in + 6, 8);
    s.connected = in[14];
    s.kind = in[15];
}

/* ---- Text form ---- */

void append(std::string &out, const char *text) {
    out += text;
}

std::string source_text_one(const ZiBinding &b) {
    char number[48];
    std::string out;
    switch (b.source) {
    case ZI_SOURCE_KEY: {
        out = "key:";
        if (b.code >= 4 && b.code <= 29) {
            out += static_cast<char>('A' + b.code - 4);
            return out;
        }
        if (b.code >= 30 && b.code <= 39) {
            out += static_cast<char>(b.code == 39 ? '0' : '1' + b.code - 30);
            return out;
        }
        if (b.code >= 58 && b.code <= 69) {
            std::snprintf(number, sizeof(number), "F%d", b.code - 57);
            return out + number;
        }
        if (b.code >= 89 && b.code <= 98) {
            std::snprintf(number, sizeof(number), "Keypad%d", b.code == 98 ? 0 : b.code - 88);
            return out + number;
        }
        for (const KeyName &k : kKeyNames) {
            if (k.code == b.code)
                return out + k.name;
        }
        std::snprintf(number, sizeof(number), "%u", b.code);
        return out + number;
    }
    case ZI_SOURCE_MOUSE_BUTTON:
        if (b.code >= 1 && b.code <= 5)
            return std::string("mouse:") + kMouseNames[b.code];
        std::snprintf(number, sizeof(number), "mouse:%u", b.code);
        return number;
    case ZI_SOURCE_MOUSE_WHEEL: return std::string("mouse:") + (b.code < 4 ? kWheelNames[b.code] : "wheel?");
    case ZI_SOURCE_PAD_BUTTON:
        if (b.code < kPadButtonCount)
            return std::string("pad:") + kPadButtonNames[b.code];
        std::snprintf(number, sizeof(number), "pad:%u", b.code);
        return number;
    case ZI_SOURCE_PAD_AXIS_PLUS:
    case ZI_SOURCE_PAD_AXIS_MINUS: {
        out = "axis:";
        if (b.code < kAxisCount)
            out += kAxisNames[b.code];
        else
            out += std::to_string(b.code);
        out += b.source == ZI_SOURCE_PAD_AXIS_PLUS ? "+" : "-";
        if (b.threshold) {
            std::snprintf(number, sizeof(number), "/threshold=%u", b.threshold);
            append(out, number);
        }
        if (b.dead_zone) {
            std::snprintf(number, sizeof(number), "/dead_zone=%u", b.dead_zone);
            append(out, number);
        }
        return out;
    }
    default: return "?";
    }
}

const char *const kModeNames[ZI_MODE_COUNT] = {"", "/toggle", "/turbo"};

/* A source with what the binding adds to it: the key held with it, and its mode. */
std::string source_text(const ZiBinding &b) {
    std::string out;
    if (b.source2) {
        ZiBinding held = {};
        held.source = b.source2;
        held.code = b.code2;
        out = source_text_one(held) + "&";
    }
    out += source_text_one(b);
    if (b.mode > 0 && b.mode < ZI_MODE_COUNT)
        out += kModeNames[b.mode];
    return out;
}

/* A whole decimal number from text, -1 when it is not one. */
long parse_number(const std::string &text) {
    if (text.empty() || text.size() > 6)
        return -1;
    for (char c : text) {
        if (c < '0' || c > '9')
            return -1;
    }
    return std::strtol(text.c_str(), nullptr, 10);
}

bool parse_source_one(const std::string &token, ZiBinding &b) {
    size_t colon = token.find(':');
    if (colon == std::string::npos)
        return false;
    std::string kind = token.substr(0, colon), name = token.substr(colon + 1);
    b.threshold = b.dead_zone = 0;
    if (kind == "key") {
        b.source = ZI_SOURCE_KEY;
        if (name.size() == 1 && name[0] >= 'A' && name[0] <= 'Z') {
            b.code = static_cast<uint16_t>(4 + name[0] - 'A');
            return true;
        }
        if (name.size() == 1 && name[0] >= '0' && name[0] <= '9') {
            b.code = static_cast<uint16_t>(name[0] == '0' ? 39 : 30 + name[0] - '1');
            return true;
        }
        if (name.size() >= 2 && name[0] == 'F') {
            long n = parse_number(name.substr(1));
            if (n >= 1 && n <= 12) {
                b.code = static_cast<uint16_t>(57 + n);
                return true;
            }
        }
        if (name.size() == 7 && name.compare(0, 6, "Keypad") == 0 && name[6] >= '0' && name[6] <= '9') {
            b.code = static_cast<uint16_t>(name[6] == '0' ? 98 : 88 + name[6] - '0');
            return true;
        }
        for (const KeyName &k : kKeyNames) {
            if (name == k.name) {
                b.code = k.code;
                return true;
            }
        }
        long n = parse_number(name);
        if (n > 0 && n < 512) {
            b.code = static_cast<uint16_t>(n);
            return true;
        }
        return false;
    }
    if (kind == "mouse") {
        for (int i = 1; i <= 5; i++) {
            if (name == kMouseNames[i]) {
                b.source = ZI_SOURCE_MOUSE_BUTTON;
                b.code = static_cast<uint16_t>(i);
                return true;
            }
        }
        for (int i = 0; i < 4; i++) {
            if (name == kWheelNames[i]) {
                b.source = ZI_SOURCE_MOUSE_WHEEL;
                b.code = static_cast<uint16_t>(i);
                return true;
            }
        }
        long n = parse_number(name);
        if (n >= 1 && n < 32) {
            b.source = ZI_SOURCE_MOUSE_BUTTON;
            b.code = static_cast<uint16_t>(n);
            return true;
        }
        return false;
    }
    if (kind == "pad") {
        b.source = ZI_SOURCE_PAD_BUTTON;
        for (int i = 0; i < kPadButtonCount; i++) {
            if (name == kPadButtonNames[i]) {
                b.code = static_cast<uint16_t>(i);
                return true;
            }
        }
        long n = parse_number(name);
        if (n >= 0 && n < 64) {
            b.code = static_cast<uint16_t>(n);
            return true;
        }
        return false;
    }
    if (kind == "axis") {
        /* AXIS+ or AXIS-, then /threshold=N and /dead_zone=N in any order. */
        size_t slash = name.find('/');
        std::string axis = name.substr(0, slash);
        if (axis.size() < 2 || (axis.back() != '+' && axis.back() != '-'))
            return false;
        b.source = axis.back() == '+' ? ZI_SOURCE_PAD_AXIS_PLUS : ZI_SOURCE_PAD_AXIS_MINUS;
        axis.pop_back();
        int code = -1;
        for (int i = 0; i < kAxisCount; i++) {
            if (axis == kAxisNames[i])
                code = i;
        }
        if (code < 0)
            return false;
        b.code = static_cast<uint16_t>(code);
        while (slash != std::string::npos) {
            size_t next = name.find('/', slash + 1);
            std::string option =
                name.substr(slash + 1, next == std::string::npos ? std::string::npos : next - slash - 1);
            size_t eq = option.find('=');
            long value = eq == std::string::npos ? -1 : parse_number(option.substr(eq + 1));
            std::string key = option.substr(0, eq);
            if (key == "threshold" && value >= 1 && value <= 100)
                b.threshold = static_cast<uint8_t>(value);
            else if (key == "dead_zone" && value >= 1 && value <= 90)
                b.dead_zone = static_cast<uint8_t>(value);
            else
                return false;
            slash = next;
        }
        return true;
    }
    return false;
}

/* A source as written in the settings file: "SOURCE", "HELD&SOURCE" for a combination, and a mode as
 * "/toggle" or "/turbo" at the end. The control of b is kept. */
bool parse_source(const std::string &text, ZiBinding &b) {
    std::string token = text;
    int mode = ZI_MODE_HELD;
    for (int m = 1; m < ZI_MODE_COUNT; m++) {
        size_t n = std::strlen(kModeNames[m]);
        if (token.size() > n && token.compare(token.size() - n, n, kModeNames[m]) == 0) {
            mode = m;
            token.erase(token.size() - n);
            break;
        }
    }
    size_t amp = token.find('&');
    ZiBinding held = {};
    if (amp != std::string::npos) {
        if (token.find('&', amp + 1) != std::string::npos || !parse_source_one(token.substr(0, amp), held) ||
            held.source == ZI_SOURCE_MOUSE_WHEEL)
            return false;
        token.erase(0, amp + 1);
    }
    ZiBinding parsed = b;
    if (!parse_source_one(token, parsed))
        return false;
    parsed.mode = static_cast<uint8_t>(mode);
    parsed.source2 = amp == std::string::npos ? 0 : held.source;
    parsed.code2 = amp == std::string::npos ? 0 : held.code;
    b = parsed;
    return true;
}

const ZiAction *action_named(const std::string &name) {
    for (int i = 0; i < g.action_count; i++) {
        if (name == g.actions[i].name)
            return &g.actions[i];
    }
    for (const ZiAction &a : kConsoleActions) {
        if (name == a.name)
            return &a;
    }
    return nullptr;
}

const char *control_name(int control) {
    for (int i = 0; i < g.action_count; i++) {
        if (g.actions[i].control == control)
            return g.actions[i].name;
    }
    for (const ZiAction &a : kConsoleActions) {
        if (a.control == control)
            return a.name;
    }
    return nullptr;
}

size_t copy_out(const std::string &text, char *out, size_t size) {
    if (out && size > 0)
        std::snprintf(out, size, "%s", text.c_str());
    return text.size();
}

bool source_valid(int source, int code, bool keyboard) {
    switch (source) {
    case ZI_SOURCE_KEY:
    case ZI_SOURCE_MOUSE_BUTTON: return keyboard;
    case ZI_SOURCE_MOUSE_WHEEL: return keyboard && code < 4;
    case ZI_SOURCE_PAD_BUTTON: return !keyboard;
    case ZI_SOURCE_PAD_AXIS_PLUS:
    case ZI_SOURCE_PAD_AXIS_MINUS: return !keyboard && code < kAxisCount;
    default: return false;
    }
}

bool binding_valid(const ZiBinding &b, bool keyboard) {
    if (b.control >= ZI_CONTROL_COUNT || b.threshold > 100 || b.dead_zone > 90 || b.mode >= ZI_MODE_COUNT)
        return false;
    if (b.source2 && (b.source2 == ZI_SOURCE_MOUSE_WHEEL || !source_valid(b.source2, b.code2, keyboard) ||
                      (b.source2 == b.source && b.code2 == b.code)))
        return false;
    return source_valid(b.source, b.code, keyboard);
}

/* ---- Button symbols ---- */

int symbols_of_family(int family) {
    return family == ZI_FAMILY_XBOX || family == ZI_FAMILY_GENERIC ? ZI_SYMBOLS_XBOX : ZI_SYMBOLS_ORIGINAL;
}

/* Works out the answer of zi_button_symbols again. Called with the mutex held after every change
 * that it depends on. */
void symbols_update() {
    int symbols = ZI_SYMBOLS_ORIGINAL;
    if (g.symbols_choice != ZI_SYMBOLS_AUTO) {
        symbols = g.symbols_choice;
    } else if (!g.replaying && g.symbols_follow) {
        /* The gamepad that drives pad 1 decides, whether or not the keyboard is used beside it. */
        for (const Gamepad &pad : g.pads) {
            if (pad.port == 0) {
                symbols = symbols_of_family(pad.family);
                break;
            }
        }
    }
    g_symbols.store(symbols, std::memory_order_relaxed);
}

} // namespace

int zi_profile_defaults(bool keyboard, ZiBinding *out, int max, ZiTuning *tuning) {
    std::vector<ZiBinding> b;
    auto button = [&](int mask, int source, int code) {
        b.push_back(
            {static_cast<uint8_t>(bit_index(mask)), static_cast<uint8_t>(source), static_cast<uint16_t>(code), 0, 0, 0, 0, 0});
    };
    auto control = [&](int control_id, int source, int code) {
        b.push_back(
            {static_cast<uint8_t>(control_id), static_cast<uint8_t>(source), static_cast<uint16_t>(code), 0, 0, 0, 0, 0});
    };
    if (!keyboard) {
        /* Gamepad: the layout by position, the console's cross where the platform's south button is. */
        button(ZI_CROSS, ZI_SOURCE_PAD_BUTTON, PAD_SOUTH);
        button(ZI_CIRCLE, ZI_SOURCE_PAD_BUTTON, PAD_EAST);
        button(ZI_SQUARE, ZI_SOURCE_PAD_BUTTON, PAD_WEST);
        button(ZI_TRIANGLE, ZI_SOURCE_PAD_BUTTON, PAD_NORTH);
        button(ZI_SELECT, ZI_SOURCE_PAD_BUTTON, PAD_BACK);
        button(ZI_START, ZI_SOURCE_PAD_BUTTON, PAD_START);
        button(ZI_L3, ZI_SOURCE_PAD_BUTTON, PAD_LEFT_STICK);
        button(ZI_R3, ZI_SOURCE_PAD_BUTTON, PAD_RIGHT_STICK);
        button(ZI_L1, ZI_SOURCE_PAD_BUTTON, PAD_LEFT_SHOULDER);
        button(ZI_R1, ZI_SOURCE_PAD_BUTTON, PAD_RIGHT_SHOULDER);
        button(ZI_L2, ZI_SOURCE_PAD_AXIS_PLUS, AXIS_LEFT_TRIGGER);
        button(ZI_R2, ZI_SOURCE_PAD_AXIS_PLUS, AXIS_RIGHT_TRIGGER);
        button(ZI_UP, ZI_SOURCE_PAD_BUTTON, PAD_DPAD_UP);
        button(ZI_DOWN, ZI_SOURCE_PAD_BUTTON, PAD_DPAD_DOWN);
        button(ZI_LEFT, ZI_SOURCE_PAD_BUTTON, PAD_DPAD_LEFT);
        button(ZI_RIGHT, ZI_SOURCE_PAD_BUTTON, PAD_DPAD_RIGHT);
        control(ZI_CONTROL_LEFT_STICK_LEFT, ZI_SOURCE_PAD_AXIS_MINUS, AXIS_LEFT_X);
        control(ZI_CONTROL_LEFT_STICK_RIGHT, ZI_SOURCE_PAD_AXIS_PLUS, AXIS_LEFT_X);
        control(ZI_CONTROL_LEFT_STICK_UP, ZI_SOURCE_PAD_AXIS_MINUS, AXIS_LEFT_Y);
        control(ZI_CONTROL_LEFT_STICK_DOWN, ZI_SOURCE_PAD_AXIS_PLUS, AXIS_LEFT_Y);
        control(ZI_CONTROL_RIGHT_STICK_LEFT, ZI_SOURCE_PAD_AXIS_MINUS, AXIS_RIGHT_X);
        control(ZI_CONTROL_RIGHT_STICK_RIGHT, ZI_SOURCE_PAD_AXIS_PLUS, AXIS_RIGHT_X);
        control(ZI_CONTROL_RIGHT_STICK_UP, ZI_SOURCE_PAD_AXIS_MINUS, AXIS_RIGHT_Y);
        control(ZI_CONTROL_RIGHT_STICK_DOWN, ZI_SOURCE_PAD_AXIS_PLUS, AXIS_RIGHT_Y);
    } else {
        /* Keyboard: arrows for the direction buttons, the four face buttons side by side on the
         * bottom row, four keys for each stick. The mouse is left for the launcher and overlay. */
        button(ZI_UP, ZI_SOURCE_KEY, KEY_UP);
        button(ZI_DOWN, ZI_SOURCE_KEY, KEY_DOWN);
        button(ZI_LEFT, ZI_SOURCE_KEY, KEY_LEFT);
        button(ZI_RIGHT, ZI_SOURCE_KEY, KEY_RIGHT);
        button(ZI_CROSS, ZI_SOURCE_KEY, KEY_Z);
        button(ZI_CIRCLE, ZI_SOURCE_KEY, KEY_X);
        button(ZI_SQUARE, ZI_SOURCE_KEY, KEY_C);
        button(ZI_TRIANGLE, ZI_SOURCE_KEY, KEY_V);
        button(ZI_START, ZI_SOURCE_KEY, KEY_RETURN);
        button(ZI_SELECT, ZI_SOURCE_KEY, KEY_BACKSPACE);
        button(ZI_L1, ZI_SOURCE_KEY, KEY_Q);
        button(ZI_R1, ZI_SOURCE_KEY, KEY_E);
        button(ZI_L2, ZI_SOURCE_KEY, KEY_1);
        button(ZI_R2, ZI_SOURCE_KEY, KEY_3);
        button(ZI_L3, ZI_SOURCE_KEY, KEY_R);
        button(ZI_R3, ZI_SOURCE_KEY, KEY_F);
        control(ZI_CONTROL_LEFT_STICK_LEFT, ZI_SOURCE_KEY, KEY_A);
        control(ZI_CONTROL_LEFT_STICK_RIGHT, ZI_SOURCE_KEY, KEY_D);
        control(ZI_CONTROL_LEFT_STICK_UP, ZI_SOURCE_KEY, KEY_W);
        control(ZI_CONTROL_LEFT_STICK_DOWN, ZI_SOURCE_KEY, KEY_S);
        control(ZI_CONTROL_RIGHT_STICK_LEFT, ZI_SOURCE_KEY, KEY_J);
        control(ZI_CONTROL_RIGHT_STICK_RIGHT, ZI_SOURCE_KEY, KEY_L);
        control(ZI_CONTROL_RIGHT_STICK_UP, ZI_SOURCE_KEY, KEY_I);
        control(ZI_CONTROL_RIGHT_STICK_DOWN, ZI_SOURCE_KEY, KEY_K);
    }
    if (tuning)
        *tuning = kDefaultTuning;
    for (int i = 0; out && i < max && i < static_cast<int>(b.size()); i++)
        out[i] = b[static_cast<size_t>(i)];
    return static_cast<int>(b.size());
}

void zi_init(void) {
    zi_shutdown();
    std::lock_guard<std::mutex> lock(g.mutex);
    set_builtin_profiles();
    for (int i = 0; i < ZI_PORTS; i++)
        g.ports[i].latched = rest_state(i == 0);
}

void zi_shutdown(void) {
    zi_record_stop();
    std::lock_guard<std::mutex> lock(g.mutex);
    for (Port &port : g.ports)
        port = Port();
    g.pads.clear();
    set_builtin_profiles();
    g.modes.clear();
    g.keyboard_port = 0;
    g.keys.reset();
    g.mouse_buttons.reset();
    std::memset(g.wheel, 0, sizeof(g.wheel));
    g.capture = Capture();
    g.blocked = false;
    g.frames = 0;
    g.anchors.clear();
    g.replay.clear();
    g.replay_pos = 0;
    g.replaying = false;
    g.symbols_choice = ZI_SYMBOLS_AUTO;
    g.symbols_follow = true;
    symbols_update();
    g_swap_confirm.store(false, std::memory_order_relaxed);
}

void zi_handle_event(const ZpEvent *event) {
    std::lock_guard<std::mutex> lock(g.mutex);
    switch (event->type) {
    case ZP_EVENT_KEY_DOWN:
        if (g.capture.state == ZI_CAPTURE_WAITING && event->a == KEY_ESCAPE)
            g.capture.state = ZI_CAPTURE_CANCELLED;
        else if (capture_takes(nullptr) && !event->b)
            capture_found(ZI_SOURCE_KEY, event->a, -1);
        if (event->a >= 0 && static_cast<size_t>(event->a) < kKeyBitsetSize)
            g.keys.set(static_cast<size_t>(event->a));
        break;
    case ZP_EVENT_KEY_UP:
        if (event->a >= 0 && static_cast<size_t>(event->a) < kKeyBitsetSize)
            g.keys.reset(static_cast<size_t>(event->a));
        break;
    case ZP_EVENT_MOUSE_BUTTON:
        if (event->b) {
#if defined(__ANDROID__)
            /* A finger on the screen is no mouse button to bind: it ends the waiting. */
            if (g.capture.state == ZI_CAPTURE_WAITING)
                g.capture.state = ZI_CAPTURE_CANCELLED;
#else
            if (capture_takes(nullptr))
                capture_found(ZI_SOURCE_MOUSE_BUTTON, event->a, -1);
#endif
            if (event->a >= 0 && static_cast<size_t>(event->a) < kMouseBitsetSize)
                g.mouse_buttons.set(static_cast<size_t>(event->a));
        } else {
            if (event->a >= 0 && static_cast<size_t>(event->a) < kMouseBitsetSize)
                g.mouse_buttons.reset(static_cast<size_t>(event->a));
        }
        break;
    case ZP_EVENT_MOUSE_WHEEL: {
        /* The larger of the two directions is the turn. */
        int code = -1;
        if (event->y != 0.0f && std::abs(event->y) >= std::abs(event->x))
            code = event->y > 0.0f ? ZI_WHEEL_UP : ZI_WHEEL_DOWN;
        else if (event->x != 0.0f)
            code = event->x > 0.0f ? ZI_WHEEL_RIGHT : ZI_WHEEL_LEFT;
        if (code >= 0) {
            g.wheel[code]++;
            if (capture_takes(nullptr))
                capture_found(ZI_SOURCE_MOUSE_WHEEL, code, -1);
        }
        break;
    }
    case ZP_EVENT_FOCUS_LOST:
        /* Keys released while another window has the focus never report it. */
        g.keys.reset();
        g.mouse_buttons.reset();
        break;
    case ZP_EVENT_GAMEPAD_ADDED:
        if (!find_pad(event->a)) {
            Gamepad pad;
            pad.device = event->a;
            pad.model.assign(event->text, strnlen(event->text, sizeof(event->text)));
            pad.family = zi_model_family(pad.model.c_str());
            if (pad.family == ZI_FAMILY_GENERIC)
                pad.family = zp_gamepad_family(pad.device); /* the platform's own knowledge, when the vendor is unknown */
            pad.player_index = event->b > 0 ? event->b - 1 : zp_gamepad_player_index(pad.device);
            auto prof = g.profiles.find(pad.model);
            pad.profile = prof != g.profiles.end() ? &prof->second : g.gamepad_profile;
            g.pads.push_back(pad);
            place(&g.pads.back());
        }
        break;
    case ZP_EVENT_GAMEPAD_REMOVED:
        g.pads.erase(
            std::remove_if(g.pads.begin(), g.pads.end(), [&](const Gamepad &pad) { return pad.device == event->a; }),
            g.pads.end());
        place_unassigned();
        break;
    case ZP_EVENT_GAMEPAD_BUTTON:
        if (Gamepad *pad = find_pad(event->a)) {
            if (event->c) {
                if (capture_takes(pad))
                    capture_found(ZI_SOURCE_PAD_BUTTON, event->b, pad->device);
                else if (g.capture.state != ZI_CAPTURE_WAITING && pad->port != 0 && g.ports[0].rule == "auto" &&
                         !pad_on_port(0)) {
                    /* If pad 1 is auto and currently has no gamepad (e.g. after undocking or turning off the
                     * primary controller), let a button press on another connected gamepad claim pad 1. */
                    pad->port = 0;
                    place_unassigned();
                }
                if (event->b >= 0 && static_cast<size_t>(event->b) < kPadButtonBitsetSize)
                    pad->buttons.set(static_cast<size_t>(event->b));
            } else {
                if (event->b >= 0 && static_cast<size_t>(event->b) < kPadButtonBitsetSize)
                    pad->buttons.reset(static_cast<size_t>(event->b));
            }
        }
        break;
    case ZP_EVENT_GAMEPAD_AXIS:
        if (Gamepad *pad = find_pad(event->a)) {
            if (event->b >= 0 && event->b < kAxisCount) {
                int before = pad->axes[event->b], now = event->c;
                if (capture_takes(pad)) {
                    if (now >= kCaptureTravel && before < kCaptureTravel)
                        capture_found(ZI_SOURCE_PAD_AXIS_PLUS, event->b, pad->device);
                    else if (now <= -kCaptureTravel && before > -kCaptureTravel)
                        capture_found(ZI_SOURCE_PAD_AXIS_MINUS, event->b, pad->device);
                }
                pad->axes[event->b] = now;
            }
        }
        break;
    default: break;
    }
    symbols_update();
}

void zi_set_blocked(bool blocked) {
    std::lock_guard<std::mutex> lock(g.mutex);
    g.blocked = blocked;
}

void zi_frame_refresh(void) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (g.replaying)
        return;
    for (int i = 0; i < ZI_PORTS; i++)
        g.ports[i].latched = compute(i, false);
}

void zi_frame_advance(void) {
    std::lock_guard<std::mutex> lock(g.mutex);
    g.frames++;
    if (g.replaying) {
        /* A record: two pad states, then the anchors of the frame. */
        if (g.replay_pos + 34 <= g.replay.size()) {
            unpack_state(&g.replay[g.replay_pos], g.ports[0].latched);
            unpack_state(&g.replay[g.replay_pos + 16], g.ports[1].latched);
            size_t anchors = static_cast<size_t>(g.replay[g.replay_pos + 32] | (g.replay[g.replay_pos + 33] << 8));
            g.replay_pos += 34 + anchors * 4;
        }
        if (g.replay_pos + 34 > g.replay.size()) {
            g.replaying = false;
            symbols_update();
            zlog_write(zlog_channel("input"), ZLOG_INFO, "the replay ended after %llu frames",
                       static_cast<unsigned long long>(g.frames));
        }
        g.anchors.clear();
        std::memset(g.wheel, 0, sizeof(g.wheel));
        return;
    }
    for (int i = 0; i < ZI_PORTS; i++)
        g.ports[i].latched = compute(i, true);
    std::memset(g.wheel, 0, sizeof(g.wheel)); /* a wheel turn is a press for one frame */
    if (g.record) {
        uint8_t record[34];
        pack_state(g.ports[0].latched, record);
        pack_state(g.ports[1].latched, record + 16);
        record[32] = static_cast<uint8_t>(g.anchors.size());
        record[33] = static_cast<uint8_t>(g.anchors.size() >> 8);
        std::fwrite(record, 1, sizeof(record), g.record);
        for (uint32_t anchor : g.anchors) {
            uint8_t bytes[4] = {static_cast<uint8_t>(anchor), static_cast<uint8_t>(anchor >> 8),
                                static_cast<uint8_t>(anchor >> 16), static_cast<uint8_t>(anchor >> 24)};
            std::fwrite(bytes, 1, 4, g.record);
        }
    }
    g.anchors.clear();
}

void zi_anchor(uint32_t anchor_id) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (g.anchors.size() < 65535)
        g.anchors.push_back(anchor_id);
}

void zi_pad_poll(int port, ZiPadState *out) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (port < 0 || port >= ZI_PORTS) {
        *out = rest_state(false);
        return;
    }
    *out = g.ports[port].latched;
}

void zi_pad_rumble(int port, uint8_t small_motor, uint8_t large_motor) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (port < 0 || port >= ZI_PORTS)
        return;
    Port &p = g.ports[port];
    const uint64_t now = zp_time_ns();
    const bool running = small_motor || large_motor;
    /* The device stops an effect that lasts longer than it was sent for: one that goes on at the same
     * strength is sent again in time. */
    if (p.motors[0] == small_motor && p.motors[1] == large_motor && (!running || now - p.rumble_ns < kRumbleRenewNs))
        return;
    p.motors[0] = small_motor;
    p.motors[1] = large_motor;
    p.rumble_ns = now;
    apply_rumble(port);
}

void zi_set_actions(const ZiAction *actions, int count) {
    std::lock_guard<std::mutex> lock(g.mutex);
    g.actions = actions && count > 0 ? actions : kConsoleActions;
    g.action_count = actions && count > 0 ? count : kConsoleActionCount;
}

const ZiAction *zi_actions(int *count) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (count)
        *count = g.action_count;
    return g.actions;
}

const ZiAction *zi_action_of_control(int control) {
    std::lock_guard<std::mutex> lock(g.mutex);
    for (int i = 0; i < g.action_count; i++) {
        if (g.actions[i].control == control)
            return &g.actions[i];
    }
    return nullptr;
}

int zi_profile_set(const char *id, const ZiBinding *bindings, int count, const ZiTuning *tuning) {
    if (!id || !id[0] || count < 0 || count > ZI_MAX_BINDINGS || (count > 0 && !bindings))
        return Z_ERROR_INVALID_ARGUMENT;
    ZiTuning t = tuning ? *tuning : kDefaultTuning;
    if (t.dead_zone > 90 || t.threshold < 1 || t.threshold > 100 || t.stick_sensitivity < 10 ||
        t.stick_sensitivity > 400 || t.invert > 15 || t.round_sticks > 3 || t.turbo_frames > 60)
        return Z_ERROR_RANGE;
    bool keyboard = !std::strcmp(id, ZI_PROFILE_KEYBOARD);
    for (int i = 0; i < count; i++) {
        if (!binding_valid(bindings[i], keyboard))
            return Z_ERROR_INVALID_ARGUMENT;
    }
    std::lock_guard<std::mutex> lock(g.mutex);
    Profile &p = g.profiles[id];
    p.bindings.assign(bindings, bindings + count);
    p.tuning = t;
    refresh_profile_cache();
    g.modes.clear(); /* the toggles and turbo counts belong to the bindings that went */
    return Z_OK;
}

int zi_profile_get(const char *id, ZiBinding *out, int max, ZiTuning *tuning) {
    std::lock_guard<std::mutex> lock(g.mutex);
    auto it = id ? g.profiles.find(id) : g.profiles.end();
    if (it == g.profiles.end())
        return Z_ERROR_NOT_FOUND;
    const std::vector<ZiBinding> &b = it->second.bindings;
    for (int i = 0; out && i < max && i < static_cast<int>(b.size()); i++)
        out[i] = b[static_cast<size_t>(i)];
    if (tuning)
        *tuning = it->second.tuning;
    return static_cast<int>(b.size());
}

int zi_profile_remove(const char *id) {
    if (!id || !std::strcmp(id, ZI_PROFILE_KEYBOARD) || !std::strcmp(id, ZI_PROFILE_GAMEPAD))
        return Z_ERROR_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g.mutex);
    g.modes.clear();
    const bool erased = g.profiles.erase(id) != 0;
    if (erased)
        refresh_profile_cache();
    return erased ? Z_OK : Z_ERROR_NOT_FOUND;
}

size_t zi_bindings_format(const ZiBinding *bindings, int count, char *out, size_t size) {
    std::lock_guard<std::mutex> lock(g.mutex);
    /* The actions of the table in its order, then controls the table does not name. */
    std::vector<int> order;
    for (int i = 0; i < g.action_count; i++)
        order.push_back(g.actions[i].control);
    for (int c = 0; c < ZI_CONTROL_COUNT; c++) {
        if (std::find(order.begin(), order.end(), c) == order.end())
            order.push_back(c);
    }
    std::string text;
    for (int control : order) {
        std::string entry;
        for (int i = 0; i < count; i++) {
            if (bindings[i].control != control)
                continue;
            entry += entry.empty() ? "" : " ";
            entry += source_text(bindings[i]);
        }
        const char *name = control_name(control);
        if (entry.empty() || !name)
            continue;
        if (!text.empty())
            text += "; ";
        text += std::string(name) + "=" + entry;
    }
    return copy_out(text, out, size);
}

int zi_bindings_parse(const char *text, ZiBinding *out, int max, int *skipped) {
    std::lock_guard<std::mutex> lock(g.mutex);
    int written = 0, bad = 0;
    std::string all = text ? text : "";
    size_t at = 0;
    while (at <= all.size()) {
        size_t end = all.find(';', at);
        std::string entry = all.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? all.size() + 1 : end + 1;
        size_t first = entry.find_first_not_of(" \t");
        if (first == std::string::npos)
            continue;
        size_t eq = entry.find('=');
        std::string name = eq == std::string::npos ? entry : entry.substr(0, eq);
        name.erase(0, name.find_first_not_of(" \t"));
        name.erase(name.find_last_not_of(" \t") + 1);
        const ZiAction *action = action_named(name);
        if (!action || eq == std::string::npos) {
            bad++;
            continue;
        }
        std::string sources = entry.substr(eq + 1);
        size_t s = 0;
        while (s < sources.size()) {
            size_t space = sources.find_first_of(" \t", s);
            std::string token = sources.substr(s, space == std::string::npos ? std::string::npos : space - s);
            s = space == std::string::npos ? sources.size() : space + 1;
            if (token.empty())
                continue;
            ZiBinding b = {};
            b.control = action->control;
            if (!parse_source(token, b)) {
                bad++;
                continue;
            }
            if (written < max && out)
                out[written] = b;
            written += written < max ? 1 : 0;
        }
    }
    if (skipped)
        *skipped = bad;
    return written;
}

size_t zi_source_format(const ZiBinding *binding, char *out, size_t size) {
    return copy_out(source_text(*binding), out, size);
}

int zi_source_parse(const char *text, ZiBinding *out) {
    ZiBinding b = *out;
    if (!text || !parse_source(text, b))
        return Z_ERROR_FORMAT;
    *out = b;
    return Z_OK;
}

int zi_model_family(const char *model) {
    unsigned vendor = 0, product = 0;
    if (!model || std::sscanf(model, "pad-%4x-%4x", &vendor, &product) != 2)
        return ZI_FAMILY_GENERIC;
    switch (vendor) {
    case 0x045e: return ZI_FAMILY_XBOX;        /* Microsoft */
    case 0x054c: return ZI_FAMILY_SHAPES;      /* the maker whose gamepads have cross, circle, square and triangle */
    case 0x057e: return ZI_FAMILY_NINTENDO;    /* Nintendo */
    default: return ZI_FAMILY_GENERIC;
    }
}

int zi_button_symbols(void) {
    return g_symbols.load(std::memory_order_relaxed);
}

void zi_set_button_symbols(int choice) {
    std::lock_guard<std::mutex> lock(g.mutex);
    g.symbols_choice = choice == ZI_SYMBOLS_ORIGINAL || choice == ZI_SYMBOLS_XBOX ? choice : ZI_SYMBOLS_AUTO;
    symbols_update();
}

void zi_set_symbols_follow_devices(bool follow) {
    std::lock_guard<std::mutex> lock(g.mutex);
    g.symbols_follow = follow;
    symbols_update();
}

bool zi_swap_confirm(void) {
    return g_swap_confirm.load(std::memory_order_relaxed);
}

void zi_set_swap_confirm(bool swap) {
    g_swap_confirm.store(swap, std::memory_order_relaxed);
}

int zi_gamepad_list(ZiDeviceInfo *out, int max) {
    std::lock_guard<std::mutex> lock(g.mutex);
    for (int i = 0; out && i < max && i < static_cast<int>(g.pads.size()); i++) {
        const Gamepad &pad = g.pads[static_cast<size_t>(i)];
        out[i].device = pad.device;
        out[i].port = pad.port;
        std::snprintf(out[i].model, sizeof(out[i].model), "%s", pad.model.c_str());
        out[i].family = pad.family;
        out[i].player_index = pad.player_index;
    }
    return static_cast<int>(g.pads.size());
}

int zi_gamepad_port(int device) {
    std::lock_guard<std::mutex> lock(g.mutex);
    const Gamepad *pad = find_pad(device);
    return pad ? pad->port : -1;
}

void zi_keyboard_set_port(int port) {
    std::lock_guard<std::mutex> lock(g.mutex);
    g.keyboard_port = port >= 0 && port < ZI_PORTS ? port : -1;
    symbols_update();
}

int zi_keyboard_port(void) {
    std::lock_guard<std::mutex> lock(g.mutex);
    return g.keyboard_port;
}

int zi_port_set_gamepad(int port, const char *rule) {
    if (port < 0 || port >= ZI_PORTS || !rule || !rule[0])
        return Z_ERROR_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g.mutex);
    if (g.ports[port].rule == rule)
        return Z_OK;
    g.ports[port].rule = rule;
    for (Gamepad &pad : g.pads)
        pad.port = -1;
    place_unassigned();
    symbols_update();
    return Z_OK;
}

int zi_capture_begin_ex(const char *profile, uint64_t deadline_ns, int flags) {
    if (!profile || !profile[0])
        return Z_ERROR_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g.mutex);
    g.capture = Capture();
    g.capture.state = ZI_CAPTURE_WAITING;
    g.capture.profile = profile;
    g.capture.deadline = deadline_ns;
    g.capture.flags = flags;
    return Z_OK;
}

int zi_capture_begin(const char *profile, uint64_t deadline_ns) {
    return zi_capture_begin_ex(profile, deadline_ns, 0);
}

int zi_capture_poll(uint64_t now_ns, ZiBinding *out) {
    std::lock_guard<std::mutex> lock(g.mutex);
    Capture &c = g.capture;
    if (c.state == ZI_CAPTURE_WAITING && c.pending) {
        /* A first source let go alone, or held until the time ran out, is the whole binding. */
        if (!capture_first_held(c) || now_ns >= c.deadline) {
            c.found.source = c.first.source;
            c.found.code = c.first.code;
            c.found.source2 = 0;
            c.found.code2 = 0;
            c.state = ZI_CAPTURE_DONE;
        }
    }
    if (c.state == ZI_CAPTURE_WAITING && now_ns >= c.deadline)
        c.state = ZI_CAPTURE_TIMED_OUT;
    int state = c.state;
    if (state == ZI_CAPTURE_DONE && out) {
        out->source = c.found.source;
        out->code = c.found.code;
        out->source2 = c.found.source2;
        out->code2 = c.found.code2;
    }
    if (state != ZI_CAPTURE_WAITING)
        c = Capture();
    return state;
}

void zi_capture_cancel(void) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (g.capture.state == ZI_CAPTURE_WAITING)
        g.capture.state = ZI_CAPTURE_CANCELLED;
}

int zi_record_start(const char *path, const char *game_id, uint32_t rate_millihertz, const char *start_state) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (g.record || g.replaying)
        return Z_ERROR_BUSY;
    std::FILE *f = std::fopen(path, "wb");
    if (!f)
        return Z_ERROR_IO;
    uint8_t header[kHeaderSize] = {};
    auto put_u32 = [&](size_t at, uint32_t v) {
        for (int i = 0; i < 4; i++)
            header[at + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
    };
    put_u32(0, kMagic);
    put_u32(4, kVersion);
    std::snprintf(reinterpret_cast<char *>(header + 8), 8, "%s", game_id ? game_id : "");
    put_u32(16, rate_millihertz);
    std::snprintf(reinterpret_cast<char *>(header + 20), 64, "%s", start_state ? start_state : "");
    std::fwrite(header, 1, sizeof(header), f);
    g.record = f;
    return Z_OK;
}

int zi_record_stop(void) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (!g.record)
        return Z_ERROR_NOT_FOUND;
    int result = std::fclose(g.record) == 0 ? Z_OK : Z_ERROR_IO;
    g.record = nullptr;
    return result;
}

int zi_replay_start(const char *path) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (g.record || g.replaying)
        return Z_ERROR_BUSY;
    std::FILE *f = std::fopen(path, "rb");
    if (!f)
        return Z_ERROR_NOT_FOUND;
    std::vector<uint8_t> data;
    uint8_t buffer[65536];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
        data.insert(data.end(), buffer, buffer + n);
    std::fclose(f);
    if (data.size() < kHeaderSize || std::memcmp(data.data(), "ZRC1", 4) != 0)
        return Z_ERROR_FORMAT;
    if (data[4] != kVersion || data[5] || data[6] || data[7])
        return Z_ERROR_UNSUPPORTED;
    /* Every record with its anchors lies whole inside the file, and the last one ends with it. */
    uint64_t frames = 0;
    size_t pos = kHeaderSize;
    while (pos + 34 <= data.size()) {
        size_t anchors = static_cast<size_t>(data[pos + 32] | (data[pos + 33] << 8));
        pos += 34 + anchors * 4;
        frames++;
    }
    if (pos != data.size())
        return Z_ERROR_CORRUPT;
    ZiReplayInfo info = {};
    std::memcpy(info.game_id, &data[8], 8);
    info.rate_millihertz =
        static_cast<uint32_t>(data[16] | (data[17] << 8) | (data[18] << 16)) | (static_cast<uint32_t>(data[19]) << 24);
    std::memcpy(info.start_state, &data[20], 64);
    info.frames = frames;
    g.replay_info = info;
    g.replay_info_valid = true;
    g.replay.assign(data.begin() + static_cast<std::ptrdiff_t>(kHeaderSize), data.end());
    g.replay_pos = 0;
    g.replaying = g.replay.size() >= 34;
    symbols_update();
    return Z_OK;
}

int zi_replay_info(ZiReplayInfo *out) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (!g.replay_info_valid)
        return Z_ERROR_NOT_FOUND;
    *out = g.replay_info;
    return Z_OK;
}

int zi_replay_active(void) {
    std::lock_guard<std::mutex> lock(g.mutex);
    return g.replaying ? 1 : 0;
}

int zi_record_active(void) {
    std::lock_guard<std::mutex> lock(g.mutex);
    return g.record ? 1 : 0;
}

uint64_t zi_frame_count(void) {
    std::lock_guard<std::mutex> lock(g.mutex);
    return g.frames;
}

uint64_t zi_replay_frames_left(void) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (!g.replaying)
        return 0;
    uint64_t frames = 0;
    size_t pos = g.replay_pos;
    while (pos + 34 <= g.replay.size()) {
        size_t anchors = static_cast<size_t>(g.replay[pos + 32] | (g.replay[pos + 33] << 8));
        pos += 34 + anchors * 4;
        frames++;
    }
    return frames;
}
