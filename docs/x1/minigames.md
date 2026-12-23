# Minigames

Episode I has four minigames: a casino, a card game, a battle game with the A.G.W.S. mechs, and a drill game. The first three are programs of their own. Each lives in a code overlay, a part of the game's program that the console loaded on demand into the same memory as the field's code, so while one runs the field is not there. The game saves the field's state, loads the minigame's overlay, calls its entry, and then loads the field back. The drill game is different: it runs inside the field, as a kind of map object that the map's script drives.

The game module keeps this structure. Every code overlay is linked into the program whole, and "loading" one resets its data and makes its functions callable, as described in [Start-up, the frame and code overlays](start-up-and-code-overlays.md). What changes inside the minigames is mostly how they reach memory and drawing: each assumed fixed addresses for its files, heaps and textures, and each built its own drawing commands for the console's graphics chip.

[← Back to the index](README.md)

## How a minigame starts

The game starts the three overlay minigames from two places, and both use the same numbers.

- **From the item screen.** Using a passport item on a minigame symbol makes the item screen of the main menu return a minigame number into `x1_mini_game_no`. When the menu closes, `x1_MainMenu` in `games/x1/src/main/window_tex_load.c` saves the field state (`x1_Game_Data_Push`), loads the overlay, calls its entry, loads code overlay 1 back and restores the field (`x1_Game_Data_Pop`).
- **From a script.** The native `Runtime.minigameExec(int)` in `games/x1/src/main/runtime.c` does the same for a script. It also sets a flag in the game loop state while the minigame runs, stops the pad's vibration, and afterwards reloads the player's resources.

| Number | Code overlay | Entry | Minigame |
| --- | --- | --- | --- |
| 12 | 12 | `x1_RobotGameMain` (`src/ov12/rg_main.c`) | The A.G.W.S. battle game |
| 13 | 10 | `x1_CardGameRoot` | The card game |
| 14 | 11 | `x1_TanakaTest` (`src/ov11/tanaka_test.c`) | The casino |
| 15 | none | | The drill game (see below) |

The entry is called through `X1_OVERLAY_CALL`. On the console, the main program called a fixed address and relied on the right overlay being loaded there. The macro calls the function by name and checks that its overlay is the one loaded. The casino's entry has the name of a developer test program because the game's table of test programs reaches the same function (see [Debug tools of Episode I](debug-tools.md)).

The minigames keep their progress in the save block, in three blocks of 256 bytes from `X1_SAVE_MINIGAME_0` (`games/x1/include/main/save_block.h`): the card game's save record with the card collection, the casino's coin balance and bought prizes, and a third block that a new game clears. See [The save block](save-block.md).

## Starting a minigame without playing to it

The game argument `minigame=12`, `13` or `14` (given to the program as `--game-arg minigame=N`) starts a minigame in place of the logos and the title. `x1_boot_read_arguments` in `games/x1/port/x1_boot.c` reads it and logs any other value as a warning. `x1_ControlEntry` (`src/main/control_entry.c`) takes the number before the logos, prepares the state of a new game, loads the overlay and calls its entry, as `Runtime.minigameExec` does. There is no field yet, so no field state is saved or restored. When the minigame returns, the session end is counted and the game goes on to the title screen. A start in a scene (`scene=`, `terminal=1` or `battle=`) takes precedence, and `minigame=` then has no effect. The other game arguments are listed in [Automated runs of Episode I](automated-runs.md).

## The casino (code overlay 11)

`x1_TanakaTest` sets the camera and the default light, then calls `x1_MiniG_Init` once and `x1_MiniG_Main` each frame until it returns nonzero. Everything else is in `src/ov11/mini_g.c`: the slot machine, a nine-card game, poker, the menu, the coin exchange, the prize shop, the data viewer and the music player. `src/ov11/cajino_get.c` holds the captions of the gallery.

The changes are in drawing and memory, as the head of `mini_g.c` records:

- **Drawing.** The casino wrote its own drawing commands: a drawing state, then textured strips and plain strips. The game module keeps the same calls in the same order and draws each strip through the 2D interface of the render services, with the state those commands meant: the blend, the alpha and depth tests, decal texturing, a linear filter for magnification and repeating texture coordinates. See [Rendering](rendering.md).
- **Textures.** The casino read each texture set into a fixed buffer and uploaded it to a fixed place in the graphics memory. The game module opens the set's twin, the counterpart of the file that the converter decoded ahead of time into ready images, at the moment the casino reads the file. A sprite then takes the image of the selected set whose format, buffer width and palette block match its descriptor.
- **Resources.** The resource table `CASINO.res` is read into a record of its own. The sound files go through blocks that are freed once the sound driver has taken them.

## The card game (code overlay 10)

The card game's code lies under `src/ov10`: the entry and the deck screens, the card list and pack opening, the match itself (`cgp.c`), the tutorial and the computer player. `card_play_sound1.c` reads the card master file `card.dat`, manages the save record and plays the music. When the card game ends, `x1_CardGameRoot` unloads its sound effect banks and frees every card file.

### Card files by name

The card game read every file of `data\carddata` to an address written in its code and drew from those addresses. `games/x1/port/x1_card_files.c` replaces those addresses with files found by name.

- `x1_card_file_load` reads `data\carddata\<name>` into an allocation of its own size, rounded up to whole sectors and aligned to 64 bytes, in a memory scope of the overlay. It also registers the twins the model library draws with: the model of a `.lex` file, the texture set of a `.xtx` file and each texture set of the chain a `.bin` file holds. A second load of the same name replaces the first.
- `x1_card_file` and `x1_card_file_size` find a loaded file again by the name it was read under. `x1_card_file_drop` frees one, `x1_card_files_release` frees all.

Names compare without regard to case, as the disc's file system does. The table holds up to 512 files. The card game's own read function (`x1_CardFread` in `card_fread.c`) keeps its interface: it takes an address and ignores it, and returns the size rounded to whole sectors. Where the card game used an address inside a file, `cgp.c` writes `CGP_FILE(name)` plus the offset.

`games/x1/port/x1_card_models.c` holds `x1_card_model_entry`. The card game's shared header declares the model library's entry with an integer parameter, because the model was a fixed address. The files that include that header enter their models through this function, which has the real prototype.

### The overlapping attack effect

The card game reads `effect\atac_b.bin` 0x380 bytes before the end of `effect\atac_a.bin`, so the second read overwrites the end of the palette of the last picture of the first file. On the console, the last picture of the first part of the direct attack effect shows with some wrong colours. `CGPAtacOverlap` in `cgp.c` copies those bytes over by default, so the picture looks as the console showed it, and reports the defect `C1`. The setting `game.x1.fix.card_attack_palette` leaves the first file whole. It is an entry of class c in the register: reproduced by default, fixed by a setting. See [Options and the defect register](options-and-defects.md).

## The A.G.W.S. battle game (code overlay 12)

Code overlay 12 is the largest minigame. The `rg_*` files under `src/ov12` are the game itself (title, robot and weapon selection, the battle manager, robots, weapons, shots, geometry and collision, the camera, a 2D layer, help, a heap, a file system and a small database). The `xrg_*` files are its layer over the main program's libraries: actors, pad, sound, file reads, 2D painting, models and logging. `x1_RobotGameMain` runs the title menu and the chosen mode (two modes against the computer, a mode for two players, and the help) until the player leaves.

How the game module runs it:

| Concern | What changes |
| --- | --- |
| Heaps | The game put its two heaps at fixed addresses (`xrg_sysinit.c`). `x1_InitRgHeap` in `rg_heap.c` uses the given address only when it is the start of a game memory block large enough, and otherwise takes a block of the overlay's memory scope, which goes away when the field is loaded back. The heap's block header is `sizeof(RgHeapBlock)` rather than a fixed 0x40 bytes, because its links are 8-byte pointers |
| Models | `games/x1/port/x1_xrg_models.c` registers twins for the files the game's own file system reads: robots and weapons as actor files, and the entries of the background containers `data\nisimori\*.rbg`, each named after its container and entry index. It moves the twins along when the game copies a buffer and drops them when the buffer is freed. See [Disc conversion](conversion.md) |
| Pictures | `games/x1/port/x1_bxx_pictures.c` finds the pictures of the picture archives `data\nisimori\*.bxx`. The converter decodes every named rectangle into a twin of the archive's texture set, named by a hash of the set's bytes, so the same set read from the disc or out of a prepared archive gives the same pictures |
| Drawing | `xrg_paint2d.c` queues a function that draws with the frame services where the game sent raw data to the graphics chip. `xrg_dispmodel_impl.c` draws container models straight out of the container's buffer |
| Host files | `xrg_hostfile.c` keeps the stubs for files of the development machine, which report an error. `xrg_v_log.c` keeps the silent log sinks of the released game |
| Float results | A shot ball of weight 0 divides by zero. The game module gives the console's result (entry A5, see [Math](math.md)) |

## The drill game

The drill game has no code overlay. Number 15 from the item screen makes `x1_MainMenu` set `x1_MenuDrillCall` and return to the field. The drill is a map unit of the field, of the type `UWAMONO_TYPE_DRILL`, run by `src/main/init_drill.c`: its set-up (`x1_InitDrill`), its update (`x1_MAP_updateUnitDrill`), the phase functions of a run, the containers it digs up, the hit checks and the camera. Its work area is `DrillWork`, 0x80 bytes at offset 0x1A0 of the map unit's record (`games/x1/include/main/exm_2.h`). The map's script writes and reads that area, and the rules of each mode are in the script. The [Field and maps](field.md) page covers map units.

The drill map is the scene `cf0160` (event 0xA0), so `--game-arg scene=cf0160` starts a session there.

## Reaching the minigames for testing

Without playing to them, the minigames are reached in three ways: the game argument `minigame=` above, the tester panel "Travel" of the debug panels (the code calls them the overlay, `zdbg_overlay`, opened with F1 or `--overlay`) and its action `x1.minigame game=agws|card|casino|drill` (which runs `Runtime.minigameExec` for the three overlay minigames and sets up the return point before jumping to `cf0160` for the drill game), and the developer test programs, two of which run the card game and the casino. The "Where am I" panel names the minigame that is running, and `x1.scene.stall` pauses while an overlay minigame runs. See [Debug tools of Episode I](debug-tools.md).

## Known limits

- The card game's attack effect overlap is reproduced by default (entry C1).
- Two over-reads are bounded at their sites without an observable result: the shot data of four entries in `src/ov12/rg_robot_effect.c`, and a card name's terminator one past its array in `src/ov10/card_fread.c` (entry B11).
- A message of the card game fills its array of 80 bytes exactly, with no room for more (entry A7).

## How it is checked

Tests run the casino, the card game and the A.G.W.S. battle game frame by frame with scripted input on the user's converted data and a graphics device, and check values against the data files: payouts and coin limits, card rules and deck checks, robot specifications, heap use and that every picture asked for has a twin. A field test sets up the drill and moves it. See [Automated checks](../guide/checks.md).

## Where the code is

| Path | What it holds |
| --- | --- |
| `games/x1/src/main/window_tex_load.c`, `runtime.c` | The two ways a minigame starts |
| `games/x1/src/ov11/` | The casino |
| `games/x1/src/ov10/` | The card game |
| `games/x1/src/ov12/` | The A.G.W.S. battle game |
| `games/x1/src/main/init_drill.c` | The drill game |
| `games/x1/port/x1_card_files.c`, `x1_card_models.c` | Card files by name, model entries |
| `games/x1/port/x1_xrg_models.c`, `x1_bxx_pictures.c` | Model and picture twins of the battle game |
