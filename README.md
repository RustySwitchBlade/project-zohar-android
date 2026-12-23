# Project Zohar

> **This is an unofficial Android fork.** It adds an Android (arm64) version to [Project Zohar](https://github.com/OpokXeno/project-zohar), a PC port. The original project supports PC only, so please don't report Android problems there.
>
> - **A very early release, and being worked on.** Expect crashes and missing parts. It is based on version 0.4.2 of the original. What works, what doesn't and how to build it: [android/README.md](android/README.md).
> - Found a problem? Choose **Report a problem** in the app's menu, or [open an issue](https://github.com/RustySwitchBlade/project-zohar-android/issues).
> - Early test versions of the app are under [Releases](https://github.com/RustySwitchBlade/project-zohar-android/releases).
> - As in the original, **no game data is included**. You need your own disc, converted on a computer first.
>
> Everything below is the original project's README and describes the PC version.

Project Zohar is an unofficial PC port of the decompiled code of the *Xenosaga* trilogy for the PlayStation 2.

> **No game data is included in this repository or in any release.** You need your own legally obtained copy of the games. Project Zohar is an independent project and is not affiliated with the games' developers or publishers.
> 
> This project is developed with AI assistance.

## Features

All enhancements are off by default, so out of the box the games look and play like the originals. Everything below can be configured from the in-game settings menu or the launcher.

### Display and graphics
- Internal resolutions from original (`512x448`) up to `4K`.
- Widescreen and ultrawide aspect ratios (`4:3`, `16:10`, `16:9`, `21:9`, `32:9`) with an adapted HUD and menus.
- High frame rates (up to 240 FPS, or unlocked), updating movement, animation, cameras, and input every frame rather than interpolating from 30 FPS.
- HDR output with configurable paper white brightness.
- Optional visual upgrades: per-pixel lighting, dynamic shadows, ambient occlusion, screen-space reflections, bounce light, anti-aliasing, mipmaps and anisotropic filtering, and a lot more.

### Gameplay and quality of life
- In-game menu settings.
- Periodic autosaves stored in their own slot, plus a Save Anywhere setting.
- Quick Heal to restore the party's HP with a single button press.
- Fast forward and an automatic battle speed multiplier.
- Separate volume sliders for master, music, sound effects, voices, and movies, plus live audio device switching.
- PS2 save import and export in the launcher (`.ps2`, `.mcd`, `.mc2`, `.bin` memory card images, folder memory cards, `.psu`, and `.max`).
- Automatic PlayStation or Xbox button prompts, Keyboard, mouse, and gamepad remapping with per-game profiles, button combos, hold/toggle/turbo modes, and stick calibration.

### Modding and tools
- Built-in mod manager.
- Replace textures with PNGs (including HD textures up to 8192px and PBR materials), 3D models with glTF, audio with WAV, movies with MKV, and text, translations, or game data tables (items, enemies, shops) with CSV files.
- In-game debug overlay (`F1`) with a free camera (`F9`), scene and script inspectors, and render views.

## Getting started

### Requirements
- **Linux**, **Windows 10+**, or **macOS** with a GPU or integrated graphics supporting **Vulkan**, **Direct3D 12**, or **Metal**.
- On Windows, the [Visual C++ Redistributable (x64, 2015–2022)](https://aka.ms/vs/17/release/vc_redist.x64.exe).
- Your own disc(s) (`.iso`, `.chd`, `.cso`, `.zso`, or folder) of the North American (NTSC-U) or Japanese (NTSC-J) release of the game you want to play (compatible undubs are supported, PAL and *Episode I Reloaded* are not).

### Converting your disc and playing
1. Unpack a release archive (or build from source below) and run `zohar`.
   - *Windows note:* Release binaries are unsigned, so Windows SmartScreen may show an "Unknown publisher" warning on first launch (click **More info** → **Run anyway**). You can verify downloads against the `.sha256` checksums attached to each release or build from source.
2. In the launcher, select an episode, choose your disc image (or folder) when prompted, and convert it. For Episode II & III, you can convert Disc 1 and Disc 2 in any order, or start playing with Disc 1 and add Disc 2 later.
3. Click **Play**.

In-game shortcuts: `Escape` (or Guide, or R1 + Start) opens Settings, `Tab` (or Share/Touchpad) toggles or holds fast forward, `F11` cycles fullscreen, and `F1` toggles the debug overlay. See [From a disc to a running game](docs/guide/getting-started.md) for default keyboard controls, save paths on Windows/macOS, and troubleshooting.

## Building from source

Requirements: CMake 3.25+, Ninja, Clang, and Git (Python 3 runs the automated checks). On Linux, building SDL from source requires the windowing and audio development packages listed in [docs/guide/building.md](docs/guide/building.md).

```sh
sh tools/build/build_ffmpeg.sh   # optional: builds FFmpeg once for movie playback
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

The first configure downloads the pinned third-party libraries automatically. Built binaries are placed at `build/dev/app/zohar`, `build/dev/tools/zconv`, and `build/dev/tools/zmod`.

See [docs/guide/building.md](docs/guide/building.md) for other presets (`debug`, `release`, `asan`), Windows and macOS instructions, and building a release archive.

## Documentation

- [From a disc to a running game](docs/guide/getting-started.md): setup, supported discs, controls, and saves
- [Running the program](docs/guide/running.md): settings, display and graphics options, input profiles, and CLI options
- [Modding guide](docs/modding/README.md): installing mods and creating your own
- [Building](docs/guide/building.md): build requirements, presets, platform notes, and packaging
- [Full documentation index](docs/README.md): architecture, base layer, Episode I, II, and III technical docs, and tools
- [CONTRIBUTING.md](CONTRIBUTING.md): contribution guidelines and legal rules

## License

Project Zohar is licensed under the MIT License; see [LICENSE](LICENSE). Third-party components retain their own licenses and are listed in [licenses/README.md](licenses/README.md) (FFmpeg is built as replaceable LGPL shared libraries).
