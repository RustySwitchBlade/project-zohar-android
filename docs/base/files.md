# Packs and the file system

`zfs` gives game code its files. Game code asks for a file by the path it used on the disc, in its own form, such as `data\scene\ST0210.evt`. The virtual file system looks that path up in a stack of mounted data packs and folders, the mount of highest priority first, and hands back a file that can be read at once or in the background. The same module holds the data pack container, the `.zpk` format: a writer that the converter and the tools use to make packs, and the reader behind the file system. The header is `base/include/zohar/zfs.h`. The pack container is implemented in `base/services/fs/zpk.cpp`, the file system in `base/services/fs/zfs.cpp`.

The program never reads the disc while a game runs. The user converts their own disc once, with the converter, into data packs, and every file the game asks for comes from a pack from then on. The repository holds no game data. Which packs exist and the tools that make them are described in [data packs and tools](../guide/data-packs-and-tools.md). How Episode I's own file layer sits on top of `zfs` is described in [files and resources](../x1/files-and-resources.md).

[← Back to the index](README.md)

## Why packs

A disc image is a poor format to play from. Its files sit in an order chosen for a disc drive, some of them are archives with their own internal formats, and reading it needs the disc layer at every step. A pack is made for the program: every file the game may ask for is an entry under the exact path the game uses, compressed in independent pieces so any part of it can be read without the rest, with a content hash so a damaged file is found before it misleads the game.

A pack entry is addressed by a key. For a file of the original the key is its game path, byte for byte as the game writes it, backslashes included. Lookup compares keys exactly, so it is case sensitive. Some entries are not files of the original at all. A twin is a file that the converter decoded from an original asset into a form the port's renderer reads directly (a texture set as RGBA pictures, a font, a model). Its key is a content key: 16 bytes written as 32 lowercase hexadecimal digits. Twins are described [below](#twins).

## Pack kinds and where they live

Every pack records a kind in its header. The kind says what made the pack and where the program expects it.

| Kind | Constant | Made by | Where the program finds it |
| --- | --- | --- | --- |
| Main | `ZPK_KIND_MAIN` | The game module's converter, from the user's disc | `data/<id>/<main_pack>` in the user folder, `main.zpk` for Episode I, or the path given with `--pack` |
| Render | `ZPK_KIND_RENDER` | The render pack builder, from the main pack | `render.zpk` beside the main pack |
| Project | `ZPK_KIND_PROJECT` | `tools/zpack`, at build time, from files in the repository | `<id>.project.zpk` beside the program |
| Override | `ZPK_KIND_OVERRIDE` | `zpack override`, from a mod folder, and the mod module's generated layer | In the user's mods folder, a `--mod` path, or the cache folder of the generated layers ([mods](mods.md)) |

The main pack holds the files of the disc. The render pack holds the twins and the path entries that lead to them. The project pack holds data that belongs to the project and not to the disc, such as Episode I's text tables in editable form ([text](../x1/text.md)). Override packs carry mods, translations among them, and the layers generated from them.

## The pack container

### Writing a pack

`zpk_writer_create(path, kind, identity, level)` opens a new pack file. `identity` is 16 bytes recorded in the header, or null. The converter writes a hash there that identifies the source, and the render pack builder records the main pack's identity in a description entry of its own, so tools can tell which packs belong together. `level` is the zstd compression level, 3 when 0 or less. `zpk_writer_add` adds a whole entry from memory. For an entry that does not fit in memory, `zpk_writer_begin`, `zpk_writer_append` and `zpk_writer_end` add it in pieces, one entry at a time. `zpk_writer_finish` writes the index and the header and closes the file, and `zpk_writer_abort` closes and deletes an unfinished file.

An entry's data is cut into chunks of `ZPK_CHUNK_SIZE`, 256 KiB of uncompressed data. Each chunk is compressed with zstd on its own, so a read in the middle of a large entry expands only the chunks it touches. A chunk is stored raw when compression does not make it smaller, and every chunk of an entry is stored raw when the entry has the flag `ZPK_ENTRY_RAW`. The converter sets that flag for movies, whose data is already compressed and is read as a stream. As it writes, the writer computes the XXH3-128 hash of the entry's uncompressed data, which becomes the entry's content hash.

`zpk_writer_finish` refuses a pack with two entries of the same key and tag, because a lookup would then be ambiguous: it logs an error on the `pack` channel, deletes the file and returns `Z_ERROR_INVALID_ARGUMENT`. Any write error makes it delete the file and return `Z_ERROR_IO`. A failed write never leaves a pack that looks complete.

### Resumable writing

Converting a disc takes minutes and writes gigabytes. `zpk_writer_open_resumable` gives a writer whose work survives an interruption, whether the user stopped it or the machine went down. It writes the pack as `PATH.part` with a journal `PATH.journal` beside it. After each complete entry, it first flushes the pack data to the disk and then appends a journal record with the entry's key, size, tag, flags, content hash and chunk table, followed by an XXH3-64 of the record. The journal therefore never vouches for data that is not on the disk yet.

When both files of an earlier run exist at the next call and the part file names the same identity (another disc's files would have the same names), the writer reads the journal, keeps every entry whose record is complete and whose hash matches, rewrites the journal without a torn last record, and continues writing after the data of the last kept entry. `zpk_writer_open_resumable_from` also takes what the files come from: the converters give it `zd_image_mark`, so that a pack begun with one copy of a packed disc is not continued with another, since one of them can be damaged. The part file holds that in the last eight bytes of its header, which are zero in a finished pack. `zpk_writer_has(w, key, tag)` lets the caller skip the entries that are already there, and `zpk_writer_entry_count` tells how many there are. `zpk_writer_finish` cuts off whatever an interrupted entry left after the index, renames `PATH.part` to `PATH` and deletes the journal.

### Reading a pack

`zpk_open(path, &error)` opens a pack, reads and checks its header, reads and expands its index and checks every record once, so that later reads can trust the tables. It returns null and an error code when anything is wrong:

| Error | Cause |
| --- | --- |
| `Z_ERROR_NOT_FOUND` | The file cannot be opened, or it is empty |
| `Z_ERROR_FORMAT` | The file is shorter than a header or has a wrong magic |
| `Z_ERROR_UNSUPPORTED` | Another container version |
| `Z_ERROR_IO` | The index cannot be read |
| `Z_ERROR_CORRUPT` | The index does not fit the file or does not expand, or a record's key or chunk table lies outside the index, or its chunk count does not match its size |

`zpk_find(pack, key, tag)` finds an entry by binary search on the key's hash, then compares the key itself. `zpk_entry_info` gives an entry's key, size, tag, flags and content hash, `zpk_kind`, `zpk_identity` and `zpk_entry_count` give header fields, and `zpk_close` closes the pack. `zpk_read(pack, index, offset, out, size)` reads any part of an entry. It returns `Z_ERROR_RANGE` for a read outside the entry and `Z_ERROR_CORRUPT` for a chunk that lies outside the file or does not expand to its size. A damaged chunk fails only the reads that touch it. `zpk_verify_entry` reads a whole entry and compares its content hash.

The reader takes the pack's bytes with positioned reads (`pread` on Linux and macOS, `ReadFile` with an offset on Windows) into its own buffers. It does not map the file into memory. A mapping would make every page ever read, the movies' gigabytes included, count as the process's resident memory for as long as the system keeps them mapped. Positioned reads leave those pages in the system's file cache only. They also let several threads read one pack at the same time, because no read moves a shared file position.

Game code reads many files in small pieces, and the movie player reads its streams the same way. To keep that cheap, each thread remembers the last chunk it read or expanded for a partial read. The next piece from the same chunk is served from that copy instead of reading and expanding the chunk again. A whole raw chunk goes straight from the file into the caller's buffer.

`zpk_counters` fills a `ZpkCounters` with what the pack reads of the process have done so far, over every pack: reads, bytes delivered, chunks expanded and the bytes they gave, the time spent expanding and the whole time spent inside `zpk_read`, summed over threads. The performance statistics and the Performance panel show them.

### Disc tags

Every entry carries a tag that selects a disc. Tag 0 means the entry is common to every disc. Another tag means the entry belongs to that disc only. `zpk_find` returns the entry whose tag equals the selected disc when there is one, else the common one. This lets one main pack hold a multi-disc game, with the files that differ between discs stored once per disc and everything else once. The file system selects the disc with `zfs_set_disc`. Episode I is a one-disc game, its packs use tag 0 only, and nothing calls `zfs_set_disc`.

### File format

All numbers are little-endian. A pack is a 64-byte header, then the entry data, then the index.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | Magic `0x314B505A` ("ZPK1" in file order) |
| 4 | 4 | Container version, `ZPK_CONTAINER_VERSION` (1) |
| 8 | 4 | Kind: 1 main, 2 render, 3 project, 4 override |
| 12 | 4 | Zero |
| 16 | 8 | Index offset in the file |
| 24 | 8 | Index size in the file |
| 32 | 8 | Entry count |
| 40 | 16 | Pack identity |
| 56 | 8 | Zero |

The index is one zstd frame, compressed at level 9, at the index offset. Expanded, it holds the entry records, then a string table with the keys (each followed by a zero byte), then the chunk tables. Records are 64 bytes each and are sorted by key hash, then key, then tag, which is what lets `zpk_find` search by hash.

| Record offset | Size | Field |
| --- | --- | --- |
| 0 | 8 | XXH3-64 of the key |
| 8 | 4 | Offset of the key in the index |
| 12 | 4 | Key length, without the zero byte |
| 16 | 8 | Uncompressed size of the entry |
| 24 | 8 | Offset of the entry's chunk table in the index |
| 32 | 4 | Chunk count |
| 36 | 4 | Tag |
| 40 | 4 | Flags: `ZPK_ENTRY_RAW` (1), `ZPK_ENTRY_MANIFEST` (2, the table of contents of a scene archive) |
| 44 | 4 | Zero |
| 48 | 16 | XXH3-128 of the uncompressed data, in canonical byte order |

A chunk table has 12 bytes per chunk: the chunk's offset in the file (8 bytes) and its stored size (4 bytes), whose top bit marks a raw chunk.

## The mount stack

`zfs_create(worker_threads)` creates a file system with at least one worker thread for background reads, and `zfs_destroy` stops the workers and closes the packs. The session creates one with two workers. A file system holds a list of mounts, each a pack or a folder with a priority:

- `zfs_mount_pack(fs, path, priority, out)` opens and mounts a pack. When the pack cannot be opened it returns the error from `zpk_open` and mounts nothing. The pack then belongs to the file system, and `out` only lets the caller look at it.
- `zfs_mount_folder(fs, folder, priority, flags)` mounts a folder of loose files. It does not check that the folder exists.
- `zfs_mount_override(fs, path, priority, info)` mounts a folder or a pack as an override, described below. The mods are mounted with it.

The mounts are kept sorted: higher priority first and, among equal priorities, the later mount first. A path resolves to the first mount that has it. In a folder mount the key is appended to the folder path. With `ZFS_FOLDER_SLASHES` each `\` of the key becomes a `/` on disk, and with `ZFS_FOLDER_COLON_FOLDERS` each `:` does too. A key that contains `..` is never looked up in a folder, so no key can reach a file outside it.

A session mounts, in `app_run_session` (`app/session.cpp`) and `mods_mount_session` (`app/mods.cpp`):

```text
 priority   mount                                   holds
 ───────────────────────────────────────────────────────────────────────────
 1100       the generated layer of the mods          recomposed containers, twins of changed files
 100 + n    the last mod (--mod ones on top)         replacement game files
 ...        ...
 100        the first active mod (files.mods.<id>)
   0        render pack   (render.zpk)               twins and twin path entries
   0        main pack     (data/<id>/main.zpk)       the disc's files
  -1        project pack  (<id>.project.zpk)         project data, such as text tables
 ───────────────────────────────────────────────────────────────────────────
 lookups go from the top down, the first mount that has the path wins
```

The render pack is mounted after the main pack at the same priority, so it would win on a shared path, but the two hold different paths. A missing main pack ends the session with an error and a message to the user. A missing or damaged project data pack ends the start: the log has an error line with the path, and a person sees the message that a file that comes with the program is missing (`session.start.no_program_files`). A missing render pack is a warning.

## Overrides

An override is a folder or a pack mounted above the game's packs. A file it holds replaces the file of the same game path, and every other path resolves as before. The program mounts mods this way ([mods](mods.md)): the active mods of a game from `ZFS_OVERRIDE_PRIORITY` (100) up, one priority each, and the generated layer of the mods at `ZMOD_LAYER_PRIORITY` above them.

`zfs_mount_override` returns `Z_ERROR_NOT_FOUND` for a path that does not exist. A folder is mounted with `ZFS_FOLDER_SLASHES | ZFS_FOLDER_COLON_FOLDERS`, so the key `data\scene\ST0210.evt` is the file `data/scene/ST0210.evt` below it and a key such as `twin:data\font1.tex` is the file `twin/data/font1.tex`, a name every file system accepts. A folder below a folder mount is never a file of it: a lookup of a path that names a folder passes it by. A mod folder has a layout of its own, one folder per kind of file, and is mounted through `zfs_mount_files` by a table from each key to its file ([mods](mods.md#the-layout-of-a-mod)); `zfs_mount_files` takes the keys and the files on disk, copies the table and finds a key's file in it, a file removed later being no file of the mount. `info` receives whether it was a folder and the number of regular files below it. A pack may be of any kind. It is opened and every entry is verified against its content hash before it is mounted, so a damaged override is refused whole when the session starts instead of failing a read in the middle of play. The file system only reads an override and never writes into it.

`zpack override OUT.zpk FOLDER` turns a mod folder into one pack of the override kind, with the same keys as the folder would give, the manifest `mod.toml` included. A folder is convenient while a mod is being made. A pack is one file to hand to players, and its hashes protect it.

### Layers

Sometimes a reader does not want the top file only, but every version of it. `zfs_open_layer(fs, path, depth)` opens the file `depth` mounts down: 0 is what `zfs_open` gives, 1 the file that one replaces, and so on, with null when fewer mounts hold the path. Episode I's text tables use it, for example: a translation's mod holds only the entries it changes, and the text code merges the layers so that every entry the translation leaves out keeps the text of the layer below ([translations](../x1/translations.md)). This is also why the project pack is mounted below the game's packs: a mod's table of the same path lies above it, and the tables of several mods merge in their order.

## Files

`zfs_open(fs, game_path)` opens the file of the highest mount that has the path and returns null when none has it. `zfs_size` gives its size and `zfs_flags` the entry's flags (0 for a loose file). `zfs_read(file, offset, out, size)` reads synchronously and returns `Z_ERROR_RANGE` for a read outside the file and `Z_ERROR_IO` for a failed loose read. `zfs_close` closes the file. `zfs_mount_priority(fs, path, &priority)` gives the priority of the mount that `zfs_open` would take the path from, and false when no mount holds it: a movie's form plays in the movie's place when its mount is at least as high as the movie's ([movies](video.md#replacement-movies)). `zfs_has_extension(fs, extension, min_priority)` tells whether a mount of that priority or above holds a key that ends with the extension, without regard to case; it looks through the mounts' entries and folders until it finds one, so it is for a question asked once, such as whether any mod holds pictures ([image replacement](texture-replacement.md)). `zfs_content_hash(fs, path, hash)` gives the content hash a pack stores for the file `zfs_open` would open. `zfs_path_of_content(fs, key, out, size)` names a file of the packs by the content key of its bytes: its first call reads the index of every pack mounted then into a table, which the later calls use. Episode II names its texture files this way wherever the game moved their bytes.

### Background reads

Game code written for a disc drive asks for a read, goes on with its frame, and checks later whether the data has arrived. `zfs_read_async(file, offset, out, size)` serves that pattern. It queues the read for the worker threads and returns a job at once.

| Call | What it does |
| --- | --- |
| `zfs_job_poll(job, &bytes_done)` | Returns 0 while the read runs, 1 when it is done, a negative error when it failed. `bytes_done` gets the progress |
| `zfs_job_wait(job)` | Blocks until the job ends and returns `Z_OK` or the error |
| `zfs_job_cancel(job)` | Asks the job to stop. A job stopped before its end ends with `Z_ERROR_BUSY`. While reads complete at their first poll (below), a cancel does not stop the read: it is read whole |
| `zfs_job_release(job)` | Waits until the worker lets go of the job, then frees it |

A worker reads a job in pieces of 256 KiB, so progress is visible and a cancel takes effect after the current piece. Jobs are taken from one queue in the order they were queued, but with more than one worker several jobs run at the same time, so they may finish in another order. The buffer and the file must stay valid until the job is released.

A background read that finishes after a varying number of polls would make a deterministic run depend on the disk's speed. `zfs_set_reads_complete_at_poll(fs, true)` changes `zfs_job_poll` to wait for the job, so that every read is complete at its first poll. The session enables it for `--step` runs. A cancel is treated the same way. Stopped after its current piece, a read would leave as much of itself in its buffer as the worker had read by then, and the game may cancel a read whose buffer stays in its memory. So in this mode a cancelled read is read whole before `zfs_job_release` returns.

## Twins

A twin is a file the converter made for the port, not a file of the original: a decoded picture set, a font, a model in the renderer's form. Twins are stored under content keys, a hash of the source asset, so the same asset found under several paths gives one twin. `zfs_twin_open(fs, key, &data, &size)` looks a 16-byte key up under its hexadecimal name, reads the whole file into memory once and returns the data, counting users. `zfs_twin_release(fs, data)` drops one user, and the last one frees the copy. The twin cache has a mutex of its own and may be used from any thread. `zfs_twin_open_file(fs, key)` opens the same file as an ordinary file and keeps no copy, for code that reads only the parts it needs: the texture sets of the 2D screens read each picture's pixels from it and free them once the picture is on the graphics card.

How a game finds the key of a twin is up to its render pack. For example, Episode I's render pack holds, beside each twin, a small path entry under `twin:` followed by the original asset's game path, whose 16 bytes are the twin's content key. The game reads that entry with `zfs_open`, then opens the twin with the key. Because a path entry is an ordinary entry, a mod can replace a font or a picture set, and the generated layer of the mods holds the new path entries and twins of the files mods change ([mods](mods.md#the-generated-layer)).

## Rules

- A pack may be mounted while the game runs, as when the game waits for a disc that was converted meanwhile: mounting is guarded against concurrent opens, and files already open keep reading from their pack. `zfs_set_disc` is for the main thread while no read runs. Opening, reading and closing may happen on any thread. A loose file has a mutex around its seek and read. A pack read needs none.
- There is no unmount. Mounts last as long as the file system, which lasts as long as the session.
- Pack lookup is exact and case sensitive. Loose files are opened with `fopen`, so their case follows the host file system, and every lookup in a folder mount tries to open the file, without a directory index.
- The file system does not compare pack identities or read the tables of contents of scene archives. Those checks belong to the launcher and the converter.

## How it is checked

Unit tests write packs with every kind of entry, read them back through the file system, and damage them in each way the reader must detect. Others check priorities, folder mounts (a folder of a file's name is no file), overrides and layers, background reads with progress and cancel, twins, and an interrupted resumable write that a second writer completes ([automated checks](../guide/checks.md)).
