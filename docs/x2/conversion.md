# Disc conversion

The converter turns the user's two discs into the packs that Episode II plays from. It reads a disc once, checks that it is a disc the module knows, and writes the files of the disc's archives into a pack, unchanged except that files the disc stores packed are expanded. A second step decodes pictures, fonts and models into forms that a modern graphics card takes directly and writes them into the render pack.

The converter's Episode II part is in `games/x2/convert` and builds as the library `zohar_x2_convert`. The launcher and the tool `zconv` call it through the game's converter for the program, `x2_game_converter` ([the game module interface](../base/game-module.md#the-converter), [data packs and tools](../guide/data-packs-and-tools.md)). The repository holds no game data, so the converter is the only way the data reaches the program.

[← Back to the index](README.md)

## Two discs, three packs

The game came on two discs. Both hold the same programs and a common archive group, group 0. Disc 1 adds group 1, the first half of the story, and disc 2 adds group 2, the second half. The converter writes one pack for each group, so that each disc is converted on its own and in any order.

| Pack | Group | From | Entry tag |
| --- | --- | --- | --- |
| `main.zpk` | 0 | Whichever disc is converted first | 0 |
| `disc1.zpk` | 1 | Disc 1 | 1 |
| `disc2.zpk` | 2 | Disc 2 | 2 |

The tag is the disc number that the file system selects (`zfs_set_disc`). The files of the other half of the story are not found until the game changes the disc, as on the console ([files and resources](files-and-resources.md#two-discs-in-one-file-system)). `convert_disc` writes the common pack unless a complete one is there, and then the pack of the disc's story group. Both get their names at the end, when the whole disc has been read and, for a [packed image](../base/disc.md#images-in-packed-files), its checksum was right. The identity of the common pack does not name the disc it came from, so when the second disc is converted the common pack is found complete and kept as it is.

## Identification

A disc is recognised by its structure, not by hashes. `identify` reads the name of the disc's boot program and looks it up in the table of the game's releases (`kReleases` in `x2_convert.cpp`). Each release has two discs, and both carry the program of the first disc's product code, which is the label of the release's program. The table and the sources of its codes:

| Discs | Program | Region | Source |
| --- | --- | --- | --- |
| SLUS-20892, SLUS-21133 | SLUS-20892 | North America | Supported; the program's card folder is `BASLUS-20892Xeno2` |
| SLPS-25368, SLPS-25369 | SLPS-25368 | Japan | Supported ([releases](releases.md)); the program's card folder is `BISLPS-25368Xeno2` |
| SLPS-25366, SLPS-25367 | SLPS-25366 | Japan, premium box | Public serial databases |
| SLPS-73224, SLPS-73225 | SLPS-73224 | Japan, budget reissue | Public serial databases |
| SLES-82034, SLES-82035 | SLES-82034 | Europe | Public serial databases |
| SCES-82034, SCES-82035 | SCES-82034 | Europe | One listing gives this prefix for the same numbers: uncertain, so both are listed |

The release's table entry says which disc it is. Then the structure is checked: group 0 and one story group must open and parse, the story group must be the one of the disc the boot program names (a disc with disc 1's boot program and the story of disc 2 is not complete), and for the programs the module's code plays (`SLUS-20892` and `SLPS-25368`, see [releases](releases.md)) the files the code reads on its way to the title screen must be in group 0 (`kNeededFiles` / `kNeededFilesJapan`: `font1.us` or `font1.bin`, the system sounds `sound\vsf\SYS_SE.vsf` and `.prj`, `credit.bin`, and the title's `yajima\titleobj.xtx`, `title.bin`, `titlebg2.bin` and `M-01.adx`). A disc that passes is complete and is converted; one that fails is refused with notes that name what is missing, unless the checks are skipped (`skip_checks`, `zconv convert --skip-checks`).

The hashes come last. The boot program's hash, the story group and the hashes of the two directory pieces are compared with the catalog of known variants (`kVariants`), which names the data and decides nothing else:

| Variant | Boot file | Story group | Files in group 0 | Files in the story group |
| --- | --- | --- | --- | --- |
| `SLUS-20892` | `SLUS_208.92` | 1 | 8605 | 233 |
| `SLUS-21133` | `SLUS_211.33` | 2 | 8605 | 192 |
| `SLPS-25368` | `SLPS_253.68` | 1 | 7116 | 233 |
| `SLPS-25369` | `SLPS_253.69` | 2 | 7116 | 192 |

Both discs have the same hash for the boot program and for group 0. They differ in the hash of the story group. A complete disc that no entry names is converted as untested, and its notes list the hashes that differ.

The program of the data keys the saves ([saves](saves.md)). The common pack's manifest names it (`program`), and a disc pack's manifest names its boot file and variant (`data_set`, `unknown` for untested data), which `x2_game_converter.data_identity` reads back. The folder holds the data of one program: a disc of another program writes its own common pack in place of the one there and removes the disc packs that came from the other program, because they cannot be played with it. That happens at the end, when the new disc was read whole. Two variants of one program can stand side by side: the common pack then comes from the disc converted last.

### A disc of another program

The module's code plays the North American (`SLUS-20892`) and standard Japanese (`SLPS-25368`) programs ([releases](releases.md)). Another release's program (such as the European discs or Japanese box/budget reissues) can differ in its code and in its data. For such a disc the structure check is that its archive groups open and parse. Its packs are converted, the launcher says that the game's code does not follow its program and offers no Play button, and a session refuses the data (`session.start.unsupported_program`) unless the program is started with `--start-unsupported`.

Playing such a release needs: the differences of its program from the North American one, ported into the module as a variant of the code that the program of the data selects; its text read in its own encoding and its fonts; the tables of the module keyed by game path (the texture windows of `x2_texture_windows.cpp`, which come from the values the drawing code uses, and the sites of the defect register) checked against its files; its display field rate (`ZGameDiscSpec.field_rate_millihertz`) where it differs; and its saves, which are kept apart from those of the North American program. Episode I's saves, which the North American program looks into, are not offered to another program.

## The archives

The disc's files sit in archives that a directory lists with a path, a stored size, an unpacked size and a flag that says the data may be packed. `zgc::ArchiveGroup` (`engine/zgc_archive.h`) opens a group and reads its files. For each file with the packed flag, the converter reads the stored bytes and asks `zgc::arx_is_packed` whether the data really is packed, because the flag only says it may be. A packed file is expanded with `zgc::arx_expand`, and the converter checks that the result has the size the directory states. A packed stream that ends early by at most one sector reads zero words past its end, as Episode I's converter does for a disc rebuilt by other tools ([Episode I's conversion](../x1/conversion.md#the-main-pack)), with a warning and a note. A file that is not packed goes through as it is, in pieces of at most 4 MiB.

Movies and sound streams (`.sfd`, `.adx`, `.afs`) are stored without compression in the pack, because their coding leaves nothing to gain. Everything else is offered to the compressor at the level in `ConvertOptions` (3 by default).

Each pack gets one more entry, named `.disc0`, `.disc1` or `.disc2`, which holds the directory piece of its group. The file layer looks for these names to learn which discs have been converted. The files are taken in the order they lie on the disc. The pack writer keeps a journal, so a conversion that is stopped goes on where it stopped, and the progress callback reports every file. The render pack builder reports its progress over four passes: the texture set files, the texture files, the effect files and the models.

## The render pack

`render.zpk` holds the twins: what the converter decodes offline from files whose pixels or geometry are arranged for the console's hardware. It is built from the common pack alone, so a change in a twin's format rebuilds it without reading a disc again. A twin is stored under the content key of its source file, 32 hexadecimal digits of the XXH3-128 hash of the bytes as the pack stores them. For code that knows a path before it has the bytes, an entry `twin:<game path>` holds the 16 bytes of the key. The converter's version number (`kConverterVersion`) is part of what the pack's identity is made from.

| Source | Twin |
| --- | --- |
| `font0.us`, `font1.us` (or `font0.bin`, `font1.bin` on Japanese data) | A font twin (`engine/zgc_font_twin.h`). North American files hold 384 width-span pairs; Japanese files hold 168 pairs (`0x6E300` bytes). Both place proportional glyphs from cell row 18 and small glyph strips in cell rows 30 and 31 of the first sheet |
| Every texture set file (`.xtx`) | A texture set twin with the default windows, plus the windows of the table in [Texture windows](#texture-windows) |
| Every set of a model texture file (`.txy`) | A texture set twin with a window for each texture, under the key of the set |
| Every model (`.pxy`, a second model inside one, and the models inside container files) | A model twin, under the content key of the model's bytes |
| Every effect file (`.esd`, `.esp`) | An effect twin, with the pictures of its image and palette pairs |

A file that gets no twin is listed in the report with its reason, and a file that is missing counts as a missing source.

A texture file's mipmapped pictures get their smaller levels in the twin (texture twin version 2; a twin without levels stays version 1). The levels are the windows the models' `MIPTBP1` and `MIPTBP2` registers name, found in a pass over the model files of the same name and read through the base picture's palette, as the console takes `CBP` from `TEX0` for every level. Where no model names a picture, the records that follow a mipmapped base picture (level -1) in the file's table are its levels. The manifest of the render pack names the texture and model twin versions, so a change of either rebuilds the render pack.

### Texture windows

A texture set file holds uploads into the console's texture memory. What the game then draws with is a window of that memory: a base, a buffer width, a pixel format and, for an indexed picture, the base of its palette. An upload and the windows read from it need not agree. A file can upload one rectangle of 32-bit words that the drawing code reads as several small 8-bit pictures with palettes beside them. The upload does not say so; only the drawing code knows.

The converter's table `kWindows` in `x2_texture_windows.cpp` lists such windows by file. Each line is a path, a base, a buffer width, a pixel format, a palette base and a size, taken from the values that the game's drawing code uses. The twin of a set gets one image for each line of its file, beside the default images of its uploads. The table has groups for the frame and cursor of the talk windows, the battle interface and its face cells, the field interface (the button icons of text, portraits, item pictures and their alpha masks, the font objects) and the pictures of the debug menu's texture test. At run time a draw that asks for a window that no uploaded set holds is reported on the log channel `x2.draw`, and that is how a missing line of the table shows.

### The texture file and the model file

A model texture file (`.txy`, `x2_txy.h`) holds one texture set for each layer of a model. A set is a list of uploads of 32-bit pixels that fill the texture area in bands (one to eight uploads) and a table of 0x60-byte records that name the textures inside the uploaded area, with their base block, pixel format, size, palette block, the set that holds the pixels and a mipmap level. Blocks count from the start of the texture area. `TxySetSource` performs the uploads of one set, and `txy_windows` gives one window for each texture record that is not a smaller mipmap level.

A model file (`.pxy`, `x2_pxy.h`) has a header of 0x4B0 bytes with the offsets of its tables: two ranges of parts (opaque and translucent), materials, geometry records (named pieces with their joint lists), three matrix tables, the mesh data, mesh entries and parts. A part is the unit the game draws: one mesh with one layer of the texture file and one geometry record. The data of a mesh is a stream of commands for the console's vector unit, in batches that its vertex program took one at a time. A material batch states a material (its kind, texture registers, colours and texture window). A vertex batch holds up to 30 vertices of triangle strips, with positions that carry the texture coordinate u in the fourth lane, normals that carry v, colours and, for skinned batches, weights and joint references. `PxyFile::parse` follows the stream, gives each mesh its materials and vertices in arrays, and fails with an error text when the file is not sound.

### The model twin

`build_model_twin` (`x2_model_twin.h`) writes a model in the layout the scene renderer reads (`engine/zgc_model_twin.h`, version 7, which keeps the upper word of `TEX1`, the level bias K, of each material's texture, and the emboss vectors):

- A mesh is a block, in the file's order, and a part names its block by its mesh index.
- A triangle strip is a run. A vertex batch whose vertices start new strips gives one run for each strip, and a run names the material that the last material batch before it stated.
- A material batch is a material with its two texture windows, flags, colours, kind and blend, the scroll of its coordinates, the distance fade of the vertex colour program (the start and the range in the last two words of the fourth row after the flags) and, for flag 0x2000, the place of the track value whose complement is its opacity (the quadword the fourth register row names, turned by the last word of the row before the flags). Equal materials of a model are stored once. The frames of a texture animation follow their material as materials of their own.
- A vertex batch of a material of kind 4, 9 or 12 (the embossed routines of the vertex programs) holds three quadwords per vertex from 6n + 1 on, n the batch's vertex count: the emboss vectors. The twin keeps their x, y and z for every vertex in its seventeenth section, zero for the vertices of other batches, and leaves the section empty for a model without such a batch. No model the port has run through has one.
- A skinned block has joint indices and weights. Index 0 is the part's own matrix, and index n + 1 is the n-th joint matrix the model library gives for the part.
- The matrices are the default part matrices (twice, one for each geometry record), then the joint base matrices and the default joint matrices.

The key that finds the twin of a model the game holds in memory covers only what the game leaves alone, because the game writes into a loaded model (the values of its tracks). It is the XXH3-128 hash over two keys of 16 bytes: one of the header from +0x10 to +0x80 (name, counts and offsets) and one of the mesh data. A second model inside a file is a model of its own with its own key.

### The effect twin

An effect file is a list of chunks, each with a 64-byte header that holds the size of the chunk, the bytes of pixel data, a kind, an id whose low byte is what scripts name, the width, the height, the bits per pixel and a name. The kinds are an end mark, two header kinds, a palette, two image kinds, a script table, a model with its texture file, and a whole effect file with one script. The game's image mapper registers the chunks of a file in a list of up to 256 entries and gives every image and palette a block of the list's texture area at a running size. The converter repeats that arithmetic from zero and performs the uploads in chunk order. A palette takes 256 words for 8 bits and 128 words for 4 bits. An image takes its data size, multiplied by half the ratio of its longer side to its shorter one when it is not square.

An image becomes a picture through a palette in one of three ways, tried in this order:

1. A pair that the file's scripts name: two consecutive 16-bit words of a script chunk whose low bytes are the ids of an image and of a palette with the same depth. A reference whose words are 0x100 plus an id selects the common list (`default.esp`, or `cfdef.esp` in the field), and the pairs of all files that name it are added to the twins of both lists.
2. An image and a palette of the same name (`name.bmp` and `name.clt`), which is how the game's lookup by name pairs them.
3. An image that neither rule paired is read once through every palette of its depth in the file, and the picture is flagged as a guess.

The run time finds the twin by a 64-bit FNV-1a lookup key of the file's bytes, through the entry `twin:effect:<16 hexadecimal digits>` of the render pack. The key covers every chunk header and the data of every chunk except the models and their texture blocks, because the model library writes into a model it has loaded, and the run time may first look for a file's pictures after that. The converter's report counts the pictures that came from scripts, from names and from guesses, the pairs it refused and the pictures whose block lies past what a 14-bit texture word can name.

## Twins of the files mods change

The generated layer of the mods holds the twins of the files mods change ([mods](../base/mods.md)). `build_mod_twins` makes them with the same builder as the render pack, which reads the game's files through `zgc::TwinSource` (`engine/zgc_twin_source.h`) and builds only what a changed path feeds: a changed texture set file, font or model file, the texture file of a changed model file's name (its levels come from the model), a changed effect file and, when any effect file changed, the two common packages, and the models and texture files inside a changed container. The run time finds model and texture twins by the content keys of the bytes it holds, so a changed file needs no path entry for them. For a mod of one texture set file and one model member of the title's archive the layer takes about a quarter of a second.

### Containers of mods

The modding hooks (`x2_game_modding`, `games/x2/convert/x2_modding.cpp`) name the files a mod may change member by member, as `<path>#<n>`:

| Container | Members | Reader |
| --- | --- | --- |
| `yajima\titlebg2.bin` | The models, texture files and records of the title's background, members at 64-byte steps | `title.c` |
| `yajima\synopsis.bin` | The two panels of the synopsis screen, 16-byte steps | `game_disk_change.c` |
| `yajima\im.bin` | The pictures of the intermission | `game_over.c` |
| `credit.bin` | The slides of the credits, whose data starts at the table's size plus 0x43 rounded down to 64 bytes | `logo.c` |
| Effect files `*.esd`, `*.esp` | The chunks after the file header, header included | The effect library |

The four archives are offset archives (`engine/zgc_container.h`) whose readers expand no packed member, so a member is stored as it is. A new chunk of an effect file is padded to 64 bytes with its size at +0, and the file header's size becomes the new file's. A member that did not change keeps its bytes, so a split joins back byte for byte.

## Models as glTF

The editable form of a model is a glTF file ([models as glTF](../base/model-forms.md)), written and read by `games/x2/convert/x2_model_forms.cpp` through `x2_game_modding`. The models of a path are those the render pack's builder finds: the model of a `.pxy` file and the second model it names, and the models at multiples of 16 bytes of a `.bin` file, of an effect file's chunk or of a member of a container (`model.gltf` at the start, `model@<offset>.gltf` elsewhere). A container itself has no model form: its members do.

| What | How |
| --- | --- |
| The twin | The one under the model's content key (`pxy_content_key`), from the render pack (built from the bytes when the pack has none) |
| Joints | A part node per geometry record, "part NN name", with its default part matrix, then a joint node per joint, "joint NN", with its default joint matrix |
| A block's joints | The geometry record of the first part that draws the mesh: entry 0 is that part, entry n + 1 joint n of a model of up to 64 joints, or the n-th joint of the record's joint list of a larger one, as the model library gives them (`pxy_packet_state.c`, `x2_pxyUploadBoneMatrices`) |
| Pictures | The set of the part's layer in the texture file of the model's name (`<name>.txy#<layer>`): each material's window is found among that set's images |
| An edited model | Its twin keeps the model's content key and replaces the twin of every model with the same bytes |
| Bounds | The bounds of each part that draws an edited mesh (minimum +0x20, maximum +0x30, sphere +0x40 of the part record), the mesh entry's sphere (+0x10) and the header's sphere, minimum and maximum (+0x80, +0x90, +0xA0), grown in the file where they held the old vertices. None of them is part of the content key |

## Who runs the converter

The launcher and `zconv convert` run the same steps (`app/conversion.h`). They ask the converter of each game whose disc it is: `x2_game_converter` claims a disc whose boot program is one of the game's releases, whatever its hashes, and says which disc it is, whether it is complete and which variant its data are. A disc that is not complete is refused with the converter's notes, unless `zconv convert` is given `--skip-checks`. Then `convert_disc` writes the packs, the program checks each pack written (the common pack is not checked again when it was kept, unless the disc's own pack was there already too: then a run before was stopped in this check, and nothing is written again), and the render pack is built when the one in the folder was not built from the common pack there by this converter (`render_pack_identity`, which includes the twin versions of the manifest). The render pack is made from the common pack alone, so converting the second disc leaves it as it is, and a conversion of either disc again does too.

The launcher lists the two discs with the product codes of the release the code follows and whether each is converted, and takes either disc in one field. The game can start with the common pack, the render pack and one disc's pack. A missing disc is named in the launcher: the session mounts the packs that are there, and the game's disc check (`xglCdDiskCheck`) answers from the converted discs, so the game plays the half of the story it has and, at the change to the other disc (`GameDiskChange`), waits at the screen that asks for that disc until the player quits. The disc is then converted in the launcher and the play continues from a save.

`zconv`'s other commands list a disc's archive groups, print a disc's identity and hashes, dump a model file's meshes and materials, and rebuild the render pack from a main pack (`twins`). The packs go to the game's data folder, `data/x2/` in the user folder. The game plays from `main.zpk`, the pack of each converted disc and `render.zpk`.

## How it is checked

The text pass report and the scans of the repository keep the converter free of game data ([automated checks](../guide/checks.md)). Every automated run of the game on converted data exercises the packs and the twins ([automated runs](automated-runs.md)).
