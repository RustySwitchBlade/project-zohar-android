/* The input options of the program: named profiles of controls, the program's own controls, and
 * which device drives which pad. They live in the settings registry under input.*, with
 * descriptions that the saved file shows, and the input module follows every change at once.
 *
 * A PROFILE here is what a player calls a control profile: one complete set of bindings that can be
 * named, copied, deleted and chosen, for all games or for one game. The input module's own word
 * "profile" is the bindings of one kind of device; to tell them apart this file calls the player's
 * a scheme (InputScheme) and the module's a device profile (InputProfileOptions). A scheme holds
 * the device profiles of the keyboard and mouse, of any gamepad, and of each gamepad model that has
 * one of its own, and a turbo speed. The first scheme, "default", is the program's own layout: it
 * cannot be deleted or renamed and "restore" puts it back as it was.
 *
 * Which scheme is in effect: the choice for the running game if it has one, else the choice for
 * all games, else "default". The operations below that take a device profile id work on the scheme
 * being edited, which follows the one in effect unless the screen names another.
 *
 * A device profile's bindings are one text option in the form of zi_bindings_format. A model's
 * options start as "as the gamepad profile" field by field, so a model gets a profile of its own
 * only where it differs.
 *
 * The program's own controls (program_controls.h) are bindable too: each is one text option of
 * sources, shared by all schemes, edited with the same capture and conflict rules. */
#ifndef ZOHAR_APP_INPUT_OPTIONS_H
#define ZOHAR_APP_INPUT_OPTIONS_H

#include "zohar/zcfg.h"
#include "zohar/zi.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

/* The value of a model's bindings option for a profile without any binding ("" is the gamepad
 * profile's bindings). */
#define INPUT_NO_BINDINGS "none"
/* The first scheme: the program's own layout. */
#define INPUT_SCHEME_DEFAULT "default"
/* How long a capture of a new source waits for a press. */
const uint64_t kInputCaptureNs = 5000000000ull;

/* The tuning of a gamepad profile, in the order of the options. A model's value of -1 follows the gamepad profile. */
enum InputTuning {
    INPUT_DEAD_ZONE,   /* percent */
    INPUT_THRESHOLD,   /* percent */
    INPUT_SENSITIVITY, /* percent */
    INPUT_INVERT_LEFT_X,
    INPUT_INVERT_LEFT_Y,
    INPUT_INVERT_RIGHT_X,
    INPUT_INVERT_RIGHT_Y,
    INPUT_SWAP_STICKS,
    INPUT_ROUND_LEFT,
    INPUT_ROUND_RIGHT,
    INPUT_TUNING_COUNT
};

struct InputProfileOptions {
    std::string id;                    /* ZI_PROFILE_KEYBOARD, ZI_PROFILE_GAMEPAD or a gamepad model */
    ZcfgOption *name = nullptr;        /* models: the name the pad gave, for whoever reads the file */
    ZcfgOption *bindings = nullptr;    /* zi_bindings_format text; a model's "" is the gamepad profile's */
    ZcfgOption *tuning[INPUT_TUNING_COUNT] = {}; /* gamepads; null for the keyboard */
};

struct InputScheme {
    std::string id;                       /* one segment of a settings key: INPUT_SCHEME_DEFAULT or a slug of the name */
    ZcfgOption *name = nullptr;           /* what the player named it; "" for the default and for a deleted one */
    ZcfgOption *turbo_frames = nullptr;   /* logic frames of a turbo binding's press and release */
    std::vector<std::unique_ptr<InputProfileOptions>> profiles; /* keyboard, gamepad, then models */
};

/* A game module as the input options know it. */
struct InputGame {
    std::string id;    /* the module's id: a segment of the settings keys */
    std::string label; /* its neutral label, for the screen */
};

/* The choices of input.button_symbols, in the order of the option: auto follows the device in use
 * (zi_button_symbols), original shows the console's own symbols always and xbox the Xbox ones. The
 * settings file never names the console's maker: a released program must not hold that name. */
enum InputSymbols { INPUT_SYMBOLS_AUTO, INPUT_SYMBOLS_ORIGINAL, INPUT_SYMBOLS_XBOX, INPUT_SYMBOLS_COUNT };

struct InputOptions {
    ZcfgRegistry *registry = nullptr;
    ZcfgOption *keyboard_pad = nullptr;                         /* 0 pad 1, 1 pad 2, 2 none */
    ZcfgOption *pad_gamepad[ZI_PORTS] = {};                     /* "auto", "none" or a model */
    ZcfgOption *button_symbols = nullptr;                       /* INPUT_SYMBOLS_: the button symbols the games show */
    ZcfgOption *swap_confirm = nullptr;                         /* bool: swap Cross and Circle inside the games */
    ZcfgOption *launcher_swap_confirm = nullptr;                /* bool: swap Confirm and Cancel in the launcher and settings */
    ZcfgOption *background_gamepad = nullptr;                   /* bool: allow gamepad input while the window is unfocused */
    ZcfgOption *active = nullptr;                               /* the scheme for all games */
    std::vector<InputGame> games;                               /* the game modules */
    std::vector<ZcfgOption *> game_scheme;                      /* by game: its scheme, "" for the one for all games */
    std::vector<std::unique_ptr<InputScheme>> schemes;          /* the default, then the others in the order made */
    std::vector<ZcfgOption *> program;                          /* the program controls' sources, in table order */
    ZcfgOption *legacy_fast_forward[2] = {}; /* input.fast_forward.key and .pad, until moved to input.program.fast_forward */
    std::vector<std::unique_ptr<InputProfileOptions>> legacy;   /* the older single set of device profiles, until migrated */
};

/* Registers the options (once per registry), with the schemes and model profiles that the settings
 * file at settings_path holds (may be null or absent), so that a following zcfg_load reads them.
 * games: the game modules, each of which may choose its scheme. */
void input_register_options(ZcfgRegistry *r, const char *settings_path, InputOptions *out,
                            const std::vector<InputGame> &games = {});
/* The options of a device profile of the default scheme, registering those of a model on first use.
 * Null for an id that cannot be a key of the settings file. */
InputProfileOptions *input_profile_options(InputOptions *o, const std::string &id);
/* The same in a named scheme (registered on first use), null for a scheme id that cannot be a key. */
InputProfileOptions *input_scheme_profile_options(InputOptions *o, const std::string &scheme, const std::string &id);

/* What the input module is given from the options and keeps being given at each change. */
struct InputRuntime;
/* The registry the options live in. */
ZcfgRegistry *input_registry(const InputRuntime *rt);
/* Applies the options to the input module (after zi_init and zi_set_actions) and follows them.
 * game: the id of the game that runs, "" in the launcher. The older single set of device profiles
 * in a settings file moves into the default scheme here, once. */
InputRuntime *input_start(InputOptions *o, int log, const std::string &game = "");
/* Stops following. The runtime stays allocated: the registry's change callbacks keep its address. */
void input_stop(InputRuntime *rt);
/* When set, each operation below writes the settings file at once. The program leaves it unset:
 * the launcher and a session write the file through the settings autosave (settings_autosave.h),
 * which follows every change of the registry. */
void input_set_save_path(InputRuntime *rt, const std::string &path);
/* The result of the last write: Z_OK, or the error, or Z_ERROR_NOT_FOUND before any. */
int input_last_save(const InputRuntime *rt);
/* Whether the older settings were moved into the default scheme by input_start. */
bool input_migrated(const InputRuntime *rt);

/* ---- Profiles (schemes): create, copy, rename, delete, choose ---- */

/* The default first, then the others in the order they were made. */
std::vector<std::string> input_scheme_ids(InputRuntime *rt);
/* The name to show: the default's translated name, or the one the player gave. */
std::string input_scheme_label(InputRuntime *rt, const std::string &scheme);
/* The one in effect for the game that runs (for all games in the launcher). */
std::string input_scheme_active(InputRuntime *rt);
/* The one the screen edits. Setting "" makes it follow the one in effect again. */
std::string input_scheme_edited(InputRuntime *rt);
int input_scheme_edit(InputRuntime *rt, const std::string &scheme);
/* Makes a scheme named name, a copy of copy_from or, with "", of the program's own layout. Returns
 * Z_ERROR_INVALID_ARGUMENT for an empty or too long name and Z_ERROR_BUSY for one that another has. The id of the new
 * one is in new_id (may be null). */
int input_scheme_create(InputRuntime *rt, const std::string &name, const std::string &copy_from, std::string *new_id);
int input_scheme_rename(InputRuntime *rt, const std::string &scheme, const std::string &name);
/* Deletes a scheme; the games that chose it go back to the one for all games, and that one to the
 * default. The default cannot be deleted (Z_ERROR_INVALID_ARGUMENT). */
int input_scheme_delete(InputRuntime *rt, const std::string &scheme);
/* Puts the default scheme back as the program made it. */
int input_scheme_restore_default(InputRuntime *rt);
/* The scheme for all games, and for one game ("" is the one for all games). */
std::string input_scheme_global(InputRuntime *rt);
int input_scheme_set_global(InputRuntime *rt, const std::string &scheme);
std::string input_scheme_of_game(InputRuntime *rt, const std::string &game);
int input_scheme_set_game(InputRuntime *rt, const std::string &game, const std::string &scheme);
/* Chooses the scheme after the one in effect, for the running game (for all games in the launcher),
 * wrapping round. Returns its id, or "" when there is no other. */
std::string input_scheme_next(InputRuntime *rt);
/* The game the runtime was started for, "" in the launcher. */
std::string input_game(const InputRuntime *rt);
/* The game modules that can choose a profile. */
const std::vector<InputGame> &input_games(const InputRuntime *rt);

/* ---- What the screen shows ---- */

/* The keyboard, the gamepad profile, then the models with options or connected now. */
std::vector<std::string> input_profile_ids(InputRuntime *rt);
/* "Keyboard and mouse", "Any gamepad", or the model's name with its id. */
std::string input_profile_label(InputRuntime *rt, const std::string &id);
/* A model with options of its own; the keyboard and gamepad profiles always are their own. */
bool input_profile_is_own(InputRuntime *rt, const std::string &id);
/* The make of the gamepads of a profile, for the names of the buttons: a model's by its id or its connected pad,
 * the gamepad profile's by the first gamepad connected. ZI_FAMILY_GENERIC for the keyboard. */
int input_profile_family(InputRuntime *rt, const std::string &id);
/* The bindings in effect for the profile, the gamepad profile's for a model without its own. */
std::vector<ZiBinding> input_bindings(InputRuntime *rt, const std::string &id);
/* The same for the profile in effect, which the screen may not be editing. */
std::vector<ZiBinding> input_bindings_in_effect(InputRuntime *rt, const std::string &id);
ZiTuning input_tuning(InputRuntime *rt, const std::string &id);
/* One tuning value in effect (a model's own, else the gamepad profile's), and whether the model sets it itself. */
int input_tuning_value(InputRuntime *rt, const std::string &id, int field);
bool input_tuning_is_own(InputRuntime *rt, const std::string &id, int field);
/* A source in words, such as "Key Z", "Pad south button" or "Axis left trigger +", with a combination
 * as "A + B" and a mode after it. family: the make of the gamepad, for the names of its buttons. */
std::string input_source_label(const ZiBinding &b, int family = ZI_FAMILY_GENERIC);
/* A source bound to more than one action of a profile, with those actions' controls. */
struct InputConflict {
    ZiBinding source;
    std::vector<int> controls;
};
std::vector<InputConflict> input_conflicts(InputRuntime *rt, const std::string &id);
/* The other controls of the profile that the source of b also drives. */
std::vector<int> input_conflicts_of(InputRuntime *rt, const std::string &id, const ZiBinding &b);

/* ---- Operations: each takes effect at once and is saved ---- */

/* Binds a source to a control: added to its sources, or in place of them with replace. A source
 * already bound to that control is not added twice. Sources of the wrong kind of device for the
 * profile are refused with Z_ERROR_INVALID_ARGUMENT. No question is asked when the source drives
 * another control: a capture does that (below). */
int input_bind(InputRuntime *rt, const std::string &id, int control, const ZiBinding &source, bool replace);
/* Removes one source (by its index among the control's sources) or all sources of a control. */
int input_unbind(InputRuntime *rt, const std::string &id, int control, int which);
int input_clear(InputRuntime *rt, const std::string &id, int control);
/* Changes the mode (ZI_MODE_) of one source of a control, by its index among the control's sources. */
int input_set_mode(InputRuntime *rt, const std::string &id, int control, int which, int mode);
/* A control's sources go back to the program's own layout, the others stay. */
int input_reset_control(InputRuntime *rt, const std::string &id, int control);
/* The keyboard and gamepad profiles go back to the built-in ones, a model to the gamepad profile. */
int input_reset_profile(InputRuntime *rt, const std::string &id);
/* Tuning of a gamepad profile, percent. A model's -1 follows the gamepad profile. */
int input_set_tuning(InputRuntime *rt, const std::string &id, int field, int value);
int input_set_dead_zone(InputRuntime *rt, const std::string &id, int percent);
int input_set_threshold(InputRuntime *rt, const std::string &id, int percent);
int input_set_sensitivity(InputRuntime *rt, const std::string &id, int percent);
/* The turbo speed of the scheme being edited, 1 to 60 logic frames. */
int input_turbo_frames(InputRuntime *rt);
int input_set_turbo_frames(InputRuntime *rt, int frames);
/* The pad of the keyboard and mouse, -1 for none. */
int input_set_keyboard_pad(InputRuntime *rt, int port);
int input_keyboard_pad(InputRuntime *rt);
/* A pad's gamepad: "auto", "none" or a model. */
int input_set_pad_gamepad(InputRuntime *rt, int port, const std::string &rule);
std::string input_pad_gamepad(InputRuntime *rt, int port);
/* The button symbols the games show: INPUT_SYMBOLS_. */
int input_set_button_symbols(InputRuntime *rt, int choice);
int input_button_symbols(InputRuntime *rt);
/* Swap Cross and Circle inside the games, swap Confirm and Cancel in the launcher, and allow gamepad input while unfocused. */
int input_set_swap_confirm(InputRuntime *rt, bool swap);
bool input_swap_confirm(InputRuntime *rt);
int input_set_launcher_swap_confirm(InputRuntime *rt, bool swap);
bool input_launcher_swap_confirm(InputRuntime *rt);
int input_set_background_gamepad(InputRuntime *rt, bool allow);
bool input_background_gamepad(InputRuntime *rt);

/* ---- The program's controls ---- */

/* The sources of a program control (by its name in program_controls.h). */
std::vector<ZiBinding> input_program_sources(InputRuntime *rt, const std::string &name);
int input_program_bind(InputRuntime *rt, const std::string &name, const ZiBinding &source, bool replace);
int input_program_unbind(InputRuntime *rt, const std::string &name, int which);
int input_program_clear(InputRuntime *rt, const std::string &name);
/* Removes only the keyboard/mouse sources (keyboard=true) or only the gamepad sources (keyboard=false). */
int input_program_clear_device(InputRuntime *rt, const std::string &name, bool keyboard);
int input_program_reset(InputRuntime *rt, const std::string &name);
int input_program_reset_all(InputRuntime *rt);

/* ---- Capture ---- */

/* Capture of a new source for a control of a profile: the next press of the profile's kind of
 * device is bound when input_capture_update sees it (added, or in place with replace). With
 * combination a held key or button and then a second source make one source (a modifier and a key,
 * two buttons), and a press let go alone is that source. Escape cancels, and so does the time
 * limit of kInputCaptureNs. now_ns: zp_time_ns or the test's clock. */
int input_capture_begin(InputRuntime *rt, const std::string &id, int control, bool replace, uint64_t now_ns,
                        bool combination = false);
/* The same for a program control: a key, a mouse button or a gamepad button of any device. */
int input_capture_begin_program(InputRuntime *rt, const std::string &name, bool replace, uint64_t now_ns,
                                bool combination = false);
/* For a table with a column for the keyboard and one for the gamepad: the next press of any device
 * takes the place of the sources of its kind of device and leaves the other kind alone. For a
 * control of the game it goes into the keyboard profile or the profile of any gamepad. program:
 * the name of a program control, or "" for control. */
int input_capture_begin_either(InputRuntime *rt, int control, const std::string &program, uint64_t now_ns);
/* ZI_CAPTURE_WAITING while it waits, then the outcome once (DONE when a source was found), then IDLE.
 * A found source that another control already has is not bound yet: it waits for the answer to
 * input_pending (below). Otherwise it is bound at once. */
int input_capture_update(InputRuntime *rt, uint64_t now_ns);
void input_capture_cancel(InputRuntime *rt);
/* Whether a capture waits, with its profile, control and time left. For a program control the
 * profile is "program" and control -1; its name is in program_name (may be null). */
bool input_capturing(const InputRuntime *rt, std::string *id, int *control, uint64_t now_ns, uint64_t *left_ns,
                     std::string *program_name = nullptr);

/* The control or program control that has a source. */
struct InputOwner {
    bool program = false; /* a program control, named by id */
    std::string id;       /* the device profile of a control of the game, or the program control's name */
    int control = -1;     /* the control of the game, -1 for a program control */
};
/* A captured source that other controls already have, waiting for the answer. */
struct InputPending {
    bool program = false;
    std::string id;      /* the target: a device profile or a program control's name */
    int control = -1;
    ZiBinding source = {};
    bool replace = false;
    bool either = false; /* replace only the sources of the same kind of device */
    std::vector<InputOwner> others;
};
bool input_pending(const InputRuntime *rt, InputPending *out);
enum { INPUT_KEEP_BOTH = 0, INPUT_SWAP = 1, INPUT_CANCEL = 2 };
/* Keep both: the source drives all of them. Swap: the others lose it, and the first of them gets the
 * sources that the target had (when the capture replaced them). Cancel: nothing changes. */
int input_resolve(InputRuntime *rt, int choice);

#endif
