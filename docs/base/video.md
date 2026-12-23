# Movies

The games show movies: full-screen story scenes, logos at start-up, and small moving pictures placed inside the world, such as screens on a wall. The video module, `zv`, decodes those movies into pictures that the renderer can draw. It also decodes replacement movies, files that a mod puts in place of a game's movie in modern formats, with their sound, and it writes a game's movie as such a file, the movie's editable form.

The module draws nothing and plays no sound. A game asks for the picture it wants, by its count or by the time, uploads it as an image and draws it, and it decides how a movie's sound reaches the speakers. The header is `base/include/zohar/zv.h`. The implementation is in `base/services/video/`: `zv.cpp` (the general decoder and the choice between a movie and its form), `zv_sound.cpp` (the sound of the general decoder), `zv_export.cpp` (the writing of a movie's form), `zv_source.h` (the reading of a file or of memory, shared by the three), `zv_pss.cpp` (the decoder of the games' program stream movies) and `zv_pss_reader.cpp` with its internal header `zv_pss_reader.h` (the reader of program stream packs). How the games play, pace and mix their movies is described in the movie pages of [Episode I](../x1/movies.md) and [Episode II](../x2/movies.md).

[← Back to the index](README.md)

## The movie decoding library

Video decoding is done by FFmpeg, an open-source library of codecs and container readers. The project builds it as shared libraries, never linked statically into the program, because it is licensed under the LGPL: a user may replace the shared libraries with their own build. The build enables nothing under the GPL, nothing non-free and no network component, and only the small set of components the project needs: the readers and decoders of the games' movies, AV1, VP9, FFV1, Opus, Vorbis, FLAC and PCM decoders for replacement movies, the converter of sound rates and channels (libswresample), and for the editable form the Matroska writer and the FFV1 and FLAC encoders. AAC is left out: its patents make it no royalty-free format, which the set of the build is limited to. `tools/build/build_ffmpeg.sh` builds it, with the AV1 decoder dav1d inside it, into a folder whose name holds the name of the component set (`FFMPEG_COMPONENTS`), so that a build with another set never stands in for it. `cmake/FFmpeg.cmake` finds that folder in the dependency cache and defines `ZOHAR_HAVE_FFMPEG`.

The library is optional. When it is absent, every decoding function of the module is a stub: `zv_available` returns false, the openers return null (closing the file they were given) and the picture calls report the end of the movie. The program then runs without movies. `zv_pss_probe`, which only looks at the first bytes of a file, works in both builds.

On Linux and macOS the program finds the libraries through a run path recorded at build time. On Windows they are copied beside every program of the build and beside the program in a release archive.

## Formats

| Format | What it is | Read by |
| --- | --- | --- |
| PSS | The games' full-screen movies: an MPEG-2 program stream in packs of 16 KiB, with one MPEG-2 video stream and one ADPCM sound stream in a private stream | `zv_pss_open`, with the module's own pack reader and the library's MPEG-2 video decoder |
| IPU | The console's picture stream: a sequence of intra-coded MPEG-2 pictures without sound, starting with the text `ipum`. Episode I uses it for short movies such as a logo | `zv_open`, with the library's IPU reader and decoder |
| Matroska or WebM with AV1, VP9, FFV1, MPEG-1 or MPEG-2 video and Opus, Vorbis, FLAC or PCM sound | Replacement movies and the games' movies' editable form | `zv_open`, `zv_sound_open` |
| MPEG-1 or MPEG-2 video, alone or in a program stream | Replacement movies | `zv_open` |

A replacement movie may have any size and any rate of pictures: the module gives its pictures at their own size, and a game takes them by their time.

## Pictures

Both decoders give pictures as a `ZvPicture`: width, height, RGBA bytes, the index of the picture (0 for the first) and, from `zv_picture_at`, the time it starts. The bytes are valid until the next call on the movie.

The RGBA pictures are ready to become runtime images of the renderer (see [Rendering](render.md)). Their alpha byte is 128, not 255. The console's blending counts alpha from 0 to 128, with 128 meaning fully opaque, and the renderer keeps that scale so that game code can blend movie pictures exactly as it blended them on the console.

Video arrives as planar YUV, brightness and two colour planes, at full, half or quarter colour resolution (4:4:4, 4:2:2 or 4:2:0). The module converts it to RGB with the matrix of standard-definition video (BT.601) and the studio range of values, or the full range when the picture says it uses it; replacement movies of 720 lines or more use the HD matrix (BT.709) unless the file names a standard-definition matrix (BT.601 or FCC). Any other picture format ends the movie with `Z_ERROR_UNSUPPORTED`.

## The general decoder

The general decoder reads every movie except the games' program streams.

| Function | What it does |
| --- | --- |
| `zv_available` | True when the program was built with the movie decoding library |
| `zv_open(file, params)` | Opens a movie from a file of the virtual file system (see [Packs and the file system](files.md)). It takes the file: `zv_close` closes it |
| `zv_open_memory(data, size, params)` | The same for bytes in memory. The bytes are not copied and must stay valid and unchanged until `zv_close` |
| `zv_info` | Width, height, the frame rate as a fraction and the picture count the container states, or -1 when it does not say |
| `zv_next_picture` | 1 with a picture, -1 at the end, a `ZError` below -1 on damage |
| `zv_picture_at` | The picture due at a time, see [Pictures by their time](#pictures-by-their-time) |
| `zv_display_aspect` | The shape of the pictures on a screen: the width over the height times the shape of a pixel the file states, square when it states none |
| `zv_close` | Frees the movie and its file |

`ZvOpenParams` holds the kind of movie (`ZV_KIND_AUTO`, `ZV_KIND_PSS`, `ZV_KIND_IPU`) and whether to loop. With `ZV_KIND_AUTO` the first four bytes decide: `ipum` selects the IPU reader, a pack start code (`00 00 01 BA`) the MPEG program stream reader, and anything else is left to the library's own probing. That probing is how a replacement movie in Matroska or WebM opens through the same call. The decoder reads through callbacks on the file or the memory, takes the best video stream, ignores the others, and seeks back to the start at the end of a looping movie. A movie that the probing recognised decodes on the processor's threads, since it may be large, and its pictures of 720 lines or more are converted with the matrix of HD video (BT.709) unless the file names a standard-definition one (BT.601 or FCC). Pictures of 10 bits per sample are taken too.

### Pictures by their time

`zv_picture_at(movie, time, picture)` gives the picture due at a time in microseconds since the first picture: the last one whose time stamp has come. A stamp counts within one unit of the file's stamps (a millisecond in Matroska), so that a picture is due at the time it was made for; a stream without stamps is timed by its stated rate. It returns 1 with a new picture, 0 while the picture given before is still the one to show, and -1 once the time has passed the end of the last picture, its start and its length. The first call gives the first picture whatever the time. Pictures passed over are decoded but not converted to RGBA, so a game that asks less often than the movie's rate pays only for the pictures it shows. The picture's `time` field gives when it starts. A looping movie is not read this way.

A game asks with its own clock: the logic frames since the movie started times the length of one. Picture and sound then stay together, because the game's clock follows the sound while the movie plays.

## The program stream decoder

The games' full-screen movies need more than pictures. Their sound has to reach the game's own sound driver in its original form, and the library's program stream reader does not deliver the private stream that carries it. The module therefore reads these files itself and uses the library only to decode the video.

| Function | What it does |
| --- | --- |
| `zv_pss_probe(file)` | True when the file starts with a pack start code. It leaves the file open |
| `zv_pss_open(file, params)` | Starts the decoding thread and returns once the first picture is decoded, or null when the file is not a movie of this kind. It takes the file, and closes it on failure too. Of the parameters only `loop` is used |
| `zv_pss_info` | Size and frame rate. The picture count is always -1, since a program stream does not state it |
| `zv_pss_next_picture` | The next picture in display order, waiting for the decoding thread when it is not ready |
| `zv_pss_audio_info` | The sound header of the audio stream (`ZvPssAudioInfo`), or `Z_ERROR_NOT_FOUND` when the movie has none |
| `zv_pss_next_audio_block` | The next audio packet's part of the sound body, with its position in the body and its time stamp |
| `zv_pss_read_audio` | Copies up to a given number of sound body bytes in file order |
| `zv_pss_audio_total` | The number of sound body bytes the file really holds |
| `zv_pss_close` | Stops the thread and frees the movie and its file |

A game opens a movie file by first asking `zv_pss_probe`. A program stream goes to `zv_pss_open`, anything else to `zv_open`. Because the probe leaves the file open and either opener takes it, the game does not need to know in advance which kind of file a path holds. So a replacement movie in another container can take the place of a program stream movie at the same path.

### The pack reader

A program stream is a sequence of packs. Each pack starts with a pack header and holds whole PES packets, the units of the MPEG-2 systems standard that carry pieces of one stream with optional time stamps. In the games' movies every pack is 16384 bytes (`ZV_PSS_PACK_SIZE`), and the file ends with the program end code.

`zv_pss::PackReader` walks those packs and returns the next packet of a wanted kind (video streams `0xE0` to `0xEF`, or private stream 1, `0xBD`) with its payload, its presentation and decoding time stamps in 90 kHz ticks and its offset in the file. It is written from the MPEG-2 systems standard. Several readers may share one file, each keeping its own place, which is how pictures and sound are read independently.

`zv_pss::AudioReader` takes the private stream packets whose first four payload bytes are the tag of ADPCM channel 0 (`FF A1 00 00`). The first such packet carries a sound header, which `zv_pss_audio_info` returns:

| Field | Meaning |
| --- | --- |
| `format` | `ZV_PSS_AUDIO_FORMAT_ADPCM` (`0x10`) in the games' movies |
| `sample_rate`, `channels` | As stated by the stream |
| `interleave` | Bytes of one channel before the next channel's bytes |
| `loop_start`, `loop_end` | -1 for none |
| `body_size` | The size the stream announces. A file may hold less, which `zv_pss_audio_total` reports by walking every pack once |

### The decoding thread

Decoding MPEG-2 video takes long enough that a game frame should not wait for it. `zv_pss_open` starts a worker thread that reads the first video stream of the file, cuts it into pictures with the library's MPEG-2 parser and decodes them. The worker stays one picture ahead of the caller: a decoded picture waits in a queue, and the worker holds at most one more. `zv_pss_next_picture` takes the queued picture, waiting only when the worker has fallen behind.

At the end of the stream the worker flushes the parser and the decoder so that the last pictures come out. A picture the decoder rejects is skipped, and the pictures after it still decode. A picture of another size than the first ends the movie with `Z_ERROR_UNSUPPORTED`, because the caller was told one size and has an image of that size.

## Sound

The module decodes no movie sound. It moves sound to whoever can play it, in the form that player expects.

For a program stream movie, the sound is ADPCM in the same 16-byte block layout that the sample data of the audio module uses. `zv_pss_read_audio` and `zv_pss_next_audio_block` hand those bytes out as they are in the file, and the game passes them to its own sound driver. The driver writes them into the voice bank's sound memory and plays them on its stream voices, as it did on the console. Pictures and sound are read independently, so a game may read the sound as far ahead of the pictures as its driver needs. The sound calls run on the caller's thread with their own reader. A looping movie starts both over at their ends, each on its own, and the sound positions start again at 0. A movie without sound ends its sound instead of looping it.

```mermaid
flowchart LR
    F[Movie file in a pack] --> P[zv_pss pack reader]
    P -->|video packets| W[Decoding thread] -->|RGBA pictures| G[Game] --> R[Renderer]
    P -->|ADPCM bytes| G
    G -->|driver calls| B[Voice bank sound memory and stream voices] --> D[Audio device]
```

The voice bank and its stream voices are described in [Audio](audio.md). Because the sound plays on the bank, a game can also let its frame clock follow the bank's mixed frames while the movie runs, so that pictures keep pace with the sound. Episode I does this.

The sound of a movie that the general decoder reads is decoded, see [The sound of the general decoder](#the-sound-of-the-general-decoder). An IPU movie has none.

## The sound of the general decoder

`zv_sound_open(file)` opens the sound track of a movie that `zv_open` reads, its best sound stream, on a handle and a reader of its own, so the sound may run ahead of the pictures. `zv_sound_read(sound, stereo, frames)` gives the track decoded and converted to 48 kHz stereo with 16-bit samples (`ZV_SOUND_RATE`), the voice bank's rate: any rate and any number of channels of the file is converted by libswresample, and 48 kHz stereo passes as it is. A track that starts after the pictures starts with silence for the difference, one that starts before them loses what lies before the first picture. The call returns fewer frames than asked only at the end, then 0. `zv_sound_open_memory` reads bytes in memory; `zv_sound_close` frees the handle and its file. Null from the opener means the file has no sound stream this build decodes.

The games play these frames where they play their own movies' sound: Episode I encodes them into the sound driver's blocks for its stream voices, Episode II feeds them to the stream player that its movie player takes ([Episode I](../x1/movies.md#replacement-movies), [Episode II](../x2/movies.md#replacement-movies)).

## The sound of Sofdec movies

The full-screen movies of Episode II are MPEG-1 system streams in packs of 2 KiB (Sofdec files, `.sfd`). `zv_open` reads their pictures. Their sound is not decoded by the video library. A movie carries it twice: stream `0xC0` is an ADX file in stereo at 48 kHz and stream `0xC1` is Dolby Digital. `zv_sfd_audio_open` takes a second handle of the file and walks its packets for one stream. `zv_sfd_audio_read` hands out the stream's bytes in file order, which for `0xC0` is the ADX file the game's sound system decodes (the movie player of Episode II feeds it to the stream player of its sound system). The reader keeps its own place in the file, so the sound may run ahead of the pictures. It reads packets with MPEG-1 headers (buffer size field, time stamps, stuffing) and, for files that carry them, MPEG-2 style headers, and takes a packet that the file cuts short as far as it goes. A file that is not an MPEG-1 system stream, or has no such stream, gives null.

## Replacement movies

A mod replaces a movie of a game with its editable form, the key `<path>.edit\movie.mkv` (`ZV_MOVIE_FORM`), at the place `movies/<path>/movie.mkv` of a mod folder ([the layout of a mod](mods.md#the-layout-of-a-mod)): `movies/data/movie/mpeg2/1004_1.pss/movie.mkv` in a mod's folder replaces Episode I's `data\movie\mpeg2\1004_1.pss`. The file is Matroska or WebM with any video and sound of the [formats](#formats), at any size and rate. The game plays it itself; nothing is converted back to the game's format, and the generated layer of the mods holds nothing for it.

`zv_movie_form(fs, path, out, size)` says whether the movie at `path` plays its form and writes the form's path: it does when a mount at least as high as the one that holds `path` has the form (`zfs_mount_priority`, [Packs and the file system](files.md)). So a mod's form wins over the game's file, and over a whole file at the movie's own path in the same mod: when a mod holds both, the form plays. A whole file at the path in a mod above the form's wins over the form. `zv_open_movie_file(fs, path, &form)` opens what plays. Two mods that hold the form of one movie are a conflict of the mods' files, reported as any other ([Mods](mods.md#conflicts)).

A whole file of another kind at the movie's path is also played as a replacement: `zv_pss_probe` says it is no program stream, the game opens it with `zv_open`, and the library's probing recognises its container.

A game plays a replacement in the movie's place, as its own movie plays, with these differences:

- Its pictures come by their time (`zv_picture_at`), with the game's clock, so a movie of any rate plays at its own pace, and it ends when its last picture's time is over.
- Its picture is drawn whole at its own size: the texture holds every pixel of the picture, and the renderer samples it at the size of the output, whatever the internal resolution. In the place of a full-screen movie it is as large as it fits the picture by its display aspect (`zv_display_aspect`, fitted by `zv_fit_picture`), in the middle, with black around it, over a wider picture too; in any other place it covers the place the movie covered.
- Its sound is decoded (`zv_sound_open`) and played where the movie's sound plays.

How each game does this is described in the movie pages of [Episode I](../x1/movies.md#replacement-movies) and [Episode II](../x2/movies.md#replacement-movies).

## The editable form

`zv_export_matroska(job)` writes a movie as Matroska, the form a mod's `movie.mkv` has. The games' modding hooks call it for every movie of their packs (`ZGameModding.export_forms`), which is how `zmod extract` writes `movies/<path>/movie.mkv` for each movie ([Modding: movies](../modding/movies.md)). A job (`ZvExportJob`) gives:

| Field | Meaning |
| --- | --- |
| `movie`, `size`, `kind` | The movie's bytes, read as `zv_open` reads them |
| `video` | `ZV_EXPORT_COPY`: the video stream's packets as they are, without decoding. `ZV_EXPORT_LOSSLESS`: the pictures decoded and written again in FFV1, a lossless codec, for a stream that Matroska cannot carry (IPU) |
| `rate_num`, `rate_den` | For `ZV_EXPORT_LOSSLESS`, the rate the pictures are shown at |
| `width`, `height`, `picture` | Pictures from the caller in place of a movie, in 4:2:0 YUV, written in FFV1 |
| `aspect_num`, `aspect_den` | The display aspect the file states for the pictures |
| `sound` | 16-bit samples, interleaved, with their rate and channels, written as FLAC, which is lossless |
| `check` | Read the written file back and fail unless it holds what went in |
| `out`, `user` | Receives the file, in one call |

A copied MPEG-1 or MPEG-2 stream gets the time stamp of each picture from its display place, read from the temporal reference of its picture header within its group of pictures, at the stated rate: the games show the pictures one after the other at that rate, whatever the stamps of their files say, and the program streams of Episode I stamp only some pictures. Each picture is decoded one picture before the latest it may be shown at. The packets themselves are unchanged. Sound starts with the first picture, as the games start it. The file is the same for the same job: the writer's random identifier and version strings are left out.

With `check` set, the writer reads its file back before handing it out: the copied packets must equal the movie's byte for byte, the pictures written without loss must decode to the planes the movie's decoder gives, and the sound must decode to the samples that went in, sample for sample. `zv_check_movie(data, size, error)` tells whether a file is a movie the program plays: its first picture decodes and its sound, when it has one, decodes; the games' import hooks use it, so `zmod check` reports a `movie.mkv` that does not play.

## Things to know before changing it

- Calls on one movie are for one thread. The program stream decoder's own thread touches only the shared queue, under the movie's mutex.
- The openers take ownership of the file, including on failure. A caller must not close a file it has handed to an opener.
- A damaged stream gives `Z_ERROR_CORRUPT` from the next picture or sound call, and a read error of the file is passed on.
- Enabling another format in the library means changing `tools/build/build_ffmpeg.sh`. Every added component must stay outside the GPL and outside non-free code, and its license must be listed with the third-party dependencies.
- The module registers no settings.

## How it is checked

The tests need a build with the decoding library and the user's converted game data, and are skipped without them, because no movie can be part of the repository. `test_zv_pss` checks program stream movies against an independent reading of the file in the test: picture counts, the sound header, sound read in odd pieces, looping, and closing in the middle of decoding without hanging. `test_zv_movie_sound` writes a movie of 180 pictures at 60 a second with 3 seconds of stereo sound through the export, with its check, and reads it back: asked at Episode I's 30000 / 1001 calls a second each call shows the picture of its time and the movie ends at the first call after its 3 seconds (the 91st), asked at 120 a second every second call keeps the picture, the sound comes back sample for sample, and a mono sound at 44.1 kHz comes as 48 kHz stereo of the same length. It also checks the ADPCM block encoder against the voices' decoder on a tone (57 dB of signal over the difference), the fit by the display aspect, and which file plays for a movie with its form, a whole file of a higher mod, and both in one mod. With the user's converted packs, `test_movie_forms` exports a cutscene and a picture stream of Episode I and a story movie and an event movie of Episode II through the games' hooks, checks that the same movie gives the same file and that the import refuses a cut file, and writes mods of the exports and of a movie of 1920 x 1080 pictures at 60 a second; with `--all` it exports and checks every movie of both games (241 of Episode I, 139 of Episode II, about two minutes). `movie_forms_play` (`tests/check_movie_forms.cmake`) plays those mods in step runs of both games through the sound probe (`sound=movie,NAME`): the export gives the picture of the game's movie at a frame in the middle, the same end (140 frames of Episode I, 362 of Episode II) and a sound that `zaudcmp` passes against the game's; the movie at 60 pictures a second ends after its 3 seconds (91 logic frames of Episode I, 182 frames of Episode II).

A further test (`test_zv_sfd`) builds an MPEG-1 system stream in memory, reads the wanted audio stream with reads of every size and compares it with what went in. With the user's converted disc 1 of Episode II it also checks the length of a real movie's ADX stream against its header, and is not skipped without the data.
