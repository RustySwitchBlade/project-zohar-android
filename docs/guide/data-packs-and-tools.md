# Data packs and tools

The program never reads a game disc while it plays. The repository holds no game data, and a user converts their own disc once into *data packs*: single files (`.zpk`) that hold many entries, each found by a key. A session mounts a few packs on top of each other and reads every game file through them. Next to the program the build makes a set of command line tools: the converter, inspectors for the converted data, comparison tools for pictures and sound, and scripts that run the program many times and gather what it met.

The container format of a pack and the mount stack are described in [Packs and the file system](../base/files.md), the converter of Episode I in [Disc conversion](../x1/conversion.md).

[← Back to the index](../README.md)

## The packs a session reads

A pack's entries are named by a game path in the game's own form, with backslashes as the game writes them (`data\font1.tex`), or by a *content key*, a hash of an entry's content written as 32 hexadecimal digits. Each pack records a kind in its header (`ZPK_KIND_*` in `base/include/zohar/zfs.h`). The file system looks a path up through a stack of mounts, highest first, and the first mount that holds the path answers. A file in a higher mount therefore replaces the file of the same path in every mount below it.

| Pack | Kind | Made by | Where a session finds it |
| --- | --- | --- | --- |
| `main.zpk` | main | The converter, from the user's disc (for a game of several discs, the files all its discs share, from whichever is converted first) | `<data folder>/<game id>/main.zpk`, or `--pack FILE` |
| `disc1.zpk`, `disc2.zpk` | main | The converter, from each disc of a game of several discs: what only that disc holds | Beside the main pack |
| `render.zpk` | render | The converter, from the main pack alone | Beside the main pack |
| `<game id>.project.zpk` | project | The build, from the repository | Beside the program |
| Mods | override, or a folder with a `mod.toml` | `zmod` ([Modding](../modding/README.md)), `zpack override`, or by hand | `mods/<game id>/` of the user folder, named in the setting `files.mods.<game id>`, and `--mod PATH` |
| The generated layer | override | The program, from the active mods | `<data folder>/<game id>/modcache/` |

The session (`app_run_session` in `app/session.cpp`) mounts them at these priorities, which give this stack, from the top:

```
  generated layer      priority 1100, when the mods change containers or files with twins
  mods                 priority 100 and up, the last one on top
  render.zpk           priority 0
  main.zpk             priority 0     (the two hold different paths)
  <game>.project.zpk   priority -1
```

### The main pack

The *main pack* holds every file of the game's archives on the disc under its game path, expanded from the game's own packing and otherwise with the bytes the disc holds. It is what the game reads in place of the disc. The converter first identifies the disc by its structure (its boot file names the release, and the archives must open with the files the game needs) and names its data after a catalog of known variants; a disc that is not complete is refused unless told otherwise. A conversion can be stopped and continued: the pack is written with a journal beside it, and the next run goes on after the last complete entry. After writing, the converter reads every entry back and checks its content hash. Without a main pack a session does not start.

The launcher converts a disc from its window, also while a game runs and waits for that disc, and `zconv convert` does the same from a command line, through the same steps (`app/conversion.h`, see [the game module interface](../base/game-module.md#the-converter)): they find the game and the disc, write the disc's packs, check them, and build the render pack in the same folder when the one there is missing or was built from other data.

### The render pack

Some files of the disc hold pictures, fonts and models laid out for the console's graphics hardware: texture data arranged for its video memory, palettes in its order, geometry in its vertex formats. The converter decodes them once, ahead of time, and the result of decoding one file is called its *twin*: a copy of a game file in a form a modern graphics card can use directly, kept beside the original so that the main pack stays exactly as the disc had it. The *render pack* holds the twins, each under its content key, and entries `twin:<game path>` that map a game file to the key of its twin. Two files with the same content share one twin.

The render pack is built from the main pack alone, so a change of a twin format needs a rebuild of the render pack and no disc. A session without a render pack still starts, with the warning that text and textures will be missing. The twin formats of Episode I are described in [Disc conversion](../x1/conversion.md).

### The project data pack

The *project data pack* holds data that the repository itself provides for a game. For Episode I it is `x1.project.zpk` with the game's text tables (`games/x1/text/*.txt`, one table per unit of the game). A custom command in `tools/CMakeLists.txt` writes it beside the program with `zpack` whenever a table changes, and the program target depends on it. Each table is stored under its path relative to `games/x1`, so `games/x1/text/main.en.txt` becomes the key `text\main.en.txt`. It is mounted below the game's packs so that a mod can replace a table like any other file, entry by entry. How the text reaches the game is described in [Text](../x1/text.md).

### Mods

A *mod* is a folder or a pack that changes the game's files: a translation, a fixed texture, a changed scene. Its top holds a manifest `mod.toml` with its `id`, `name`, `version`, `game`, and optionally `author` and `description`, and one folder per kind of file, with the game path inside it: `textures/<path>/NN.png` for picture NN of a file's twin, `models/`, `sounds/` and `movies/` for the other editable forms, `text/` for text, and `files/<path>` for whole files and for `<container>#<n>`, member n of a file the game reads as a list of members (Episode I's scene archives `data\scene\*.a`, battle stage files, card set chains, the shooting game's backgrounds and the effect files; Episode II's title, synopsis, intermission and credit archives and its effect files). [The layout of a mod](../base/mods.md#the-layout-of-a-mod) lists every kind. The mods of a game are the folders and packs in `mods/<game id>/` of the user folder; the setting `files.mods.<game id>` names the active ones by id, separated by `,`, the first lowest, and `--mod PATH` adds one for a single run above them. A mod that cannot be mounted is left out with an error in the log, and the game runs without it.

The program builds a *generated layer* from the active mods: the containers recomposed from every mod's members and the twins of the files the mods change, and of those whose twins depend on them. It is built once for each set of mods, by the launcher before a game starts or by a session started from the command line, and kept in `<data folder>/<game id>/modcache/`, which keeps the last four. For a mod of one texture set and one model member it takes about half a second. Two mods that replace the same file, the same member or the same picture are listed as conflicts in the log, and the higher one wins. The main pack is never rebuilt or touched by a mod. [Mods](../base/mods.md) describes the whole, [Modding](../modding/README.md) the making of a mod with `zmod`, and building a translation as a mod is described in [Translations](../x1/translations.md).

## The tools

The tools under `tools/` are of three sorts: compiled programs built with the program, Python scripts that drive the program, and a shell script that builds a dependency. Several of them belong to Episode I. Each game brings its own converter and its own inspectors.

| Tool | What it is for | Game |
| --- | --- | --- |
| `zconv` | Converting a disc into packs, inspecting discs, packs, textures and fonts, memory card saves | Episode I |
| `zmod` | Extracting the game's files with their editable forms and the game's text as tables, making mods from edited files, checking, packing and listing mods | any |
| `zpack` | Writing a project data pack, or a mod pack from a mod folder | any |
| `zscript` | Reading and patching the script volumes of a converted pack | Episode I |
| `zmodel` | Inspecting model files and building their twins | Episode I |
| `zview` | Drawing one model of the converted packs to a picture, without a window | Episode I data |
| `zimgcmp` | Comparing a picture with a reference by the picture metric | any |
| `zaudcmp` | Comparing a sound recording with a reference by the audio metric | any |
| `zvbench` | Measuring the cost of the scene renderer's vertex arithmetic on the processor and the graphics card | any |
| `zspike` | A synthetic stress scene for the graphics device layer | any |
| `tools/suite/` | The reference capture suite | Episode I |
| `tools/sweep/` | Runs over every scene, battle or stage, with their reports | Episode I |
| `tools/translation/` | Checking the sizes of translated texts | Episode I |
| `tools/port/` | Maintenance scripts over the game code | Episode I |
| `tools/build/` | Building the movie decoding library | any |
| `tools/ci/` | The repository checks, described in [Automated checks](checks.md) | any |

The compiled tools are built by the same build as the program (see [Building](building.md)). Every compiled tool except the two comparison tools links the base. `zconv` also links the converter libraries of both games (`zohar_x1_convert`, `zohar_x2_convert`) and the program's conversion steps (`zohar_app_convert`), `zmod` the converter libraries of both games for their modding hooks, and `zmodel` and `zscript` the converter library of Episode I.

### zconv

`tools/zconv/main.cpp`, with `saves.cpp` and `glyphs.cpp`, is the command line converter of both games and the inspection tool for discs and packs. `<disc>` is an ISO, CHD, CSO or ZSO image, or a folder holding the disc's files.

| Command | What it does |
| --- | --- |
| `info <disc>` | Kind of source, volume id, boot file, size, layers and the boot file's hash |
| `ls <disc> [directory]` | A directory of the disc's file system |
| `list <disc> [--totals]` | The files of the game's archive groups with their sizes |
| `identify <disc>` | Which game, release, program and variant the disc is, whether the game's code plays that program, whether the disc is complete (and what it misses), and for data the catalog does not name, how they differ from its variants. Status 1 when the disc is not complete or of no game |
| `convert <disc> <folder> [--skip-checks] [--level N]` | Finds the game and the disc, writes and verifies the disc's packs, then builds the render pack in the same folder when the one there is missing or was built from other data. A disc that is not complete is refused; `--skip-checks` converts it as far as its archives can be read, for experts. `--level N` (1 to 22) sets the zstd level of the packs in place of the converter's own (3): a higher level makes smaller packs that read as fast, and converts more slowly. Untested data and data of another release are converted with a notice |
| `verify <pack>` | Reads every entry of a pack back and checks it |
| `twins <main.zpk> <folder> [--game x1\|x2] [--verbose] [--threads n]` | Rebuilds the render pack from a main pack and prints what it holds |
| `hash <disc> <file>` | The content hash of one file of the disc |
| `xtxinfo`, `texture`, `fonttwin`, `fontpng`, `texturetwin`, `texturepng`, `modeltex` | Inspect texture sets, fonts and model materials, and write them as pictures |
| `glyphcells <main.zpk> <font path> escape <xx>\|cell <n> [count]` | Prints cells of a font in the form of a glyph patch |
| `saves list <source>`, `saves check <card image>` | The save folders of a memory card image, a folder card, a `.psu` or a `.max` file, and a walk of a card image's structure |
| `saves slots`, `saves import`, `saves export` | The program's save slots, and copying saves between them and memory card files (`--game x1 --data-dir <dir>`) |

The commands that read twins take a render pack, or a main pack with its `render.zpk` beside it. A key is a game path, a model path with `#set` for a texture set inside a model, or 32 hexadecimal digits. `glyphcells` prints the start of a glyph patch for a translation, which a mod holds below `text/glyphs/` ([Translations](../x1/translations.md)) and the save commands are described in [Saves](../x1/saves.md).

### zpack

`tools/zpack/main.cpp` writes a pack from files on disk. It writes to a temporary name and renames at the end, so a failed run leaves no half pack under the final name.

| Form | What it writes |
| --- | --- |
| `zpack <out.zpk> <root folder> <file>...` | A project data pack: each file under its path relative to the root, with `\` between the parts |
| `zpack override <out.zpk> <mod folder>` | A mod pack of every file of the folder's layout, `mod.toml` included, each under the key it stands for (`textures/data/x.xtx/03.png` becomes `data\x.xtx.edit\03.png`, `files/twin/data/font1.tex` becomes `twin:data\font1.tex`). A file outside the layout is named and left out |

The build uses the first form for the project data pack. The second form turns a mod folder into one file, which the program mounts the same way; it is the code of `zmod pack` (`zmod_pack_folder`, `base/include/zohar/zmod.h`).

### zmod

`tools/zmod/` is the modding tool of both games. It knows no game: the library `zohar_zmod_tool` (`zmod_tool.cpp`) works on any list of game descriptors, and `zmod_games.cpp` gives it the project's two, with their discs and their modding hooks (`ZGameModding`, [the game module interface](../base/game-module.md#the-modding-hooks)). Everything a game does differently comes through those hooks: which files are containers and how they split and join, the editable forms other than pictures, the text tables and the glyph patches of fonts. The pictures of the twins it finds through the render pack's path entries `twin:<path>`, and for the files and members without one through the content key of their bytes, as the games do ([Image replacement](../base/texture-replacement.md)).

| Command | What it does |
| --- | --- |
| `extract <folder> [pattern...]` | Writes what can be edited of the game's files, one folder per kind with the game path inside: the pictures of the twins in `textures/` (`NN.png` with `index.txt`) the forms of the game's `export_forms` in `models/`, `sounds/` and `movies/`, and the game's text as tables in `text/` (`text_export`, [text tables](../base/text-forms.md)); a table already there keeps the rows edited in it. `--raw` adds the files as the game reads them and each member of a container as `<container>#<n>`, in `files/`. Files already there with the same bytes are kept. `--with-mods`, `--verify` |
| `diff <edited folder> <mod folder>` | Copies the files of an edited tree that differ from the game's into a mod folder at the same places: single pictures (compared by their pixels), forms, whole files, members, and of a text table only the rows whose text is not their original. Writes `mod.toml` when the folder has none |
| `check <mod>` | Validates a mod folder or pack: the manifest, what each file is, members and pictures that exist, pictures the program takes, forms the game's `import_forms` takes, rows of text tables and glyph patches the game takes. Prints the conflicts with the active mods. Status 1 for errors |
| `new <id> [folder]` | A mod folder with its `mod.toml`, in the game's mods folder by default |
| `pack <mod folder> [out.zpk]` | The mod as one pack, `mod.toml` included |
| `list` | The mods of the game's mods folder and the active order |
| `info <game path>` | What a path is: a file or a member, its packs, the members of a container, the folders of the pictures of its twins and its forms with their places in a mod folder, the mods that change it |

Every command takes `--game`, `--data-dir` (the root of the user folders, as the program's), `--pack` (the main pack, with the disc packs and `render.zpk` beside it), `--project-pack` (the program's data pack of the game, found beside `zmod` or beside the program of its build) and `--mod`. Writing the text tables of a whole game takes about 1.3 s for Episode I (12,268 rows in 491 tables) and 0.2 s for Episode II (10,183 rows in 448 tables). Extracting everything of the 9,188 files of Episode I takes 118 s and writes 11 GiB: 76,062 pictures in 3,114 folders (480 MiB), 7,724 model files (905 MiB), 14,089 sound files (2.6 GiB) and 242 movies (7 GiB). For the 9,030 files of Episode II it takes 93 s and writes 9.4 GiB: 59,060 pictures in 2,205 folders (397 MiB), 7,204 model files (804 MiB), 5,292 sound files (2.4 GiB) and 139 movies (5.9 GiB). A run with `--verify` over a complete folder takes 96 s and 73 s. These are the times on the project's machine, with at most 1.8 GB of memory. [Modding](../modding/README.md) describes the use step by step.

#### How zmod is checked

`tests/test_zmod_tool.cpp` runs every command on a small game the test makes, with hooks of its own: an extraction into the kind folders with nothing else, one with `--raw` and a second run that keeps the files, `--verify`, a path pattern, a diff of an edited member, an enlarged picture and a changed form, with a picture saved again with the same pixels and a stray file left out, a diff after an edit is undone, the checks of a sound mod and of mods with a missing picture, a member past the last, an unknown file, a file outside the kind folders, a picture of a wrong size and a refused form, the pack, the mod mounted with its generated layer, an extraction with the active mods, a conflict, the text table of the extraction, an edit kept by a second extraction, the diff of one row, the checks of refused rows and of a table without the header, the rows of two mods merged in one layer with their conflict, a glyph patch, the data table of the extraction kept by a second extraction, the diff of one changed row, the checks of refused cells and of a table without `id`, and the cells of two mods merged in one layer with their conflict. `tests/test_x1_table_forms.cpp` exports and imports every data table of Episode I on the user's pack ([Data tables of Episode I](../x1/data-tables.md#how-it-is-checked)). `tests/test_zmod_data.cpp` does the same on the user's packs of both games: it extracts a container and a file with pictures, edits one member and one picture, makes the mod with `diff`, checks it, mounts it with its layer and reads the edited member inside the recomposed container and the edited picture by its path. It is skipped without the user's data ([Automated checks](checks.md)). `tests/test_text_forms.cpp` exports and imports every text of the user's packs of both games ([Text tables](../base/text-forms.md#how-it-is-checked)). The translation sample is packed by `zmod pack` and checked by `test_x1_translation`.

### zscript

`tools/zscript/main.cpp` reads the script volumes of Episode I (`.evt` files of a converted pack, containers of class files of a bytecode format that the game's script machine runs) offline. It decodes the bytecode with the base's decoder (`base/include/zohar/zbc.h`) and shares no code with the game's script machine, on purpose: a test compares a digest that `info` prints with the same digest computed by the machine, so two independent readers must agree.

| Command | What it prints or does |
| --- | --- |
| `list <main.zpk> [text]` | The keys of the pack, or those that contain the text |
| `info <main.zpk> <key>` | The classes, methods and constant strings of a volume |
| `disasm <main.zpk> <key> [class [method]]` | A listing of the bytecode |
| `jumps <main.zpk> [start volume]` | The jump calls of each volume and the chain from the opening script |
| `strings <source> <key> [class]` | The string literals of a volume, numbered, with the hash of each |
| `replace <source> <key> <class> <number> <text> <out.evt> [--expect <hash>]` | A copy of the volume with one literal replaced |
| `relayout <main.zpk>` | Checks that every volume rewrites byte for byte |

`zscript` is an inspection tool for developers; a mod changes the texts of the scripts through text tables ([text tables](../base/text-forms.md)). `strings` and `replace` read and write volumes with the converter library's `games/x1/convert/x1_script_volume.cpp`, which the text hooks of mods use too. The script machine is described in [The script machine](../x1/script-machine.md) and the decoder in [Script bytecode and script inspection](../base/bytecode.md).

### zmodel and zview

`tools/zmodel/main.cpp` looks at the model files of a converted pack of Episode I and builds their twins with the converter's code.

| Command | What it does |
| --- | --- |
| `find <main.zpk> <suffix>` | The entries whose key ends in the suffix |
| `info <main.zpk> <key>` | Header, blocks, batches, vertex counts and materials of a model |
| `twin <main.zpk> <key> <out-file>` | Writes the model's twin |
| `obj <main.zpk> <key> <out.obj>` | Writes the rest pose as a Wavefront OBJ file |
| `census <main.zpk>` | Parses every model of the pack and prints totals |

`tools/zview/main.cpp` draws one model from the two converted packs into a PNG file without a window, through the base's scene renderer, so a model can be checked apart from the game:

```
zview <main.zpk> <render.zpk> <model game path> <out.png> [options]
```

Its options place an orbit camera around the model (`--yaw`, `--pitch`, `--distance`, `--fov`, `--target`), choose the texture set (`--set`) or one block (`--block`), add further models to the scene (`--with`, for example a character's face, which is a model of its own), bend one joint of the skin (`--pose bend` with `--joint`, `--angle`, `--axis`, `--root`), add up to three point lights (`--point x,y,z,r,g,b`), and override the lighting family, the drawn faces and the highlight variants (`--family`, `--sides`, `--no-highlight`, `--shape`). The camera follows the game's projection conventions, with a 24-bit depth and the near plane at the largest depth value.

### zimgcmp

`tools/zimgcmp/main.cpp` compares a picture with a reference picture of the same size (PNG or BMP) by the *picture metric* (`tools/zimgcmp/compare.cpp`). A pixel differs when any channel differs by more than a threshold, and the comparison passes when the share of differing pixels, the size of the largest connected group of them and the mean channel error are all within their limits.

| Option | Default | Meaning |
| --- | --- | --- |
| `--channel <n>` | 8 | The channel difference that makes a pixel differ |
| `--share <percent>` | 0.5 | Allowed share of differing pixels |
| `--cluster <n>` | 64 | Allowed size of the largest group of differing pixels |
| `--mean <x>` | 1.0 | Allowed mean channel error |
| `--mask <file>` | none | Leaves out the pixels that are black in this picture |
| `--offset <dx,dy>` | 0,0 | Compares the picture's pixel (x+dx, y+dy) with the reference's (x, y) |
| `--diff <file.png>` | none | Writes a picture that marks the differing pixels |
| `--side <file.png>` | none | Writes the reference, the picture and the difference side by side |
| `--json` | off | Prints the result as one JSON object |

The exit status is 0 for a pass, 1 for a fail and 2 for bad input.

### zaudcmp

`tools/zaudcmp/main.cpp` compares a reference sound recording with the program's recording of the same test item (WAV files, for example written by a step run with `--audio-out`) by the *audio metric* of `tools/zaudcmp/audcmp.h`. It first aligns the two recordings by the correlation of their level envelopes, then compares three measures: the level envelope in 10 ms windows, the long-term spectrum in third-octave bands, and the timing of note onsets. Stereo recordings are compared channel by channel. Options set the item's name in the report, the parts of each recording to compare (`--skip`, `--length`, `--port-skip`, `--port-length`), the alignment search window and the tolerances, and write the result as JSON or append it to a text report. `zaudcmp stats <file.wav>` prints the length, peak and RMS level, clipped samples and the span above -50 dB of one recording. The exit status is 0 for a pass, 1 for a fail and 2 for bad input. The report holds numbers only, never sound.

### zvbench and zspike

`tools/zvbench/main.cpp` measures what the scene renderer's vertex stage costs. It computes the vertex arithmetic of the most common vertex program family three times on synthetic vertices shaped like a field scene: with the processor's float operations, in a compute pass on the graphics card with the integer float library, and in a compute pass with the card's own float operations. It checks that the integer pass gives the processor's results bit for bit, counts the differences of the native pass, and reports times as median and spread. Options choose the graphics path (`--backend default|vulkan`), the repetitions and the vertex counts. It is run by hand.

`tools/zspike/main.cpp` draws a synthetic 512 x 448 scene through the graphics device layer and prints the device, the pipeline creation time and the frame times. The scene covers what Episode I's frames use: screen-space triangle lists at the game's counts with a vertex upload per frame, every blend equation the game uses, the mask cases, a capture of the picture in the middle of a frame and expanded palette textures. Its options are `--backend default|vulkan`, `--frames`, `--triangles`, `--out picture.png` and `--no-sync`. It exits with 77 when the chosen graphics path is absent.

### The capture suite

`tools/suite/` holds the *reference capture suite* of Episode I. It runs the program over fixed capture points (each a recording or start arguments and a frame) and compares the program's pictures with pictures of the original taken by the user (references, with the picture metric) and with pictures the program drew before (the regression baseline, compared exactly). Everything that holds game imagery stays outside the repository, by default under `out/x1/suite/`.

| Script | What it does |
| --- | --- |
| `x1_suite.py` | Runs the sets, compares and writes results, a summary and side-by-side pictures of the failures. `--sets`, `--points`, `--categories` choose what runs, `--write-baseline` stores the program's pictures as the baseline, `--list` runs nothing |
| `x1_suite_points.py` | Writes the capture point list of the whole game as sets, without pictures |
| `x1_suite_locate.py` | Places pictures taken without frame numbers (real-time screenshots) on the frames of a program run |

Points with the same start share one run of the program: hidden, in the step mode, one process at a time. A point without a reference is reported as "no reference", never as a pass. `tools/suite/README.md` describes the folder layout, the alignment and the categories of points.

### The sweeps

`tools/sweep/` holds scripts that run the program once per scene, battle or battle stage of Episode I, each run in a process of its own, and keep one result per run built from its report, its exit status and its log.

| Script | What it does |
| --- | --- |
| `x1_sweep.py` | The scene sweep: every scene resource script, with the pads at rest, or played until its event ends (`--deep`) |
| `x1_battle_sweep.py` | The battle sweep: every battle definition with a scripted input policy |
| `x1_battle_sound_check.py` | The battle sweep with the sound loading lines of each battle kept and summarised |
| `x1_stage_sweep.py` | One battle per battle stage, with captures of the entry camera and a contact sheet per stage |
| `x1_effect_sheets.py` | Contact sheets of an effect probe run, one per effect |
| `float_sweep.py` | Runs of any game with the float trap, with every float operation that differs from the console's and its place ([the float checks](checks.md#the-float-checks)) |

What each run of a sweep looks like and how its outcome is decided is described in [Automated runs of Episode I](../x1/automated-runs.md).

### Translation scripts

`tools/translation/text_cells.py` lists the entries of each game's text tables that the game copies into fixed-size character arrays (`--game x1` or `x2`), checks that a table's entries fit them, and writes `games/<game>/convert/<game>_text_cells.inc`, the sizes the text hooks of mods check; a check of every build compares that file with the game sources. `tools/translation/make_jis_table.py` writes `engine/convert/zgc_jis_table.inc`, the characters of JIS X 0208 by their EUC-JP codes, which the text tables use to show the games' text as UTF-8. A translation is a mod of text tables and glyph patches ([Modding: text](../modding/text.md#translations), [Translations](../x1/translations.md)).

### Game code scripts

`tools/port/` holds Python scripts that work over the game code of one game as a whole. Those that take `--game` work on Episode I, II or III.

| Script | What it does |
| --- | --- |
| `text_pass.py` | Moves the visible text of the game code into the text tables (`apply`), lists every string literal with its class (`list`), and reports whether every literal is decided (`report`, run by ctest) |
| `x1_text_rules.txt`, `x2_text_rules.txt`, `x3_text_rules.txt` | The rules and per-string decisions of the text pass, one file per game |
| `x1_debug_text_gen.py` | Writes, checks or reports the table of English labels of the original's developer tools (`write`, `check`, `report`), used by the setting `game.x1.debug.english` |
| `x1_debug_text_overrides.txt` | English labels that the generator cannot take from the source comments |
| `float_pass.py` | Finds the float operations of a game's code whose result can differ from the console's (`report`, run by ctest) and rewrites them (`rewrite`) |
| `x1_float_rules.txt`, `x2_float_rules.txt`, `x3_float_rules.txt` | The operations that cannot meet those cases, each with its reason |
| `libc_pass.py`, `pointer_pass.py`, `static_pass.py` | Mechanical rewrites of the game code for a 64-bit host: C library declarations, address arithmetic in 32-bit integers, conflicting static declarations |
| `proto_check.py`, `data_check.py` | Read the text of a game's code and list the functions that two files declare with different parameters and the globals that two files see with different layouts. Both differences compile and link, and break at run time |
| `call_check.py` | Compares every function of a game with the same function in the folder its files were copied from, and lists the calls the function no longer makes although their target still exists. A call lost when a file was rewritten shows up here |

The text pass is described in [Text](../x1/text.md) and its report in [Automated checks](checks.md#the-text-pass-report). The float pass is described in [Automated checks](checks.md#the-float-checks).

### Building the movie decoding library

`tools/build/build_ffmpeg.sh [jobs]` builds the movie decoding library (FFmpeg, with dav1d for AV1) as shared libraries with the small set of components the project uses, nothing under the GPL, nothing non-free and no network component. The result goes to a cache folder that `cmake/FFmpeg.cmake` picks up. It needs a POSIX shell, so on Windows it runs in an MSYS2 shell. [Building](building.md) says when it is needed.
