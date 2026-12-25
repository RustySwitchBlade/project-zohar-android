# Third-party components

Every component is pinned by version and hash in `cmake/Dependencies.cmake`,
`cmake/FFmpeg.cmake` and `tools/build/build_ffmpeg.sh`. Each folder here holds
the license and notice texts of one component, and the release archive carries
these folders under `licenses/`. `tools/ci/legal_scan.py archive` checks that
every folder is in the archive and that every shared library of the archive
belongs to a component of this table.

Nothing under the GPL is used. Where a component offers a choice of licenses,
the choice is named. FFmpeg, under the LGPL, is a set of shared libraries
beside the program, and in the Android package files of their own in
`lib/arm64-v8a/`.

| Folder | Component | Version | License | Form in the release | Used by |
| --- | --- | --- | --- | --- | --- |
| `sdl` | SDL | 3.4.8 (release-3.4.8, d9d5536) | zlib. Its bundled HIDAPI under its BSD-style choice, the YUV converter under BSD-3-Clause, the math functions under the fdlibm notice | Static library from the pinned source (release preset). A build with a shared SDL from outside the system folders carries it in `lib/` | zohar, zconv |
| `wgpu-native` | wgpu-native | v29.0.1.1 | MIT or Apache-2.0. It contains the Rust standard library and the packages listed in `CRATES.txt`, each under its own license | Static library, prebuilt binary fetched by SHA-256 | zohar, zconv |
| `imgui` | Dear ImGui | v1.92.9b (f1cc2ae) | MIT. The embedded fonts ProggyClean and ProggyForever under MIT | Static library from the pinned source | zohar, zconv |
| `zstd` | Zstandard | v1.5.7 (ac66b19) | BSD-3-Clause (the BSD choice of its BSD or GPL-2.0 dual license) | Static library from the pinned source | zohar, zconv |
| `tomlc17` | tomlc17 | R261003 (8d3766d) | MIT | Static library from the pinned source | zohar, zconv |
| `xxhash` | xxHash | v0.8.3 (e626a72) | BSD-2-Clause | Static library from the pinned source | zohar, zconv |
| `lz4` | LZ4, the `lib` folder only | v1.10.0 (ebb370c) | BSD-2-Clause | Static library from the pinned source | zohar, zconv |
| `libchdr` | libchdr with its bundled LZMA decoder (LZMA SDK 25.01), miniz 3.1.1 and dr_flac | v0.3.0 (93d8c23) | BSD-3-Clause. LZMA SDK public domain, miniz MIT, dr_flac public domain or MIT-0 | Static library from the pinned source | zohar, zconv |
| `stb` | stb_image and stb_image_write | commit 4e9b368 | MIT or public domain | Compiled into the programs from the pinned source | zohar, zconv |
| `ffmpeg` | FFmpeg: libavformat, libavcodec, libavutil, libswresample | n9.0.2 (946fcce) | LGPL-2.1-or-later | Shared libraries in `lib/` (beside the program on Windows), built by `tools/build/build_ffmpeg.sh`, for Android by `android/build_ffmpeg.sh`. `SOURCE.txt` names the source and the configure lines | zohar, zconv |
| `smaa` | SMAA, its area and search textures | commit 71c806a | MIT | The two textures compiled into the programs from the pinned source; the shaders are a port in `base/render/gpu/shaders/picture.wgsl` | zohar |
| `dxc` | DirectX Shader Compiler, `dxcompiler.dll` | v1.9.2609 | Microsoft Software License Terms for the prebuilt binary (`LICENSE-MS.txt`, distributable code, use on Windows only). The source is under LLVM's license with the University of Illinois/NCSA terms and MIT (`LICENSE-LLVM.txt`, `LICENCE-MIT.txt`) | Prebuilt DLL from Microsoft's release, fetched by SHA-256, beside the program in the Windows archive only | zohar (Direct3D 12) |
| `dav1d` | dav1d | 1.5.4 (54706fc) | BSD-2-Clause | Static, inside libavcodec | libavcodec |
| `rmlui` | RmlUi, the Core library, with its bundled robin_hood and itlib containers | 6.3 (ba95ffe) | MIT. The containers under MIT (`LICENSE-containers.txt`). `base/render/gpu/zr_gpu_styled.cpp` and `base/infra/ui/zui.cpp` adapt the shaders and filter logic of its GL3 renderer, under the same license | Static library from the pinned source | zohar |
| `rcheevos` | rcheevos, the RetroAchievements library | 12.5.0 (1433173) | MIT (`LICENSE.txt` in its folder), and the MD5 code under `LICENSE-md5.txt` | Compiled into the achievements module (`zohar-achievements.dll`, `.so` or `.dylib`, on Android `libzohar-achievements.so`), with the MD5 code of `LICENSE-md5.txt` (Aladdin), from the pinned source | zohar-achievements |
| `achievement-sounds` | The unlock sound, `ui/sounds/achievement_unlock.wav`: "Level Up 01" by rhodesmas, from freesound | the file as taken | CC BY 4.0 (`CREDITS.txt` in its folder) | Shipped as a file beside the program | zohar |
| `freetype` | FreeType | 2.14.3 (VER-2-14-3, 0a0221a) | FreeType License (the FTL choice of its FTL or GPL-2.0 dual license). The BDF and PCF drivers, `fthash.c`, the bundled zlib and the HarfBuzz-derived autofit files under the notices in `NOTICES.txt` | Static library from the pinned source, inside RmlUi | zohar |
| `aurora` | Aurora, its RmlUi WebGPU renderer (`lib/rmlui`) | main branch as read on 2026-12-07, not built | MIT | No code of it is built as is: `base/render/gpu/zr_gpu_styled.cpp` follows its approach and adapts its WGSL gradient and blur shaders | zohar |
| `fonts` | Orbitron, Saira Semi Condensed, Questrial | Google Fonts releases | SIL Open Font License 1.1 | Font files in `ui/fonts/` beside the program, unmodified | zohar (launcher) |

Portions of this software are copyright © 2026 The FreeType Project
(https://freetype.org). All rights reserved. (This is the credit the FreeType License asks for.)

The C and C++ runtime libraries of the system (glibc and libstdc++ on Linux,
the system libraries on macOS, the C runtime of Windows) are not part of the
archive.

The other tools of `tools/` (zimgcmp, zmodel, zpack, zscript, zspike, zview)
and the tests use the same components. They are not in the release archive.

## Algorithms written from a description

The decoder of the LZARI compression in `base/services/save/zsv_lzari.cpp` and the encoder in
`tests/lzari_encode.h` are code of this project. They follow the algorithm and constants of
Haruhiko Okumura's LZARI.C of 1989, whose notice reads "Use, distribute, and modify this
program freely".
