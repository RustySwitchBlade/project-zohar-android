# Options and the defect register

Project Zohar reproduces how the original behaves, including its defects. A battle that stops on the console because two files overlap in memory stops here too, unless the player chooses otherwise. Two things make that workable. The first is the register of the original's defects and limits, `games/x1/ORIGINAL_DEFECTS.txt`, which lists every one the game module has met: what the original does, what a player sees, and what the game module does about it. The second is a small set of settings: where a defect or a limit is visible to a player, a setting can fix or raise it, and every setting is off by default.

The register also states what is not optional. Where the original's behaviour would crash or corrupt memory on a PC (a write through a null pointer, a read past the end of a buffer into another object), the game module always bounds it, because the console's memory layout that made it harmless does not exist here. Each such fix is in the register, and each site that meets a registered defect at run time reports it by the entry's id, so a tester sees a known defect of the original as such and not as a fault of the program.

[← Back to the index](README.md)

## The rules

The head of the register and of `games/x1/include/x1_options.h` state them:

- Every option defaults to the original's behaviour.
- Each optional fix is an option of its own. There are no presets.
- Each option records when a change applies: at once, at the next scene or at restart.
- Fixes of crashes and memory corruption are not options. They are always on and listed in the register.
- The game's code reads an option at the site of the defect or limit, through `x1_option`, so a change in the settings is seen by the next read.

The two options for the developer tools are not fixes of defects. They follow the same rule in their own way: the released game had no way into those tools, so off is the original's behaviour.

## The options

The module registers five settings, all booleans, in `games/x1/port/x1_options.c`:

| Key | Default | Applies | Effect when on |
| --- | --- | --- | --- |
| `game.x1.limit.battle_file_areas` | false | at restart | Every model area of a battle has room for the largest model on the disc, and every motion area for the largest motion pack, so no file overwrites another. Battles that stop on the console because of an overlap go on (entry D1) |
| `game.x1.fix.card_attack_palette` | false | when the card game starts | The second file of the card game's direct attack effect no longer overwrites the end of the first, so the last picture of the effect's first part keeps its own colours (entry C1) |
| `game.x1.fix.utic_card_question` | false | the next time the question opens | On a return visit to the U-TIC battleship, the question whether to use the U-TIC Card closes and asks Yes or No, as on the first visit. Without it the question never closes and the game cannot go on (entry C2). A question that already stands on the screen stays |
| `game.x1.debug.menus` | false | when a session starts | Opens the game's own developer tools: the font's debug text, the field debug menu on Select and the script debug menu on R3. The game argument `debug=1` does the same for one run, and `debug=0` turns them off for one run |
| `game.x1.debug.english` | false | at once | Shows the labels of the developer tools in English instead of Japanese. Changes nothing else |

The battle's file areas are laid out once per run, on their first use, and kept for the run. That is why the first option applies at restart. The card game reads its files each time a match starts. The developer tools are switched when a session starts, before the game arguments, which override them. The two debug options are described in [Debug tools of Episode I](debug-tools.md).

Each option carries a description in English that says what the original does and what the option changes, and a description key `settings.<key>` under which a language file translates it (`app/lang/es.toml` holds all five).

### The interface in code

The enumeration `X1Option` names the options in the order of the table above, ending with `X1_OPTION_COUNT`. `x1_options_register(registry)` is the game module's `register_options` hook: it registers each option as a boolean of the settings registry with its description, and called with null it drops the registry. `x1_option(option)` returns the value, 0 or 1. Without a registry it returns the option's default, and for a number outside the enumeration it returns 0. `x1_option_key(option)` gives the settings key. The registry must outlive every later call of `x1_option`. Settings themselves are described in [Settings (zcfg)](../base/settings.md).

### How a value reaches an option

- **The settings file.** The program loads `settings.toml` from the configuration folder after every module has registered its options. A value the player changed is a plain line of the file, and a setting at its default appears there as a comment.
- **`--set KEY=VALUE`.** Sets a value for one run only, without writing it to the file. A key that does not exist, or a value the option cannot take, is logged as a warning. For example, `--set game.x1.limit.battle_file_areas=true`.
- **The settings page.** Escape, a gamepad's guide button, or its right shoulder button held with Start opens the in-game settings page. The keys under `game.x1.` form a section of the Gameplay category, named after the game, and its debugging options (`game.x1.debug.`) a section of the Advanced category. `--overlay-settings game.x1` opens the Gameplay category at start. A change made on the page is written to the settings file at once.
- **The launcher.** The launcher's settings show the same sections, and `--launcher-open settings=gameplay` opens the Gameplay tab at start.

See [Running the program](../guide/running.md) for the program's options and the settings page.

## The register

`games/x1/ORIGINAL_DEFECTS.txt` is a plain text file. Each entry has an id made of its class letter and a number, a title, and four parts:

- **Site**: the file under `games/x1` and the function that holds the behaviour.
- **Original**: what the original does, in terms of its memory and its data.
- **Observable**: what a player can see of it, on the console.
- **Port**: what the game module does.

A line `Reported:` says whether the code reports the entry at run time ("at run time") or has no run-time site ("no run-time site"). A short section at the end lists open questions.

### Classes

| Class | Meaning | Option |
| --- | --- | --- |
| a | Reproduced. The game module gives what the console gives, because it is harmless, not observable, or behaviour the game depends on | None |
| b | Always fixed. On a PC the original's access would crash or corrupt memory, and no observable behaviour depends on it, or what is observable is listed | None |
| c | Reproduced by default and fixed by an option | `game.x1.fix.*` |
| d | A limit of the original, kept by default and raised by an option | `game.x1.limit.*` |

Examples of the classes:

- **D1, battle file areas of fixed size.** The original reads a battle's models and motions into areas of fixed size that lie one behind the other. A few files on the disc are larger than their area and run into the next one, where a file loaded later overwrites their end. Some battles then cannot go on: in one, the boss's attack never reaches its hit frame because its motion timing was overwritten. The game module lays the areas out as one block at the original's offsets, so the same files overlap and the same battles stop, unless the option raises the areas.
- **C1, the card game's attack effect files overlap.** One file is read 0x380 bytes before the end of another, and the end of a palette is lost. The game module copies the overwritten bytes over by default, so the picture shows as on the console (see [Minigames](minigames.md)).
- **C2, the U-TIC Card question of a return visit never closes.** The script of the return visit leaves out the wait for a button and the close that end the question on the first visit. `x1_utic_question_printed`, called by `Window.print(String[], int)`, knows the question by the script method that prints it, not by its text, so the Japanese release and translations are covered. It prints the missing end when the option is on and reports the defect when it is off.
- **B1, scenes whose resource script loads a motion that is not on the disc.** Three rooms of cut content name a motion the disc does not hold. On the console the slot after it got no address and a map was read to address 0. The game module does not load that slot and reports it. The rooms stay as broken as on the console, since making them appear would invent data.
- **B5, script integer division by zero.** The console's processor does not trap and gives a fixed quotient. The host would trap. The game module computes the console's results, so the scripts see the same values.
- **B11, over-reads and overflows bounded without an observable result.** One entry gathers sites that read past a table or write past a buffer where nothing visible depends on the result: each is bounded at its site.
- **A1, enemy route marks past their rows.** A cursor in the field enemies' route code runs past its row into the next members of the record. The routes enemies take depend on it, so each offset reads and writes the member that holds it in the original's layout.
- **A5, console float results at zero divisors and overflows.** The console has no infinity and no NaN: a division by zero gives the largest float with its sign, overflows clamp. On a PC the plain results would give invalid positions and two hangs. The listed sites compute the console's results (see [Math](math.md)).

## Reports at run time

A site that meets a registered defect reports it with one of two macros from `games/x1/include/x1_original_defect.h`:

```c
X1_ORIGINAL_DEFECT(B5, "script: integer division by zero");             /* a defect met */
X1_ORIGINAL_LIMIT(B3, "the script heap passed the size the game gave it"); /* a limit passed */
```

The first argument is the entry's id, written as a bare word so that a check can find every id the code uses. The text says what was met, in English, for developers, and may be built at run time. Both macros call the base's assertion report (`zdbg_assert_fail`) with the kind "original bug" or "limit" and a message that starts with the id, for example `B5: script: integer division by zero`.

From there the base takes over:

- The report is counted by kind. The run report of an automated run writes the counts as `asserts` with the members `invariant`, `limit` and `original_bug`. See [Automated runs](../guide/automated-runs.md).
- The report becomes a problem of the problems hub with its own id, `original.B5` or `limit.B3`, so each entry is counted apart. A defect of the original is a note: a known behaviour that the game module bounds, not a fault of the program. A tester sees it in the Problems panel of the debug panels (the code calls them the overlay, `zdbg_overlay`, opened with F1 or `--overlay`) and in problem reports. See [Problems, detectors, stand-ins and the run report](../base/problems-and-reports.md).
- The log carries the message with file and line on the channel `assert`. Only a broken invariant of the program aborts. Defects and limits are reports.

Some sites report once per run, others each time they are reached, as each entry says.

### The register check

`tools/ci/check_defect_register.py` checks the code and the register against each other and runs as a test. It fails when the code uses an id the register lacks, when an entry says "at run time" and no site reports its id, when an entry says "no run-time site" and a site reports it, when an entry has no `Reported:` line or an id appears twice, and when a site still reports a defect or a limit of the original without an id. The check takes a game id, `x1` by default, so the same form of register serves any game module.

## How it is checked

A test shows both behaviours of each option: the registry with and without values, the apply mode of each key, the card game's overlap switched off and on, and the battle's file areas in the original's layout and in the raised one, with the files of the user's disc checked against both. The register check runs on every build. See [Automated checks](../guide/checks.md).

## Where the code is

| Path | What it holds |
| --- | --- |
| `games/x1/include/x1_options.h`, `games/x1/port/x1_options.c` | The options |
| `games/x1/ORIGINAL_DEFECTS.txt` | The register |
| `games/x1/include/x1_original_defect.h` | The reporting macros |
| `tools/ci/check_defect_register.py` | The check of code against register |
