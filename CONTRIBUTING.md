# Contributing

These rules keep the repository free of anything it must not hold and keep the layers of the code apart. Scripts in `tools/ci/` check most of them, and `ctest` runs those scripts when Python 3 is present. [docs/guide/checks.md](docs/guide/checks.md) describes every check.

## Legal rules

1. No disc files in the repository or in any release: no file from a disc, no extract of one, no screenshot, recording or capture of a game.
2. Text that a game shows lives in the text tables under `games/<game>/text/`, never inside a program. The build packs the tables into the game's project data pack.
3. No code of the console's development kit and no other out-of-scope library in any form: no source, no headers, no assembly blobs, nothing derived from its binaries.
4. No assembly from the original programs.
5. No trademarked names in a program or in the file names of a release.
6. No emulator code.
7. Third-party code enters only under a permissive license (MIT, BSD, zlib, ISC, Apache-2.0 and similar). LGPL libraries may be used as separate shared libraries. Code under the GPL is never copied or adapted.
8. No telemetry and no store integration. The only network requests are RetroAchievements' in the achievements module, while achievements are on, and the launcher's opt-in update check, which asks GitHub where the newest release is and sends nothing of the user's.
9. Contributions are the contributor's own work under the project license.

A new third-party component needs a row in `licenses/README.md` and a folder beside it with its license and notice texts. The configure step reads that table and stops when a folder is missing.

## Code

- The base, the program and the tools: C++20, with public headers that compile as C17.
- New code compiles with all warnings as errors (`-Wall -Wextra -Werror`).
- Format C and C++ files with `clang-format` and the repository's `.clang-format`.
- Names carry a module prefix: `zp_window_create`, `ZpWindow`.
- Game code is C17 with GNU extensions and is compiled with Clang only.
- Game code includes only the base's public headers, the headers of `engine/` and its own headers. It never includes a third-party header. The converter part of a game (`games/<game>/convert/`) is tool code and may use the hashing and compression libraries.
- The base never includes a header of a game module or of `engine/`.
- A game module never includes a header of another game module.
- Only `base/render/gpu/` includes the headers of the graphics library.
- Every setting of a game starts at the original's behaviour. A fix of a defect of the original is an option, unless the original's behaviour would crash or damage memory on a computer. Every defect the code meets is recorded in the game's register `games/<game>/ORIGINAL_DEFECTS.txt`, and a site that reports one names its entry.

## Checks before a release

| Check | How |
| --- | --- |
| No disc file, no development kit header or call prefix, no assembly file | `tools/ci/legal_scan.py source` |
| No trademarked name, no network import and no text of the text tables inside a program | `tools/ci/legal_scan.py binary --text games/x1/text --text games/x2/text <programs>` |
| The include rules above | `tools/ci/check_includes.py` |
| The register of the original's defects agrees with the code | `tools/ci/check_defect_register.py` |
| The release archive holds only release files, no disc data, no forbidden name, no network import, the license text of every component, only listed libraries, relative run paths and no folder of the build machine | `tools/ci/legal_scan.py archive --repo . --text games/x1/text --text games/x2/text <archive>` |
| Formatting | `clang-format --dry-run --Werror` on the C and C++ files |
