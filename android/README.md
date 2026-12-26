# Building Zohardroid, and how it works

Zohardroid is an unofficial Android (arm64) version of [Project Zohar](https://github.com/OpokXeno/project-zohar): the same launcher and game sessions, drawn through Vulkan by the same graphics library. What it is and how to install it: [README.md](../README.md). This folder holds the Gradle project of the package and the script that builds it. **No game data is in the package**: you convert your own disc, as on the other systems.

Status: a very early release that is being worked on. See [What works and what does not](#what-works-and-what-does-not).

## How the program fits Android

| On the other systems | On Android |
| --- | --- |
| A program `zohar` | The library `libmain.so`, which the activity `ZoharActivity` loads. SDL's Java part (from the pinned SDL source) calls its `main` |
| The launcher starts the program again as a process for each game session | The launcher's activity starts `ZoharGameActivity`, which the manifest puts in a process of its own (`zp_spawn_self_start` in `base/infra/platform/zp.cpp`) |
| The program's own files beside it (`lang/`, `ui/`, `x1.project.zpk`) | Assets of the package below `zohar/`, written to the application's private storage at the first start and after every update (`android_unpack_program_files`) |
| The user's folders below the system's per-user folder | `Android/data/io.github.projectzohar.android/files/` on the shared storage: `data/`, `config/`, `cache/`, `mods/`. A computer reaches it over USB. Uninstalling the application removes it |
| A window handle for the graphics surface | The system's `ANativeWindow` (`ZP_NATIVE_ANDROID`) |
| A window that keeps its surface | The system takes the surface away while the application is not in front. The session and the launcher let go of it and take the new one (`zp_set_surface_callback`, `zr_context_set_window`), and the game pauses in between |
| The log on the terminal | The system log under the tag `zohar` (`adb logcat -s zohar SDL`), and `data/logs/` as elsewhere |

## Building

Requirements: CMake 3.25+, Ninja, a JDK 17, Git, and the Android SDK with NDK 27.2.12479018, a platform (android-36) and build tools 35.0.0.

First the movie decoding library, once (FFmpeg with dav1d inside it, a few minutes). Without it the app works and skips the movies. It needs Meson, `make` and `pkg-config` too, and Linux: its folder below `third_party/_cache` can be copied to a computer with Windows.

```sh
android/build_ffmpeg.sh
```

Then the package. On Linux:

```sh
android/build.sh --program-dir /path/to/zohar-for-the-computer
```

On Windows:

```powershell
powershell -ExecutionPolicy Bypass -File android\build.ps1 -ProgramDir C:\path\to\zohar-for-windows
```

`build.sh` (`build.ps1`) builds the native libraries in `build/android-arm64` (CMake with the NDK's toolchain file), puts them and the program's files into the Gradle project, and builds `android/app/build/outputs/apk/debug/app-debug.apk`. `-Install` (`--install` on Linux) then installs it on the connected device.

`-ProgramDir` (`--program-dir`) names the folder of a build or release of the program for the computer. The project data packs (`x1.project.zpk`, …) are taken from it, because the tool that writes them (`zpack`) is a program of the build machine, which a build for Android does not make.

## Game data

The app converts a disc image itself: **Play** asks for it, and the system's file chooser gives it. That chooser gives the address of a document (`content://…`), not a path. The launcher keeps the address with the document's name after a `#`, holds on to the permission to read it, and opens it through the activity (`zp_open_document`, `ZoharActivity.openDocument`) wherever the disc reader opens a file (`zd::open_image_file`). A document that cannot be read from any place, as some cloud services give, is refused as a file that cannot be read. A `.7z` or `.zip` with the image in it can be chosen as it is: it is unpacked while it is read, without a copy on the device ([images in packed files](../docs/base/disc.md#images-in-packed-files)). The program goes on converting while the screen is on. When it is stopped, or the system ends it, the next conversion goes on from there. The data always go into the app's own folder.

The data can also come from a computer. Convert your disc with the program there (its launcher, or `zconv`). The converted packs are in its data folder, `data/x1/` for Episode I. Open the application on the device once, which makes the folders there, and close it. Then copy the folder `x1` into `data/`:

```powershell
adb push C:\path\to\data\x1 /sdcard/Android/data/io.github.projectzohar.android/files/data/
```

The target ends with `data/`, not with `x1`. When `adb` answers `remote secure_mkdirs failed: Operation not permitted`, the folder `x1` was not there yet: version 0.4.2-android2 and older do not make it. The failed copy has left an empty one behind, so the same command works the second time. `adb shell mkdir /sdcard/Android/data/io.github.projectzohar.android/files/data/x1` makes it by hand.

Saves are in `data/x1/saves` of the same folder, and go either way the same way.

Data that an earlier version converted can need its graphics (`render.zpk`) made again. The launcher says *Conversion not finished* then; Play offers *Prepare the graphics*, which does it on the device from `main.zpk`, without the disc.

## Starting

The application's icon opens the launcher. For tests, arguments of the program (`zohar --help` on the computer lists them) can be given from the computer:

```powershell
adb shell am start -S --activity-clear-task -n io.github.projectzohar.android/.ZoharActivity --es argline "--game x1 --stats-every 10"
adb logcat -s zohar SDL
```

`-S` ends a running instance first: a start with arguments never reaches a program that is already open.

`--set KEY=VALUE` changes a setting for that run only. An application is started without an environment, so `--env ZOHAR_NAME=VALUE`, which only the Android version has, stands in for the switches the renderer reads from it, such as `ZOHAR_VK_CACHE=0` (no saved shaders) and `ZOHAR_ZPREPASS=1` (the scene's depth drawn first, as on a computer).

## Compiled shaders

A phone's graphics driver needs over a minute to compile the shaders of a game session. The program keeps the result in `cache/shaders/` of its folder on the shared storage (`game.vkcache` and `menus.vkcache`, a few megabytes), so only the first start takes that long. Another version of the application or of the graphics driver, or graphics settings that were not used before, compile what is missing once more. The files can be deleted at any time.

Before a game starts, the program also has the library build the graphics states that its draws will ask for (`zr_gpu_warm_draw_programs`), so that they are not built in the middle of play. That is needed at every start, also with the shaders kept. With the effects of the measurements below these are 27 programs in 535 states since 0.4.3-android10, which takes a Pixel 8 Pro 4.2 seconds, and 375 states in 2.8 seconds before. In four battles with these effects no state was left to be built in play, against two to five before (counted on a computer that draws the way a phone does).

The graphics library has no function for this. `base/render/gpu/zr_vk_cache.cpp` answers in its place when the library looks up the driver's functions (the linker option `--wrap=dlsym` in `base/CMakeLists.txt`), and gives the driver a pipeline cache where the library names none. A file that is damaged, or with which the program ended early twice in a row, is thrown away.

## Steady 60 fps

*Steady 60 fps*, first in the Graphics settings and off by default, runs the game at 60 pictures a second. The effects the player chose stay on; only bounce light and reflections stay off, SMAA takes the place of supersampling, and the resolution stays at 1080p or below. The resolution follows what the graphics chip can do: in steps of 1080, 990, 900, 810, 720 and 600 lines it goes down when the pictures are late or nearly so, straight to a step that also fits the heaviest moment of the last two minutes, and comes back when that has passed or the phone has cooled. With 1080p or more chosen it starts at 900, since the big attacks of a battle need that, and at 720 on a phone that is hot already (`display_steady_turn` in `app/settings/display.cpp`). At the console's own resolution, which is the default, and at 480p it stays as it is, and so it does on a phone whose graphics driver reports no times. It decides once a second from the figures of the statistics, so a run with `--stats-every 5` lets it react five times as slowly as in play: measure with `--stats-every 1`. The models take the *very fast* vertex stage where *fast* is chosen. The player's own choices are kept and return when it is turned off.

With or without it, the program draws in ways made for phones, which look the same or nearly so (`zr_phone_way` in `base/include/zohar/zr_phone.h`). For measuring, `--env ZOHAR_PHONE_WAYS=0` turns all of them off, on a computer `ZOHAR_PHONE_WAYS=1` turns them on, and each has a switch of its own (`--env NAME=0` or `1`): `ZOHAR_MULTI_DRAW`, `ZOHAR_RUN_STEPS`, `ZOHAR_PLAIN_DRAWS`, `ZOHAR_SHADOW_WINDOW` (512, 1024, 2048 or 4096 texels, 0 for none), `ZOHAR_SHADOW_TRIM`, `ZOHAR_SHADOW_ORDER`, `ZOHAR_SHADOW_SCISSOR`, `ZOHAR_SHADOW_REACH`, `ZOHAR_SHADOW_DEPTH16`, `ZOHAR_CONTACT_SKIP`, `ZOHAR_OCC_LIGHT`, `ZOHAR_JOIN_PASSES`, `ZOHAR_COMPOSITE_DRAWS`, `ZOHAR_TONE_SHORTCUT`, `ZOHAR_NO_SCENE_DITHER`, `ZOHAR_DOF_DIV` (2 to 4), `ZOHAR_EARLY_SUBMIT` and `ZOHAR_FRAME_LATENCY` (1 to 4 pictures, 0 for the library's own). The hints to Android's scheduler (`base/infra/platform/zp_perf_hint.h`) are apart from these: `ZOHAR_PERF_HINT=0`.

Measured on a Pixel 8 Pro in Episode I on December 25, 2026, at 43 °C and charging, with this setting, 1080p chosen, dynamic shadows of high quality, ambient occlusion, SMAA 4x, depth of field, lens flares, AgX and dithering, a figure for each second (`--stats-every 1`):

| Run | Seconds | Mean | Slowest second |
|---|---|---|---|
| Battle 2.1 | 75 | 59.9 | 59 |
| Battle 16.1 | 83 | 59.9 | 59 |
| Battle 50.1 | 83 | 59.9 | 58 |
| The scene `cf0210` | 36 | 59.9 | 59 |

Being hot, the phone started at 720 lines and stayed there. The opening seconds of a run, in which it still loads, are not counted. Started at 900 lines instead, each battle had two to four seconds below 58, the slowest 48. The battles play themselves: `--game-arg battle=2.1,switches=1.1.0,pilot=1,kit=1,level=45`. Battle 1.1 is the tutorial, which waits at a message and says little about speed. Episodes II and III have not been measured.

## Reporting a problem

**Report a problem**, in the launcher's menu and in the settings over a game, opens a screen of its own (`ReportActivity.java`). A long press on the application's icon offers it too, for when the program does not start. The player writes what happened, chooses what goes along and can see all of it, and then:

- **Open on GitHub** opens the project's page for a new issue in the browser with the report filled in. The player signs in there, can change the text, and sends it. An address holds about 6,000 characters, so the log is shortened, and the whole text is copied to the clipboard as well.
- **Save the full report to Downloads** writes a zip file with the complete logs, to attach to the issue.
- **See or comment on earlier reports** opens the list of issues.

The application sends no report itself, and holds no key for GitHub.

What a report can hold:

| Part | From | What is in it |
| --- | --- | --- |
| The phone | `DeviceInfo.java` | Model, Android version, chip, graphics, memory, storage, screen, heat and battery. No serial number, identifier, account, network or place |
| The last crash | `CrashWatch.java`, `Tombstone.java` | Why the system says the process ended, the stack of the crash, and the last 200 lines of that run's log |
| The play log | `app/debug/play_log.cpp` | A line every half minute with the speed, the slowest second, the load, the memory, the heat and battery and where the play is, a line for each long stop, and the warnings of the log |

After an end that nobody asked for, the launcher asks once whether to report it. On Android 11 and later the system's own record says why a process ended (`getHistoricalProcessExitReasons`), with the stack of a crash in native code from Android 12 on. On Android 10 a marker that a game session leaves behind says only that it did not end by itself.

The numbers after `libmain.so` in a stack are addresses in that library, and the letters in brackets are its build ID. `llvm-symbolizer` of the NDK turns them into lines of the source with the library as it was built, before the package strips it: `build/android-arm64/app/libmain.so`. Keep that file of every release.

The play log can be switched off in the settings (Advanced, Tools, Play log).

## What works and what does not

- Built and packaged: the whole program for arm64 with all three game modules (`libmain.so`, about 33 MB without debug information), SDL, the Java part and the program's files. The package is about 42 MB, 4 MB of it for the movies. The license texts are in it too (`assets/LICENSE.txt` and `assets/licenses/`).
- Tried on a Pixel 8 Pro (Android 17, Mali-G715), which is the only phone it was tested on so far: the launcher and its settings, preparing the graphics, and in Episode I the title screen, loading a save of version 0.1.1, walking in the first scene, a battle, the settings over the game, leaving a session and coming back, quitting to the launcher, and the screen that reports a problem.
- On a Samsung Galaxy Note 20 5G (Adreno 650) versions up to 0.4.2-android4 [open to an empty dark screen](https://github.com/RustySwitchBlade/zohardroid/issues/1). The likely cause is a fault of Qualcomm's graphics drivers, which skip a pass that only resolves a multisampled picture and draws nothing: the one that finished the menus was such a pass (`resolve_layer` in `base/render/gpu/zr_gpu_styled.cpp`). It draws something since 0.4.2-android5. With a driver made to skip such passes, the emulator showed the same empty screen before and the menus after. The player who reported it confirmed that 0.4.2-android6 opens on that phone.
- Not tried yet: a long session, saving inside the game, a real gamepad, and Episodes II and III.
- Version 0.4.2 on the emulator of the Android SDK (Android 14, graphics in software, so about one picture a second): the launcher, leaving it and coming back, preparing the graphics, Episode I's title screen and a first scene of the field, and the reports of problems.
- Touch controls in a game session (`TouchControls.java`, `ZoharPadBridge.java`): a directional pad, two sticks with their buttons (L3 and R3), face buttons, shoulders and triggers, Select and Start, which the program sees as a gamepad, and a small Zohar at the top that opens the settings over the game (Escape). While the settings are open the pad makes way and touches act as a pointer.
- *Move and resize the buttons*, first in the Controls settings of the launcher and over a game: each control is dragged to its place and made larger or smaller, from 60 to 180 %. The four face buttons are one control. The places are in `config/touch-controls.txt` (`TouchLayout.java`), measured from the nearest edge, so that they fit another screen too.
- The launcher and the settings show buttons to tap instead of the names of keys, and their lists follow the finger. With a real gamepad they show its buttons.
- *Confirm and back buttons*, below that in the Controls settings: whether Cross or Circle confirms, for the games and for the menus. The signs the game shows follow.
- A monitor on the screen in a game session: pictures a second, processor, graphics card and memory. A touch opens or folds it.
- Cheats in the settings (Gameplay, Cheats), off by default: full HP and EP, maximum money, maximum tech, ether and skill points, level 99, and 99 of every item. Not confirmed on a device yet.
- Since 0.4.2-android8, tried on the emulator (Android 14, graphics on a real card), with a disc image put together from converted data of Episode I. On a Pixel 8 Pro the update from android5, a full-screen movie at its own speed, and battle 2.1 at 60 pictures a second (slowest second 55, at 42 °C) were tried too:
  - Movies, both kinds of Episode I, at their own speed and with sound.
  - Converting a disc on the device from an `.iso` and a `.chd` in the folder Download: leaving the app meanwhile, the app being ended in the middle and going on from there, and playing from the result. Since 0.4.2-android9 also from a `.7z`: on a Pixel 8 Pro a whole real disc (6.9 GB packed, 8.5 GB unpacked) in 15 minutes, read from a computer over Wi-Fi at about 11 MB a second, with all 9,188 files the same as those a computer makes; on the emulator a disc of the same size, stopped in the middle of a movie and continued. Not tried: a USB drive, and the discs of Episodes II and III.
  - The check for a new release (`app/update/update.cpp`): at each start of the launcher, unless it is switched off in the settings, it reads the list of this fork's releases from GitHub's API and offers to open the page of a newer one. Some of the releases here are marked as pre-releases, which the address the version for a computer asks leaves out.
  - Achievements: the module is in the package (`libzohar-achievements.so`) and is loaded when a game starts with achievements switched on, when the player signs in, and for the list of the Achievements screen. Its requests, and the one of the check above, go through the system's own classes (`app/android_http.h`, `Http.java`), over HTTPS only. The sign-in token is in the app's private storage, not on the shared one. Signing in and unlocking have not been tried.
  - Android versions that make the network a permission of its own (as on the Pixel these tests ran on) can leave it off after an update: then neither gets an answer, and the rest works.
- 0.4.3-android10 holds version 0.4.3 of the original. The pictures of battles 1.1 and 16.1, the field place `cf0210` and the event `ev1010` are the same as those of 0.4.2-android9, with and without effects (compared on a computer, drawn its own way and the phone's). Tried on the emulator: the update over 0.4.2-android9, *Cutscene aspect ratio* changed by touch during an event, and battles 2.1 and 16.1 with every effect. On a Pixel 8 Pro: the same update, the scene `cf0210` and battle 2.1 with the effects above at a mean of 60 pictures a second (slowest second 52, in an attack at 810 lines and 38 °C), and the movie and the event of `ev1010` in 4:3 with 16:9 chosen for the game. A start without saved shaders took 59 seconds.
- Known to be missing:
  - **The launcher's artwork runs** (hidden runs of the game that take pictures) are left out.
