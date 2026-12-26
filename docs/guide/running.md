# Running the program

The program `zohar` has two roles. Started without options it opens the launcher, a small window that lists the games, converts a disc, imports saves and edits the settings. Started with `--game ID` it runs one game in a session, the program's name for one run of a game in one process. The launcher itself starts a game by running the same executable again with `--game`, so a game always has a process of its own and the launcher's window is there again when the game ends.

Both roles read the same settings, from the same user folder, and both take options on the command line. [From a disc to a running game](getting-started.md) covers the first conversion and start, and [Building](building.md) the build.

On Windows the program opens no console window. Started from a terminal it writes its messages there, but the terminal does not wait for it to end: `start /wait zohar.exe ...` does in the Command Prompt, and `zohar.exe ... | Out-Default` in PowerShell.

[← Back to the index](../README.md)

## Options

An option that takes a value reads the next argument. An unknown option is reported on the error stream and ignored, and the run goes on. `zohar --help` (or `-h`) prints the full list with a line or more for each option, followed by the arguments of each game module, which a run passes with `--game-arg`. The help text is the reference when a detail matters.

### Choosing the game and its data

| Option | What it does |
| --- | --- |
| `--game ID` | Runs the game `ID` (`x1` for Episode I, `x2` for Episode II) in this process instead of opening the launcher |
| `--data-dir DIR` | Uses `DIR` as the user folder for this run: `DIR/data/` and `DIR/config/` |
| `--pack FILE` | Mounts this main pack instead of `data/<id>/main.zpk`. The render pack is looked for beside it |
| `--mod PATH` | Mounts a mod (a folder or a pack with a `mod.toml`) above the active mods for this run. May repeat, and the last one named is on top |
| `--dump-textures DIR` | Writes every picture the game draws from its textures below `DIR` for this run, in the layout of a mod folder, below `textures/` at the game path of the file it comes from, with an index (`files.dump_textures`, see [Image replacement](#image-replacement)) |
| `--start-unsupported` | Starts the game from data of a release whose program the game's code does not play (Episode I Reloaded or a Japanese disc of Episode II, for example), which is otherwise refused. For experts: the game may fail with such data |
| `--set KEY=VALUE` | Sets a setting for this run only, without writing it to the settings file. May repeat |
| `--game-arg KEY=VALUE` | Passes an argument to the game module itself. May repeat. [Automated runs of Episode I](../x1/automated-runs.md) lists those of Episode I |

### Display

These options are short forms of `--set` for the display settings described [below](#display). Each holds for one run.

| Option | Setting |
| --- | --- |
| `--backend NAME` | `video.backend`: `default`, `vulkan`, `metal` or `dx12` |
| `--window-mode M` | `video.window_mode` |
| `--window-size WxH` | `video.window_width` and `video.window_height` |
| `--display N` | `video.display` |
| `--vsync M` | `video.vsync` |
| `--field-rate R` | `video.field_rate` |
| `--scale M` | `video.scale` |
| `--integer-aspect A` | `video.integer_aspect` |
| `--filter F` | `video.filter` |
| `--line-blend M` | `video.line_blend` |
| `--resolution R` | `video.resolution`, the internal resolution |

### Debugging and logging

| Option | What it does |
| --- | --- |
| `--overlay` | Opens the session with the debug panels shown. The code calls them the overlay (`zdbg_overlay`) |
| `--overlay-panels LIST` | Opens the panels whose names contain a word of the comma separated list, and shows them |
| `--overlay-settings LIST` | Opens the settings page at the start at the first category listed (`display`, `graphics`, `sound`, `controls`, `gameplay`, `saves`, `advanced`, an older word (`audio`, `input`, `game`, `game.ID`, `speed`, `ui`, `video`, `debug`, `files`, `mods`) for the category that now holds those settings, or `-` for the first) |
| `--debug-layout FILE` | Keeps the places of the debug panels, and which are open, in `FILE`. Also works in a hidden run |
| `--debug-action LINE` | Queues a debug action as the panels' console takes it. `@N` first waits for logic frame `N`, `@ready` until the action can run. May repeat |
| `--script-break NAME` | Stops the game's script machine in the method `NAME` or `Class.NAME` |
| `--log CHANNEL=LEVEL` | Sets the level a log channel writes from: `trace`, `debug`, `info`, `warn`, `error` or `off`. Several are separated by commas, and `*` names every channel |
| `--stats-every SECONDS` | Writes a statistics line to the log every `SECONDS` of wall time. [Reporting a problem](reporting-problems.md#the-statistics-line) describes it |

[Debug tools](debug-tools.md) explains the panels, the actions and the console.

### Automated runs and captures

| Option | What it does |
| --- | --- |
| `--hidden` | Runs without showing a window. A failure at the start prints a line and opens no dialog. Presents no picture, as `--no-present` |
| `--no-present` | Draws every frame and hands it to the graphics card but presents none, as for a covered window. With an unlimited frame rate this measures how many pictures a second the program draws, without the waits of the window system. A hidden run does this always |
| `--frames N` | Stops after `N` frames. The exit status is an error when fewer ran or the graphics device reported errors |
| `--step` | A deterministic run: frames do not wait for the wall clock, sound is mixed per frame and not played, file reads finish at once and the date is fixed |
| `--audio-out FILE.wav` | With `--step`, writes the mixed sound to a file |
| `--replay FILE` | Plays an input recording (`.zrec`) in place of the devices |
| `--no-input` | The game sees the pads at rest for the whole run |
| `--capture FILE` | Writes the game picture as PPM, or PNG when the name ends in `.png`. A `%d` in the name becomes the frame number |
| `--capture-frame N`, `--capture-every N`, `--capture-frames A,B` | Chooses the frames to capture. Without them the first frame is captured |
| `--capture-window` | Captures the whole window with the debug panels, not only the game picture |
| `--capture-outputs` | In a hidden run, writes beside each capture a picture of each per-pixel output of the game target. [Automated runs](automated-runs.md#captures) describes them |
| `--state-hash` | Prints at exit one line with the frame counts, a hash of the last picture and a hash of the game memory |
| `--report FILE.json` | Writes at exit what the run met, as one JSON object |
| `--float-trap` | Reports every float operation of the game that divides by zero or makes a value that is not a number, with its place ([the float checks](checks.md#the-float-checks)). Linux on x86-64 |

[Automated runs](automated-runs.md) explains how these fit together.

### The launcher and the interface strings

| Option | What it does |
| --- | --- |
| `--launcher-open LIST` | Opens a screen of the launcher at the start, or runs a conversion and quits. The words are listed [below](#opening-screens-from-the-command-line) |
| `--launcher-frames N` | Shows the launcher for `N` frames and quits. With `--capture FILE.png` its window is written at the end |
| `--no-update-check` | Does not look for a new release when the launcher opens, even with `launcher.check_updates` on ([Updates](updates.md)) |
| `--update-source FILE` | For tests of the update check: takes the first line of `FILE` as the address GitHub's latest release redirects to ([Updates](updates.md#for-developers)) |
| `--strings` | Prints every interface string with its English text, as a language file to start a translation from, and quits |
| `--check-language FILE` | Lists the problems of a language file and quits, with status 1 when there is any |
| `--help`, `-h` | Prints the help text and the arguments of each game |

### Exit status

| Status | Meaning |
| --- | --- |
| 0 | The game or the launcher ended normally |
| 1 | The game asked to go back to the launcher, or `--check-language` found a problem in the file |
| 2 | An error: the session could not start, a limited run failed its check, or an automatic conversion failed |
| 3 | The hang watchdog ended a program that did not respond to a request to quit ([Reporting a problem](reporting-problems.md#the-hang-watchdog)) |

## The launcher

The launcher opens on its main screen: the list of games, the menu (Play, Settings, Mods, Quit) and a bar with the state of the selected game. The arrow keys, the D-pad or the left stick move, Enter or the bottom face button chooses, and the mouse works throughout. Play starts a game that is ready and otherwise opens a dialog for the next step, as does a click on that game:

- A game with no data and no chosen disc is greyed. The dialog asks for your copy, a file or a folder, and says why when it cannot use it.
- A chosen disc that is not converted is named in the dialog with a Convert button, and the bar says "Disc not converted". The choice is kept in `data/<game>/discs.txt`, so it is still there at the next start. While its drive has not answered, as when it wakes up or is disconnected, the bar says "Checking the disc" and the launcher goes on working.
- A conversion shows its progress. Hide leaves it running, with its progress in the bar, and Stop keeps what was done for the next one. It does not start when the drive has too little free space for the disc.

Tab, the left face button or a click on "Game data" in the bar opens the data of a game that has some: their size and the free space, Check data, which reads every file back and says whether one is damaged, Open folder, and Delete data, which asks first. Deleting removes the converted packs and what a stopped conversion left. The saves, the mods and the disc image stay. It is not offered while the game plays.

The launcher can ask GitHub whether a newer release of the program is out and offer to open its page, at its start when the user turns that on, or by hand from the Settings screen: see [Updates](updates.md). It downloads and installs nothing.

Settings and Mods open [the Settings screen](#the-settings-screen) and [the Mods screen](#the-mods-screen). Escape or the right face button goes back, one step at a time. The bar at the bottom names the keys or buttons that act on what is chosen.

The launcher opens as a window of 900 x 600 pixels, and its screens grow with the window. F11 (the program control Window mode) or Alt+Enter makes it cover the display and back, and so does Launcher window on the Display tab. The choice is kept in `ui.launcher_window`. The launcher opens on the display that Display chooses and moves there when the setting changes. On Wayland, where the system places the windows, only the full screen follows it. Inside gamescope, as in the Steam Deck's Game Mode, it always covers the display. Its files are in the folder `ui/` beside the program. Without them it says so and quits.

The launcher draws only when something can have changed: for its first second, for a few frames after each event, and all the time while a conversion runs. Otherwise it sleeps until an event comes and draws twice a second.

Play starts the game in a new process. The launcher's window hides when the game's window is there, and comes back to the front when the game ends, with a message when it crashed. While a disc of the game is not converted, or a conversion runs, the launcher stays open and usable beside the game, so that a disc can be converted in it while the game waits for that disc (Episode II shows a line under its request for the disc, looks for the disc's pack about once a second and goes on by itself when the pack is whole). A launcher started with `--frames` or `--hidden` waits for the game. The launcher passes on `--frames`, `--hidden`, `--overlay`, `--backend`, `--data-dir`, `--pack`, every `--set` and every `--mod`, and nothing else. Before it starts the game, Play prepares the generated layer of the game's mods when the cache has none for them, with its progress in the bar. A launcher started with `--frames` or `--hidden` has nobody to press Play, so it starts the first game that has data at once (any game when `--pack` is given) and returns its status.

### The Settings screen

A tab for each category is at the top. Q and E, the shoulder buttons or a click change the tab. Up and Down choose a setting, Left and Right change it, and X or the left face button puts it back to its default. A panel at the right describes a setting whose name does not say enough. A setting that does nothing under the present choice of another is greyed. Every change is saved at once and holds for the next start of a game.

| Tab | What it holds |
| --- | --- |
| Display | The window, the frame rate and sync, how the picture fills the window, and the language and font of the interface |
| Graphics | The internal resolution, the anti-aliasing and the textures, then the lighting and effects |
| Sound | The volumes and the output, as described in [Sound](#sound) |
| Controls | The control profile for all games and its keys and buttons, the tuning of the sticks, and More control settings, described in [Remapping](#remapping) |
| Gameplay | The fast forward and the battle speed, the quick heal in the field, and a section for each game with its options |
| Saves | The automatic save, save anywhere, and Import and export saves |
| Advanced | The graphics backend, the tester tools, the folder for the dumped pictures, the update check, each game's debugging options, and the licenses of the program and its third-party components. Choosing a component opens the folder of its licenses |

**Import and export saves** lists the saves of each game whose data is there, the autosave and each used slot with the date it was saved, in the computer's time zone. Import saves asks for a file (a memory card image, a `.psu` or a `.max` file) or a card folder, and imports every save of that game into the slots of the same numbers. When some of those slots are in use, it asks before it replaces them. Export memory card puts every used slot of the game into one card image (`.ps2`, `.mcd`, `.mc2` or `.bin`), without the autosave. A card image that is already there gets the saves added, replacing those of the same slots, else a new 8 MB card is made. When the card has no room for all of them, the launcher says how many it took. Choosing a save exports it alone: the launcher asks whether to write a `.psu` file or into a card image, and then for the name. A name with the extension of the other kind decides the kind, except that a card image is never named `.psu`: it gets `.ps2` instead.

### The Mods screen

The Mods screen has one tab for each game. A tab manages the mods of that game, which live in the folder `mods/<game id>/` of the user folder. A mod is a folder or a `.zpk` pack with a `mod.toml` ([Mods](../base/mods.md) describes the layout). The folder is read each time the screen opens or the launcher's window gets the focus.

- **Enabled** lists the active mods in their order, the first applied first and the last winning where two mods change the same thing. Left or Right turns a mod off. Enter picks a mod up, Up and Down then move it, and Enter or Escape puts it down. An id in the setting that no mod of the folder has, or whose mod is no longer sound, is listed with its reason.
- **Conflicts**, under the enabled mods when there are any, is their number. With it chosen, the panel at the right has a line for each: the file, the container member or the picture that two mods change, and the mod that wins over the other.
- **Other mods** lists the rest. Left or Right turns a sound mod on and puts it last, the highest. A mod whose manifest has an error or that is made for another game cannot be turned on, and the panel says why.
- **Add a mod** asks for a mod folder or a `.zpk` file and copies it into the game's mods folder, so the original can be deleted afterwards. The program first reads the `mod.toml` and refuses, saying why, a source without a sound `mod.toml`, a mod made for another game, a folder that holds the mods folder, and a mod whose place in the folder is held by something else. The mod is copied as `<id>/` for a folder and `<id>.zpk` for a pack, with the id of its `mod.toml` whatever the source was called. When a mod with that id is installed, a dialog names both versions, says whether the new one is newer, older or the same, and asks Replace or Cancel. The copy runs on a thread of its own with a progress bar and a Cancel button. It goes to a temporary place beside the mods folder and is renamed into the folder when it is complete, so a failed or cancelled copy leaves nothing half-written, and a mod it replaces is deleted only after the new one is in place. The new mod is then enabled at the end of the list. A replaced mod that was enabled keeps its place.
- **Remove**, with X or the left face button, asks first and then deletes the chosen mod from the mods folder (a folder with everything in it, or the pack) and its id from the list of enabled mods.
- **Open mods folder**, in the bar, opens the game's mods folder in the system's file manager, creating it first when it does not exist. A mod put there by hand shows when you come back to the launcher.

Every change is written to the setting `files.mods.<game id>` at once, as for any setting, and applies the next time the game starts. The generated files of the mods are built when Play starts the game, once for each set of mods, as described [above](#the-launcher).

### Opening screens from the command line

The words of `--launcher-open` are separated by commas.

| Word | What it opens or does |
| --- | --- |
| `settings`, `settings=CATEGORY` | The Settings screen, at the tab `display`, `graphics`, `sound`, `controls`, `gameplay`, `saves` or `advanced` |
| `saves`, `controls`, `about` | The pages Import and export saves, More control settings and the licenses of the Settings screen |
| `mods`, `mods=ID` | The Mods screen, at the tab of that game |
| `setup=ID` | The dialog of the main screen that sets that game up. With `data` it shows the game's data instead |
| `window=WxH` | Opens the launcher's window at that size |
| `convert=DISC` | Converts that disc at once into the data of the game it belongs to, then quits with the outcome as the exit status, also with `--hidden`. With `game=ID` it converts for that game, as a person would, so that a disc of another game is refused |
| `render`, `render=ID` | Builds the render pack of that game, or of the first game whose main pack is there, from the packs that are there, then quits the same way |

These words are for tests and pictures of a hidden run, which cannot be driven by hand:

| Word | What it does |
| --- | --- |
| `down=N` | Moves N rows down on the screen that the other words open |
| `mouse=XxY`, `click=XxY` | Holds the pointer at that point of the window, or clicks there once |
| `add=PATH`, `remove=ID`, `yes` | With `mods`: adds that mod folder or pack as if the system's chooser had returned it, or asks to remove the mod with that id. `yes` answers the question that follows (Replace, Remove) at once |
| `import=PATH`, `export=SLOT:PATH`, `export=all:PATH` | With `saves=ID`, the game: imports that source, exports that slot to that file, or exports every save into that card image, as if the system's chooser had returned the path |
| `disc=PATH`, `free=BYTES` | With `setup=ID`: acts as if the system's chooser had returned that disc. `free=BYTES` is the free space a conversion finds |
| `update=page`, `update=later`, `update=skip` | Checks for a new release, also in a hidden run, and answers the question at once (`page` logs the release page instead of opening it, [Updates](updates.md#for-developers)) |

## Settings

Every part of the program that has a setting registers it at the start with its key, its type, its range or its choices, its default and a description. The settings registry (`base/include/zohar/zcfg.h`, described in [Settings](../base/settings.md)) keeps them, the launcher and the settings page draw them from it, and the settings file is written from it. A game module registers its own settings under `game.<id>.`.

### The settings file

The file is `config/settings.toml` in the user folder. It is TOML, and the program writes every described setting into it with its description as a comment, so the file documents itself. A setting at its default is written as a comment, with its default value, so the file shows what can be set and a later version of the program can change a default. A setting the player changed is written as a plain line.

The program writes the file as soon as a setting changes, from the launcher, the settings page or a key, so a crash loses nothing. It writes a new file beside the old one first and replaces it, so a failed write keeps the old settings. A setting given on the command line with `--set` or one of its short forms holds for the run only and never reaches the file, unless it is changed again on the settings page during the run.

### When a change applies

| The setting says | A change applies |
| --- | --- |
| Nothing | At once |
| Read at start | At the next start of a game. The running game keeps the old value |
| At the next scene | When the game loads its next scene |

### The settings page

In a game, Escape, a gamepad's guide button, or its right shoulder button held with Start opens the settings page: the tabs and rows of the launcher's [Settings screen](#the-settings-screen) in a window over the picture. The game keeps running behind it and sees its pads at rest. The keys, the buttons and the mouse work as in the launcher, and every change is saved at once. These things differ:

- A setting whose change waits says so in its description: for the next start of the game, or for the next scene.
- On a setting of the picture that applies at once, Enter or the bottom face button puts the window away and leaves a strip with that one setting, so that the whole picture is in view while it is changed. Enter, Escape or the same button goes back to the window.
- Import and export saves lists the running game's saves alone; the licenses are in the launcher only.
- Quit to launcher, at the bottom left, asks first, since progress that is not saved is lost. It ends the game and brings the launcher to the front, or starts it when it is not running.

Escape, the right face button or Resume closes the page, and so do the buttons that opened it.

The screens leave out the settings the program keeps by itself (the window's size and place and the display it was on). The settings file and `--set` change those.

### The settings

The input settings are described in [Input and remapping](#input-and-remapping). The others are these:

| Key | Default | Values and meaning |
| --- | --- | --- |
| `video.window_mode` | `windowed` | `windowed`, `borderless` (the whole display, no mode change) or `exclusive` (the display alone, in the mode of `video.exclusive_resolution`, where the system offers it) |
| `video.window_width`, `video.window_height` | 1280, 960 | Size of the window in the windowed mode. Kept at exit |
| `video.window_x`, `video.window_y` | -32768 | Place of the window in the windowed mode. -32768 centres it |
| `video.display` | -1 | The display of the game and of the launcher, by its number in the system's list. -1 for the primary |
| `video.display_name` | empty | A display found by this name first, so the choice survives displays being added or removed |
| `video.exclusive_resolution` | `desktop` | `desktop`, `WxH` or `WxH@HZ` for the exclusive mode. The closest mode is taken |
| `video.backend` | `default` | `default`, `vulkan`, `metal` or `dx12`. Read at start |
| `video.vsync` | `on` | `on`, `off` or `adaptive` |
| `video.frame_rate` | `30` | Frames per second: `30` (the original's), `60`, `75`, `90`, `120`, `144`, `165`, `180`, `200`, `240`, `display` (the display's refresh rate) or `unlimited` |
| `video.field_rate` | `console` | `console` (59.94 fields per second) or `60` |
| `video.scale` | `fit` | `fit`, `integer`, `square-pixels` or `stretch` |
| `video.integer_aspect` | `4:3` | `4:3`, `square`, `640x448` or `whole-pair`, for the integer scale |
| `video.aspect` | `4:3` | `4:3`, `16:10`, `16:9`, `21:9` or `32:9`: the shape of the game's picture, applied at the next frame |
| `video.cutscene_aspect` | `match` | `match`, `4:3`, `16:10`, `16:9`, `21:9` or `32:9`: aspect ratio override during in-engine cutscenes (`match` follows `video.aspect`), applied at the next frame |
| `video.interface_width` | `picture` | `16:9` or `picture`: how far the interface's edge elements go in a picture wider than 16:9 |
| `video.filter` | `nearest` | `linear`, `nearest` or `sharp` |
| `video.line_blend` | `off` | `game`, `off` or `on` |
| `video.resolution` | `original` | `original`, `240p`, `480p`, `720p`, `1080p`, `1440p`, `4k` or `window` |
| `video.vertex_stage` | `fast` | `precise`, `fast`, `very_fast` or `compare` |
| `video.lighting` | `vertex` | `vertex` or `pixel` |
| `video.shadows` | `original` | `original` or `dynamic` |
| `video.shadow_quality` | `medium` | `low`, `medium` or `high` |
| `video.shadow_strength` | 1 | 0 to 2 |
| `video.shadow_softness` | 1 | 0 to 2 |
| `video.occlusion` | `false` | `true` or `false` |
| `video.occlusion_places` | 0.8 | 0 to 1 |
| `video.occlusion_characters` | 0.8 | 0 to 1 |
| `video.occlusion_radius` | 0.35 | 0.1 to 1 |
| `video.glow` | `false` | `true` or `false` |
| `video.glow_light` | 1 | 0 to 2 |
| `video.glow_bloom` | 1 | 0 to 2 |
| `video.dither` | `false` | `true` or `false` |
| `video.bounce_light` | `false` | `true` or `false` |
| `video.bounce_light_scenery` | `false` | `true` or `false`. Used while the bounce light is on |
| `video.bounce_light_strength` | 1 | 0 to 2. Used while the bounce light is on |
| `video.bounce_light_radius` | 3 | 1 to 6, in heights of a character. Used while the bounce light is on |
| `video.reflections` | `false` | `true` or `false`. Acts in Episode II |
| `video.reflection_strength` | 0.3 | 0 to 2. Used while the reflections are on |
| `video.antialiasing` | `off` | `off`, `ssaa`, `smaa` or `taa` |
| `video.antialiasing_level` | `4x` | `2x`, `4x` or `8x`. Used while the anti-aliasing is on |
| `video.mipmaps` | `original` | `original` or `scenery` |
| `video.anisotropy` | `off` | `off`, `2x`, `4x`, `8x` or `16x` |
| `video.pause_unfocused` | `true` | Pause the game while its window does not have the focus |
| `audio.volume.master` | 100 | The volume of everything you hear, 0 to 100 percent |
| `audio.volume.music`, `audio.volume.effects`, `audio.volume.voices`, `audio.volume.movies` | 100 | The volume of each mix group, 0 to 100 percent. They multiply with the master volume and with the game's own volume options |
| `audio.device` | empty | The output device by the name the system gives it. Empty is the system's default device |
| `audio.latency` | `normal` | The output buffer: `normal`, `low` (512 frames) or `high` (4096 frames) |
| `audio.mute_unfocused` | `false` | Silence the sound while the window does not have the focus and the game keeps running. It acts only while `video.pause_unfocused` is off |
| `ui.language` | `auto` | The interface language by the code of its file, `en` for English, `auto` for the system's language |
| `launcher.check_updates` | `true` | Whether the launcher asks GitHub for the newest release at its start ([Updates](updates.md)). When off, the program contacts nothing unless Check for updates now is pressed. `launcher.update_skipped`, not listed on the screen, holds the version the user chose to skip |
| `ui.launcher_window` | `windowed` | The launcher's own window: `windowed` or `fullscreen` (the whole display, no mode change). The game's window has `video.window_mode` |
| `ui.font` | empty | A TrueType or OpenType font file for the debug tools and the messages over a game. Empty for the built-in font |
| `ui.font_size` | 0 | Pixels added to the size of those letters, 0 to 12. 0 for the built-in size of 13 |
| `speed.fast_forward.factor` | `2` | How much faster the game runs while the fast forward is on: `1.5`, `2`, `3` or `4` |
| `speed.fast_forward.mode` | `hold` | `hold` (faster for as long as the control is held) or `toggle` (one press on, the next off) |
| `speed.fast_forward.indicator` | `true` | Show a small mark at the top right of the picture while a speed-up is on |
| `speed.battle` | `off` | A speed that applies by itself while a battle runs: `off`, `1.5`, `2`, `3` or `4` |
| `speed.audio` | `cutscenes` | When audio speeds up (pitch-preserving) with game speed: `cutscenes` (cutscenes and movies only), `fast_forward` (also during fast forward, not Battle speed) or `always` |
| `saves.autosave` | `true` | Saves the game by itself after every few minutes of play into the autosave slot, at the first moment the game could save |
| `saves.autosave_minutes` | `10` | The minutes of play between two automatic saves: `5`, `10`, `15` or `30` |
| `saves.autosave_notice` | `true` | A short note after each automatic save |
| `saves.autosave_test_seconds` | 0 | An interval in seconds for tests, also in deterministic runs. 0 for none. Not shown on the settings page |
| `saves.save_anywhere` | `false` | The game's own menu offers its save screen wherever the menu can be opened. A save made this way loads where the party stood |
| `field.quick_heal` | `false` | Pressing R3 (`F` on keyboard by default) in the field heals every party member to maximum HP using medicinal items and healing skills |
| `field.quick_heal_priority` | `items` | Which resource quick heal tries first: `items` (medicinal items first, then healing skills) or `skills` (healing skills first, then medicinal items). Shown while `field.quick_heal` is on |
| `field.quick_heal_notice` | `true` | A short top-right overlay note after quick heal runs (sound effects always play). Shown while `field.quick_heal` is on |
| `files.mods.x1`, `files.mods.x2` | empty | The ids of the game's active mods, separated by `,`, the first lowest. Read at start |
| `files.dump_textures` | empty | A folder that receives every picture the game draws from its textures, as `textures/<file's path>/NN.png` with an `index.txt` in each folder. Empty for none. Read at start |
| `debug.tester_tools` | `false` | Shows the debug panels and actions that change the game, and the problem mark in the corner of the window |
| `game.x1.limit.battle_file_areas` | `false` | Raises a limit of Episode I's battle file areas. Read at start |
| `game.x1.fix.card_attack_palette` | `false` | Fixes a palette defect of Episode I's card game. Applies at the next card game |
| `game.x1.fix.utic_card_question` | `false` | Lets the question of the U-TIC Card close on a return visit to the U-TIC battleship, where it stops the game. Applies the next time the question opens: one that already stands on the screen stays |
| `game.x1.debug.menus` | `false` | Starts Episode I with the game's own debug menus reachable. Read at start |
| `game.x1.debug.english` | `false` | Shows the labels of Episode I's debug tools in English |

The settings of Episode I are explained in [Options and the defect register](../x1/options-and-defects.md) and [Debug tools of Episode I](../x1/debug-tools.md).

## Files the program keeps

The program keeps its files in the user folder, whose place [From a disc to a running game](getting-started.md#the-user-folder) gives for each system, with `portable.txt` and `--data-dir` to move it. Besides the game data and the numbered slot files of the saves, these files appear there:

| Path | Contents |
| --- | --- |
| `config/settings.toml` | The settings |
| `config/debug_layout.ini` | Where the debug panels are and which are open, kept by a session with a visible window |
| `config/lang/` | Interface language files of the player's own |
| `data/logs/` | The log of the last runs of the game (`zohar.log`) and of the launcher (`launcher.log`) |
| `data/problem_reports/` | One folder per problem report |
| `data/<game>/discs.txt` | The discs chosen for a game on the launcher's main screen, a line `N=PATH` for each |
| `data/<game>/saves/autosave.zsav` | The automatic save of a game, with its backup `autosave.zsav.bak`, beside the slot files. The launcher's list of saves has it first |

Beside the program the folder `lang/` holds the interface languages that come with it, and each game's project data pack holds its text tables.

## Display

The game draws a picture of 512 x 448 pixels meant for a 4:3 television, at the console's field rate. Three groups of settings decide how that picture reaches the window: how many pixels it is drawn with, how it is fitted into the window, and when it is shown.

### Window modes

`video.window_mode` chooses between a window, a borderless full screen on the chosen display, and an exclusive full screen in a display mode of its own. F11 cycles through the three. The exclusive mode exists where the system offers it, on Windows and on X11. Elsewhere it acts as borderless. The windowed size and place are kept at exit.

### Fitting the picture into the window

`video.scale` decides the size of the picture in the window. `fit` gives the largest 4:3 picture, as a television showed it. `integer` uses whole factors only, in the proportions of `video.integer_aspect`, so every source pixel covers the same number of window pixels. `square-pixels` is an integer scale with square pixels. `stretch` fills the window. The rest of the window is black.

`video.filter` decides how the picture is resampled to that size. `linear` is smooth, near the softness of a television. `nearest` keeps hard pixel blocks, which are uneven at factors that are not whole. `sharp` enlarges by the largest whole factor first and then linearly the rest of the way, which keeps pixels crisp without shimmer.

`video.line_blend` reproduces a property of the console's display output: each line mixed half and half with the line below, which calmed the flicker of an interlaced picture. `game` follows what the game sets, which is on in most scenes. `off` shows the sharper picture of the game's drawing alone.

### Internal resolution

`video.resolution` sets how many pixels the game's picture is drawn with. `original` is the console's 512 x 448, exactly as the original. The other values draw the models, the effects and the text at that size instead of scaling a finished picture, so edges get finer while textures keep their own detail:

| Value | Picture size |
| --- | --- |
| `original` | 512 x 448 |
| `240p` | 320 x 240 |
| `480p` | 640 x 480 |
| `720p` | 960 x 720 |
| `1080p` | 1440 x 1080 |
| `1440p` | 1920 x 1440 |
| `4k` | 2880 x 2160 |
| `window` | One pixel for each pixel of the picture's place in the window, following the window's size |

The sizes have square pixels in 4:3 proportions. The game itself never learns the size: it keeps drawing in its 512 x 448 space and the renderer maps that space onto the chosen target. The picture is then fitted to the window by `video.scale` and `video.filter`, which `window` makes unnecessary. A change applies at the next frame. Larger sizes need more of the graphics card, and a size the card cannot make falls back to the original with a line in the log. [Rendering](../base/render.md) explains the mechanism.

`video.vertex_stage` chooses where the corners of the 3D models are computed each frame. `precise` uses the processor, exactly as the original does. `fast` uses the graphics card with the processor's own arithmetic, so the picture is the same with less work for the processor. `very_fast` uses the card's own arithmetic, which is lighter still and may change a few pixels by a shade. `compare` runs two stages and reports where they differ, for developers. A card that cannot run the work on its side leaves it to the processor, and the settings page says so. [The scene renderer](../base/render-scene.md) has the details.

`video.lighting` chooses where the light on characters and objects is worked out. `vertex` works it out at the corners of the models and blends the colours across each triangle, exactly as the original does. `pixel` applies the same lights and the same formulas at every pixel: shading and highlights are rounder on models with few corners, and curved surfaces are slightly brighter between corners. Places and rooms keep their painted light in both. It applies at the next frame.

`video.shadows` chooses the shadows of characters and objects. `original` draws the original's own shadows: a circle, a flattened model or a silhouette under each character. `dynamic` replaces them with shadows cast from the scene's key light and looked up at each pixel, in both lighting modes. Only characters and lit objects cast them. The places never cast, because their light and their shadows are painted. Nothing shadows itself. On the places a shadow takes away 45/128 of the picture's colour at a strength of 1. On a character or an object it takes away only the share of the surface's light that the key light gave, so a surface lit by the other lights keeps its colour. `video.shadow_strength` scales the darkness, `video.shadow_softness` the width of the edge (0 is a hard edge), and `video.shadow_quality` sets the size of the shadow maps: 1024, 2048 or 4096 points along a side. The three settings act only while the shadows are dynamic. Dynamic shadows also include small contact shadows, found from the picture's depth, where things touch, such as feet on the ground or a chin over the neck, where the shadow maps leave a gap. They have no setting of their own and follow `video.shadow_strength`.

Five additions to the original picture are off by default, so that the picture stays the original's until a player chooses them. Each costs graphics card time only while it is on.

- `video.occlusion` darkens the corners, creases and contacts of the scene where the light around them is hidden, worked out from the picture's depth at every frame. It works at two scales: a small one for contacts and creases and one six times larger for the shapes of the scenery. `video.occlusion_places` sets the strength on the places and `video.occlusion_characters` on characters, enemies, mechs and objects, and the darkening is held back to half where the painted colour is nearly black and fades out under thick fog. A character darkens the ground under it only close to its feet, since the shadow there is the game's own. `video.occlusion_radius` is the reach of the small scale as a share of a character's height. Glows, effects, see-through surfaces and the interface are drawn after it and are never darkened.
- `video.glow` acts in the games that mark their glowing parts, Episode II: their glow is drawn again smoothly at the picture's full resolution, with the halo of the original glow (its size, its strength and how it fades) at a `video.glow_bloom` of 1, and the same share of the picture at every size and shape of it. And neon signs, lamps and screens cast their colour on the surfaces near them (`video.glow_light`), less on places that are already bright. The painted light of the places is kept and only added to. Episode I marks no glowing parts, and the setting changes nothing there.
- `video.dither` adds a fine noise of less than one step of brightness to the scene's surfaces, to the two additions above and to the picture in the window, so that smooth dark gradients show no bands. The noise is the same at every frame.
- `video.bounce_light` lets characters, enemies, mechs and objects pick up the colour of the scenery around them, worked out from the picture, so only scenery on the screen counts. `video.bounce_light_scenery` lets the places take a tint of the colours around them too (a red floor on the grey wall beside it, a character's clothes on a wall), without darkening their painted light. `video.bounce_light_strength` scales both and `video.bounce_light_radius` is how far from a character the scenery still counts, in heights of a character.
- `video.reflections` acts in Episode II: the surfaces the game draws with a reflection map (polished floors, metal, glass, the armour of mechs) also mirror the scene around them as it is on the screen, over the original's reflection, which stays. Only what the picture shows can be reflected, and a reflection fades out toward the edges of the picture. `video.reflection_strength` is the strength, 0.3 by default and 1 as much as the original gave each surface's reflection map. Episode I's reflection maps are too faint for it to show them, so it changes nothing there.

[Rendering](../base/render.md#improvements-of-the-picture) describes how they are made.

### Anti-aliasing and texture detail

`video.antialiasing` smooths the stair steps along the edges in the picture, and is off by default, so the picture is the original's. `ssaa` (supersampling) draws the picture larger than the internal resolution and brings it down to its place, each pixel the exact mean of the pixels under it, in linear light. It smooths everything, including the shimmer of textures and the text and interface, without blur, and costs the most: the graphics card draws 2.25 to 9 times the pixels. `smaa` finds the edges in the picture of the scene and blends across them. It costs little and smooths the outlines of models, places, hair and foliage, but not lines thinner than a pixel or the shimmer inside textures. `taa` moves the scene by a different fraction of a pixel at every picture and mixes the pictures before, followed along the motion, into the new one. It is very smooth and steady while the camera is still, makes textures a little softer, and faint trails can follow fast motion. `smaa` and `taa` act before the effects, the glow and the interface are drawn, so text and the original's screen effects are never blurred by them. `video.antialiasing_level` is the level, about as many samples for each pixel: for `ssaa` 2x draws the picture 1.5 times larger on each side, 4x twice and 8x three times (a size above what the graphics card takes is reduced and the log says so), for `smaa` it picks the medium, high or ultra quality, and for `taa` it is 2, 4 or 8 positions within a pixel, where more is smoother and a little softer and the trails last longer. The settings apply at the next frame. In the settings page the level is greyed out while the anti-aliasing is off.

`video.mipmaps` gives textures smaller copies, so that where the places' ground, roads and walls are seen far away, drawn much smaller than they are, they do not shimmer or turn to noise. `original` is as each game did: Episode II draws the smaller copies its places' ground, roads and walls store, with the one the console chose from the distance alone, and Episode I has none. `scenery` also gives smaller copies to the other textures of the places' own surfaces, made from the picture at its first use and keeping the cut-out parts of leaves and grilles. They are used only where a texture is drawn at less than half its size, mostly far away, which calms the shimmer there. Wherever a texture is drawn at half its size or larger, as near the camera, it looks exactly as with `original`. Characters, their equipment, objects, the surfaces with the game's own smaller copies, the interface, the text and the effects never change. `video.anisotropy` keeps the places' surfaces sharp where they are seen far away at a slant, such as floors and roads, by taking up to that many samples along the direction the surface recedes in. It acts on the same surfaces as `scenery` and only where their texture is drawn at less than half its size: with `original` it smooths the full picture of those textures, with `scenery` it works with their smaller copies. It costs a little graphics time at 16x. Both apply at the next frame.

### Timing

`video.frame_rate` sets how many pictures the game works out per second. `30` is the original: one picture per step of the game, and the picture of every step is the original's. A higher value makes the game itself advance in smaller steps, so every picture is a real one, worked out for its own moment and not blended from two others: the player's movement, the animation, hair, the cameras and the stick are taken on every picture. `display` follows the refresh rate of the window's display and `unlimited` draws as many as the machine can. Parts of the game that have not learnt to advance by a part of a step keep moving 30 times per second, and movies always keep their own rate. When the display or the machine shows fewer pictures than the rate asks for, the game takes larger steps and keeps its pace, and below 30 pictures per second it slows down, as the original did. The game's speed, its sound and the length of everything are the same at every rate.

The game runs at its own rate whatever the display does. `video.field_rate` sets that rate: `console` is the console's rate of 59.94 fields per second (29.97 logic frames), with the original's timing and pitch. `60` runs at exactly 60 fields, which paces evenly on a 60 Hz display at the price of game and sound 0.1 % faster. `video.vsync` decides whether a picture waits for the display's refresh (`on`, no tearing), is shown at once (`off`) or waits but shows a late picture at once (`adaptive`). The program shows at most one picture per field, or per frame of a higher frame rate, on a schedule that does not drift, so that pictures keep their rhythm when the display does not wait. A deterministic run (`--step`) keeps vsync and that pacing off whatever the settings say.

`video.backend` picks the graphics interface at the start. When the chosen one is not available, the session logs a warning and uses the default.

### Pausing when unfocused

With `video.pause_unfocused` on, which is the default, the game stops when its window loses the focus: no logic frame, no new picture and no sound. The program still takes events a few times a second, so the focus coming back, a request to quit or a change of the window reach it. When the window has the focus again the game goes on, and its frame clock forgets the pause, as it does after a long load. The log notes both moments. A hidden run and a deterministic run never pause this way, since their windows have no focus to lose.

### Memory use

The game's own memory (`game-mem=` on the statistics line) is 25 to 45 MiB of it. The rest is the program's, the graphics driver's and the system libraries'. Measured with the statistics line (`rss=`) on a Linux machine with an NVIDIA card, hidden real-time runs at 240 pictures per second, the resident memory is about 380 MiB in a field place and 380 to 400 MiB in a battle, of either game. About 90 MiB of it is the driver's memory shared with the card, which the system counts as shared memory, and about 50 MiB the driver's own libraries.

The program keeps its memory down in these ways:

- On Linux, the Vulkan loader opens only the drivers of the vendors of the machine's display cards first, and every driver, the software ones too, only when none of those gives an adapter. Each Mesa driver the loader opens brings a compiler library of about 24 MiB that stays in memory after the driver is closed. A driver choice of the user (`VK_LOADER_DRIVERS_SELECT`, `VK_LOADER_DRIVERS_DISABLE`, `VK_DRIVER_FILES`, `VK_ICD_FILENAMES`) is left as it is.
- The texture sets free their pixels once the pictures are on the card ([the scene renderer](../base/render-scene.md#models-and-texture-sets), [files](../base/files.md)).
- The scene renderer frees the set-ups it keeps between pictures when they are not used for 2 seconds of game time ([the set-up kept between pictures](../base/render-scene.md#the-set-up-kept-between-pictures)).
- Every 5 seconds a thread of the program asks the C library's allocator how much memory it holds free, and past 8 MiB has it give the free pages back to the system (GNU C library only, `app/heap_trim.cpp`). After a place or a battle is left, much of what the program freed would otherwise stay resident.

On GNOME under Wayland the window's title bar is drawn by the GTK plugin of the decoration library, which brings GTK and its libraries, about 10 MiB.

## Sound

The Sound tab of the launcher's settings and of the settings page (`--launcher-open settings=sound` opens it) has two sections. Volume has five sliders, 0 to 100 percent, all at 100 by default: Master, Music, Sound effects, Voices and Movies. Each game tags its sounds with these groups, so a slider changes only its own kind of sound, and Master changes everything. A change is heard at once, without a click, and the levels multiply with the game's own volume options. At 100 the sound is exactly what the game makes. Output has the output device, the output buffer and mute in the background.

`audio.device` names the device the sound plays on, as the system names it. Empty is the system's default device, and the game follows it when the system changes it. A change applies while the game plays. When the chosen device is unplugged the sound moves to the default device with a notice at the top of the window, and a second notice says when it is back and the sound returns to it. A device with more than two channels plays the stereo mix on its front left and right channels. `audio.latency` sets the buffer the sound is handed to the system in: `normal` leaves it to the sound library, `low` is 512 frames (about 11 ms), which can make the sound break up on a slow computer, and `high` is 4096 frames (about 85 ms). `audio.mute_unfocused` silences the sound while the window is in the background and the game keeps running, which only happens while `video.pause_unfocused` is off. While the game is paused in the background nothing plays either way.

The mix groups are described in [Audio](../base/audio.md#mix-groups), and which sound of each game belongs to which group in the sound pages of [Episode I](../x1/sound.md#mix-groups) and [Episode II](../x2/sound.md#mix-groups). A few sounds cannot be told apart and follow another group. `--set audio.volume.music=0` sets a level for one run. The sound files of automated runs (`--audio-out`) never depend on the device or the buffer, and the levels given with `--set` do apply to them ([Automated runs](automated-runs.md)).

## Input and remapping

The game sees the console's pads, two of them. The program maps the computer's devices onto those pads through control profiles, named sets of bindings from keys, mouse buttons, gamepad buttons and axes to the pad's controls. The base's input module does the mapping ([Input](../base/input.md)). The settings decide which device drives which pad, which profile each game uses and what each profile binds.

| Key | Default | Meaning |
| --- | --- | --- |
| `input.keyboard.pad` | `pad1` | The pad that the keyboard and mouse drive: `pad1`, `pad2` or `none` |
| `input.pad1.gamepad` | `auto` | The gamepad that drives pad 1: `auto` for the first connected one that pad 2 does not have, `none`, or a model id such as `pad-045e-028e` for the first gamepad of that model |
| `input.pad2.gamepad` | `auto` | The gamepad that drives pad 2, by default the second one connected |
| `input.button_symbols` | `auto` | The button symbols and names the games show: `auto`, `original` or `xbox`, see below |
| `input.active_profile` | `default` | The control profile for all games |
| `input.game.GAME.profile` | empty | One game's control profile, for example `input.game.x2.profile`. Empty means the one for all games |
| `input.program.NAME` | per control | The sources of a program control, see below |

A gamepad keeps its pad while it stays connected, and a pad that loses its gamepad takes the next one.

### Button symbols

The games name and draw the console controller's buttons: cross, circle, square, triangle, L1 to R3, select and start. They can show the Xbox buttons in their place, A, B, X, Y, LB, RB, LT, RT, LS, RS, back and start, drawn in the same style. The Xbox symbols follow the default gamepad layout, which goes by position, so A stands where cross is, B where circle is, X where square is and Y where triangle is.

`input.button_symbols` chooses them. `original` always shows the console's symbols and `xbox` always the Xbox ones. `auto`, the default, goes by the gamepad that drives pad 1:

- An Xbox gamepad or a gamepad of any other make that the program does not know shows the Xbox symbols.
- A gamepad with cross and circle buttons and a Nintendo gamepad (whose letters sit in other places) show the console's symbols.
- With no gamepad on pad 1 the console's symbols are shown.
- The keyboard used beside a gamepad changes nothing. Plugging a gamepad in or out changes the symbols at that moment.

The symbols change at once, also in the middle of a screen, and only what is shown changes: the controls, saves and input recordings stay the same. A recording played with `--replay` and a run with `--no-input` show the console's symbols unless the setting names a set. The choice is also on the Controls screen, under Profiles and gamepads, as Button symbols.

### Profiles

A control profile is one complete layout. It has the keyboard profile, which binds keys, mouse buttons and the mouse wheel, the gamepad profile, which binds buttons and axes for every gamepad whose model has no profile of its own, and a model profile for each gamepad model the player tuned, which starts empty, meaning "as the gamepad profile". The profile the program makes itself is `default`. A profile the player makes has an id and a name. The keys are under `input.profiles.ID.`, and the settings file holds named profiles as the player makes them. A profile of the player's writes only the options that differ from their defaults.

| Key | Default | Meaning |
| --- | --- | --- |
| `input.profiles.ID.name` | empty | The name the player gave the profile |
| `input.profiles.ID.turbo_frames` | 2 | Logic frames that a turbo binding presses its control, and then releases it, 1 to 60 |
| `input.profiles.ID.keyboard.bindings` | The keyboard layout | The keys and mouse buttons of each control |
| `input.profiles.ID.gamepad.bindings` | The layout by position | The buttons and axes of each control |
| `input.profiles.ID.gamepad.dead_zone` | 0 | Percent of a stick's travel read as rest, for a worn stick |
| `input.profiles.ID.gamepad.threshold` | 50 | Percent of an axis's travel that presses a button bound to it, such as a trigger on L2 |
| `input.profiles.ID.gamepad.sensitivity` | 100 | Percent factor on a stick's travel past the dead zone |
| `input.profiles.ID.gamepad.invert_left_x`, `invert_left_y`, `invert_right_x`, `invert_right_y` | 0 | 1 swaps the two directions of that stick axis, as the game reads it |
| `input.profiles.ID.gamepad.swap_sticks` | 0 | 1: the sources bound to the left stick drive the right stick and the other way round |
| `input.profiles.ID.gamepad.round_left`, `round_right` | 0 | 1: the dead zone of that stick is a circle, so a diagonal needs no harder push |
| `input.profiles.ID.model.MODEL.name` | empty | The name the gamepad gave, for reading the file |
| `input.profiles.ID.model.MODEL.bindings` | empty | That model's bindings. Empty for those of the gamepad profile, `none` for no binding |
| `input.profiles.ID.model.MODEL.dead_zone`, `threshold`, `sensitivity` and the stick keys above | -1 | That model's tuning. -1 for the gamepad profile's value |

Model profiles that the settings file names are registered when it is loaded. The keys of an older version, `input.profile.*`, are moved into the default profile once, when the program starts.

A bindings value is a list of `ACTION=SOURCE SOURCE` entries joined by `; `. A keyboard source is `key:NAME` (such as `key:Z`, `key:Space`, `key:Up`), `mouse:left` and the other mouse buttons, or a wheel direction such as `mouse:wheelup`. A gamepad source is `pad:BUTTON` (`south`, `east`, `west`, `north`, `start`, the shoulders, the d-pad and so on) or `axis:AXIS+` and `axis:AXIS-`, optionally with `/threshold=N` or `/dead_zone=N`. `A&B` is a combination of two sources held together, the held one first (`key:LeftShift&key:Z`), and `/toggle` or `/turbo` after a source gives its mode. Several sources may drive one control and one source may drive several. The default layouts are in [From a disc to a running game](getting-started.md#controls).

### Remapping

The Controls tab of the Settings screen, in the launcher and over a game, lists each control with its key and its gamepad button. Choose one and press the new key or button. **More control settings** has the rest: a profile for each game, the profile being edited, Manage profiles (New, Copy, Rename, Delete, and Restore for the default one), the pads and their gamepads, the bindings of each device with its sticks, and the program controls. Choosing a control there lists its keys and buttons, each with its mode (Held, Toggle or Turbo), and adds, removes or restores them. The parts in detail:

- **Managing profiles.** New, Copy, Rename and Delete work on the player's profiles, and Restore Default puts the default profile back as the program made it. The default profile cannot be deleted or renamed. One row chooses the profile for all games, and one row per game chooses that game's profile, which is "as for all games" until it is set. A separate row, Profile being edited, chooses what the bindings below belong to and does not switch any game. Choosing a profile for a game applies at once, in play too.
- **The next profile key.** The program control Next control profile is unbound by default. When it is bound, it switches the running game to the next profile and shows "Control profile: NAME" over the picture.
- **Binding.** On the Controls tab, choosing a control waits for its new key or button, which replaces the old one. In More control settings, a control has a page with its keys and buttons, and rows that add one, add a combination, clear the control or put it back to the program's own layout. A new binding is made by capture: press the key, button or stick within five seconds. Escape cancels a capture. While a capture waits, it takes the presses before anything else. For a combination, hold a key or button and press a second one. A first press let go alone is a single source. Combinations work for a modifier and a key, for two pad buttons, and for a button and a trigger. Left and Right on a source change its mode, and X or the left face button removes it. Held presses the control while the source is held, Toggle switches it on and off with each press, and Turbo repeats it while the source is held at the profile's turbo speed.
- **Conflicts.** When a captured source already drives another control of the game or of the program, the screen asks what it should do for the new one: Swap, Keep both or Cancel.
- **Sticks.** The bindings of a gamepad have the settings of its sticks: swap the two sticks, invert each stick axis, the round dead zone of each stick and the profile's turbo speed. One-handed or left-handed layouts are made from a rebind, Swap and Toggle.
- **Gamepads.** The button names follow the pad's make: "A button" and "LB" for an Xbox layout, "Cross button" and "L1" for a cross and circle layout, "B button" and "ZL" for a Nintendo layout. A notice such as "Gamepad connected: NAME (pad 2)" appears when a gamepad connects or leaves, and the pad list shows each one's make.

The names of the controls come from the game module, which gives each a name for the file and a label for the screen. Episode I names the console pad's controls: `cross`, `circle`, `square`, `triangle`, the directions, `l1` to `r3`, `start`, `select` and the stick directions such as `left_stick_up`. A keyboard binding then reads, for example, `cross=key:Z key:Space`.

### Program controls

Program controls, in More control settings, lists the keys and buttons that belong to the program and not to a game. They are shared by every profile, and each one is rebound like a pad control, combinations and the conflict question included, and has no modes. A row restores every program control. [Keys of the program](#keys-of-the-program) lists them with their defaults. A press that a program control uses is not passed on to the game.

## Fast forward and battle speed

Fast forward speeds the game up while a key or button is held, so that long stretches such as text, walking and menus pass quickly. It is a program control, `fast_forward`, and by default it is Tab, the share button of a gamepad and the touchpad click of a gamepad, buttons that no game uses. It is bound like the other program controls. The Speed section of the Gameplay settings has the factor (×1.5, ×2, ×3 or ×4, default ×2), the mode (`hold`, the default, or `toggle`), the mark and the battle speed.

`speed.battle` is a speed that applies by itself from the start of a battle to its end, the result screens included, so that battles go faster without holding anything. It is `off` by default. The fast forward still works in a battle, and the faster of the two counts. A small mark at the top right of the picture, "Fast forward ×2" or "Battle speed ×2", says that a speed-up is on, and `speed.fast_forward.indicator` turns it off.

Menus and text boxes speed up like the rest of the game. By default (`speed.audio=cutscenes`), audio speeds up (with pitch-preserving time-stretching and closed-loop sync) only during in-game cutscenes and pre-rendered movies so dialogue stays in sync, while field exploration, menus and battles (including `speed.battle`) keep their normal audio speed. Setting `speed.audio=fast_forward` also scales audio when fast forward is active while keeping `speed.battle` at normal audio speed, and `speed.audio=always` scales audio across all states. At a high picture rate the display still gets its pictures: at 240 pictures a second, double speed shows 240. In a deterministic run (`--step`) and in a recording the player's fast forward and battle speed are off. [Game speed](../base/runtime.md#game-speed) describes how the layers combine, and [Debug tools](debug-tools.md#game-speed) the Speed panel, which wins while it is set.

## Saves

The Saves tab of the settings has the automatic save and save anywhere.

The automatic save writes the game by itself, into a slot of its own, after the chosen minutes of play: `saves.autosave` (on by default), `saves.autosave_minutes` (5, 10, 15 or 30, default 10) and `saves.autosave_notice` (on by default, a short note "Game autosaved" when it is done). The interval and the notice are shown under the automatic save only while it is on. Time while the game is paused or the window is in the background does not count. When the time has passed, the save is made at the first moment the game itself could save: a field with the party in the player's control, never in a battle, an event, a movie, a menu, a fade, a change of place or a disc read. The game must have been in that state for one second of play before the save is made. A save that fails is tried again after a minute of play. The write takes a few milliseconds on the game's thread, once per interval.

The autosave is the first entry of the game's save and load screens, above slot 1, marked AUTOSAVE with its age. It loads like any other slot, with the party where it stood, and cannot be chosen when saving. The load screen opens with the cursor on the newest save, and the title's Continue is offered when only an autosave exists. With `saves.autosave` off nothing is written, and the entry stays visible while an autosave exists so that it can still be loaded. Your own slots are never touched by it. It is the file `autosave.zsav` with its backup in the game's save folder of the user folder, `data/x1/saves/` or `data/x2/saves/`, beside the slot files. The launcher's list of saves and `zconv saves slots` list it, an import never writes over it, and an export does not offer it.

`saves.save_anywhere` is off by default, so that a game saves at its save points as in the original. When it is on, the game's own menu offers its save screen wherever the menu can be opened: Episode I's main menu gets a Save row (its tenth row, which the original leaves empty), and Episode II's main menu gets a Save card. A save made this way loads with the party where it stood, and a save made at a save point is the same as without the option.

## Field quick heal

The Field section of the Gameplay settings has `field.quick_heal` (off by default), `field.quick_heal_priority` (`items` by default, or `skills`) and `field.quick_heal_notice` (on by default, hides or shows the brief top-right overlay note while always keeping the game's sound effects). When `field.quick_heal` is on, pressing R3 (`F` on the keyboard by default, remappable in Controls) while in control of the party in the field heals every party member to maximum HP:

- With `field.quick_heal_priority=items` (default), it uses field-usable medicinal HP items first (preferring pure HP items before HP+EP items and avoiding unnecessary overheal), then falls back to field-usable healing skills of any party member who has one available and enough EP.
- With `field.quick_heal_priority=skills`, it uses field-usable healing skills with available EP first (optimizing HP restored per EP), then falls back to field-usable medicinal HP items if any party member is still below maximum HP.
- In Episode I, if `game.x1.debug.menus` is also on, R3 keeps opening the developers' script debug menu. In Episode II and Episode III, E.S. field segments heal the E.S. party using E.S. healing items (and E.S. field healing ethers where the game allows them).

The interface language does not apply inside the games: their screens, the autosave entry included, are in English.

## Interface language

The launcher, the settings and the debug panels are translated through language files. A language file is `CODE.toml` in `config/lang/` of the user folder or in `lang/` beside the program, and the player's own file of a code wins over the one that comes with the program. `ui.language` chooses the code. `auto` takes the first of the system's languages that has a file, trying each with and without its region, and English otherwise. The program comes with a Spanish file.

`zohar --strings` prints every interface string with its English text as a template to start a translation from, and `zohar --check-language FILE` lists the keys a file lacks, the keys the program does not have and the texts it cannot use. The built-in fonts have the Latin letters with accents only. `ui.font` gives the settings page and the panels in a game another font. The launcher keeps its own.

The game's own text does not change with `ui.language`. A translation of the game is a mod.

## Mods

A mod is a folder or a pack with a manifest `mod.toml`, kept in `mods/<game id>/` of the user folder. It holds one folder per kind of file with the game paths inside ([the layout of a mod](../base/mods.md#the-layout-of-a-mod)): `textures/<path>/NN.png` replaces one picture of a file's twin, `models/`, `sounds/` and `movies/` hold models, sound and movies in forms common programs edit, `text/` the text tables, whose entries replace those of the project data pack's tables, and `files/<path>` replaces a whole file of the game, or one member of a container as `files/<container>#<n>`. Mods carry translations of a game and other changes to its files. `files.mods.<game id>` names the active mods by their ids, in order, and `--mod` adds more for one run. They are mounted in order, each above the one before, so the last one is on top, and above them the layer the program generates from them: the recomposed containers and the twins of the changed files, built once for a set of mods and kept in `data/<game id>/modcache/`. A missing, damaged or unsound mod is logged and left out, and the game runs without it. [Mods](../base/mods.md) describes the whole, and [Translations](../x1/translations.md) shows how Episode I uses it. [Modding](../modding/README.md) explains, step by step, how to install mods and make your own.

## Image replacement

A mod can replace the pictures the game draws from its textures (the places, the characters, the objects, the 2D screens, the battle interface, the effects and the font) one by one. A replacement is a PNG file below the mod's folder `textures/`, in the folder of the game path of the file and named by the picture's number in the file: `textures/data/char/pc/kosmos.xtx/03.png` replaces picture 3 of `data/char/pc/kosmos.xtx`. The numbers have at least two digits (`00.png`, `01.png` ... `99.png`, `100.png`). A picture of an archive member has the member's number after a `#` in its folder's name (`textures/data/scene/ST0210.a#2/01.png`), and one of the set inside a model file `#set` (`textures/data/char/pc/kosmos.lex#set/00.png`). Mods that replace different pictures work together, even pictures of the same file, so one mod may change the ground and another the characters. Where two mods hold the same picture, the one mounted later wins.

To find the pictures, run the game with `--dump-textures DIR` (or the setting `files.dump_textures`) and play through the part to change. Every picture the game draws from its textures is written once below `DIR`, at the path a replacement of it has, and each folder gets an `index.txt` with a line per picture: its name, its size and the place it is read from in the console's texture memory. Runs into the same folder add only the pictures it does not hold yet. The folder has the layout of a mod: keep the pictures to change, edit them, delete the others, add a `mod.toml` and put the folder in `mods/<game id>/` or name it with `--mod`.

A replacement must be an 8-bit RGBA PNG whose width and height are those of the picture it replaces times one whole factor, the same both ways: the same size, twice, three times, four times and so on, up to 8192 pixels a side. A larger replacement is drawn in the same place as the picture, with its extra detail, which shows at a higher internal resolution (`video.resolution`). Its alpha is the ordinary one, 255 opaque. A file of another kind or size is left out with a warning in the log that names it and says why, and the game draws its own picture. Without any picture in the mounted mods the program does no work for them.

## Keys of the program

These keys belong to the program in a session. The game never sees them. They are the program controls of the Controls settings, so each one can be rebound or have more sources added, except F10, which belongs to the free camera. The table gives the defaults.

| Key | What it does |
| --- | --- |
| F1 | Shows and hides the debug panels |
| Escape, a gamepad's guide button, or its right shoulder button held with Start | Opens and closes the settings page. The guide button goes to the game instead when the profile in effect binds it |
| F5 | Pauses and resumes the game, while the tester tools are on |
| F6 | Runs one frame while paused, while the tester tools are on |
| F7, F8 | Slows the game down and speeds it up, while the tester tools are on |
| F9 | Turns the free camera on and off |
| F10 | While the free camera is on, gives the keyboard back to the game and takes it again |
| F11 | Cycles the window mode |
| Tab, or a gamepad's share button or touchpad click | Fast forward, held or toggled as the Speed settings say ([Fast forward and battle speed](#fast-forward-and-battle-speed)) |
| none | Next control profile. It has no key until the player binds one |

The speed keys do nothing in a deterministic run. While the free camera flies, the keys, buttons and sticks it uses do not reach the game. [Debug tools](debug-tools.md) explains the speed controls and the free camera.
