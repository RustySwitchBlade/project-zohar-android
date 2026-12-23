# Modding

A mod is a folder, or a single `.zpk` file, that holds your own versions of some of the game's files: a repainted texture, a reworked model, a new sound, a translated line, a cheaper item. When a game starts, `zohar`, the program that plays the games, lays your mod over the game's data: wherever the mod has a version of something, the game uses the mod's. Your converted game data is never changed, so turning a mod off gives you the game as it was.

These pages explain how to install mods, how to make your own and how to share them, for Episode I and Episode II alike. You do not need to know programming. You need the tool `zmod`, the programs you already use for pictures, sound, video, 3D or spreadsheets, and the game data you converted from your own disc.

[← Back to the documentation index](../README.md)

## Words used on these pages

| Word | Meaning |
| --- | --- |
| The console | The PlayStation 2, the machine the games were made for. Some values in the game's files are on its scales |
| Converted game data | The files the program made from your own disc of the game, when you converted it in the launcher or with `zconv`. [From a disc to a running game](../guide/getting-started.md#converting-the-disc) shows how. A mod never changes them |
| `zohar`, the launcher | `zohar` is the program that plays the games. Started without options it opens the launcher, the window where you convert a disc, change the settings, manage your mods and start a game |
| User folder | The folder where the program keeps your converted data, saves, settings and mods. [Installing and using mods](installing-mods.md#where-mods-live) gives its place on each system |
| Game path | The name of a file inside the game's data, such as `data/char/pc/kosmos.xtx`. The game writes it with `\`, these pages and the folders use `/` |
| `.zpk` | The project's file format for packs of files. Your converted game data is in `.zpk` files (`main.zpk` and, for Episode II, the disc packs), and a mod can be one too |
| Kind folder, layout | A mod and an extracted folder hold one kind folder per kind of file: `textures/`, `models/`, `sounds/`, `movies/`, `text/`, `tables/` and `files/`. Inside each, the folders follow the game path. This arrangement is the layout of a mod |
| Container, member | A game file made of numbered parts, called members. A scene archive of Episode I (`data/scene/cf2030.a`) is one. Member 8 of it is written `data/scene/cf2030.a#8` |
| Enabled list | The mods you turned on, in their order on the launcher's Mods screen. They are applied one after the other, so a mod later in the list is applied after the earlier ones and wins where both change the same thing |
| Generated files | Files the program builds from your mods when a game starts, such as a container put back together. They are kept, so later starts do not wait |
| Twin | The copy of a game file that the converter decoded for drawing. A message about "the twin of" a file is about that file's pictures |
| Release | The edition of the game on your disc, such as the North American one (SLUS-20469 for Episode I) or the Japanese one. The launcher names it under the Play button |
| Release archive | The download of the program: `zohar`, `zconv` and `zmod` in one folder |
| Episode I's terminal | Episode I's in-game computer, for mail and the database |

## What a mod can change

| Kind | Edited as | With programs such as | Page |
| --- | --- | --- | --- |
| Pictures (textures of places, characters, objects, menus, effects, fonts) | PNG files | GIMP, Krita, Photoshop, an upscaler | [Pictures](pictures.md) |
| 3D models | glTF files | Blender | [Models](models.md) |
| Sound effects, music samples, voices | WAV files | Audacity | [Sounds](sounds.md) |
| Movies | MKV video files | A video editor, FFmpeg | [Movies](movies.md) |
| Text: dialogue, names, menus, messages | CSV tables | LibreOffice Calc, Excel, a text editor | [Text](text.md) |
| Game data: prices, shops, items, enemies, techniques | CSV tables | LibreOffice Calc, Excel, a text editor | [Game data tables](tables.md) |

Advanced modders can also replace a whole game file byte for byte. [Getting the game's files](getting-the-files.md#raw-files) shows how.

## How making a mod works

Making a mod always takes four steps. [Making your first mod](first-mod.md) goes through them on one picture, with checking and sharing as steps of their own:

```text
 1. extract              2. edit                  3. make the mod          4. enable
 ─────────────           ─────────────            ─────────────            ─────────────
 zmod extract     ──►    your own programs  ──►   zmod diff         ──►    the launcher's
 copies the game's       change the files         copies only what         Mods screen
 files out as PNG,       you want, at the         you changed into a
 glTF, WAV, MKV, CSV     same place               mod folder, and
                                                  zmod check tests it
```

To share the mod afterwards, `zmod pack` turns it into one file ([Sharing a mod](sharing.md)).

The extracted folder and a mod have the same layout. A file has the same place in both, so a mod is the part of the extracted folder that you changed, plus a small description file, `mod.toml`.

## Getting zmod

`zmod` is a command line tool: you type its commands in a terminal (on Windows a Command Prompt or PowerShell window). It comes in the release archive, beside `zohar`. If you build the program from its source code, it is `build/dev/tools/zmod` ([Building](../guide/building.md)). It reads your converted game data from the user folder that `zohar` uses, so it needs no setup once the game runs.

Every command names the game with `--game x1` (Episode I) or `--game x2` (Episode II). Run `zmod` without anything after it to see every command. [The zmod commands](zmod.md) lists them all.

## The other pages

| Page | What it covers |
| --- | --- |
| [Installing and using mods](installing-mods.md) | The launcher's Mods screen: adding, enabling, ordering and removing mods |
| [Field minimap for Episodes I, II and III](field-minimap.md) | Showing walkable floors during exploration |
| [Getting the game's files](getting-the-files.md) | `zmod extract`, the folders it writes and how to find the file you want |
| [Making your first mod](first-mod.md) | The whole loop on one picture of KOS-MOS, from extracting to sharing |
| [How mods combine](combining-mods.md) | Load order and conflicts |
| [Sharing a mod](sharing.md) | `mod.toml`, folder or `.zpk` |
| [Troubleshooting](troubleshooting.md) | Error messages, a mod that seems to do nothing, questions |
| [The zmod commands](zmod.md) | Every command and option of `zmod` |

## More detail

[Mods](../base/mods.md) describes how the program reads mods, their exact layout and how the generated files are built.
