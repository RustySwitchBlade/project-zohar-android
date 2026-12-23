# Project Zohar on Android

An Android (arm64) build of the program: the same launcher and game sessions, drawn through Vulkan by the same graphics library. This folder holds the Gradle project of the package and the script that builds it. **No game data is in the package**: you convert your own disc, as on the other systems.

Status: work in progress. See [What works and what does not](#what-works-and-what-does-not).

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

On Linux:

```sh
android/build.sh --program-dir /path/to/zohar-for-the-computer
```

On Windows:

```powershell
powershell -ExecutionPolicy Bypass -File android\build.ps1 -ProgramDir C:\path\to\zohar-for-windows
```

The script builds the native libraries in `build/android-arm64` (CMake with the NDK's toolchain file), puts them and the program's files into the Gradle project, and builds `android/app/build/outputs/apk/debug/app-debug.apk`. `-Install` (`--install` on Linux) then installs it on the connected device.

`-ProgramDir` (`--program-dir`) names the folder of a build or release of the program for the computer. The project data packs (`x1.project.zpk`, …) are taken from it, because the tool that writes them (`zpack`) is a program of the build machine, which a build for Android does not make.

## Game data

Convert your disc with the program on the computer (its launcher, or `zconv`). The converted packs are in its data folder, `data/x1/` for Episode I. Copy that folder to the device:

```powershell
adb push C:\path\to\data\x1 /sdcard/Android/data/io.github.projectzohar.android/files/data/x1
```

Saves are in `data/x1/saves` of the same folder, and go either way the same way.

## Starting

The application's icon opens the launcher. For tests, arguments of the program (`zohar --help` on the computer lists them) can be given from the computer:

```powershell
adb shell am start -S --activity-clear-task -n io.github.projectzohar.android/.ZoharActivity --es argline "--game x1 --stats-every 10"
adb logcat -s zohar SDL
```

`-S` ends a running instance first: a start with arguments never reaches a program that is already open.

## What works and what does not

- Built and packaged: the whole program for arm64 with all three game modules (`libmain.so`, about 33 MB without debug information), SDL, the Java part and the program's files. The package is about 35 MB. The license texts are in it too (`assets/LICENSE.txt` and `assets/licenses/`).
- Written but untested: the launcher starting a session as a second activity and taking its status back, the back gesture as Escape, the system log, and leaving the application and coming back (the renderer lets go of the window's surface and takes the new one, `zp_set_surface_callback`).
- Runs on a Pixel 8 Pro (Android 17, Mali-G715): the launcher, and Episode I to its title screen at the game's 30 pictures a second.
- Touch controls in a game session (`TouchControls.java`, `ZoharPadBridge.java`): a directional pad, two sticks, face buttons, shoulders and triggers, Select and Start, which the program sees as a gamepad, and a small Zohar at the top that opens the settings over the game (Escape). While the settings are open the pad makes way and touches act as a pointer. No L3/R3, no way to move or resize the controls yet.
- A monitor on the screen in a game session: pictures a second, processor, graphics card and memory. A touch opens or folds it.
- Cheats in the settings (Gameplay, Cheats), off by default: full HP and EP, maximum money, maximum tech, ether and skill points, level 99, and 99 of every item. Not confirmed on a device yet.
- Known to be missing:
  - **Choosing a disc on the device.** The system's file chooser gives a `content:` address, which the converter cannot open yet. Convert on the computer.
  - **Movies.** The movie decoding library (FFmpeg) is not built for Android yet: movies are skipped.
  - **Achievements and the check for a new release.** Both need the network, which the package has no permission to use, and the releases found would be the ones for a computer. Their settings are hidden.
  - **The launcher's artwork runs** (hidden runs of the game that take pictures) are left out.
