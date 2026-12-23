/* The sound system of Episode II on the port's voice bank.
 *
 * The original played its sound through two libraries that ran beside the game: a sound driver
 * that played sample banks with MIDI messages and MIDI files, and a stream player that decoded
 * ADX files from the disc. This is their replacement, written on the base's voice bank (za.h):
 *
 *   the sound driver   Bank slots hold a .vsf sample bank and its .prj project. The game plays
 *                      them by sending MIDI messages to one of five units of 16 channels, one at a
 *                      time or queued and flushed once per frame. A note finds its key through the
 *                      program of its channel and starts one voice for each layer of the key.
 *                      Standard MIDI files are loaded as sequences and played by players on a unit.
 *                      An effect unit is the reverb of the bank.
 *   the stream player  Two players decode ADX files read through the game's file system and feed
 *                      the two PCM stream inputs of the bank.
 *
 * The file formats are described in the documentation, formats/sound.md, and the game's use of
 * both parts in architecture/audio.md.
 *
 * Time. The driver runs on the bank's tick, every X2_SND_TICK_FRAMES output frames, inside
 * za_bank_render. Sequences therefore advance in output frames: a render of the same frames after
 * the same calls gives the same sound.
 *
 * Threads. All state is guarded by the bank's recursive mutex (za_lock). Every function here takes
 * it for its own duration, so any function may be called from any thread. Functions that read a
 * file do so before they take the mutex, and the stream player's reads are started and collected
 * by the thread that calls x2_snd_update and the stream functions, normally the game's. */
#ifndef X2_SOUND_H
#define X2_SOUND_H

#include "zohar/za.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Limits ---- */

#define X2_SND_VOICES 48            /* the voices of the bank, all of them used by the driver */
#define X2_SND_TICK_FRAMES 48       /* the driver's tick: 1 ms of output */
#define X2_SND_BANK_SLOTS 24        /* bank slots 0 to 23, which are also the MIDI bank numbers */
#define X2_SND_BANK_SAMPLES 128     /* samples of one .vsf (the files have at most 51) */
#define X2_SND_BANK_KEYS 128        /* keys of one .prj (at most 51 on the discs) */
#define X2_SND_BANK_PROGRAMS 16     /* programs of one .prj (at most 10 on the discs) */
#define X2_SND_UNITS 5              /* unit 0 plays the music, units 1 to 4 the sound effects */
#define X2_SND_CHANNELS 16          /* MIDI channels of a unit */
#define X2_SND_SEQUENCES 8          /* loaded MIDI files at once */
#define X2_SND_SEQUENCE_TRACKS 16   /* tracks of one MIDI file (the songs have one) */
#define X2_SND_PLAYERS 16           /* sequence players */
#define X2_SND_BATCH_MESSAGES 512   /* MIDI messages that wait for x2_snd_midi_flush */
#define X2_SND_STREAMS 2            /* stream players, one for each PCM input of the bank */

/* ---- Start and stop ---- */

/* Creates the voice bank (2 MiB of sound memory, 48 voices), opens the output device and starts
 * the driver's tick. Without an output device the game runs silent and whoever owns the frame loop
 * renders the bank (x2_snd_bank) to keep the driver's time moving. Does nothing when the sound
 * system already runs. Returns 0, or a negative value when the bank cannot be created. */
int x2_snd_init(void);
/* The same on a bank of the caller, without a device: a test renders it with za_bank_render and
 * destroys it after x2_snd_shutdown. The bank needs at least X2_SND_VOICES voices. */
int x2_snd_init_with_bank(ZaBank *bank);
/* Stops the tick and both stream players, frees every bank slot, sequence and buffer, closes the
 * device and destroys a bank that x2_snd_init created. */
void x2_snd_shutdown(void);
/* The bank, or null before x2_snd_init. */
ZaBank *x2_snd_bank(void);
/* The per-frame service of the game's sound layer: collects finished file reads of the stream
 * players and starts the next ones. The original's stream library had the same service, called
 * once per frame and while the game waited for the disc. */
void x2_snd_update(void);

/* ---- Bank slots ---- */

/* Loads a .vsf sample bank into a slot: the sample data is written to sound memory from address
 * on, sample after sample in file order. Address 0 lets the driver choose a place that no loaded
 * bank uses. size is the number of bytes at vsf, or 0 when the caller does not know it (the file
 * is self-delimiting). Returns 0, or a negative ZError: a bad slot or file, or no room. The slot
 * must have been freed before (x2_snd_bank_free). */
int x2_snd_bank_load_vsf(int slot, const void *vsf, size_t size, uint32_t address);
/* Loads the .prj project that belongs to the slot's samples: its keys and programs. */
int x2_snd_bank_load_prj(int slot, const void *prj, size_t size);
/* The same two loads from a file of the game's file system, named by its game path
 * (sound\vsf\SYS_SE.vsf). */
int x2_snd_bank_load_vsf_file(int slot, const char *path, uint32_t address);
int x2_snd_bank_load_prj_file(int slot, const char *path);
/* Silences the voices that play from the slot and forgets its samples, keys and programs. */
void x2_snd_bank_free(int slot);

/* ---- MIDI messages ----
 * A message is one word in the layout the game builds: the status byte with the channel in
 * bits 8 to 15, the first data byte in bits 16 to 23 and the second in bits 24 to 30.
 *
 * The driver understands note off (0x8n), note on (0x9n, velocity 0 is a note off), control
 * change (0xBn), program change (0xCn) and pitch bend (0xEn). The controllers are bank select (0,
 * the bank slot), modulation (1), portamento time (5), data entry (6), channel volume (7), pan
 * (10), expression (11), fine tune (19), vibrato LFO speed (27), reverb send (91), and the
 * parameter numbers 98 to 101 that select what data entry sets: pitch bend range (RPN 0/0), fine
 * tune (RPN 0/1), and the effect units' mode, depth, pan, delay and feedback (NRPN 2/0, 3/0..3/3
 * for Core 0 / FX 0 and 2/16, 3/16..3/19 for Core 1 / FX 1). */

#define X2_SND_MIDI_STATUS(message) (((uint32_t)(message) >> 8) & 0xFF)
#define X2_SND_MIDI_DATA1(message) (((uint32_t)(message) >> 16) & 0x7F)
#define X2_SND_MIDI_DATA2(message) (((uint32_t)(message) >> 24) & 0x7F)

/* Applies one message to a unit at once. */
void x2_snd_midi(int unit, uint32_t message);
/* Queues one message for a unit. Returns 0, or -1 when the queue is full and the message is
 * dropped. */
int x2_snd_midi_queue(int unit, uint32_t message);
/* Applies the queued messages in the order they were queued and empties the queue. */
void x2_snd_midi_flush(void);
/* Returns every controller of one channel of a unit to its start value: bank 0, program 0, volume
 * and expression 127, pan 64, no modulation and no reverb send, the pitch bend at its centre with a
 * range of 2 semitones, no parameter selected. */
void x2_snd_channel_reset(int unit, int channel);
/* The priority of a unit's channel, 0 (highest) to 127 (lowest), starting at 0. When every voice
 * in the target core plays, a new note always steals the lowest-priority voice (released before
 * held, oldest among ties). */
void x2_snd_set_channel_priority(int unit, int channel, int priority);

/* ---- Units and output ---- */

/* Volume of a unit, 0 to 127 (127 at the start). It scales every voice of the unit at once. */
void x2_snd_set_unit_volume(int unit, int level);
/* Return level of an effect unit (0 = Core 0 / SE, 1 = Core 1 / BGM), 0 to 127. */
void x2_snd_set_effect_volume(int effect, int level);
/* Room type of an effect unit, 0 (off) to 9 (ZaReverbType). */
void x2_snd_set_effect_type(int effect, int type);
/* Stereo (nonzero) or mono output of the driver's voices. */
void x2_snd_set_stereo(int stereo);
/* Silences every voice of every unit at once. Sequence players keep their place. */
void x2_snd_all_sound_off(void);
/* Like x2_snd_all_sound_off, except active non-sequence voices matching (unit, slot, note) keep playing. */
void x2_snd_all_sound_off_except_voice(int unit, int slot, int note);
/* The driver's shutdown: stops every sequence player, silences every voice and stops the tick.
 * x2_snd_init or x2_snd_resume starts the tick again. */
void x2_snd_suspend(void);
void x2_snd_resume(void);

/* ---- Sequences ---- */

/* Loads a Standard MIDI File (format 0 or 1) as sequence id. A sequence with the same id is freed
 * first. The data is copied. Returns 0 or a negative ZError. */
int x2_snd_sequence_load(int id, const void *smf, size_t size);
int x2_snd_sequence_load_file(int id, const char *path);
/* Stops the players that play the sequence and frees it. */
void x2_snd_sequence_free(int id);
/* Starts sequence id on a player, whose messages go to the unit. With repeat nonzero the player
 * jumps from the loop end mark back to the loop start mark (control change 99 with the values 1
 * and 0, see formats/sound.md); a song without marks plays once. Returns 0 or a negative ZError. */
int x2_snd_sequence_play(int unit, int id, int player, int repeat);
/* Stops a player of a unit and releases the notes it holds. */
void x2_snd_sequence_stop(int unit, int player);
void x2_snd_sequence_stop_all(void);
/* Holds (nonzero) or resumes a player. A held player releases its notes and keeps its place. */
void x2_snd_sequence_pause(int player, int pause);
/* Whether a player plays (started, not stopped and not at the end of its sequence). */
int x2_snd_sequence_playing(int player);
/* How many times a player has jumped back to its loop start. */
int x2_snd_sequence_loops(int player);

/* ---- Stream player ---- */

typedef struct X2SndStream X2SndStream;

/* States of a stream player, numbered as the original's stream library numbered them. The game
 * waits for X2_SND_STREAM_PLAYING after a start; a held player reaches it too and then waits for
 * x2_snd_stream_pause(stream, 0). */
#define X2_SND_STREAM_STOP 0     /* nothing started, or stopped */
#define X2_SND_STREAM_DECINFO 1  /* the header is being read */
#define X2_SND_STREAM_PREP 2     /* the first data is being read */
#define X2_SND_STREAM_PLAYING 3  /* plays, or is held with data ready */
#define X2_SND_STREAM_DECEND 4   /* the last frame is decoded, the output still plays it */
#define X2_SND_STREAM_PLAYEND 5  /* played to the end */
#define X2_SND_STREAM_ERROR 6    /* the file is missing or is not an ADX stream */

/* Takes one of the X2_SND_STREAMS players. Null when both are taken. */
X2SndStream *x2_snd_stream_create(void);
/* Stops the player and gives it back. */
void x2_snd_stream_destroy(X2SndStream *stream);
/* The mix group (ZaGroup, za.h) that the stream's sound plays in, for the player's volume levels.
 * A new stream has none (ZA_GROUP_NONE: only the master level scales it) until the game says what it
 * plays: music, a spoken line or the sound of a movie. */
void x2_snd_stream_set_group(X2SndStream *stream, int group);
void x2_snd_stream_destroy_all(void);
/* With the flag set, a stream whose header has a loop repeats it; a stream without a loop plays
 * once either way. Kept across starts. */
void x2_snd_stream_set_loop(X2SndStream *stream, int loop);
/* Starts a file of the game's file system by its game path (sound\adx\battle01.adx). The file is
 * read in the background; the state is X2_SND_STREAM_PREP until enough of it is there. Returns 0,
 * or a negative ZError when the file is missing (the state is then X2_SND_STREAM_ERROR). */
int x2_snd_stream_start_file(X2SndStream *stream, const char *path);
/* Starts an ADX stream in memory. The data must stay valid until the player stops. */
int x2_snd_stream_start_memory(X2SndStream *stream, const void *adx, size_t size);
/* Starts a stream that the caller feeds, as a movie player does with the ADX stream of a movie
 * file. The bytes are the stream as an ADX file holds them, header first, and come in any pieces
 * with x2_snd_stream_feed. The player plays once the header and a short preroll are there and
 * plays silence when it has used up what was fed. Returns 0 or a negative ZError. */
int x2_snd_stream_start_fed(X2SndStream *stream);
/* Starts a fed stream of 16-bit stereo frames at the output rate (48 kHz) in place of ADX, as the
 * movie player does with the sound of a replacement movie. x2_snd_stream_feed takes the frames'
 * bytes, left and right in turn, four bytes a frame, and the stream plays, holds and ends as an
 * ADX stream that is fed. Returns 0 or a negative ZError. */
int x2_snd_stream_start_pcm(X2SndStream *stream);
/* Appends count bytes to a fed stream. The bytes are copied. Returns 0, or a negative ZError when
 * the stream is not a fed stream, was stopped, or has no room. */
int x2_snd_stream_feed(X2SndStream *stream, const void *bytes, size_t count);
/* States that no more bytes come: the player ends after it has played what it has. */
void x2_snd_stream_feed_end(X2SndStream *stream);
/* Bytes that were fed and are not decoded yet, which is how far ahead of the output the player
 * is (432,000 bits a second for the stereo ADX of the movies). */
size_t x2_snd_stream_fed_pending(X2SndStream *stream);
/* Stops the player. The pause flag is kept. */
void x2_snd_stream_stop(X2SndStream *stream);
/* Holds (nonzero) or releases the output. A held player still reads its file. */
void x2_snd_stream_pause(X2SndStream *stream, int pause);
int x2_snd_stream_status(X2SndStream *stream);
/* Times the stream has jumped back to its loop start since it was started. */
int x2_snd_stream_loop_count(X2SndStream *stream);
/* Output volume as an attenuation in tenths of a decibel: 0 is full volume, -999 the quietest,
 * as the game's volume curve gives it. */
void x2_snd_stream_set_volume(X2SndStream *stream, int attenuation);
/* Mono (nonzero) or stereo output of every stream player. */
void x2_snd_stream_set_mono(int mono);

/* ---- The decoder, for tools and tests ---- */

typedef struct X2AdxInfo {
    int channels;            /* 1 or 2 */
    uint32_t rate;           /* samples per second */
    uint32_t samples;        /* samples per channel */
    uint32_t data_offset;    /* where the first frame starts */
    int frame_bytes;         /* bytes of one frame of one channel, 18 */
    int16_t coefficient[2];  /* the prediction coefficients, 4.12 fixed point */
    int16_t history[2][2];   /* the decoder's start values for each channel: the last and the one before */
    int has_loop;
    uint32_t loop_start;     /* first sample of the loop */
    uint32_t loop_end;       /* the sample after the last one of the loop */
} X2AdxInfo;

/* Reads the header of an ADX stream. Returns 0 or Z_ERROR_FORMAT. */
int x2_adx_parse(const void *data, size_t size, X2AdxInfo *out);
/* The two prediction coefficients for a high-pass cutoff and a sample rate. */
void x2_adx_coefficients(int cutoff, uint32_t rate, int16_t out[2]);
/* Decodes one frame of one channel: 32 samples into out. history holds the last decoded sample
 * and the one before and is updated. Returns 0, or 1 when the frame is the end mark. */
int x2_adx_decode_frame(const uint8_t *frame, int frame_bytes, const int16_t coefficient[2], int16_t history[2],
                        int16_t *out);

#ifdef __cplusplus
}
#endif

#endif
