# Sound

Episode II plays music, sound effects, voices and streams through two libraries that ran beside the game on the console: a sound driver, which played sample banks with MIDI messages and MIDI files on the console's sound chip, and a stream player, which decoded ADX files from the disc. The module replaces both. The game code calls the same functions as before, and the module answers them on the base's voice bank, which mixes in software.

The replacement is written for the base's audio module ([audio](../base/audio.md)). The base's voice model comes from the console, which the three games share, so the same bank serves every game.

[← Back to the index](README.md)

## The layers

| Layer | Files | What it does |
| --- | --- | --- |
| The game's sound calls | `src/main/sound_driver.c`, `se_bank_load.c`, `se_volume.c` | Slots, levels, mute, loading banks and songs by name, the volume curve |
| The sound system | `port/x2_sound.c`, `x2_sound_bank.c`, `x2_sound_seq.c`, `x2_sound_adx.c` | The driver and the stream player, declared in `include/x2_sound.h` |
| The voice bank | `base/`, `zohar/za.h` | 48 voices, 2 MiB of sound memory, the mix and the output device |

The game's calls start in `sound_driver.c`, which keeps the control block with two sound slots and sets the defaults (a master volume, a master level, a voice level and a slot level). It mutes units 1 to 3 or restores them to full level, and silences every unit with `x2_soundDriverReset`. A slot holds a stream player and starts an ADX file by its game path (`x2_soundSlotStartFile`), with its loop flag set.

## Sound data

| File | Folder | What it holds |
| --- | --- | --- |
| `.vsf` | `sound\vsf` | A sample bank: a 24-byte header (`VSFp`, a sample count, the total data size) and, for each sample, a 40-byte record directly followed by its ADPCM data |
| `.prj` | beside the bank | The project of a bank: three chunks, `PRJp` (key and program counts and the name), `KEYp` (the keys, 0x30 bytes each) and `PRGp` (the programs, 0x180 bytes each) |
| MIDI files | | The songs: Standard MIDI Files, format 0, with 480 ticks to a quarter note. Format 1 is read too, with its tracks merged by time |
| `.adx` | `sound\adx` | A stream, ADX with 18-byte frames |

A bank slot (24 of them, which are also the MIDI bank numbers) holds a `.vsf` and its `.prj`. `x2_seBankLoadFile` loads the pair of a name into a slot: it frees the slot, finds both files by path and gives the driver the `.vsf` with a bank address, 0 meaning that the driver chooses the first free place at a multiple of 256 bytes that no loaded bank uses, and then the `.prj`. The samples go to sound memory one after the other in file order. A sample's record holds its rate, root key, pitch and name, and a sample named `-- no sample --` is a placeholder that plays nothing.

## From a note to a sound

A unit is a set of 16 MIDI channels. The driver has five: unit 0 plays the music and units 1 to 4 the sound effects. The game sends MIDI messages to a unit, one at a time (`x2_snd_midi`) or queued (`x2_snd_midi_queue`, 512 messages) and flushed once per frame (`x2_snd_midi_flush`). A message is one word: the status byte with the channel in bits 8 to 15, the first data byte in bits 16 to 23 and the second in bits 24 to 30. The driver understands note off, note on (velocity 0 is a note off), control change, program change and pitch bend. The controllers are bank select (the bank slot), modulation, portamento (CC 5), data entry, channel volume, pan, expression, fine tune (CC 19), LFO frequency (CC 27), the reverb send, and the parameter numbers that select what data entry sets: the pitch bend range (RPN 0/0, clamped to 24), channel fine tune (RPN 0/1), and each effect unit's mode, volume, pan, delay and feedback.

A note becomes sound in five steps.

1. The channel's bank select names the bank slot.
2. The channel's program maps the note to a key. The value 0xFFFF in the map is a silent note.
3. Layer 1 of the key always plays. Layer 2 plays when its sample index is not 0. A layer over a placeholder sample plays nothing.
4. The layer's sample gives the place in sound memory and the pitch. The layer gives the envelope words, the volume, the pan and the tuning.
5. The flags of the ADPCM blocks decide whether the voice loops or ends by itself, and the bank follows them.

**Levels.** A voice's volume is the product of the layer volume, the velocity, the channel volume, the expression, the unit volume and the program volume, each out of 127 and each squared, times the full scale of a voice volume word (0x3FFF). The squares are the volume curve of the original sound driver module (its `Pow2Curve` table, 32767 × (n / 127)²). The pan of the layer and the pan of the channel add, with 64 as the centre of both. The pan shares the level between the sides on a quarter circle (the module's `PanCurve` table): all left at 0 and 1, all right at 127, and 0.7071 of the level on each side at the centre. In mono output both sides take the centre.

**Pitch.** A voice starts from the sample's pitch value. A key that follows the note moves it by the distance of the note from the sample's root key (`VSF +0x0A`), subtracting the sample's fine tune (`VSF +0x0B`). The layer's coarse tune adds semitones, and the layer's and channel's fine tune (`CC 19` / RPN `0/1`) add 1/64 of a semitone each. Portamento (`CC 5`) glides from the channel's previous note, pitch bend adds up to its range in semitones (2 at the start, clamped to 24), and modulation (`CC 1`) adds a vibrato of up to ±2 semitones using the program's LFO waveform (`PRGp +0x18`: sawtooth, triangle or parabolic/sine, with bit 7 resetting phase on note on) at the channel's LFO frequency (`CC 27`, default 63 ≈ 5.05 Hz, 0 freezes the LFO).

**Voices.** The bank has 48 voices split into two 24-voice pools: Core 0 (voices 0..23) for layers with `(mode & 1) == 0` and Core 1 (voices 24..47) for layers with `(mode & 1) == 1`. A channel's priority is 0 (highest) to 127 (lowest), starting at 0. When every voice in the target core sounds, a new note always steals the lowest-priority voice (largest priority, released before held, oldest among ties) in that core. A layer with a nonzero exclusive group (`KEYp +0x0B`) releases all active voices of the same group on that channel on note on; when the group is 0, repeated strikes of the same note play polyphonically and each note off releases the oldest matching note instance. On the sound effect units (units 1 to 4), a new strike of a looping effect releases any active instance of the same note so repeated starts do not stack, and a one-shot key over a looping ADPCM sample releases both on note off and when the sample finishes one pass (`ENDX`).

**Reverb.** Effect unit 0 drives Core 0's reverb and effect unit 1 drives Core 1's reverb, each with a room type from 0 (off) to 9, a unified volume register (0..127, written by both `x2_snd_set_effect_volume` and MIDI NRPN `3/0` or `3/16`), pan, delay and feedback. Reverb depths follow the driver's squared volume curve and quarter-circle pan law (centred in mono).

## Songs

A song is a MIDI file loaded into one of 8 sequence slots and played by one of 16 players on a unit. Time runs in output frames: every tick of the driver adds its frames, and a MIDI tick at a tempo of T microseconds per quarter note and a division of D takes T × 48000 / (D × 10^6) frames, counted in integers so that no rounding builds up. A looping song marks its loop with control change 99: the value 0 where the loop starts and 1 where it ends, next to the texts `loop start` and `loop end`. Both values also reach the channel as NRPN MSB (0 and 1), disarming any preceding FX NRPN before later Data Entry messages. A repeating player keeps the place of every track at the start mark and goes back there at the end mark, releasing held non-one-shot notes with their normal release envelope so sustaining voices do not stick across the loop while one-shot voices ring out naturally. A song without marks plays once. Stopping or pausing a player releases all of its active voices (including one-shots) with a fast exponential release rate (`0x26` in ADSR2).

## ADX streams

An ADX file has a big-endian header (the signature 0x8000, the offset of the copyright mark, encoding 3, 18-byte frames, 4 bits, the channel count, the rate, the sample count, the high-pass cutoff and a version), and in version 4 headers that are long enough the loop fields. Frames of 18 bytes follow for each channel, left and right alternating, each with a 16-bit big-endian scale header (`(raw & 0x1FFF) + 1`, with bit 15 marking the end) and 32 four-bit samples, and an end mark 0x8001. A sample is the nibble times the scale plus a prediction from the two samples before it, with coefficients that come from the cutoff and the rate. The decoder is in `x2_sound_adx.c` (`x2_adx_parse`, `x2_adx_coefficients`, `x2_adx_decode_frame`).

A stream player (two of them, one for each PCM input of the bank) reads its file through the game's file system in chunks, one asynchronous read after the other, started and collected by `x2_snd_update`. It plays when the whole file or a preroll of it is in memory, and plays silence when its output catches up with the reads. The decoder runs in the bank's pull callback on the thread that renders. A player has the states stop, header being read, first data being read, playing, last frame decoded, played to the end and error, numbered as the original's stream library numbered them. Its volume is an attenuation in tenths of a decibel, 0 for full volume and -999 for the quietest, as the game's volume curve gives it. The loop of a stream follows its header's loop fields when the loop flag is set.

A movie's sound is a fed stream: the movie player appends the bytes as it reads them, and the player plays from a small preroll on ([movies](movies.md)). The sound of a replacement movie is a fed stream of frames in place of ADX (`x2_snd_stream_start_pcm`): 16-bit stereo at 48 kHz, four bytes a frame, which the player plays as they are and which holds, ends and is dropped as it is decoded like a fed ADX stream. The decoder's functions (`x2_adx_parse`, `x2_adx_coefficients`, `x2_adx_decode_frame`) are those of the game; the export of a movie's sound decodes with the converter library's decoder, which gives the same samples.

## Mix groups

The player's volume levels for music, effects, voices and movies ([audio](../base/audio.md#mix-groups)) need each sound tagged with the group it belongs to.

| Source | Group |
| --- | --- |
| Unit 0 (the sequences) and ADX slot 0 | Music |
| Units 1 to 4 (the sound banks) | Effects |
| ADX slot 1 | Voices |
| The movie stream | Movies |

`x2_snd_stream_set_group` tags a stream player. Two cases cannot be separated: the battle cries that the game plays from sound banks (unit 4) count as effects, and a script's `adx` stream on slot 0 follows the music even when it is a spoken line, because neither the slot nor the file name says what it carries.

## Threads and timing

All state of the sound system is guarded by the bank's recursive mutex, and every function takes it for its own duration, so any function may be called from any thread. Functions that read a file do so before they take the mutex. The driver runs on the bank's tick, every 48 output frames (1 ms of output), inside the bank's render. Sequences advance in output frames, so a render of the same frames after the same calls gives the same sound. Without an output device the game runs silent and whoever owns the frame loop renders the bank to keep the driver's time moving.

## Sound as WAV files

The samples of the sample banks and the ADX streams have editable forms, WAV files at `sounds/<path>/` of an extracted tree or a mod ([Sound as WAV files](../base/sound-forms.md)). The converter library writes and reads them (`games/x2/convert/x2_sound_forms.cpp`), through the modding hooks `export_forms` and `import_forms`.

| Game file | Forms |
| --- | --- |
| A sample bank: `sound\vsf\*.vsf`, `sound\vsf\battle\*.vsf`, `sound\smf\*.vsf` | `NN.wav` for sample NN, mono, at the rate of its record, and `index.txt` |
| An ADX stream: `sound\adx\...\*.adx` of every pack, `yajima\*.adx` | `sound.wav` with every channel, at the stream's rate, with its loop |

The projects (`.prj`) and the songs (MIDI files) hold notes, which play the samples of the banks; they are not sound and have no form. The sound of the movies is part of the movie files and has none either.

### Sample banks

`index.txt` gives, for each sample, its file, its rate, the loop in samples, its name and the keys of the project beside the bank (the `.prj` of the same name) whose layers play it, and for the bank its bytes of sample data and its room. Sample 0 and the samples named `-- no sample --` are placeholders whose data is no sound: they have no WAV file and an import refuses one for them. 172 banks of the game hold placeholders alone and have only their index.

A sample's data is its blocks up to its end block, a closing block and sometimes more blocks after it, which an edited sample keeps after its new blocks; its record takes the new size, and the header the new total. A WAV file at another rate writes that rate into the record, up to 65535 Hz, and the pitch the driver plays, the rate in units of 48000 / 4096 rounded down, as every record of the game holds it. The driver places a bank at an address of the game's table or at the first free place at a multiple of 256 bytes, beside the other banks the game holds at the same time, so an edited bank may hold no more sample data than its original rounded up to 256 bytes; one that does is refused with the sizes in the message.

### ADX streams

A stream's header gives its channels, rate, sample count, cutoff and, in a version 4 header that reaches 0x38, its loop: whether there is one (0x24), its first sample and the byte of its frame (0x28, 0x2C), the sample after its last and the byte after its last frame (0x30, 0x34). Some files of the discs end at their end mark before the sample count their header states; the player stops at the end mark, and so does the form.

An import takes one or two channels at any rate: the header takes the new channel count, rate and sample count, and the prediction its coefficients for the new rate. A loop goes into the loop fields; a stream whose header has none gets a header of 0x40 bytes that has them. Frames that did not change keep their bytes. The end mark follows the last frame, with zeros up to the next 2048 bytes when the original ended at such a boundary, as the looping streams do, or with as many bytes as the original had after its mark.

### Checked in the game

A mod with sample 01 of `sound\vsf\break_cha.vsf` replaced by a 1000 Hz tone, and the first ten seconds of `sound\adx\fanfale01.adx` by 440 Hz on the left and 880 Hz on the right, was run in step runs with `--audio-out` and the sound probe ([automated runs](automated-runs.md)): `sound=effect,break_cha,1` played a tone whose spectrum peaks at 999.6 Hz with 98% of its energy within 3% of it (the original peaks at 279 Hz with 8%), and `sound=stream,fanfale01` played 440.0 Hz and 880.0 Hz, with 86% and 81% of the energy of the ten seconds recorded, the rest being the music that follows the edited part. `test_sound_forms` writes these mods into its output folder (`sound_forms_work/x2-bank`, `x2-tone`).

## Where the code is

| Path | What it holds |
| --- | --- |
| `include/x2_sound.h` | The sound system's interface and limits |
| `port/x2_sound.c` | Start and stop, units, channels, MIDI, the voices |
| `port/x2_sound_bank.c` | Bank slots, `.vsf` and `.prj` |
| `port/x2_sound_seq.c` | Sequences and players |
| `port/x2_sound_adx.c` | The ADX decoder and the stream players |
| `convert/x2_sound_forms.cpp` | The WAV forms of the sample banks and the ADX streams |

## How it is checked

A test builds a bank, a project, a MIDI file with loop marks and an ADX stream in memory and renders the bank offline without a device. It checks that a note produces sound and its note off releases it, that a one-shot key ends by itself, that the two layers of a key start two voices, that the unit volume scales a held note at once, that a sequence jumps back at its loop end mark and ends without repeat, that the ADX decoder reproduces the encoded signal and that the stream player plays it to its end. The voices detector watches for a second with every voice sounding ([debug tools](debug-tools.md#detectors)).
