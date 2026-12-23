# Saves

Episode I saves and loads its progress through its own save screen and its own memory card module, as on the console. The game module keeps both and replaces only what lies under them: the "memory card" the game talks to is a view of a save store, a folder of numbered slot files in the user's data folder that the base's save module manages. A player can also bring saves from the console's memory cards into that store and take them back out.

What is saved is one record, the save block of 0x163B0 bytes, written and read byte for byte as the console wrote it. Because the bytes are the same, a save made on the console loads here and a save made here loads on the console. Its fields are listed in [The save block](save-block.md). The store itself, its slot files and backups, and the console card formats it can read are described in [Saves (zsv)](../base/saves.md).

[← Back to the index](README.md)

## The save and load screen

`x1_MenuFileMain` in `games/x1/src/main/file.c` is the screen. Mode 0 saves, mode 1 loads. The field opens it in save mode from a save symbol (`x1_checkTalkPoint` in `game.c`) and from the save prompts of the game over screen. The title screen opens it in load mode (`src/ov02/title.c`).

The screen is a state machine with one state per step a player sees: choose the device, check it, read every slot, browse the slot list with its thumbnails, confirm, write or read, show the result. Before it lets a save load, it checks the block's version (3) with `x1_FileVersionCheck` and its checksum with `x1_FileCheckSumGet`. A block that fails either check is shown as damaged.

The save symbol, the main menu's Save row (the setting `saves.save_anywhere`) and the debug tools open the screen through `x1_GameSaveScreenOpen` in `game.c`, which keeps the controlled actor's state first (`x1_GameStateSave`). A save made away from a save symbol therefore holds the actor's position and loads there. The facing after a load is the place's default, as for every save.

A load builds the scene again, with every breakable part of the scenery whole, so such a save can load behind a part that the player had broken to get there. The game lets the player aim at a part only within 0.3 of its height, which some parts meet from one side only (Episode I's Encephalon, map MC_KAS16). On the console no save could be made behind them. After a load away from a save or event symbol, `x1_AimHeightCheck` in `init_uwamono_sys.c` therefore takes breakable parts within 1.0, until the scene changes. Likewise, Gaignun's Private Beach (`cf2020`, `ST2020.evt`) has no save point on the console and originally gated both its entry scene (`BAYBAY`, flag 7123) and the NPCs of its exit scene (flag 7153) on flag 7123 being clear; `fixBeachExitNpcs` in `init_class_db.c` splits the guard so reloading a save made on the beach still creates the exit-scene NPCs until flag 7153 is set.

The two place lines of a slot are not stored in the save. The slot list looks them up from the block's map number in the game's table of save places (`data\endou\savemap.bin`, `x1_MenuSaveMapNameGet` in `menu_1.c`). The table has a row for the map of every save and event symbol and for the intermission and end prompts, the only places where the console saves. For a map without a row, the original showed the table's first row (Woglinde, Lab). The game module shows the area line of the first row whose map lies in the same area instead, with an empty second line. Maps of one area share the map file name before the number: MC_KUK for the Kukai Foundation. The rows of the prompts lend no area, because maptbl gives their numbers to test maps. A map of an area without a row gets two empty lines. Such saves come from the automatic save and the Save row, and existing ones get the new lines the next time the list is drawn. A save at a save point shows its row as before.

At save time, `GameUserSave` in `game.c` copies the live game state into the block: the current event, the actor's position and rotation, script parameters and a few words the game keeps for jumps into minigames. Much of the block is not copied at all because the game keeps it there all the time: the story flags, the party state, the mail and the minigame records live in the block while the game runs. The [save block](save-block.md) page marks which is which.

## The card is the save store

The game's memory card module (`games/x1/src/main/xgl_mc.c`) has a queue of requests (open, read, write, list a directory, delete) and a state machine that works through it. The game module keeps that module whole and changes what a request reaches.

`card_store` answers the first card port with the store of `x1_saves_store` and the second port with no card. Every path the game asks for is resolved by `card_resolve` to a slot number and to what it names inside that slot's folder: the folder itself, the save block, or one of the two icon files the console's browser shows. Then:

- A read or write of the save block becomes `zsv_slot_read` or `zsv_slot_write` of that slot.
- Writes of the icon files succeed and store nothing. The icons are only needed again when a save is exported (see below).
- A folder exists when its slot holds a valid save. Deleting the block empties the slot.
- A directory listing has one entry per valid slot, dated with the slot file's write time. The store keeps times in seconds since 1970 and the game's clock starts in 2000, so earlier times are clamped.
- The card reports 0x10000 KiB free and is always formatted. Formatting succeeds and changes nothing.

Because the store never runs out of room, is always formatted and does not change while the screen is open, three groups of the screen's states cannot be reached: an unformatted card, a full card and a card pulled out during the screen. The comment at the head of `file.c` lists them. The empty second port, a device without saves and a failed read or write are reached as on the console. The hard disk states hang off a flag that nothing sets, as in the original.

`x1_saves_store` in `games/x1/port/x1_saves.c` opens the store once per run, with 99 slots, the game id `x1` and the label of the program of the game's data as the data set id. The program comes from the session (`ZGameRunArgs.program`, set with `x1_saves_set_program`), so the saves belong to the program and not to one disc's data: every variant of the North American program (SLUS-20469, the Undub and any untested variant of it) shares the store in `x1/saves` under the user data folder, where the saves of earlier versions of the program are too. The saves of another program, such as the Japanese release SLPS-29002, are kept apart in `x1/saves-<program>` (for example `x1/saves-SLPS-29002`) with that program as the data set id, so neither program reads the other's saves. `x1_saves_folder` gives the folder; the card import and export and the launcher's saves screen use the same folder and program. Tests and tools hand it another store with `x1_saves_set_store`. Where the user data folder lies is decided by the program option `--data-dir` (see [Running the program](../guide/running.md)).

## Other changes in the save path

**Records of its own.** The console version placed the save screen's buffers at a fixed address, the start of the field's player block. The game module gives them static records (`fileWorkBlock`, `fileCardData` and the others in `file.c`), so the save screen and the field no longer share memory by accident.

**The thumbnail.** Each save holds a JPEG of the screen at the moment of saving, at most 0x1000 bytes. The console version encoded straight into those bytes and ended the program when the picture came out larger. `FileSnapShotTake` encodes into a buffer of its own and stores an empty thumbnail in that case, which the slot list draws black.

Above the original internal resolution the slot list draws a sharper picture where the slot has one (`port/x1_save_picture.c`, see [the picture of a save](../base/saves.md#the-picture-of-a-save)). It shows the same part as the thumbnail panel, rows 0 to 408 of the 4:3 picture (the middle of a wide one), at the size of the panel's 128 x 94 rectangle at the internal resolution. `FileSnapShotTake` takes it together with the game's thumbnail, for the save screen and the autosave alike, and the card writes it beside the block that holds that thumbnail. `x1_FileJpegDecode` loads it with the thumbnail it belongs to. At the original resolution nothing is taken or drawn, and the screen is the original's.

**The checksum.** The game sums `byte × offset + 0x7CA` over the block, with the checksum field counted as zero. The console version cleared a copy of the block first. The game module reads the field as zero in place, which gives the same sum.

**Card results and the queue.** On the console, the card module gave the status of the request that just ended, even with more requests queued. The game module gives the same status. Two callers, the card check before the logos and the title screen, queue several requests into their own local variables and stop polling when the status reads ready. On the console some of those results could arrive after the function had returned. Here both loops also wait until the queue is empty (`x1_xglMcQueued`), so every result is written while its variable still exists. This is entry B10 of the defect register.

## The autosave entry

The save and load screen shows the autosave slot as the first entry, before slot 1, while the automatic save is on or an autosave exists (`file.c`, `FILE_ENTRY_AUTOSAVE`). Its window and ribbon are amber, its tab reads AUTOSAVE in gold with its age at the right, and an empty one reads "No autosave yet". It loads as a slot does and cannot be chosen when saving: the screen buzzes and reads "Autosave: load only". The list wraps through 100 entries. The load screen opens on whichever save is newer, and the title offers Continue when only an autosave exists. The block is the one the screen writes (`x1_FileAutosaveBuild`), taken from the controlled actor's live position, so a loaded autosave puts the party where it stood. The live block, the loop state and the play time clock are put back after the build. The file is `autosave.zsav` in the store's folder, beside the slot files. The program's timer and the rules for when it saves are in [the game module interface](../base/game-module.md#the-automatic-save).

The texts of the entry (the AUTOSAVE label, its age, the empty and the load-only notes) are entries of the game's text table `games/x1/text/main.en.txt` (`autosave_*`), English whatever the interface language, like every text drawn inside the game.

## Names inside a save

On a console memory card, each save lives in a folder whose name is the disc's product code, a short fixed text and the two digits of the slot (00 to 98). The folder holds three files: the save block under the folder's own name, `icon.sys` (the description the console's browser shows) and the browser's 3D icon. `x1_save_card_folder_name` writes the folder name of a slot and `x1_save_card_slot_of` reads the slot back from a name. The block is the same bytes as the payload of the slot of that number in the store, so a folder and a slot convert one to one.

## Importing and exporting console saves

Players keep console saves in a few forms. A card image is a dump of a whole memory card, with or without the spare areas that hold its error correction codes. A folder card is a card image unpacked into a folder. A `.psu` file holds one save folder, as save managers write it, and a `.max` file holds one or more saves as save transfer devices write them. The base's card reader (`zsv_card_read`) reads all of them. `games/x1/port/x1_save_card.c` adds what is specific to Episode I: the base's transfer of saves (`zohar/zsv_transfer.h`, [where import and export happen](../base/saves.md#where-import-and-export-happen)) gets it as `x1_save_transfer`.

| Function | What it does |
| --- | --- |
| `x1_save_card_block_check` | Checks a block as the save screen does: the size, version 3 and the checksum (`x1_save_card_checksum`) |
| `x1_save_card_import` | `zsv_transfer_import` with Episode I's transfer: takes every folder of this game from a source and writes each valid block into the slot of the same number. A slot that already holds a valid save is replaced only with overwrite. Folders of other games are counted and left alone. Each folder gets a result: imported, slot busy, wrong format, damaged (a wrong checksum or damage the card's error correction could not repair) or write error |
| `x1_save_card_export` | Writes one slot as a `.psu` file or into a card image, creating a new 8 MB card image when the target does not exist. The files go in the order the game creates them: `icon.sys`, the icon, the block |
| `x1_save_icons_load`, `x1_save_icons_from_template` | Take the two icon files from `data\carddata.new` in the user's converted main pack, the template the game itself copies. On export the slot number is written into the icon title as the game writes it |

No icon data comes from the repository. Export needs the user's converted main pack for that reason.

The code is built as its own library, `zohar_x1_saves`, which both the program and the converter `zconv` link.

### Where import and export are offered

The launcher imports and exports through `x1_save_transfer` (Settings, Saves, Import and export saves; `app/save_files.cpp`). The converter gives them a command line in `tools/zconv/saves.cpp`, where `<dir>` is the root of the user folders, as for the program's `--data-dir`:

| Command | What it does |
| --- | --- |
| `zconv saves list <source>` | Lists the save folders and files of a card image, folder card, `.psu` or `.max` file, with the pages the error correction repaired, and marks the folders of this game with their slot |
| `zconv saves check <card image>` | Walks a card image: error correction codes, cluster chains, lost and shared clusters |
| `zconv saves slots --game x1 --data-dir <dir>` | Lists the store's slots with their write time, damaged slots and slots read from the backup |
| `zconv saves import <source> --game x1 --data-dir <dir> [--overwrite]` | Imports, and prints the result of each folder |
| `zconv saves export <slot> <target> --game x1 --data-dir <dir> [--pack <main.zpk>]` | Exports a slot. A target ending in `.psu` gives a `.psu` file, any other a card image. The icons come from the main pack, by default `x1/main.zpk` in the user data folder |

`--game x1` is required because each game has its own save format.

## Debugging saves

The debug panels (the code calls them the overlay, `zdbg_overlay`, opened with F1 or `--overlay`) have a tester panel "Save anywhere" and the action `x1.save`, which open the game's save screen where the player stands, as a save point does. The detector `x1.save.read` reports a slot that exists but cannot be read. See [Debug tools of Episode I](debug-tools.md).

## Known limits

- The save screen accepts only version 3 with a matching checksum. Any other block shows as damaged.
- A save written with no controlled actor stores the actor position words that the console stores in that case, which every capture of the console shows (entry A3).
- The screen position offsets are saved and can be edited, but do not move the picture of a PC window (see [Menus](menus.md)).
- Settings and game arguments do not reach the save code.

## How it is checked

Tests run the memory card module and the save screen against a temporary store with scripted input, check the block layout and the checksum, and convert a synthetic block through slot, `.psu` file and card image and back. `test_x1_save_places` checks the place lines of a slot on a table of save places it builds: a map with a row keeps that row, a map without one gets its area and an empty second line, and the lines of three panels stay apart. See [Automated checks](../guide/checks.md).

## Where the code is

| Path | What it holds |
| --- | --- |
| `games/x1/src/main/file.c` | The save and load screen, the version and checksum checks |
| `games/x1/src/main/xgl_mc.c` | The memory card module and the save block itself (`x1_SaveData`) |
| `games/x1/src/main/game.c` | The copy of the live state into the block (`GameUserSave`) |
| `games/x1/include/main/save_block.h` | The offset of every field of the block |
| `games/x1/port/x1_saves.c` | The store the card module uses |
| `games/x1/port/x1_save_card.c`, `games/x1/include/x1_save_card.h` | Import and export of console saves |
