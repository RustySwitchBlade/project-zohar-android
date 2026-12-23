# Movies

Episode I shows two kinds of movie. Picture streams are short silent clips made only of intra-coded pictures (each picture is compressed on its own, without reference to its neighbours). Their files start with the signature `ipum` and mostly end in `.ipu`. The logo screen, the scene movies of the field, the battle movies and the monitor screens on a map use them. Program streams (`.pss` files) are the cutscene movies: MPEG-2 video interleaved with stereo sound, played full screen.

The game's two movie players are game code of Episode I in `games/x1/src/main/xgl_1.c`. They keep their interfaces and their work records, so every caller works as it did. Underneath, the game module's movie module (`games/x1/port/x1_movie.c`) decodes the files with the base's video services, keeps the current picture in an image of the renderer and draws it, and feeds the sound of a program stream to the game's own sound driver. The repository holds no movie: they come from the user's converted disc.

[← Back to the index](README.md)

## Who plays movies

| Caller | File | What it plays |
| --- | --- | --- |
| Logo screen | `games/x1/src/ov02/logo.c` | The opening logos, a picture stream |
| Scene movie | `games/x1/src/main/game_movie.c` (`x1_GameMovieMain`) | A picture stream over a field scene, faded in and out, started by the `Movie` natives of `movie.c` from `data\movie\full\mvNNNN.ipu` |
| Cut-scene | `game_movie.c` (`x1_GameMpeg2Play`) | A program stream from `data\movie\mpeg2\NAME.pss`, started by `Runtime.mpeg2` or the `mpeg2` command of a scene resource script |
| Monitor screen | `games/x1/src/main/unit6003.c` | A small movie as the texture of a quad in the map (see [field and maps](field.md)) |
| Battle movie | `games/x1/src/ov01/m_mv.c`, `m_mv2.c` | Picture streams inside a battle, drawn in a rectangle (see [battle](battle.md)) |

The picture stream player is `x1_xglMovieOpen`, `x1_xglMoviePlay` and `x1_xglMovieClose`. The program stream player is `x1_xglMpeg2Open`, `x1_xglMpeg2Play` and `x1_xglMpeg2Close`. Each keeps one work record per movie (`XglMovieWork`, `XglMovieInfo`).

## How a movie plays

A movie plays one picture per call. The players do not use the frame rate a file states: the caller paces the movie with its own frame loop, one `Play` per logic frame, as the game always did. A picture stream that does not state its picture count plays until its file ends. A replacement movie is the exception: its pictures come by their time ([replacement movies](#replacement-movies)).

The full-screen player `x1_GameMpeg2Play` stops the field's voice stream and plays the movie in its own loop, handling the pad:

- START opens a pause screen. There TRIANGLE ends the movie and START resumes it.
- During a scripted event, a skip also sends the skip signal to the script and cancels the fade in, so the event continues from the right point.
- SELECT, L1 and R1 held with START set a flag in the game state, and while that flag is set no full-screen movie plays. It is a developers' shortcut.
- If the movie cannot be decoded, a seek error screen offers to try again.

Captions are read from a file next to the movie (the same name with `.cap`) through the file layer, converted into timed entries and printed when their picture comes. Neither retail disc ships `.cap` files, so retail movies play without captions unless a mod supplies them (see [cutscene captions](#cutscene-captions) and [text](text.md)).

## The movie module

`games/x1/port/x1_movie.c` (header `include/x1_movie.h`) holds what the module adds to a player's work record: the open decoder, the image of the renderer with the current picture, and for a program stream the reader of its sound. These live in a table of 72 slots keyed by the address of the work record, so the game's records carry no host objects and keep their layout. The game plays one movie at a time per player, and the monitor units of a map add one each.

| Group of calls | What they do |
| --- | --- |
| `x1_movie_open`, `x1_movie_open_memory` | Open a file through the file layer, or a picture stream already in memory. A file that the program stream probe (`zv_pss_probe`) accepts gets the program stream reader, any other the picture decoder. Paths follow the game's rules: `/` counts as `\` and a leading `\` is dropped |
| `x1_movie_next`, `x1_movie_rewind`, `x1_movie_close` | Decode the next picture into the image, start over, close |
| `x1_movie_image`, `x1_movie_draw` | The image of the current picture for a caller that uses it as a texture, or a sprite drawn from it |
| `x1_movie_sound_info`, `x1_movie_sound_read`, `x1_movie_sound_queued` | The sound of a program stream, read in file order |
| `x1_movie_clock_follow_sound` | Makes the frame clock follow the mixed sound while the movie plays |
| `x1_movie_release_memory` | Closes movies whose record or bytes lie in a block of memory about to be freed. The resource system calls it (`x1_resource.c`) |

Pictures come from the decoder as RGBA. `x1_movie_next` applies the transparency rule of the console's decoder when the caller asks for it: a pixel whose red, green and blue are all below a first threshold becomes transparent black, one whose components are all below a second threshold gets alpha 0x40, and every other pixel keeps alpha 0x80 (the console's scale, where 0x80 is opaque). A scene movie can set a darkness threshold, so that the dark parts of the movie leave the scene visible behind it. A full screen movie marks its sprite `whole`: on a wider picture its sides are black, whatever its alpha test and its half-pixel offset are.

The decoders themselves are the base's video services, which need a build with the movie decoding library (see [movies in the base](../base/video.md)). Without it no movie opens and the players report that the file is not one the build decodes.

## What changed between the console and the PC

### Files instead of a stream ring

On the console both kinds were read from the disc through a stream ring, decoded by the console's picture decoder and written into a frame buffer of video memory. A read error or a stream that ran dry made the program stream player return an error and showed the seek error screen. Here the file comes through the file system of the base and is decoded by the video services, which manage their own memory. The functions keep their return values and the members of the work records that callers set and read. `x1_xglMpeg2InfoInit2` still returns the end of the region the console would have carved from the game's memory, but does not touch it. The seek error screen remains for a picture that cannot be decoded.

### A sprite instead of the frame buffer

The code that showed a movie drew a sprite textured with the frame buffer the picture had been decoded into. The module draws the same sprite from the image with `x1_movie_draw`, through the 2D interface of the renderer (see [rendering](rendering.md)). The fields of `X1MovieSprite` are those of the console's drawing packets, and each caller fills them as before:

| Caller | Sprite |
| --- | --- |
| Logo screen | 512 x 448, no blending, no tests, nearest texels |
| Scene movie | 512 x 448 at depth 0xF00000, fixed blend with the scene movie's alpha, alpha test "greater than 0", depth test "greater", linear filter |
| Battle movie | Corners from the frame rectangle, texels from the movie's size |
| Program stream | 512 x 448 at depth 0xF00000, no blending, alpha test "greater than 0", depth test "greater", linear filter |

A picture smaller than the region the sprite showed covers its share of the sprite. The rest, which showed older contents of the frame buffer on the console, is not drawn. The edges are clamped where the console wrapped at the edge of the 512-pixel buffer. No depth is written. The scene movie and the program stream were queued in the model library's direct list on the console and drawn in the render step. Here the sprite goes into the frame being built at once, from the calling thread. A caller that bound the frame buffer as a texture (the monitor unit) binds the record's image instead, through `x1_movie_image`.

### The sound of a program stream

Every cutscene of the game has stereo sound in the sound driver's own compressed format, with an interleave of 1,024 bytes (`X1_MOVIE_SOUND_INTERLEAVE`). The movie module accepts exactly that, and logs and skips any other sound. `xgl_1.c` opens the driver's stereo stream with four pieces of 4 KiB, starts the voices with the first picture at the pitch `(rate << 12) / 48000`, and hands over at most one piece per picture when the driver reports a free slot. A piece goes over only while more than one piece of sound is waiting, as on the console, so the last piece of each movie's sound (4 KiB or less, up to about 75 ms) is never heard. The defect register lists this as a behaviour kept on purpose (see [options and defects](options-and-defects.md)).

### The frame clock follows the sound

On the console the display and the sound chip were driven by the same machine and kept their ratio of 1,601.6 samples per frame (48,000 samples per second over 29.97 frames) for the length of any movie. A PC's display, timer and sound device are three separate clocks that nothing keeps in step. Over the length of a cutscene the small differences between them add up.

While a program stream with sound plays, `x1_movie_clock_follow_sound` switches the base's frame clock to the audio mode (`ZRT_CLOCK_AUDIO`) with a time source that counts the voice bank's mixed frames (`za_bank_frames_rendered`). A logic frame then lasts until the bank has mixed that many output samples, so picture and sound cannot drift. Between two blocks of the sound device the time is carried on with the host's timer, which keeps the frames evenly spaced and keeps them coming when nothing pulls the bank. The value never runs backward. The clock is given back when the movie closes.

The audio mode is also why the player's speed-up (fast forward and battle speed, see [threads, clock and float mode](../base/runtime.md#game-speed)) does not change a cutscene with sound: the clock follows the sound's own pace, and the fast-forward mark is hidden meanwhile. The small silent movies that play on monitors inside scenes have no sound to follow and speed up with the scene.

In the deterministic clock mode of a step run (`ZRT_CLOCK_STEP`) nothing changes, because the program then mixes the bank by the logic frame, which gives the same ratio. See [threads, clock and float mode](../base/runtime.md) and [sound](sound.md).

### Replacement movies

A mod replaces a movie with its editable form, `movies/<path>/movie.mkv` in a mod folder (the key `<path>.edit\movie.mkv`), in Matroska or WebM ([movies in the base](../base/video.md#replacement-movies)). The module opens the form in the movie's place (`zv_open_movie_file`) when a mod holds one, for every player: the cutscenes, the logos, the scene and battle movies, and the monitors' movies, whose bytes the resource system read into memory and which the module finds by the path the file layer noted for those bytes (`zgs_loaded_path`). Without a form in any mod (`zfs_has_extension` finds no `.mkv` above the game's packs) nothing is looked up. A file of another kind at the movie's own path, which the program stream probe refuses and which lacks the picture stream signature, is a replacement as well.

A replacement plays as the movie it replaces, with these differences:

- **Pictures by their time.** Each call of `x1_movie_next` is a logic frame, 1001 / 30000 seconds, and gives the picture due at the call's time (`zv_picture_at`), so a movie of any rate plays at its own pace and ends when its last picture's time is over. The index a call reports is the logic frame, so the captions of a cutscene keep their times. The cutscene player (`x1_GameMpeg2Play`) also shows the pictures between two logic frames when `video.frame_rate` is above the logic rate: on a frame without the start of a logic frame it asks for the picture due that share of a logic frame later (`x1_movie_show`, `x1_xglMpeg2Show`), so a movie at 60 pictures a second shows 60 a second. The other players change the picture once a logic frame. The pictures are not copied into the game's memory, which has the size of the game's movie.
- **The whole picture at its own size.** The image holds the picture at its own size, and the renderer samples it at the output's size. A sprite over the whole original picture (within a pixel, as the original's sprites lie half a pixel off) shows the movie as large as it fits by its display aspect, in the middle: a full-screen movie over the whole of a wider picture, with black around it. Any other sprite, a battle movie's frame, shows the whole picture over its corners. The monitor unit draws the image as the texture of its quad and takes the picture's place in that texture from the size the movie's header states, so a form of any size shows whole over the quad's corners, where the picture lay; a form of another shape is stretched to them. The exports of the game's movies state the 4:3 shape their pictures fill, so they lie exactly where the movies lay.
- **Sound.** When the cutscene player asks for the sound (`x1_movie_sound_info`), the module opens the form's sound track (`zv_sound_open`), and the movie counts as the program stream movie that is open. The track, 48 kHz stereo, is encoded into the sound driver's blocks (`za_adpcm_encode_block`, [audio](../base/audio.md#adpcm-blocks)) in the layout of the game's movies, 1024 bytes of the left channel and then 1024 of the right, and `x1_movie_sound_read` hands those bytes out. The player feeds them to the stream voices exactly as it feeds a program stream's, so the sound plays at the movie volume, pauses with the pause screen, ends as the game's movies end (the last piece of 4 KiB or less is not heard either), and the frame clock follows it. A replacement without a sound track plays silent and the clock does not follow it. A picture stream's players never ask for sound.

The export of the game's movies (`games/x1/convert/x1_movie_form.cpp`, through `ZGameModding.export_forms`) writes a cutscene as Matroska with its MPEG-2 video stream copied and its sound decoded from the driver's blocks (`za_adpcm_decode_block`) into FLAC, and a picture stream with its pictures decoded and written again without loss in FFV1 at 30000 / 1001 pictures a second, the rate the players show them. Both state a 4:3 picture. `zmod extract` writes it as `<path>.edit/movie.mkv` ([modding: movies](../modding/movies.md)); played back unedited, a cutscene's export gives the same picture as the movie at the frames compared, the same end and a sound that `zaudcmp` passes against the game's ([movies in the base](../base/video.md#how-it-is-checked)).

### Cutscene captions

Although neither retail disc ships `.cap` files, `x1_GameMpeg2Play` probes `data\movie\mpeg2\<name>.cap` beside each `data\movie\mpeg2\<name>.pss` through the file layer. A mod can supply cutscene subtitles by placing the file at `files/data/movie/mpeg2/<name>.cap` (in a mod folder or packed `.zpk`).

`zmod check` and `zmod diff` accept `files/data/movie/mpeg2/<name>.cap` as a whole file whenever `data\movie\mpeg2\<name>.pss` exists in the game's packs, and `zmod check` validates the caption script:

- Lines starting with `;` and blank lines are skipped.
- Every other line must start with a timestamp (`MM:SS:FF`, `MM:SS`, or a frame count) followed by whitespace and the caption text (or nothing to clear the caption). Timestamps must be non-decreasing and strictly below 65,535 frames (the 16-bit end sentinel).
- `\n` splits a caption across multiple lines; each line is centered horizontally and should measure under 510 pixels in the game's font. Embedded NUL bytes are rejected.
- Captions use Episode I's native font encoding (`#00`–`#3f` / `#86` glyph escapes for accented Latin letters and em-dash, and two-byte EUC-JP for JIS X 0208 rows `0xa1`–`0xcf`, see [translations](translations.md#tags-of-episode-i)). If a `.cap` file is saved in raw UTF-8 (or with a UTF-8 BOM), `zmod check` automatically converts the supported characters to `#xx` / EUC-JP (updating the file in a mod folder and printing a warning note) and rejects characters absent from the font.
- North American `.pss` cutscenes have English subtitles burnt into the video (`y = 345..396`). Adding `caption_background = true` (default 85% opacity) or an integer percentage `caption_background = 1..100` to `mod.toml` draws a centered dark band with soft gradients on all four sides over that region whenever a `.cap` caption is active and vertically centers the caption inside it, covering the burnt-in English lines cleanly without re-encoding the movies.

### Reports

Every open, failed open and close is noted for the run report's movie notes (`x1_run_report_movie` in `games/x1/port/x1_scene_report.c`). The condition `end=1` counts a full-screen movie as activity, so a long cutscene does not end a run as a stall. See [automated runs of Episode I](automated-runs.md).

## Arguments that reach movies

The game argument `sound=movie,NAME` plays the sound of one movie of `data\movie\mpeg2` in place of the logos and the title, for a step run with `--audio-out` (see [sound](sound.md)). The program option `--step` and the setting `video.field_rate` change how the frame clock and the sound move.

## Where the code is

| Folder or file | What it holds |
| --- | --- |
| `games/x1/src/main/xgl_1.c` | The two players and the feeding of movie sound |
| `games/x1/src/main/game_movie.c`, `movie.c` | Scene movies, the full-screen player with pause, skip and captions, the `Movie` natives |
| `games/x1/src/ov02/logo.c`, `games/x1/src/ov01/m_mv.c` | The logo screen and the battle movies |
| `games/x1/port/x1_movie.c` | The movie module |

## How it is checked

Tests play the user's converted movies on the game's threads and frame control and compare the pictures that reach the game target with pictures decoded directly. A cutscene test plays one movie to its end and checks the sound bytes handed to the driver and how far the sound lies from its picture at the start and the end, then pauses and skips a second movie through the input module. With the user's converted packs, the export of every movie is checked against the movie, and the export of a cutscene and a movie of 1920 x 1080 pictures at 60 a second are played in its place in step runs ([movies in the base](../base/video.md#how-it-is-checked)). See [automated checks](../guide/checks.md).
