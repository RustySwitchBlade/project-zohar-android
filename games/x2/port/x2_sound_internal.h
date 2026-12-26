/* State shared by the files of the sound system (x2_sound.h). Not for the game code. */
#ifndef X2_SOUND_INTERNAL_H
#define X2_SOUND_INTERNAL_H

#include "x2_sound.h"

#include "zohar/za_dev.h"
#include "zohar/zfs.h"
#include "zohar/zmem.h"

#include <stdbool.h>

/* ---- Banks ---- */

typedef struct X2SndSample {
    uint32_t address; /* place of the data in sound memory */
    uint32_t size;    /* bytes of ADPCM data */
    uint32_t rate;
    uint16_t pitch;   /* the record's pitch: rate * 4096 / 48000 */
    uint8_t root_key; /* the note at which the sample plays at its own rate */
    int8_t fine_tune; /* sample fine tune (+0x0B), subtracted in pitch calculation */
    bool silent;      /* a placeholder ("-- no sample --"): its data is not ADPCM */
    bool loops;       /* the first ADPCM end block repeats: the voice does not stop on its own */
} X2SndSample;

typedef struct X2SndLayer {
    uint16_t sample;
    uint16_t envelope1, envelope2;
    uint8_t volume, pan;
    int8_t coarse_tune, fine_tune;
    uint8_t key_follow, group, one_shot, mode;
} X2SndLayer;

typedef struct X2SndKey {
    X2SndLayer layer[2];
} X2SndKey;

#define X2_SND_NOTE_SILENT 0xFFFF
#define X2_SND_MUSIC_UNIT 0 /* unit 0 plays music; units 1 to 4 play sound effects */

typedef struct X2SndProgram {
    uint8_t volume;
    uint8_t lfo_wave; /* PRGp +0x18: low 7 bits waveform (0=saw, 3=tri, 4=parabolic), bit 7 = key sync */
    uint16_t note_map[128];
} X2SndProgram;

typedef struct X2SndBankSlot {
    bool has_samples;
    bool has_project;
    uint32_t address; /* sound memory taken by the samples */
    uint32_t bytes;
    int sample_count;
    X2SndSample samples[X2_SND_BANK_SAMPLES];
    int key_count;
    X2SndKey keys[X2_SND_BANK_KEYS];
    int program_count;
    X2SndProgram programs[X2_SND_BANK_PROGRAMS];
} X2SndBankSlot;

/* ---- Units ---- */

typedef struct X2SndChannel {
    uint8_t bank, program;
    uint8_t volume, pan, expression;
    uint8_t modulation, lfo_freq, reverb;
    uint8_t portamento;
    int8_t fine_tune; /* CC 19 / RPN 0/1: -64..+63 in 1/64-semitone units */
    int8_t last_note; /* last note_on note for portamento, or -1 */
    uint8_t priority; /* 0 = highest, 127 = lowest */
    uint16_t bend;    /* 0 to 0x3FFF, 0x2000 is the centre */
    uint8_t bend_range;
    uint8_t parameter_msb, parameter_lsb;
    bool parameter_registered; /* data entry goes to a registered parameter, else to a non-registered one */
    uint32_t lfo_phase;        /* free-running channel LFO phase */
} X2SndChannel;

typedef struct X2SndUnit {
    uint8_t volume;
    X2SndChannel channels[X2_SND_CHANNELS];
} X2SndUnit;

/* One voice of the bank as the driver uses it. */
typedef struct X2SndVoice {
    bool used;     /* started by a note and not seen idle since */
    bool held;     /* note on received, no note off yet */
    bool released; /* key off sent to the bank */
    bool one_shot;
    bool loops; /* sample's ADPCM end block repeats */
    uint8_t unit, channel, note, slot, layer, group;
    int8_t player; /* the sequence player that started it, -1 for a message of the game */
    uint8_t priority;
    uint8_t velocity;
    uint8_t layer_volume, layer_pan, program_volume;
    uint8_t lfo_wave;
    uint16_t sample_pitch;
    uint16_t envelope2;
    int32_t tune; /* fixed transposition in 1/64 semitone: note against root key, coarse and fine tune */
    uint32_t age;
    uint32_t note_id; /* shared by the layers of one note_on */
    uint32_t lfo_phase;
    double porta_offset; /* remaining portamento offset in 1/64 semitone */
    double porta_step;   /* portamento step per tick in 1/64 semitone */
} X2SndVoice;

/* One effect unit: FX 0 drives Core 0 reverb, FX 1 drives Core 1 reverb. */
typedef struct X2SndEffect {
    int type;
    uint8_t volume; /* 0..127, shared by x2_snd_set_effect_volume and MIDI NRPN 3/0 or 3/16 */
    uint8_t pan;
    uint8_t delay, feedback;
} X2SndEffect;

/* ---- Sequences ---- */

typedef struct X2SndSequence {
    bool used;
    int id;
    uint8_t *data;
    size_t size;
    uint16_t division;
    int track_count;
    uint32_t track_start[X2_SND_SEQUENCE_TRACKS];
    uint32_t track_end[X2_SND_SEQUENCE_TRACKS];
} X2SndSequence;

typedef struct X2SndTrackCursor {
    uint32_t position;  /* next byte to read */
    uint32_t next_tick; /* absolute tick of the next event */
    uint8_t running;    /* running status */
    bool done;
} X2SndTrackCursor;

typedef struct X2SndPlayer {
    bool active;
    bool paused;
    bool repeat;
    int unit;
    int sequence; /* index into the sequence table */
    uint32_t tick;
    uint64_t time;  /* output frames times division times 10^6, less what the ticks so far took */
    uint32_t tempo; /* microseconds per quarter note */
    X2SndTrackCursor tracks[X2_SND_SEQUENCE_TRACKS];
    bool has_loop;
    uint32_t loop_tick;
    uint32_t loop_tempo;
    X2SndTrackCursor loop_tracks[X2_SND_SEQUENCE_TRACKS];
    int loops;
} X2SndPlayer;

typedef struct X2SndQueued {
    uint8_t unit;
    uint32_t message;
} X2SndQueued;

typedef struct X2SndState {
    ZaBank *bank;
    ZaDevice *device;
    ZmemScope *scope;
    bool owns_bank;
    bool suspended;
    bool stereo;

    X2SndBankSlot slots[X2_SND_BANK_SLOTS];
    X2SndUnit units[X2_SND_UNITS];
    X2SndVoice voices[X2_SND_VOICES];
    uint32_t voice_age;
    uint32_t next_note_id;
    uint32_t reverb_send[ZA_CORES];
    X2SndEffect effects[ZA_CORES];

    X2SndSequence sequences[X2_SND_SEQUENCES];
    X2SndPlayer players[X2_SND_PLAYERS];

    X2SndQueued queue[X2_SND_BATCH_MESSAGES];
    int queue_count;
} X2SndState;

extern X2SndState x2_snd;

void x2_snd_lock(void);
void x2_snd_unlock(void);

/* Applies one MIDI message to a unit. player is the sequence player that sends it, or -1. The
 * caller holds the lock. */
void x2_snd_dispatch(int unit, int status, int data1, int data2, int player);
/* Fast-releases all voices of a player (on stop/pause). The caller holds the lock. */
void x2_snd_release_player(int player);
/* Normal-releases held non-one-shot voices of a player (at sequence loop jump). The caller holds the lock. */
void x2_snd_release_player_looping(int player);
/* Advances every sequence player by frames output frames. The caller holds the lock. */
void x2_snd_sequences_tick(int frames);
/* Frees every sequence. */
void x2_snd_sequences_shutdown(void);
/* Frees every bank slot. */
void x2_snd_banks_shutdown(void);
/* Stops and gives back both stream players and collects their reads. */
void x2_snd_streams_shutdown(void);
/* Collects the reads of the stream players. */
void x2_snd_streams_update(void);

/* Opens a file of the game's file system with the lookup rules of the game's file layer: a leading
 * "data\" is dropped, '/' is read as '\', and a name that begins with '\' is taken as it is
 * without that character. Null when the file does not exist. */
ZfsFile *x2_snd_open_file(const char *path);
/* Reads a whole file into memory of the sound system's scope. Null when the file is missing or
 * cannot be read. Free the result with zmem_free. */
void *x2_snd_read_file(const char *path, size_t *size);

/* Little- and big-endian reads. */
static inline uint16_t x2_snd_le16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static inline uint32_t x2_snd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint16_t x2_snd_be16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}
static inline uint32_t x2_snd_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

#endif
