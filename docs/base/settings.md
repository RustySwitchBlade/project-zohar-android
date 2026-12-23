# Settings

`zcfg` is the registry of typed settings. Each setting, called an option in the code, has a dotted key such as `video.vsync`, a type, a default, a range, a note on when a change takes effect, and usually a description in plain words. The program and each game module register their options when a session or the launcher starts. Three front ends then read and write the same registry: the settings file, the command line, and the settings pages of the launcher and of a running game. The header is `base/include/zohar/zcfg.h`, the implementation `base/infra/cfg/zcfg.cpp`, built on the TOML parser tomlc17.

The point of one registry is that an option is declared once, with its rules, and every way of changing it obeys them. A value from the file, from `--set` or from a slider on the settings page goes through the same setter, is checked against the same range, and reaches the same callbacks. The settings pages need no list of their own: they walk the registry and draw what they find.

`zcfg` registers no option of its own. The program registers its options in `app/`: the display (`video.*`), the sound levels, output device and buffer (`audio.*`), the control profiles, program controls and pad assignments (`input.*`), the interface language and font (`ui.*`), the fast forward and battle speed (`speed.*`), the automatic save and save anywhere (`saves.*`), the active mods of each game (`files.mods.<game id>`) and the tester tools switch (`debug.tester_tools`). Each game module registers its options through the `register_options` function of its descriptor ([game module interface](game-module.md)), under keys that start with `game.` and its id. The options themselves are listed in [running the program](../guide/running.md) and, for Episode I, in [options and defects](../x1/options-and-defects.md).

[← Back to the index](README.md)

## Registering options

`zcfg_registry_create` makes a registry and `zcfg_registry_destroy` frees it with its options. Options are registered with one call per type:

| Call | Type |
| --- | --- |
| `zcfg_register_bool(r, key, default, meta)` | A boolean |
| `zcfg_register_int(r, key, default, min, max, meta)` | An integer in a closed range |
| `zcfg_register_enum(r, key, default, names, count, meta)` | One of `count` named values, stored as the index. The `names` array must outlive the registry |
| `zcfg_register_float(r, key, default, min, max, meta)` | A float in a closed range |
| `zcfg_register_string(r, key, default, meta)` | A text |

Registering a key that already exists returns the existing option. Two parts of the program may therefore both ask for an option by key without arranging which goes first. An invariant assertion checks that the type is the same, and another that the default lies inside the range ([logging](logging.md)).

`ZcfgMeta` adds two facts. `description_key` is the key of the option's text in the interface strings ([interface strings](strings.md)), so that a settings page can show it in the chosen language. `apply` says when a change takes effect: `ZCFG_APPLY_NOW`, `ZCFG_APPLY_NEXT_SCENE` or `ZCFG_APPLY_RESTART`. The registry stores `apply` for the settings pages to show next to the option and does not act on it. The code that reads an option decides when it reads it, and `apply` is that code's promise to the user.

An option's description in plain English words is the interface string of its description key, or of `settings.` and its key when it names none ([interface strings](strings.md)): it stands in the English language file with every other word of the interface, and a translation gives it in its own language. `zcfg_description(o)` returns the English text, or null when the program has none. It is written as a comment above the option in the settings file, so that the file explains itself to someone who opens it in an editor.

`zcfg_find(r, key)` looks an option up, and `zcfg_count` with `zcfg_at` walk the options in registration order. The facts of an option are read with `zcfg_key`, `zcfg_type`, `zcfg_apply`, `zcfg_description_key`, `zcfg_description`, `zcfg_range` and `zcfg_enum_name`, which is what the settings pages use to build their rows.

### Options that come from data

Most options are known when the program starts. A few become known only later. The input settings keep one profile per gamepad model inside each control profile, under keys such as `input.profiles.default.model.pad-045e-028e.bindings`, and named control profiles appear as `input.profiles.ID.*` once the settings file holds them. Which models and which profiles exist depends on what the player has made and which pads the player has connected over time. `zcfg_file_keys(path, prefix, key, user)` reads the settings file before it is loaded and calls `key` for each key with a value that begins with `prefix`, in file order. The input code registers the options of every profile and model it finds that way, and only then is the file loaded, so the values of those options are not skipped as unknown.

A key that a later version replaced can stay registered without a description, so that its value is still read and moved. The input settings do this for the keys of the first single set of profiles (`input.profile.*`, moved into the default control profile once) and for `input.fast_forward.key` and `input.fast_forward.pad`. `input.program.fast_forward` holds the sources of the fast forward, written as `key:Tab pad:misc1 pad:touchpad`; combinations are `key:LeftShift&key:Tab`. When either older key had been changed and the new option is still at its default, the two texts are joined into it once and the older keys are reset, so the file keeps one format. The speed settings are `speed.fast_forward.factor`, `speed.fast_forward.mode`, `speed.fast_forward.indicator`, `speed.battle` and `speed.audio` ([Running the program](../guide/running.md#fast-forward-and-battle-speed)).

A key whose option a later version removed, with no value to move anywhere, is retired instead: `zcfg_retire(r, key)` beside the registrations. Load skips its value with a line of information instead of a warning, and the next `zcfg_save_shared` leaves it out of the file. Each game retires the keys of its own removed options in its `register_options`, such as the screen position of the console's monitor settings (`game.x1.system.screen_x` and `screen_y`). An option that stayed registered would need a reset after load, which a game module has no place for, and would sit in the settings lists unless left out of them.

`zcfg_owned_elsewhere(r, prefix)` says that the keys beginning with `prefix` belong to options that another part of the program registers where it runs. A session registers the options of its own game alone and declares `game.ID.` of each other game this way, so their values are not reported as unknown at each start; the launcher registers every game and declares none.

A model connected for the first time while the program runs gets its options registered then. The header allows this: registration happens at start from one thread, and later only on the main thread. The list of options is walked only on the main thread, and an option never moves once it exists, so a pointer that another thread holds stays good.

## Values

`zcfg_get_bool`, `zcfg_get_int`, `zcfg_get_float` and `zcfg_get_string` return the present value. `zcfg_get_int` also gives an enum's index. A string stays valid until the next set of that option.

`zcfg_set_bool`, `zcfg_set_int`, `zcfg_set_float` and `zcfg_set_string` change a value. A value outside the range returns `Z_ERROR_RANGE` and a setter of the wrong type `Z_ERROR_INVALID_ARGUMENT`, and in both cases the option is unchanged. `zcfg_set_int` also sets booleans (range 0 to 1) and enums (range 0 to `count - 1`). A float setter rejects not-a-number, because the range comparison fails for it.

`zcfg_set_from_text(o, text)` parses a text for the option's type. Booleans take `true`, `false`, `1`, `0`, `on` and `off`. Enums take a name or a number. Integers are parsed with base 0, so `0x` prefixes work. This is the setter behind `--set KEY=VALUE` and the display switches such as `--scale`.

`zcfg_reset(o)` returns an option to its default and `zcfg_is_default(o)` tells whether it is there.

`zcfg_on_change(o, callback, user)` adds a callback that runs after each change of value, synchronously, on the thread that made the change. Setting the same value again calls nothing. This is how a running session follows its options: the display code, for example, registers a callback on `video.field_rate` that sets the frame clock's period again and the sound's rate with it ([runtime](runtime.md)).

## Values for this run only

Settings given on the command line are for one run. A user who starts the program once with `--set video.scale=integer` to try something should not find that value in the settings file afterwards. The registry supports this.

`zcfg_hold_for_run(o, saved_text)` marks the present value as one for this run only. Until the option's value changes again, `zcfg_save` writes `saved_text`, the value from before, in its place. The text is parsed as `zcfg_set_from_text` parses it, and a text the option does not take returns `Z_ERROR_FORMAT` or `Z_ERROR_RANGE` and holds nothing. `zcfg_held_for_run` tells whether a hold is active.

A change made during the run ends the hold. That rule covers a case that could otherwise surprise the user: they start with a command line setting, then change the same option on the settings page. The change is a deliberate choice made in the program, so it is saved. The session applies its command line settings and holds them in `display_apply_overrides` (`app/display.cpp`), and puts back the values that are still held when the session ends.

## The settings file

The settings file is `settings.toml` in the user's config folder (`ZP_PATH_CONFIG`, see [platform](platform.md)). A session loads it once, after every option is registered. From then on an autosave writes it at once after every change, so a crash loses nothing, and the session saves it again when it ends.

`zcfg_load(r, path)` reads a TOML file and applies the values of known keys. It returns `Z_ERROR_NOT_FOUND` for a missing file, which on a first start is normal, and `Z_ERROR_FORMAT` with an error on the `cfg` channel for a file that is not TOML. A key may be written dotted (`video.scale = "integer"`) or inside a table (`[video]` and then `scale = "integer"`). Load is forgiving about content, because a settings file outlives the program version that wrote it:

- An unknown key is skipped with a warning. It may belong to an option a later version removed and did not retire, or be a mistake. A retired key is skipped with a line of information, and a key owned elsewhere without a word.
- A value of the wrong type or outside the range is skipped with a warning naming its line, and the option keeps its value.
- A float option also accepts a TOML integer.

`zcfg_save(r, path)` writes the options in registration order:

- An option without a description is written only when its saved value differs from the default. The options of a control profile the player made have none, so such a profile writes only what differs from the defaults; the default profile's options are described.
- An option with a description is always listed. A blank line and the description as `#` comment lines of at most about 96 columns come first. For an enum the comment ends with its choices ("One of: fit, integer, square-pixels, stretch."), for an integer with its range ("From 1 to 8."). An option at its default is then written as a comment (`# key = default`).
- Values are TOML: `true` and `false`, integers, enum names and strings as basic strings with escapes, floats with up to nine significant digits and always with a fraction or an exponent.

Writing a default as a comment lets the user see every described option, its choices and its default in one file, while an option they never touched is not pinned to today's default. When a later version changes a default, the file follows it.

The file is written to `PATH.tmp` first and then renamed over `PATH`, so a failed write keeps the old file whole. A registry where every option is at its default and none has a description gives an empty file.

The launcher goes on running beside the game it started, and both write the file. They use `zcfg_save_shared(r, path, kept)`, which reads the file first and replaces only the options changed in its own process since it last read or wrote the file. Values without an option in the process stay when their key begins with one of `kept` and is not retired: a session registers the options of its own game alone, and those of the other games stay in the file. The program keeps `game.` and `input.profiles.`, so an unknown key under them stays too, and is reported at each start until a version retires it. Only the launcher and the sessions of its own game report a key under `game.ID.`: the other sessions declare that prefix owned elsewhere. When the game has ended, the launcher takes over its changes with `zcfg_refresh(r, path)`.

## Rules

- Registration happens at start from one thread, and later only on the main thread.
- Integer, boolean, enum and float values are atomics, so their getters may be called from any thread, game threads included. String getters return a pointer into the option and are safe only while no other thread sets it.
- Setters, load and save are for the main thread. Callbacks run inside the setter.
- The registry owns its options. Pointers to options stay valid until `zcfg_registry_destroy`.
- The registry has no presets, no groups and no removal of options. Where the settings screens list each option is in `zsettings` (`base/include/zohar/zsettings.h`). Changes made to the file outside the program while it runs stay in the file, except for an option that is also changed in the program.

## How it is checked

Unit tests register one option of each type and check lookup, ranges, callbacks, text parsing, both TOML forms, a round trip through the file and the treatment of unknown keys, retired keys and keys owned elsewhere, bad values and files that are not TOML. A test built from the program's sources checks the settings view and the holds that command line settings make ([automated checks](../guide/checks.md)).
