# From a disc to a running game

The program plays a game from data packs, files in the project's own container format (`.zpk`), that the player makes once from their own disc. Nothing of the game comes with the program: the release archive and the repository hold the program, the converter and the project's own text tables, and the player's disc supplies everything else. Getting to the first picture of a game therefore takes three steps: find the program, convert the disc into the user folder, and start the game.

This guide follows those steps for *Xenosaga Episode I*. It is written for someone who has unpacked a release archive or built the program from source ([Building](building.md) explains the build). [Running the program](running.md) goes further into the options, the settings and the keys.

[← Back to the index](../README.md)

## What you need

You need your own disc of the game. Each episode plays from its North American release (`SLUS-20469` for Episode I; `SLUS-20892` and `SLUS-21133` for Episode II; `SLUS-21389` and `SLUS-21417` for Episode III) and from its Japanese release (`SLPS-29002`, `SLPS-25368` / `SLPS-25369`, `SLPS-25640` / `SLPS-25641`). For two-disc games, convert each disc one by one into the same folder (see [With the launcher](#with-the-launcher)). Modified versions of those discs that keep their program play too, such as an Undub that puts Japanese voices on the North American discs. The disc can be given in any of these forms:

| Form | Notes |
| --- | --- |
| `.iso` | A plain image of the disc |
| `.chd` | A compressed image |
| `.cso`, `.zso` | Compressed images made of blocks |
| `.7z`, `.zip` | A packed file with one `.iso` in it. It is unpacked while it is read, without a copy on the drive. Converting takes a few minutes longer |
| A folder | A folder that holds the files of the disc |

The converter identifies the disc before it writes anything, by its structure: the release its boot program names, archives that open and parse, and the files the game needs. Which discs do what:

| Disc | What happens |
| --- | --- |
| A North American disc, or a version of it the program knows (Episode I: the Undub v1.0b) | Converted, and the game plays from it |
| A Japanese disc of Episode I (`SLPS-29002`), Episode II (`SLPS-25368` / `SLPS-25369`) or Episode III (`SLPS-25640` / `SLPS-25641`) | Converted, and the game plays from it. See [Episode I](../x1/releases.md), [Episode II](../x2/releases.md) and [Episode III](../x3/releases.md) releases |
| Another version of a supported disc (such as an Undub), with the same program and the game's files | Converted with a notice that the program was not tested with it, and the game plays from it |
| A disc of another release (Episode I Reloaded, European discs, Asian discs, Japanese box/budget reissues) | Recognised and converted, but the game does not start from it: the game's code plays the programs named above, and another release's program can differ. The launcher says so in the game's section |
| A disc that misses files the game needs, or whose archives cannot be read | Refused, with a list of what is missing |

`zconv identify <disc>` tells what a disc is without converting it. The saves belong to the program: every version of one program shares them, and the saves of another release are kept apart.

On Windows the programs also need the Microsoft Visual C++ Redistributable for x64 (versions 2015 to 2022), which most computers that run games already have. When Windows reports that `VCRUNTIME140.dll`, `VCRUNTIME140_1.dll` or `MSVCP140.dll` was not found, that package is missing.

The program draws through the graphics card, with no other path (there is no OpenGL, and no drawing on the processor alone). It needs a graphics card or integrated graphics with a current driver for **Vulkan** on Linux (the Vulkan loader `libvulkan.so.1` and the driver of the card), **Direct3D 12** on Windows (Windows 10 or later) or **Metal** on macOS. The graphics library the program uses (wgpu-native) states no minimum version of these interfaces. The program asks for what it needs when it starts: compute shaders with at least 8 storage buffers per shader stage and workgroups of 64 invocations, which any card of recent years offers on those interfaces. When the machine cannot run it, the launcher (or the game, when started with `--game`) shows one message that says why (no adapter with Vulkan, Direct3D 12 or Metal, or the missing feature by name, with the adapter's name), writes the same text to the log and ends. Updating the graphics driver is the first thing to try. A software Vulkan driver such as Mesa's lavapipe works, slowly, on a machine without a card.

## Where the programs are

The two programs a player uses are `zohar`, which is the launcher and the game, and `zconv`, the converter. Beside `zohar` sit the project data pack of each game (`x1.project.zpk`, the text tables the game logic uses) and the folder `lang/` with the translations of the program's interface. `zohar` looks for both in its own folder.

In a release archive everything is in the top folder of the archive (with `.exe` names on Windows), and shared libraries are in `lib/` on Linux and macOS and beside the programs on Windows:

```text
zohar-<version>-<system>-<processor>/
    zohar, zconv          the program and the converter
    x1.project.zpk        the text tables of Episode I
    lang/                 interface translations
    lib/                  shared libraries (Linux and macOS)
    LICENSE.txt, README.txt
    licenses/             license texts of the third-party components
```

In a build tree made with a preset, the program is `build/<preset>/app/zohar` with the project data pack and `lang/` beside it, and the converter is `build/<preset>/tools/zconv`.

## The user folder

The program keeps everything that belongs to the player in one user folder: the converted game data, the saves, the settings and the logs. Its place depends on the system:

| System | User folder |
| --- | --- |
| Linux | `~/.local/share/zohar/` (or `$XDG_DATA_HOME/zohar/` when that variable is set) |
| Windows | `%APPDATA%\zohar\` |
| macOS | `~/Library/Application Support/zohar/` |

Two things change the place. An empty file named `portable.txt` beside the program makes the program's own folder the user folder, so a copy of the program on a removable drive keeps everything with it. The option `--data-dir FOLDER` names any other folder for one run, which is how tests and automated runs keep their files apart.

Inside the user folder, Episode I uses these places:

| Path | Contents |
| --- | --- |
| `data/x1/main.zpk` | The main pack: the files of your disc, converted |
| `data/x1/render.zpk` | The render pack: pictures, fonts and models of the disc decoded for drawing |
| `data/x1/discs.txt` | The disc you chose in the launcher |
| `data/x1/saves/` | Your save slots |
| `data/logs/` | The log of the last runs |
| `data/problem_reports/` | Problem reports, when you save one |
| `config/settings.toml` | Your settings |
| `config/lang/` | Interface translations of your own, if you add any |

The data of each game goes to `data/<id>/`, so a second game will sit beside Episode I without touching its files.

## Converting the disc

Conversion reads the disc once and writes two packs into `data/x1/`. The main pack holds every file of the disc's archives under its game path, unchanged except that files the disc stores packed are expanded. It is compressed, except the movies, which are stored as they are. The render pack holds what a modern graphics card needs and the disc stores in the console's own formats: the pictures of the textures, the glyphs of the fonts and the models, decoded ahead of time so the game does not decode them while it plays. The render pack is made from the main pack, never from the disc directly. [Disc conversion](../x1/conversion.md) describes what goes into each.

The conversion takes a while, and both ways of running it show progress and can be stopped.

### With the launcher

Start `zohar` without options, choose the game and press Play. The launcher asks for your disc, then offers to convert it, and then plays. [The launcher](running.md#the-launcher) describes each step, and how to check or delete the converted data later.

The conversion runs on a thread of its own, with a progress bar and a Stop button. It first checks that the disc is one of this game's, then reads it into the game's packs, verifies each pack it wrote by reading every entry back, and then builds the render pack.

A disc of the other game, a disc of no game the program knows, or a disc that misses files the game needs is refused with a sentence that says which it is, and nothing is written. A disc whose data the program was not tested with is converted with a sentence that says so, and a disc of another release with a sentence that says the game does not start from it. When the conversion ends the launcher says how it went. A stopped conversion continues where it stopped when you press Convert again. A stopped build of the render pack leaves no file, and the next build starts from its beginning. When the data read from the disc is there and only the render pack is missing or was built by another version of the program, the launcher says so and offers a button that builds the render pack alone.

A game of two discs, such as Episode II, lists its discs and whether each is converted. Choose either disc: the program recognises which one it is and converts it beside the other, in any order. The disc read second leaves the shared files and the render pack as they are and adds its own pack. The game can be played as soon as one disc is converted. Until the other one is, the launcher names it: the game plays without it until the story reaches it, and then waits at the screen that asks for that disc.

The same conversion runs without a person at the window: `zohar --launcher-open convert=DISC` converts the disc into the data of the game it belongs to, quits when it ends and gives the outcome as the exit status. `--launcher-open render=ID` builds the render pack of a game alone from the packs that are there.

### With zconv

`zconv convert` does the same work from a terminal. It takes the disc and the game's folder inside the user folder, and makes that folder when it does not exist:

```sh
# Linux
./zconv convert /path/to/your-disc.iso ~/.local/share/zohar/data/x1

# macOS
./zconv convert /path/to/your-disc.iso "$HOME/Library/Application Support/zohar/data/x1"

# Windows
zconv.exe convert C:\path\to\your-disc.iso "%APPDATA%\zohar\data\x1"
```

It finds the game and the disc, writes the disc's packs (`main.zpk` for Episode I) and prints how many files it wrote and how many it kept from an earlier run that was stopped. Then it verifies each pack it wrote by reading every entry back and builds `render.zpk` beside them when the one there is missing or was built from other data. Interrupt it and run the same command again, and it continues where it stopped. These are the launcher's steps, run by the same code.

`zconv twins <main.zpk> <folder>` rebuilds the render pack alone from a main pack, for example when the render pack is missing or damaged. `zconv verify <pack>` reads every entry of a pack again and reports a damaged one. [Data packs and tools](data-packs-and-tools.md) lists the other commands of `zconv`.

## Starting the game

When both packs are in place, the launcher says Ready, and Play starts the game in a new process of the same program. The launcher hides while the game runs and comes back when it ends. It stays open beside a game that has a disc left to convert. `zohar --game x1` skips the launcher and starts the game at once.

At the start the program mounts three packs into one file system: the main pack, the render pack beside it, and the project data pack beside the program. A missing main pack ends the start with a message that asks for the disc. A missing or damaged project data pack ends the start too: the log has an error line with the path, and a person sees the message that a file that comes with the program is missing. A missing render pack is a warning in the log, and the game then runs without its textures and the text it holds. If you see a game with missing text or blank surfaces, look at the log first ([Reporting a problem](reporting-problems.md) says where it is).

A start can also fail before the game runs: when the program cannot reserve the game's memory, cannot open a window, or finds no usable graphics device. Each failure shows a dialog in the interface language and writes a line on the error stream.

## Controls

The game sees the console's pad. A gamepad drives it by the position of its buttons: the console's cross is the gamepad's bottom face button, circle the right one, square the left and triangle the top, with L2 and R2 on the triggers. The keyboard drives the first pad with these keys by default:

| Console control | Key |
| --- | --- |
| Direction buttons | Arrow keys |
| Cross, circle, square, triangle | Z, X, C, V |
| Start, select | Enter, Backspace |
| L1, R1 | Q, E |
| L2, R2 | 1, 3 |
| L3, R3 | R, F |
| Left stick | W, A, S, D |
| Right stick | I, J, K, L |

Every binding can be changed in the launcher's settings or on the settings page in a game. A layout is a named control profile, which can be chosen for all games or for one game, and each gamepad model can have settings of its own inside it. [Running the program](running.md#input-and-remapping) explains the profiles.

When more than one gamepad is connected (such as a docked Steam Deck with an external controller), the program follows the system or Steam controller order to assign Pad 1 and Pad 2 automatically; if Pad 1's gamepad disconnects, pressing a button on another connected gamepad claims Pad 1. You can also pin a specific gamepad model to a pad in Settings.

A few keys belong to the program, not to the game. They can be changed under Program controls in the same places:

| Key | What it does |
| --- | --- |
| Escape, a gamepad's guide button, or its right shoulder button held with Start | Opens and closes the settings page over the game |
| F11 | Switches the window between windowed, borderless and exclusive full screen |
| F1 | Shows and hides the debug panels |
| Tab, or a gamepad's share button or touchpad click | Fast forward, while held ([Running the program](running.md#fast-forward-and-battle-speed)) |

The settings page and the launcher show the same settings. Every setting starts at the original's behaviour, and the settings file describes each one.

## Saves

The game saves into slots of the program, numbered 0 to 98 as the folders of the console's memory card were. They live in `data/x1/saves/` and need no memory card. Beside them the program keeps an automatic save, which every game's save and load screens list first ([Running the program](running.md#saves)).

Saves made on the console can come along. In the launcher, open Settings, Saves, Import and export saves, which lists each game once its data is ready. It imports every save of that game from a memory card image, a folder that holds save folders, a `.psu` file or a `.max` file into the slots of the same numbers. It checks each save as the game's own save screen does before it lets a save load, and asks before it replaces occupied slots. Export memory card puts all saves of the game into one card image, and choosing a save exports it alone, as a `.psu` file or into a card image. For Episode I, `zconv saves import <source> --game x1 --data-dir <user folder>` and `zconv saves export` do the same from a terminal. [Saves of Episode I](../x1/saves.md) and [of Episode II](../x2/saves.md) describe the slots and the formats.

## When something goes wrong

The program writes a log of every run into `data/logs/` of the user folder, and the debug panels (F1) have a Problems panel that lists what went wrong in the session with advice for each kind. [Reporting a problem](reporting-problems.md) explains what the program records and how to send a report.
