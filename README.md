# Zohardroid

**An unofficial Android fork of [Project Zohar](https://github.com/OpokXeno/project-zohar)**, the unofficial, fan-made PC port of the *Xenosaga* trilogy for the PlayStation 2.

> **This is a very early release, and it's still being worked on.** Expect crashes, missing parts and slow spots.

> **I'm not affiliated with the Project Zohar decompilation team in any way.** They made the PC port, and I'm just making an Android port of it. They don't make, check or support this version, so please don't send Android problems to them. [Report them here](https://github.com/RustySwitchBlade/zohardroid/issues) instead.

**No game data is included**, here or in any download. You need your own legally obtained copy of the game. Zohardroid is not affiliated with the developers or publishers of *Xenosaga* either.

**[Download the newest version](https://github.com/RustySwitchBlade/zohardroid/releases)**

## Where it stands

| | |
| --- | --- |
| **Episode I** | Playable on a Pixel 8 Pro: the title screen, loading a save, walking in the first scene and several battles have been tested. Long sessions and saving inside the game have not. |
| **Episodes II and III** | Never tried on Android yet. |
| **Phones** | Tested on a Pixel 8 Pro. A player confirmed that the app opens on a Samsung Galaxy Note 20 5G. Other phones, handhelds and real gamepads haven't been tried, so reports are welcome. |

What this fork adds to the original:

- Touch controls, and menus made for tapping
- *Steady 60 fps*, a setting that is off by default. It runs the game at 60 fps and, at higher resolutions such as 1080p, lowers the resolution when your phone can't keep up.
- *Report a problem*, which fills in a bug report with your phone's details and lets you read it before anything is sent

What doesn't work yet:

- Movies are skipped.
- Discs can't be converted on the phone. You need a computer for that step.
- The touch controls have no L3 or R3, and can't be moved or resized.
- Achievements and the check for new versions are turned off.

## What you need

- An arm64 phone or handheld with Android 10 or newer and Vulkan 1.1
- About 8 GB of free space for Episode I
- Your own disc: the North American or Japanese release. European (PAL) discs, *Episode I Reloaded* and Japanese budget reissues don't work.
- A computer with [Project Zohar 0.4.2](https://github.com/OpokXeno/project-zohar/releases/tag/0.4.2) to convert the disc, and [`adb`](https://developer.android.com/tools/releases/platform-tools) to copy the result to the phone

## Installing

1. Download the `.apk` from [Releases](https://github.com/RustySwitchBlade/zohardroid/releases) and install it. Android asks you to allow apps from outside the Play Store. Up to version 0.4.2-android6, the app is still called Project Zohar on the phone.
2. Open the app once, then close it. This makes its folders.
3. On the computer, convert your disc with Project Zohar. For Episode I, the result is the folder `data/x1` in [Project Zohar's user folder](docs/guide/getting-started.md#the-user-folder).
4. Turn on USB debugging in the phone's developer options, connect the phone by USB, and copy that folder over. The target ends with `data/`, not with `x1`:

   ```sh
   adb push path/to/data/x1 /sdcard/Android/data/io.github.projectzohar.android/files/data/
   ```

5. Open the app and press **Play**. The first start takes a minute or more while it compiles the shaders. Later starts are much faster.

To update, install the new `.apk` over the old one. Your game data, saves and settings stay. **Uninstalling the app deletes them.**

## Found a problem?

Choose **Report a problem** in the app's menu, or press and hold the app's icon if it doesn't start. You can read the whole report first. The app then opens a filled-in issue on GitHub in your browser, where you sign in (a free account is enough) and send it. You can also [open an issue](https://github.com/RustySwitchBlade/zohardroid/issues) yourself. Everyone can read what you post there, so please don't attach game files.

## Building it yourself

[android/README.md](android/README.md) explains how to build the app, how it fits Android, and what has been measured. The guides in [docs](docs/README.md) come from the original project and describe the PC version.

## Credits and license

Zohardroid is a fork of [Project Zohar](https://github.com/OpokXeno/project-zohar) 0.4.2. The decompilation and the PC port are the work of the Project Zohar contributors, who had no part in the Android version. Only the Android changes were made here. If you want to play on a computer, get the original.

Both are under the MIT License, see [LICENSE](LICENSE). Third-party components keep their own licenses, listed in [licenses/README.md](licenses/README.md).

Like the original, this project is developed with AI assistance.

This repository was called `project-zohar-android` until December 25, 2026.
