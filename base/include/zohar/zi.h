/* Input: logical pads built from gamepads, the keyboard and the mouse, with remapping
 * and a per-frame record and replay.
 *
 * The module is fed with platform events on the main thread. The pad state is latched
 * once per logic frame by zi_frame_advance, so every read within a frame agrees and a
 * replay gives the game exactly what the recording gave it. zi_pad_poll may be called
 * from any thread. */
#ifndef ZOHAR_ZI_H
#define ZOHAR_ZI_H

#include "zohar/zbase.h"
#include "zohar/zp.h"

ZOHAR_EXTERN_C_BEGIN

#define ZI_PORTS 2

/* Button bits of a logical pad, in the original controller's layout. A set bit is a pressed button. */
enum {
    ZI_SELECT = 0x0001,
    ZI_L3 = 0x0002,
    ZI_R3 = 0x0004,
    ZI_START = 0x0008,
    ZI_UP = 0x0010,
    ZI_RIGHT = 0x0020,
    ZI_DOWN = 0x0040,
    ZI_LEFT = 0x0080,
    ZI_L2 = 0x0100,
    ZI_R2 = 0x0200,
    ZI_L1 = 0x0400,
    ZI_R1 = 0x0800,
    ZI_TRIANGLE = 0x1000,
    ZI_CIRCLE = 0x2000,
    ZI_CROSS = 0x4000,
    ZI_SQUARE = 0x8000
};
enum { ZI_KIND_NONE = 0, ZI_KIND_DIGITAL = 1, ZI_KIND_ANALOG = 2 };

typedef struct ZiPadState {
    uint16_t buttons;    /* ZI_ bits */
    uint8_t sticks[4];   /* right x, right y, left x, left y: 0 to 255, 128 at rest */
    uint8_t pressure[8]; /* all 0: pressure is reported as absent */
    uint8_t connected, kind;
} ZiPadState;

/* Logical controls a source can be bound to: the sixteen buttons by bit index 0 to 15, then the stick directions. */
enum {
    ZI_CONTROL_BUTTON_FIRST = 0, /* + bit index */
    ZI_CONTROL_LEFT_STICK_LEFT = 16,
    ZI_CONTROL_LEFT_STICK_RIGHT,
    ZI_CONTROL_LEFT_STICK_UP,
    ZI_CONTROL_LEFT_STICK_DOWN,
    ZI_CONTROL_RIGHT_STICK_LEFT,
    ZI_CONTROL_RIGHT_STICK_RIGHT,
    ZI_CONTROL_RIGHT_STICK_UP,
    ZI_CONTROL_RIGHT_STICK_DOWN,
    ZI_CONTROL_COUNT
};
enum {
    ZI_SOURCE_KEY = 1,            /* code: scancode */
    ZI_SOURCE_MOUSE_BUTTON = 2,   /* code: button number, 1 left, 2 middle, 3 right, 4 and 5 the side buttons */
    ZI_SOURCE_PAD_BUTTON = 3,     /* code: gamepad button */
    ZI_SOURCE_PAD_AXIS_PLUS = 4,  /* code: gamepad axis, positive half */
    ZI_SOURCE_PAD_AXIS_MINUS = 5, /* code: gamepad axis, negative half */
    ZI_SOURCE_MOUSE_WHEEL = 6     /* code: ZI_WHEEL_, a press for the logic frame in which the wheel turned */
};
enum { ZI_WHEEL_UP = 0, ZI_WHEEL_DOWN = 1, ZI_WHEEL_LEFT = 2, ZI_WHEEL_RIGHT = 3 };

/* One source driving one logical control. A digital source (key, button, wheel) drives a button
 * when held and a stick direction fully. An axis drives a button when pushed past the threshold
 * and a stick direction by how far it is pushed past the dead zone, scaled by the profile's
 * sensitivity. Several bindings may drive one control: the one pushed furthest counts. */
typedef struct ZiBinding {
    uint8_t control; /* ZI_CONTROL_ */
    uint8_t source;  /* ZI_SOURCE_ */
    uint16_t code;
    uint8_t threshold; /* an axis on a button: percent of its travel that presses it, 0 for the profile's */
    uint8_t dead_zone; /* an axis on a stick direction: percent of its travel read as rest, 0 for the profile's */
    uint8_t mode;      /* ZI_MODE_: how the source's press becomes the control's, 0 for the press itself */
    /* A combination: when source2 is set, the binding presses only while that source (a modifier
     * key, or a second gamepad button or trigger) is held together with source. Never a wheel. */
    uint8_t source2; /* ZI_SOURCE_, 0 for none */
    uint16_t code2;
} ZiBinding;
/* What a press of a source does to its control. Held: the control is pressed while the source is.
 * Toggle: each press of the source switches the control on or off, so the control stays pressed
 * after the source is let go. Turbo: while the source is held the control is pressed and let go
 * again over and over, every ZiTuning.turbo_frames logic frames. All of them are worked out when
 * the pad is latched, so a recording holds their result. */
enum { ZI_MODE_HELD = 0, ZI_MODE_TOGGLE = 1, ZI_MODE_TURBO = 2, ZI_MODE_COUNT };

/* A logical control as a game names it: the name is the one the settings file uses. A
 * remapping screen shows the interface string "input.action." and the name (zstr.h). */
typedef struct ZiAction {
    const char *name;
    uint8_t control; /* ZI_CONTROL_ */
} ZiAction;

/* A profile is the set of bindings of one kind of device, with its tuning. "keyboard" holds the
 * keyboard and mouse, "gamepad" serves every gamepad whose model has no profile of its own, and
 * any other id is the model of a gamepad as ZP_EVENT_GAMEPAD_ADDED reports it in its text. */
#define ZI_PROFILE_KEYBOARD "keyboard"
#define ZI_PROFILE_GAMEPAD "gamepad"
#define ZI_MAX_BINDINGS 256

typedef struct ZiTuning {
    uint8_t dead_zone;          /* percent of an axis's travel read as rest when it drives a stick, 0 to 90 */
    uint8_t threshold;          /* percent of an axis's travel that presses a button, 1 to 100 */
    uint16_t stick_sensitivity; /* percent: the factor on an axis's travel past the dead zone, 10 to 400 */
    /* What follows is off in the built-in tuning, so a profile that does not name it behaves as before. */
    uint8_t invert;       /* ZI_INVERT_ bits: the stick axes (of the pad the game reads) whose two directions swap */
    uint8_t swap_sticks;  /* nonzero: the sources of the left stick drive the right stick and the other way round */
    uint8_t round_sticks; /* ZI_ROUND_ bits: the sticks whose dead zone is a circle, not a square on each axis */
    uint8_t turbo_frames; /* logic frames of a turbo binding's press, and of its release, 1 to 60, 0 for 2 */
} ZiTuning;
/* The sticks as the game reads them, after swap_sticks. A square dead zone cuts each axis of a
 * stick by itself, as the module always did. A round one cuts the stick as a whole, from its
 * two axes together, so that a diagonal does not need a harder push. */
enum { ZI_INVERT_RIGHT_X = 1, ZI_INVERT_RIGHT_Y = 2, ZI_INVERT_LEFT_X = 4, ZI_INVERT_LEFT_Y = 8 };
enum { ZI_ROUND_LEFT = 1, ZI_ROUND_RIGHT = 2 };

/* Capture states, see zi_capture_begin. */
enum {
    ZI_CAPTURE_IDLE = 0,
    ZI_CAPTURE_WAITING = 1,
    ZI_CAPTURE_DONE = 2,
    ZI_CAPTURE_CANCELLED = 3,
    ZI_CAPTURE_TIMED_OUT = 4
};

/* A gamepad as the module knows it. */
typedef struct ZiDeviceInfo {
    int device;       /* the platform's gamepad id */
    int port;         /* the pad it drives, -1 for none */
    char model[32];   /* as reported when it connected, "" when unknown */
    int family;       /* ZI_FAMILY_: whose layout and button names the gamepad has */
    int player_index; /* the platform's player index (0 for player 1), -1 when unknown */
} ZiDeviceInfo;
/* The make of a gamepad, for the names of its buttons: the face buttons are in the same places
 * on all of them but are called differently. Generic is any other make, shown by position. */
/* Shapes: the face buttons are a cross, a circle, a square and a triangle. */
enum { ZI_FAMILY_GENERIC = 0, ZI_FAMILY_XBOX = 1, ZI_FAMILY_SHAPES = 2, ZI_FAMILY_NINTENDO = 3 };
/* The family a model id ("pad-VVVV-PPPP", see zp_gamepad_model) belongs to by its USB vendor,
 * for a profile whose gamepad is not connected now. */
int zi_model_family(const char *model);

/* Button symbols. The games name and draw the console controller's buttons (cross, circle,
 * square, triangle, L1 to R3, select, start). A game asks zi_button_symbols which set to show at
 * this moment: the console's own, or the Xbox one (A, B, X, Y, LB, RB, LT, RT, LS, RS, back,
 * start) in the same places by position, as the default gamepad bindings put them. It is a display
 * matter only: the answer never reaches the pad states or a recording, and game logic must not read
 * it. The answer can change from one call to the next, so a game asks each time it draws. */
enum { ZI_SYMBOLS_ORIGINAL = 0, ZI_SYMBOLS_XBOX = 1 };
/* The set to show now: ZI_SYMBOLS_ORIGINAL or ZI_SYMBOLS_XBOX. One atomic read, safe from any
 * thread and cheap enough for every symbol of every frame.
 *
 * With the choice ZI_SYMBOLS_AUTO the gamepad that drives pad 1 (port 0) decides: one of family XBOX or
 * GENERIC gives the Xbox set, any other (SHAPES, and NINTENDO, whose letters sit in other places) the
 * console's set. With no gamepad on pad 1 the answer is the console's set. The keyboard used beside a
 * gamepad changes nothing, and the answer changes the moment a gamepad takes or leaves pad 1.
 * During a replay, and while the devices do not drive the game (zi_set_symbols_follow_devices), auto
 * answers the console's set. A forced set (zi_set_button_symbols) is answered always. */
int zi_button_symbols(void);
/* The setting input.button_symbols: ZI_SYMBOLS_AUTO, or a set to show always. zi_init sets auto. */
enum { ZI_SYMBOLS_AUTO = -1 };
void zi_set_button_symbols(int choice);
/* Whether auto may follow the devices (on after zi_init). The program turns it off for a run whose
 * pads stay at rest (--no-input), so that its pictures do not depend on what is plugged in. */
void zi_set_symbols_follow_devices(bool follow);
/* Whether Cross and Circle (or Xbox A and B) are swapped in-game (input.swap_confirm). One atomic
 * read, safe from any thread and cheap enough for every symbol of every frame. Reset to false in
 * zi_init. */
bool zi_swap_confirm(void);
void zi_set_swap_confirm(bool swap);

/* Resets the pads, the devices, the profiles to the built-in ones and the pad rules to "auto".
 * The action table is kept. */
void zi_init(void);
void zi_shutdown(void);
/* Feeds a platform event. Gamepads go to the pads by the rules of zi_port_set_gamepad as they
 * appear, and their model is the text of ZP_EVENT_GAMEPAD_ADDED. */
void zi_handle_event(const ZpEvent *event);
/* While blocked the game sees pads at rest (the overlay has the input). */
void zi_set_blocked(bool blocked);

/* Latches the pad states for the next logic frame. Called once per logic frame.
 * During a replay the states come from the recording instead of the devices. */
void zi_frame_advance(void);
/* Latches the devices' state as it is now without starting a frame of input: for a rendered
 * frame that starts no logic frame, whose code reads what is held (sticks, held buttons) but
 * takes no presses. Does nothing while a recording is replayed, whose records are the frames. */
void zi_frame_refresh(void);
/* Marks an anchor reached in the current logic frame, for recordings. */
void zi_anchor(uint32_t anchor_id);
void zi_pad_poll(int port, ZiPadState *out);
/* Motor strengths 0 to 255, as the game sets them. They last until changed. */
void zi_pad_rumble(int port, uint8_t small_motor, uint8_t large_motor);

/* What a game's controls are. The table must outlive the module. Null gives the console pad's
 * own table back, which is also what the module starts with. Every pad has the same actions:
 * a device drives the actions of the pad it is assigned to. */
void zi_set_actions(const ZiAction *actions, int count);
/* The current table, with its length in count. Owned by the module or by the game. */
const ZiAction *zi_actions(int *count);
/* The action of a control in the current table, or null. */
const ZiAction *zi_action_of_control(int control);

/* Creates or replaces a profile. It applies from the next latch, to the devices of that kind
 * connected now or later. The keyboard profile takes key and mouse sources only, the others
 * gamepad sources only. tuning may be null for the built-in tuning. */
int zi_profile_set(const char *id, const ZiBinding *bindings, int count, const ZiTuning *tuning);
/* Copies at most max bindings and the tuning (either may be null). Returns the number of
 * bindings of the profile, or Z_ERROR_NOT_FOUND. */
int zi_profile_get(const char *id, ZiBinding *out, int max, ZiTuning *tuning);
/* Removes a model's profile: its gamepads use the gamepad profile again. The keyboard and
 * gamepad profiles cannot be removed. */
int zi_profile_remove(const char *id);
/* The built-in profile of the keyboard (keyboard true) or of a gamepad. Returns the count. */
int zi_profile_defaults(bool keyboard, ZiBinding *out, int max, ZiTuning *tuning);

/* Bindings as text, the form of the settings file: entries "ACTION=SOURCE SOURCE" joined by
 * "; ", in the order of the action table. A source is key:NAME, mouse:left|middle|right|x1|x2,
 * mouse:wheelup|wheeldown|wheelleft|wheelright, pad:BUTTON or axis:AXIS+ / axis:AXIS-, the
 * last with /threshold=N and /dead_zone=N where the binding has its own. Writes at most size
 * bytes with the terminator and returns the length the whole text needs. */
size_t zi_bindings_format(const ZiBinding *bindings, int count, char *out, size_t size);
/* Parses that form. Unknown actions and sources are skipped and counted in skipped (may be
 * null). Returns the number of bindings written, at most max. */
int zi_bindings_parse(const char *text, ZiBinding *out, int max, int *skipped);
/* One source as text (the control is not written), and back. */
size_t zi_source_format(const ZiBinding *binding, char *out, size_t size);
int zi_source_parse(const char *text, ZiBinding *out);

/* Devices and pads. The keyboard and mouse drive one pad. Each pad takes a gamepad by its rule:
 * "auto" takes a gamepad automatically (preferring a gamepad whose platform player index matches
 * the pad over connection order), "none" takes no gamepad, and a model id takes a gamepad of that
 * model. A gamepad keeps its pad while it stays connected unless a better player-index match
 * arrives or it claims an empty "auto" pad 1 on a button press; a pad that loses its gamepad takes
 * the next free one by its rule. The connected gamepads in the order they connected; returns their
 * number. */
int zi_gamepad_list(ZiDeviceInfo *out, int max);
/* The pad (0 for pad 1, 1 for pad 2) driven by a connected gamepad, or -1 if none. */
int zi_gamepad_port(int device);
/* The pad of the keyboard and mouse, -1 for none. */
void zi_keyboard_set_port(int port);
int zi_keyboard_port(void);
/* Sets a pad's rule and assigns the connected gamepads again by the rules, in connection order. */
int zi_port_set_gamepad(int port, const char *rule);

/* Capture of a new source for a profile: the next key, mouse button or wheel turn for the
 * keyboard profile, the next gamepad button or axis pushed past half way for a gamepad profile
 * (any gamepad for "gamepad", a gamepad of that model otherwise). Escape cancels. The times are
 * of one monotonic clock that the caller chooses, zp_time_ns in the program. The profile id
 * ZI_PROFILE_ANY takes a source of any device, for controls of the program itself. */
#define ZI_PROFILE_ANY "any"
int zi_capture_begin(const char *profile, uint64_t deadline_ns);
/* With ZI_CAPTURE_COMBINATION the capture also takes a combination: a first press that is still
 * held when a second source is pressed ends with both (the first in source2 and code2, the
 * second in source and code), and a first press let go alone ends with that source alone. A
 * wheel turn never waits. */
#define ZI_CAPTURE_COMBINATION 1
int zi_capture_begin_ex(const char *profile, uint64_t deadline_ns, int flags);
/* WAITING while it waits. An outcome is returned once, with the source in out for DONE (the
 * control and the per-binding fields are left as they were, but source2 and code2 are set or cleared),
 * and the capture is IDLE after it. */
int zi_capture_poll(uint64_t now_ns, ZiBinding *out);
void zi_capture_cancel(void);

/* Record and replay of the latched pad states, one record per logic frame. A recording starts
 * with a header (its game, the field rate it was made at, the start state) followed by the
 * records, each with the anchors marked in its frame. */
int zi_record_start(const char *path, const char *game_id, uint32_t rate_millihertz, const char *start_state);
int zi_record_stop(void);
/* Z_ERROR_FORMAT for a file that is not a recording, Z_ERROR_UNSUPPORTED for another version,
 * Z_ERROR_CORRUPT when the records do not end with the file (cut or damaged). */
int zi_replay_start(const char *path);
/* The header of the recording that the last zi_replay_start accepted, for the caller to check
 * against the game it runs. */
typedef struct ZiReplayInfo {
    char game_id[9];          /* at most 8 characters */
    uint32_t rate_millihertz; /* the field rate the recording was made at */
    char start_state[65];
    uint64_t frames; /* records in the file */
} ZiReplayInfo;
/* Z_ERROR_NOT_FOUND when no recording was accepted. */
int zi_replay_info(ZiReplayInfo *out);
int zi_replay_active(void);
int zi_record_active(void);
/* Frames latched since zi_init, and frames left in the replay. */
uint64_t zi_frame_count(void);
uint64_t zi_replay_frames_left(void);

ZOHAR_EXTERN_C_END

#endif
