# Start-up, the frame and code overlays

A session of Episode I begins when the program calls the module's `run` function and ends when that function returns. In between, the game logic runs on four cooperative threads in a fixed rotation, draws one frame of the render services per round, keeps its memory in scopes of the base's game memory, and moves between its code overlays. This page follows that path from the descriptor to the running game, and explains the two mechanisms that the rest depends on: the round of the threads that makes a logic frame, and the load rule of the code overlays.

A code overlay is a part of the game's program that the console loaded on demand. On the console the five overlays of Episode I shared one address range, so only one was in memory at a time, and loading one wrote its initial data over whatever was there. In the module every overlay is linked into the program, and `port/x1_overlay.c` keeps the rule that one is current and that loading it resets its data.

[← Back to Episode I](README.md)

## The descriptor and the session entry

The program finds the game through `x1_game_module` (`port/x1_module.c`), a `ZGameModule` of [the game module interface](../base/game-module.md). Besides the id `x1` and the label "Episode I", it names the disc of the release whose program the module's code follows (the boot file name, the product code SLUS-20469 and a field rate of 59,940 millihertz, the display rate of the console's 60 Hz video), the main pack `main.zpk`, the entry `run`, the registration of the settings `x1_options_register`, the help text of the game arguments, and the table of the 24 controls the game reads: the sixteen pad buttons by their bit in the logical pad and the eight directions of the two sticks. The remapping screen and the settings file use that table. Four hooks complete it: `stats_text` writes the game mode, the current event and the number of field tasks for the program's statistics line, `x1_debug_register` declares the game's content of the debug panels (the windows shown with F1, which the code calls the overlay), and `x1_debug_where_text` and `x1_debug_state_text` describe where the play is in one sentence for problem reports and the performance panel.

`run` receives a `ZGameRunArgs` with the mounted file system, the render context, the session's service function and the game arguments, and does, in this order:

1. keeps the arguments, which `x1_session` hands to the rest of the code in `port/`
2. reads the setting `game.x1.debug.menus`, so that a game argument can override it for this run
3. reads the game arguments with `x1_boot_read_arguments` (see [game arguments](#game-arguments))
4. starts the run report with `x1_run_report_start`
5. hands the file system to the game's file layer with `x1_files_set_system`
6. mounts the game text with `x1_text_mount`
7. takes the snapshot of the overlays' data with `x1_overlay_init`
8. sets a break of the script debugger when the program was asked for one
9. calls the game's entry point `x1_main`, which returns when the game threads stop, and returns their exit reason

Step 6 must come before step 7. The game's tables hold text cells that the text tables fill in, and in the overlays those cells are part of the initial data that every load restores. The text must be in place before the snapshot is taken. The program writes the run report itself after `run` returns.

## Start-up of the game logic

`x1_main` (`src/main/control_entry.c`) keeps `argc` and `argv`, shows the boot display, calls `x1_InitializeSystem`, creates the threads with `x1_xglThreadInitial` and runs them with `x1_xglThreadRotate`. The original never returned from the rotation. Here it returns when the threads were asked to exit, and `run` returns after it.

`x1_InitializeSystem` first gives the work area its memory (see [game memory](#game-memory)), then initialises the modules of the system library in the original's order: sound, files, pad, memory card, tasks, transfers, geometry, render, font, movies and menus. On the console this step also restarted the second processor, loaded its driver modules, installed a power-off handler and set up the two display list buffers. None of that has a counterpart. The devices belong to the base, the sound driver is part of the program, and drawing goes into the frame of the render services.

## The four threads

The game logic is written as four system threads that hand control to each other in a fixed rotation: the renderer, the file service, the studio and the control thread. Each runs a loop and calls `x1_xglSleep` when its work for the round is done, which passes control to the next thread. For the game, `x1_xglSleep` means "wait for the next frame".

`src/main/xgl_thread.c` builds them on the cooperative threads of the base's runtime ([threads, clock and float mode](../base/runtime.md)). A cooperative thread has its own stack but runs only when the one before it yields, so the four never run at the same time and the game logic needs no locks, as on the console. `x1_xglThreadInitial` calls `zrt_coop_create` with the four entries. `x1_xglThreadRotate` runs them with `zrt_coop_run` until an exit is requested and keeps the exit reason. `x1_xglSleep` is `zrt_coop_yield`.

| Thread | Entry | Work each round |
| --- | --- | --- |
| Renderer | `x1_xglRenderEntry` (`src/main/xgl_render.c`) | The render step that finishes the frame and paces the game (see [rendering](rendering.md)), the sound packet, the pad read |
| File service | `x1_xglCdControlThread` (`src/main/xgl_cd.c`) | Polls the asynchronous read in progress, starts the next queued one, refills streams (see [files and resources](files-and-resources.md)) |
| Studio | `x1_xglStudioEntry` (`src/main/xgl_studio.c`) | Moves the cameras of the studios, the game's sets of a camera and its lights, unless `x1_StudioEntrySkip` is set |
| Control | `x1_ControlEntry` (`src/main/control_entry.c`) | The game itself: logos, title, the play session, minigames |

Between two rounds the runtime runs the main turn, `x1_session_main_turn` of `port/x1_module.c`, on the thread that runs the others. It is the program's moment in each round. It lets the run report see the frame, calls the session's service function, which handles window events, input and the debug panels, runs the waiting debug actions that may run at any frame, at a moment when every game thread is stopped at its yield, and lets the pick tool know whether it wants the owners of the next frames' draws. When the service reports that the user asked to quit, the turn requests the threads to exit with `Z_EXIT_QUIT`. `xgl_thread.c` refers to `x1_session_main_turn` weakly, so a test that drives the threads without a session needs none.

The runtime's threads set the console's float mode when they start (`zrt_float_mode_enter`): results are rounded toward zero and tiny values are flushed to zero. See [math](math.md).

```mermaid
flowchart LR
    R["Renderer: render step, sound, pad"] --> F["File service: reads and streams"]
    F --> S["Studio: cameras"]
    S --> C["Control: the game"]
    C --> M["Main turn: report, window events, input, debug actions"]
    M --> R
```

## The logic frame

One round of the four threads is one logic frame, one step of the game. The renderer opens each round with the render step, which finishes the frame that the other threads drew into during the round before, waits on the base's frame clock and hands the frame over. The wait sets the pace: a frame lasts two display fields of the console's video, so the game runs about 30 logic frames per second, or one field when the game sets its 60-frame flag. The details of the wait and the order of the layers are on the [rendering](rendering.md) page.

The frame being drawn is a `ZrFrame` of the render services ([rendering in the base](../base/render.md)). `include/x1_frame.h` and `port/x1_frame.c` keep the current one.

| Function | Purpose |
| --- | --- |
| `x1_frame_current` | The frame that drawing code adds to. Begins one with `zr_frame_begin` when none is open |
| `x1_frame_set_clear` | The clear every new frame starts with (colour, depth, both or neither). It is recorded first, so everything drawn later lies on top |
| `x1_frame_flip` | Submits the frame with `zr_frame_submit`, counts it and begins the next. When the session has a frame limit and it is reached, requests the threads to exit |
| `x1_frame_flips` | Frames handed over so far |
| `x1_frame_session`, `x1_frame_session_set` | The session the frame code draws for, which a test can set without the module's `run` |

`x1_frame_flip` is the only place where a picture leaves the game. From there the base's render thread draws and presents it, which is a thread of the program and not one of the four game threads. The header also names capture slots, copies of the picture that drawing code takes and draws from later: `X1_FRAME_CAPTURE_FLIP` stands for the console's third picture buffer, which kept a finished picture for cross-fades, and the others belong to the Gnosis filter, the field's screen effects and the menus' print module.

## Frames shorter than a logic frame

With `video.frame_rate` above the game's own rate, a round of the four threads is a rendered frame that lasts a part of a logic frame ([the step service](../base/runtime.md#the-step-service)). `src/main/xgl_thread.c` holds the game's side of it.

| Name | Meaning |
| --- | --- |
| `x1_xglSleep` | Ends a whole logic frame. Every loop that knows nothing of the step service sleeps with it and runs as at the original rate |
| `x1_xglSleepFrame` | Ends a frame of pieces, for a loop that advances by them |
| `x1_xglStepPieces` | The one or two pieces of the frame that begins |
| `x1_Step` | The piece being advanced: its length `dt` and whether a logic frame starts with it (`tick`) |
| `x1_StepPhase` | The moment the piece begins at, in logic frames since the logic frame's start |
| `x1_StepSince` | How long ago the piece before began: the time between two poses |
| `x1_StepFrameDt` | The length of the frame being drawn |
| `x1_StepDrawTick` | 1 while the frame being drawn holds the start of a logic frame |
| `x1_xglStepRound` | Called at the program's turn: decides how long the frame of the next round lasts, from the rate, or from what the frame before took when that one was late |

The render thread waits the rate's period instead of two fields, the file and studio threads work on the rounds that start a logic frame, and the program latches the pads for those rounds. A run limit (`--frames`) counts logic frames, so a run lasts the same game time at every rate.

A loop is converted by taking its pieces, running its code of once per logic frame on the piece that starts one, in the original order, drawing once per rendered frame and sleeping with `x1_xglSleepFrame`. The field loop `x1_Game` (`src/main/game.c`) is the model, and the battle loop `x1_battleProc` follows it. What happens on the pieces:

- **Poses.** The motion clocks stay the logic's. `x1_ACT_stepMotion(reached)` produces each actor's pose again for the part of the logic frame that the picture shows, read from the motion on its way from the logic frame before (`ACT_poseMoment` in `src/main/act_2.c`). A motion that just began shows its first pose for that logic frame, as the original's blend from the pose before does.
- **Hair and coats** are solved once per logic frame, on the pose and the turn that the logic frame ends with, as in the original (`ACT_produceLogicPose` in `src/main/act_2.c`). Every joint of a chain is kept relative to the chain's base on the last two logic frames (`ExHairRecord`), and a picture shows it part of the way between the two, on the base as the picture has it (`src/main/exm_1.c`). At a logic frame's end the hair is the original's. Head and eye turns advance by the time since the pose before.
- **Cuts.** An actor that a script puts elsewhere, and a motion whose clock a script sets further on, show the logic frame's own pose at once with their hair, and do not travel through what lies between. A move longer than the jump limit is such a placement, and so is a sudden one out of rest (`stepPlaced` in `src/main/field_step.c`). After a placement the actor counts as at rest, but a move that goes on the way of the placement is a step: a carry that sets off at full speed cuts on its first logic frame only. So is a move that a map unit going on its own way makes with the actor in the same logic frame: an actor put onto a moving lift does not cut again when the lift carries it on.
- **The player** takes its own step on every piece (`PlayerSteer`, `PlayerAdvance` in `src/main/look_at_player.c`): the stick as it is then, the velocity, the collisions with the ground, the map units and other actors, the fall and the turn. Until the ground check its velocity is the way of the piece, because the pushes out of units and actors take it back from the position. The choice of motion, the ground effects, the ladders and the triggers stay with the logic frame.
- **A held player.** While a script holds the player (`Runtime.setPlayerControl(false)`, a talk, the scene's `player_lock`), no piece reads the stick, so the player takes the logic frame's whole step at its move, as the original does, and the picture and the field camera show it along that step like the other movers (`PlayerWholeStep` in `src/main/look_at_player.c`). A hold that comes after the move leaves the remaining pieces of that logic frame as they are, unless a script has also moved her, as on the cf1820 lift's arrival rides: then they take no step, and the rest of her last step's fall, fall speed and turn is added at once to the values that the script left alone (`PlayerEndStep`).
- **Other movers** (script sequences, non-player characters, enemies, map units, battle units) run their whole step on the logic frame, and the picture advances along that step on every piece (`src/main/field_step.c`). The logic reads the original's positions.
- **Cameras.** The field camera follows the position that the picture shows. The event camera and the time chart sample between the values of two logic frames. The battle camera evaluates its eased moves for the part reached.
- **Effects, fades and layers that feed the picture back** run their logic on the logic frame, show particles and levels at the part reached, and convert the factor of a feedback draw to the frame's length.
- **What the logic frame draws.** Text and windows printed through the font module are kept by `x1_xglFontTickEnd` and drawn again on the frames that start no logic frame. The radar has its own repeat.
- **Map parts.** Doors, lifts, the drill, elevators, breakable parts and traps are parts of the map model. Their matrices are written again for the shown transform on every piece (`x1_MapPartsShow` and the calls of `FieldMapPartsShow` in `src/main/game.c`), and the item box draws its lid at the part reached.
- **Values that scripts write.** The record of a logic frame begins before the scripts run, so what a script moves is shown along the frame. A value that only the draw reads (the camera's place, turn and field of view, the fog, the studio light, point lights, pixel alpha, filter values, the map and clear colours, the movie's alpha) is shown from its value before to its value after when the script wrote it in two logic frames in a row and by a small step (`x1_FieldStepScript` and its variants in `src/main/field_step.c`). Any other write is a cut and shows at once. The logical value is back before the scripts run again.
- **The battle** places particles, trails with their heads and tails, the scripted effect objects, the unit fades, the camera shake, the interface values and its text windows at the part reached on every piece (the windows' own logic prints nothing while it is held back by `x1_xglFontQueueMute`, neither text nor the frames that `x1_endPrintExtFuncPack` lists), and the result screen draws its slides and fade between logic frames (`src/ov01/entry_first_init.c`).
- **Menus, the shop, the save screen and the terminal** run as loops of passes (`include/main/step_loop.h`): a pass is one logic frame of the page, and on the frames between two passes the page runs again as a draw run that changes no state and draws what moves at the part reached. A press runs the next pass at once.
- **The minigames.** The robot battle (overlay 12) runs its logic once per logic frame and places actors, camera, particles and the display for each picture, with the camera one logic frame behind the actors as the original picture has it. The card game (overlay 10) records what each pass draws and replays it between passes with every model between its places (`src/ov10/card_show.c`). The casino (overlay 11) uses passes with draw runs.
- **What stays at the logic rate.** Text that appears letter by letter, blinks, sprite animations by frames, counters of whole numbers and the full screen movies have no value in between.
- **Pads.** `x1_PadData` changes once per logic frame and also carries a press made and let go between two of them. `x1_PadFrame` is read on every rendered frame.

A picture shows the state at the end of its last piece. With a piece of a whole logic frame every expression is the original's: products by 1.0, helpers that return the original constant, and branches on the length where an expression would otherwise change.

`port/x1_step_audit.c` holds the developer's checks. `X1_STEP_FREEZE=1` lets no time go by on the pieces that start no logic frame, so those frames must repeat the picture and the joint matrices before them, and the last picture of a run must be the original rate's. `X1_STEP_AUDIT` produces poses with no time gone by and compares the actor records and the game memory (1 and 2), or reports the largest joint move of every drawn frame (3). `X1_STEP_DELAY_MS` adds a delay to every frame, to stand in for a display that shows fewer pictures than the rate asks for. The program's `--picture-hashes FILE` writes a line per frame with the frames drawn, the logic frames and the picture's hash.

## Pictures wider than the original

With `video.aspect` at a wide shape the game draws a picture of the same lines and more columns (`x1_frame_picture_width`, `x1_frame_picture_extend` in `include/x1_frame.h`). The render module gives the cameras the picture's width in place of the 512 of its resolution row, so the projection, the view volume and the game's own culling cover the wider view. The dots of a pixel stay those of the 512 row: the pixels keep their shape. The game's tests of what is in view use the wide view. The width is read from the frame being built, and when it changes between two frames (the option changed while the game runs) the render module gives every studio camera the new width before the frame's cameras move. A screen that placed a hidden window from the old width keeps that place until it sets it again.

Passes that cover the screen (the fades, the defocus layers, the copies of the picture in battle, the encounter effect, the map change, the event backgrounds) are drawn over the whole width. Movies and still pictures keep their shape in the middle with black at the sides. What the game reads back of its picture for itself is the middle.

The interface keeps its coordinates and sizes. The code of each element says where it belongs with `x1_frame_anchor_set` before it draws or prints and sets the middle again after. Text and the widgets queued through the font module keep the anchor of the moment they were queued. Windows that wait off a side of the screen either take that side's anchor or have their hidden place moved out by the extension, so they are not seen at the sides. A camera's window inside an interface element is in the coordinates of the wide picture (`x1_frame_anchor_shift`). A picture that lies across the whole screen and holds elements of both sides (the boards of the robot game's interface) is drawn by parts, each a rectangle of the picture with its own anchor (`x1_XrgPaint2DDrawParts`). The title panel of each menu page lies at the left edge, as the original screen's edge cut its end.

The walls of the menu's backdrop are projected by a camera of the picture's width. In a wider picture the outer end of each wall runs further in proportion, as far as it keeps a place in the drawing space, and the first and the last row are drawn again as rows beyond them, because the rows lie at an angle and the original count covers the corners of the original picture only.

## The control thread and where the title leads

`x1_ControlEntry` loads the boot sound banks, waits until their waves are in sound memory, turns the display on and loads overlay 2. Then it takes one of four ways in:

- a start scene was asked for (`x1_boot_take_start_scene`): it prepares the state as the title's New Game does (`x1_TitleGameInit`), puts in the party of the developers' battle test (`x1_PartyDataInit2`) while keeping the leader of New Game, which the field needs, sets the event id and the entrance, loads overlay 1 and calls `x1_Game`
- a minigame was asked for (`x1_boot_take_minigame`): it prepares the state of New Game and calls the minigame's entry after loading its overlay
- a sound was asked for (`x1_boot_take_sound_probe`): it plays that one sound alone for a recording of the mixer
- otherwise the logo movies (`x1_LogoFirst`)

After that it loops for ever. It loads overlay 2, takes either the test program asked for with `test=` (once) or the result of the title screen `x1_Title`, looks the result up with `x1_title_destination`, loads the destination's overlay and calls its entry. A result without an entry shows the title again. After each return it checks the work area and counts the end of a session (`x1_boot_note_session_end`).

The title returns a value of `X1TitleSelection` (`include/x1_boot.h`). On the console it returned one word with the overlay number in its top byte and the entry address in the low 24 bits. Here `port/x1_boot.c` holds the table that gives each value an overlay, an entry and a name for the log:

| Value | Overlay | Entry |
| --- | --- | --- |
| `X1_TITLE_SELECT_NONE` | 2 | None: the title shows again |
| `X1_TITLE_SELECT_GAME` | 1 | `x1_Game`, the play session |
| `X1_TITLE_SELECT_LOGO` | 2 | `x1_Logo`, the logo movies after the title's timeout |
| `X1_TITLE_SELECT_TEST + index` | From the table | One of the 21 slots of the developers' table of test programs |

The title can return one of the test programs, and `test=` asks for one directly. Their entries are weak references, so a test executable that links only some of the game's libraries has null entries, and choosing such a slot logs that the program is not present. Three slots are empty, and five named development overlays (80 and 99) that the disc does not hold. Two programs of overlay 99 have their code in the main unit and run with overlay 2 current, because there is no overlay 99 to load. See [debug tools of Episode I](debug-tools.md).

## Game memory

The console had no general heap. The game divided its memory by convention: a work area handed out by the bump pointer `WorkEnd` and never given back while a mode lasted, a resource area for the current scene, the overlay slot, and buffers at fixed addresses that each mode reused in its own way. In the module every buffer is an allocation of the base's game memory ([game memory](../base/memory.md)) in a scope whose lifetime matches the use. A scope is a group of allocations freed together, of one of the base's kinds: process, session, scene, screen or overlay. The program reserves the game range before the module runs (`zmem_reserve` in `app/session.cpp`). Memory is zero when it is handed out.

The work area. `x1_InitializeSystem` opens the session scope `x1 work area` and allocates `WORK_AREA_SIZE` (0x180000 bytes, the console's span from the start of the work area to its first packet buffer) plus `WORK_AREA_OVERRUN_SIZE` (0x400000 bytes), aligned to 64, and points `x1_WorkEnd` at it. The extra span exists because some developer test programs move `WorkEnd` on and never back. On the console such an overrun ran into packet buffer memory that held nothing lasting. Here it lands in the extra span instead of in the next block of game memory. After a destination returns, `workAreaCheck` reports the first time `WorkEnd` passed the end of the console's area as entry B2 of the defect register (see [options and the defect register](options-and-defects.md)).

The other scopes the game opens, by kind:

| Kind | Scopes (tag) | Opened in |
| --- | --- | --- |
| Process | `x1 model library`, `x1 effect pool`, `x1 sound driver` | `port/x1_nml.c`, `port/x1_effect.c`, `port/x1_sound_hw.c` |
| Session | `x1 work area`, `x1 script machine`, `x1 uwamono resident objects`, `x1 battle files`, `x1 uml pages`, `effect viewer`, the test programs' scopes | `src/main/control_entry.c`, `port/x1_script_mem.c`, `src/main/init_uwamono_sys.c`, `src/ov01/data_unit_org_get.c`, `src/ov02/tya_uml.c`, `src/main/set_path.c` |
| Scene | `x1 resources` | `port/x1_resource.c`, see [files and resources](files-and-resources.md) |
| Screen | `title picture`, `game over picture`, `display setting picture`, `uml pictures`, `x1 card sound file`, `x1 card effect bank`, `x1 casino file` | The screen's own file, closed when the screen ends |
| Overlay | `x1 overlay N`, `x1 battle sound`, `x1 battle think`, `x1 card files` | `port/x1_overlay.c`, `src/ov01/snd.c`, `src/ov01/cmd.c`, `port/x1_card_files.c` |

The linear allocators of the script heap (`port/x1_script_mem.c`) and of the model library's frame records (`port/x1_nml.c`) live inside their scopes.

## Code overlays in one program

Every code overlay is a static library linked into the program. Its functions are always present at fixed host addresses, so the code itself needs no loading. What needs care is the data. On the console a load wrote the overlay's initialised data from the file and cleared its zero-initialised data, so every entry into a mode started from the same data. The module reproduces that behaviour and does nothing beyond it.

### Data sections and the snapshot

Every file of an overlay library is compiled with `X1_OVERLAY=<number>` and the forced header `include/x1_overlay_sections.h`. That header uses `#pragma clang section` to put all writable data of the file, initialised and zero-initialised, at file scope and inside functions, into two sections of the overlay's own, `x1ovNNd` and `x1ovNNb`. The linker gives the bounds of the sections, and the way it does differs by platform:

- On ELF systems (Linux) the bounds are the symbols `__start_x1ovNNd` and `__stop_x1ovNNd` that the linker makes for any section whose name is a C identifier. They are declared weak, so an overlay with no file in a program has empty bounds.
- On Apple systems the sections live in the `__DATA` segment, and the bounds are the linker's `section$start` and `section$end` symbols.
- On Windows the object format has no such symbols. Marker variables placed in the sections `x1ovNNd$a` and `x1ovNNd$z` bracket the data, because the linker orders sections of the same name by the text after the `$`.

The following picture shows what one overlay's data looks like in the program and what the snapshot holds.

```text
program data                                   heap
+--------------------------------+             +-----------------------+
| main unit data (never reset)   |             | snapshot of x1ov01d   |
+--------------------------------+   copied    | (taken once, at start)|
| x1ov01d  initialised data      | <---------- +-----------------------+
+--------------------------------+   on load
| x1ov01b  zero-initialised data |   cleared on load
+--------------------------------+
| x1ov02d / x1ov02b ...          |
+--------------------------------+
```

`x1_overlay_init` copies the initialised section of every overlay into a snapshot once, before any game logic runs, and makes overlay 2 current, as on the console, where overlay 2 came with the boot program. `x1_overlay_load(n)` does nothing when `n` is current. Otherwise it:

1. closes the memory scope of the overlay that was current, if it opened one
2. copies the snapshot back over overlay `n`'s initialised section and clears its zero-initialised section
3. fills the text cells of the overlay's tables again (`x1_text_fill_range`)
4. counts the load and, while tracking is on, keeps a copy of the data as the load left it
5. makes `n` current

An overlay that is left keeps its bytes until it is loaded again. The main unit's data is never reset, as on the console, where the main program was never read again. Under the address sanitizer the copies run in functions marked `no_sanitize("address")`, because a section holds many objects with poisoned guards between them and the copy crosses them on purpose.

The game's own call for a load is `x1_xglCdLoadOverlay` in `src/main/xgl_cd.c`, which on the console read the overlay's file from the disc. It keeps its own note of the loaded overlay and calls `x1_overlay_load` when the number differs. `x1_xglCdInitial` marks overlay 2 as loaded.

### Calls into an overlay

The main unit calls functions of the overlays, and on the console it did so by fixed addresses inside the shared range, and it trusted that the right overlay was loaded. In the module such a call names the function and goes through the macro of the forced header, `X1_OVERLAY_CALL(n, function)(...)`. The macro first calls `x1_overlay_expect(n)`, then the function. When another overlay is current, `x1_overlay_expect` reports an invariant failure (`zdbg_assert_fail`), because on the console the call would have run whatever code lay at that address. The call itself still happens, so a run with such a defect goes on and the report names it. `x1_overlay_current` gives the current number.

### Memory of an overlay

Some overlays used memory outside their slot without asking: heaps and buffers at fixed addresses of upper memory that the field reloaded afterwards. `x1_overlay_scope(n)` opens, on first use, a scope of kind overlay for such memory. When another overlay is loaded over `n`, the scope is closed and everything in it is freed, and the next load of `n` starts with data that points at none of it. The shooting game's heaps (`src/ov12/rg_heap.c`) use it. Code that registered twins or other records for bytes in such memory takes them back before the overlay returns.

### Functions for tests and panels

| Function | Purpose |
| --- | --- |
| `x1_overlay_sizes` | Bytes of initialised and zero-initialised data of an overlay |
| `x1_overlay_track_loads` | Turns on keeping a copy of each load's result |
| `x1_overlay_changed_bytes` | Bytes that differ now from the copy of the last tracked load, with the offset of the first, or -1 without a tracked load |
| `x1_overlay_load_count` | Loads that restored the overlay since the start |

They answer one question about an overlay: after a round trip into a mode and back, does its data still look as a fresh load leaves it?

## Game arguments

A game argument is a `KEY=VALUE` given to the program with `--game-arg`, passed to the module in `ZGameRunArgs`. `x1_boot_read_arguments` (`port/x1_boot.c`) reads them before the game starts. An unknown key or a bad value is logged and ignored. The text that `--help` prints for them is `argument_help` in `port/x1_module.c`. Most of them exist for automated runs, which [automated runs of Episode I](automated-runs.md) describes with their report sections.

| Argument | Effect |
| --- | --- |
| `scene=ID[,ENTRANCE]` | Starts the play session in a scene instead of the logos and the title. ID is a scene resource script name, `cfNNNN` (a field place) or `evNNNN` (a cutscene), or the event id as a number. ENTRANCE is the entrance of a field place, 0 to 0x7FFF, 0 by default, or -1 to keep the stored entrance as the developers' debug menu does. The state is that of New Game with the party of the developers' battle tests |
| `terminal=1` | Opens the terminal screens through the main menu the first time the field accepts the menu button. Starts in `cf0210` when no scene is given. See [terminal, mail and database](terminal.md) |
| `minigame=12\|13\|14` | Starts a minigame on the state of New Game: 12 the shooting game (overlay 12), 13 the card game (overlay 10), 14 the casino (overlay 11). The title follows when it returns. A `scene=` takes precedence |
| `battle=THINK.SET[,KEY=VALUE...]` | Starts a battle definition, the monster set SET of the think file THINK, the first time the field gives the player control. Starts in `cf2130` when no scene is given. The keys are `map`, `encount`, `event`, `party`, `turns`, `quit`, `switches`, `kit`, `level` and `pilot`. See [battle](battle.md) |
| `effect=LIST[,KEY=VALUE...]` | With `battle=`, plays battle effects or techniques one after another inside that battle through the game's own effect calls. See [effects](effects.md) |
| `sound=SPEC` | Plays one sound effect, music sequence, stream or movie sound alone in place of the logos and the title, or a sweep of a whole bank, for a recording of the mixer. See [sound](sound.md) |
| `end=1[,stall=N,settle=N]` | With `--report`, ends the program when the event of the scene ends and says in the report how it ended |
| `debug=1\|0` | Switches the developers' debug tools on or off for this run, overriding the setting `game.x1.debug.menus` |
| `test=NAME\|INDEX` | Runs a developers' test program in place of the first title screen, by name or slot 0 to 20, and switches the font's debug print on |

`terminal=1` and `battle=` both start from a scene. When no `scene=` is given, each picks a field place where the player has control early: `cf0210`, the game's first field, for the terminal, and `cf2130`, a town where the player has control from the first frame of a New Game state, for a battle.

## Replacements for the runtime library

`engine/support/zgs_compat.c` defines what the forced header `x1_port.h` redirects to (see [Episode I](README.md#the-forced-header)).

- `zgs_printf` and `zgs_puts` format into a buffer and write whole lines to the log channel `game` at level info. A piece of a line is held until its line ends.
- `zgs_rand` and `zgs_srand`, and the double precision helpers, are described on the [math](math.md) page.
- `zgs_strcasecmp` compares without regard to ASCII case.

`port/x1_data.c` defines data that the game logic declares but no file of it defines. It holds `x1_PadData`, the two controller records owned by the pad module.

## Limits

- The main unit's static data is not reset when the title starts a new play session, as on the console, where the main program was never read again.
- No check bounds an overlay's data to the size of the console's overlay slot.

## How it is checked

Tests with small fixture overlays check the snapshot, the restore of initialised data, the clearing of zero data and the restart of function-scope statics, and that the four threads take turns in order. Against the user's converted data, a test boots the game through the logos and the title into the play session, and another enters each overlay from the field many times and compares its data, memory scopes, twins and voices after every round. See [automated checks](../guide/checks.md).
