# Text

Episode III keeps the text a player reads in many files of its disc, each with a form of its own: the strings of the place and battle scripts, the system messages of the menus, the Database and the other menu files, the narrations of the Data menu, the captions of scenes and movies, and the messages of the puzzle game. A mod changes all of them through text tables ([text tables](../base/text-forms.md)), which `zmod extract --game x3` writes into `text/`. The code is `games/x3/convert/x3_text_forms.cpp`, built like Episode II's ([text of Episode II](../x2/text.md#text-tables)). The text of the program's own interface is described in [the program's strings](../base/strings.md).

[← Back to the index](README.md)

## Text tables

On the US release there are 864 tables of 19,059 rows:

| Table | What it holds | Id of a row | Rows |
| --- | --- | --- | --- |
| `scenes/<place>.csv` | The texts of a place script, `cf\us\NNNN.sb` (`scenes/1220.csv`): talk windows, balloons, event messages, choices, keywords | `<place>:<string>`, the number of the string in the script | 10,321 in 647 tables |
| `battles/<script>.csv` | The texts of a battle script, `bat\us\XXX_Bnn.sb`: the messages of the battle and the skill names of the E.S. battles | `<script>:<string>` | 212 in 29 tables |
| `menus/menutext.csv` | The system messages, `mnu\us\menutext.txd`: the menus' labels and help texts, the options, the skill board, the save screens | `menutext:<n>`, the n-th message from 0 | 538 |
| `database/DBC.csv`, `database/DBC2.csv` | The entries of the Database, `mnu\us\DBC.bin` (by category) and `DBC2.bin` (by letter): bank titles, names, the short and long text of each tier | `<file>:<block>:<record>.<word>` | 1,454 and 1,473 |
| `database/njDBcommon.csv` | The labels of the Database screens, `mnu\us\njDBcommon.bin` | `<file>:<block>:<n>` | 48 |
| `menus/njBtlText.csv`, `menus/SegmentFileData.csv`, `menus/njDataText.csv`, `menus/MVtext.csv` | The words of the battle display, the Segment File, the Data menu with its chapters and scenes, the model viewer | `<file>:<block>:<n>` or `<file>:<block>:<record>.<word>` | 51, 88, 443 and 280 |
| `menus/synopsis.csv`, `menus/devchk.csv`, `menus/discchg.csv` | The story so far, the start-up checks and the disc change screen, `mnu\us\synopsis.txd`, `devchk.txd` and `discchg.txd` | `<file>:<n>` | 164, 20 and 7 |
| `narration/EP1.csv`, `narration/EP2.csv` | The narrations of the first two episodes that the Data menu plays, `mnu\pse\us\EP1.mes` and `EP2.mes` | `<file>:<cut>` | 69 |
| `captions/evt/<scene>.csv`, `captions/mov/<movie>.csv`, `captions/bat/<name>.csv` | The captions of the event scenes (`evt\us`), the movies (`mov\us`) and the voices of the battles (`mov\us\bat`) | `<name>:<n>`, the n-th line with a time from 1, the time as the context | 1,324, 1,435 and 139 |
| `puzzle/Message.csv` | The messages of the puzzle game, `mg1\us\Message.Dat` | `Message:<n>` | 930 |
| `menus.csv`, `puzzle.csv` | The program's text tables, `text\main.en.txt` and `text\ov04.en.txt` ([the game text tables](#the-programs-tables)) | the entry's key | 36 and 27 |

The id of a container row names its block and the place of the text in it: `DBC:0:2.5` is word 5 (the name) of record 2 of block 0, `njDBcommon:0:12` the twelfth offset of the text table of block 0. A text that several words name is one row, named by the first of them, and its context says how many places share it. The bank title of the Database is one text for all the entries of its bank, so editing it renames the bank everywhere. `DBC.bin` and `DBC2.bin` hold the same entries in two orders, and a translation edits both tables.

### Which strings of a script are text

A script holds its strings in one table: the lines the player reads, and beside them the labels of the debug print, mostly in Japanese, and the names of events, voices, effects and files. The export follows the code of each script and takes the strings it passes to the engine calls that show them:

| Engine call | Argument | What it shows |
| --- | --- | --- |
| `talk.Msg`, `talk.Think`, `talk.Sys` | 1 | The talk, thought and system windows |
| `talk.Sel` | 1 | The choices of a selection box, `Yes\nNo` |
| `talk.EvtMsg` | 4 | A line of an event scene |
| `extalk.Msg` | 2 | A balloon over a person in the field |
| `extalk.KeyWait` | 1 | A keyword of the place (see below) |
| `bat.msgOn`, `bat.msgOpen`, `robo.msgOpen` | 1, 3, 3 | A message of a battle |
| `robo.dispSkillName` | 2 | The name of a skill in an E.S. battle |

A string reaches the call directly, through a global the code stored it in, or through a table of globals that holds string numbers: a battle script picks "Voyager is smiling at Shion." among ten such lines by the number of the unit. The context of a row is the speaker in brackets at its start, or the engine call that shows it.

Every other string of the script stays as it is. An edited script is written again with its new string table, its code, globals, names and imports unchanged, and must fit the buffer the game reads it into: 81,920 bytes for a place script, 65,536 for a battle script.

A few event lines of the data are Japanese placeholders written in Shift-JIS (`cf\us\1250.sb` and others). The game shows their bytes as the Latin letters of its font, and so does the table.

## Characters

Every text of the disc is in the encoding of the US font (`games/x3/src/main/xgl_font.c`). A byte below 0x80 is ASCII or a control code. A byte from 0x80 is the first of a two-byte character when the font accepts the pair (`x3_xglFontIsTextureGlyphCode`), and a character of its own otherwise. A table writes them as follows:

| Written | Bytes | Meaning |
| --- | --- | --- |
| a letter, a digit, a sign | itself | ASCII |
| é, ö, ä, â, ß, ®, Ü and the other letters of code page 1252 | one byte, 0x80 to 0xff | The font draws the characters of code page 1252 at these bytes |
| × ○ □ △ ● ★ ☆ ▲ ■ ▽ ← → ↑ ↓ ♪ ℃ 【 】 ― | the pair of JIS X 0208 | The symbols the font accepts as pairs. `<×>`, `<○>`, `<□>` and `<△>` are the tags of the buttons |
| Greek letters, ０ to ９, Ⅰ Ⅱ Ⅲ | the pair of JIS X 0208 | Σ of "Erde Kaiser Σ", Ω, α and β, the full-width digits, the Roman numerals |
| `{a4 a2}`, `{d7}`, `{a0}` | the bytes | Bytes the font draws as a character that another form already gives (the pairs of the hiragana row hold ä, é, ê, Ä and ®), and bytes that show nothing to tell them apart |
| `{19 02}`, `{0c 80 80 80}` | the bytes | A control code of the font with its operands ([text tables](../base/text-forms.md#tags)) |
| a line break | `0a`, or `0d 0a` in the system messages and the narrations | A new line. In those two kinds of file a lone `0a` is written `{0a}` |

A character of one byte that the font would read with the next byte as one of its pairs (a ¦ or a ¤ before another character) is refused, since it would draw another symbol. A character the font cannot draw, a kanji or ☃, is refused too.

Besides the font's codes, the texts keep their own markup as it is:

| Written | Where | Meaning |
| --- | --- | --- |
| `[Name]` at the start | Scripts | The speaker of a talk window. The window draws the name in its own field |
| `\n` | Scripts, captions, menu containers, `.txd` files, the puzzle game | A new line on the screen, written as a backslash and an n |
| `<f>`, `<wN>`, `<lN>`, `<sN>`, `<k...>` | Scripts, the puzzle game | The window waits for a button, pauses, sets its rows, its speed, or marks a keyword |
| `<colBBGGRR>`, `<cole>`, `<xN>`, `<ATR0>`, `<word>` | Menu containers, battle scripts | Colour, the grey back, a column, an element icon, a highlighted term of the Database |
| `<L1>`, `<R2>`, `<○>` | Scripts, menu containers, the puzzle game | Button pictures |
| `$col404080;`, `$prop1;`, `$ax24;` | Everywhere | The font's commands |
| `%d`, `%s`, `%button5` | System messages | A number, a text or a button the program puts in |
| `\b`, `\31`, `\m` | `synopsis.txd`, `devchk.txd`, `discchg.txd` | Escapes the game expands when it reads the file: a button picture, an octal byte, the size of a save |
| `[base/ruby]` | Captions | Ruby |

A keyword works in two places. A balloon marks it with `<k...>` (`<kMöbius Hotel>`), and the script waits for the player to have heard it with `extalk.KeyWait`, whose row holds the same word. A translation changes both, the tag in the balloon and the keyword row of the same place, so that they stay equal.

## How the files are written again

The import writes a file only when a row changes one of its texts, and keeps every byte that is not a text:

- A script: the string table built again, the offsets of the sections after it moved, everything else the same.
- `menutext.txd` and the other `.txd` files: the offsets and the texts in their order. `menutext.txd` must stay within the game's 16,384 bytes, `synopsis.txd` within 130,560.
- A menu container: each block built again with its records or its table as they were and the texts after them, the words that name a text moved to its new place, the blocks at multiples of 16 bytes as the game's files have them. Each file has the room of the buffer the game reads it into (2,048 bytes for `njBtlText.bin` and `njDBcommon.bin`, 10,240 for `SegmentFileData.bin`, 32,768 for `njDataText.bin`, 51,200 for `MVtext.bin`, 524,288 for `DBC.bin` and `DBC2.bin`).
- A narration or a caption file: the text of each changed line replaced, every other byte as it was. A narration's cut must fit the game's text block of 2,028 bytes and cannot hold a `#`, which starts the next cut. A caption is one line, and a `[` in it must open a ruby `[base/ruby]`.
- `Message.Dat`: the offsets and the texts in their order after the positions of the messages, which stay.

Read back without an edit, every file builds to the game's bytes. A file whose layout differs from the game's gives no rows, so a row is never applied to a file the import would not write back the same.

Some texts are no rows because the game does not show them or reads them as data:

- The system messages the program shows its own text for, the messages about the memory card (`games/x3/src/main/systemMessageTable.c`): their words are entries of `menus.csv`.
- Messages 587 and 589 of `Message.Dat`, the tables of the characters of the puzzle game's passwords.
- The string "-1" of the Database, which marks a tier that does not exist.
- The narration files of the folder other than `EP1.mes` and `EP2.mes`, Japanese tests that the release never plays.
- Empty texts and texts of the font's commands alone.

A stage hint of the puzzle game (message 299 plus the number of the stage) that starts with the letter N means that the stage has no hint: the stage menu then leaves out its hint entry (`games/x3/src/ov04/menus.c`). A translated hint keeps an N at its start exactly when the original has one.

### The puzzle game's sprites

The puzzle game draws some of its texts with sprites of its own (`x3_recordTextShow`, `games/x3/src/ov04/hud.c`), not with the font: the messages 890 to 932 of `Message.Dat` (PRESS START BUTTON!, GAME OVER, the combo words and the rest), and in `puzzle.csv` the entries `actor_*`, `board_play_world_0_00`, `board_play_edit_stage_00`, `screen_modes_*` and the modes and cheats of `minigame_main_*`. These sprites are A to Z, 0 to 9 and `/ : . ! ? ( ) > - + *`; a glyph that a mod adds to the font does not add to them. A small ASCII letter shows as its capital. The import refuses any other character in these texts. One that reaches the game another way leaves an empty place and a warning in the log (channel `x3.puzzle`).

Messages 908 to 910 (`ABCDEFGHIJKLMN`, `OPQRSTUVWXYZ()`, `0123456789.-!?`) are the rows of the keyboard on which the stage editor takes a title (`games/x3/src/ov04/menus.c`): each letter stands for the key at its place, so leave them as they are.

## The program's tables

The program's own text for the game's screens lies in `games/x3/text/main.en.txt` and `ov04.en.txt`, read by `x3_text` ([text of Episode II](../x2/text.md#the-tables) describes the form, which Episode III shares). A mod changes them through `menus.csv` and `puzzle.csv`, whose rows the import writes as a table of the entries they change. An entry that the program copies into an array of a fixed size keeps that size (`movie_dolby_on_text` 3 bytes, `movie_dolby_off_text` and `g_panel_no_label` 4, `g_result_times_text` and `g_result_scores_text` 168), and an entry the program formats keeps its conversions.

## Limits

- The tables are those of the US release, whose files lie in the language folder `us`.
- A line of a talk breaks where its text has `\n`, and `<lN>` gives the window its number of rows, which in the data equals the number of lines. A translation that changes the number of lines changes the `<lN>` of the line too.

## How it is checked

`tests/test_x3_text_forms.cpp` checks the readable form on texts made for it, each decoded and encoded back byte for byte, and the characters the font cannot draw. On the converted packs it exports every table, imports every row back unedited without a file or a refusal, edits a row of each kind of table, reads the edited rows back from a new export with every other row as before, writes the game's files again byte for byte when the edited rows get their text back, and refuses an id the game does not have, a character the font cannot draw, a brace not closed, and a character the sprites of the puzzle game lack. `tests/test_x3_puzzle_text.c` shows texts with the game's own code: small letters, characters without a sprite and a text longer than the records left.
