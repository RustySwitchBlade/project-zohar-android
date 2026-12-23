# Data tables of Episode I

> A step-by-step guide to editing the game data, in plain words and without the internals, is [Modding: game data tables](../modding/tables.md).

The records of the data files Episode I reads for its rules and content lie in a mod as data tables, CSV files below `tables/` with a row per record and a column per field ([data tables](../base/table-forms.md)). This page lists the tables of Episode I, the files they come from and what each field means, as the game's code uses it. The hooks are `games/x1/convert/x1_table_forms.cpp` (the battle data, the menus' files, the field's boxes and event items, the segment texts) and `games/x1/convert/x1_terminal_tables.cpp` (the terminal), with the record layouts of `engine/include/engine/zgc_data_table.h`.

The names of items, weapons, ammunition, accessories, ethers, skills, techniques, characters and enemies are no part of these files: the game takes them from the program's text tables (`text\ov01.en.txt`), by tables of keys in the order of the record numbers. A table shows them twice, as information: in the column `[name]` after `id`, and in parentheses beside every number that refers to another record (`16 (Escape Pack)`). Editing them changes nothing; a name is changed in `text/battle.csv` ([translations](translations.md)), and a mod may write a reference as the number alone. `games/x1/convert/x1_table_names.inc` holds the keys of the names in the order of the game's name tables; `tools/translation/table_names.py inc` writes it from the game sources and the check `x1_table_names_check` of every build compares it with them. A technique has the name of the normal or special technique it is (numbers 1 to 98) or of the weapon or ether that uses it.

[← Back to Episode I](README.md)

## The tables

`zmod extract --game x1` writes 36 tables of 17 files with 5,081 rows on the English release:

| Table | File | Rows | What a row is |
| --- | --- | --- | --- |
| `battle/units.csv` | `data\yamamoto\batdat.bin` | 186 | A character (1 to 32: the start values of the party members) or an enemy (33 to 186) |
| `battle/enemy-rewards.csv` | the same | 154 | What an enemy (33 to 186) gives when it falls |
| `battle/techniques.csv` | the same | 871 | A technique, an ether's effect or an enemy's action |
| `battle/weapons.csv` | the same | 115 | A weapon of a character or of an A.G.W.S. |
| `battle/ethers.csv` | the same | 178 | An ether |
| `battle/items.csv` | the same | 72 | An item |
| `battle/ammo.csv` | the same | 178 | An ammunition |
| `battle/accessories.csv` | the same | 180 | An accessory, or an A.G.W.S. part |
| `battle/frames.csv` | the same | 41 | An A.G.W.S. frame |
| `battle/engines.csv` | the same | 40 | An A.G.W.S. generator |
| `battle/skills.csv` | the same | 90 | A skill's effect bits |
| `battle/experience.csv` | the same | 99 | The experience a level needs |
| `battle/parameters.csv`, `normal-init.csv`, `special-init.csv`, `ether-init.csv`, `special-table.csv`, `default-equipment.csv` | the same | 16, 186, 16, 186, 16, 32 | The other sections of the battle data, by their fields' offsets |
| `shops/goods.csv` | `data\endou\shop\shopdata.bin` | 180 | One list of a shop: id `<shop>:<list>` |
| `shops/agws.csv` | the same | 20 | The A.G.W.S. a shop sells |
| `menus/skills.csv` | `data\endou\skill\skilldat.bin` | 126 | A skill of the skill menu |
| `menus/skill-levels.csv` | the same | 5 | The points of the next skill level |
| `menus/technique-growth.csv` | `data\endou\tec\tecdata.bin` | 64 | A technique of a character: id `<character>:<technique>` |
| `menus/technique-start.csv` | `data\endou\tec\tecinit.bin` | 64 | The same techniques at a new game |
| `menus/parameter-growth.csv` | `data\endou\para\paraup.bin` | 7 | A character's parameter rates and bases |
| `menus/ether-tree.csv` | `data\endou\ether\etree.bin` | 80 | The ethers an ether evolves into |
| `menus/save-places.csv` | `data\endou\savemap.bin` | 38 | The name of a save point's place |
| `menus/segment-texts.csv` | `data\endou\mapex.bin` | 64 | A text of the segment addresses |
| `field/item-boxes.csv` | `data\karakama\itembox.dat` | 601 | What a box or an item symbol of the field gives |
| `field/event-items.csv` | `data\karakama\evtitem.dat` | 255 | An event item's name and description |
| `terminal/pages.csv` | `data\umn\*.uml` | 326 | The text of a page of the terminal: a mail body or a keyword page |
| `terminal/mails.csv` | `data\umn\header.lst` | 81 | A mail of the mail list |
| `terminal/keywords.csv` | `data\umn\dbheader.lst` | 245 | A keyword of the database |
| `terminal/plugins.csv` | `data\endou\umn\umntxt.bin` | 6 | A plug-in's name and description |
| `terminal/mail-tree.csv` | `data\endou\umn\histree.bin` | 128 | The mails a mail leads to |
| `terminal/guide.csv` | `data\umn\eventNN.txt` | 135 | A line of the terminal's guide: id `<event>:<line>` |

Every byte of the record files is a field of a table, except two rows of `paraup.bin` that belong to no character (16 bytes). A column named `unused_XX` holds bytes at offset XX of the record that no code of the game reads: changing it has no effect. A flag the code tests without a known meaning is written as its value (`0x2000`).

### The battle data

`data\yamamoto\batdat.bin` starts with a header of 20 words: the number of sections, the file's size and the byte offset of each section in the order of the table above. The battle reads it whole and finds each record by its section's offset and its number; the shop and the menus read the same records. A section runs to the next one, so the rows of each table are those of the file, and a mod changes records but adds none.

`units.csv`, records of 0x34 bytes, the first part of the battle's parameter block of a unit:

| Column | Meaning |
| --- | --- |
| `max_hp`, `max_ep` | The highest HP and EP; an enemy starts the battle with them |
| `attack`, `physical_defense`, `ether_attack`, `ether_defense` | The four parameters a level raises (capped at 999 for the party) |
| `accuracy`, `evasion` | The hit and evasion terms of the hit rate (capped at 99 for the party) |
| `agility` | The term of the wait count between turns |
| `move_kind` | How the unit moves to its target; the move command compares it with 4 |
| `attack_range`, `defense_range` | The distance, in hundredths, a unit keeps when it walks up to another: its own when it moves, the other's when it is approached |
| `level` | The level, 1 to 99 |
| `size_class` | The unit's size, which the battle's effects and camera choose by |
| `counter_rate` | The base chance of a counterattack |
| `script_value_17`, `script_value_1e` | Values the enemies' AI scripts read and write with their unit parameter command (its categories 15 and 19) |
| `conditions` | The status conditions the unit starts with |
| `special_defense` | The defence bits the special attacks test |
| `flags` | `no_hit_result_2`, `no_hit_result_1` (results of the hit rolls the unit is spared), `agws` (the unit is an A.G.W.S.), `no_near_attack` (techniques of the near range cannot reach it), `reversed_recovery` (healing items hurt it), `blocks_back_line` |
| `boost_chance` | An enemy's chance, in percent, to boost |
| `start_boost` | An enemy's boost count at the start of the battle |
| `status_protect_1` to `status_protect_8` | The statuses of each of the eight groups the unit is immune to |

Rows 1 to 32 are the values a new game gives the characters and the A.G.W.S.; the party carries its own values in the save from then on, so they change a new game, not a saved one.

`enemy-rewards.csv`, records of 0x14 bytes, id the enemy's character id:

| Column | Meaning |
| --- | --- |
| `experience`, `money` | The experience and the gold the party gains. The result screen counts the totals up over some seconds; experience is shared among the members still standing |
| `tech_points`, `ether_points`, `skill_points` | The T.Pts, E.Pts and S.Pts gained (multiplied by the event timer's factor while it runs) |
| `normal_drop_rate`, `rare_drop_rate` | The chance of the normal and the rare drop, 0 to 100; skills raise the rare one |
| `change_rate` | The chance shown beside the change item by the battle's debug display; the battle itself does not read it |
| `normal_drop_kind`, `rare_drop_kind`, `change_kind` | `item`, `weapon`, `ammo` or `accessory`: which list the number after it names |
| `normal_drop`, `rare_drop`, `change_item` | The number of the thing in that list, 0 for none, with its name. `change_item` is what the enemy turns into when a technique changes it into an item |

`techniques.csv`, records of 0x18 bytes:

| Column | Meaning |
| --- | --- |
| `target` | Who the technique reaches: the range (`range_line`, `range_air`, neither for near), `not_agws` (leaves A.G.W.S. out), `self`, `whole_side` (every unit of the side), `fallen` (fallen units in place of standing ones) and the side, `own_side` and `other_side` |
| `ep_cost` | The EP the technique costs, before the skills' reductions |
| `flags` | `no_counter`, `special_flow` (the end of the action follows the caller); 0x100 to 0x400 the knockback and the hit rolls |
| `job_type` | Which of the eight kinds of action the technique is |
| `extra_row` | Not 0: the key guide's second row; 1 doubles the damage on a status |
| `power_level`, `agility` | The base terms of the power level and of the speed bonus |
| `status_kind_1` to `status_kind_3`, `status_category`, `status_rate`, `status_mask` | The statuses the technique inflicts: their kinds, category, chance and bits |
| `act_motion` | The unit's motion for the technique |
| `hit_count` | The number of hits |
| `kind` | The timeline's selector; `fixed_ap` (6) costs 6 AP whatever the weapon |
| `attribute` | The kind of hit (`strike`, `slash`, `pierce`) and the element (`ice`, `fire`, `lightning`, `spirit`, `beam`), as the key guide names them |
| `motion`, `effect` | The motion played and the battle effect started |

`weapons.csv`, records of 0x20 bytes: `attack`; `price` (the sale price is half of it); `flags`, `takes_ammo` and `cannot_sell`; `characters`, who may equip it (`character_1` is 0x8000); `motion_type`, 1 when the weapon loads its own motion for its technique; `class`, `character` or `agws`; `mounts`, the mount places of an A.G.W.S. it fits; `ap_cost`; `ammo_attack`, not 0 when the attack of the loaded ammunition counts in place of the weapon's; `weight`, which counts against an A.G.W.S.'s limit; `wagl`, the WAGL the shop shows; `technique`; `double_action`; `ammo`, the ammunition a newly equipped weapon is loaded with; `physical_defense`; `physical_armor`, the P.Arm the shop shows for an A.G.W.S. weapon.

`items.csv`, records of 0x14 bytes:

| Column | Meaning |
| --- | --- |
| `price` | The shops' price |
| `flags` | `usable_in_menu` (the item menu offers it), `cannot_sell`; 0x2000 and 0x4000, which every item has, are tested by no code of the items |
| `target` | Who the item reaches, as a technique's `target`; `whole_side` uses it on the whole party from the menu |
| `use` | `double_use`: a double action may use the item twice; 0x02 stops a healing item on units with the unit bit 0x1000 |
| `power` | The amount: HP restored is `power` × 50, EP `power` × 10, a rate `power` / 20 of the maximum; for `set_status`, `protect_status` the status group |
| `clear_group` | For `clear_status`: `all`, or one of the two groups of statuses |
| `effects` | What the item does, in this order: `recover_hp`, `recover_ep`, `clear_status`, `recover_hp_rate`, `set_status`, `protect_status`, `wait_offset`, `growth`, `power_switch`, `skill_points`, `ether_points`, `tech_points`, `party_byte`, `damage_hp_rate` |
| `value` | The statuses set or protected, the wait offset, the parameters a growth item raises |
| `sound` | The sound effect the item plays in battle |

`ammo.csv` (records of 0x0e bytes): `attack`, used in place of the weapon's; `status_category`, `status_rate`, `status_mask`, the status the ammunition inflicts; `price`; `flags` (`cannot_sell`); `weapon`, the weapon it loads in. `accessories.csv` (0x10): `price`, `flags`, `characters`, `category` (the icon the menus draw), `physical_defense`, `ether_defense` (the P.Arm and E.Arm of an A.G.W.S. part) and `skill`, the skill the accessory teaches. `frames.csv` (0x10): `price`, `agws` (the A.G.W.S. that fit it), `frame_hp`, `physical_armor`, `ether_armor`, `agility`; `engines.csv` (0x0c): `price`, `agws`, `drive_power`. `ethers.csv` (0x0c): `flags` (`once_per_battle`: the ether is disabled for the rest of the battle once used; `no_transfer`), `weight` (the Wt the ether takes when set), `technique` and `point_cost` (the E.Pts of an evolution, half of it for a transfer). `skills.csv` (8 bytes): `type_flags` and `level_flags`, the bits the skill code tests. `experience.csv`: for each level from 0, `to_next_level`, the experience the next level needs.

The tables of a character, id the character's number:

| Table | Columns |
| --- | --- |
| `parameters.csv` | `start_<parameter>`, where a new game starts each parameter's level curve, and `level_100_<parameter>`, the value the curve moves toward with each level, for attack, physical and ether attack and defence, accuracy, evasion, max HP and max EP |
| `special-table.csv` | Eight pairs `special_N`, `level_N`: a special technique and the level it is learnt at (0: from the start) |
| `normal-init.csv`, `special-init.csv`, `ether-init.csv` | The normal techniques, special techniques and ethers a unit starts with |
| `default-equipment.csv` | The three weapon slots (`weapon_N`, `hand_N`, `ammo_N`), three accessories, the A.G.W.S. with its `frame` and `engine` a new game gives |

### The menus' files

- `shops/goods.csv`: each of the 20 shops has nine lists of up to 20 numbers, `items`, `weapons`, `accessories`, `ammo`, `agws-weapons`, `agws-accessories`, `agws-ammo`, `frames` and `engines`, each number shown with its name. A list ends at its first 0. `shops/agws.csv` gives the four A.G.W.S. a shop sells.
- `menus/skills.csv`: `level_cap` and `point_cost` of each skill; `menus/skill-levels.csv`: the points each skill level needs.
- `menus/technique-growth.csv`: for each technique of each character, `base_power`, `level_point_increment`, `level_point_base`, `speed_point_cost` and `wait_point_cost`, the costs of the technique menu. `menus/technique-start.csv`: `level`, `speed`, `wait` and `level_limit` at a new game.
- `menus/parameter-growth.csv`: for characters 1 to 7, the rate and the base of each parameter that the parameter menu raises.
- `menus/ether-tree.csv`: the ethers (1 to 80) an ether evolves into, 0 for none.
- `menus/save-places.csv`: `area` and `place`, the two lines the save screen shows for the save point of map `map`; each holds 32 bytes. The save screen looks through the first 37 rows. A save in a map without a row shows the `area` of the first row of a map in the same area and an empty second line ([saves](saves.md#the-save-and-load-screen)).
- `menus/segment-texts.csv`: the texts of the segment addresses in three groups, `description:N`, `item:N` and `place:N`; segment N + 1 shows text N of each group. The groups share the file's room: the descriptions 960 bytes, the item names 384, the places the rest of the 8 KiB the menu reads.

### The field's files

- `field/item-boxes.csv`: what box or item symbol number N gives: `kind` (`item`, `weapon`, `ammo`, `accessory` or `event_item`) and `item`, the number in that list with its name, `count`, and `money`, which when not 0 is given in place of the item; `chance` is the box's weight in the Driller game.
- `field/event-items.csv`: the name and the description of each event item; both share the record's 128 bytes.

### The terminal

- `terminal/pages.csv`: the text of each page file `data\umn\NNNN.uml` (id `NNNN`). A page file is a 96-byte header, the text up to a zero byte, then the JPEG pictures that its header's table places. A text longer than the room before the pictures moves them behind it and the table follows; a page holds at most 512 KiB. The text keeps the page's marks: `@*` places a mark, `@(` `@)` and `@<` `@>` hide the text between them until the plug-ins that reveal it are installed, as the font's control codes do with tags.
- `terminal/mails.csv`: the mail list. `subject` and `sender` are the two lines the list shows; the list leaves out their first 9 and 8 bytes, the labels `Subject: ` and `Sender: ` (6 and 8 bytes in the Japanese release), so a subject keeps its label. `reply_1` to `reply_3`, `attachment`, `scenario_limit`, `plugin` and `cost` are the mail's replies, attachment, the story point it waits for, the plug-in it needs and its cost. The page of the mail shows its own copy of the subject in `terminal/pages.csv`.
- `terminal/keywords.csv`: each keyword's `title` in the database and `flag`, the game flag that unlocks it.
- `terminal/plugins.csv`: the six plug-ins' `name` (31 bytes) and `description` (95 bytes). The Japanese release's records are one byte shorter, its names one byte longer.
- `terminal/mail-tree.csv`: the four mails each mail's history leads to, 255 for none, each with its subject; `[subject]` is the mail's own.
- `terminal/guide.csv`: the lines of the guide's dialogues, `data\umn\eventNN.txt`: `speaker` (`UKUN` or `SHION`) and `text`. In the file a message is text with `\` and octal digits for its control bytes; the table shows those bytes as tags and writes them back as octal escapes, `{1f}`, the wait for a button, followed by a line break.

The pictures of the pages are JPEG files inside the page files, which the terminal decodes when it shows a page; they have no twin, so they are no pictures of `textures/`. A mod changes them by replacing the page file below `files/`.

## The Japanese release

The texts of the Japanese release are EUC-JP, the encoding the font draws in both releases, so its tables read and write the same way, with Japanese characters in place of English ones. The tables, the files and the fields are the same; the plug-in texts differ as said above.

## Files that are not in the tables

| Files | What they are |
| --- | --- |
| `data\yamamoto\think\thinkNNN.bin` | The monster sets of the battles: the enemies, their places and their AI scripts as bytecode. A mod replaces a file whole |
| `data\yamamoto\map\mapNNN.bin` | The battle stages: geometry, camera and lights (containers of three members) |
| `data\yamamoto\pc\*.bin`, `data\yamamoto\wpn\*.bin` | The battle models' motion and weapon data of the characters |
| `data\matumoto\enemy.dat`, `spline.dat`, `MC_*.dat` | The field enemies' placement, paths and motion data |
| `data\carddata\...` | The card game: its card bases, card information, decks and pictures |
| `data\nisimori\...`, `data\robo\...` | The A.G.W.S. battle game's actors and data |
| `data\tanaka\CASINO.res` | The casino's resources |
| `data\umn\db_fileno.txt`, `data\umn\header.lst`'s page headers | The database's order of keywords, a plain list; the copies of the pages' headers in the lists |
| `data\yajima\hddi.bin`, `scenario.txt`, `nisui.euc`, `data\endou\test00.txt` | The console's hard disk installation and texts of the developers' test programs |

A mod changes any of them by replacing the file, or a member of a container, below `files/` ([modding: raw files](../modding/getting-the-files.md#raw-files)).

## How it is checked

`test_x1_table_forms` runs on the user's main pack. It exports every table (36 tables, 5,081 rows, 50,831 cells with the information columns) and imports every cell back: no file changes and no cell is refused. It builds each record file again from zero bytes (the battle data keeps its header) by importing every cell of its tables: `batdat.bin`, `shopdata.bin`, `skilldat.bin`, `tecdata.bin`, `tecinit.bin`, `etree.bin`, `savemap.bin`, `itembox.dat`, `umntxt.bin` and `histree.bin` come back byte for byte and `paraup.bin` but for its 16 bytes of no character, and a new export of every rebuilt file gives every cell of the game again. It edits a price, an enemy's HP, a technique's flags, an enemy's drop, a save point's name, a segment item's name, a box's money, an event item's name, a page, a mail's subject and cost, a keyword, a plug-in, the mail tree and a line of the guide, and a new export of the files the import wrote has those cells and every other cell as before. A page whose text grows past its picture moves the picture behind it with its table. Cells the game must refuse are refused with the reason. The test skips without the user's data ([automated checks](../guide/checks.md)).

Step runs with a mod of tables show the changes in the game: an item's price, its flags by name and a shop's list written as a reference (`2 (Med Kit S)`) in a shop of the developers' shop test (`test=6`), enemies with 1 HP that fall to the party's first attacks in a battle (`battle=0.0,pilot=1`), whose edited rewards the result screen counts up to the edited totals, and a mail's subject in the mail list and its page's text in the terminal (`terminal=1`).
