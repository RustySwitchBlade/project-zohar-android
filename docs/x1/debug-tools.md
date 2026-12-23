# Debug tools of Episode I

Two sets of debug tools serve Episode I, and they come from different places. The first set is inside the game itself: the developers left a field debug menu, a script debug menu with event tools and light and wind editors, debug pages and a table of test programs in the game's program. The released game has no way into any of them. The game module keeps them and opens them through a setting and a game argument, and can show their Japanese labels in English.

The second set is what the game module adds to the program's debug panels, the windows shown with F1 (the code calls them the overlay: `zdbg_overlay`, the option `--overlay`). The base provides the panels, the registry of actions, world drawing, the free camera, picking and the problems hub for every game. The game module fills them with what is specific to Episode I: panels that read the game's records, tester panels and actions that move the game to a place, a battle or a state without playing to it, layers that draw the game's invisible data into the 3D view, a lighting panel, the scopes that let the free camera draw the game's world, descriptions for picked pixels, and detectors that notice when something looks wrong.

The shared mechanisms are described in [Debug panels (zdbg)](../base/debug.md), [World drawing, free camera, picking and render views](../base/debug-world-tools.md) and [Problems, detectors, stand-ins and the run report](../base/problems-and-reports.md). A tour for someone who uses the tools is in [Debug tools](../guide/debug-tools.md).

[← Back to the index](README.md)

## Part 1: the game's own developer tools

### How they are opened

The setting `game.x1.debug.menus` (false by default) opens the developer tools for every session. The game argument `debug=1` opens them for one run, and `debug=0` closes them for one run even when the setting is on. The game module reads the setting first when a session starts and the game arguments after it (`run` in `games/x1/port/x1_module.c`), so the argument wins. Both end in `x1_debug_tools_set_enabled` (`games/x1/port/x1_debug_tools.c`), which does two things:

- It switches on the font's debug print (`x1_xglFontDebugPrintEnable` in `src/main/xgl_font.c`). The developer screens draw their text with `xglFontDebugPrintf`, which queues text only while that switch is on. In the released game it was off, so even reachable debug text stayed invisible.
- It lets the field open the debug menus. `x1_GameDebugEntry` in `src/main/game_debug_menu.c` runs first in the field loop's menu check. It acts only when the field would let Start open the pause screen: no script holds the player, a character is under control, no window is open, no scene change and no conversation is under way.

| Button | What opens |
| --- | --- |
| Select, released with no other button held | The field debug menu, game mode 8. The next release of Select leaves it |
| R3 | The script debug menu, run as a task of the field's scheduler |

These are the developers' tools. They change the game state freely and can break a play session.

The setting `game.x1.debug.english` (false by default, applies at once) shows the labels of all these tools in English. It is described under [English labels](#english-labels) below.

### The field debug menu

`x1_GameDebugMenu` runs once per frame in mode 8. L1 and R1 change the page.

| Page | Function | What it shows and does |
| --- | --- | --- |
| Menu | `PauseMenuPage3` | Actions and folders: change the map, change the leader, run a battle, snapshot, folders of models, maps and scenes, run a field place or an event, the scan line setting. Up and Down move, Left and Right change a value, Circle runs the row |
| Resources | `PauseMenuPage0` | The end of the work area and the resources held by the first 16 actors. Cross writes the resource list |
| Flags | `PauseMenuPage2` | Switches such as the field camera switch, model number tags, the snapshot credit and quality, and the visibility of each map unit |
| Objects | `x1_PauseMenuPageUwamono` (`pause_menu_page_uwamono.c`) | The field objects, with the event item and treasure lists |
| Enemy | `x1_PauseMenuPageEnemy` (`pause_menu_page_enemy.c`) | One field enemy, chosen by number |
| Party | `x1_PauseMenuPagePartyDebug` (`endou_test.c`) | Party pages: members who joined, locked members, the attack line, the robot weapons |

Several rows accept values the game has no data for: a leader number past the leaders' tables, a model number past the tables of 64 actors and map units, a map number without a map, an enemy page entry for an actor that is not an enemy. On the console those rows read and wrote whatever lay behind the tables. The game module refuses such a value or shows an empty record, and behaves as before for every value that has data (entry B13 of the defect register).

### The script debug menu

R3 opens `x1_SCRIPT_debugMenu` (`src/main/script.c`), a list menu of the system library with three items:

- **Tool** enters game mode 7, the event tools.
- **Light** runs the light editor.
- **Wind** runs the wind editor of the hair and cloth motion.

The tools are in `src/main/db_light_write.c`: a 3D cursor with camera modes, a browser of map parts, the two editors and a set of debug primitives (line strips, line pairs, a triangle strip). On the console those primitives were appended as drawing commands to the frame's command list. The game module draws each one through the 2D interface of the frame at the moment the tool draws it, with the same vertices and colours.

The script debug menu also has file dialogs, which in the development build listed and loaded scripts from the developers' machine. In the released game the dialog's browser and its resource arena were never set up, and the first frame of the dialog wrote through address 0. The game module gives the dialog a browser of its own and an arena of 64 KiB, and lists the developers' script folder through the file system. The packs do not hold that folder, so the list is empty and nothing runs, but an override that provides the folder fills it (entry B12).

### Test programs

The title screen of the game holds a table of test programs. Each entry names a code overlay and an entry function. The released title never chooses one. `games/x1/port/x1_boot.c` decodes the table, and the game argument `test=NAME` or `test=INDEX` (0 to 20, decimal or with `0x`) runs one in place of the first title screen. When the program returns, the title follows. The argument also switches the font's debug print on. A name or index that is not in the table is logged and ignored.

| Index | Name | What it runs |
| --- | --- | --- |
| 1 | `YajimaTest` | Fonts, page display, hard disk, memory card, keyword database, the movie player, the texture set decoder (`src/main/yajima_test.c`) |
| 2 | `YmineTest` | The card game (code overlay 10) |
| 3 | `YtachiTest` | A call into a development overlay that the disc does not hold. A handler logs that there is nothing to call |
| 4 | `TanakaTest` | The casino (code overlay 11) |
| 5 | `YamamotoTest` | The battle configuration screen and the battle test loop (`src/ov01/yamamoto_test.c`, `debug_entry.c`) |
| 6 | `EndouTest` | The settlement screen, event texts, message windows, numbers and sprites, menu models, the load and save screens, textures, picture decoding, battle windows, models, shops (`src/main/endou_test.c`) |
| 7 | `KarakamaTest` | A field scene with a test actor, a texture in four pixel formats, sound effects by number |
| 9 | `YosikawaTest` | A menu of hair, wind and collision tests |
| 11 | `SimajiriTest` | An effect viewer (`src/main/set_path.c`) |
| 13 | `NisimoriTest` | A title of the A.G.W.S. battle game until Select and Start are held |
| 8, 10, 12 | `MatumotoTest`, `ItaiTest`, `MatuzawaTest` | Nothing useful: empty, or a cleared screen that waits for ever |
| 0, 14 to 20 | | Empty slots, or entries of development overlays the disc does not hold. They log that the program is not present |

The entries are weak references, so a test executable that links only part of the game leaves the missing ones null, and the table turns a null entry into the "not present" message. The program links every game library whole, so all are there. `games/x1/port/x1_pending.c` holds the last two stand-ins (a stand-in is a placeholder function that counts its calls for the run report): the casino's entry and the battle configuration screen, for tests that do not link those overlays. It also holds the handler that `YtachiTest` calls.

Some test programs move the end of the game's work area forward and never back, past its end. The game module gives the work area 4 MiB more and reports the first pass as a limit (entry B2).

### English labels

The developer tools print Japanese labels. With the setting `game.x1.debug.english` on, the font's print functions, the debug cursor, the menu windows and the message windows look each text up in a compiled-in table of English labels (`games/x1/port/x1_debug_text.c`) and print the English instead, with the same values in the same places. The table and how it is made are described in [Text](text.md). The setting changes nothing else.

## Part 2: what the module adds to the debug panels

### Registration

The program calls the module's `register_debug` hook, `x1_debug_register` in `games/x1/port/x1_debug_content.c`, once per session. It registers each part in turn: the developer panels, the actions and tester panels, the detectors, the world layers, the lighting panel, the free camera's game side and the picking descriptions. It also adds panels to two of the program's layouts, the named arrangements of panels that the Layout menu of the debug panels offers: the three script panels to "scripts", and the "Where am I" panel and the world drawing to "tester".

Every panel and action declares an audience. Developer panels read the game's internals. Tester panels speak in the game's terms (places, party, items) and are meant for someone who tests by hand. Panels and actions that change the game carry the flag `ZDBG_CHANGES_GAME`, and the base allows them only with the setting `debug.tester_tools` on. The program option `--debug-action` passes that check, so automated runs can use them. The base page [Debug panels (zdbg)](../base/debug.md) explains audiences, flags and layouts.

The module also gives the program two sentences about the game. `x1_debug_where_text` says in one sentence where the play is (the scene, the mode, whether the player is in control), which problem reports and testers' notes include. `x1_debug_state_text` gives a short label of the game's state for the Performance panel and the statistics line, which logs each change of that label with its time.

### Developer panels

| Panel | What it shows |
| --- | --- |
| Script threads, Script debugger, Script native calls | The base's script panels, fed by the game's inspection table (`x1_script_debug_register_panels` in `x1_script_debug.c`): the script machine's threads and faults, a breakpoint with stop, resume and single step, the stopped thread's call stack, a listing of its bytecode and its slots, and a trace of native calls |
| Audio | The level of the mix, the streamed sounds, and what each of the sound chip's 48 voices plays |
| Event and flags | Where the game is (scene, map, entrance, mode, script class), a flag search, a page of flags, a bit field reader and the flag changes since the session started |
| Resource table | The game's table of 128 loaded resources (models, maps, motions, files): kind, id, size and file name |

A watch value, `x1.resource_slots`, warns when 90 % of the resource slots are in use. The program option `--script-break NAME` sets the script debugger's breakpoint from the command line, as `method` or `Class.method`. The script machine is described in [The script machine](script-machine.md) and the base's script panels in [Script bytecode and script inspection](../base/bytecode.md).

### Tester panels and actions

Each tester panel shows the game's records in plain words, and its buttons queue actions. An action is a named request with parameters, the same text that the console of the debug panels and the command line take, so anything a panel does can be scripted.

| Panel | What it does | Its actions |
| --- | --- | --- |
| Where am I | The place, the mode, the party, the story position and the play time in one sentence to copy into a report | |
| Travel | Goes to any field place or event scene at an entrance (-1 keeps the stored entrance), loads a standalone map, or launches any of the four minigames directly (`agws`, `card`, `casino`, `drill`) | `x1.travel`, `x1.travel_back`, `x1.map`, `x1.minigame` |
| Change the map | Loads any map of the game's map table into the scene that runs, as the original debug menu's Change map row does, and puts the player at an entrance. It is the only way to see the maps no scene loads: Miltia (MC_MIL01), the Uzuki house (MC_UZU01 to MC_UZU08), the U.M.N. rooms (MC_UMN01, MC_UMN02) and others. Maps without a collision file (most MC_EVE sets) show without a floor | `x1.map` |
| Battle | Starts a battle (a monster set of a think file) with chosen members and level, the configuration screen's switches and gifts, and the battle pilot. The field comes back when it ends | `x1.battle` |
| Party | Who has joined, the attack line, the leader | `x1.party_member`, `x1.party_attack`, `x1.party_leader` |
| Character | Level, experience, points, hit points and ether points | `x1.level`, `x1.experience`, `x1.points`, `x1.hp`, `x1.recover` |
| Money and items | The money and the item boxes | `x1.money`, `x1.give_item` |
| Play time | The play time the save screen shows | `x1.play_time` |
| Save anywhere | Opens the save screen where the player stands | `x1.save` |
| Equipment | A character's weapon and accessories | `x1.equip_weapon`, `x1.equip_accessory` |
| Ethers, skills and tech attacks | What a character has learned and set | `x1.learn`, `x1.set_ability` |
| A.G.W.S. | Which mechs the party owns, their parts and hit points | `x1.agws_own`, `x1.agws_part`, `x1.agws_hp` |
| Story flags | Flags by number, the scripts that read or write each, and the changes while the panel is open | `x1.flag`, `x1.flags_copy` |
| Events and movies | Plays any event scene or movie, and says how to get back | `x1.movie`, `x1.travel` |
| Collision display | Switches the game's own debug drawings: collision boxes, object information, shot lines, model number tags | `x1.display` |
| Sound test | Plays effects, voices and music by the game's numbers | `x1.sound_effect`, `x1.sound_voice`, `x1.sound_music`, `x1.sound_stop` |
| Text check | Every entry of the game's text tables with its control codes written out in words | |

The panels are in `games/x1/port/x1_debug_tester.c` and `x1_debug_tester2.c`, the actions in `x1_debug_actions.c` and `x1_debug_actions2.c`.

**Actions use the game's own functions.** Every change goes through the functions the game's menus, scripts or debug menu call for the same change: a travel through the jump the debug menu's "run a field place" row uses, a level through the settlement screen's level-up, items as the shop adds and removes them, a save through the save screen as a save point opens it. A value the game itself would refuse is refused with a sentence that says why ("the story does not let this member lead now"). The panels themselves only read.

**The field gate.** Most actions change records that the field is in the middle of using. They therefore wait for the field gate: the point in the field's frame where the field itself would let the pause screen or the main menu open, so no script holds the player, no window is open and nothing is loading. `game.c` calls `x1_debug_gate` there. While a request waits, the panel says what the game is doing instead ("an event is playing", "a battle is running"). An action that takes the frame (a travel, a battle, a new leader, the save screen) ends the field's frame at once. The sound test, the collision display and the lighting actions write plain records and run at any frame.

**From the command line.** `--debug-action LINE` queues an action, as the console takes it. `@N` first waits for logic frame N, `@ready` until the action can run. For example, `--debug-action "@ready x1.travel scene=cf0160 entrance=1"` goes to the drill map as soon as the field accepts it. The results go to the log channel `debug.action` and into the run report.

**Story flags and their scripts.** The Story flags panel says, for each flag, which scripts read and write it. `games/x1/port/x1_debug_flag_scripts.c` builds that list by scanning the bytecode of every script volume in the pack for calls of `Runtime.getFlags` and `Runtime.setFlags` whose bit and count are constants pushed just before the call. Calls with a computed bit or count are counted apart.

### The lighting panel

The tester panel "Lighting" (`games/x1/port/x1_debug_light.c`) shows the values that shape the look of a scene and changes them live:

| Section | What it edits | How the game writes it |
| --- | --- | --- |
| Scene lights | The ambient colour and three parallel lights, each with a colour and a direction, of the current studio | As the light editor and the scripts' light natives write them |
| Map colour and background | The colour the map is multiplied with, the clear colour | As the scripts' stage natives write them |
| Fog | Near, far, the fog amounts at both ends and the colour of the field camera in use | As the scripts' camera natives write them |
| Floor lights | The sixteen light sets a character takes while it stands on a lit floor area | As the scripts' floor light natives write them |
| Point lights | The point lights that are on | |
| Hair wind | The wind of the hair and cloth motion | As the scripts write it and the wind editor shows it |

Each change is an action (`x1.light`, `x1.floor_light`, `x1.map_color`, `x1.clear_color`, `x1.fog`, `x1.wind`), so it can be given from the console and the command line too. Before the first change of a kind in a scene the panel keeps a copy of that kind's values, and `x1.light_restore` writes the copies back. Scenes often set their lights again every frame. `x1_debug_light_frame`, called by the field and the battle before they draw, notices when the scene's own code wrote a value again after a change and says so, and for a kind the tester holds (`x1.light_hold`) it writes the tester's values again before each frame. `x1.light_text` copies the current values as actions or as script lines. While nothing was changed the frame call does nothing, so a session that does not use the panel runs exactly as before.

Fades, full-screen tints, the camera's depth blur and the colour filters of single characters are timed effects run by scripts. Changing them would change how the scene runs, so the panel leaves them alone.

### World layers

The base's world drawing draws lines, shapes and labels into the 3D view, and a game registers layers for it. The module's layers (`games/x1/port/x1_debug_world.c`) draw data the game uses but never shows. All of it is read from the game's own records while its threads are parked: the map's collision and layout file, the actor array, the field loop's state and the studio cameras. The destinations of exits come from the scene's script, read from the pack, never from the running script machine. Nothing here writes to the game.

| Layer | What it draws | Where |
| --- | --- | --- |
| Walk mesh | The triangles characters walk on, with their floor kind: script trigger, walk only, ladder, conveyor, height table, footstep effect, wall. Edges that stop a move in red | Field |
| Camera zones | The areas that choose the field camera, the zone of the camera in use more strongly | Field |
| Event triggers | Floor areas that run a script while the player stands on them, and event markers by shape and kind (crossing a line, a button at a line, in a circle or a square) | Field |
| Entrances and exits | The points where the player arrives, with their facing, and the triggers that leave for another place with their destination | Field |
| Characters and their collision | Every actor in use with its collision circle, facing, slot and id, coloured by kind | Field and battle |
| Ground of other characters, Ground of enemies | Walls and the territories characters and enemies keep to | Field |
| Footstep sounds | Ground materials that change the sound of the player's steps | Field |
| Floor lights | The areas where a character takes a floor light set | Field |
| Placement points | The points scene scripts put characters and effects on | Field |
| Lights | The scene's parallel lights as arrows, the ambient colour, point lights, the floor light of each character | Field and battle |
| Skeletons, Joint numbers | The joints of characters near the player, and their numbers | Field and battle |
| Scripts on characters | Over each character a script drives: the thread and what it waits for. Over the player: held or free | Field and battle |
| Battle units | Each unit with its slot, facing and position number, lines to its move target and its aim | Battle |
| Battle positions and camera | The places units stand on, and the battle camera's target | Battle |

The action `x1.world_label_range` limits labels to a distance from the player (in a battle, from the camera's target). Two developer actions write what each layer gives (`x1.world_measure`) and where an actor appears in the picture (`x1.actor_pixel`) to the log. The game's own collision drawings are a separate thing: the Collision display panel switches them, and their object labels need the developer tools' debug text.

### The free camera in the game's drawing

The base's free camera lets a tester fly a view through the game's world while the game goes on with its own camera underneath. The base keeps the controller (the pose, its movement, the input). The game module makes the game draw with that pose, and only draw: every model is still entered with the game camera, its view rule, its level of detail, its fog and its sort, so the game's state is the same with the free camera on or off.

It does so with drawing scopes. While the free camera is on, the passes that draw what was entered run between `x1_freecam_scope_begin` and `x1_freecam_scope_end` (`games/x1/port/x1_freecam.c`). Inside a scope, the studio camera getters of `src/main/xgl_studio.c` return a debug copy of studio 0's active camera instead of the camera itself. Outside a scope, everything sees the game camera: the game's logic, the camera's own update, scripts and effects that drive or read the camera. With the free camera off, a scope is one branch and a getter one comparison.

The scopes wrap these passes:

| Pass | Where |
| --- | --- |
| The 3D effects and the model library's flush | `src/main/xgl_render.c` |
| The 2D effects that are projected from the world | `src/main/sef.c` |
| The battle objects' cursors and numbers, which stand in the world | `src/ov01/entry_first_init.c` |

The field's and the battle's world passes, which enter the map, the actors and their shadows, run outside any scope. The flush then opens its views with the free camera's copy. That camera is not the one the entry's view rule ran for, so the scene renderer tests every block against the free camera's frustum, the blocks the rule left out included, and the flush sorts the alpha groups of the first window again from where the free camera stands (see [rendering](rendering.md#which-blocks-the-views-draw)). The face test, the billboards and the effects follow the drawn camera.

The debug copy is the game's own camera record, copied whole, with the position, rotation and field of view of the controller's pose, and moved with the game's own camera move. It therefore keeps the game camera's screen window and clip range, and every matrix and plane the drawing code reads comes out as the game would compute it for that pose. The copy is built once per frame, at the first scope after the frame was handed over. The camera move works on the game's matrix stack, which is saved and put back around it (`x1_freecam_game.c`). While the controller follows the game camera, the copy equals the game camera to the bit.

The copy keeps the id of the game camera in the camera record of its views, so the free camera taking the game camera's place, or giving it back, counts as a camera cut. The controller's switches reach the drawing code too: "no culling" marks the free camera's views to draw every block (`nml_model_set.c`), "no filters" leaves out screen filters such as motion trails and blurs, and "no fog" leaves out the fog.

What a reader should know about its limits:

- Only drawing changes. Everything the game decides from its camera stays with the game camera: which camera zone is active, what the scripts see, what the effects aim at.
- What the game decides at the entry follows the game camera: the level of detail, the fog, the sort, and the far-cull bit of each actor, which the game sets when the actor stands farther from the game camera than its cull distance and keeps until that camera jumps.
- What the game draws in screen space is not in a scope and does not move: windows and text, the global fade and the frame's final passes.
- The base refuses the free camera while an input recording is made or played, because it changes the picture.
- While the free camera is on, the keyboard can be left to the game, so the player can still be moved. That choice is the base's (see [World drawing, free camera, picking and render views](../base/debug-world-tools.md)).

### Picking

The base's pick tool tells what drew a pixel of the game picture. The renderer records, for each draw, its layer, and for a scene draw its item's key, and the game describes them.

The key names who entered the model: the model library builds it at every entry from the owner that the caller of the entry names just before it (`X1_KEY_OWNER`, `X1_KEY_OWNER_ACTOR`, `X1_KEY_OWNER_UNIT` of `include/x1_item_key.h`). The same key serves the base's pairing of items across frames, so it is built on every entry whether the tool is in use or not ([rendering](rendering.md#keys-of-model-entries) gives its layout). The owner's kind and number in the key say what the tool can name:

| Kind | Number |
| --- | --- |
| Actor | The actor's slot |
| Field map | |
| Map unit | The map unit's index |
| Battle stage map | |
| Battle effect object, model particle, effect library of the robot game | The particle's handle for a model particle |
| Menu | Main menu, enemy page, title, item |

2D draws carry a tag as well, set with `X1_PICK_TAG` (`games/x1/port/x1_pick.c`): the effect passes, the model library's screen passes, the frame's final passes, and draws the game handed to the model library to run in its flush. The tool shows a tag's description for draws of the scene layer. For the interface and the passes over the whole picture, the layer says what the draw is (see [rendering](rendering.md#layers-of-the-picture)). Tags are set only while the pick tool is in use. Otherwise each step is one test of `x1_pick_on`.

When a pixel is picked, `games/x1/port/x1_debug_pick.c` turns the key into words: an actor's description as the world layers give it, the map's name and number, a map unit's index, serial and position, the kind of effect or menu, and the texture file of the item when it has one. The key, the owner and the tags are plain variables outside the game's memory, so picking leaves the game's memory and its runs unchanged.

### Detectors and watch values

Detectors are checks that only read the game's records and report what looks wrong through the base's problems hub, for a person testing by hand and for automated runs. Each can be switched off by its id, and none changes the game, so a run stays the same with them on or off. `games/x1/port/x1_detectors.c` registers them.

| Detector | What it reports |
| --- | --- |
| `x1.script.guard` | A script asked for something that does not exist, and the game module refused it |
| `x1.script.no_yield` | A script has run a long time without letting the game go on |
| `x1.missing_native` | Scripts call a native that has no function |
| `x1.save.read` | A save slot that exists cannot be read |
| `x1.script.wait` | A script has waited more than a minute for a character or the game (only game time counts: for example not movies, battles, pause and menu screens, or overlay minigames) |
| `x1.scene.stall` | A scene that a script holds has done nothing for more than a minute (not watched while the player has control of the field; paused during movies, the pause screen of an event, the menu screens, and overlay minigames) |
| `x1.scene.load` | The game has been loading for more than 20 seconds |
| `x1.battle.stall` | A battle has not gone on for a minute after the enemies' turn began |
| `x1.limits` | The game's memory or one of its fixed tables is close to full |
| `x1.values` | A position of a character or of the camera became an invalid number or impossibly far |
| `x1.fell` | The player has been falling for seconds |
| `x1.softlock` | Buttons pressed for 30 seconds with nothing changing |
| `x1.sound.voices` | Sounds cut short for want of a free voice |

Most run once per turn of the program. The first four are fed by hooks in the game's code where the thing happens (`games/x1/port/x1_detector_hooks.c`). A hook reports only while its detector's check has armed it for the next few frames, so a detector switched off stops its hook too. The developer action `x1.detectors name=ID on=0|1` switches one detector, or all with `name=all`.

The watch values show how full the game's fixed resources are, with a warning near the limit: script memory, work memory, characters in use, effects, effect lines, effect particles and sound voices playing.

## Known limits

- The developer tools are the game's own and can leave a session in a state the story never reaches. The setting and the argument open them knowingly.
- The script debug menu's file dialog lists nothing, because the packs do not hold the developers' script folder.
- The free camera does not move screen-space drawing, and does not change what the game computes with its camera.

## How it is checked

Tests open the field debug menu and the script debug menu with scripted input, run the test programs scene by scene, check the English label table against the font's control codes, run the tester actions at the field gate and compare the records they change, draw the world layers and the lighting panel's changes, and feed each detector a case that must report and a case that must not. See [Automated checks](../guide/checks.md).

## Where the code is

| Path | What it holds |
| --- | --- |
| `games/x1/src/main/game_debug_menu.c`, `pause_menu_page_*.c` | The field debug menu and its pages |
| `games/x1/src/main/script.c`, `db_light_write.c` | The script debug menu, event tools and editors |
| `games/x1/port/x1_boot.c`, `x1_pending.c` | The test program table and the last stand-ins |
| `games/x1/port/x1_debug_tools.c`, `x1_debug_text.c` | The way into the developer tools and their English labels |
| `games/x1/port/x1_debug_content.c` | Registration of everything below |
| `games/x1/port/x1_debug_panels.c`, `x1_script_debug.c` | Developer panels and the script inspection table |
| `games/x1/port/x1_debug_tester.c`, `x1_debug_tester2.c` | Tester panels |
| `games/x1/port/x1_debug_actions.c`, `x1_debug_actions2.c`, `x1_debug_flag_scripts.c` | Actions, the field gate, flags and their scripts |
| `games/x1/port/x1_debug_light.c` | The lighting panel |
| `games/x1/port/x1_debug_world.c` | World layers |
| `games/x1/port/x1_freecam.c`, `x1_freecam_game.c`, `x1_freecam_state.c` | The free camera's scopes and the game's side of the controller |
| `games/x1/port/x1_pick.c`, `x1_debug_pick.c` | Tags of 2D draws, and the descriptions of keys and tags |
| `games/x1/port/x1_detectors.c`, `x1_detector_hooks.c` | Detectors, hooks and watch values |
