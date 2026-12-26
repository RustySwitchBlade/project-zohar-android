# Disc conversion

The converter turns the user's two discs into the packs that Episode III plays from. It reads each disc once, checks that it is a disc the module knows, and writes the files of the disc's archives into data packs with their bytes unchanged. A second step decodes fonts, picture sheets, model textures, models and effect files into forms that a modern graphics card takes directly and writes them into per-pack render packs.

The converter's Episode III part is in `games/x3/convert` and builds as the library `zohar_x3_convert`. The launcher and the tool `zconv` call it through `x3_game_converter` ([the game module interface](../base/game-module.md#the-converter), [data packs and tools](../guide/data-packs-and-tools.md)). The repository holds no game data, so the converter is the only way game data reaches the program.

[← Back to Episode III](README.md)

## Two discs, three data packs and three render packs

The game came on two discs. Both hold the same program under each disc's product code and the same common archive group (group 0, pieces 00 to 02). Disc 1 adds group 1 (pieces 10 to 13, the first half of the story) and disc 2 adds group 2 (pieces 20 to 23, the second half). The converter writes one data pack per group and one render pack per data pack, so each disc converts on its own and in any order.

| Pack | Built from | Contents | Entry tag |
| --- | --- | --- | --- |
| `main.zpk` | Group 0 of whichever disc is converted first | Common game files and `.disc0` | 0 |
| `disc1.zpk` | Group 1 of disc 1 | First half of the story and `.disc1` | 1 |
| `disc2.zpk` | Group 2 of disc 2 | Second half of the story and `.disc2` | 2 |
| `render.zpk` | `main.zpk` | Twins of the common files | 0 |
| `render1.zpk` | `disc1.zpk` | Twins of disc 1's event packs and `.twins1` | 0 for twins, 1 for path entries and `.twins1` |
| `render2.zpk` | `disc2.zpk` | Twins of disc 2's event packs and `.twins2` | 0 for twins, 2 for path entries and `.twins2` |

Unlike Episode II, whose story disc packs hold no files that need twins, Episode III's story groups hold `.xep` event packs containing models and textures. Giving each disc pack its own render pack (`render1.zpk`, `render2.zpk`) keeps each disc self-contained.

The tag selects which disc's entries are visible (`zfs_set_disc`, [files and resources](files-and-resources.md#two-discs-in-one-file-system)). `convert_disc` writes `main.zpk` unless a complete one with the same identity is already present, and then writes the disc's story pack. The identity of `main.zpk` names the release's program rather than the disc it came from, so converting the second disc leaves `main.zpk` and `render.zpk` untouched.

## Identification

A disc is recognised by its structure, not by hashes. `identify` reads the disc's boot program name and looks it up in `kReleases` (`games/x3/convert/x3_convert.cpp`). Each release has two discs carrying the program of the first disc's product code. Episode III had no European release.

| Discs | Program | Region | Source |
| --- | --- | --- | --- |
| SLUS-21389, SLUS-21417 | SLUS-21389 | North America | Supported (`BASLUS-21389Xeno3`) |
| SLPS-25640, SLPS-25641 | SLPS-25640 | Japan | Supported ([releases](releases.md), `BISLPS-25640Xeno3`) |
| SCAJ-20179, SCAJ-20180 | SCAJ-20179 | Asia | Public disc and serial databases |

The release table says which disc it is. Structure is checked next: group 0 and one story group (1 or 2) must open and parse, the story group must match the disc named by the boot program (a disc with disc 1's boot program and group 20 is incomplete), and for the supported programs (`SLUS-21389` and `SLPS-25640`) the files read on the way to the title screen (`kNeededFiles` / `kNeededFilesJapan`) must be present in group 0: `mnu\us\font1.bin` (or `mnu\jp\font1.bin`), `menutext.txd`, `devchk.txd`, `snd\dat\Master.dap`, `mnu\credit.bin`, `titleobj.xtx`, `title1.png` and `mov\titlebg1.sfd`. A disc that passes is complete and is converted. One that fails is refused with notes naming what is missing, unless `skip_checks` (`zconv convert --skip-checks`) is set.

Hashes are checked last against the catalog of known variants (`kVariants`), which names the data and decides nothing else:

| Variant | Boot file | Story group | Files in group 0 | Files in the story group |
| --- | --- | --- | --- | --- |
| `SLUS-21389` | `SLUS_213.89` | 1 | 9,867 | 3,649 |
| `SLUS-21417` | `SLUS_214.17` | 2 | 9,867 | 1,709 |
| `SLPS-25640` | `SLPS_256.40` | 1 | 10,455 | 3,683 |
| `SLPS-25641` | `SLPS_256.41` | 2 | 10,455 | 1,728 |

Both discs of each release share the same boot program hash (`ef0908dd554e43f29c895ea49b15d22a` for North America, `b11cc3cf3490b4f54b520f1b4dfb5b2f` for Japan) and group 0 directory hash (`510139d830c904627ccfb4959d8be5b5` for North America, `41dbf9f605c2b4e3862b7a204aeedbf8` for Japan), and differ in their story group directory hash. A complete disc not named by the catalog is converted as untested, with notes listing the hashes that differ.

The program label keys the save store ([saves](saves.md)). The common pack's `.manifest` records `program`, and each disc pack's `.manifest` records `boot_file` and `data_set` (`unknown` for untested data), which `x3_game_converter.data_identity` reads back. One data folder holds one program: converting a disc of another program replaces `main.zpk` and removes any disc packs that belonged to the previous program, at the end, when the new disc was read whole.

### A disc of another program

The module's code plays the North American (`SLUS-21389`) and Japanese (`SLPS-25640`) programs ([releases](releases.md)). Another release (such as the Asian `SCAJ-20179` discs) can differ in its code, text encoding and paths. For such a disc the structure check verifies only that its archive groups open and parse. Its packs convert cleanly, the launcher notes that the module's code does not follow that program and offers no Play button, and a session refuses the data unless started with `--start-unsupported`.

Playing another release requires porting its code differences as a variant selected by the data's program, supporting its text encoding and font files, checking path-keyed tables (`x3_texture_windows.cpp` and the defect register) against its files, and keeping its saves separate from the North American program (Episode II save transfer is not offered to another program).

## The archives

The disc's files sit in archive groups sharing Episode II's format (`zgc::ArchiveGroup` opened with `zgc::ArchiveNames::Changes`, where each path is stored as changes from the previous path). Unlike Episode I and Episode II, no archive record on Episode III's discs is stored packed at the archive level, and the game has no whole-file archive unpacker: the game unpacks its own `Xc` containers at run time, so the converter copies every file's bytes as stored in pieces of at most 4 MiB. If a directory record carries the packed bit, the bytes are kept as stored and a note is recorded.

Movies (`.sfd`), sound streams (`.adx`), packed event archives (`.xep`) and images (`.jpg`, `.png`) are written with `ZPK_ENTRY_RAW`, because their coding leaves nothing to gain from pack compression. Everything else is compressed at the level in `ConvertOptions` (3 by default).

Each data pack gets one extra entry, `.disc0`, `.disc1` or `.disc2`, holding the directory piece of its group, plus `.manifest`. The files are taken in the order they lie on the disc. The writer keeps a journal (`zpk_writer_open_resumable`), so an interrupted conversion resumes where it stopped, reporting every file through the progress callback. The common pack and the disc's own pack get their names at the end, when the whole disc has been read and, for a [packed image](../base/disc.md#images-in-packed-files), its checksum was right.

## The XC container

Episode III packs and sections most model, map, motion and event data inside `Xc` containers (`games/x3/convert/x3_xc.h`, `x3_xc.cpp`). The little-endian header holds:

- `+0x00` magic `"Xc"` and `+0x02` 16-bit version
- `+0x04` 32-bit unpacked size and `+0x08` 32-bit stored size
- `+0x0C` 16-bit section count and `+0x0E` 16-bit tag (`"Xp"` when section names follow, otherwise `0`)
- `+0x10` `0x30` bytes of null-terminated section names, present only when the tag is `"Xp"`

The payload begins at `0x40` with names and at `0x10` without (the `.xep` event packs). The header size plus stored size equals the container length. Five version codes exist:

| Version | Constant | Encoding |
| --- | --- | --- |
| `0x0001` | `kXcStored` | Uncompressed payload |
| `0x0101`, `0x0201` | `kXcLz12`, `kXcLz12B` | LZ with 12-bit distances (`L + 3` bytes, distance `D`, `D = 0` ends the stream). Unused on the discs |
| `0x0301` | `kXcLz16` | LZ with 16-bit distances (byte `n` and 16-bit `d`, length `n + 1`, distance `d + 1`, `n = 0` ends the stream). Used by `.xep` event packs |
| `0x0401` | `kXcLzTwoForms` | LZ with both copy forms: the bit after a copy bit selects the two-byte form (distance `D + 1`) when set or the three-byte `0x0301` form when clear. Used by field `.map` files |

In every LZ form, each flag byte supplies eight bits from bit 7 down: a set bit emits a literal byte and a clear bit copies from earlier output (copies may overlap themselves). The converter checks every input and output bound, rejects trailing bytes and refuses a `0x0401` copy on bit 0 of a flag byte unless it is the end code (which occurs in 30 field maps and matches the game's decoder). An unpacked named payload starts with one `(offset, size)` pair of 32-bit words per section, with `0` for an empty section.

## The render packs

`render.zpk` is built from `main.zpk`, `render1.zpk` from `disc1.zpk` and `render2.zpk` from `disc2.zpk`, so a twin format change rebuilds render packs without reading a disc again. Each twin is stored under the 32-character lowercase hexadecimal XXH3-128 content key of its source bytes with entry tag 0. For code that looks up a twin by game path, an entry `twin:<path>` holds the 16-byte key (tag 0 in `render.zpk`, tag 1 in `render1.zpk`, tag 2 in `render2.zpk`, because the two discs reuse paths for different files). Each disc render pack also carries a zero-byte mark `.twins1` or `.twins2` with its disc's tag.

The manifest records `converter_version`, `container_version`, `font_twin_version`, `texture_twin_version`, `model_twin_version`, `pxy_twin_revision`, `texture_windows_revision` and the source pack's identity. A change to any of these versions or to the source pack causes `render_packs_current` to mark that render pack stale. Progress is reported across three passes: loose `.pxy` models, all other twin-bearing files and effect files.

| Source | Twin | Path entry |
| --- | --- | --- |
| `mnu\us\font0.bin`, `mnu\us\font1.bin` (or `mnu\jp\font0.bin`, `mnu\jp\font1.bin`) | Font twin (`x3_font_twin.h`, shared `engine/zgc_font_twin.h`) | `twin:<path>` |
| Every picture sheet (`.xtx`) | Texture set twin with default windows plus table windows | `twin:<path>` |
| Every set of a `.txy` file, a `txy` section of an `Xc` container (`.chr`, `.wpn`, `.map`, `.bin`, or containers inside `.chp` packs such as `mdl\pac\items.chp`), or a 16-byte-aligned `.txy` inside `.xep` event packs and `.esd`/`.esp` effect files | Texture set twin (version 2 when mipmapped) under the set's key | `twin:<path>#<set>` or `twin:<path>\|txy#<set>` |
| Every model (`.pxy`, `pxy` section of `.chr`, `.wpn`, `.map`, `.bin` and `.chp` containers, 16-byte-aligned models in `.xep` and `.esd`/`.esp`, and any chained second model at `+0xD0`) | Model twin (`x3_model_twin.h`, version 7) under `pxy_content_key` | `twin:<path>`, `twin:<path>\|pxy`, or `#1` for a second model |
| Every effect file (`.esd`, `.esp`) and every `esp` section of a `.sme` motion container | Effect twin (`x3_effect_twin.h`) | `twin:<where>` and `twin:effect:<16 digits>` |

### Font twins

`mnu\us\font0.bin` and `mnu\us\font1.bin` (`x3_font_twin.h`, `x3_font_twin.cpp`) have no header and a fixed size of `0x78C00` bytes:

- `0x00000`: 1,024 glyph images of 20 x 24 bytes packing four 2-bit ink planes per byte (glyph `n` is image `n & 1023` of plane `n >> 10`, with levels 0, 85, 170 and 255).
- `0x78000`: 512 width-span pairs (first and last inked column of the proportional glyphs, which start at cell 576).
- `0x78400`: the 512 x 32 1-bit mark sheet of 256 8 x 8 marks, decoded into cell rows 30 and 31 of sheet 0 (from cell 960, which plane 0 leaves empty).

### Texture windows

A picture sheet (`.xtx`) uploads texels into texture memory, and the drawing code reads windows out of that memory by base block, buffer width, pixel format and palette block. `games/x3/convert/x3_texture_windows.cpp` (`kTextureWindowsRevision` 4) lists the windows that uploads alone do not declare:

- `kWindows` lists the three 8-bit 144 x 192 readings of `mnu\**\titleobj.xtx` (palettes at blocks `0x308`, `0x30C` and `0x318`) used by the title menu.
- `kPaletteSheets` expands multi-palette 8-bit sheets into one window per palette block: `mnu\**\window*.xtx` (1024 x 256 across 37 palettes, for menus, window frames, icons and faces) and `mg1\**\picture.xtx` (512 x 256 across 24 palettes, including block `792` used by the Japanese `GeMix!?` title logo).

At run time, any window requested by drawing code that no uploaded set holds is logged on `x3.draw`.

### Models and model twins

Episode III's `.pxy` models and `.txy` texture files use the same base layout as Episode II (`engine/zgc_pxy.h`, `engine/zgc_txy.h`, `engine/zgc_pxy_twin.h`, model twin version 7), with four Episode III specifics (`x3_pxy.h`, `x3_model_twin.h`):

- **New vertex forms.** Beside standard floating-point batches, Episode III adds 16-bit fixed-point batches (scaled to the exact floats the vector unit produced) and batches without normals (stored with normal `(t, t, t)` as the vertex programs read them).
- **Vertex-format word.** Each material keeps its `vertex_format` word in `ModelTwinMaterial::vertex_format` (bit `0x1` requests the Map program's depth offset). Only bits in `kPxyKnownVertexFormat` are accepted: a model with any other bit gets no twin and is counted in `model_unknown_format`.
- **Chained models and water.** A model header may name a second model at `+0xD0` (animated parts inside a map), which becomes a model of its own with its own twin. The water offset at `+0xC0` is 0 on most Episode III models, meaning no water.
- **Mipmap levels.** For `.txy` files inside an `Xc` container, mipmap levels (`MIPTBP1` and `MIPTBP2`) come from the `pxy` section of the same container. For loose `.txy` files, they come from the loose `.pxy` file of the same name. Where no model names a texture, the converter falls back to the table's level records.

The model content key (`zgc::pxy_content_key`) hashes header `+0x10` to `+0x80` and the mesh data (`+0x4C` to `+0x3C`), skipping fields the game mutates at run time. Because the key depends only on the model's bytes, models inside containers or event packs are found at run time in the same way as loose models (`port/x3_models.c`).

### Effect twins

Effect files (`.esd`, `.esp`, and `esp` sections unpacked from `.sme` motion containers) share Episode II's chunk layout and image mapper (`x3_effect_twin.h`, `engine/zgc_effect_twin.h`). List 0 (the common package, `ef\esp\default.esp` and `ef\esp\cfdef.esp`) starts at `0xE0000` bytes and other lists at `0xF0000`, with bit `0x100` in script references selecting list 0. Image and palette pairs are resolved in the same three-step order (script pairs, matching `.bmp`/`.clt` names, guessed fallback), and the run time (`port/x3_effect.c`) locates each twin through `twin:effect:<16 digits>` using the 64-bit FNV-1a lookup key that skips embedded model and texture chunks.

## Twins of the files mods change and modding hooks

When mods are active, `build_mod_twins` (`x3_convert.cpp`) rebuilds twins for changed paths into the generated mod layer ([mods](../base/mods.md)) through `ChangedTwinSource`. `feeds_twins` matches fonts, `.xtx`, `.txy`, `.pxy`, `.chr`, `.wpn`, `.map`, `.bin`, `.chp`, `.xep`, `.esd`, `.esp` and `.sme`. Changing a loose `.pxy` or `.txy` also includes its partner file of the same name so mipmap requests stay in sync, and changing any `.esd`, `.esp` or `.sme` rebuilds all effect twins so common-package pairs stay complete.

`x3_game_modding` (`games/x3/convert/x3_modding.cpp`) registers Episode III's modding hooks:

| Hook | Scope | Code |
| --- | --- | --- |
| Containers | Effect files (`*.esd`, `*.esp`) split and joined member by member as chunk lists (`zgc::chunk_list_split`, `zgc::chunk_list_join`). Packed `Xc` containers are not split as member containers: a mod replaces one whole or edits its models through glTF | `x3_modding.cpp` |
| Movies | `.sfd` movies exported and validated as MKV ([movies](movies.md)) | `x3_movie_form.cpp` |
| Sound | DTPK sound banks and `.adx` streams as WAV ([sound](sound.md)) | `x3_sound_forms.cpp` |
| Models | Loose `.pxy` files and `pxy` sections of containers as glTF | `x3_model_forms.cpp` |
| Text | Scripts, menus, Database, narrations, captions, puzzle messages and program tables as CSV ([text](text.md)) | `x3_text_forms.cpp` |
| Tables and glyphs | Battle data and shop tables as CSV, plus font glyph patches ([data tables](tables.md)) | `x3_tables.cpp`, `x3_glyph_patch.cpp` |

## Models as glTF

The editable form of a model is a glTF file ([models as glTF](../base/model-forms.md)), handled by `games/x3/convert/x3_model_forms.cpp`. It exports the models of a loose `.pxy` file (and its chained second model) and the models of the `pxy` section of a `.chr`, `.wpn`, `.map` or `.bin` `Xc` container (`model.gltf` at offset 0, `model@<offset>.gltf` at later offsets, measured from the start of the `.pxy` file or from the start of the `pxy` section).

| What | How |
| --- | --- |
| The twin | Looked up under `pxy_content_key` from the mounted render packs, or built from the bytes if absent |
| Joints | One part node per geometry record ("part NN name") with its default part matrix, then one joint node per joint ("joint NN") with its default joint matrix |
| A block's joints | From the first part that draws the mesh: entry 0 is that part, entry `n + 1` is joint `n` when the model has up to 64 joints, or the `n`-th joint of the geometry record's joint list for larger models |
| Pictures | Found by path entry `<name>.txy#<layer>` for a loose `.pxy`, or `<container>\|txy#<layer>` for a container |
| An edited model | Writes a replacement twin under the original model's content key without rewriting the model or container bytes (because containers are packed and the converter writes no packed `Xc` container) |
| Bounds | Original culling bounds stay in the container. If edited vertices move outside the model's bounding box, the import adds a note |

## Who runs the converter

The launcher and `zconv convert` run the same pipeline (`app/conversion.h`). Each game's converter is asked whether it recognises the disc: `x3_game_converter` claims any disc whose boot file is in `kReleases`, reports which disc it is, whether it is complete and which variant it matches. Incomplete discs are refused unless `--skip-checks` is passed. `convert_disc` then writes the data packs (skipping `main.zpk` when already complete), the program verifies each written pack, and `game_build_render_pack` builds only the render packs that `render_packs_current` reports as missing or stale.

The packs go into `data/x3/` in the user folder. The game can start with `main.zpk`, `render.zpk` and one disc's pair (`disc1.zpk` with `render1.zpk`, or `disc2.zpk` with `render2.zpk`), playing that disc's half of the story and waiting at the disc change screen when the other disc is needed.

## How it is checked

`tests/test_x3_xc.cpp` tests all five `Xc` stream decoders, error handling, section tables and font twins on synthetic data, and on converted packs verifies that every `Xc` container unpacks cleanly (1,824 stored and 404 two-form containers in `main.zpk`, plus every 16-bit LZ `.xep` event pack in the disc packs) and both font twins build. `tests/test_x3_model_twin.cpp` tests fixed-point and no-normal model batches and checks every model twin and bounding box across converted packs. `tests/test_x3_text_forms.cpp` and `tests/test_x3_table_forms.cpp` verify the modding text and table round-trips. Repository scans keep game data out of the converter ([automated checks](../guide/checks.md)), and every automated run exercises the packs and twins ([automated runs](automated-runs.md)).
