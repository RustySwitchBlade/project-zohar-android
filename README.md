# Zohardroid

**An unofficial Android fork of [Project Zohar](https://github.com/OpokXeno/project-zohar)**, the unofficial, fan-made PC port of the *Xenosaga* trilogy for the PlayStation 2.

> **This is a very early release, and it's still being worked on.** Expect crashes, missing parts and slow spots.

> **I'm not affiliated with the Project Zohar decompilation team in any way.** They made the PC port, and I'm just making an Android port of it. They don't make, check or support this version, so please don't send Android problems to them. [Report them here](https://github.com/RustySwitchBlade/zohardroid/issues) instead.

**No game data is included**, here or in any download. You need your own legally obtained copy of the game. Zohardroid is not affiliated with the developers or publishers of *Xenosaga* either.

**[Download the newest version](https://github.com/RustySwitchBlade/zohardroid/releases)**

## Where it stands

| | |
| --- | --- |
| **Episode I** | Playable on a Pixel 8 Pro: converting the disc, the title screen, loading a save, walking in the first scene and several battles have been tested. Long sessions and saving inside the game have not. |
| **Episodes II and III** | Never tried on Android yet. |
| **Phones** | Tested on a Pixel 8 Pro. A player confirmed that the app opens on a Samsung Galaxy Note 20 5G. Other phones, handhelds and real gamepads haven't been tried, so reports are welcome. |

What this fork adds to the original:

- Touch controls that you can move and resize, and menus made for tapping
- Converting your disc right on the phone, without a computer. Packed discs (`.7z`, `.zip`) work too.
- *Steady 60 fps*, a setting that is off by default. It runs the game at 60 fps and, at higher resolutions such as 1080p, lowers the resolution when your phone can't keep up.
- *Report a problem*, which fills in a bug report with your phone's details and lets you read it before anything is sent

New in 0.4.3-android10:

- Everything from [Project Zohar 0.4.3](https://github.com/OpokXeno/project-zohar/releases/tag/0.4.3), the newest version of the original.
- Cutscenes can have a shape of their own: **Settings > Display > Cutscene aspect ratio**. For example, play in 16:9 and see the cutscenes in 4:3, as on the PlayStation 2. This is for the scenes the game draws itself, not for movies.
- Fewer short stops during play, because more of the graphics is prepared when a game starts.
- Bunnie's glass of carrot juice in Episode I no longer stays floating outside his house.
- Episode II has several fixes, and in Episodes II and III weapons and mechs cast dynamic shadows too. Nobody has tried these two episodes on Android yet.

New in 0.4.2-android9:

- A disc image inside a `.7z` or `.zip` works as it is. Choose that file, and the app unpacks it while it converts. On a Pixel 8 Pro, a whole disc took about 15 minutes that way.
- Damaged and incomplete discs are caught, and the messages say what's wrong with a disc image that can't be used.

New in 0.4.2-android8:

- Movies play, with their sound. Tested on a Pixel 8 Pro.
- The app converts your disc itself. Tested on a Pixel 8 Pro with a whole real disc.
- L3 and R3 are on the screen. **Settings > Controls > Move and resize the buttons** changes where all the buttons are.
- Achievements, through a free [RetroAchievements](https://retroachievements.org) account and in casual mode only. Signing in hasn't been tried on Android yet, so reports about that are welcome too.
- When the app opens, it asks GitHub whether a newer version is out. It never downloads or installs anything by itself, and you can turn this off under **Settings > Advanced**.

Achievements and the version check need the internet. Some phones let you decide that for each app: if nothing arrives, allow **Network** in the app's permissions. Everything else works without it.

## What you need

- An arm64 phone or handheld with Android 10 or newer and Vulkan 1.1
- About 9 GB of free space for Episode I, and room for your disc image until it's converted. It should also work from a USB drive that you plug into the phone, but nobody has tried that yet.
- A disc image (`.iso`, `.chd`, `.cso` or `.zso`) that you made from your own disc: the North American or Japanese release. European (PAL) discs, *Episode I Reloaded* and Japanese budget reissues don't work. It can also be a `.7z` or `.zip` with the `.iso` in it: the app unpacks it while it converts, without a second copy of it on the phone. Anything else, such as a `.rar`, has to be unpacked first.

## Installing

1. Download the `.apk` from [Releases](https://github.com/RustySwitchBlade/zohardroid/releases) and install it. Android asks you to allow apps from outside the Play Store. Up to version 0.4.2-android6, the app is still called Project Zohar on the phone.
2. Copy your disc image to the phone, for example into the folder `Download`.
3. Open the app, press **Play**, then **Select file**, and choose your disc image.
4. Press **Convert**. This can take 15 minutes or more, so keep the app open and plug the phone in if you can. If it gets interrupted, the next conversion continues where it stopped. You can delete the disc image afterwards.
5. Press **Play**. The first start takes a minute or more while it compiles the shaders. Later starts are much faster.

Did you already convert the disc with [Project Zohar](https://github.com/OpokXeno/project-zohar) on a computer? Then you can [copy the result to the phone](android/README.md#game-data) instead.

To update, install the new `.apk` over the old one. Your game data, saves and settings stay. **Uninstalling the app deletes them.**

## Found a problem?

Choose **Report a problem** in the app's menu, or press and hold the app's icon if it doesn't start. You can read the whole report first. The app then opens a filled-in issue on GitHub in your browser, where you sign in (a free account is enough) and send it. You can also [open an issue](https://github.com/RustySwitchBlade/zohardroid/issues) yourself. Everyone can read what you post there, so please don't attach game files.

## Building it yourself

[android/README.md](android/README.md) explains how to build the app, how it fits Android, and what has been measured. The guides in [docs](docs/README.md) come from the original project and describe the PC version.

## Credits and license

Zohardroid is a fork of [Project Zohar](https://github.com/OpokXeno/project-zohar) 0.4.3. The decompilation and the PC port are the work of the Project Zohar contributors, who had no part in the Android version. Only the Android changes were made here. If you want to play on a computer, get the original.

Both are under the MIT License, see [LICENSE](LICENSE). Third-party components keep their own licenses, listed in [licenses/README.md](licenses/README.md).

Like the original, this project is developed with AI assistance.

This repository was called `project-zohar-android` until December 25, 2026.
