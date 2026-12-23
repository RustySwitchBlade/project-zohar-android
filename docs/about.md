# About the project

Project Zohar is an unofficial PC port of the Xenosaga trilogy, built on a byte-matching decompilation of each game. It is not affiliated with the games' developer or publisher.

[← Back to the index](README.md)

## How the port works

A byte-matching decompilation is the game's program rewritten as C source that compiles back to the same bytes as the original. That source is the game in the port. The field, the battles, the menus and the script machine run the logic the original ran, compiled for the PC's processor. Nothing interprets the console's machine code and no part of the console is emulated.

What is replaced is everything underneath the game. Each game was written against the PlayStation 2, and the port puts a PC service with the same contract in the place of each part of it:

| What the game expects | What it gets |
| --- | --- |
| 32-bit addresses, stored inside its own data | One reserved range of memory, with 32-bit references into it |
| A graphics chip that takes drawing commands for a 512 x 448 picture, with its own blending and depth rules | A renderer that takes the same drawing and produces the same picture on a modern graphics card |
| A sound chip with hardware voices, envelopes and reverb | A software voice model with the same behaviour |
| The console's floating-point rules | A float mode and compile options that give the same results |
| Files read from the disc by path | Data packs, converted once from the disc |
| A memory card | Save slots in the user's folder |

These services are the base (`base/`). The three games ran on the same console, so one base serves all of them, and each game is a module on top of it under `games/`. [The base](base/README.md) describes the services, and [The game module interface](base/game-module.md) the boundary between the two.

## Fidelity

Where the port and the original could differ, the original decides. A difference from the original is either a bug of the port or an option that is off by default.

This covers the original's own defects. Each game module keeps a register of them, and every entry falls into one of four classes:

| Class | What the port does |
| --- | --- |
| a | Reproduces the defect, because it is harmless or the game depends on it |
| b | Always fixes it, because on a PC it would crash or damage memory and nothing observable depends on it |
| c | Reproduces it by default, with a setting that fixes it |
| d | Keeps an original limit by default, with a setting that raises it |

The code reports a registered defect when it sees one happen, and a check keeps the register and the code in agreement. [Options and the defect register](x1/options-and-defects.md) has the details for Episode I.

## Game data

The project shares nothing of the original games' assets, in the repository or in a release. To play, you need a legally obtained copy of the game's disc image. The converter reads it on your computer and writes the data packs the program plays from. [From a disc to a running game](guide/getting-started.md) goes through the steps.

## License and rules

The project's code is under the MIT license (`LICENSE`). The third-party components and their licenses are listed in `licenses/README.md`.

`CONTRIBUTING.md` holds the rules for contributions. The ones that define the project are these: no file of a disc, no code of the console's development kit, no assembly from the original programs, no emulator code, no telemetry and no network code beyond RetroAchievements and the opt-in update check, and no third-party code under the GPL. [Automated checks](guide/checks.md) describes the scans that enforce them.
