# Mods

> A step-by-step guide to making and installing mods, in plain words and without the internals, is [Modding](../modding/README.md).

A mod changes a game's files without touching the packs the converter made. It is a folder or a pack with a manifest at its top; a folder holds one folder per kind of file (pictures, models, sounds, movies, text, files) with the game paths inside. The player keeps the mods of each game in one folder, chooses which are active and in which order, and every session mounts them above the game's packs. Above the mods the program mounts a generated layer: the containers it recomposed from the members the mods replace, the files it imported from the mods' editable forms, and the twins of every file the mods change. The layer is built once for a set of mods and kept in a cache folder.

The mod module is `base/include/zohar/zmod.h`, implemented in `base/services/mod/zmod.cpp`. It knows no game: what it needs of a game's files comes from the game's modding hooks (`ZGameModding` in `base/include/zohar/zgame.h`, [the game module interface](game-module.md#the-modding-hooks)). The program's side, the setting of the active mods, `--mod` and the session's mounts, is `app/mods.cpp`, which also holds the model of the launcher's manager: the list of active ids and its edits, the mods a folder holds (with the ones that name another game) and the conflicts of an enabled set with the mods' names. The functions are the same for the program and for tools: `zmod`, the modding tool ([Modding](../modding/README.md), [Data packs and tools](../guide/data-packs-and-tools.md#zmod)), extracts what can be edited of the game's files in the layout of a mod, makes a mod from an edited copy, checks a mod against the game's files with these functions and packs a mod folder with `zmod_pack_folder`.

[← Back to the index](README.md)

## The layout of a mod

A mod folder holds `mod.toml` and one folder for each kind of file it changes. Inside a kind folder lies the game path of the file the change belongs to, with `/` (or the system's separator) between the parts where the game writes `\`:

```text
my-mod/
├── mod.toml                                  the manifest
├── textures/
│   └── data/char/pc/kosmos.xtx/03.png          picture 3 of the twin of data\char\pc\kosmos.xtx
├── models/
│   └── data/char/pc/kosmos.lex/model.gltf      the model of data\char\pc\kosmos.lex as glTF, with model.bin
├── sounds/
│   └── data/sound/sed/BOSS004C.SWD/00.wav    sample 0 of a wave bank
├── movies/
│   └── data/movie/mpeg2/1004_1.pss/movie.mkv a movie in place of the game's
├── text/
│   ├── scenes/ST0210.csv                     the dialogue of a scene, a text table
│   ├── battle.csv                            names and messages of the battle
│   └── glyphs/font1.txt                      a glyph patch
├── tables/
│   └── battle/items.csv                      records of a data file, a data table
└── files/
    ├── data/scene/ST0210.evt                 a whole file of the game
    ├── data/scene/ST0210.a#3                 member 3 of a container
    └── twin/data/font1.tex                   a twin path entry
```

Inside the program every file of a mod is a *key*, the name the file system finds it by. A pack mod holds the keys themselves, with the manifest as the entry `mod.toml`; `zmod_mount` mounts a folder by the keys of its files' places. One mapping in `zmod.h` turns a place into its key (`zmod_key_of_path`) and a key into its place (`zmod_path_of_key`), and every part of the program and the tools uses it:

| Place in a mod folder | Key | What it is |
| --- | --- | --- |
| `textures/<path>/NN.png` | `<path>.edit\NN.png` | Picture NN of the twin of `<path>` ([Image replacement](texture-replacement.md)). `<path>` may be a member (`data/scene/ST0210.a#2/01.png`), the texture set embedded in a model file (`data/char/pc/kosmos.lex#set/00.png`) or a place inside a file (`data/effect/e01.bin@2048/00.png`) |
| `models/<path>/model.gltf`, `.bin`, `.glb` | `<path>.edit\model.gltf` ... | The model of a file as glTF ([Models as glTF](model-forms.md)) |
| `sounds/<path>/NN.wav`, `sound.wav` | `<path>.edit\NN.wav` ... | Sound as WAV files ([Sound as WAV files](sound-forms.md)) |
| `movies/<path>/movie.mkv` | `<path>.edit\movie.mkv` | A movie played in place of the game's movie at `<path>`: Matroska or WebM, of any size and rate, with its sound ([movies](video.md#replacement-movies)) |
| `text/<name>` | `text\<name>` | The text of the games, a namespace of its own beside the game paths (no game has a top folder `text`), named by the text it holds and not by a file: the text tables `text/scenes/<scene>.csv` and `text/<group>.csv`, whose rows merge with those of the mods below ([text tables](text-forms.md)), the glyph patches `text/glyphs/<name>.txt` with their pictures, and tables of the program's own form (`text/ov01.en.txt`), whose entries merge with those below |
| `tables/<name>` | `tables\<name>` | The records of the games' data files as data tables, a namespace of its own beside the game paths as `text` is, named by what the table holds (`tables/battle/items.csv`), whose cells merge with those of the mods below ([data tables](table-forms.md)) |
| `files/twin/<path>` | `twin:<path>` | A twin path entry |
| `files/<path>` | `<path>` | A whole file, a member `<container>#<n>` (from 0), a twin by its content key, and an editable form whose name says no kind (`files/<path>.edit/<name>`) |

`index.txt`, which `zmod extract` writes beside pictures and sounds to say what each one is, has the key `<path>.edit\index.txt` and goes with the kind of the files beside it. The program never reads it.

Two rules make the mapping one to one:

- The game path of a form is its parts up to the first part that holds a `.`, and the rest is the form's name, which may hold folders (`sounds/data/yamamoto/snd/sed/guno003.bin/bank1/00.wav` is the form `bank1\00.wav` of `data\yamamoto\snd\sed\guno003.bin`). No folder of either game has a `.` in its name and every file has one. A form of a path that breaks this has no place in its kind folder and lies below `files/` with its key as it is.
- A form's kind is the one its name says: `.png` textures, `.gltf`, `.bin` and `.glb` models, `.wav` sounds, `.mkv` movies. A key has one place, and a file at another place is no file of the layout: a picture below `files/`, a model below `textures/`, a file outside the kind folders. `zmod_files` gives such a file with an empty key, the mount leaves it out, `zmod check` reports it and `zmod_pack_folder` leaves it out of the pack.

`zmod extract` writes the files the game's hooks and the twins give in this layout, and `zmod diff` copies the edited ones into a mod at the same places ([Modding](../modding/README.md)). A key with `#` names a member only when the game reads that file as a container (`ZGameModding.is_container`); any other key is a whole file.

### The manifest

`mod.toml` is TOML with the following fields:

| Key | Required | Meaning |
| --- | --- | --- |
| `id` | yes | Lowercase letters, digits and `- _ .` only, at most 63 bytes. The active list names the mod by it |
| `name` | yes | The name shown to the player |
| `version` | yes | Any text. It is part of the generated layer's identity |
| `game` | yes | The id of the game the mod is for, `x1`, `x2` or `x3`. A mod of another game is refused |
| `author` | no | |
| `description` | no | |
| `font_shadow` | no | Optional boolean (`true` / `false`). Setting `font_shadow = false` disables the game's built-in font shadow and outline passes so high-resolution font texture mods can bake a clean outline directly into the PNG. Across multiple active mods, the highest-priority mod that sets `font_shadow` wins; mods that omit it leave the setting unchanged |
| `font_margin` | no | Optional integer (`0` to `4`). Extra horizontal margin in console pixels added on each side of proportional glyph quads (clamped to each glyph's 20-pixel cell) without changing cursor advance, so baked outlines or wider high-resolution glyphs are not clipped by the proportional bounds table. Across multiple active mods, the highest-priority mod that sets `font_margin` wins; defaults to `0` when omitted |
| `caption_background` | no | Optional boolean (`true` / `false`) or integer (`0` to `100`). Draws a centered, soft-edged dark band behind Episode I cutscene `.cap` captions over the NTSC-U burnt-in subtitle area and centers the caption lines inside it (shown only while a caption is active). `true` uses `85` (85% opacity); `false` or `0` disables it; an integer `1..100` sets the exact opacity percentage. Across multiple active mods, the highest-priority mod that sets `caption_background` wins; defaults to `0` (off) when omitted |

`zmod_parse_manifest` parses the text and `zmod_read` looks at a folder or a pack: a mod is valid when its manifest is there, is sound and names the game. A mod that is not valid carries the reason in plain words (`ZmodInfo.error`) and is never mounted.

## Where mods live and which are active

The mods of a game are the folders and `.zpk` files directly inside `mods/<game id>/` in the user folder (`ZP_PATH_MODS`, [platform](platform.md)). `zmod_discover` lists them in the order of their names. The setting `files.mods.<game id>` holds the ids of the active mods, separated by `,`, the first lowest. `zmod_activate` takes the valid mods the list names, in its order, and reports an id that names no mod, one that names a mod that is not valid, and an id named twice (its first place counts). `--mod PATH` adds a mod for one run above the active ones, and may be repeated, the last one on top.

## The mount stack

```text
 priority      mount                                      holds
 ───────────────────────────────────────────────────────────────────────────────────
 1100          the generated layer (ZMOD_LAYER_PRIORITY)  recomposed containers, imported
                                                          files, twins of changed files
 100 + n       the last mod (--mod ones on top)           the mod's files
 ...
 100           the first active mod (ZFS_OVERRIDE_PRIORITY)
 0             render, main and disc packs                the converter's data
 -1            the project data pack                      the project's text tables
 ───────────────────────────────────────────────────────────────────────────────────
```

`zmod_mount` mounts mod i of the list at `ZFS_OVERRIDE_PRIORITY + i`: a folder by the keys of its files (`zfs_mount_files`, a table from each key to its file, made when the mod is mounted), a pack through `zfs_mount_override`, which verifies the pack whole before it is mounted. Each mod is logged with its number of files; one that cannot be mounted is logged with the reason and left out, and the game runs without it. Without active mods nothing is mounted and nothing is built. A picture `<path>.edit\NN.png` needs no generated data: the renderer looks it up by that path while the game runs, so the mount order alone gives its priority. A movie's form `<path>.edit\movie.mkv` needs none either: the game opens it in the movie's place while it runs, when its mount is at least as high as the one that holds the movie's own path, so it wins over a whole file at that path in the same mod and loses to one in a higher mod.

## The generated layer

`zmod_layer_prepare` finds or builds the layer of a list of mods. It is the same call in the launcher, which runs it on a thread of its own before a game starts and shows its progress in the main screen's bar, and in a session started from the command line, which runs it before the game when the cache has no layer and logs its progress.

What a layer holds depends on the files of the mods that are members, editable forms, text tables, data tables, glyph patches, containers or files the twins depend on (`ZGameModding.feeds_twins`). Mods with none of these need no layer. The layer's identity is the XXH3-128 hash of a text that names the layer's format version, the game, the version of the game's hooks, the identities of the game's packs (main, discs, render) and of the program's data pack of the game (`ZmodLayerJob.project_pack`, whose text tables the rows of the mods change) and, for each mod in order, its id, its version and the path and content hash of each of those files (the hash an entry of a pack stores, or the hash of a folder's file). The layer is the pack `<identity>.zpk` in `<id>/modcache/` of the user's data folder; when it is there, the session mounts it as it is. The folder keeps the four layers used last and deletes the older ones.

A build reads the game's files through a file system of its own: the game's packs with every disc visible, the program's data pack below them, the valid mods at their priorities. It goes in these steps:

1. **Editable forms.** For each path that has form files in a mod (the pictures and the movies left out), the forms of every mod (the keys `<path>.edit\<name>`), for each name the highest mod's, go to the game's `import_forms` with the bytes of the path below the layer (a member split out of its container). New bytes it gives count as a file or a member of the highest mod that has forms of the path: a mod above it that holds the path itself wins. The entries it gives go into the layer and take the place of the twin builder's entries of the same keys.
2. **Text.** The rows of the mods' text tables that change a text, for each table and id the highest mod's, go to the game's `text_import`, and the glyph patches of `text/glyphs/` to its `glyph_patch` ([text tables](text-forms.md#the-generated-layer)). The files they rewrite count as imported files; the program's tables they give hold only the changed entries. A row the game refuses is logged with its mod, table and line and left out.
3. **Data tables.** The cells of the mods' data tables that differ from the game's values, for each table, id and column the highest mod's, go to the game's `table_import` ([data tables](table-forms.md#a-mods-tables-and-the-merge)). The files and members it rewrites count as imported files and members; a file the steps before also rewrote takes the tables' bytes. A cell the game refuses is logged with its mod, table, line, id and column and left out.
4. **Containers.** For each container that has members in mods, the members of the highest mod that has each, above the mod that holds the whole container if one does, replace those of the container the view gives (the whole file of the highest mod that has it, or the game's). The game's `split` gives the members and `join` writes the container again, keeping the stored form of every member that did not change. A member past the container's last is left out with a note.
5. **Twins.** The game's `build_twins` builds the twins of the changed paths, the whole files of the mods that feed twins, the imported files and the recomposed containers, with the recomposed containers and the imported files mounted above the mods for it. It builds the twins of the files whose twins depend on a changed one too, and no others ([Episode I](../x1/conversion.md#twins-of-the-files-mods-change), [Episode II](../x2/conversion.md#twins-of-the-files-mods-change)).
6. **The pack.** The imported files, the recomposed containers, the imports' entries, the twins and a `.manifest` entry with the identity's text go into `<identity>.zpk.part`, which is renamed when it is complete. A stopped or failed build leaves no layer behind.

A failed build is logged, and the game runs with the mods but without the layer.

### Build times

For a mod of one texture set file and one model member of a container, on the user's converted data: Episode I 0.44 s (the set, its paired model, the recomposed scene archive and the model member's twin), Episode II 0.24 s (the set and the models of the recomposed title archive).

## Conflicts

`zmod_conflicts` reports, for the valid mods of a list in the order of their keys, each conflict with its key and its place in the layout of a mod folder (`ZmodConflict.path`, such as `textures/data/char/pc/kosmos.xtx/03.png`), which is what a session's log line and the launcher show. The `index.txt` files are no conflict:

| Kind | When | Which one is used |
| --- | --- | --- |
| `ZMOD_CONFLICT_FILE` | Two mods hold the same file | The higher mod's |
| `ZMOD_CONFLICT_MEMBER` | Two mods replace the same member of a container | The higher mod's |
| `ZMOD_CONFLICT_IMAGE` | Two mods replace the same picture `<path>.edit\NN.png` | The higher mod's |
| `ZMOD_CONFLICT_TEXT` | Two mods change the same row (the same id) of a text table, `ZmodConflict.id` | The higher mod's row |
| `ZMOD_CONFLICT_TABLE` | Two mods change the same cell of a data table from the game's value, `ZmodConflict.id` and `ZmodConflict.column` | The higher mod's cell |
| `ZMOD_CONFLICT_FILE_AND_MEMBER` | One mod holds a whole container, another a member of it | A member of a mod above the container's is applied to it; a container above the member's hides the member |

Mods that change different members of one container, different pictures of one file, different rows of one text table or different cells of one data table combine and are no conflict. The game's values that tell whether a cell changes anything come from the files given to `zmod_conflicts` ([data tables](table-forms.md#conflicts)). A session logs each conflict as a warning. The launcher's Mods screen ([the guide](../guide/running.md#the-mods-screen)) lists the conflicts of the enabled set from the same call, as a count and a line for each, whenever the enabled list changes.

## How it is checked

`test_mods_manager` checks the manager's model on a folder of test mods: the edits of the active list, the mods that name another game or have no sound manifest, and the conflicts with the winner and the loser by name. `test_zmod` checks the mapping of the layout both ways for every kind and for odd names (members, `#set`, `@<offset>`, twin path entries, content keys, text tables, `index.txt`, a form of no kind, places that have no key), a folder packed and mounted as the folder, manifests, discovery, the active list and its order, the files of folders and packs, conflicts, mounting, and the generated layer with a small game of its own hooks: recomposed members over the game's container, a whole file above or below them, an imported form, the cache, the four layers kept and a member past the end. `test_zmod_tool` also merges the text tables of two mods in one layer and reports their conflict by row, and the data tables of two mods by cell. `test_zmod_tool` and `test_zmod_data` check the modding tool over these functions, on a game of the test's own and on the user's packs ([Data packs and tools](../guide/data-packs-and-tools.md#how-zmod-is-checked)). `test_mods_data` splits and joins every container of the user's packs of both games byte for byte, replaces a member and splits the result again, and builds the layer of a mod with one texture set file and one model member of each game, then finds their twins by the lookups the games make. It is skipped without the user's data ([automated checks](../guide/checks.md)).
