# Disc conversion

The program never reads a disc while it plays. Before the first session, the user converts their own copy of Episode I once, and the converter in `games/x1/convert` writes two data packs from it. The main pack `main.zpk` holds the data files of the game's archives, unchanged except that packed files are expanded. The render pack `render.zpk` holds twins: copies of the models, texture sets and fonts decoded into plain arrays and pictures that the graphics card can use, which the converter computes from the main pack because the files themselves are laid out for the console's graphics chip. The running game reads its files from the main pack and draws from the twins (see [files and resources](files-and-resources.md) and [rendering](rendering.md)).

The repository holds no game data, and the packs are made only on the user's machine from the user's disc. The converter stores the data files of the game's archives and nothing else. It never stores the game's program files: the boot program and the code overlays on the disc lie outside the archives, and the converter reads the boot program only to recognise the disc: its name and its hash.

Each game module brings its own converter, because the archive formats and the drawing data differ from game to game. What they share comes from the base: disc images are read through the disc module ([disc images](../base/disc.md)), and packs are written with the base's pack writer and read through its file system ([packs and the file system](../base/files.md)). The converter of Episode I is C++ in the namespace `x1`, built as the library `zohar_x1_convert` with every compiler.

[← Back to Episode I](README.md)

## Source files

| File | Content |
| --- | --- |
| `x1_convert.h`, `x1_convert.cpp` | Identification, the main pack, the render pack builder, the readers of battle stage files, card set chains and the shooting game's background containers, and the game's converter for the program (`x1_game_converter`) |
| `x1_archive.h`, `x1_archive.cpp` | The archive groups of the disc and their directories |
| `engine/include/engine/zgc_arx.h`, `zgc_arx.cpp` | The packed file format, shared by the games |
| `engine/include/engine/zgc_release.h`, `zgc_release.cpp` | The releases of a game, the program each runs, and the reading of a pack's manifest, shared by the games |
| `x1_gsmem.h`, `x1_gsmem.cpp` | A model of the texture area of the console's graphics memory |
| `x1_xtx.h`, `x1_xtx.cpp` | The texture set file |
| `x1_lex.h`, `x1_lex.cpp` | The model file |
| `x1_font_twin.h`, `x1_font_twin.cpp` | The font twin |
| `x1_texture_twin.h`, `x1_texture_twin.cpp` | The texture set twin, also for effect files |
| `x1_model_twin.h`, `x1_model_twin.cpp` | The model twin |

The headers document the formats field by field. This page gives the overview and the reasons.

## The path from the disc to the packs

The main pack is the only stage that touches the disc. The render pack is built from the main pack alone, so a change of a twin format needs no disc, only a rebuild of `render.zpk`.

```mermaid
flowchart LR
    D["User's disc image"] -->|"identify: release, archive groups, needed files"| I{"Complete?"}
    I -->|yes| M["convert_main_pack: every archive file, packed ones expanded"]
    M --> MP["main.zpk"]
    MP --> V["verify_pack (the program's)"]
    V --> R["build_render_pack: font, texture set, model and effect twins"]
    R --> RP["render.zpk"]
```

## The archives

The game keeps its data files in three archive groups. A group is a run of 2,048-byte sectors split into pieces: files in the root of the disc whose extension is two digits, the group and the piece number. Piece 0 holds the directory, pieces 1 and up hold data. `ArchiveGroup::open(disc, group)` finds the pieces by their shape, not by a fixed name: the stem shared by the most root files of that shape, other than the boot program, names the archive set. It takes the pieces of the group in order as long as they exist, checks that each is a whole number of sectors, and reads the directory, whose length in sectors is the first byte of the group.

The directory (`parse_directory`) is a list of records after that byte, ending at a zero byte. A record's first byte holds a directory flag (0x80), a packed flag (0x40) and the record length in its low six bits.

- A directory record has a byte that says how many levels to go up and the directory's name. Nesting deeper than 16 levels is refused.
- A file record has the name, then three bytes of start sector, four bytes of stored size and, for a packed file, three bytes of expanded size. Every path starts with `data\`, because the root of the tree has no record of its own.

A file that starts inside the directory or ends past the group is refused as corrupt. `ArchiveGroup::read` reads stored bytes across pieces, and `directory_hash` gives the XXH3-128 hash of the directory sectors.

## The packed format

Some files are packed with the game's own format, ARX (`engine/include/engine/zgc_arx.h`). The header is four 32-bit words: the magic `ARX\0`, the expanded size, the size of the packed stream and a word that must be zero. Then come 30 table words of frequent values, then the coded stream from word 34. The stream is read a bit at a time, most significant bit first, a word at a time. A 0 bit means that the next whole word is a literal. A run of 1 bits selects a group of 2, 4, 8 or 16 table entries, so a word from the table costs 3 to 9 bits. The stream codes whole words, so a size that is not a multiple of four is rounded up while decoding and the extra bytes are dropped.

| Function | Purpose |
| --- | --- |
| `arx_is_packed` | True for data that starts with the header (at least 34 words, the magic, a zero flags word) |
| `arx_expanded_size` | The size from the header |
| `arx_expand` | Expands, false for a damaged stream, one that ends early, or an expanded size over 64 MiB. With `past_end` given, a stream that ends early by at most one sector reads zero words past the end and says how many |
| `arx_pack` | Packs data by the same rules, for tests and tools |

The game also expands ARX data while it runs, for the packed members of scene archives (`src/main/xgl_timer0.c`).

## Identification

A disc is recognised by its structure, not by hashes. `identify(disc, identity)` reads the name of the disc's boot program and looks it up in the table of the game's releases (`kReleases` in `x1_convert.cpp`). A release is one product code in one region, and the name of its boot program is that code spelt as a file name: `SLUS_204.69` for SLUS-20469. A disc whose boot program is in the table is a disc of the game, whatever data it holds. The table and the sources of its codes:

| Release | Region | Source |
| --- | --- | --- |
| SLUS-20469 | North America | The disc whose program the module's code was made from |
| SLPS-29002 | Japan | The North American program still names it in its hard disk install: the partition `hdd0:PP.SLPS-29002.XENOSAGA1.DISC1` and the boot description in its icon file, `BOOT2 = cdrom0:\SLPS_290.02;1` |
| SLPS-29005 | Japan, Episode I Reloaded | Episode II's program looks for its saves in the card folder `BISLPS-29005Xeno` |
| SLPS-29001 | Japan, limited edition | Public disc and serial databases only. Whether its disc boots a program of its own code is not established |
| SLPS-73901 | Japan, budget reissue | Public disc databases |
| SCPS-55901 | Asia | One public database only: uncertain |

Each release names the program it runs (`zgc::Release`, `engine/include/engine/zgc_release.h`). For a game of one disc that is the release's own code.

Then the structure is checked. The three archive groups must open and parse. For a release whose program the module's code plays, the files that the code reads on its way to the title screen must be in them (`kNeededFiles`): the font `data\font1.tex`, the field's window set `data\endou\cfwin.xtx`, the sound driver's system sounds in `data\sound\sed`, the second logo movie `data\logo_msi.ipu` (the first is left out, because its name may not appear in a program), and the title's `data\yajima\title_obj.xtx` and `data\title.jpg`. A disc that passes is complete and is converted. A disc that fails is refused, and its notes name each group that cannot be read and each file that is missing. `ConvertOptions.skip_checks` (`zconv convert --skip-checks`) converts a disc that fails as far as its archives can be read, for the study of a damaged or reworked disc.

The hashes come last. The boot program's hash and the three directory hashes are compared with the catalog of known variants (`kVariants`), which names the data and decides nothing else. A complete disc whose data no entry names is converted as untested, and its notes list, for each variant of its release, the hashes that differ. The catalog:

| Variant | Boot program | Directories 00, 10, 20 | Files |
| --- | --- | --- | --- |
| SLUS-20469 | `4cf904daa5b64946deb1cd13345ea0b6` | `8e4010aeac8a8367809f074963556b8f`, `d98fa71defef55fb096cc5976d2206a7`, `bb83649616dc7437140a2d116b6b5862` | 8573, 349, 266 |
| Undub v1.0b | `4cf904daa5b64946deb1cd13345ea0b6` | `1a15a838df1832374b693b09cab21415`, `bf386219461ebb0a78ca0923789e88e8`, `e6a6da9c6ac408f0c0dec9e191f0ccc4` | 8573, 349, 266 |
| SLPS-29002 | `f17412b84faa64b8b6c8b230fe2858a4` | `f4a81d0f7450ea2de09c2b070d9db5d9`, `758f9e0e1bb00c7f4e2876106e53e657`, `1b71807babc7c2bf30d37c2a9ab6d279` | 8573, 349, 266 |

The Undub v1.0b is a fan release: the North American disc with the Japanese voices. It has the same boot program and the same 9188 paths. 238 files have other sizes: 159 sound containers (`.bin`), 53 voice streams (`.vds`), 11 voice banks (`.vdm`), 8 movies, 5 sound banks (`.SWD`) and 2 scene archives, and the files lie at other sectors. Two packed texture sets, `data\obj\mobj000\mobj_148.xtx` and `data\char\ppl\vec_m2.xtx`, have streams that end early: the last bytes of each are cut (see the main pack below).

The result `DiscIdentity` holds the boot file and its hash, the directory hashes and file counts, the release, whether the code plays its program (`supported`), whether the disc is complete, what is missing, the variant's name, and the hashes that differ. A disc without a boot file is no disc of a game the converter knows. The module's descriptor names the release the code follows (see [start-up, the frame and code overlays](start-up-and-code-overlays.md#the-descriptor-and-the-session-entry)).

### A disc of another program

The module's code plays the programs of SLUS-20469 and SLPS-29002 (`kPlayedPrograms`); [releases](releases.md) describes how it takes the Japanese program's behaviour. Another release's program can differ in its code and in its data. The structure check of such a disc is that its archive groups open and parse; the files its own program needs are not checked. Its packs are converted, and the main pack's manifest names its program. The launcher then says that the game's code does not play that program and offers no Play button, and a session refuses the data (`session.start.unsupported_program`) unless the program is started with `--start-unsupported`.

Playing such a release needs: the differences of its program from the North American one, ported into the module behind a switch of the release that the program of the data selects; its text drawn in its own encoding with its fonts; the tables of the module keyed by game path (the windows the drawing code reads, the pairings of models and texture sets, the sites of the defect register) checked against its files; and its saves, which are kept apart from those of the North American program ([saves](saves.md)).

## The main pack

`convert_main_pack(disc, options, report)` writes `main.zpk` into `options.output_dir`.

1. It identifies the disc and refuses one that is not complete unless `skip_checks` is set.
2. It opens a resumable pack writer of kind main. The pack's identity is the hash of its manifest text without the entry count. A pack whose writing was interrupted keeps its part file and journal, and the next run with the same disc skips the entries the journal holds (`files_resumed`).
3. For every file of the three groups, in the order they lie on the disc, it writes one entry under the file's game path, such as `data\font1.tex`, with tag 0, the tag the file system reads as the disc an entry belongs to. A packed file is expanded with `arx_expand`, and an expanded size that differs from the directory's is an error. A packed stream that ends early by at most one sector, as two texture sets of the Undub v1.0b do (their decoders read 24 and 28 bytes past the end), reads zero words past its end: the console's decoder read on into whatever its buffer held after the file, and the zeros that pad the file's last sector stand in for that. The file is expanded, and the conversion logs a warning on the `convert` channel and keeps a note (`ConvertReport.notes`). Other files go through in pieces of up to 4 MiB. Movies (`.pss`, `.ipu`) are stored raw, because they are compressed already. Everything else is offered to the compressor at `compression_level`, 3 by default.
4. It adds the entry `.manifest`, a text that names the game, the variant (`data_set`, `unknown` for untested data), the program, the boot file, the hashes, the file counts and the converter version (`kConverterVersion`), and finishes the pack. `x1_game_converter.data_identity` reads the program and the variant back from it; a manifest written before it named the program gives the program of its boot file's release.

The stop request (`stop_requested`) and `stop_after_files` (for tests) are checked between files. Either makes the function return `Z_ERROR_BUSY` with the part file left for the next run. The progress callback gets the stage, the path being worked on, and file and byte counts.

The check of a written pack is the program's, the same for every game: `verify_pack` of `app/conversion.h` reads every entry of a pack back, checks its content hash and checks the manifest's entry count.

Every file of the archives is stored, also the scene archives (`data\scene\*.a`), which the game reads whole while it runs. Files are stored expanded, so the game reads every file at the size its code expects and never expands a whole file itself. Only the packed members inside scene archives are expanded while the game runs.

## The render pack

The game's models, texture sets and fonts are arranged for the console's graphics chip. A model's vertices are a command stream that fills the input buffer of a program on the console's vector unit. A texture set is a list of uploads of 32-bit pixels into texture memory, which the drawing code later samples as 8-bit or 4-bit indexed pictures, through palettes, with a different arrangement of pixels for every format. Decoding that while the game runs would be slow and would need a model of the chip's memory in the program. The converter does it once, offline, and writes the results as twins.

`build_render_pack(main_pack_path, options, report)` writes `render.zpk` from a main pack alone. A twin entry is named by its content key, a 128-bit hash written as 32 lowercase hexadecimal digits (`twin_entry_name`), and two files with the same key share one twin. Path entries give the key to code that knows a game path before it has the file's bytes:

| Entry | Content |
| --- | --- |
| `<32 hex digits>` | A twin |
| `twin:<game path>` | The 16-byte key of the twin of that file |
| `twin:<model path>#set` | The key of the texture set embedded in that model file, when it has images |
| `twin:<archive>#<n>` | Member n of a scene archive, and `#<n>#set` for a set embedded in a model member |
| `twin:<stage>#<n>` | Member 0 (the stage model) or 1 (its texture set) of a battle stage file `data\yamamoto\map\mapNNN.bin`. Member 2, the camera block, has no twin |
| `twin:<container>#<n>` | Entry n of a background container of the shooting game (`data\nisimori\*.rbg`), and member k of a card set chain (`data\carddata\*.bin`) |
| `twin:effect:<16 hex digits>` | An effect file (`.esd`, `.esp`) by the lookup key of its bytes, and `twin:effect:<key>#<chunk offset>` for its chunks |
| `twin:bxx:<16 hex digits>` | The texture set of a picture archive of the shooting game, by the 64-bit hash of the set's bytes that the game also computes while it runs |
| `.manifest` | What built the pack and from which main pack |

The writer is not resumable: a stopped build leaves no file and the next starts from the beginning. The pack's identity is a hash of what it was built from and by which formats, not of what it holds: its manifest names the identity of the main pack it came from.

The builder works in this order: the two font files (`data\font0.tex`, `data\font1.tex`), the texture sets and models (`add_texture_and_model_twins`), the effect files, the picture archives, and the member path entries of the scene archives. The texture and model step makes three passes. It reads every model once to learn its key and the texture windows of its materials, builds the twin of every texture set from the windows of the models drawn with it, and builds the model twins last, with their image indices resolved against those set twins. The second and third passes decode on `options.threads` threads (0 for one per processor) and write the entries in a fixed order, so the pack is the same whatever the number of threads. A file that should have a twin and cannot be decoded is noted in the report and skipped.

### Pairing models with texture sets

A model file names texture windows (a base block in texture memory, a buffer width, a pixel format, a rectangle, a palette) but not the file that put the pixels there. The game loads the set it needs beside the model by its own rules. To decode the pictures a model shows, the converter has to know which set that is. `pair_model_with_set` decides, and the first rule that finds a set wins:

1. a model with an embedded texture set uses it
2. the set file of the same name in the same directory (`kosmos.lex` with `kosmos.xtx`)
3. a face model `<body>_face.lex` uses the set of its body
4. the model of a battle stage uses the set of the same stage file
5. the set file of the same directory whose name is the longest proper prefix of the model's name, for card models that share one sheet and head models drawn with their body's set
6. a model chunk of an effect file uses the set chunk that the effect scripts pair it with, through an image animation record or a missile block, even when the names differ

A face is a separate model that the game draws with the texture set of the body it is attached to, and one face serves several costumes. Which face goes with which body is in the game's resource tables, and the builder holds a table of those pairs (`face_body_sets`). A face model is bound to all of those sets, and each of them gets the face's windows as images.

A model without a set by these rules is one whose drawing code loads its sheets by itself. Its materials keep their windows unresolved and the drawing code finds its pictures by window values. A window that the uploads of the paired set do not cover has no image and is drawn untextured. The known data set has three such windows, each listed with its reason in `x1_model_twin.h`.

## The texture memory model

The game uploads every texture sheet as 32-bit pixels and then samples the same memory as 8-bit indexed, 4-bit indexed or 32-bit textures. Each format arranges its pixels differently inside the memory's 8 KiB pages, 256-byte blocks and 64-byte columns. A picture can therefore only be obtained by writing the uploads into a model of the memory and reading them back in the format the drawing code asked for.

`TextureMemory` (`x1_gsmem.h`) models the game's texture area of 512 KiB. Its functions fall into three groups:

| Group | Functions | Purpose |
| --- | --- | --- |
| Placement | `place_ct32`, `place_t8`, `place_t4` | Where a pixel of each format lives: a word and a bit offset, for a buffer width and a position |
| Uploads and reads | `write_rect_ct32`, `read_ct32`, `read_t8`, `read_t4` | A 32-bit upload at a block base, and a window read back in a format |
| Palettes and pictures | `read_palette`, `decode_indexed`, `decode_ct32` | A 256-colour palette in its 16 by 16 arrangement or a 16-colour one in 8 by 2, and the conversion to bytes R, G, B, A with alpha on the console's scale where 128 is opaque |

The texture set file (`x1_xtx.h`) is a table of upload rectangles of 32-bit pixels, each behind the header of its transfer packet. `XtxFile::parse` reads the rectangles (size, buffer width, destination, data) and `load_into` performs every upload into a `TextureMemory`.

## The model file

`LexFile::parse` (`x1_lex.h`) reads the model file: a header of 0xB0 bytes, four arrays of matrices, and a list of blocks, each a header of 0x190 bytes and a prebuilt command stream that fills the input buffer of a vertex program batch by batch. The parser reads every field of the header and the block headers, then executes the unpack commands of each stream on a model of that input buffer and reads every finished batch back as plain arrays. A batch is one triangle strip or a change of texture and material inside the block. The layout of the vertex arrays follows the block's material flags, because those choose the vertex program. The parser fails on damage or an unknown stream command, and records everything it can read but not explain as a note, so a file without notes is accounted for byte by byte.

## The twins

### Font twin

A font file holds two upload packets of 320 by 192 pixels of 32 bits and a table of pairs of inked columns for the proportional glyphs: 256 pairs in the North American files, 96 in the Japanese ones (`kFontLayout`, `kFontLayoutJapan` in `x1_font_twin.h`). The converter tells the two by the file's size. The console sampled each upload block as a 4-bit texture of 640 by 768 through one of two palettes, which made the low or the high two bits of each texel visible, so the two blocks hold four sheets. `build_font_twin` performs the uploads into the memory model, reads them back as 4-bit texels and resolves them through the two palettes. The twin (magic `ZFN1`, version 1) holds four sheets of 640 by 768 bytes of coverage, the four grey levels spread to 0, 85, 170 and 255, in cells of 20 by 24 pixels, 32 by 32 cells per sheet, and the width table copied from the file. Its content key is the XXH3-128 hash of the whole font file. `encode_font_file` does the reverse for the glyph tools of [translations](translations.md).

### Texture set twin

A texture set comes as a file or embedded in a model file. Its twin (magic `ZTX1`, version 1) is built from a list of windows: the builder performs the uploads and reads each window back in its format. Each image record holds its size, the stored pixels (always RGBA, indexed windows resolved through their palette), flags that say where the window came from, and the window it was read from: the base block counted from the set's own start, the buffer width, the pixel format, the left and top edges and the palette block. Those values are what the game sets when it draws, so the game finds a picture by the same numbers. The windows of a set come from the first of these rules that applies:

1. a table in `x1_texture_twin.cpp`, for sets drawn by 2D code and for the monitor sheets, each entry naming the drawing code that uses it
2. the distinct windows of the materials of the models drawn with the set, sorted by base block, format, buffer width, top, left, width, height and palette block, so an image's index does not depend on the order the models were read in
3. default windows: the whole rectangle of every upload as 32-bit pixels and, when the set has palette uploads, every other upload once per palette read as the indexed sheet it would be, flagged as a guess

Effect files get twins of the same layout. The builder repeats the bookkeeping of the game's image mapper, which places an effect's images and palettes in texture memory, from address 0, performs the uploads in chunk order and reads one window per pair of an image and a palette: the pairs that the effect scripts name, then an image and a palette of the same name, then a guess through every palette of the image's depth. See [effects](effects.md).

### Model twin

A model twin (magic `ZMD1`, version 2) holds the model's vertex streams decoded into plain arrays and its materials as a table. Block i of the twin is block i of the file, with the header fields that select how the block is drawn repeated, so the two can be matched by index while the game runs. A block is a list of runs, one strip each, and each run names a material. Materials are stored once per model, and a material names a window of the bound texture set, not pixels. The sections of the twin, listed in `x1_model_twin.h`, hold the blocks and runs, the materials and matrices, the vertex arrays (positions, texture coordinates, normals, colours, joint indices and weights, morph targets) and the bindings to texture sets: each set's key, the pairing rule that found it and the image indices of every material's main and reflection window. Values are moved without conversion, with two exceptions: joint references become indices into the block's matrix list, and window bases stated as absolute addresses are counted from the texture area like the others.

The content key of a model is the XXH3-128 hash over the parts of the file that the game never changes in place: the header from +0x40 to the end of the block offset table, then for each block its flags without the hidden bit, the part and matrix indices, the primitive tag and material flags, the texture parameters, the shape bytes and the vertex stream. The game changes the other fields while it plays, and the draw item carries their live values. Models that differ only in those fields share one twin.

## Twins of the files mods change

A mod changes files of the game, and the generated layer of the mods holds their twins ([mods](../base/mods.md)). `build_mod_twins` makes them with the same builder as the render pack: the builder reads the game's files through `zgc::TwinSource` (`engine/zgc_twin_source.h`), the entries of the main pack for the render pack, or the game's files with the mods mounted for a mod's twins, and a scope says which twins to build. It plans over every file as the render pack's build does, then builds only the twins whose inputs include a changed path:

| Twin | Built when |
| --- | --- |
| Texture set | One of its files changed, or a model paired with it is affected (its windows are the set's candidates). Every set of the card game when a model of the card game changed |
| Model | One of its files changed, a script of an effect file that pairs it changed, or a set it is bound to is built. Its sets' images are found for it even when they are not built |
| Effect file | It changed. The two shared packs (`default.esp`, `cf_def.esp`) when any effect file changed, since their pairs come from every file's scripts |
| Picture archive set | An archive that holds it changed |
| Font | It changed |
| Scene archive member paths | The archive changed |

A member of a scene archive copies a file that has a twin of its own, so the render pack builds no twin for members. A member that a mod replaced copies no file, and its twin is built after the twin of the member it replaced, found through `twin:<archive>#<n>` below the layer: a texture set member gets the windows of that twin's images, a model member is bound to the sets that twin was bound to, or to their replacements in the same archive, a model's embedded set likewise. For a mod of one texture set file and one model member of a scene archive the layer takes about half a second.

### Containers of mods

The modding hooks (`x1_game_modding`, `games/x1/convert/x1_modding.cpp`) name the files a mod may change member by member, as `<path>#<n>`, the n of the twin path entries:

| Container | Members | A new member |
| --- | --- | --- |
| Scene archives `data\scene\*.a` | The files of the scene in the order of the table (`engine/zgc_container.h`, offset archive). A packed member is given expanded | Stored as it is, padded to 64 bytes: the resource loader (`next_arc_size`) expands a member that starts with the packed header and copies any other, and the archive's block is sized from the file |
| Battle stage files `data\yamamoto\map\*.bin` | 0 the stage model, 1 its texture set, 2 the camera block | Placed after the one before at 16 bytes, the header's offsets and file size written again |
| Card set chains `data\carddata\*.bin` | The texture sets in the order of the chain | Padded to 16 bytes, its stated size written at +4 |
| Backgrounds of the shooting game `data\nisimori\*.rbg` | The entries in the order of the table | Padded to 0x800 bytes, the table's offsets written again |
| Effect files `*.esd`, `*.esp` | The chunks after the file header, header included, in file order | Padded to 64 bytes with its size at +0; the file header's size becomes the new file's |

A member that did not change keeps its stored form, so a split joins back byte for byte; `test_mods_data` checks it on every container of the user's main pack.

## Models as glTF

The editable form of a model is a glTF file ([models as glTF](../base/model-forms.md)), written and read by `games/x1/convert/x1_model_forms.cpp` through `x1_game_modding`. A model is a `.lex` file, a model member of a scene archive, a battle stage file (member 0) or a background container of the shooting game, or a model chunk of an effect file, whose model lies behind the chunk's header of 64 bytes, as far as the chunk's data size (`model@64.gltf`). A container itself has no model form: its members do.

| What | How |
| --- | --- |
| The twin | The one of the path entry `twin:<path>`, or `twin:effect:<lookup key>#<offset of the chunk>` for an effect chunk, from the render pack (built from the bytes when the pack has none, and then without pictures) |
| Joints | The file's matrix table: the arrays A, "part NN", and C, "joint NN", in the table's order, and an entry of the arrays B ("part NN (B)") or D ("joint NN (D)") where a block's matrix list names one |
| A block's joints | Its matrix index list: entry 0 places a rigid block, and a skinned vertex's joint index is a place in the list |
| Pictures | The set of binding 0 of the twin: `<model>#set` for an embedded set, a member of the same container, a set chunk of the same effect file (`<effect file>@<offset>`), or a set file found by the pairing rules' names and checked by its twin's key |
| An edited model | Its twin is stored under the XXH3-128 key of its bytes, and `twin:<path>` (or the effect chunk's entry) names it |
| Bounds | The box (+0x70, +0x80) and sphere (+0x90) of each edited block, its entry of the block sphere table (+0xA0 of the header) and the header's box and sphere, grown in the model's file where they held the old vertices. The header's bounds are compared with the vertices placed by their part's matrix |

A model with more than 256 joints (the maps of a few places, whose parts each have a matrix) writes its joints as unsigned shorts.

## Who runs the converter

| Caller | What reaches the converter |
| --- | --- |
| The launcher (`app/launcher.cpp`) and `zconv convert <disc> <folder> [--skip-checks]` | The game's converter `x1_game_converter` (`base/include/zohar/zgame.h`), through the program's conversion steps (`app/conversion.h`): `identify` to find the game and the disc, `convert_main_pack`, `verify_pack` of the main pack, then `build_render_pack` when the render pack there was not built from this main pack by this converter (`render_pack_identity`), with a stop request and progress. The launcher's button "Prepare the graphics" builds the render pack alone from the main pack that is there |
| `zconv twins <main.zpk> <folder> [--verbose] [--threads <n>]` | `build_render_pack` and `verify_pack`, with a summary of the report |
| `zconv identify <disc>`, `zconv list <disc> [--totals]` | `identify`, and `ArchiveGroup` of each group |
| `zconv verify <pack>` | `verify_pack` of `app/conversion.h` |
| `zconv xtxinfo`, `texture`, `texturetwin`, `texturepng`, `modeltex` | The texture set parser, the memory model, and the texture and model twins, for looking at sets, windows and materials |
| `zconv fonttwin`, `fontpng`, `glyphs`, `glyphcells` | The font twin builder and decoder |
| `zmodel` | The model parser and the model twin builder |

`zconv info`, `ls` and `hash` read the disc through the base's disc module only, and `zconv saves` works with the console's memory card saves (see [saves](saves.md)). The commands are described in [data packs and tools](../guide/data-packs-and-tools.md). When a session starts without a render pack beside the main pack, the program logs a warning and the game runs without textures and text.

## How it is checked

Tests build synthetic discs, archives, fonts, texture sets and models, convert them and read the results back: the packed format, the resumable writer, the memory model, the parsers, the pairing rules and the twins. Tests that run the game against the user's converted packs check the converter's output from the game's side. See [automated checks](../guide/checks.md).
