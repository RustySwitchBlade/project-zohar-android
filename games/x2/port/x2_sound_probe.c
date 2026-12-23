/* The sound probe of the port, see x2_sound_probe.h. */
#include "x2_sound_probe.h"

#include "x2_sound_internal.h"

#include "main/game_movie.h"
#include "main/res_get_path.h"
#include "main/se_bank_load.h"
#include "main/sound_driver.h"
#include "main/xgl_thread.h"
#include "zohar/zlog.h"
#include "zohar/zrt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The bank slot of the first map bank: where a probe effect bank goes unless the argument says. */
#define PROBE_SLOT 3
#define PROBE_BANK_SLOTS 22 /* size of x2_seBankAddressTable */
/* The sweep: frames each effect and each song is given by default. */
#define SWEEP_EFFECT_FRAMES 45
#define SWEEP_MUSIC_FRAMES 300
/* The game's song start (seBgmNameSet): start mode 2 and the bank address of the songs. */
#define SONG_START 0x20001
#define SONG_BANK_ADDRESS 0x19000
/* The most notes of a bank: the keys of a program. */
#define NOTE_COUNT 128
#define PROBE_SETTLE_FRAMES 8
#define MAX_NAMES 64
#define NAME_SIZE 64

extern int x2_seBankAddressTable[];

typedef enum ProbeKind {
    PROBE_NONE,
    PROBE_EFFECT,
    PROBE_MUSIC,
    PROBE_STREAM,
    PROBE_MOVIE,
    PROBE_SWEEP_EFFECT,
    PROBE_SWEEP_MUSIC
} ProbeKind;

static struct {
    ProbeKind kind;
    char name[NAME_SIZE];
    int slot;
    int note;
    int repeat;
    int volume;
    int frames;
    char names[MAX_NAMES][NAME_SIZE];
    int slots[MAX_NAMES];
    int name_count;
} probe;

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x2.sound_probe");
    return channel;
}

static int number(const char *text, int *out) {
    char *end = 0;
    long value;

    if (!text || !*text)
        return 0;
    value = strtol(text, &end, 0);
    if (*end != 0 || value < 0 || value > 0x7FFFFFF)
        return 0;
    *out = (int)value;
    return 1;
}

/* Splits text at commas into at most count fields (the text is changed). Returns the number. */
static int split(char *text, char **fields, int count) {
    int n = 0;

    while (n < count) {
        fields[n++] = text;
        text = strchr(text, ',');
        if (!text)
            break;
        *text++ = 0;
    }
    return n;
}

/* NAME or NAME@SLOT. Returns 0 for a bad one. */
static int bank_name(const char *text, char *name, int *slot) {
    const char *at = strchr(text, '@');
    size_t length = at ? (size_t)(at - text) : strlen(text);

    *slot = PROBE_SLOT;
    if (length == 0 || length >= NAME_SIZE)
        return 0;
    memcpy(name, text, length);
    name[length] = 0;
    return !at || (number(at + 1, slot) && *slot >= 1 && *slot < PROBE_BANK_SLOTS);
}

/* Reads NAME+NAME... into the probe's name list. */
static int read_names(char *text, int effect) {
    char *next;

    probe.name_count = 0;
    for (; text; text = next) {
        next = strchr(text, '+');
        if (next)
            *next++ = 0;
        if (probe.name_count >= MAX_NAMES)
            return 0;
        if (effect) {
            if (!bank_name(text, probe.names[probe.name_count], &probe.slots[probe.name_count]))
                return 0;
        } else {
            if (strlen(text) == 0 || strlen(text) >= NAME_SIZE)
                return 0;
            strcpy(probe.names[probe.name_count], text);
        }
        probe.name_count++;
    }
    return probe.name_count > 0;
}

int x2_sound_probe_read(const char *spec) {
    char copy[512];
    char *f[5];
    int n, i;

    memset(&probe, 0, sizeof(probe));
    probe.volume = SOUND_LEVEL_MAX;
    if (strlen(spec) < sizeof(copy)) {
        strcpy(copy, spec);
        n = split(copy, f, 5);
        if (n >= 3 && strcmp(f[0], "effect") == 0) {
            probe.kind = PROBE_EFFECT;
            if (!bank_name(f[1], probe.name, &probe.slot) || !number(f[2], &probe.note) || probe.note >= NOTE_COUNT ||
                (n >= 4 && !number(f[3], &probe.repeat)))
                probe.kind = PROBE_NONE;
        } else if (n >= 2 && strcmp(f[0], "music") == 0) {
            probe.kind = PROBE_MUSIC;
            if (strlen(f[1]) == 0 || strlen(f[1]) >= NAME_SIZE)
                probe.kind = PROBE_NONE;
            else
                strcpy(probe.name, f[1]);
            for (i = 2; i < n; i++) {
                if (strncmp(f[i], "volume=", 7) != 0 || !number(f[i] + 7, &probe.volume) ||
                    probe.volume > SOUND_LEVEL_MAX)
                    probe.kind = PROBE_NONE;
            }
        } else if (n == 2 && strcmp(f[0], "stream") == 0 && strlen(f[1]) > 0 && strlen(f[1]) < NAME_SIZE) {
            probe.kind = PROBE_STREAM;
            strcpy(probe.name, f[1]);
        } else if (n == 2 && strcmp(f[0], "movie") == 0 && strlen(f[1]) > 0 && strlen(f[1]) < NAME_SIZE) {
            probe.kind = PROBE_MOVIE;
            strcpy(probe.name, f[1]);
        } else if (n >= 3 && strcmp(f[0], "sweep") == 0 && (strcmp(f[1], "effect") == 0 || strcmp(f[1], "music") == 0)) {
            int effect = strcmp(f[1], "effect") == 0;

            probe.kind = effect ? PROBE_SWEEP_EFFECT : PROBE_SWEEP_MUSIC;
            probe.frames = effect ? SWEEP_EFFECT_FRAMES : SWEEP_MUSIC_FRAMES;
            if (!read_names(f[2], effect) || (n >= 4 && (!number(f[3], &probe.frames) || probe.frames == 0)))
                probe.kind = PROBE_NONE;
        }
    }
    if (probe.kind == PROBE_NONE) {
        zlog_write(log_channel(), ZLOG_WARN,
                   "the game argument 'sound=%s' is not sound=effect,BANK[@SLOT],NOTE[,REPEAT] | music,NAME[,volume=N] "
                   "| stream,NAME | movie,NAME | sweep,effect,BANK[@SLOT]+BANK...[,FRAMES] | sweep,music,NAME+NAME...[,FRAMES], ignored",
                   spec);
        return 0;
    }
    zlog_write(log_channel(), ZLOG_INFO, "the session plays the sound probe '%s' in place of the title", spec);
    return 1;
}

int x2_sound_probe_asked(void) {
    return probe.kind != PROBE_NONE;
}

static void sleep_frames(int frames) {
    while (frames-- > 0)
        x2_xglSleep();
}

int x2_sound_probe_notes(int slot, int *notes, int count) {
    const X2SndBankSlot *bank;
    int note, found = 0;

    if (slot < 0 || slot >= X2_SND_BANK_SLOTS)
        return 0;
    bank = &x2_snd.slots[slot];
    if (!bank->has_samples || !bank->has_project || bank->program_count < 1)
        return 0;
    for (note = 0; note < NOTE_COUNT; note++) {
        const unsigned key = bank->programs[0].note_map[note];

        if (key == X2_SND_NOTE_SILENT || key >= (unsigned)bank->key_count)
            continue;
        if (notes && found < count)
            notes[found] = note;
        found++;
    }
    return found;
}

/* Loads the bank as the game's map bank load does: into its slot, at the slot's address. */
static int load_bank(const char *name, int slot) {
    int size;

    if (slot < 0 || slot >= PROBE_BANK_SLOTS) {
        zlog_write(log_channel(), ZLOG_WARN, "sound probe: slot %d is out of range", slot);
        return 0;
    }
    size = x2_seBankLoad(slot, name, x2_seBankAddressTable[slot]);
    if (size <= 0) {
        zlog_write(log_channel(), ZLOG_WARN, "sound probe: the bank '%s' did not load into slot %d (%d)", name, slot,
                   size);
        return 0;
    }
    return 1;
}

/* Voices that play from a bank slot now. */
static int voices_of(int slot) {
    int voice, count = 0;

    for (voice = 0; voice < X2_SND_VOICES; voice++) {
        if (x2_snd.voices[voice].used && x2_snd.voices[voice].slot == slot)
            count++;
    }
    return count;
}

static int peak_since(ZaBank *bank) {
    int left = 0, right = 0;

    if (!bank)
        return 0;
    za_bank_take_peak(bank, &left, &right);
    return left > right ? left : right;
}

/* Starts the voice of slot and note as the game's voice calls do (the queue is flushed by the
 * frame). */
static void start_voice(int slot, int note) {
    x2_seVoiceStartDefault((slot << 24) | note);
}

static void play_effect(void) {
    int frame = 0;

    if (!load_bank(probe.name, probe.slot))
        return;
    sleep_frames(2);
    start_voice(probe.slot, probe.note);
    sleep_frames(2);
    zlog_write(log_channel(), ZLOG_INFO, "sound probe: effect %s slot %d note %d, %d voices", probe.name, probe.slot,
               probe.note, voices_of(probe.slot));
    for (;;) {
        x2_xglSleep();
        frame++;
        if (probe.repeat > 0 && frame % probe.repeat == 0)
            start_voice(probe.slot, probe.note);
    }
}

static void start_song(const char *name, int volume) {
    x2_seBgmPlay(SONG_START, name, SONG_BANK_ADDRESS);
    x2_seVolumeSet(volume, 0);
}

static void play_stream(void) {
    x2_adxSetSlotFile(0, probe.name);
    x2_soundSlotSetVolume(0, -1, 0);
    sleep_frames(2);
    zlog_write(log_channel(), ZLOG_INFO, "sound probe: stream %s, state %d", probe.name, x2_soundSlotStatus(0));
}

static void sweep_effect(void) {
    int bank, note;
    ZaBank *za = x2_snd_bank();

    for (bank = 0; bank < probe.name_count; bank++) {
        int notes[NOTE_COUNT];
        int count, i;
        const int slot = probe.slots[bank];

        if (!load_bank(probe.names[bank], slot))
            continue;
        sleep_frames(2);
        count = x2_sound_probe_notes(slot, notes, NOTE_COUNT);
        zlog_write(log_channel(), ZLOG_INFO, "sound probe: bank %s slot %d has %d notes", probe.names[bank], slot,
                   count);
        for (i = 0; i < count; i++) {
            const X2SndKey *key;
            int peak = 0, frame, voices;

            note = notes[i];
            key = &x2_snd.slots[slot].keys[x2_snd.slots[slot].programs[0].note_map[note]];
            peak_since(za);
            start_voice(slot, note);
            sleep_frames(2);
            voices = voices_of(slot);
            for (frame = 2; frame < probe.frames; frame++) {
                const int p = peak_since(za);

                if (p > peak)
                    peak = p;
                x2_xglSleep();
            }
            zlog_write(log_channel(), ZLOG_INFO,
                       "sound probe: sweep effect %s slot %d note %d: samples %d+%d, %d voices, peak %d", probe.names[bank],
                       slot, note, key->layer[0].sample, key->layer[1].sample, voices, peak);
            x2_snd_all_sound_off();
            sleep_frames(PROBE_SETTLE_FRAMES);
        }
    }
    zlog_write(log_channel(), ZLOG_INFO, "sound probe: the sweep is done");
}

static void sweep_music(void) {
    int i;
    ZaBank *za = x2_snd_bank();

    for (i = 0; i < probe.name_count; i++) {
        int frame, peak = 0, playing;

        peak_since(za);
        start_song(probe.names[i], SOUND_LEVEL_MAX);
        for (frame = 0; frame < probe.frames; frame++) {
            const int p = peak_since(za);

            if (p > peak)
                peak = p;
            x2_xglSleep();
        }
        playing = x2_snd_sequence_playing(1);
        zlog_write(log_channel(), ZLOG_INFO, "sound probe: sweep music %s: %s, peak %d", probe.names[i],
                   playing ? "playing" : "ended", peak);
        x2_seBgmStop();
        sleep_frames(PROBE_SETTLE_FRAMES);
    }
    zlog_write(log_channel(), ZLOG_INFO, "sound probe: the sweep is done");
}

int x2_sound_probe_run(void) {
    if (probe.kind == PROBE_NONE)
        return 0;
    sleep_frames(2);
    switch (probe.kind) {
    case PROBE_EFFECT: play_effect(); break;
    case PROBE_MUSIC:
        start_song(probe.name, probe.volume);
        sleep_frames(2);
        zlog_write(log_channel(), ZLOG_INFO, "sound probe: music %s, volume %d", probe.name, probe.volume);
        break;
    case PROBE_STREAM: play_stream(); break;
    case PROBE_MOVIE:
        zlog_write(log_channel(), ZLOG_INFO, "sound probe: movie %s", probe.name);
        /* The movie scene takes its work memory from the resource area, which the logos and the title
         * set up when the probe does not run in their place: the developers' test programs set it
         * up the same way. */
        x2_GameResourceInit(x2_GameResourceArea(), GAME_RES_AREA_SIZE);
        {
            const uint64_t start = zrt_clock_frame_count();

            x2_GameMpeg2Play(probe.name);
            zlog_write(log_channel(), ZLOG_INFO, "sound probe: the movie %s ended after %llu frames", probe.name,
                       (unsigned long long)(zrt_clock_frame_count() - start));
        }
        break;
    case PROBE_SWEEP_EFFECT: sweep_effect(); break;
    case PROBE_SWEEP_MUSIC: sweep_music(); break;
    default: break;
    }
    for (;;)
        x2_xglSleep();
}
