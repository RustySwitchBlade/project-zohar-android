/* The free camera's controller (zohar/zdbg_freecam.h): the pose, its movement on the wall clock,
 * the input it takes, the panel base.freecam and the actions freecam.*. */
#include "zohar/zdbg_freecam.h"

#include "zohar/zdbg.h"
#include "zohar/zdbg_content.h"
#include "zohar/zi.h"
#include "zohar/zlog.h"
#include "zohar/zstr.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <utility>

namespace {

/* Scancodes of the platform library (USB usage ids). */
enum : int {
    kKeyA = 4,
    kKeyD = 7,
    kKeyE = 8,
    kKeyK = 14,
    kKeyP = 19,
    kKeyQ = 20,
    kKeyS = 22,
    kKeyW = 26,
    kKeySpace = 44,
    kKeyLeftBracket = 47,
    kKeyRightBracket = 48,
    kKeyComma = 54,
    kKeyPeriod = 55,
    kKeySlash = 56,
    kKeyF10 = 67,
    kKeyHome = 74,
    kKeyRight = 79,
    kKeyLeft = 80,
    kKeyDown = 81,
    kKeyUp = 82,
    kKeyLeftCtrl = 224,
    kKeyLeftShift = 225,
    kKeyLeftAlt = 226,
    kKeyRightCtrl = 228,
    kKeyRightShift = 229,
    kKeyRightAlt = 230
};
enum : int { kMouseLeft = 1, kMouseRight = 3 };
/* Gamepad axes of the platform library. Sticks go -32768 to 32767, triggers 0 to 32767. */
enum : int {
    kAxisLeftX = 0,
    kAxisLeftY = 1,
    kAxisRightX = 2,
    kAxisRightY = 3,
    kAxisLeftTrigger = 4,
    kAxisRightTrigger = 5
};

const float kPi = 3.14159265358979f;
const float kDegree = kPi / 180.0f;
const float kDefaultSpeed = 15.0f; /* units per second: about three times the game's run */
const float kMinSpeed = 0.1f, kMaxSpeed = 1000.0f;
const float kSpeedStep = 1.5f; /* per wheel notch: two notches a little more than double */
const uint64_t kNoticeTime = 1500000000ull; /* how long the speed is shown after it changed */
const float kFastFactor = 5.0f; /* Shift */
const float kSlowFactor = 0.2f; /* Ctrl */
const float kMinFov = 20.0f * kDegree, kMaxFov = 100.0f * kDegree;
const float kFovStep = 2.5f * kDegree; /* per wheel notch with Alt, and per [ or ] */
const float kPitchLimit = 89.0f * kDegree;
const float kMouseTurn = 0.0022f; /* radians per pixel of motion */
const float kPadTurn = 2.4f;      /* radians per second with a stick pushed fully */
/* Radians per second that a held arrow key turns or tilts the view, and a roll key leans it. */
const float kKeyTurn = 30.0f * kDegree;
const float kPadDeadZone = 0.15f;
/* Movement reaches the speed of the keys held with this time constant, and stops with it: short
 * enough to feel direct, long enough that a tap does not jerk the view. Looking is not eased. */
const float kMoveEase = 0.06f;
const float kOrbitDistance = 5.0f; /* the point ahead that orbiting turns around without a point */
const float kPlayerDistance = 5.0f, kPlayerPitch = -20.0f * kDegree;
const float kMaxStep = 0.1f; /* seconds: a longer gap between two turns (a load) moves no further */

struct State {
    std::recursive_mutex mutex;
    ZdbgFreecamGame game = {};
    bool has_game = false;
    ZpWindow *window = nullptr;
    void (*game_input)(const ZpEvent *) = nullptr;
    ZdbgFreecamSave save = nullptr;
    void *save_user = nullptr;
    /* The pose and its view. */
    bool attached = true;
    ZdbgFreecamPose pose = {};
    uint32_t serial = 0;
    float speed = kDefaultSpeed;
    bool has_orbit_point = false;
    float orbit_point[3] = {};
    bool pad = false;
    bool game_keys = false; /* the keyboard is left to the game, the mouse still looks */
    /* Input held by the camera. */
    bool keys[256] = {};
    bool looking = false;  /* the right button is held */
    bool orbiting = false; /* Alt and the left button are held */
    float orbit_pivot[3] = {}, orbit_distance = 0.0f;
    /* Every gamepad's sticks and triggers as the platform last gave them, taken or not. */
    std::map<std::pair<int, int>, int> axes;
    bool pad_taken = false; /* the game's input was told the sticks rest */
    float velocity[3] = {};
    uint64_t last_turn_ns = 0;
    bool speed_shown = true;       /* the wheel's last change of the speed has its time */
    uint64_t speed_changed_ns = 0; /* the turn after the wheel last changed the speed, 0 for never */
    int log = -1;
};

State &g() {
    static State state;
    return state;
}
std::atomic<bool> g_active{false};
std::atomic<unsigned> g_switches{0};

int log_channel() {
    State &s = g();
    if (s.log < 0)
        s.log = zlog_channel("freecam");
    return s.log;
}

void forward_of(float yaw, float pitch, float out[3]) {
    out[0] = -std::sin(yaw) * std::cos(pitch);
    out[1] = std::sin(pitch);
    out[2] = -std::cos(yaw) * std::cos(pitch);
}

void right_of(float yaw, float out[3]) {
    out[0] = std::cos(yaw);
    out[1] = 0.0f;
    out[2] = -std::sin(yaw);
}

/* The yaw and pitch that look along a direction (not normalised). */
void aim_along(const float d[3], float *yaw, float *pitch) {
    float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (length < 1e-6f)
        return;
    *pitch = std::asin(std::fmax(-1.0f, std::fmin(1.0f, d[1] / length)));
    if (std::fabs(d[0]) + std::fabs(d[2]) > 1e-6f)
        *yaw = std::atan2(-d[0], -d[2]);
}

void changed(State &s) {
    s.serial++;
}

/* Detaches from the game camera, starting from its pose. False when the game has no pose now. */
bool detach(State &s) {
    if (!s.attached)
        return true;
    ZdbgFreecamPose pose;
    if (!s.has_game || !s.game.game_pose || !s.game.game_pose(s.game.user, &pose))
        return false;
    s.pose = pose;
    s.attached = false;
    changed(s);
    return true;
}

bool key(State &s, int code) {
    return code >= 0 && code < 256 && s.keys[code];
}
bool shift(State &s) {
    return key(s, kKeyLeftShift) || key(s, kKeyRightShift);
}
bool ctrl(State &s) {
    return key(s, kKeyLeftCtrl) || key(s, kKeyRightCtrl);
}
bool alt(State &s) {
    return key(s, kKeyLeftAlt) || key(s, kKeyRightAlt);
}

void set_relative(State &s, bool on) {
    if (s.window)
        zp_window_set_relative_mouse(s.window, on);
}

void send_game(State &s, const ZpEvent &event) {
    if (s.game_input)
        s.game_input(&event);
}

/* The camera takes the gamepad's sticks and triggers (the game is told they rest) or gives them
 * back (the game gets where they are). */
void take_pad(State &s, bool take) {
    if (take == s.pad_taken)
        return;
    s.pad_taken = take;
    for (const auto &entry : s.axes) {
        if (entry.second == 0)
            continue;
        ZpEvent event = {};
        event.type = ZP_EVENT_GAMEPAD_AXIS;
        event.a = entry.first.first;
        event.b = entry.first.second;
        event.c = take ? 0 : entry.second;
        send_game(s, event);
    }
}

void release(State &s) {
    std::memset(s.keys, 0, sizeof(s.keys));
    if (s.looking || s.orbiting)
        set_relative(s, false);
    s.looking = s.orbiting = false;
    s.velocity[0] = s.velocity[1] = s.velocity[2] = 0.0f;
}

float clampf(float v, float lo, float hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

void set_fov_locked(State &s, float fov) {
    if (!detach(s))
        return;
    s.pose.fov = clampf(fov, kMinFov, kMaxFov);
    changed(s);
}

void set_roll_locked(State &s, float roll) {
    if (!detach(s))
        return;
    s.pose.roll = std::remainder(roll, 2.0f * kPi);
    changed(s);
}

void turn_view(State &s, float yaw_delta, float pitch_delta) {
    if (!detach(s))
        return;
    s.pose.yaw = std::remainder(s.pose.yaw + yaw_delta, 2.0f * kPi);
    s.pose.pitch = clampf(s.pose.pitch + pitch_delta, -kPitchLimit, kPitchLimit);
    changed(s);
}

void orbit(State &s, float yaw_delta, float pitch_delta) {
    if (!detach(s))
        return;
    s.pose.yaw = std::remainder(s.pose.yaw + yaw_delta, 2.0f * kPi);
    s.pose.pitch = clampf(s.pose.pitch + pitch_delta, -kPitchLimit, kPitchLimit);
    float f[3];
    forward_of(s.pose.yaw, s.pose.pitch, f);
    for (int i = 0; i < 3; i++)
        s.pose.position[i] = s.orbit_pivot[i] - f[i] * s.orbit_distance;
    changed(s);
}

void begin_orbit(State &s) {
    if (!detach(s))
        return;
    float f[3];
    forward_of(s.pose.yaw, s.pose.pitch, f);
    if (s.has_orbit_point) {
        std::memcpy(s.orbit_pivot, s.orbit_point, sizeof(s.orbit_pivot));
        float d[3] = {s.orbit_pivot[0] - s.pose.position[0], s.orbit_pivot[1] - s.pose.position[1],
                      s.orbit_pivot[2] - s.pose.position[2]};
        s.orbit_distance = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        /* The view turns to the point first, so that it stays in the middle while it turns. */
        aim_along(d, &s.pose.yaw, &s.pose.pitch);
        if (s.orbit_distance < 0.05f)
            s.orbit_distance = 0.05f;
        orbit(s, 0.0f, 0.0f);
    } else {
        s.orbit_distance = kOrbitDistance;
        for (int i = 0; i < 3; i++)
            s.orbit_pivot[i] = s.pose.position[i] + f[i] * kOrbitDistance;
    }
    s.orbiting = true;
    set_relative(s, true);
}

int to_player_locked(State &s) {
    float p[3];
    if (!s.has_game || !s.game.player_point || !s.game.player_point(s.game.user, p))
        return Z_ERROR_NOT_FOUND;
    if (!detach(s))
        return Z_ERROR_NOT_FOUND;
    s.pose.pitch = kPlayerPitch;
    float f[3];
    forward_of(s.pose.yaw, s.pose.pitch, f);
    for (int i = 0; i < 3; i++)
        s.pose.position[i] = p[i] - f[i] * kPlayerDistance;
    s.velocity[0] = s.velocity[1] = s.velocity[2] = 0.0f;
    changed(s);
    return Z_OK;
}

/* Whether the camera uses this key while it is on. */
bool camera_key(int code) {
    switch (code) {
    case kKeyW:
    case kKeyA:
    case kKeyS:
    case kKeyD:
    case kKeyQ:
    case kKeyE:
    case kKeySpace:
    case kKeyRight:
    case kKeyLeft:
    case kKeyDown:
    case kKeyUp:
    case kKeyComma:
    case kKeyPeriod:
    case kKeySlash:
    case kKeyK:
    case kKeyP:
    case kKeyHome:
    case kKeyLeftBracket:
    case kKeyRightBracket:
    case kKeyLeftCtrl:
    case kKeyLeftShift:
    case kKeyLeftAlt:
    case kKeyRightCtrl:
    case kKeyRightShift:
    case kKeyRightAlt: return true;
    default: return false;
    }
}

float axis_value(State &s, int axis) {
    float best = 0.0f;
    for (const auto &entry : s.axes) {
        if (entry.first.second != axis)
            continue;
        float v = static_cast<float>(entry.second) / 32767.0f;
        if (std::fabs(v) > std::fabs(best))
            best = v;
    }
    if (std::fabs(best) < kPadDeadZone)
        return 0.0f;
    return (best - std::copysign(kPadDeadZone, best)) / (1.0f - kPadDeadZone);
}

/* ---- Actions ---- */

bool parse_floats(const char *text, float *out, int count) {
    const char *p = text;
    for (int i = 0; i < count; i++) {
        char *end = nullptr;
        out[i] = std::strtof(p, &end);
        if (end == p)
            return false;
        p = end;
        while (*p == ' ')
            p++;
        if (i + 1 < count) {
            if (*p != ',')
                return false;
            p++;
        }
    }
    return *p == '\0';
}

void pose_sentence(const ZdbgFreecamPose &p, char *out, size_t size) {
    std::snprintf(out, size, "at %.3f, %.3f, %.3f, yaw %.2f, pitch %.2f, field of view %.1f degrees", p.position[0],
                  p.position[1], p.position[2], std::remainder(p.yaw, 2.0f * kPi) / kDegree, p.pitch / kDegree,
                  p.fov / kDegree);
}

int run_on(void *, const int *values, const char *const *, char *result, size_t size) {
    char why[160] = "";
    int status = zdbg_freecam_enable(true, values[0] != 0, why, sizeof(why));
    if (status != Z_OK)
        std::snprintf(result, size, "%s", why);
    else
        std::snprintf(result, size, "the free camera is on, at the game camera");
    return status;
}

int run_off(void *, const int *, const char *const *, char *result, size_t size) {
    zdbg_freecam_enable(false, false, nullptr, 0);
    std::snprintf(result, size, "the free camera is off: the game camera shows the game");
    return Z_OK;
}

const char *need_on(void *) {
    return zdbg_freecam_active() ? nullptr : "freecam.need_on";
}

int run_home(void *, const int *, const char *const *, char *result, size_t size) {
    zdbg_freecam_home();
    std::snprintf(result, size, "the free camera follows the game camera");
    return Z_OK;
}

int run_player(void *, const int *, const char *const *, char *result, size_t size) {
    if (zdbg_freecam_to_player() != Z_OK) {
        std::snprintf(result, size, "the game shows no player now");
        return Z_ERROR_NOT_FOUND;
    }
    ZdbgFreecamPose pose;
    zdbg_freecam_current_pose(&pose);
    char where[160];
    pose_sentence(pose, where, sizeof(where));
    std::snprintf(result, size, "the free camera looks at the player from %s", where);
    return Z_OK;
}

int run_save(void *, const int *, const char *const *, char *result, size_t size) {
    State &s = g();
    ZdbgFreecamSave save;
    void *user;
    ZdbgFreecamPose pose;
    bool world;
    {
        std::lock_guard<std::recursive_mutex> lock(s.mutex);
        save = s.save;
        user = s.save_user;
        /* A camera left where it stood keeps its pose through a movie: the game says if it draws a world. */
        world = s.has_game && s.game.game_pose && s.game.game_pose(s.game.user, &pose) &&
                zdbg_freecam_current_pose(&pose);
    }
    if (!save) {
        std::snprintf(result, size, "nothing keeps camera shots here");
        return Z_ERROR_NOT_FOUND;
    }
    return save(user, world ? &pose : nullptr, result, size);
}

int run_set(void *, const int *values, const char *const *texts, char *result, size_t size) {
    if (!zdbg_freecam_active()) {
        char why[160] = "";
        if (zdbg_freecam_enable(true, values[5] != 0, why, sizeof(why)) != Z_OK) {
            std::snprintf(result, size, "%s", why);
            return Z_ERROR_BUSY;
        }
    }
    ZdbgFreecamPose pose;
    if (!zdbg_freecam_current_pose(&pose)) {
        std::snprintf(result, size, "the game shows no world now");
        return Z_ERROR_NOT_FOUND;
    }
    float pos[3];
    if (texts[0][0]) {
        if (!parse_floats(texts[0], pos, 3)) {
            std::snprintf(result, size, "pos takes three numbers: pos=x,y,z");
            return Z_ERROR_INVALID_ARGUMENT;
        }
        std::memcpy(pose.position, pos, sizeof(pos));
    }
    float *angles[4] = {&pose.yaw, &pose.pitch, &pose.fov, &pose.roll};
    for (int i = 0; i < 4; i++) {
        const char *text = texts[1 + i];
        if (!text[0])
            continue;
        float degrees;
        if (!parse_floats(text, &degrees, 1)) {
            std::snprintf(result, size, "the angles are numbers of degrees: yaw=30 pitch=-10 fov=50");
            return Z_ERROR_INVALID_ARGUMENT;
        }
        *angles[i] = degrees * kDegree;
    }
    pose.pitch = clampf(pose.pitch, -kPitchLimit, kPitchLimit);
    if (texts[3][0])
        pose.fov = clampf(pose.fov, kMinFov, kMaxFov);
    zdbg_freecam_set_pose(&pose);
    char where[160];
    pose_sentence(pose, where, sizeof(where));
    std::snprintf(result, size, "the free camera is %s", where);
    return Z_OK;
}

struct SwitchAction {
    const char *id, *label_key, *help_key, *name;
    unsigned bit;
};
const SwitchAction kSwitchActions[] = {
    {"freecam.no_culling", "freecam.action.no_culling", "freecam.action.no_culling.help", "no culling",
     ZDBG_FREECAM_NO_CULLING},
    {"freecam.no_filters", "freecam.action.no_filters", "freecam.action.no_filters.help", "no screen filters",
     ZDBG_FREECAM_NO_FILTERS},
    {"freecam.no_fog", "freecam.action.no_fog", "freecam.action.no_fog.help", "no fog", ZDBG_FREECAM_NO_FOG},
    {"freecam.no_bars", "freecam.action.no_bars", "freecam.action.no_bars.help", "no cut scene bars",
     ZDBG_FREECAM_NO_BARS},
};

int run_switch(void *user, const int *values, const char *const *, char *result, size_t size) {
    const SwitchAction *a = static_cast<const SwitchAction *>(user);
    zdbg_freecam_set_switch(a->bit, values[0] != 0);
    std::snprintf(result, size, "the free camera's switch '%s' is %s", a->name, values[0] ? "on" : "off");
    return Z_OK;
}

int run_pad(void *, const int *values, const char *const *, char *result, size_t size) {
    zdbg_freecam_set_pad(values[0] != 0);
    std::snprintf(result, size, "the gamepad %s the free camera", values[0] ? "flies" : "does not fly");
    return Z_OK;
}

int run_game_keys(void *, const int *values, const char *const *, char *result, size_t size) {
    zdbg_freecam_set_game_keys(values[0] != 0);
    std::snprintf(result, size, "the keyboard %s", values[0] ? "moves the game" : "flies the free camera");
    return Z_OK;
}

int run_speed(void *, const int *, const char *const *texts, char *result, size_t size) {
    float speed;
    if (!parse_floats(texts[0], &speed, 1) || !(speed > 0.0f)) {
        std::snprintf(result, size, "the speed is a number of units per second: freecam.speed value=5");
        return Z_ERROR_INVALID_ARGUMENT;
    }
    zdbg_freecam_set_speed(speed);
    std::snprintf(result, size, "the free camera moves at %.2f units per second", zdbg_freecam_speed());
    return Z_OK;
}

/* ---- Panel ---- */

const char *text(const char *key) {
    return zstr_get(key);
}

bool has_save() {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    return s.save != nullptr;
}

bool game_pose_now(ZdbgFreecamPose *out) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    ZdbgFreecamPose pose;
    if (!s.has_game || !s.game.game_pose || !s.game.game_pose(s.game.user, &pose))
        return false;
    *out = pose;
    return true;
}

/* A slider in degrees for an angle in radians, and a button that resets it. Ctrl and a click on the slider take a
 * typed number, which the limits hold too. True with the new angle in out when the reader changed it. */
bool angle_row(int id, const char *label_key, const char *tip_key, float now, float reset, float lo, float hi,
               float *out) {
    float degrees = now / kDegree;
    bool set = false;
    zdbg_push_id(id);
    if (zdbg_slider_float(text(label_key), &degrees, lo / kDegree, hi / kDegree, "%.2f°")) {
        *out = clampf(degrees * kDegree, lo, hi);
        set = true;
    }
    zdbg_tooltip(text(tip_key));
    zdbg_same_line();
    if (zdbg_button(text("freecam.button.reset"))) {
        *out = reset;
        set = true;
    }
    zdbg_pop_id();
    return set;
}

void draw_panel(void *) {
    const bool on = zdbg_freecam_active();
    const char *refusal = zdbg_freecam_refusal();
    if (!on) {
        zdbg_text_state(ZDBG_STATE_INACTIVE, "%s", text("freecam.state.off"));
        if (refusal) {
            zdbg_text_wrapped("%s", text("freecam.refused"));
        } else if (zdbg_button(text("freecam.button.on"))) {
            zdbg_action_request("freecam.on");
        }
    } else {
        ZdbgFreecamView view;
        zdbg_freecam_view(&view);
        zdbg_text_state(ZDBG_STATE_WARNING, "%s",
                        text(view.attached ? "freecam.state.attached" : "freecam.state.free"));
        if (zdbg_button(text("freecam.button.off")))
            zdbg_action_request("freecam.off");
        zdbg_same_line();
        if (zdbg_button(text("freecam.button.home")))
            zdbg_action_request("freecam.home");
        zdbg_tooltip(text("freecam.tip.home"));
        zdbg_same_line();
        if (zdbg_button(text("freecam.button.player")))
            zdbg_action_request("freecam.player");
        zdbg_tooltip(text("freecam.tip.player"));
        if (has_save()) {
            if (zdbg_button(text("freecam.button.save")))
                zdbg_action_request("freecam.save");
            zdbg_tooltip(text("freecam.tip.save"));
        }
        ZdbgFreecamPose pose;
        if (zdbg_freecam_current_pose(&pose)) {
            char value[96];
            std::snprintf(value, sizeof(value), "%.2f  %.2f  %.2f", pose.position[0], pose.position[1],
                          pose.position[2]);
            if (zdbg_begin_table("freecam.pose", 2, 0)) {
                zdbg_value_row(text("freecam.position"), value, ZDBG_STATE_PLAIN);
                std::snprintf(value, sizeof(value), "%.1f°  %.1f°", std::remainder(pose.yaw, 2.0f * kPi) / kDegree,
                              pose.pitch / kDegree);
                zdbg_value_row(text("freecam.angles"), value, ZDBG_STATE_PLAIN);
                std::snprintf(value, sizeof(value), "%.1f°", pose.fov / kDegree);
                zdbg_value_row(text("freecam.fov"), value, ZDBG_STATE_PLAIN);
                std::snprintf(value, sizeof(value), "%.2f", zdbg_freecam_speed());
                zdbg_value_row(text("freecam.speed"), value, ZDBG_STATE_PLAIN);
                zdbg_end_table();
            }
            /* Reset gives the turn, the tilt and the field of view of the game camera, and no roll. */
            ZdbgFreecamPose reset = pose;
            game_pose_now(&reset);
            reset.roll = 0.0f;
            const float yaw = std::remainder(pose.yaw, 2.0f * kPi);
            const float roll = std::remainder(pose.roll, 2.0f * kPi);
            bool set = angle_row(0, "freecam.yaw", "freecam.tip.yaw", yaw, reset.yaw, -kPi, kPi, &pose.yaw);
            set = angle_row(1, "freecam.pitch", "freecam.tip.pitch", pose.pitch, reset.pitch, -kPitchLimit, kPitchLimit,
                            &pose.pitch) ||
                  set;
            set = angle_row(2, "freecam.roll", "freecam.tip.roll", roll, reset.roll, -kPi, kPi, &pose.roll) || set;
            set = angle_row(3, "freecam.fov", "freecam.tip.fov", pose.fov, reset.fov, kMinFov, kMaxFov, &pose.fov) || set;
            if (set)
                zdbg_freecam_set_pose(&pose);
        } else {
            zdbg_text_wrapped("%s", text("freecam.no_world"));
        }
        float speed = zdbg_freecam_speed();
        if (zdbg_slider_float(text("freecam.speed"), &speed, kMinSpeed, kMaxSpeed, "%.2f"))
            zdbg_freecam_set_speed(speed);
        zdbg_tooltip(text("freecam.tip.speed"));
    }
    zdbg_separator();
    for (const SwitchAction &a : kSwitchActions) {
        bool value = (g_switches.load() & a.bit) != 0;
        if (zdbg_checkbox(text(a.label_key), &value))
            zdbg_freecam_set_switch(a.bit, value);
        zdbg_tooltip(text(a.help_key));
    }
    bool game_keys = zdbg_freecam_game_keys();
    if (zdbg_checkbox(text("freecam.action.game_keys"), &game_keys))
        zdbg_freecam_set_game_keys(game_keys);
    zdbg_tooltip(text("freecam.action.game_keys.help"));
    bool pad = zdbg_freecam_pad();
    if (zdbg_checkbox(text("freecam.action.pad"), &pad))
        zdbg_freecam_set_pad(pad);
    zdbg_tooltip(text("freecam.action.pad.help"));
    zdbg_separator();
    zdbg_text_wrapped("%s", text("freecam.keys"));
    if (zdbg_freecam_pad())
        zdbg_text_wrapped("%s", text("freecam.keys.pad"));
    zdbg_text_wrapped("%s", text("freecam.limits"));
}

} // namespace

void zdbg_freecam_set_game(const ZdbgFreecamGame *game) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    s.has_game = game != nullptr;
    s.game = game ? *game : ZdbgFreecamGame{};
}

bool zdbg_freecam_active(void) {
    return g_active.load(std::memory_order_acquire);
}

bool zdbg_freecam_view(ZdbgFreecamView *out) {
    if (!zdbg_freecam_active())
        return false;
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    out->attached = s.attached;
    out->pose = s.pose;
    out->serial = s.serial;
    return true;
}

unsigned zdbg_freecam_switches(void) {
    return zdbg_freecam_active() ? g_switches.load(std::memory_order_relaxed) : 0u;
}

void zdbg_freecam_set_switch(unsigned bit, bool on) {
    unsigned now = g_switches.load();
    g_switches.store(on ? (now | bit) : (now & ~bit));
}

const char *zdbg_freecam_refusal(void) {
    if (zi_record_active())
        return "an input recording is being made, and the free camera would change its pictures";
    if (zi_replay_active())
        return "an input recording plays, and the free camera would change its pictures";
    return nullptr;
}

int zdbg_freecam_enable(bool on, bool force, char *why, size_t size) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    if (on == zdbg_freecam_active())
        return Z_OK;
    if (on) {
        const char *refusal = zdbg_freecam_refusal();
        if (refusal && !force) {
            if (why)
                std::snprintf(why, size, "the free camera cannot be turned on: %s (force=1 turns it on anyway)",
                              refusal);
            zlog_write(log_channel(), ZLOG_INFO, "the free camera is refused: %s", refusal);
            return Z_ERROR_BUSY;
        }
        s.attached = true;
        s.velocity[0] = s.velocity[1] = s.velocity[2] = 0.0f;
        s.last_turn_ns = 0;
        changed(s);
        g_active.store(true, std::memory_order_release);
        if (s.pad)
            take_pad(s, true);
        zlog_write(log_channel(), ZLOG_INFO, "the free camera is on%s", refusal ? " (forced during a recording)" : "");
    } else {
        g_active.store(false, std::memory_order_release);
        release(s);
        take_pad(s, false);
        changed(s);
        zlog_write(log_channel(), ZLOG_INFO, "the free camera is off");
    }
    return Z_OK;
}

void zdbg_freecam_home(void) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    s.attached = true;
    s.velocity[0] = s.velocity[1] = s.velocity[2] = 0.0f;
    changed(s);
}

int zdbg_freecam_to_player(void) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    return to_player_locked(s);
}

void zdbg_freecam_set_pose(const ZdbgFreecamPose *pose) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    s.pose = *pose;
    s.attached = false;
    s.velocity[0] = s.velocity[1] = s.velocity[2] = 0.0f;
    changed(s);
}

bool zdbg_freecam_current_pose(ZdbgFreecamPose *out) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    if (!s.attached) {
        *out = s.pose;
        return true;
    }
    return s.has_game && s.game.game_pose && s.game.game_pose(s.game.user, out);
}

void zdbg_freecam_set_orbit_point(const float point[3]) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    s.has_orbit_point = point != nullptr;
    if (point)
        std::memcpy(s.orbit_point, point, sizeof(s.orbit_point));
}

float zdbg_freecam_speed(void) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    return s.speed;
}

void zdbg_freecam_set_speed(float units_per_second) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    s.speed = clampf(units_per_second, kMinSpeed, kMaxSpeed);
}

void zdbg_freecam_set_fov(float radians) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    set_fov_locked(s, radians);
}

void zdbg_freecam_set_pad(bool on) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    s.pad = on;
    take_pad(s, on && zdbg_freecam_active());
}

void zdbg_freecam_set_game_keys(bool on) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    if (s.game_keys == on)
        return;
    s.game_keys = on;
    /* Keys the camera held stop moving it. The game never saw them pressed. */
    std::memset(s.keys, 0, sizeof(s.keys));
    zlog_write(log_channel(), ZLOG_INFO, on ? "the keyboard moves the game, the mouse still looks"
                                            : "the keyboard flies the free camera");
}

bool zdbg_freecam_game_keys(void) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    return s.game_keys;
}

bool zdbg_freecam_pad(void) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    return s.pad;
}

bool zdbg_freecam_event(const ZpEvent *event, int phase) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    /* The gamepad's sticks are followed whether the camera is on or not, to give them back. */
    if (event->type == ZP_EVENT_GAMEPAD_AXIS && phase == ZDBG_FREECAM_BEFORE_OVERLAY)
        s.axes[{event->a, event->b}] = event->c;
    if (event->type == ZP_EVENT_GAMEPAD_REMOVED) {
        for (auto it = s.axes.begin(); it != s.axes.end();)
            it = it->first.first == event->a ? s.axes.erase(it) : std::next(it);
    }
    if (event->type == ZP_EVENT_FOCUS_LOST) {
        release(s);
        if (!zp_gamepad_background_events()) {
            for (auto &entry : s.axes)
                entry.second = 0;
        }
        return false;
    }
    /* A key let go is let go for the camera whoever uses the event. */
    if (event->type == ZP_EVENT_KEY_UP && event->a >= 0 && event->a < 256)
        s.keys[event->a] = false;
    if (!zdbg_freecam_active())
        return false;
    const bool held = s.looking || s.orbiting;
    if (phase == ZDBG_FREECAM_BEFORE_OVERLAY) {
        /* While the mouse looks or orbits, its motion and the button's release are the camera's. */
        if (!held)
            return false;
        if (event->type == ZP_EVENT_MOUSE_MOVE) {
            if (s.looking)
                turn_view(s, -event->dx * kMouseTurn, -event->dy * kMouseTurn);
            else
                orbit(s, -event->dx * kMouseTurn, -event->dy * kMouseTurn);
            return true;
        }
        if (event->type == ZP_EVENT_MOUSE_BUTTON && !event->b &&
            ((s.looking && event->a == kMouseRight) || (s.orbiting && event->a == kMouseLeft))) {
            s.looking = s.orbiting = false;
            set_relative(s, false);
            /* The game's input never saw the press: the release is the camera's alone. */
            return true;
        }
        return false;
    }
    switch (event->type) {
    case ZP_EVENT_KEY_DOWN:
        if (event->a == kKeyF10) {
            if (!event->b)
                zdbg_freecam_set_game_keys(!s.game_keys);
            return true;
        }
        if (!camera_key(event->a))
            return false;
        if (s.game_keys) {
            /* The game gets the key. Alt is still followed for orbiting and the field of view. */
            if (event->a == kKeyLeftAlt || event->a == kKeyRightAlt)
                s.keys[event->a] = true;
            return false;
        }
        if (!event->b) {
            s.keys[event->a] = true;
            if (event->a == kKeyHome)
                zdbg_freecam_home();
            else if (event->a == kKeyP)
                to_player_locked(s);
            else if (event->a == kKeySlash)
                set_roll_locked(s, 0.0f);
            else if (event->a == kKeyK)
                zdbg_action_request("freecam.save");
            else if (event->a == kKeyLeftBracket || event->a == kKeyRightBracket) {
                ZdbgFreecamPose pose;
                if (zdbg_freecam_current_pose(&pose))
                    set_fov_locked(s, pose.fov + (event->a == kKeyLeftBracket ? -kFovStep : kFovStep));
            }
        }
        return true;
    case ZP_EVENT_KEY_UP:
        if (event->a >= 0 && event->a < 256)
            s.keys[event->a] = false;
        /* A key the game saw pressed before the camera came on is released for it too. */
        return false;
    case ZP_EVENT_MOUSE_BUTTON:
        if (event->b && event->a == kMouseRight && !s.orbiting) {
            if (detach(s)) {
                s.looking = true;
                set_relative(s, true);
            }
            return true;
        }
        if (event->b && event->a == kMouseLeft && alt(s) && !s.looking) {
            begin_orbit(s);
            return true;
        }
        return false;
    case ZP_EVENT_MOUSE_WHEEL: {
        const float notches = event->y;
        if (notches == 0.0f)
            return true;
        if (alt(s)) {
            ZdbgFreecamPose pose;
            if (zdbg_freecam_current_pose(&pose))
                set_fov_locked(s, pose.fov - notches * kFovStep);
        } else {
            s.speed = clampf(s.speed * std::pow(kSpeedStep, notches), kMinSpeed, kMaxSpeed);
            s.speed_shown = false;
        }
        return true;
    }
    case ZP_EVENT_GAMEPAD_AXIS: return s.pad;
    default: return false;
    }
}

void zdbg_freecam_turn(uint64_t now_ns, bool input_blocked) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    float dt = s.last_turn_ns ? static_cast<float>(static_cast<double>(now_ns - s.last_turn_ns) * 1e-9) : 0.0f;
    s.last_turn_ns = now_ns;
    if (!s.speed_shown) {
        s.speed_shown = true;
        s.speed_changed_ns = now_ns ? now_ns : 1;
    }
    if (!zdbg_freecam_active())
        return;
    if (input_blocked) {
        release(s);
        return;
    }
    if (!(dt > 0.0f))
        return;
    if (dt > kMaxStep)
        dt = kMaxStep;
    /* The direction asked for, in the camera's frame: x right, y world up, z forward. */
    float ask[3] = {0.0f, 0.0f, 0.0f};
    ask[0] = (key(s, kKeyD) ? 1.0f : 0.0f) - (key(s, kKeyA) ? 1.0f : 0.0f);
    ask[1] = (key(s, kKeyE) || key(s, kKeySpace) ? 1.0f : 0.0f) - (key(s, kKeyQ) ? 1.0f : 0.0f);
    ask[2] = (key(s, kKeyW) ? 1.0f : 0.0f) - (key(s, kKeyS) ? 1.0f : 0.0f);
    const float turn = kKeyTurn * dt * (shift(s) ? kFastFactor : 1.0f) * (ctrl(s) ? kSlowFactor : 1.0f);
    float look_yaw = ((key(s, kKeyLeft) ? 1.0f : 0.0f) - (key(s, kKeyRight) ? 1.0f : 0.0f)) * turn;
    float look_pitch = ((key(s, kKeyUp) ? 1.0f : 0.0f) - (key(s, kKeyDown) ? 1.0f : 0.0f)) * turn;
    if (s.pad) {
        ask[0] += axis_value(s, kAxisLeftX);
        ask[2] -= axis_value(s, kAxisLeftY);
        ask[1] += std::fmax(0.0f, axis_value(s, kAxisRightTrigger)) - std::fmax(0.0f, axis_value(s, kAxisLeftTrigger));
        look_yaw -= axis_value(s, kAxisRightX) * kPadTurn * dt;
        look_pitch -= axis_value(s, kAxisRightY) * kPadTurn * dt;
    }
    if (look_yaw != 0.0f || look_pitch != 0.0f)
        turn_view(s, look_yaw, look_pitch);
    const float roll = (key(s, kKeyComma) ? 1.0f : 0.0f) - (key(s, kKeyPeriod) ? 1.0f : 0.0f);
    if (roll != 0.0f && detach(s))
        set_roll_locked(s, s.pose.roll + roll * turn);
    float length = std::sqrt(ask[0] * ask[0] + ask[1] * ask[1] + ask[2] * ask[2]);
    if (length > 1.0f)
        for (float &a : ask)
            a /= length;
    float speed = s.speed * (shift(s) ? kFastFactor : 1.0f) * (ctrl(s) ? kSlowFactor : 1.0f);
    float target[3] = {0.0f, 0.0f, 0.0f};
    if (length > 0.0f) {
        if (!detach(s))
            return;
        float f[3], r[3];
        forward_of(s.pose.yaw, s.pose.pitch, f);
        right_of(s.pose.yaw, r);
        for (int i = 0; i < 3; i++)
            target[i] = (r[i] * ask[0] + f[i] * ask[2]) * speed;
        target[1] += ask[1] * speed;
    }
    const float blend = 1.0f - std::exp(-dt / kMoveEase);
    bool moving = false;
    for (int i = 0; i < 3; i++) {
        s.velocity[i] += (target[i] - s.velocity[i]) * blend;
        if (std::fabs(s.velocity[i]) < 1e-4f * s.speed && target[i] == 0.0f)
            s.velocity[i] = 0.0f;
        moving = moving || s.velocity[i] != 0.0f;
    }
    if (moving && !s.attached) {
        for (int i = 0; i < 3; i++)
            s.pose.position[i] += s.velocity[i] * dt;
        changed(s);
    }
}

bool zdbg_freecam_notice(uint64_t now_ns, char *out, size_t size) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    if (!zdbg_freecam_active() || !s.speed_changed_ns || now_ns - s.speed_changed_ns > kNoticeTime)
        return false;
    std::snprintf(out, size, "%s: %.2f", zstr_get("freecam.notice.speed"), s.speed);
    return true;
}

void zdbg_freecam_release_input(void) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    release(s);
}

void zdbg_freecam_set_platform(ZpWindow *window, void (*game_input)(const ZpEvent *event)) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    s.window = window;
    s.game_input = game_input;
}

void zdbg_freecam_set_save(ZdbgFreecamSave save, void *user) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    s.save = save;
    s.save_user = user;
}

bool zdbg_freecam_mouse_held(void) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    return s.looking || s.orbiting;
}

void zdbg_freecam_register(bool with_panel) {
    if (with_panel) {
        ZdbgPanelDesc panel = {};
        panel.id = "base.freecam";
        panel.title_key = "freecam.title";
        panel.group = ZDBG_GROUP_GRAPHICS;
        panel.audience = ZDBG_FOR_TESTER;
        panel.help_key = "freecam.help";
        panel.draw = draw_panel;
        zdbg_add_panel(&panel);
    }
    ZdbgActionDesc action = {};
    action.audience = ZDBG_FOR_TESTER;
    action.safe_point = ZDBG_AT_ANY_FRAME;
    static const ZdbgParam kOnParams[] = {{"force", ZDBG_PARAM_BOOL, 0, 0, 0, nullptr}};
    action.id = "freecam.on";
    action.label_key = "freecam.action.on";
    action.help_key = "freecam.action.on.help";
    action.params = kOnParams;
    action.param_count = 1;
    action.run = run_on;
    zdbg_add_action(&action);
    action.id = "freecam.off";
    action.label_key = "freecam.action.off";
    action.help_key = "freecam.action.off.help";
    action.params = nullptr;
    action.param_count = 0;
    action.run = run_off;
    zdbg_add_action(&action);
    action.id = "freecam.home";
    action.label_key = "freecam.action.home";
    action.help_key = "freecam.action.home.help";
    action.unavailable = need_on;
    action.run = run_home;
    zdbg_add_action(&action);
    action.id = "freecam.player";
    action.label_key = "freecam.action.player";
    action.help_key = "freecam.action.player.help";
    action.run = run_player;
    zdbg_add_action(&action);
    action.id = "freecam.save";
    action.label_key = "freecam.action.save";
    action.help_key = "freecam.action.save.help";
    action.run = run_save;
    zdbg_add_action(&action);
    action.unavailable = nullptr;
    static const ZdbgParam kSetParams[] = {
        {"pos", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr},   {"yaw", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr},
        {"pitch", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr}, {"fov", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr},
        {"roll", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr},  {"force", ZDBG_PARAM_BOOL, 0, 0, 0, nullptr}};
    action.id = "freecam.set";
    action.label_key = "freecam.action.set";
    action.help_key = "freecam.action.set.help";
    action.params = kSetParams;
    action.param_count = 6;
    action.run = run_set;
    zdbg_add_action(&action);
    static const ZdbgParam kSwitchParams[] = {{"on", ZDBG_PARAM_BOOL, 0, 0, 1, nullptr}};
    for (const SwitchAction &a : kSwitchActions) {
        action.id = a.id;
        action.label_key = a.label_key;
        action.help_key = a.help_key;
        action.params = kSwitchParams;
        action.param_count = 1;
        action.run = run_switch;
        action.user = const_cast<SwitchAction *>(&a);
        zdbg_add_action(&action);
    }
    action.user = nullptr;
    action.id = "freecam.pad";
    action.label_key = "freecam.action.pad";
    action.help_key = "freecam.action.pad.help";
    action.params = kSwitchParams;
    action.param_count = 1;
    action.run = run_pad;
    zdbg_add_action(&action);
    action.id = "freecam.game_keys";
    action.label_key = "freecam.action.game_keys";
    action.help_key = "freecam.action.game_keys.help";
    action.run = run_game_keys;
    zdbg_add_action(&action);
    static const ZdbgParam kSpeedParams[] = {{"value", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr}};
    action.id = "freecam.speed";
    action.label_key = "freecam.action.speed";
    action.help_key = "freecam.action.speed.help";
    action.params = kSpeedParams;
    action.param_count = 1;
    action.run = run_speed;
    zdbg_add_action(&action);
}

void zdbg_freecam_reset(void) {
    State &s = g();
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    g_active.store(false);
    g_switches.store(0);
    s.has_game = false;
    s.game = {};
    s.window = nullptr;
    s.game_input = nullptr;
    s.save = nullptr;
    s.save_user = nullptr;
    s.attached = true;
    s.pose = {};
    s.speed = kDefaultSpeed;
    s.has_orbit_point = false;
    s.pad = false;
    s.game_keys = false;
    s.pad_taken = false;
    s.axes.clear();
    release(s);
    s.last_turn_ns = 0;
    s.speed_changed_ns = 0;
    s.speed_shown = true;
    changed(s);
}
