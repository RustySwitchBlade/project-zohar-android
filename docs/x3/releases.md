# Releases

Episode III came out on three two-disc releases, each with a program of its own (see [disc conversion](conversion.md#identification) for the list). The module's code plays two of them: the North American release (`SLUS-21389` / `SLUS-21417`, program `SLUS-21389`) and the Japanese release (`SLPS-25640` / `SLPS-25641`, program `SLPS-25640`). There is one game code for both. Where the Japanese program does something else, the code asks which release the data are of and takes the Japanese path there; everything else is shared. A disc of another release (such as the Asian release `SCAJ-20179`) is converted, and the game does not start from it unless the program is started with `--start-unsupported`.

[← Back to Episode III](README.md)

## How the code knows the release

The converter writes the label of the disc's program into the common pack's manifest (`main.zpk`). When a session starts, the program reads it (`ZGameConverter.data_identity`) and hands it to the game as `ZGameRunArgs.program`. `x3_release_set` (`games/x3/port/x3_release.c`) records whether that label is `SLPS-25640`, once, before the game's own start-up, and `x3_release_is_japanese()` (`games/x3/include/x3_release.h`) supplies it to the code from then on. Data without a program label, and data of the North American program, take the North American behaviour.

The converter's list of the programs the code plays is `kPlayedPrograms` (`games/x3/convert/x3_convert.h`). The launcher, `zconv identify` and a session's start take "supported" from it.

## Text and fonts

Episode III routes every localized asset path through `x3_xglGetLanguageCode` (`src/main/xglDebugFile.c`). On the Japanese release the default language index is `1` (`"jp"`), so all scripts (`cf\jp\*`, `bat\jp\*`), menus (`mnu\jp\*`), Database files, narrations (`mnu\pse\jp\*`), captions (`evt\jp\*`, `mov\jp\*`), fonts (`mnu\jp\font0.bin`, `font1.bin`) and minigame data (`mg1\jp\*`) load from the disc in Japanese (EUC-JP).

Both Japanese font files have the same `0x78C00`-byte layout as the North American fonts, so the converter (`x3_convert.cpp`, `x3_font_twin.cpp`) builds their twins identically. In `games/x3/src/main/xgl_font.c`, the Japanese path treats every lead byte `>= 0xA0` as a two-byte EUC-JP glyph (mapping row `0xA9` to empty, matching `SLPS_256.40`), sets the proportional glyph table size to `0xC0`, and restricts single-byte Latin draws in `FlushCore` to bytes `< 0xA0`.

Both `zmod` data tables (`games/x3/convert/x3_tables.cpp`) and text tables (`games/x3/convert/x3_text_forms.cpp`) decode and encode Japanese packs as EUC-JP whenever `bat\jp\batdat.bin` or the `jp` language folder is active.

## Differences the code follows

| Where | North American program | Japanese program |
| --- | --- | --- |
| Default language (`src/main/xglDebugFile.c`) | Language `0` (`"us"`) | Language `1` (`"jp"`) |
| Common effect packages (`src/main/xc_decode.c`, `src/main/srs.c`) | `ef\esp\us\cfdef.esp`, `ef\esp\us\default.esp`, `ef\esd\us\ce*_999.esd` | Tries `ef\esp\jp\*` / `ef\esd\jp\*` first and falls back to `ef\esp\cfdef.esp`, `ef\esp\default.esp`, and `ef\esd\ce000\*` when absent |
| Font lookup (`src/main/xgl_font.c`, `port/x3_font.c`) | `mnu\us\font0.bin` / `font1.bin`, CP1252 single-byte glyphs and subset EUC-JP pairs | `mnu\jp\font0.bin` / `font1.bin`, full EUC-JP two-byte pairs (`high >= 0xA0`), `0xC0` proportional glyphs |
| Options menu (`src/main/menuStatusWindows.c`) | Language option row offset base | Adds `+0x1B2` to the language option row index (`SLPS_256.40`) |
| Memory card families (`src/main/xgl_mc_request.c`, `port/x3_saves.c`) | `/BASLUS-21389Xeno3`, Episode II check `/BASLUS-20892Xeno2` | `/BISLPS-25640Xeno3`, Episode II check `/BISLPS-25368Xeno2` (`x2/saves-SLPS-25368`) |
| Button symbols (`port/x3_symbols.c`) | Swaps Xbox button icons in `mnu\us\window0..2.xtx` and `mnu\us\font1.bin` | Also swaps Xbox button icons in `mnu\jp\window0..2.xtx` and `mnu\jp\font1.bin` |
| Puzzle minigame text (`src/ov04/minigame_main.c`, `voice.c`, `menus.c`, `convert/x3_text_forms.cpp`) | `mg1\us\Message.Dat`: 1,024 32-bit offsets, alignment and default-position tables, text at `0x2800`; combined editor help page `0x1B1` | `mg1\jp\Message.Dat`: 1,024 16-bit offsets, text directly at `0x0800`, indices shifted from `0x1BA` (`-1`, then `-3` from `0x1BF`), overlay banners/templates supplied from `ov04.en.txt`, reward notices read from resident item tables, nine separate editor HUD callouts (`0x1B1..0x1B9`) |
| Puzzle minigame graphics (`src/ov04/minigame_main.c`, `screen_modes.c`, `convert/x3_texture_windows.cpp`) | `HaKox` logo rectangles and positions in `mg1\us\Picture.xtx` | `GeMix!?` logo rectangles, HUD icon vertical offsets (`x3_gRecordImages` entries `0..9` and `75..77`), title letter positions, and palette block `792` in `mg1\**\picture.xtx` |

Confirm and cancel buttons are identical on both releases (`Circle` confirms, `Cross` cancels).

## Saves

Saves are kept by program ([saves](saves.md)): those of the Japanese data live in `x3/saves-SLPS-25640` under the user data folder, apart from the North American saves. New-game clear-data checks look in Episode II's Japanese save folder (`x2/saves-SLPS-25368`).

## How it is checked

`test_game_convert` converts synthetic Japanese discs (`SLPS-25640` and `SLPS-25641`) and verifies that they are supported while `SCAJ-20179` is refused without `--start-unsupported`. Live runs of converted Japanese discs verify the title screen, opening cutscene, Disc 1 and Disc 2 movies, active battles, field menus (Items, Database, Options with `--set input.button_symbols=xbox`, Load and Episode II clear-data check), the `GeMix!?` puzzle minigame (title, mode select and Stage 1-1), `zmod` extraction of Japanese scripts, `mg1\jp\Message.Dat` and `bat\jp\batdat.bin`, and a 19-scene plus battle sweep across both discs with zero graphics errors, script faults or hangs.
