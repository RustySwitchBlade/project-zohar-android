# Options and the defect register

Project Zohar reproduces how the original behaves, including its defects. Where a defect or limit of the original is visible to a player, the default is the original's behaviour, and an option may fix or raise it. Where the original's behaviour would crash or corrupt memory on a PC, the module bounds it, because the console's memory layout that made it harmless does not exist here. The register of the original's defects and limits, `games/x3/ORIGINAL_DEFECTS.txt`, lists every case the module has met.

Episode III also promotes the options of its in-game Options screen into persistent program settings (`game.x3.system.*`) that hold across every save, and adds the program's settings categories as tabs inside both the main menu's Options page and a new `OPTIONS` entry on the title screen.

[← Back to Episode III](README.md)

## The rules

The headers of `games/x3/ORIGINAL_DEFECTS.txt` and `games/x3/include/x3_options.h` state the rules:

- Every option defaults to the original's behaviour.
- Each optional fix is an option of its own, under `game.x3.fix.` for a defect or `game.x3.limit.` for a limit. There are no presets.
- Fixes of crashes and memory corruption are not options. They are always on and listed in the register.
- The game's code reads an option at the site of the defect or limit through `x3_option`, so a change in the settings takes effect on the next read.

The debug setting follows the same rule: the retail release offered no way into the developers' debug text, so off is the original's behaviour.

## The options

`games/x3/port/x3_options.c` registers two boolean options in `X3Option` plus seven system options under `game.x3.system.*`.

### Debug and defect-fix options

| Key | Default | Applies | Effect when on |
| --- | --- | --- | --- |
| `game.x3.debug.menus` | `false` | at restart | Switches on the original's debug text (`x3_xglFontDebugPrintEnable`) and field debug pad handler (`x3_gameLoopDebugPadUpdate`), which the retail build masks off. Read at session start by `x3_debug_tools_read_option` before the game arguments `debug=1` or `debug=0` override it for that run |
| `game.x3.fix.field_fade_plane` | `false` | next scene | Fixes register entry `C1`: sets `ZR_LIGHT_FIX_FADE_PLANE` in `x3_pxyUploadViewMatrices` (`src/main/pxy_packet_state.c`) so field models that fade across a clip plane use the plane's `z` factor instead of the fade length |

### System options

On the console, Episode III stored the in-game Options settings inside each save file. The port promotes those five PC-relevant settings into program settings under `game.x3.system.*` so they apply consistently across every save and to the title screen (omitting the console CRT Display Adjustment, whose save offsets stay at `0`).

| Key | Type | Default | Original option |
| --- | --- | --- | --- |
| `game.x3.system.audio_output` | enum (`mono`, `stereo`) | `stereo` | Audio Output (`soundMode`) |
| `game.x3.system.subtitles` | bool | `true` | Subtitles (`subtitlesOn`) |
| `game.x3.system.vibration` | bool | `true` | Vibration Function (`vibrationOff == 0`) |
| `game.x3.system.cursor_memory` | bool | `false` | Cursor Memory (`cursorMemoryOff == 0`) |
| `game.x3.system.message_skip` | bool | `false` | Message Skip (`messageSkip`) |

All five apply immediately (`ZCFG_APPLY_NOW`) and match the original defaults in `x3_xglMcOptionsReset`. Keeping the game and the settings registry in sync runs across two functions in `games/x3/src/main/optionsSceneReturn.c` and three in `games/x3/port/x3_options.c`:

- `x3_xglMcOptionsApply` reads `x3_system_options_get`, writes all five values into `x3_gSaveImage` (leaving `screenOffsetX`/`screenOffsetY` at `0`), and applies the sound stream mode and monitor setup. It runs on boot (`padStatus.c`, `mainMenu.c`), on every save load (`x3_xglMcImageUnpack`), and on any main turn where the player edited one of these settings outside the game.
- `x3_xglMcOptionsStore` copies the live fields of `x3_gSaveImage` into `x3_system_options_set` whenever the player changes an option inside the game (the Options page, Title `OPTIONS`, New Game setup, event message skip toggle, or battle test).
- On the main thread between game frames (`main_turn` in `games/x3/port/x3_module.c`), `x3_system_options_main_turn` flushes pending in-game edits into the `ZcfgRegistry` (writing only values that changed) and returns `1` if the registry changed externally so `x3_xglMcOptionsApply` pushes the new values back into the game.

### Settings tabs in Options and Title OPTIONS

Episode III exposes the program's settings directly inside its own Options UI through `games/x3/port/x3_options_tabs.c` and the base's `zsettings_page.h` helper. Two screens host the tabs:

- **The main menu's Options page** (`x3_optionsPageUpdate` and `x3_optionsPageDraw` in `games/x3/src/main/mainMenu.c`).
- **Title `OPTIONS`** (`TITLE_ENTRY_OPTIONS` in `games/x3/src/ov01/title.c`, running `x3_saveScreenOptionsRun` in `games/x3/src/main/saveScreen.c`). The port adds a fourth entry below the disc's three title rows and opens the full Options list over the save screen's background without touching any save file. Closing it returns the title cursor to `OPTIONS`.

Both hosts open on tab 0 (`Game`, the game's own Options list) and place a tab bar above the list with five tabs: `Game`, `Display`, `Graphics`, `Audio`, and `Gameplay` (the speed and save settings, omitting string-typed options such as audio device and fullscreen resolution). `L1` and `R1` switch tabs, Up and Down move through rows (ten rows per page, up to 64 rows per tab), Left, Right, and Confirm step values, Cancel closes the page, and Square pages multi-page help text in the help line when a setting's description exceeds three lines. Texts are rendered in English with the game font's escape characters (`$`, `&`, `\`) stripped via `zsettings_page_set_reserved`. Edits made on program tabs are queued on the game thread and committed on the next main turn by `zsettings_page_main_turn`.

### The interface in code

`X3Option` (`games/x3/include/x3_options.h`) enumerates `X3_OPTION_DEBUG_MENUS` and `X3_OPTION_FIX_FIELD_FADE_PLANE`, ending with `X3_OPTION_COUNT`. `x3_options_register(registry)` is the module's `register_options` hook: it registers the five `game.x3.system.*` options and each `X3Option` boolean, and passing null forgets the registry. `x3_option(option)` returns `0` or `1` (the default without a registry, and `0` out of range). `x3_option_key(option)` returns the settings key. The registry must outlive every `x3_option` call. Settings storage and command-line overrides (`settings.toml`, `--set KEY=VALUE`, and the Escape settings page) are described in [settings (zcfg)](../base/settings.md).

## The register

`games/x3/ORIGINAL_DEFECTS.txt` is a plain text register of 62 entries. Each entry lists its id, title, `Reported:` line (`at run time` or `no run-time site`), site in `games/x3`, original behaviour, observable effect, and port behaviour. The letter of each id names its class:

| Class | Meaning | Entries in Episode III |
| --- | --- | --- |
| `a` | Reproduced with no option: harmless, not observable, or behaviour the game depends on | 3 (`A1` to `A3`) |
| `b` | Always fixed because the original access would crash or corrupt memory on a PC | 58 (`B1` to `B58`, 40 reported at run time, 18 with no run-time site) |
| `c` | Reproduced by default, fixed by an option under `game.x3.fix.*` | 1 (`C1`, `game.x3.fix.field_fade_plane`) |
| `d` | Original limit kept by default, raised by an option under `game.x3.limit.*` | none |

### Class `a`: reproduced

- **A1** (`src/main/segmentFile.c`, `x3_doorFrameLoadDoor`): door frame text limits are never set in the door record, so door frames show no text of their own.
- **A2** (`src/ov04/actor.c`, `x3_actorTableReset`): the blend-clearing loops ran four iterations over three-element arrays, writing into the next array. The port runs three iterations and performs the trailing stores explicitly.
- **A3** (`src/main/sb_vm.c`, `src/ov02/scene_load.c`): invalid script or library images, fatal script errors, and unlinked battle script imports stop in an endless loop. The port keeps the wait while yielding frames so the window stays responsive.

### Class `b`: always fixed

The 58 class `b` entries bound accesses that read low memory, dereferenced null pointers, divided by zero, or wrote past fixed tables on the console:

- **Assertions and memory pools (`B1`, `B25`, `B26`, `B27`)**: `DEBUG_BREAK` (`include/debug_break.h`) reports and counts failed original assertions (`B1`) and continues execution as the console did without a debugger. `x3_memPoolFree` ignores null (`B25`), `x3_poolInit` clamps the movie list's `0xFEE50000`-byte request to upper memory (`B26`), and `x3_poolBlockWalkReport` stops its backward slash scan at the start of the name (`B27`).
- **Resources, events, and narration (`B3`, `B4`, `B7`, `B22`, `B48`, `B51`, `B52`, `B53`)**: missing resource table keys (`B3`), short stack filter records zero-padded to 15 words (`B4`), Database bank and entry bounds (`B7`), oversized event pictures (`B22`) and costume models over 1 MiB (`B48`), event actor registration past 128 entries (`B51`), unread narration image slots (`B52`), and unterminated 4-byte narration headers (`B53`).
- **Field, camera, collision, and pathing (`B2`, `B5`, `B6`, `B8`, `B12`, `B13`, `B14`, `B17`, `B23`, `B24`, `B35`, `B36`, `B50`, `B58`)**: global cloth/hair collision tables of 10 spheres, 10 planes, and 12 cylinders (`B2`), slope indices past 16 (`B5`), keep-off flags and camera area bits (`B6`), map unit setters without an actor (`B8`), camera curve kinds (`B12`), camera falloff without model 0 (`B13`), camera indices past 40 (`B14`), empty walk-mesh centroid modulo zero (`B17`), path agent contacts without a triangle (`B23`), invalid party leader indices (`B24`), field AI checks without player actor or model (`B35`), NPC follow targets pointing inside their own record (`B36`), uninitialized `y` in elevator box pushes (`B50`), and the player's look at a person without a model (`B58`).
- **Text, UI, and plane glyphs (`B9`, `B10`, `B11`, `B20`, `B21`, `B32`, `B37`, `B41`, `B42`, `B44`, `B49`)**: unclosed text tags (`B9`), reveal speeds of 9 or more (`B10`), backward line-break scans before text start (`B11`), message/balloon distances without actors (`B20`), late face cache callbacks (`B21`), unbounded formatted strings (`B32`), out-of-range plane glyph cells (`B37`), frame text queue overflow (`B41`), plane line-break lookbehind before byte 0 (`B42`), minigame message scans running 33 rounds over 32 entries (`B44`), and select-box channel range checks (`B49`).
- **Effects and flares (`B15`, `B16`, `B28`, `B29`, `B30`, `B31`, `B39`, `B40`, `B47`)**: effect group release without an image list (`B15`), emissions from released groups (`B16`), coincident curve key times (`B28`), ribbon blend/group/transform bounds (`B29`), missing flare images or palettes (`B30`), full 16-image flare heads (`B31`), unused direction slots (`B39`), spawn items past 40 effect records (`B40`), and ripple/refract ring work-area limits (`B47`).
- **Scripts, roster, and battles (`B18`, `B19`, `B33`, `B34`, `B38`, `B43`, `B54`, `B55`, `B56`)**: invalid command records in `tecParaGet` (`B18`), battle script natives on empty unit slots (`B19`), map part visibility and transparency indices (`B33`), unresolved script native calls (`B34`), negative or out-of-range roster indices (`B38`), script event handler kinds past 7 (`B43`), missing library argument in `x3_gameStartSbImage` (`B54`), contact battle return without an enemy unit (`B55`), and `isManual` on a unit without a battle actor (`B56`).
- **Sound (`B45`, `B46`, `B57`)**: channel numbers outside the 64 channel states (`B45`), reverb presets above 7 (`B46`), and scripts passing sound number `201` as a voice handle to `seFade`, which reads zero as in the original without overrunning the channel table (`B57`).

### Class `c`: optional fix

- **C1** (`src/main/pxy_packet_state.c`, `x3_pxyUploadViewMatrices`, and `base/render/services/zr_scene.cpp`, `ZR_LIGHT_FIX_FADE_PLANE`): in the original field-model lit vertex program (draw mode 3, material kind 10, fade flag `0x200`), clip-plane distance used the fade length `l` in place of the plane's `z` factor `c` (`a x + b y + l z + d - s`), tilting the fade plane toward `z` whenever `l` differs from `c`. Reproduced by default, fixed when `game.x3.fix.field_fade_plane` is on.

## Reports at run time

Sites that hit a registered defect report it with `X3_ORIGINAL_DEFECT(id, text)` or `X3_ORIGINAL_LIMIT(id, text)` (`games/x3/include/x3_original_defect.h`). The id is passed as a bare word so the register check finds every site. Each report is counted by `zdbg_assert_count` and recorded as `original.<ID>` or `limit.<ID>` ([problems, detectors, stand-ins and the run report](../base/problems-and-reports.md)).

## Console floating-point rules and the float pass

The console's single-precision float units have no infinity and no not-a-number, clamping overflows and divisions by zero and rounding toward zero, while double precision ran in software with rounding to nearest. Episode III's game code uses `engine/zgs_console_float.h` and `ZGS_DOUBLE` wherever an operation could diverge on a PC.

`tools/port/float_pass.py --game x3 report` checks the syntax tree of every Episode III game file in the build for unprotected divisions, square roots, `asinf`/`acosf`/`fmodf`, double arithmetic outside `ZGS_DOUBLE`, and narrow or unsigned conversions. Its exemption file, `tools/port/x3_float_rules.txt`, is empty because every site the pass found follows the console's rules directly in code. At run time, `--float-trap` ([the float trap](../base/runtime.md#the-float-trap)) and the `x3.nan` detector (`games/x3/port/x3_detectors.c`) catch unexpected invalid or non-finite values.

## How it is checked

- `x3_check_defect_register` runs `tools/ci/check_defect_register.py` for `x3`, verifying both directions between `games/x3/ORIGINAL_DEFECTS.txt` and every `X3_ORIGINAL_DEFECT` / `X3_ORIGINAL_LIMIT` call in `games/x3/`.
- `x3_float_pass_report` runs `tools/port/float_pass.py --game x3 report` over all Episode III game code files in the build.
- `language_en_complete` and `language_es_complete` check every registered option label, description, and choice string in `app/lang/en.toml` and `app/lang/es.toml`.

## Where the code is

| Path | What it holds |
| --- | --- |
| `games/x3/ORIGINAL_DEFECTS.txt` | The defect register (62 entries: `A1` to `A3`, `B1` to `B58`, `C1`) |
| `games/x3/include/x3_options.h`, `games/x3/port/x3_options.c` | Debug, fix, and `game.x3.system.*` settings |
| `games/x3/include/x3_options_tabs.h`, `games/x3/port/x3_options_tabs.c` | Settings tabs shared by Options and Title `OPTIONS` |
| `games/x3/src/main/optionsSceneReturn.c` | `x3_xglMcOptionsReset`, `x3_xglMcOptionsApply`, and `x3_xglMcOptionsStore` |
| `games/x3/include/x3_original_defect.h` | `X3_ORIGINAL_DEFECT` and `X3_ORIGINAL_LIMIT` report macros |
| `games/x3/include/debug_break.h` | Assertion trap mapped to `B1` |
| `tools/port/x3_float_rules.txt` | Float pass rules for Episode III (empty) |
| `tools/ci/check_defect_register.py` | Register consistency check |
