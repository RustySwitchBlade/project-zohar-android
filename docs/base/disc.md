# Disc images

The repository holds no game data. A user who owns a game supplies their own disc, and the converter turns its files into data packs, the `.zpk` files the program reads while playing. The disc module, `zd`, is how the converter reads that disc. It opens a disc image in one of the common formats, or a folder into which the disc's files were copied, and gives the converter sector access, file lookup, directory listings, file reads and content hashes.

Only the converter reads discs. It runs as the command-line tool `zconv` (`tools/zconv`) or inside the launcher (`app/launcher.cpp`), which offers the same conversion behind a button. The running game never opens a disc or a disc image: it reads the converted packs through the file system module (see [Packs and the file system](files.md)). Reading a disc once, at conversion, keeps the game free of disc formats and of the slow, seek-heavy access patterns that a disc imposes, and lets the converter check the data once instead of every time the game starts.

The header is `base/include/zohar/zd.h`. The implementation is `base/services/disc/zd.cpp` (the disc object, the disc file system and folders), `base/services/disc/zd_compressed.cpp` (the compressed formats), `base/services/disc/zd_packed.cpp` (images inside 7z and zip files) and the internal header `base/services/disc/zd_internal.h`. What the converter does with the files of Episode I is described in [Disc conversion](../x1/conversion.md), and how a user runs it in [From a disc to a running game](../guide/getting-started.md).

[← Back to the index](README.md)

## What the module reads

The three games were released on DVD. A DVD is a sequence of 2048-byte sectors (`ZD_SECTOR_SIZE`), and its files are described by an ISO 9660 file system, the standard file system of data discs, with volume descriptors from sector 16 on and directories of variable-length records. Everything the module reads ends up as that: a source of 2048-byte sectors under an ISO 9660 file system, or a folder of the host that stands in for one.

| Source | `ZD_KIND_` | How it is recognised | Notes |
| --- | --- | --- | --- |
| Plain image (`.iso`) | `ISO` | A valid primary volume descriptor at sector 16 | Read as 2048-byte sectors |
| CSO version 1 | `CSO` | The magic `CISO` | A block-compressed image used by emulators. Blocks are deflate data or stored plain |
| ZSO | `ZSO` | The magic `ZISO` | The same container as CSO with LZ4 blocks |
| CHD | `CHD` | The magic `MComprHD` | The compressed format of a widely used emulator family, read with libchdr. Accepts DVD CHDs (`createdvd`, 2048-byte units), flat sector-aligned CHDs, and CD-format CHDs (`createcd`, 2448-byte frames with a data track such as `MODE1`, `MODE1_RAW` or `MODE2_RAW`) |
| 7z, zip | `PACKED` | The first bytes of a 7z or zip file with one disc image in it | The image is unpacked while it is read, see [Images in packed files](#images-in-packed-files) |
| A folder | `FOLDER` | The path is a directory | The disc's files copied to the host as they are |

Formats outside this list are refused. `zd_is_packed_file(path)` then tells by the first bytes whether the file is a packed one (7z, zip, rar, gzip, xz, bzip2 or zstd), so that the launcher can say that the image has to be unpacked first. Of a 7z or zip file `zd_open` says itself what the matter is: `Z_ERROR_UNSUPPORTED` when no image in it can be read here, `Z_ERROR_CORRUPT` when it is damaged or not complete. A CD CHD whose first track is not a data track (such as audio) and a CSO of version 2, which mixes LZ4 and deflate blocks, are refused with `Z_ERROR_UNSUPPORTED`. A plain image of raw CD frames is not read either: a plain image is always taken as 2048-byte sectors. The module does not mount images in the operating system and does not read optical drives directly. A user with a drive makes an image or copies the files first.

## Opening a disc

`zd_open(path, error)` decides what the path is. A directory becomes a folder source. For a file, each compressed reader is tried in turn and recognises its own magic: CHD first, then CSO and ZSO, then the packed files, then a plain image. `zd_open_watched` does the same with a watch, a function that is asked while a packed image is read, is told how far the unpacking is, and can end it (`Z_ERROR_BUSY`), and with a quick way to open such an image (see [Images in packed files](#images-in-packed-files)). The result is a sector source (`zd::SectorSource`, internal) that gives 2048-byte sectors, whatever the container.

The disc object then reads the file system from those sectors. It reads the primary volume descriptor at sector 16 (type 1, with the text `CD001`), takes the volume id and the root directory, and looks for a second layer (see below). Last, it reads the name of the boot program from `SYSTEM.CNF`, the console's boot description file at the root of every disc: the line that starts with `BOOT2` (or `BOOT`), the part after the last `:`, `\` or `/`, without its version suffix. That name is the product code of the release spelt as a file name (`SLUS_204.69` for SLUS-20469), which is why the converters use it to identify the disc.

`zd_info` returns a `ZdDiscInfo` with the kind, the volume id, the boot program's name, the sector count (0 for a folder), the layer count (1 or 2) and the first sector of the second layer. `zd_close` frees the disc.

### Two-layer discs

A dual-layer DVD is written as two volumes, one per layer, and an image of it holds both one after the other. The first volume's size counts 16 sectors more than the first layer holds, so the second layer's own volume descriptor sits exactly at that size in the image. When a valid descriptor is found there, the disc has two layers, and the second starts 16 sectors before it.

Directories of the second layer give positions counted from that layer's start, which the reader adds back. The second layer's root is listed together with the first root. When both have an entry of the same name, a lookup takes the first layer's entry.

### Directory records

The reader follows ISO 9660 and checks every record it reads, because an image may be damaged. Records do not cross sector boundaries, and a zero length means padding up to the next sector. The names `0x00` and `0x01` are the directory itself and its parent and are skipped. A record shorter than its fixed part or running past the end of its directory gives `Z_ERROR_CORRUPT`, and a directory larger than 64 MiB is refused as damaged. The extended attribute length of a record is added to its location. A stored name loses its `;1` version suffix and a trailing `.`.

### Folders

A folder is read through the host's file system. Its entries get internal indexes as their locations, and `zd_read` reads them as host files. Symbolic links to directories are not followed, because a copied tree may link to itself. Each listing adds the entries it sees to the folder's index table, which is kept while the disc is open, so a long walk over a large folder grows it. A folder has no sectors: `zd_read_sectors` returns `Z_ERROR_UNSUPPORTED` for it.

## Reading

| Function | What it does |
| --- | --- |
| `zd_read_sectors(disc, lba, count, out)` | Reads whole sectors. `Z_ERROR_RANGE` past the end of the image |
| `zd_find_file(disc, path, out)` | Finds a file or directory and fills a `ZdExtent`: the first sector (or the internal index of a folder entry), the size in bytes and whether it is a directory |
| `zd_read(disc, extent, offset, out, size)` | Reads bytes of a found file at any offset |
| `zd_list(disc, path, callback, user)` | Calls the callback for every entry of a directory, sorted by name. `""` or `"/"` is the root |
| `zd_hash_file(disc, path, out)` | The XXH3-128 hash of a file's bytes, in canonical (big-endian) form |

Paths are forgiving because a disc's names come in several spellings. A path may use `/` or `\` as separators, case is ignored, and the `;1` version suffix is optional.

The hash serves to name data. The converters identify a disc by its structure: the boot program's name gives the game's release, and the game's archives must open and parse with the files its code needs (see [the converter](game-module.md#the-converter)). The hashes of the boot program and of the archive directories are then compared with a catalog of known variants, which only names the data: a disc that no entry names is converted all the same, as untested.

## Compressed images

CSO and ZSO share one container: a 24-byte header (total size, block size, version, index alignment shift), then a table of block positions. The top bit of a position marks a block stored as it is. Other blocks are compressed, with deflate for CSO and LZ4 for ZSO. In ZSO the packed size of a block may include alignment padding, so a partial LZ4 decode that fills the block is accepted.

The reader checks the header before it trusts it: a block size that is a multiple of 2048 up to 1 MiB, an alignment shift up to 16, a nonzero total size and at most 2^26 blocks. It keeps the last decoded block in memory. A block that fails to decode gives `Z_ERROR_CORRUPT` instead of wrong data.

CHD images are read through libchdr, which handles the format's own compression (including LZMA, Deflate, Huffman, FLAC and Zstandard, and their CD variants). The reader accepts DVD CHDs (`chdman createdvd`, 2048-byte units), flat sector-aligned CHDs (such as 512-byte HD units or older v3/v4 images), and CD-format CHDs (`chdman createcd`, 2448-byte frames) whose first track is a data track (`MODE1`, `MODE2_FORM1`, `MODE1_RAW`, `MODE2_RAW`, `MODE2`, `MODE2_FORM_MIX`), stripping the per-frame header/subcode padding and any verbatim pregap to expose 2048-byte sectors.

## Images in packed files

Discs are often kept as a `.7z` or `.zip`. `zd_packed.cpp` reads the image inside such a file, so that nobody has to unpack it first and find room for a second copy of eight gigabytes.

**What is read.** A 7z file whose image was packed with LZMA, LZMA2, deflate or deflate64, or stored, alone or in a row with other files, and a zip file (also one of more than 4 GiB) whose image was deflated (also with deflate64, as Windows does it for files of more than 2 GB) or stored. The image is the only `.iso` in the file, or when there is none the only file of at least 64 MiB. Files with a password, in several parts, with more than one `.iso`, with other methods or with filters are refused, and so is a dictionary of more than 512 MiB, or one that takes more than an eighth of the memory with the rest of the ring.

**How it is read.** A stored image is read in place. A compressed one has no place to start from but its beginning. A thread unpacks it in order into a ring buffer, which is as large as the dictionary of the packed stream plus 64 MiB. For LZMA the ring is the decoder's own dictionary, so nothing is copied twice. A read waits until the thread has come to it, and the thread waits when the ring is full of what was not read yet. Up to 32 MiB behind the last read stay there. A read further back starts the unpacking again from the beginning, which is slow, but right, and is written to the log.

Two things keep that from happening:

- The converters take the files in the order they lie on the disc (`zgc::ArchiveGroup::files_by_position`), which is not the order of the directory.
- What recognising a disc needs is kept while it passes: the beginning of the image, the volume descriptors and directories of both layers, and the files of the root of up to 16 MiB. It is kept for the next `zd_open` of the same file too, because the launcher opens a disc once to check it and again to convert it.

A disc of two layers is only known whole when the unpacking has come to the second layer, half way through the file. That takes minutes. Which disc it is stands at its beginning, though, so the launcher opens a chosen file quickly (`zd_open_watched` with `quick`): only the first volume and the first 64 MiB are read, `ZdDiscInfo.partial` says so, and whether the disc is complete turns out in the conversion, whose first minutes go into that.

`zd_rest` gives the ring back when a conversion no longer needs the disc, before the packs are checked and the render pack is built.

**Checks.** The tables of contents are checked by their checksums, where the format has them, and every number in them is held against the size of the file. Before a converter gives a pack its final name, `zd_check` unpacks the rest of the image and compares its checksum (`zgc::check_whole_disc`). A damaged file is found by that even when the damage is in a movie, where nothing else would show it, and then nothing of it is kept, since another copy of the disc would go on after it.

## Things to know before changing it

- A disc object may be used from several threads. Reads, lookups and listings are serialised by the disc's mutex, and `zd_list` calls its callback after releasing it, so the callback may read the disc.
- Errors are `ZError` codes: `Z_ERROR_NOT_FOUND` for a missing file or path, `Z_ERROR_FORMAT` for a file that is not an image, `Z_ERROR_UNSUPPORTED` for a kind of image this reader does not handle, `Z_ERROR_CORRUPT` for damaged structures, `Z_ERROR_IO` for read errors of the host, and `Z_ERROR_INVALID_ARGUMENT` for listing a file or hashing a directory.
- The module never writes to an image or a folder.
- The module registers no settings. The disc path comes from the converter's command line or the launcher.
- Adding a format means adding a sector source in `zd_compressed.cpp` and a check of its magic in `zd_open`.
- Whatever reads a whole disc has to go through it from the start to the end. A second look at an early part costs nothing with a plain image and minutes with a packed one.

## How it is checked

The unit test builds small ISO 9660 images itself and writes compressed forms of them (CSO with deflate, ZSO with LZ4, both with some blocks stored plain, and a CHD with 2048-byte units). It checks the volume id and boot program, lookups with every path rule, reads that start and end inside sectors, listings, that the same bytes hash the same through every kind of source, that a damaged compressed block reports an error, a two-layer image, a folder source, and that a file that is not an image is refused.
