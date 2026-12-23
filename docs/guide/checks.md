# Automated checks

Project Zohar is checked in three ways. Test programs registered with CTest check the base modules, the program's own code, the converter and the game code, many of them on the user's converted data. Python scripts enforce the rules of the repository: which code may include which headers, that no disc data and no protected names are in the sources or the built programs, that the defects the code reports match their register. And runs of the program check the game as a whole, by replaying recorded input and comparing what comes out.

The repository holds no game data, so a test that needs a game's files reads them from the user's own conversion and skips when there is none. The same test suite therefore runs on a public build machine (where those tests skip) and on a developer's machine with a converted disc (where they run). How to build the program and the presets is in [Building](building.md).

[← Back to the index](../README.md)

## Running the tests

The tests are registered in `tests/CMakeLists.txt` and run with CTest from a configured build:

```
ctest --preset dev                 every test of the dev build
ctest --preset dev -LE gpu         without the tests that need a graphics device
ctest --preset dev -R x1_battle    the tests whose names contain x1_battle
ctest --preset dev -N              list the registered tests without running them
```

The test presets `dev`, `asan` and `gcc` print the output of a failing test. Most test programs are registered with the helper `zohar_test(name sources...)`, which builds one executable, links the base, and passes the test's build folder as its first argument. The test sources use a small header of their own, `tests/ztest.h`, with check macros that count failures and print the file and line of each.

A test that cannot run on the machine exits with status 77, and the property `SKIP_RETURN_CODE 77` makes CTest report it as skipped rather than failed. Tests that are CMake scripts print a line with "skipped" instead, which their `SKIP_REGULAR_EXPRESSION` turns into a skip. Two causes lead to a skip: the user's converted data is absent, or a graphics path, an audio device or the movie decoding library that the test needs is absent.

### How the tests are grouped

The test names say what they cover. There are no CTest labels beside `gpu`, so a group is chosen by name with `-R`.

| Names | What they cover | Need game data |
| --- | --- | --- |
| `test_z*` (for example `test_zfs`, `test_zi`, `test_zdbg_world`, `test_zreport`) | One base module each: memory, threads, files, settings, input, audio, rendering, debug tools, the run report | no, except the movie tests |
| `test_zr_*` (most as `test_zr_*_<path>`) | The device layer, the render services, the scene renderer, the extra outputs, the world effects, the render views, internal resolution and the render thread. Those with a path in their name run once per graphics path | no |
| `test_settings`, `test_settings_rows`, `test_display_options`, `test_input_options`, `test_audio_options`, `test_speed_control`, `test_autosave`, `test_mods_manager` | The program's own code in `app/`, built from its sources. `test_input_options` and `test_speed_control` also build `program_controls.cpp` | no |
| `test_sound_forms` | The sound of both games as WAV files: the codecs, every sound file and member of the user's packs exported and imported back byte for byte, edits, refusals and their mods' layer ([Sound as WAV files](../base/sound-forms.md#how-it-is-checked)) | yes, after the codec checks |
| `test_text_forms` | The text of both games as text tables: the readable form of the games' bytes, and on the user's packs every row imported back unedited without a change, edited rows read back and refused rows ([Text tables](../base/text-forms.md#how-it-is-checked)) | yes, after the checks without data |
| `test_x1_table_forms` | Episode I's data tables on the user's pack: every cell imported back unedited without a change, every record file built again from zeros, edited cells read back and refused cells ([Data tables of Episode I](../x1/data-tables.md#how-it-is-checked)) | yes |
| `test_x2_table_forms` | Episode II's data tables on the user's packs: every cell imported back unedited without a change, a cell of each data file changed and back to the same bytes, edited cells read back and refused cells; fields that share bytes by masks without data ([Data tables of Episode II](../x2/tables.md#how-it-is-checked)) | yes |
| `x1_table_names_check` | The keys of the names of Episode I's data tables follow the game's name tables (`tools/translation/table_names.py`) | no |
| `x1_text_cells_check`, `x2_text_cells_check` | The sizes of the text cells the text tables check are those of the game sources (`tools/translation/text_cells.py`) | no |
| `x1_translation_sample_pack`, `test_x1_translation` | The translation sample packed, and mounted with its generated layer over the user's data ([Translations](../x1/translations.md#how-it-is-checked)) | the second |
| `test_zmod_tool`, `test_zmod_data` | The modding tool `zmod`: every command on a game the test makes, and extract, edit, diff, check and mount on the user's packs of both games ([How zmod is checked](data-packs-and-tools.md#how-zmod-is-checked)) | the second |
| `test_model_forms` | The models of both games as glTF: every model exported and imported back to its twin, built again block by block, and an edited model in a mod's layer ([Models as glTF](../base/model-forms.md#how-it-is-checked)) | yes |
| `app_smoke_pack`, `app_smoke` | A whole session of the program on a small pack the test writes | no |
| `language_es_complete` | The Spanish interface file against every interface string of the program | no |
| `test_imgcmp`, `test_audcmp`, `suite_runner` | The picture and audio metrics and the capture suite's runner | no |
| `test_layout` | The public headers compile as C17 and fixed layouts hold | no |
| `test_x1_*` on the converter (`test_x1_archive`, `test_x1_convert`, the twin tests) | Episode I's converter on synthetic input | no |
| `test_game_convert`, `launcher_convert` | Both games' converters through the program's conversion steps on synthetic discs: identification by structure (a known variant, an untested variant, another program of the game, a disc of another game, broken discs), stops and continued runs, a disc of another program over the data of the first, and the discs the launcher refuses | no |
| `test_disc_variants` | The user's own discs, given as `VARIANT=PATH` items in the CMake cache variable `ZOHAR_TEST_DISCS`: each must be complete, of the program the code follows, and named by the catalog as that variant. Skipped without | yes |
| `test_x1_*` on the game code | Episode I's subsystems: files, scripts, field, drawing, effects, sound, movies, menus, saves, battle, minigames, debug tools | mostly yes |
| `x1_pick`, `x1_world_battle_layers`, `test_zscript_disasm` | Runs of the program or a tool on the user's data, checked by their output | yes |
| `check_includes`, `check_defect_register`, `legal_scan_*`, `text_pass_report`, `package_archive` | The repository rules, below | no |

Some of the base tests cover the features of the player's options. `test_zi` and `test_zi_bindings` cover the input module, including the modes, combinations, capture, stick tuning and pad families of a binding. `test_za_groups` checks the volume groups of the mix, `test_za_dev_output` the choice of the output device (against the devices of the machine, on the null driver where there are none) and `test_zsv` the slot store with its sections and the picture of a save. `test_input_options` covers the control profiles, the move of the older settings keys, the program controls and the conflict questions. `test_speed_control` drives the speed layers through the program controls, and `test_autosave` the timer of the automatic save: pause, deferral, the one second of settling, off, asked and retry.

Tests that need a graphics device carry the label `gpu`, so `ctest -LE gpu` leaves them out. That is what the sanitizer and GCC jobs of the continuous integration do.

### What a build has

The game code is compiled with Clang only. A build with another compiler (the `gcc` preset) builds the base, the converter and the tools, and has no program `zohar` and no game code tests: CMake registers those only when the game libraries exist. The rule scripts are registered only when CMake finds Python 3, and `package_archive` and `legal_scan_archive` only when the build defines the release archive target.

### Graphics path tests

The device layer, the render services and the scene renderer are tested once per graphics path of the machine. Each registration passes its path as an argument (`default`, `vulkan`) and skips with 77 when the machine lacks it. The device always comes from Vulkan, Direct3D 12 or Metal, so a machine with no adapter of those skips them all. On Windows the tests' devices come from Vulkan, since the build puts `dxcompiler.dll` beside `zohar` only; `test_zr_gpu` also takes `dx12` as its path, for a run by hand with that library copied beside it.

`test_zr_antialias` checks the area filter at the factors 1.5, 2 and 3 against means weighted by coverage, the meaning of the levels and the supersampled sizes, SMAA on a synthetic stair edge (alpha and far pixels unchanged) and the history of TAA (an exact half mix on the next frame, an exact restart after a gap). The tests of the device layer and of the scene renderer also check the level of a mipmapped texture against the formula, a draw at the card's level with and without anisotropy, and the choices of the settings; `test_x2_texture_levels` checks the formula on the processor and the converter's round trip of the levels.

`test_zr_reflect` checks the mirrored ray and the view's projection; on a card it traces a polished floor in front of a red wall and checks that the floor mirrors the wall and the wall keeps its bytes; it checks that only a frame that asks for the reflections draws the reflect output; and it checks that `zr_reflect::prepare` builds the programs once, that the passes recorded after it build none and that the copy of the last pass that reads the shadow map is built only when asked for. It also checks that a context which builds them ahead (Direct3D 12, `ZOHAR_GPU_WARM=1`, or `ZOHAR_REFLECT_WARM=1`, with `ZOHAR_REFLECT_WARM` overriding `ZOHAR_GPU_WARM`) does so in the first frame that asks for the reflections, with that copy only while the shadows are dynamic, so that the first frame with a reflective surface builds no image program, and that a later change of the occlusion or of the shadows builds only what is missing for it. Any other context builds nothing before a surface reflects, and builds the programs in that frame. Its default device on Windows is a Vulkan one, so the Direct3D 12 rule itself is checked only by a copy of the test beside `dxcompiler.dll`. `test_zr_contact` checks the table of receivers and the trace on a synthetic depth. `test_zr_bounce` checks the sizes of the bounce light's levels and the share of its history, and on a card that a lit surface facing a red wall takes the wall's red, one turned away takes much less and one beyond the reach nothing.

A machine without a graphics card can run them on a software Vulkan device, Mesa's lavapipe (the package `mesa-vulkan-drivers` on Debian and Ubuntu; `vulkaninfo --summary` lists it as `llvmpipe`). Pointing the Vulkan loader at its driver file hides every other adapter, also on a machine with a card: `VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json ctest --test-dir build/dev -L gpu` (`VK_ICD_FILENAMES` is the older name of the same variable; the file is `lvp_icd.json` in the newer Mesa packages). That is how the Linux job of the continuous integration runs the graphics tests. A software rasteriser turns a colour into a whole level by cutting, not by rounding to the nearest level, and runs the card's integer stages with differences of its own, so the tests that compare exact pixels or the card's vertices with the processor's (`test_zr_scene_default`, `_fast` and `_compare`, and `test_x1_battle_menu` where there is data) fail on it by one level or more. The continuous integration leaves the scene tests out; they need a card.

## Tests that need the user's data

Many tests of the game code read the user's converted packs, because what they check (the game's scripts, models, battles, menus) only exists in the game's data. They find the data through the CMake cache variable `ZOHAR_X1_DATA_DIR`, the folder that holds `main.zpk` and `render.zpk`, which is `out/x1` below the source tree by default. The build passes it to every test as a compile definition, and `tests/x1_test_data.h` turns it into the paths `X1_TEST_MAIN_PACK` and `X1_TEST_RENDER_PACK`. A test exits with 77 when its pack is absent. To run them on another conversion:

```
cmake --preset dev -DZOHAR_X1_DATA_DIR=/path/to/converted/x1
ctest --preset dev -R x1_
```

A few registrations do not follow the variable yet: the translation sample build, `test_x1_optional_fixes` and `test_zscript_disasm` name `out/x1/main.zpk` below the source tree directly. The movie tests (`test_zv_pss`, `test_x1_movie`, `test_x1_monitor`) take the environment variable `ZOHAR_TEST_PACK` first.

The variable is named for Episode I, and each game module has a variable of its own for its data.

Some of these tests run the program itself. `x1_pick` and `x1_world_battle_layers` are CMake scripts that start `zohar` in hidden step runs at known places of the game, use debug actions, and check the lines the runs write to the log. Because step runs are the same every time, a first run can learn where a character stands and a second run can pick it at the same frame.

## The include rules

`tools/ci/check_includes.py [root]` scans the include lines of `base`, `games`, `app` and `tools` and enforces four rules that keep the layers apart:

1. Game code includes only the base's public headers (`zohar/`), its own headers and the standard C headers. The converter part of a game (`games/<game>/convert`) is tool code and may also include C++ standard headers and the hashing and compression libraries.
2. The base never includes a header of a game module.
3. One game module never includes a header of another.
4. The headers of the graphics library are included only under `base/render/gpu/`.

The rules are what lets the base serve three games: a base that included Episode I's headers could not be reused, and a game that included another's would tie two modules together. The exit status is 1 when any rule is broken.

## The legal scans

`tools/ci/legal_scan.py` checks that nothing the project must not distribute ends up in the repository or in a release. The words it looks for are stored shifted by one letter, so that the script neither trips its own scan nor holds the names in clear. It has three forms.

| Form | What it reads | It fails on |
| --- | --- | --- |
| `legal_scan.py source [root]` | The files Git tracks | Files whose first bytes are those of disc data (packed game files, console executables, program streams, console pictures, motion packs, compressed disc images), files with the size or extension of disc or save data, assembly source files, headers and call prefixes of the console's development kit, absolute paths of the machine that runs the scan |
| `legal_scan.py binary [--text <folder>]... <file>...` | Built programs | The names of the title, the publisher and the developer, a character name and the console's names, in plain bytes and as 16-bit characters, imports of network functions and libraries (the achievements module may need any, and `zohar.exe` WinHTTP for the update check), and with `--text` any string of the game text tables that a program holds as a string of its own (the text belongs in the project data pack) |
| `legal_scan.py archive [--repo <root>] [--text <folder>]... [--forbid-path <folder>]... [--list] [--expect-movies] <archive>` | A release archive or its unpacked folder | Every check of the release checklist that a program can make: only release files, no disc data and nothing converted from a disc, no denied name, no network import beyond those two, the license text of every third-party component, shared libraries that belong to listed components and are found from the unpacked folder, no folder of the build machine, and with `--expect-movies` the movie decoding libraries present and needed |

CTest runs the source scan as `legal_scan_source`, the binary scan as `legal_scan_binary` on `zohar`, `zconv` and `zimgcmp` with `--text games/x1/text --text games/x2/text`, and the archive check as `legal_scan_archive` after `package_archive` has built the release archive of the build. The source scan also prints the number of inline assembly statements without failing on it.

## The defect register check

A game module keeps a register of the defects and limits of the original game that the port meets (`games/x1/ORIGINAL_DEFECTS.txt` for Episode I), each under an id and with a line that says whether the code reports it at run time. The code reports a defect or a limit through a macro that names the id. `tools/ci/check_defect_register.py ROOT [GAME]` (GAME is `x1` by default) checks that the two agree: every id the code uses is in the register, every entry that says "at run time" has a site in the code that reports it, every entry that says "no run-time site" has none, no entry lacks its line or is listed twice, and no site reports a defect of the original without an id. CTest runs it for each game, as `check_defect_register` and `x2_check_defect_register`. The register itself is described in [Options and the defect register](../x1/options-and-defects.md).

## The text pass report

The visible text of the game code lives in text tables, not in the code (see [Text](../x1/text.md)). `tools/port/text_pass.py report`, registered as `text_pass_report` for Episode I and, with `--game x2` and `--game x3`, as `x2_text_pass_report` and `x3_text_pass_report`, puts every string literal of the game code files of the build list into one of three classes (`text`, `debug`, `ident`) with the rules of the game's file (`tools/port/x1_text_rules.txt`, `x2_text_rules.txt`, `x3_text_rules.txt`), and prints the counts. It passes when no literal is undecided, when no literal that stays in the code carries a name the legal scan denies, and when no text of the tables ends inside a font control code, because the font would then read the next text as the code's operands. The pass's other commands rewrite the code and are run by hand.

## The float checks

The console's float units have no infinity and no not-a-number, saturate where IEEE arithmetic overflows or leaves a conversion undefined, and round toward zero, while double precision was computed in software with rounding to nearest. [Math](../x1/math.md) lists the rules. Game logic that meets such a case on a PC takes another path than on the console: a value that is not a number fails every comparison, spreads to everything computed from it, and never goes away. Two tools look for these cases, and neither depends on one game.

`tools/port/float_pass.py --game GAME report` reads the compiler's syntax tree of every game code file in the build and lists the operations whose result can differ. CTest runs it as `x1_float_pass_report`, `x2_float_pass_report` and `x3_float_pass_report`, and it fails when one is left.

| Class | What it lists |
| --- | --- |
| `div` | A float division whose divisor is not shown to be other than zero |
| `sqrt` | A square root whose argument is not shown to be zero or more |
| `libm` | `asinf`, `acosf` and `fmodf`, outside whose domain the console gave the largest float |
| `double` | Arithmetic in double precision, and its conversion to float, outside `ZGS_DOUBLE` |
| `convert` | A float converted to an unsigned or a narrow integer in one step. One of 64 bits goes through `zgs_console_to_ulong`, the routine of the console's library |

A divisor is shown to be other than zero by being a constant, by a test around the division or before it, or by a rule with a reason in `tools/port/GAME_float_rules.txt`. `rewrite` puts the functions of `engine/zgs_console_float.h` and the macros of `engine/zgs_compat.h` in, `list` prints the safe operations as well. An operation inside the text of a macro, or an expression that mixes float and double arithmetic, is listed with "by hand" and left. The pass is part of bringing a game's code into the build: it is run with `rewrite` when the files compile, and the report keeps later changes to the same rule.

The second tool finds what happens in play. The program's option `--float-trap` (Linux on x86-64) lets the processor stop at every invalid operation and division by zero of the game's threads, records the place and goes on with the ordinary result, so the run stays the same ([the runtime](../base/runtime.md#the-float-trap)). The places are problems (`float.divide`, `float.invalid`) and the member `float_trap` of the run report. The preset `float-trap` builds the game code without operations that the code does not ask for, such as the unused lanes of packed instructions, which would be reported too. `tools/sweep/float_sweep.py` runs the program over scenes and recordings and gives every place its function and line:

```sh
cmake --preset float-trap && cmake --build --preset float-trap --target zohar
python3 tools/sweep/float_sweep.py --game x2 --pack out/x2/main.zpk --scenes 2540,6317 --runs runs.txt
```

Each line of `runs.txt` is a run: a name and the program's arguments. The status is 0 when nothing is left, 1 when a place is and 2 when a run failed. The trap sees what a run reaches, also values that come from the game's data, and the pass sees every line of the code. Integer divisions by zero stop the process on x86-64 with or without the trap.

## The interface language check

`language_en_complete` runs `zohar --check-language app/lang/en.toml`, the file the program's English texts are built from: it fails for a text that cannot be used and for a key that only the code adds. `language_es_complete` runs `zohar --check-language app/lang/es.toml`. The program registers every interface string it has, the descriptions of every option of every linked game included, then checks the file: syntax, entries that are not text or are empty, placeholders that do not match the English text, keys the program does not have, keys the file lacks, and text that is not UTF-8. The status is 1 when there is any problem, so the Spanish file must translate every string of the program, the game modules' included.

## The step determinism check

`tools/suite/step_determinism.py --zohar BIN` checks that a step run draws the same pictures every time, also while the machine is busy. It runs each scene alone, hidden, with `--picture-hashes` as the reference, then two copies at once beside a busy real-time copy of the program (1440 lines, dynamic shadows) that keeps the graphics card busy, and compares every picture hash with the reference. Each copy's end state (`--state-hash`: the frames and the game memory) must also equal the reference's. The scenes are `battle`, `shadows`, `field`, `outputs` (Episode II) and `x1`; `outputs` plays the pilot battle to its end at 240 pictures a second, whatever `--rate` says, with the renderer's extra outputs drawn (`--capture-outputs`), and a scene may fix its own rate; `--scenes` picks them (`battle,field` by default), `--copies`, `--repeat`, `--rate`, `--frames`, `--no-load`, `--timeout`, `--work` and `--keep` set the rest. It needs the converted packs and recordings (`--data`, `out` by default), runs three game processes at once and takes about two minutes with the defaults. The status is 0 when every copy drew the same pictures, 1 when one differs or a run failed, and 2 when the program or the data is missing.

## Sanitizers

The `asan` preset sets `ZOHAR_SANITIZE=ON`, and the top `CMakeLists.txt` then compiles everything at `-O1` with the address and undefined behaviour sanitizers and frame pointers. Two choices in that setup are deliberate. The check of signed overflow is left out, because game code is built with `-fwrapv`, where signed overflow is defined. Address reports are recoverable, so that a run with `ASAN_OPTIONS=halt_on_error=0` collects several reports in one session. When `ld.lld` is found the build links with it, because only that linker drops an unused instrumented global together with its metadata.

The suppression files are in `tools/ci/`. The `asan` test preset points the three sanitizers at them.

| File | What it suppresses |
| --- | --- |
| `lsan.supp` | Leaks inside system libraries the project does not control (D-Bus, fontconfig, Wayland, EGL, GLX, the graphics drivers, Vulkan). A few tests that open a window or start threads (`app_smoke`, `test_zp`, `test_zrt`, `test_zrt_speed`, `test_zmem_starts`) use it in every build |
| `asan.supp` | Reports whose every frame lies inside the prebuilt graphics library or the driver |
| `ubsan.supp` | The same rule for the undefined behaviour sanitizer |

A suppression is never written for project code: a report there is a defect to fix.

## Formatting

The C and C++ sources follow the repository's `.clang-format`. The continuous integration runs `clang-format --dry-run --Werror` over every tracked C and C++ file, so a file that the formatter would change fails the check.

## The continuous integration

`.github/workflows/ci.yml` runs on every push and pull request.

| Job | What it runs |
| --- | --- |
| `build` | On Linux x86_64, Windows x86_64, macOS arm64 and macOS x86_64: builds the movie decoding library with `tools/build/build_ffmpeg.sh`, configures the `release` preset with SDL built from the pinned source, builds, runs `ctest` with `SDL_VIDEODRIVER=dummy`, builds the release archive, runs `legal_scan.py archive` on it and uploads it |
| `formatting` | `clang-format --dry-run --Werror` over the tracked C and C++ files |
| `repository rules` | `check_includes.py` and `legal_scan.py source` |
| `address sanitizer` | The `asan` preset on Linux, then `ctest --preset asan -LE gpu` |
| `gcc build` | The `gcc` preset on Linux, then `ctest --preset gcc -LE gpu` |

The fetched dependencies and the movie decoding library are cached by a hash of `cmake/Dependencies.cmake` and `tools/build/build_ffmpeg.sh`. The tests that need the user's data skip in every job, since a public build machine has no game data.

## Checking a change by replaying a recording

The tests check parts. A change that touches the game's behaviour, or a part of the base the game depends on, is also checked as a whole by replaying recorded input and comparing the end state. The program is started hidden in the step mode with an input recording of a played stretch of the game and `--state-hash`:

```
zohar --game x1 --pack <main.zpk> --data-dir <empty folder> --hidden --step \
      --frames <n> --replay <recording.zrec> --state-hash
```

The run prints one line with the frame counts, a hash of the last picture and a hash of the game memory (described in [Automated runs](automated-runs.md#the-state-hash)). A step run waits for nothing and fixes the date, so two runs of one recording on one build print the same line. A change that should not alter the game's behaviour must leave the line as it was before the change. Captures at chosen frames (`--capture-frames`) show where a change that should alter the picture did so, and the run report (`--report`) lists the problems the run met.

Recordings hold input that only makes sense with one game's data, and they are kept outside the repository with the rest of the user's data, so no CTest test registers such a check. They are run by hand before a change is merged. The sweeps and the capture suite of Episode I work the same way at a larger scale, over every scene, battle or capture point, and are described in [Automated runs of Episode I](../x1/automated-runs.md) and [Data packs and tools](data-packs-and-tools.md#the-capture-suite).
