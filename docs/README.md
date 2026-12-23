# Project Zohar documentation

Project Zohar is an unofficial PC port of the three main Xenosaga games: *Xenosaga Episode I: Der Wille zur Macht*, *Episode II: Jenseits von Gut und Böse* and *Episode III: Also sprach Zarathustra*. The project makes programs of them for Linux, Windows and macOS that run without emulating the PlayStation 2. These pages call the games Episode I, II and III, and call the PlayStation 2 the console.

The three games share one base and one program. The base is the code that every game stands on: memory, threads, files, settings, input, sound, rendering, movies, saves, disc reading and the debug panels. The program, `zohar`, is the executable a player starts. It holds the base and the game modules, where a game module is the code of one game, and runs one game at a time.

The repository holds no game data. Each player converts their own disc once, and the program plays from the converted files.

## How the port is put together

The port has four parts that meet only at run time: the player's disc, the converter, the data packs and the program.

The disc is the player's own, as an image file (`.iso`, `.chd`, `.cso`, `.zso`) or a folder of its files. The program never reads it while playing. Instead the converter, `zconv`, reads it once. It checks that the disc is one the game module knows, then writes data packs, which are files in the project's own container format (`.zpk`): the main pack holds every file of the disc's archives under its game path, unchanged except that files the disc stores packed are expanded, and the render pack holds pictures, fonts and models already decoded into forms that a modern graphics card takes directly. The launcher inside the program can run the same conversion. Both packs go to the player's user folder.

The build adds a third pack of its own, the project data pack (`x1.project.zpk` for Episode I). It holds the text tables of the game module and sits beside the program. A player can add mods on top, folders or packs that replace files, members of containers and pictures, translations among them ([mods](base/mods.md)).

The program is made of the base, the application code in `app/` (the launcher, the game session, the settings screens) and the linked game modules. When a game starts, the program reserves the game's memory, mounts the packs into one file system, opens the window and the graphics device, and calls the game module's run function. From then on the game module drives the frames and the base serves its requests for files, pictures, sound and input.

The diagram follows the data from the disc to a running game.

```mermaid
flowchart LR
    disc["The player's disc<br/>(image file or folder)"]
    conv["Converter<br/>zconv, or the launcher"]
    main["main.zpk<br/>files of the disc"]
    render["render.zpk<br/>decoded pictures, fonts, models"]
    project["x1.project.zpk<br/>text tables, made by the build"]
    over["Mods<br/>and their generated layer"]
    subgraph program["The program zohar"]
        app["app/<br/>launcher, session, settings"]
        base["base/<br/>memory, files, input, audio,<br/>rendering, saves, debug panels"]
        game["Game module<br/>games/x1/"]
    end
    disc --> conv
    conv --> main
    conv --> render
    main --> base
    render --> base
    project --> base
    over --> base
    app --> base
    game --> base
```

Three rules keep the parts apart. The base never includes a header of a game module, so nothing in it depends on one game. The game code of a module never includes a header of another game module or of a third-party library. And a game module reaches the program through one descriptor, `ZGameModule` in `base/include/zohar/zgame.h`, which names its id, its packs, its run function, its settings and its debug content. A second game adds a folder under `games/`, a converter part and a descriptor, and the program, the base and the data pack format stay as they are.

## A reading path

For a first visit, read in this order:

1. [About the project](about.md): what the project is.
2. [From a disc to a running game](guide/getting-started.md): the player's view, from a disc image to the first picture.
3. [The base](base/README.md): the architecture of the shared code, its layers, its threads and one frame from start to end.
4. [The game module interface](base/game-module.md): what a game gives the program and what it gets back.
5. [Episode I](x1/README.md): how the first game module is laid out and where each of its subsystems lives.

Then follow the subject at hand. Someone who wants to change the code reads [Building](guide/building.md) and [Automated checks](guide/checks.md). Someone who tests by hand reads [Running the program](guide/running.md), [Debug tools](guide/debug-tools.md) and [Reporting a problem](guide/reporting-problems.md). Someone who wants to install or make mods starts at [Modding](modding/README.md), which needs no programming. The [glossary](glossary.md) defines every term these pages use, with a link to where each is explained.

## Guide

| Page | Subjects |
| --- | --- |
| [About the project](about.md) | Goals, what the repository holds |
| [From a disc to a running game](guide/getting-started.md) | The supported disc, the user folder, converting with the launcher or `zconv`, the first start, saves of the console's memory card |
| [Building](guide/building.md) | Requirements, presets, the dependencies fetched at configure time, the movie decoding library, platform notes, the release archive |
| [Running the program](guide/running.md) | The options by purpose, the launcher, the settings and the settings file, the user folder, display, input and remapping, function keys |
| [Updates](guide/updates.md) | The opt-in check for a new release: turning it on, Check for updates now, the question, the one request it sends, behaviour without a network or libcurl |
| [Reporting a problem](guide/reporting-problems.md) | The log files, the problems the program detects, the hang watchdog, the problem report folder, what to send |
| [Debug tools](guide/debug-tools.md) | A tour of the debug panels: panels, actions, the free camera, picking, world drawing, render views, performance, tester tools |
| [Automated runs](guide/automated-runs.md) | Step mode, input recordings and replays, the state hash, captures, the run report |
| [Data packs and tools](guide/data-packs-and-tools.md) | The pack kinds and the command line tools |
| [Automated checks](guide/checks.md) | The tests, the rule checks and the scans of the release archive |
| [Glossary](glossary.md) | Every term of the documentation, with a link to its explanation |

## Modding

The modding pages are written for players and modders. They explain in plain words how to install mods and how to make them, with step-by-step examples, and each ends with a link to the technical page of its subject.

| Page | Subjects |
| --- | --- |
| [Modding](modding/README.md) | What a mod is, what it can change, the four steps of making one |
| [Installing and using mods](modding/installing-mods.md) | The launcher's Mods screen: adding, enabling, ordering, conflicts, removing |
| [Getting the game's files](modding/getting-the-files.md) | `zmod extract`, the folders it writes, patterns, raw files |
| [Making your first mod](modding/first-mod.md) | The whole loop on one picture: extract, edit, `zmod diff`, `zmod check`, enable, `zmod pack` |
| [Pictures](modding/pictures.md) | PNG rules, larger pictures, transparency, finding a picture with the texture dump |
| [Models](modding/models.md) | glTF, what a model edit may change, notes for Blender |
| [Sounds](modding/sounds.md) | WAV rules, loops, rates, sound memory |
| [Movies](modding/movies.md) | Replacing a movie with a new or upscaled video |
| [Text](modding/text.md) | Dialogue and names in a spreadsheet, tags, limits, translations, glyph patches |
| [Game data tables](modding/tables.md) | Prices, shops, items, enemies, the K-2 debt quest |
| [How mods combine](modding/combining-mods.md) | The order of mods and their conflicts |
| [Sharing a mod](modding/sharing.md) | `mod.toml`, folder or `.zpk` |
| [Troubleshooting](modding/troubleshooting.md) | The messages of `zmod check` and the launcher, a mod that seems to do nothing, the generated files, questions |
| [The zmod commands](modding/zmod.md) | Every command and option of `zmod` |

## The base

| Page | Subjects |
| --- | --- |
| [The base](base/README.md) | The architecture: layers, modules, threads, the frame, what a game module gets |
| [Common definitions](base/common.md) | `zbase`: the error codes and the macros every public header shares |
| [Game memory](base/memory.md) | `zmem`: the reserved range that holds a game's memory |
| [Threads, clock and float mode](base/runtime.md) | `zrt`: the game's threads, the frame clock, the float mode, the hang watchdog |
| [Packs and the file system](base/files.md) | `zfs`: the pack format and the stack of mounted packs and folders |
| [Settings](base/settings.md) | `zcfg`: the settings registry and the settings file |
| [Logging](base/logging.md) | `zlog`: channels, levels, sinks and the log file of a run |
| [Interface strings](base/strings.md) | `zstr`: translated texts of the program's interface |
| [Window, events, time and pacing](base/platform.md) | `zp`: the window, events, the user folders, time |
| [The game module interface](base/game-module.md) | `zgame`: the descriptor of a game and the arguments of its run |
| [Script bytecode and script inspection](base/bytecode.md) | `zbc`, `zscript_inspect`: reading and inspecting the games' script code |
| [Text tables](base/text-forms.md) | The text of the games as CSV tables that a mod edits, and how they reach the game |
| [Data tables](base/table-forms.md) | The records of the games' data files (items, enemies, shops...) as CSV tables that a mod edits, and how they reach the game |
| [Input](base/input.md) | `zi`: the console's pads, bindings, profiles, recordings |
| [Audio](base/audio.md) | `za`: the voice model, mixing and output |
| [Movies](base/video.md) | `zv`: movie decoding through the movie decoding library |
| [Saves](base/saves.md) | `zsv`: save slots and the console's memory card formats |
| [Disc images](base/disc.md) | `zd`: image files and folders of a disc |
| [Rendering](base/render.md) | `zr`: the context, the frame, the render thread, internal resolution, presentation, the 2D services |
| [The device layer](base/render-device.md) | `zr_gpu`: the layer over the graphics interface |
| [The scene renderer](base/render-scene.md) | `zr_scene` and its vertex stages |
| [Per-pixel outputs and the frame before](base/render-outputs.md) | Motion, normal, base colour and id beside the picture, the previous-frame store, camera cuts |
| [Debug panels](base/debug.md) | `zdbg`: panels, the registry, actions, layout, content and tester tools |
| [World drawing, free camera, picking and render views](base/debug-world-tools.md) | The debug tools that look into the game's world and its pictures |
| [Problems, detectors, stand-ins and the run report](base/problems-and-reports.md) | `zdbg_problems`, `zdbg_detectors`, `zdbg_stand_in`, `zreport` |

## Episode I

The game module of Episode I is `games/x1/`.

| Page | Subjects |
| --- | --- |
| [Episode I](x1/README.md) | Overview of the game module: layout, units, how it is built, where each subsystem is |
| [Start-up, the frame and code overlays](x1/start-up-and-code-overlays.md) | How the game starts, one logic frame, the parts of the program loaded on demand |
| [Files and resources](x1/files-and-resources.md) | How the game finds and loads its files |
| [Math](x1/math.md) | Vectors, matrices and the arithmetic the game depends on |
| [Rendering](x1/rendering.md) | How Episode I draws through the base's renderer |
| [Disc conversion](x1/conversion.md) | What the converter reads from the disc and writes to the packs |
| [Releases](x1/releases.md) | The North American and Japanese releases the game plays |
| [Field and maps](x1/field.md) | The field, its places and its actors |
| [The script machine](x1/script-machine.md) | The machine that runs the game's scripts |
| [Effects](x1/effects.md) | The effect system |
| [Sound](x1/sound.md) | Music, sound effects, voices and streams |
| [Movies](x1/movies.md) | How the game plays its movies |
| [Battle](x1/battle.md) | The battle system |
| [Menus](x1/menus.md) | The menus and their screens |
| [Saves](x1/saves.md) | Saving and loading, the slots and memory card import and export |
| [The save block](x1/save-block.md) | The format of the saved record |
| [Text](x1/text.md) | Fonts, messages and the text tables |
| [Translations](x1/translations.md) | How a translation of the game is made and loaded |
| [Minigames](x1/minigames.md) | The minigames |
| [Terminal, mail and database](x1/terminal.md) | The in-game terminal |
| [Debug tools of Episode I](x1/debug-tools.md) | The game's debug menu and test screens, the module's panels, layers and tester actions |
| [Options and the defect register](x1/options-and-defects.md) | The game's settings and the register of the original's defects |
| [Automated runs of Episode I](x1/automated-runs.md) | The game's arguments, its report sections and the sweeps |

## Episode II

The game module of Episode II is `games/x2/`.

| Page | Subjects |
| --- | --- |
| [Episode II](x2/README.md) | Overview of the game module: layout, units, how it differs from Episode I, where each subsystem is |
| [Start-up, the frame and code overlays](x2/start-up-and-code-overlays.md) | How the game starts, the one thread, the frame, the two code overlays |
| [Files and resources](x2/files-and-resources.md) | The file layer, the two discs and their packs, the resource script of a place |
| [Disc conversion](x2/conversion.md) | What the converter reads from the two discs and writes to the packs |
| [Releases](x2/releases.md) | The North American and Japanese releases the game plays |
| [Text](x2/text.md) | The text tables and how they fill the game's text cells |
| [The script machine](x2/script-machine.md) | The SB machine: images, libraries, threads and engine calls |
| [Field](x2/field.md) | The field loop, places, actors, cut scenes and cameras |
| [Battle](x2/battle.md) | The battle overlay |
| [Menus](x2/menus.md) | The pause menu, message windows and the screens of the main program |
| [Movies](x2/movies.md) | Story movies with sound and the event movies of cut scenes |
| [Sound](x2/sound.md) | Sample banks, songs, streams and the voice bank |
| [Saves](x2/saves.md) | The memory card module on save stores and the check for Episode I's saves |
| [The save block](x2/save-block.md) | The format of the saved image |
| [Options and the defect register](x2/options-and-defects.md) | The game's setting, the register and the places where the code departs from the original |
| [Automated runs of Episode II](x2/automated-runs.md) | The game's arguments and the report's section |
| [Debug tools of Episode II](x2/debug-tools.md) | The module's panels, actions, world layers, free camera, script debugger and detectors |

## Episode III

The game module of Episode III is `games/x3/`.

| Page | Subjects |
| --- | --- |
| [Episode III](x3/README.md) | Overview of the game module: layout, units, how it differs from Episodes I and II, where each subsystem is |
| [Start-up, the frame and code overlays](x3/start-up-and-code-overlays.md) | How the game starts, the one thread, the frame, the three code overlays |
| [Files and resources](x3/files-and-resources.md) | The file layer, the two discs and their packs, key tables, Xc compression and place resource lists |
| [Disc conversion](x3/conversion.md) | Release identification, the data and render packs, twins and modding hooks |
| [Releases](x3/releases.md) | The North American and Japanese releases the game plays |
| [Text](x3/text.md) | Episode III's text tables for mods, characters and limits |
| [Data tables](x3/tables.md) | The battle data file and the shops as tables of mods, and the glyph patches of the font |
| [The script machine](x3/script-machine.md) | The byte-addressed SB machine: images, 99 opcodes, tagged stacks, threads and engine calls |
| [Field](x3/field.md) | The field loop, places, map units, collision, lighting, effects, filters and cameras |
| [Battle](x3/battle.md) | Character battles, E.S. battles, the battle interface and wide-picture anchors |
| [Menus](x3/menus.md) | The main menu, shops, Database, message windows, Data mode, HaKox and embedded settings tabs |
| [Movies](x3/movies.md) | Story movies with captions, title movies and replacement video forms |
| [Sound](x3/sound.md) | The SNDF driver on the voice bank, DTPK banks, sequences, ADX streams and WAV forms |
| [Saves](x3/saves.md) | Save slots, computer-worded messages, automatic saves, Episode II clear data and console save import/export |
| [The save block](x3/save-block.md) | The format and checksum of the saved image |
| [Button symbols](x3/button-symbols.md) | The console's or the Xbox buttons in the menu atlas, the font and the words of the texts |
| [Options and the defect register](x3/options-and-defects.md) | System and fix settings, the register of defects and the float pass |
| [Automated runs of Episode III](x3/automated-runs.md) | The game's arguments, the battle pilot, probes and the run report |
| [Debug tools of Episode III](x3/debug-tools.md) | Panels, typed actions, world layers, free camera, picking, script debugger and detectors |
