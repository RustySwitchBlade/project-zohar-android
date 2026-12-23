# Releases

Episode I came out on several discs, and each release runs a program of its own (see [disc conversion](conversion.md#identification) for the list). The module's code plays two of them: the North American release SLUS-20469 and the Japanese release SLPS-29002. There is one game code for both. Where the Japanese program does something else, the code asks which release the data are of and takes the Japanese path there; everything else is shared. A disc of another release is converted, and the game does not start from it unless the program is started with `--start-unsupported`.

[← Back to Episode I](README.md)

## How the code knows the release

The converter writes the label of the disc's program into the main pack's manifest. When a session starts, the program reads it (`ZGameConverter.data_identity`) and hands it to the game as `ZGameRunArgs.program`. `x1_release_set` (`games/x1/port/x1_release.c`) keeps whether that label is `SLPS-29002`, once, before the game's own start-up, and `x1_release_is_japanese()` (`games/x1/include/x1_release.h`) gives it to the code from then on. The value does not change while a session runs. Data without a program label, and data of the North American program, take the North American behaviour, so a session of the North American data runs exactly the code it ran before the Japanese path was added.

The converter's list of the programs the code plays is `kPlayedPrograms` (`games/x1/convert/x1_convert.h`). The launcher, `zconv identify` and a session's start take "supported" from it.

## Text

The game shows text from the disc's files and text of its programs ([text](text.md)). With the Japanese data, everything that comes from the disc is Japanese: dialogue, event and field messages, the menus that scripts open, mails, plug-in texts and the database. The interface text that the programs held (the main menu, the battle interface, item, ether and enemy names, system messages) comes from the module's text tables, which are English, the same tables as for the North American data. The Japanese program's own interface strings are not used, except the kana labels of the database's index bar, which the Japanese data's grouping of the entries needs (see below); they are an entry of the text table `ov02.en.txt`.

The disc's Japanese text is EUC-JP, the encoding the font code of both programs draws. The English tables are drawn with the Japanese release's fonts, which differ from the North American ones; the next section says how.

## The fonts

The Japanese font files (`data\font0.tex`, `data\font1.tex`) have the layout of the North American ones with a shorter table of proportional glyphs: 96 pairs of inked columns instead of 256, so the files are 320 bytes shorter. The converter tells the two layouts by the file's size and builds the same kind of twin ([disc conversion](conversion.md#font-twin)).

The glyphs of the two fonts differ in three places, and `games/x1/src/main/xgl_font.c` follows the Japanese program in each:

| Part | North American font | Japanese font |
| --- | --- | --- |
| Kanji of JIS level 2 | Every code at its place in the JIS rows (some places hold Latin signs) | Only the kanji the texts use, in the order of a table of 167 codes; glyph 3744 plus the code's index, 3743 for a code the table lacks |
| Proportional glyphs | 256: Latin letters, digits and signs, reached through codes of row 0xA3 and of the level-2 rows | 96: the digits, the full stop, the Latin letters of row 0xA3, a hyphen and two accented letters of row 0xA7 |
| Proportional width | The table's columns with one more on each side, the default width for an empty entry | The table's columns with one more to the left and two more to the right |

The Japanese program also placed each glyph at its whole pixel position (the North American one 8/16 of a pixel left and 9/16 up), and kept the line height that control code 21 sets only until the end of that frame's text: it set the height back to 8 at every flush. The module does the same with the Japanese data.

An English text is written in ASCII, which the font turns into two-byte codes before it draws. With the Japanese font, letters and digits become the codes of row 0xA3, whose proportional glyphs the font has; the space becomes the empty slot of that block and takes the default width; the hyphen becomes the font's proportional hyphen. The other signs (comma, colon, quotes, brackets and the rest) become the full-width signs of row 0xA1. Where the text asks for proportional glyphs, such a sign is drawn from its full-width cell cut to the columns that have ink in the twin, with the margins of a proportional glyph, and measured the same way, so an English line keeps its spacing.

The North American additions to the font code (the ASCII glyphs, the escapes `#xx`, the wrap width, the default width, the proportional mode and the slant of control code 21) stay in use with the Japanese data, because the English tables need them. Control code 21 keeps the North American length; the Japanese program counted one byte more.

### The battle font

The battle draws its command names, technique and enemy names with a picture font of its own (`menuFontPut`, `games/x1/src/ov01/menu.c`). The Japanese one has 202 glyphs of 16 by 18 pixels, 16 to a row, reached through a table of EUC-JP codes: katakana, full-width digits and capitals, a few small letters and signs, and the kanji of the technique names. An English name is drawn in the cells of the North American font, 10 pixels apart: each letter takes the full-width capital (the font has no small letters), digits the full-width digits, and the slash, full stop and hyphen their signs; the glyph is narrowed into the 10-pixel cell without its empty side columns. A character the font lacks leaves its cell empty.

## Other differences the code follows

| Where | North American program | Japanese program |
| --- | --- | --- |
| Scene windows (`WIN_initScene`, `TWIN_drawScene2`, `src/main/twsys_init.c`) | Lines 26 pixels apart, window 86 pixels high | Lines 34 pixels apart, window 102 pixels high |
| Mail list (`UmnMailHeaderCreate`, `src/ov02`) | The subject follows a 9-byte label | The subject follows a 6-byte label |
| Plug-in texts (`UmnPluginTextGet`, `tskUmnPluginPas`) | Records of 128 bytes, the description at byte 32 | Records of 127 bytes, the description at byte 33 |
| U.M.N. database's index bar (`disp_index`, `tyaUmlDatabaseMain`, `dbheader_load`, `src/ov02/tya_uml.c`) | 26 letters, two bytes each | The 10 kana rows (あ to わ), four bytes each, the header 88 pixels further right; the cursor's index runs over 11 values. They match the 10 groups of the Japanese `data\umn\db_fileno.txt`, which sorts the entries by their reading. The list's header line value is 16 (24) |
| Title screen's menu labels (`Title`, `src/ov02/title.c`) | Labels 180 pixels wide at x 166 (selected) and 140 at x 186 | Labels 120 pixels wide at x 196 and 80 at x 216, the widths of its label picture |
| Title of the A.G.W.S. game (`src/ov12/rg_title.c`) | Pictures `blue_e`, `red_ecpt`, `sel_e1p`, `sel_ehlp`, `sel_evs`, `sel_eext`; two backgrounds in turn | Pictures `blue`, `red_capt`, `sel_1p`, `sel_help`, `sel_vs`, `sel_exit`; three backgrounds in turn |

The North American program supports movie subtitles from `.cap` files beside each cutscene (`data\movie\mpeg2\<name>.cap`), though neither retail disc ships `.cap` files. A mod may supply `.cap` files for any cutscene in either release (see [movies](movies.md#cutscene-captions)).

## What is not followed

These differences of the Japanese program are known and not followed; the North American code runs instead:

- The positions of the texts of the card game (`CardOpenProc`, the captions of `CGCPYamaDispSub` and `CGCPJunkDispSub`), of the battle's key guide (`menuKeyGuideHelp`), of the A.G.W.S. game's confirmation window (`_DispDetermWindow`) and of the names over the battle's units (`monsNameDisp`): they place the Japanese program's own strings, and the module shows the English strings of its tables there, which the North American positions fit.
- The battle's rules: the functions of overlays 1 and 12 that differ make the same calls and use the same constants; the differences are the range checks with a log line, the log lines and the debug switches that the North American program added, and the line numbers of assertions.

## Saves

Saves are kept by program ([saves](saves.md)): those of the Japanese data are in `x1/saves-SLPS-29002` under the user data folder, apart from the North American ones.

## How it is checked

`test_game_convert` converts a synthetic Japanese disc and checks that its data can start, and that a disc of the Reloaded release cannot. `test_x1_font_twin` builds the twin of a font of each layout. Runs of the user's Japanese data from the title, a field scene, an event scene, a battle, the main menu, the terminal and the minigames end without a crash or a problem in the run report, and the pictures show the Japanese text and the English interface drawn. A scene sweep over a sample of 95 of the 568 scenes (`tools/sweep/x1_sweep.py`) and a battle sweep over 20 battle definitions (`tools/sweep/x1_battle_sweep.py`) give the same outcomes and the same counts with the Japanese data as with the North American data: no crash, no hang, and the same faults of the original in the same scenes; the 20 battles end the same way with the same numbers of turns, effects and battle messages. The database is reached with `terminal=database` ([automated runs](automated-runs.md)); its kana bar jumps to the group of each row.
