/* The sound system of Episode III on the port's voice bank.
 *
 * The original played its sound through two libraries that ran beside the game: a sound driver that
 * played DTPK banks (tone cues and short MIDI-like sequences over sample data), and a stream player
 * that decoded ADX files from the disc. This is their replacement, written on the base's voice bank
 * (za.h). Nothing of either library is used: the behaviour is written from the calls the game makes
 * (main/sound_driver.c is the only game file that calls them) and from the bank data.
 *
 *   the sound driver   48 bank slots hold DTPK banks, each in its own range of sound memory that
 *                      the pair table of the layout mode gives. The game starts a cue of a slot on one
 *                      of 63 channels: a tone cue starts a voice for each of its layers, a sequence cue
 *                      runs an item program that plays event streams of notes and controllers. The
 *                      game's channel calls are queued and applied once per frame (x3_sndf_drain), as
 *                      the original sent them to its driver once per frame.
 *   the stream player  Players decode ADX files read through the game's file system and feed PCM
 *                      stream inputs of the bank: four for the sound slots of the game, more for the
 *                      sound of movies.
 *
 * The formats are described in the game's documentation, formats/sound.md, and the use of both parts
 * in architecture/audio.md. Laws of the original driver that are not known from the game code or the
 * data (timing, the pitch reference, volume and pan, priorities, the reverb room) each sit behind one
 * named constant or function in x3_sound.c and x3_sound_seq.c, marked "assumption until compared with
 * the original's sound".
 *
 * Time. The driver runs on the bank's tick, every X3_SND_TICK_FRAMES output frames, inside
 * za_bank_render. Sequences therefore advance in output frames: a render of the same frames after the
 * same calls gives the same sound.
 *
 * Threads. All state is guarded by the bank's recursive mutex (za_lock). Every function here takes it
 * for its own duration, so any function may be called from any thread. Functions that read a file do
 * so before they take the mutex. */
#ifndef X3_SOUND_H
#define X3_SOUND_H

#include "zohar/za.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Limits ---- */

#define X3_SND_VOICES 48         /* the voices of the bank, all of them used by the driver */
#define X3_SND_TICK_MS 5         /* the driver's tick in milliseconds (assumption until compared with the original's sound) */
#define X3_SND_TICK_FRAMES (ZA_OUTPUT_RATE / 1000 * X3_SND_TICK_MS)
#define X3_SND_BANK_SLOTS 48     /* bank slots 0 to 47 */
#define X3_SND_CHANNELS 64       /* channels 1 to 63 of the game, 0 is not used */
#define X3_SND_MIDI_CHANNELS 16  /* channels of the event streams inside one game channel */
#define X3_SND_QUEUE 1024        /* channel calls that wait for x3_sndf_drain */
#define X3_SND_DRAIN_COMMANDS 128 /* calls one drain applies, as the original sent at most 128 a frame */
#define X3_SND_STREAMS 6         /* stream players: the four sound slots, the movie, one spare */

#if X3_SND_STREAMS > ZA_PCM_STREAMS
#error "every stream player needs a PCM stream input of its own"
#endif

/* ---- Start and stop ---- */

/* Creates the voice bank (2 MiB of sound memory, 48 voices), opens the output device and starts the
 * driver's tick. Without an output device the game runs silent and whoever owns the frame loop
 * renders the bank. Does nothing when the sound system already runs. Returns 0, or a negative value
 * when the bank cannot be created. */
int x3_snd_init(void);
/* The same on a bank of the caller, without a device: a test renders it with za_bank_render and
 * destroys it after x3_snd_shutdown. The bank needs at least X3_SND_VOICES voices. */
int x3_snd_init_with_bank(ZaBank *bank);
/* Stops the tick and the stream players, frees every bank slot and buffer, closes the device and
 * destroys a bank that x3_snd_init created. */
void x3_snd_shutdown(void);
/* The bank, or null before x3_snd_init. */
ZaBank *x3_snd_bank(void);
/* The per-frame service of the stream players: collects finished file reads and starts the next
 * ones. The original's stream library had the same service, called once per frame and while the game
 * waited for the disc. */
void x3_snd_update(void);

/* ---- The sound driver (the calls of the original's driver client, by their use) ---- */

/* Bank load states of x3_sndf_bank_status, as the game reads them. */
#define X3_SNDF_BANK_IDLE 0
#define X3_SNDF_BANK_BUSY 1
#define X3_SNDF_BANK_DONE 2
#define X3_SNDF_BANK_ERROR 3

/* Errors of the driver calls, as the original returned them. */
#define X3_SNDF_ERROR_NOT_STARTED (-30)
#define X3_SNDF_ERROR_ARGUMENT (-10)

/* The driver's setup: the size of its table work and the mark of its sample area. The port keeps
 * both as the totals that the pair tables are checked against. */
void x3_sndf_setup(uint32_t table_work_bytes, uint32_t sample_area_bytes);
/* Marks the driver started (the output rate is 48 kHz and the pitch correction 0). */
void x3_sndf_start(void);
/* The share of each bank slot: X3_SND_BANK_SLOTS table byte limits, then as many sample byte
 * limits. Slot n's samples lie in sound memory after the sample shares of slots 0 to n - 1. A bank
 * larger than its share is refused. Keys must be multiples of 32 and values of 64, else -10. */
int x3_sndf_pair_table(const int32_t *keys, const int32_t *values);
/* Registers the DTPK bank at bank with a slot: its tables are copied and its samples written to the
 * slot's range of sound memory. The bank's own header gives its size. The calls the game queued
 * before are applied first, so the order of the game's calls holds. Returns 0, or a negative value
 * when the driver has not started (-30), the slot is out of range or the bank is refused (its status
 * is then X3_SNDF_BANK_ERROR). */
int x3_sndf_bank_register(int slot, const void *bank);
/* Stops what the slot plays and forgets its bank. */
int x3_sndf_bank_release(int slot);
int x3_sndf_bank_status(int slot);
/* Channel calls, queued until the next drain. channel is 1 to 63. kind is 8 (sequence cue) or 9
 * (tone cue), group the group byte of the bank's cue entry, index the item of that entry. Volume and
 * pan are 0 to 127, the centre call sets the pan to the middle. */
int x3_sndf_channel_start(int channel, int slot, int kind, int group, int index);
int x3_sndf_note_on(int channel);
int x3_sndf_key_off(int channel);
int x3_sndf_volume(int channel, int volume);
int x3_sndf_pan(int channel, int pan);
int x3_sndf_centre(int channel);
/* 0 once the channel's cue has ended: its program is over and no voice of it sounds. A channel
 * whose start is still queued plays. */
int x3_sndf_playing(int channel);
/* Enables (1) or disables (2) reverb routing on a channel (0 leaves the bank's T0/T1/T4 mix
 * unchanged), updating active voices on that channel immediately. -10 for number 0. */
int x3_sndf_enable(int number, int state);
/* A command word of the 0xA0 family: 0xA0000100 stops every voice, 0xA0001100 the voices of bank
 * slot target, 0xA0000500 and 0xA0000600 pause and resume the channels that play, 0xA0000800 and
 * 0xA0000900 select stereo and mono. Others are logged once. Queued like the channel calls. */
void x3_sndf_command(int target, uint32_t word, int argument);
/* The block the game sends after the master bank. Accepted, without an effect that is known. */
void x3_sndf_upload_block(uint32_t word, int argument);
/* Applies every queued call in order. The game calls it once per frame. */
void x3_sndf_drain(void);

/* ---- Output of the cores ---- */

/* The effect return level (the reverb output) of a core, side 0 left and 1 right, as the 16-bit
 * value the game writes. The read gives back the last value written. */
void x3_snd_effect_return_write(int core, int side, int value);
int x3_snd_effect_return_read(int core, int side);
/* The mix routing of a core as the game sets it once (the bits of the sound library's mix
 * register): with bits 8 and 9 the driver's voices of the core feed its reverb, with bits 10 and 11
 * its dry mix. The other bits (inputs and the stream input) are fixed in the voice bank. */
void x3_snd_core_mix(int core, uint32_t bits);

/* ---- Stream player ---- */

typedef struct X3SndStream X3SndStream;

/* States of a stream player, numbered as the original's stream library numbered them. The game
 * waits for X3_SND_STREAM_PLAYING after a start; a held player reaches it too and then waits for
 * x3_snd_stream_pause(stream, 0). */
#define X3_SND_STREAM_STOP 0     /* nothing started, or stopped */
#define X3_SND_STREAM_DECINFO 1  /* the header is being read */
#define X3_SND_STREAM_PREP 2     /* the first data is being read */
#define X3_SND_STREAM_PLAYING 3  /* plays, or is held with data ready */
#define X3_SND_STREAM_DECEND 4   /* the last frame is decoded, the output still plays it */
#define X3_SND_STREAM_PLAYEND 5  /* played to the end */
#define X3_SND_STREAM_ERROR 6    /* the file is missing or is not an ADX stream */

/* Takes one of the X3_SND_STREAMS players. Null when all are taken. */
X3SndStream *x3_snd_stream_create(void);
/* Stops the player and gives it back. */
void x3_snd_stream_destroy(X3SndStream *stream);
/* The mix group (ZaGroup, za.h) that the stream's sound plays in, for the player's volume levels.
 * A new stream has none (ZA_GROUP_NONE: only the master level scales it) until the game says what it
 * plays: music, a spoken line or the sound of a movie. */
void x3_snd_stream_set_group(X3SndStream *stream, int group);
void x3_snd_stream_destroy_all(void);
/* With the flag set, a stream whose header has a loop repeats it; a stream without a loop plays
 * once either way. Kept across starts. */
void x3_snd_stream_set_loop(X3SndStream *stream, int loop);
/* Starts a file of the game's file system by its game path (sound\adx\battle01.adx). The file is
 * read in the background; the state is X3_SND_STREAM_PREP until enough of it is there. Returns 0,
 * or a negative ZError when the file is missing (the state is then X3_SND_STREAM_ERROR). */
int x3_snd_stream_start_file(X3SndStream *stream, const char *path);
/* Starts an ADX stream in memory. The data must stay valid until the player stops. */
int x3_snd_stream_start_memory(X3SndStream *stream, const void *adx, size_t size);
/* Starts a stream that the caller feeds, as a movie player does with the ADX stream of a movie
 * file. The bytes are the stream as an ADX file holds them, header first, and come in any pieces
 * with x3_snd_stream_feed. The player plays once the header and a short preroll are there and
 * plays silence when it has used up what was fed. Returns 0 or a negative ZError. */
int x3_snd_stream_start_fed(X3SndStream *stream);
/* Starts a fed stream of 16-bit stereo frames at the output rate (48 kHz) in place of ADX, as the
 * movie player does with the sound of a replacement movie. x3_snd_stream_feed takes the frames'
 * bytes, left and right in turn, four bytes a frame, and the stream plays, holds and ends as an
 * ADX stream that is fed. Returns 0 or a negative ZError. */
int x3_snd_stream_start_pcm(X3SndStream *stream);
/* Appends count bytes to a fed stream. The bytes are copied. Returns 0, or a negative ZError when
 * the stream is not a fed stream, was stopped, or has no room. */
int x3_snd_stream_feed(X3SndStream *stream, const void *bytes, size_t count);
/* States that no more bytes come: the player ends after it has played what it has. */
void x3_snd_stream_feed_end(X3SndStream *stream);
/* Bytes that were fed and are not decoded yet, which is how far ahead of the output the player
 * is (432,000 bits a second for the stereo ADX of the movies). */
size_t x3_snd_stream_fed_pending(X3SndStream *stream);
/* Stops the player. The pause flag is kept. */
void x3_snd_stream_stop(X3SndStream *stream);
/* Holds (nonzero) or releases the output. A held player still reads its file. */
void x3_snd_stream_pause(X3SndStream *stream, int pause);
int x3_snd_stream_status(X3SndStream *stream);
/* Times the stream has jumped back to its loop start since it was started. */
int x3_snd_stream_loop_count(X3SndStream *stream);

/* For the achievements: the 2048-byte sectors the last file started is read up to, as the original's stream handle
 * held them, unknown until its header is read. starts counts the files the player has started. */
#define X3_SND_STREAM_SECTORS_UNKNOWN 0x7FFFFFFFu
uint32_t x3_snd_stream_file_sectors(X3SndStream *stream, uint32_t *starts);
/* Output volume as an attenuation in tenths of a decibel: 0 is full volume, -999 the quietest,
 * as the game's volume curve gives it. */
void x3_snd_stream_set_volume(X3SndStream *stream, int attenuation);
/* Mono (nonzero) or stereo output of every stream player. */
void x3_snd_stream_set_mono(int mono);

/* ---- Episode III additions to the stream player ---- */

/* A seamless list of files (the original's entry list of its stream library): the files play one
 * after the other without a gap, and with the loop flag of the list the first file follows the last.
 * reset empties the list, add appends a file of the game's file system by its game path, start plays
 * the list from its first file. A file is read whole before the one before it ends, so the next file
 * is there when the decoder reaches the end. Returns 0 or a negative ZError. */
#define X3_SND_PLAYLIST_FILES 16
void x3_snd_stream_playlist_reset(X3SndStream *stream);
int x3_snd_stream_playlist_add(X3SndStream *stream, const char *path);
void x3_snd_stream_playlist_set_loop(X3SndStream *stream, int loop);
int x3_snd_stream_playlist_start(X3SndStream *stream);
/* The played time: the samples of the stream that the output has played since the start (output
 * frames handed to the bank, counted at the stream's rate, not the frames decoded) and the stream's
 * rate. A held player does not advance. The event audio sync of the game holds its pictures on this. */
void x3_snd_stream_time(X3SndStream *stream, uint32_t *count, uint32_t *rate);
/* The same time in hundredths of a second, as the face cut-ins of battle read it. */
int x3_snd_stream_time_hundredths(X3SndStream *stream);
/* A tap on the played samples: every X3_SND_TAP_SAMPLES samples of the left channel that the output
 * plays, the tap is called with the stream's player number, the count and the samples. It runs on the
 * thread that renders the bank, under the bank's mutex. A null tap removes it. */
#define X3_SND_TAP_SAMPLES 8
typedef void (*X3SndStreamTap)(int32_t player, int32_t count, int16_t *samples);
void x3_snd_stream_set_tap(X3SndStream *stream, X3SndStreamTap tap);

/* ---- The decoder, for tools and tests ---- */

typedef struct X3AdxInfo {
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
} X3AdxInfo;

/* Reads the header of an ADX stream. Returns 0 or Z_ERROR_FORMAT. */
int x3_adx_parse(const void *data, size_t size, X3AdxInfo *out);
/* The two prediction coefficients for a high-pass cutoff and a sample rate. */
void x3_adx_coefficients(int cutoff, uint32_t rate, int16_t out[2]);
/* Decodes one frame of one channel: 32 samples into out. history holds the last decoded sample
 * and the one before and is updated. Returns 0, or 1 when the frame is the end mark. */
int x3_adx_decode_frame(const uint8_t *frame, int frame_bytes, const int16_t coefficient[2], int16_t history[2],
                        int16_t *out);

#ifdef __cplusplus
}
#endif

#endif
