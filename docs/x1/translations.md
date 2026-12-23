# Translations

> A step-by-step guide to translating the game, in plain words and without the internals, is [Modding: text](../modding/text.md#translations).

A translation of Episode I, or any other change to what the game says, is a mod of text tables: CSV files that hold each text of the game beside the text the mod gives it ([text tables](../base/text-forms.md)). It may hold glyph patches for the letters the font lacks. A translation holds no file of the game: when a session builds the mod's generated layer, the program writes the texts into the user's own script volumes and font and into the program's text tables. Mods are a mechanism of the program, the same for every game ([mods](../base/mods.md)).

Episode I keeps its text in the project's text tables (menus, system messages, the battle interface and its names), in the script volumes on the disc (dialogue, event messages, the menus scripts open) and in the fonts (the glyphs). The sample in `tests/data/x1_translation_sample` shows each kind of change; its `README.txt` is the detailed guide for translators: the font layout, the encoding and every control code.

[← Back to the index](README.md)

## The text tables of Episode I

`zmod extract --game x1` writes them into `text/` of the extracted folder ([modding: text](../modding/text.md)). On the English release there are 491 tables of 12,268 rows:

| Table | What it holds | Rows |
| --- | --- | --- |
| `scenes/<volume>.csv` | The texts the script of a scene shows, one table per script volume: `data\scene\STnnnn.evt` of the field places (`scenes/ST0210.csv`), `data\scene\SCEnnnnn.evt` of the story events. Id `<class>:<constant>` | 9,615 in 483 tables |
| `scripts/system.csv` | The texts the library scripts show (`data\system.evt`; `data\base.evt` shows none) | 1 |
| `menus.csv` | The main program (`text\main.en.txt`): menus, the save screen, field messages | 685 |
| `battle.csv` | Code overlay 1 (`text\ov01.en.txt`): ether, technique and enemy names, battle messages | 1,254 |
| `title-and-terminal.csv` | Code overlay 2 (`text\ov02.en.txt`): the title and the terminal | 103 |
| `card-game.csv` | Code overlay 10: the card game | 416 |
| `casino.csv` | Code overlay 11: the casino and its picture viewer | 69 |
| `agws-game.csv` | Code overlay 12: the A.G.W.S. battle game | 123 |
| `sound.csv` | The sound driver | 2 |

The rows of a scene are the string constants its classes show, found from how the scripts use them ([the script machine](script-machine.md#the-texts-of-the-scripts-in-text-tables)); their context is the speaker of the line where the script prints a label before it. The rows of the other tables are the entries of the program's text tables ([text](text.md)), with the key of the entry as the id and the part of the program and its source file as the context. Rows of the developers' script menus, in Japanese, are among the scenes' rows: the scripts show them when the developers' tools are on.

A scene's dialogue reads as the script prints it:

```text
id,context,original,text
ST0210:40,speaker's name,/[label(Allen)],/[label(Allen)]
ST0210:60,Allen,"You want to move on to real combat? All right then, I'll transport you to your original location after the battle is over. Are you ready?","You want to move on to real combat? All right then, I'll transport you to your original location after the battle is over. Are you ready?"
```

The label is a row of its own and serves every speech of that speaker in the scene, so renaming the speaker is one row.

## Tags of Episode I

The tags of the font's control codes are those of [text tables](../base/text-forms.md#tags). Besides them:

| Written | Meaning |
| --- | --- |
| `/[label(Name)]` | The speaker's name above the window |
| `/[waitkey(64)]` | Wait for a button |
| `/[clear()]`, `/[close()]` | Clear the window, close it |
| `/[wait(n)]` | Wait n frames |
| `/[color(0xRRGGBB)]` | The colour of the text that follows, `0x808080` neutral |
| `/[font(...)]`, `/[code(n)]` | A font setting, the raw byte n |
| `/[$0]` | A value the script puts in |
| `%d`, `%s` | A number, a text the program puts in (the tables of the program) |
| `é`, `ç`, `ä` and the other accented letters | The glyph escapes `#00` to `#3f` of the fonts' proportional block: Æ À Â Ä Á Å Ã Ç É Ê Ë È Í Î Ï Ì, Ð Ñ Œ Ó Ô Ö Ò Õ Ø Ú Û Ü Ù Ý Ÿ, æ à â ä á å ã ç é ê ë è ﬁ ﬂ í î, ï ì ñ œ ó ô ö ò õ ø ú û ü ù ý ÿ, in this order; `—` is `#86` |
| `#` | The character # (`##` in the game's bytes) |
| `{#b0}` | Any other glyph escape `#xx`, by its number (the free glyphs `#ae` to `#bf` a glyph patch draws among them) |

The font draws the characters of JIS X 0208 of the rows 0xa1 to 0xcf (symbols, full-width letters and digits, kana, Greek, Cyrillic and the first level of kanji). The codes from 0xd0 on are the cells of its proportional block, which the game reaches through the escapes, so they are written as tags.

## What a mod's rows may change

- A text of a scene becomes a new text constant of its class, and the volume is written again. A text has 1 to 65,534 bytes and no zero byte. The console kept a field or event volume in a class image of 184,320 bytes; the program has no such limit.
- An entry of the program's tables keeps its conversions (`%d`, `%s`, in their order), and an entry the program copies into a character array of the original's size fits it: `tools/translation/text_cells.py list` prints those entries and their sizes ([the text cell check](#the-text-cell-check)). The layer's table holds only the changed entries and lies above the project's tables, entry by entry ([text](text.md#mounting-and-reading)).
- A row whose id the volume does not show, or a character the font cannot draw, is refused with the table and line.

## What is not in the tables

- The terminal's pages, mail list, keywords and plug-ins and the guide's dialogues (`data\umn\*.uml`, `header.lst`, `dbheader.lst`, `eventNN.txt`, `data\endou\umn\umntxt.bin`), the names of the save points' places (`data\endou\savemap.bin`), the texts of the segment addresses (`data\endou\mapex.bin`) and the names and descriptions of the event items (`data\karakama\evtitem.dat`) lie in records of the game's data files with the numbers around them: they are columns of the data tables below `tables/` ([data tables](data-tables.md)), and a translation changes them there. Ether, technique, item and enemy names are in `battle.csv` and `menus.csv`.
- The resource scripts of the scenes (`data\scene\*.txt`) hold commands, not text.
- Neither retail disc ships cutscene captions, though the movie player loads a mod-supplied `files/data/movie/mpeg2/<name>.cap` beside `data\movie\mpeg2\<name>.pss` when present; `zmod check` and `zmod diff` accept `.cap` files for existing `.pss` movies and validate their syntax (see [movies](movies.md#cutscene-captions)).

## Fonts and glyphs

The game has two fonts of the same layout: `data\font0.tex` draws the story events, `data\font1.tex` the fields, the menus, the title and the terminal. A glyph patch below `text/glyphs/` of a mod draws glyphs into one of them; the generated layer writes the font file, its twin under its content key and the path entry `twin:data\font1.tex` by which the font code finds the twin. A patch names a proportional glyph `glyph escape <xx>`, placed by the escape rule of this game's fonts (`games/x1/convert/x1_modding.cpp`, `engine/convert/zgc_glyph_patch.cpp`), and a text writes it `{#xx}`. The sample's `README.txt` describes the layout and `zconv glyphcells` prints cells of the user's font as the start of a patch ([data packs and tools](../guide/data-packs-and-tools.md)).

The battle's command names and status values are drawn with another font, which glyph patches do not cover: there `#b0` draws another glyph.

## The interface of the program

The game text is only half of what a player reads. The launcher, the settings page and the debug panels (the windows shown with F1, which the code calls the overlay, `zdbg_overlay`) take their text from the program's interface strings, which a language file translates. `zohar --strings` prints every interface string with its English text, in the form of a language file to start from. `zohar --check-language FILE` lists the keys a language file lacks, the keys the program does not have and the texts it cannot use, and exits with status 1 when it finds any. `app/lang/es.toml` is the Spanish file the project ships. See [Interface strings (zstr)](../base/strings.md).

## The text cell check

Most texts reach the program as pointers and may have any length. Some go into character arrays of the size the game gave them (`X1_TEXT_ARRAY_CELL` in `games/x1/src`): a text may fill such an array to its last byte, and a longer one is refused by the import of a mod's rows and cut at mount time with an error on the log channel `x1.text`. `tools/translation/text_cells.py` finds them by scanning the game sources:

| Command | What it prints |
| --- | --- |
| `text_cells.py list` | Every table entry the program copies into an array, with the unit, the key, the array's size, the file and the variable |
| `text_cells.py check <table.en.txt>...` | The entries of the given tables of the program's form that do not fit. Exit status 1 when one does not |
| `text_cells.py inc` | Writes `games/x1/convert/x1_text_cells.inc`, the sizes the import checks; a check of every build compares it with the sources |

The unit of a table is the start of its file name (`ov01.en.txt` is the unit `ov01`). The tool runs from the root of the repository; `--game x2` does the same for Episode II.

## The sample

`tests/data/x1_translation_sample` is a translation made entirely by the project, small enough to read in full. Its `mod` folder is the mod:

| File | What it changes |
| --- | --- |
| `mod/mod.toml` | The manifest |
| `mod/text/battle.csv` | One row: the name of the first battle command, `Knuckle`, becomes `Test Punch` |
| `mod/text/scenes/ST0210.csv` | One row: a dialogue line of the tutorial field (`ST0210:49`) becomes a test line that ends with three test glyphs `{#b0}` |
| `mod/text/glyphs/font1.txt` | A test glyph on the escape `#b0` of `data\font1.tex`, a glyph the game's font leaves empty |

## Limits

- The program reads only the language `en` of the program's text tables. A translation replaces the English texts.
- Up to 8 files of one table path of the program are read, the layer's among them.
- The English labels of the developer tools are compiled into the program. A translation cannot change them.

## How it is checked

`test_text_forms` exports and imports every text of the user's pack ([text tables](../base/text-forms.md#how-it-is-checked)). `test_x1_translation` mounts the sample folder and its pack (`zmod pack`) over the user's data with the generated layer they give, and checks that the layer took two rows and the glyph patch, that exactly the changed menu text, dialogue line and glyph differ from the data below, and that the main pack is untouched. A step run with a mod of this kind shows the edited texts in the tutorial field and in a battle (`out/x1/shots/text-csv/`). Both tests skip without the user's data. See [Automated checks](../guide/checks.md).
