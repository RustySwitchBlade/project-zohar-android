# Debug tools

The program carries a set of tools for looking inside a running game: windows of figures and controls drawn over the picture, requests that can be typed or given on the command line, a camera that flies through the game's world, a pointer that tells what put a pixel on the screen, and other ways of drawing the picture.

The tools are part of the base and work the same way for every game module. The base provides the frame (the windows, the menu bar, the console, the layout file) and a set of general tools, and each game module adds its own panels, requests and drawing layers through one registration function. This page is a tour for someone who wants to use the tools. How they are built is described in [Debug panels](../base/debug.md), [World drawing, free camera, picking and render views](../base/debug-world-tools.md) and [Problems, detectors, stand-ins and the run report](../base/problems-and-reports.md). What Episode I adds is in [Debug tools of Episode I](../x1/debug-tools.md).

[← Back to the index](../README.md)

## Two rules behind every tool

The tools follow two rules, and most of what they allow or refuse comes from them.

The first rule is that looking never changes the game. A panel that shows figures, a drawing layer, the pick tool and the render views read the game's records and draw over the picture or in place of it in the window, but they leave the game's memory and the game's own picture as they are. A run with a recorded input and a hash of its last picture gives the same hash whether these tools were open or not, which is what makes them safe to leave on during a test. The free camera is the one looking tool that changes the game's picture, because it draws the world from another place, and it is treated apart for that reason.

The second rule is that whatever changes the game goes through one door. A request that moves the party to another place, starts a battle, gives an item or pauses the game is a *debug action* (a named request with typed parameters, queued and run by the game at a moment where the change is safe). Actions that change the game are flagged as such. From the windows they are available only while the *tester tools* setting is on, and every one that runs marks the session as modified, so that a problem found later can be traced to it.

## Showing the debug panels

The windows are called *debug panels*. The code calls the layer that draws them the overlay (`zdbg_overlay` in `base/include/zohar/zdbg.h`, and the command line option `--overlay`). F1 shows and hides them during a session, and `--overlay` starts a session with them shown. They need a window: a session whose window has no drawing surface has no panels, but its actions still run from the command line.

When the panels are shown, a menu bar runs along the top of the window. It has one menu per group of panels, a Layout menu and a Settings menu.

| Menu | What it holds |
| --- | --- |
| Test | The tester's tools: speed, world drawing, and the game's tools for travel, battles, the party and items |
| Problems | The Problems list, the Detectors, the Watch values and the Log |
| Game state | The game's records: events and flags, resources (game panels) |
| Sound | The game's sound panels |
| Graphics | Performance, Scene, Free camera, Pick and Render views |
| Scripts | The script panels of a game that has a script machine |
| Program | Memory and the Console |
| Other | Panels registered without a group |
| Layout | Named sets of panels, "Close every panel", "Put the panels back in their first places" |
| Settings | Opens the in-game settings page (the same page as Escape) |

A group appears only when it has at least one panel that may be shown. Panels meant for developers carry a small "dev" tag in the menu and have English texts. Panels meant for testers have texts in the interface language and a (?) mark at the top whose tooltip says what the panel is for. Many rows inside a tester panel also have a tooltip that says what the figure measures and what is normal for it.

The panels are worked with the mouse. While they are shown the keyboard and the gamepad stay with the game, so a tester can keep playing with the Performance panel open. Only two things take the keyboard and gamepad away from the game: the settings page, and a text field of a panel while it is being typed into.

The Performance panel is open the first time the panels are shown. Every other panel starts closed until it is ticked in its menu or opened by a layout.

### Opening panels from the command line

`--overlay-panels LIST` shows the panels and opens the ones whose id or English title contains one of the comma separated words of LIST, without regard to case. It arranges them side by side so that a picture of the window shows all of them, and it closes every other panel. Panels registered later in the session are matched too. This is meant for captures of the window (`--capture-window`) where a known set of panels must be visible.

### Layouts

A *layout* is a named set of panels that the Layout menu opens together while closing the others. The base defines "tester" (the Problems panel and the Speed panel, to which a game adds its tester panels) and "performance" (Performance and Watch values). A game may add its own: Episode I adds "scripts" with its three script panels. The action `base.layout name=tester` opens a layout without the menu.

### The layout file

A *layout file* keeps where each panel is, its size and which panels are open, from one session to the next. A session with a visible window keeps it in `debug_layout.ini` beside the settings file, reads it at the start, writes it again a few seconds after the panels change and once more at the end. `--debug-layout FILE` names another file and works in a hidden run too. A session started with `--overlay-panels`, or a hidden run without `--debug-layout`, keeps no file, so that an automated run always starts from the same arrangement. "Put the panels back in their first places" in the Layout menu discards the saved places without closing anything.

## The panels of the base

These panels exist in every session with a window, whatever the game. The ids are what `--overlay-panels`, the layout file and the action `base.panel` use.

| Panel | Id | Menu | For | What it shows |
| --- | --- | --- | --- | --- |
| Performance | `base.performance` | Graphics | testers | How fast the program runs over the last second, each figure with what is normal for it, and plots of the last frames |
| Speed | `base.speed` | Test | testers, tester tools | Pause, one frame at a time, slow motion and fast forward |
| World drawing | `base.world` | Test | testers | The game's drawing layers, labels and the "Hidden by walls" switch |
| Free camera | `base.freecam` | Graphics | testers | The free camera's state, position, angles, field of view and speed |
| Pick | `base.pick` | Graphics | testers | What is under a clicked pixel of the game picture |
| Render views | `base.render_views` | Graphics | testers | Other ways to draw the game picture |
| Scene | `base.scene` | Graphics | developers | The 3D scene of the last frame: what the game culled and the views drew, the camera cuts, and each item with its key, model, block and vertex program family |
| Problems | `base.problems` | Problems | testers | What went wrong in the session, newest first, with a button that saves a problem report |
| Detectors | `base.detectors` | Problems | testers | The automatic checks, what each watches, how often it found something, a switch for each |
| Watch values | `base.watch` | Problems | testers | Figures the program and the game keep an eye on, with the original's limit where it had one |
| Log | `base.log` | Problems | developers | The last 5000 lines of the program's log |
| Memory | `base.memory` | Program | developers | The game's memory in use, by scope, with the highest use so far |
| Console | `base.console` | Program | developers | Debug actions typed as text, with completion, a history and their results |

A game that hands the base a table of its script machine (`base/include/zohar/zscript_inspect.h`) also gets three developer panels in the Scripts menu: the script threads, a script debugger that stops the machine at a method and shows a thread's calls, bytecode, locals and stack, and a list of the calls the scripts make into the game. In Episode I they are `x1.script_threads`, `x1.script_debugger` and `x1.script_calls`, and `--script-break NAME` starts a session with the debugger stopping at the method NAME.

The Problems, Detectors and Watch values panels are where a tester looks first when something seems wrong. A *problem* is a report that something went wrong (a graphics error, a script that stopped, a save that failed, a part of the game the port lacks), counted with the frame and the place where it happened. A *detector* is a check that the program runs while the game plays and that reports a problem when it sees one. A *watch value* is a figure with a unit and thresholds, shown yellow or red when it passes them. Problems also show outside the panels in two ways: a short notice at the top of the window for a failure that ends the player's progress (a save that failed, a script that stopped), and, while the tester tools are on, a small mark in a corner. Saving a problem report is described in [Reporting a problem](reporting-problems.md).

## Debug actions

Every tool that does something, rather than only show something, is reachable as a debug action. A panel's buttons submit actions, the Console takes them typed as text, and the command line takes them with `--debug-action`. The three ways use the same text, so a line that works in the Console works in a script.

An action line is the action's id followed by its parameters:

```
x1.travel scene=cf0210 entrance=1
speed.step frames=10
base.note text="the door opens here"
```

Parameters go by name (`name=value`) or by position in their declared order. A parameter has one of four kinds: a number (decimal or `0x` hexadecimal, checked against its range), a switch (`1`, `0`, `true`, `false`, `on`, `off`, `yes`, `no`), a choice from a list (by name or by number) or free text, in double quotes when it has spaces. A line may start with `@N` to wait until logic frame N, or with `@ready` to wait until the action is available instead of failing when it is not. The id, the parameter names and the numbers are checked when the line is given. Choice names are looked up when the action runs, because a list may depend on the game's state.

Actions do not run at once. They are queued and the game runs them at its *safe points*: actions that touch no game record run at the next frame, and actions that change the game's records wait until the game allows that (for Episode I, a field place with the player in control). An action that cannot run now says why in one sentence ("only in a field place"). The last 256 results are kept for the Console and the run report.

### The console panel

The Console panel (`base.console`) is a line of text and the results above it. Tab completes an action id or a command, and the arrow keys recall earlier lines. Besides actions it takes a few commands of its own.

| Command | What it does |
| --- | --- |
| `help [ACTION]` | The syntax, or one action with its parameters, their kinds and ranges, and its help sentence |
| `list [WORD]` | Every action, or those that contain WORD |
| `pending` | The queued actions that have not run yet |
| `cancel` | Drops every queued action |
| `watch [ID]` | The watch values, or one of them |
| `log LEVEL CHANNEL` | Sets the level of a log channel (`trace`, `debug`, `info`, `warn`, `error`, `off`) |
| `clear` | Empties the panel |

An action that changes the game is listed with a note that it needs the setting `debug.tester_tools`, and the Console refuses it while the setting is off.

### Actions on the command line

`--debug-action LINE` queues one action before the game starts and may be given several times. Lines run in the order given. A line that is not valid ends the run with an error before the game starts. The results of the actions go to the log on the channel `debug.action` and to the run report. An action that changes the game does not need the tester tools on the command line: whoever writes the command line has chosen to change the game. This is how an automated run reaches a state without playing to it, for example

```
zohar --game x1 --overlay --debug-action "@ready base.layout name=tester" --debug-action "@600 speed.pause"
```

### The base's actions

| Actions | What they do | Tester tools |
| --- | --- | --- |
| `base.panel panel=ID open=0\|1`, `base.overlay visible=0\|1`, `base.layout name=NAME` | Open or close a panel, show or hide the panels, open a layout | no |
| `base.note text=TEXT` | Writes the text in the log with the logic frame, to mark a moment of a run | no |
| `settings.set option=KEY value=TEXT` | Gives a setting a value, written as the settings file writes it, for example `option=video.aspect value=16:9` | no |
| `base.problem_report note=TEXT` | Saves a problem report folder | no |
| `base.detector name=ID on=0\|1` | Switches a detector off or on for the session | no |
| `speed.pause`, `speed.resume`, `speed.step`, `speed.set`, `speed.normal`, `speed.fast_forward` | The game speed, see below | yes |
| `freecam.on`, `freecam.off`, `freecam.home`, `freecam.player`, `freecam.save`, `freecam.set`, `freecam.speed`, `freecam.pad`, `freecam.game_keys`, `freecam.no_culling`, `freecam.no_filters`, `freecam.no_fog` | The free camera, see below | no |
| `pick.at`, `pick.clear`, `pick.arm` | The pick tool, see below | no |
| `world.layer`, `world.labels`, `world.depth` | The world drawing, see below | no |
| `render.view`, `render.option`, `render.step`, `render.depth_range`, `render.heat` | The render views, see below | no |
| `base.problem`, `base.test_hang` | Tests of the Problems panel and of the hang watchdog, for developers | `base.test_hang` only |

A game adds its own actions under its prefix. Episode I's travel, battle, party, item, flag and sound actions (`x1.*`) are listed in [Debug tools of Episode I](../x1/debug-tools.md).

## The tester tools setting

The setting `debug.tester_tools` (labelled "Tester tools" in the Tools section of the Advanced category of the settings) decides whether the debug panels may change the game. It is off by default and takes effect at once, from the launcher's settings, the in-game settings page (Escape) or `--set debug.tester_tools=true` for one run.

| | Off (default) | On |
| --- | --- | --- |
| Panels that change the game (Speed, and a game's travel, battle, party, items and flag panels) | Not listed in the menus | Listed and usable |
| Actions that change the game, from a panel or the Console | Refused, with the reason in the log | Run at the game's safe point |
| The same actions from `--debug-action` | Run | Run |
| F5 to F8 (game speed) | Do nothing | Pause, step, slower, faster |
| The problems' mark in a corner of the window | Not drawn | Drawn |
| Panels and actions that only look | Available | Available |

The setting exists because these tools can break a play session: a jump to another place skips the story that should have led there, and a changed party or flag state may be one the game never expected. A player who opens the panels by accident sees only tools that read. When the setting is switched off during a session, the game also goes back to its normal speed.

Every action that changes the game and runs with success counts in the session's changes. The Problems panel then says how many times debug actions changed the session, and the run report records the same count under `debug_actions`.

## Game speed

The Speed panel (`base.speed`) pauses the game, runs it one logic frame at a time, slows it to a quarter or a half, and speeds it to twice or four times its pace. Only the program's frame clock changes. The game itself does not know, and an input recording plays back the same way at any speed because its records are counted in logic frames. While the game is paused its threads wait between two logic frames, the window keeps the last picture with the panels usable, and the sound stops. At the other speeds the sound keeps its own pace, as the console's sound processor kept its own clock: music keeps its tempo and pitch, and sound effects come when the game asks for them. A movie follows its own sound, so a speed other than normal applies after it ends. Pausing works during a movie.

With the tester tools on, four function keys work without the panel.

| Key | Action |
| --- | --- |
| F5 | Pause, or go on |
| F6 | One logic frame, then pause again |
| F7 | One step slower |
| F8 | One step faster |

The same requests are actions: `speed.pause` (with `seconds=N` it goes on by itself after N seconds), `speed.resume`, `speed.step frames=N`, `speed.set speed=quarter|half|normal|double|quadruple` and `speed.normal`. `speed.fast_forward state=on|off|toggle` works as the player's fast-forward control ([Fast forward and battle speed](running.md#fast-forward-and-battle-speed)), and `speed.set` to normal or `speed.normal` clears the panel's own speed, so that the player's layers act again. The Speed panel shows the speed whoever set it, with a line that says which: the panel, the player's fast forward or the battle speed. A short line at the top right of the window says the speed while it is not normal, also with the panels hidden. A deterministic run (`--step`, see [Automated runs](automated-runs.md)) has no speed, and the player's fast forward is off in it: every frame runs as soon as the one before it ends, and the panel and its actions say so.

## The free camera

The *free camera* is a view of the game's world from any place, flown with the mouse and the keyboard while the game goes on with its own camera underneath. It changes only what is drawn: characters still walk relative to the game's camera, text balloons and menus stay where the game puts them, and whatever the game left out or never loaded for its own view stays missing. F9 turns it on and off, also with the panels hidden. When it comes on it follows the game camera until it is moved.

| Control | Effect |
| --- | --- |
| Right mouse button held, mouse moved | Look around |
| W, A, S, D | Forward, left, back, right |
| Q, E or Space | Down, up |
| Shift, Ctrl held | Five times faster, a fifth of the speed |
| Mouse wheel | Base speed, by half at each step (0.1 to 1000 units per second, 15 at the start), shown on the picture for a moment |
| Alt with the wheel, or [ and ] | Field of view |
| Arrow keys held | Turn left and right, tilt up and down, 30 degrees a second (Shift five times faster, Ctrl a fifth of it) |
| Comma, period held | Lean the camera left, right, at the same speeds |
| / | Level the camera |
| Alt with the left mouse button | Orbit around the point in front of the camera, or around the last picked point |
| Home | Back to the game camera |
| P | Behind and above the player, looking at them (in a battle, at the battle camera's target) |
| K | Saves the view as a camera shot: an entry in `camera_shots.toml` in the data folder with the game, the place, the moment and the pose, and the picture in the folder `camera_shots` beside it. While a world drawing layer is on, a second picture ending in `-window.png` holds what the window shows, the layers (and any panels on screen) included. F1 hides the panels first, for a picture with the layers alone. In a paused game it runs two logic frames first, which show a moved camera (F6 shows it too) |
| F10 | Gives the keyboard back to the game, or takes it again |

While the camera is on, the keys and buttons it uses do not reach the game. F10 lets the player walk the character with the keyboard while the view stays where it was put, and the mouse still looks, orbits and changes the speed. With the gamepad mode (`freecam.pad on=1`) the left stick moves, the right stick looks and the triggers go down and up, and the sticks and triggers do not reach the game while the buttons do. Releases always reach the game, so nothing it saw pressed stays pressed.

The free view draws what lies in its own field of view, also the parts of the world the game left out because they were outside the game camera's view. What the game decides before it draws, such as each model's level of detail and the order of transparent surfaces at the entry, stays the game camera's. Three switches change what is drawn from the free camera's place: `freecam.no_culling` draws every part of the scene the game hands over, whatever the free camera sees, `freecam.no_filters` leaves out full-screen filters that look wrong from another place, and `freecam.no_fog` draws without fog. `freecam.set pos=x,y,z yaw=30 pitch=-10 fov=50` places the camera exactly (angles in degrees), which is how an automated capture repeats a view.

The free camera is the one tool that does not work while an input recording is made or replayed. It does not change the game's records, but it changes the picture, and a replayed run is usually checked by its pictures. `freecam.on force=1` and `freecam.set ... force=1` turn it on anyway, for automated checks that want both. It does not need the tester tools.

Which scenes honour the free camera is up to the game. Episode I supports it in field places, event scenes and battles, as [Debug tools of Episode I](../x1/debug-tools.md) describes.

## Picking with the mouse

The *pick tool* tells what is under one pixel of the game picture: the draw of the frame that put the pixel there (3D scene, 2D interface or effect, with its model, block, texture, vertex program family, blend and depth state and its number in the frame), the draw's layer (scene, world effects, interface or a pass over the whole picture), what the game says about who entered the model (a character, the map, an effect, a menu), the world point of the 3D scene under the pixel, and the shapes of the world drawing layers that are on there. The picked draw is marked in magenta in the window, never in the game picture.

With the panels shown (F1), Ctrl and a left click on the picture, where no panel is, picks that pixel. *Arming* the tool (the "Plain click picks" switch of the Pick panel, or `pick.arm on=1`) makes a plain click pick too, and an optional preview shows under the pointer what a click would find. The debug panels keep the clicks they use for picking, so the game sees every other click, and every click when the panels are hidden.

The tool needs the frame on screen to have been kept. It keeps frames only while it is in use (the panel open, the tool armed, or a pick shown or waiting), so the first pick after opening it may wait for the next frame. The picked point becomes the point the free camera orbits around, and "Show in Render views" sets the draw stepping of the Render views panel to the picked draw. On the command line `pick.at x=256 y=300` picks a pixel of the 512 x 448 game picture and writes the result to the log (`window=1` takes window pixels instead), and `pick.clear` forgets the pick.

## Drawing in the world

*World drawing* puts lines, wire shapes and short labels over the picture at places of the game's world, from the game's own records: the ground the characters walk on, the camera zones, event triggers, entrances, characters, lights. Each kind of thing is a *layer* that the game declares, and the World drawing panel (`base.world`) lists them with a switch each, the number of shapes each submitted and how many of them were in view. A layer that has nothing to show in the current scene says why ("only in a field place"). A layer's (?) mark says what its colours mean.

Two switches apply to every layer. "Labels" shows or hides the names and numbers written beside the shapes. "Hidden by walls" lets the scene in front of a shape hide it, as a wall hides what lies behind it, instead of drawing everything on top. Labels stay on top in both cases.

The layers are drawn into the window over the presented picture, never into the game picture, so captures of the game picture and its hash do not include them. `--capture-window` captures the window and therefore the layers. The actions are `world.layer name=ID on=0|1` (`name=all` switches every layer), `world.labels on=0|1` and `world.depth on=0|1`. A layer switched on from the command line before the game registered it is kept for it. Episode I's layers (walk mesh, camera zones and the others) are listed in its debug tools page.

## Render views

The *render views* draw the last frame again, from the draws the frame recorded, in another way, and show that picture in the window instead of the game picture. They are for finding which draw makes a wrong pixel. The game goes on as usual: only the window shows the view.

| View | Name | What it shows |
| --- | --- | --- |
| Normal | `normal` | The picture as the game draws it, with the switches below |
| Wireframe | `wireframe` | The edges of every triangle on black: yellow for the 2D interface, cyan for effects drawn from a copy of the picture, one colour per vertex program family for the scene |
| Wireframe over the picture | `wireframe_over` | The same edges over the normal picture |
| Depth | `depth` | The depth buffer as grey, near is light, dark blue where nothing was drawn |
| No textures | `no_textures` | Vertex colours and lighting alone |
| Textures only | `textures_only` | Textures without vertex colours and lighting |
| Overdraw | `overdraw` | How many draws wrote each pixel, from blue through cyan, green, yellow and red to white |
| Blend and tests | `states` | Each draw tinted by its blend, alpha test and depth write |

Switches leave kinds of drawing out (the 2D interface, the 3D scene, effects, fog, or the scene draws of one vertex program family). "Only the first draws" draws the picture up to one draw and marks that draw, so the picture can be built up one draw at a time and the details of each draw read in the panel. The depth view can follow the distance evenly and can end its ramp closer than the far plane, and the overdraw view takes the count at which it turns white.

Pausing the game (F5) is the usual way to study one picture: a view is drawn again whenever a setting changes, also while no new frame comes. The game's own picture, its captures without a view and its hash never contain a view. A capture taken while a view is on saves the view. The actions are `render.view name=NAME`, `render.option name=ID on=0|1` (`hide_2d`, `hide_scene`, `hide_effects`, `hide_fog`, `hide_family_1` to `hide_family_7`, `depth_linear`), `render.step n=N` (0 for every draw), `render.depth_range percent=P` and `render.heat max=N`.

Some graphics cards cannot draw triangles as lines. The wireframe is then drawn from the triangles' corners, and when the scene's vertices are also computed on the card (the setting `video.vertex_stage`) those draws are left out of the wireframe, as the panel explains.

## Performance

The Performance panel (`base.performance`) measures the program over the last second and gives each figure with a verdict: game frames per second against the pace the game should keep, pictures shown, the time between pictures (average, slowest 1 % and worst), the game's work per frame against the time a frame may take, processor use, the program's memory and the game's share of it, graphics card memory, data sent to the card, draw calls, the graphics card's time per picture (the scene, the shadow maps, the rest, and the span with the pauses between passes, measured on the card), the size of the 3D scene, where the models' vertices are computed and what that costs, game data read, and a sentence of what the game is doing. Two plots show the work and the time between pictures of the last frames, each with a line at the budget. Below them are the graphics card's name, the count of graphics errors (any error is a defect of the program) and the number of drawing programs prepared so far. In a deterministic run the panel says that its times are not real-time figures.

`--stats-every SECONDS` writes the same kind of figures to the log as one line every SECONDS of wall time, for a run that nobody watches. The line starts with `stats:` and holds the time since the start, the frames, the work and present times (average, median, 99th percentile, longest), processor time, resident and game memory, draws and uploads per frame, the vertex stage figures, and the pack reads (count, KiB read and expanded, time spent expanding and reading), followed by the game's own counters. With the option on, the program also logs when the first game picture appeared and each change of the game's state with its time and frame, which is how load and transition times are measured.

## How it is checked

The debug content registry, the problems hub, the detectors, the world drawing, the free camera, the pick tool, the render views and the run report each have tests of their own, and Episode I's layers and pick results are checked in hidden runs of the program. [Automated checks](checks.md) describes how these tests are run.
