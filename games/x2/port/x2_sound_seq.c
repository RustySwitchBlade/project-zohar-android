/* Sequences of the sound driver (x2_sound.h): Standard MIDI Files played on a unit.
 *
 * The songs are format 0 with 480 ticks per quarter note (formats/sound.md); format 1 is read too,
 * its tracks merged by time. Time runs in output frames: every tick of the driver adds its frames,
 * and a MIDI tick at tempo T (microseconds per quarter note) and division D takes
 * T * 48000 / (D * 10^6) frames, counted in integers so that no rounding builds up.
 *
 * Loops. Every looping song marks its loop with control change 99: value 0 where the loop starts
 * and value 1 where it ends, next to the texts "loop start" and "loop end". A repeating player
 * keeps the place of every track at the start mark and goes back there at the end mark, releasing
 * held non-one-shot notes with their normal release envelope while letting one-shot voices ring
 * out. The two values also reach the channel as NRPN MSB (0 and 1), disarming any preceding FX
 * NRPN (MSB 2 or 3) before later Data Entry messages. A song without marks plays once. */
#include "x2_sound_internal.h"

#include "zohar/zlog.h"

#include <string.h>

#define SMF_HEADER_BYTES 14
#define CHUNK_HEADER_BYTES 8
#define TEMPO_DEFAULT 500000u
#define CC_LOOP_MARK 99
#define LOOP_MARK_START 0
#define LOOP_MARK_END 1
#define META_END_OF_TRACK 0x2F
#define META_TEMPO 0x51

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x2.sound");
    return channel;
}

static bool player_valid(int player) {
    return player >= 0 && player < X2_SND_PLAYERS;
}

static int sequence_find(int id) {
    int i;

    for (i = 0; i < X2_SND_SEQUENCES; i++) {
        if (x2_snd.sequences[i].used && x2_snd.sequences[i].id == id)
            return i;
    }
    return -1;
}

/* ---- Reading events ---- */

/* Reads a variable-length number. Returns false past the end. */
static bool read_number(const uint8_t *data, uint32_t end, uint32_t *position, uint32_t *value) {
    uint32_t result = 0;
    int i;

    for (i = 0; i < 4; i++) {
        uint8_t byte;

        if (*position >= end)
            return false;
        byte = data[(*position)++];
        result = (result << 7) | (byte & 0x7F);
        if (!(byte & 0x80)) {
            *value = result;
            return true;
        }
    }
    return false;
}

/* Reads the delta time before the next event of a track. */
static void track_next(const X2SndSequence *seq, int track, X2SndTrackCursor *cursor) {
    uint32_t delta;

    if (cursor->done)
        return;
    if (!read_number(seq->data, seq->track_end[track], &cursor->position, &delta)) {
        cursor->done = true;
        return;
    }
    cursor->next_tick += delta;
}

static void player_end(int index) {
    X2SndPlayer *p = &x2_snd.players[index];

    x2_snd_release_player(index);
    p->active = false;
}

/* Plays the next event of a track. */
static void track_event(int index, int track) {
    X2SndPlayer *p = &x2_snd.players[index];
    const X2SndSequence *seq = &x2_snd.sequences[p->sequence];
    X2SndTrackCursor *cursor = &p->tracks[track];
    const uint8_t *data = seq->data;
    uint32_t end = seq->track_end[track];
    uint8_t status;
    int data1;
    int data2 = 0;

    if (cursor->position >= end) {
        cursor->done = true;
        return;
    }
    status = data[cursor->position];
    if (status & 0x80) {
        cursor->position++;
    } else {
        status = cursor->running;
        if (!(status & 0x80)) {
            cursor->done = true; /* data without a status */
            return;
        }
    }

    if (status == 0xFF) {
        uint32_t length;
        uint8_t type;

        if (cursor->position >= end) {
            cursor->done = true;
            return;
        }
        type = data[cursor->position++];
        if (!read_number(data, end, &cursor->position, &length) || cursor->position + length > end) {
            cursor->done = true;
            return;
        }
        if (type == META_END_OF_TRACK) {
            cursor->done = true;
            return;
        }
        if (type == META_TEMPO && length == 3) {
            const uint8_t *t = data + cursor->position;
            uint32_t tempo = ((uint32_t)t[0] << 16) | ((uint32_t)t[1] << 8) | t[2];

            if (tempo != 0)
                p->tempo = tempo;
        }
        cursor->position += length;
        track_next(seq, track, cursor);
        return;
    }
    if (status == 0xF0 || status == 0xF7) {
        uint32_t length;

        if (!read_number(data, end, &cursor->position, &length) || cursor->position + length > end) {
            cursor->done = true;
            return;
        }
        cursor->position += length;
        track_next(seq, track, cursor);
        return;
    }
    if (status >= 0xF0) {
        cursor->done = true; /* no other system message belongs in a file */
        return;
    }

    cursor->running = status;
    if (cursor->position >= end) {
        cursor->done = true;
        return;
    }
    data1 = data[cursor->position++] & 0x7F;
    if ((status & 0xF0) != 0xC0 && (status & 0xF0) != 0xD0) {
        if (cursor->position >= end) {
            cursor->done = true;
            return;
        }
        data2 = data[cursor->position++] & 0x7F;
    }
    track_next(seq, track, cursor);

    if ((status & 0xF0) == 0xB0 && data1 == CC_LOOP_MARK && (data2 == LOOP_MARK_START || data2 == LOOP_MARK_END)) {
        /* CC 99 is also NRPN MSB: dispatch it so a preceding FX NRPN (e.g. 012_lasdan.mid's FX1
         * feedback 3/19) does not stay armed across a subsequent Data Entry reset. */
        x2_snd_dispatch(p->unit, status, data1, data2, index);
        if (!p->repeat)
            return;
        if (data2 == LOOP_MARK_START) {
            /* Every track is at its next event: this is the place to come back to. */
            memcpy(p->loop_tracks, p->tracks, sizeof(p->tracks));
            p->loop_tick = p->tick;
            p->loop_tempo = p->tempo;
            p->has_loop = true;
        } else if (p->has_loop && p->loop_tick != p->tick) {
            x2_snd_release_player_looping(index);
            memcpy(p->tracks, p->loop_tracks, sizeof(p->tracks));
            p->tick = p->loop_tick;
            p->tempo = p->loop_tempo;
            p->loops++;
        }
        return;
    }
    x2_snd_dispatch(p->unit, status, data1, data2, index);
}

/* Plays every event that is due at the player's tick. */
static void player_events(int index) {
    X2SndPlayer *p = &x2_snd.players[index];
    const X2SndSequence *seq = &x2_snd.sequences[p->sequence];

    for (;;) {
        int next = -1;
        int track;

        for (track = 0; track < seq->track_count; track++) {
            const X2SndTrackCursor *c = &p->tracks[track];

            if (!c->done && (next < 0 || c->next_tick < p->tracks[next].next_tick))
                next = track;
        }
        if (next < 0) {
            /* Natural end of track: release any held looping notes gently while letting
             * one-shots and already-releasing tails decay naturally. */
            x2_snd_release_player_looping(index);
            p->active = false;
            return;
        }
        if (p->tracks[next].next_tick > p->tick)
            return;
        track_event(index, next);
        if (!p->active)
            return;
    }
}

void x2_snd_sequences_tick(int frames) {
    int index;

    for (index = 0; index < X2_SND_PLAYERS; index++) {
        X2SndPlayer *p = &x2_snd.players[index];
        const X2SndSequence *seq;

        if (!p->active || p->paused)
            continue;
        seq = &x2_snd.sequences[p->sequence];
        p->time += (uint64_t)frames * seq->division * 1000000u;
        for (;;) {
            uint64_t tick_cost;

            player_events(index);
            if (!p->active)
                break;
            tick_cost = (uint64_t)p->tempo * ZA_OUTPUT_RATE;
            if (p->time < tick_cost)
                break;
            p->time -= tick_cost;
            p->tick++;
        }
    }
}

/* ---- Loading ---- */

/* The bytes a file states for itself: the header chunk and as many chunks as it has tracks. */
static size_t smf_size(const uint8_t *data) {
    size_t position = CHUNK_HEADER_BYTES + x2_snd_be32(data + 4);
    int tracks = x2_snd_be16(data + 10);
    int i;

    for (i = 0; i < tracks; i++)
        position += CHUNK_HEADER_BYTES + x2_snd_be32(data + position + 4);
    return position;
}

void x2_snd_sequence_free(int id) {
    int index;
    int player;
    uint8_t *data;

    x2_snd_lock();
    index = sequence_find(id);
    if (index < 0) {
        x2_snd_unlock();
        return;
    }
    for (player = 0; player < X2_SND_PLAYERS; player++) {
        if (x2_snd.players[player].active && x2_snd.players[player].sequence == index)
            player_end(player);
        if (x2_snd.players[player].sequence == index)
            x2_snd.players[player].paused = false;
    }
    data = x2_snd.sequences[index].data;
    memset(&x2_snd.sequences[index], 0, sizeof(x2_snd.sequences[index]));
    x2_snd_unlock();
    if (data != NULL)
        zmem_free(data);
}

int x2_snd_sequence_load(int id, const void *smf, size_t size) {
    const uint8_t *source = smf;
    X2SndSequence *seq;
    uint8_t *copy;
    size_t position;
    uint16_t division;
    int index;
    int i;

    if (smf == NULL || x2_snd.scope == NULL)
        return Z_ERROR_INVALID_ARGUMENT;
    if ((size != 0 && size < SMF_HEADER_BYTES) || memcmp(source, "MThd", 4) != 0 || x2_snd_be32(source + 4) < 6)
        return Z_ERROR_FORMAT;
    division = x2_snd_be16(source + 12);
    if (division == 0 || (division & 0x8000)) {
        zlog_write(log_channel(), ZLOG_ERROR, "a MIDI file with time code division is not supported");
        return Z_ERROR_UNSUPPORTED;
    }
    if (size == 0)
        size = smf_size(source);
    x2_snd_sequence_free(id);

    copy = zmem_alloc(x2_snd.scope, size, 16, "sequence");
    if (copy == NULL)
        return Z_ERROR_OUT_OF_MEMORY;
    memcpy(copy, source, size);

    x2_snd_lock();
    index = -1;
    for (i = 0; i < X2_SND_SEQUENCES; i++) {
        if (!x2_snd.sequences[i].used) {
            index = i;
            break;
        }
    }
    if (index < 0) {
        x2_snd_unlock();
        zmem_free(copy);
        zlog_write(log_channel(), ZLOG_ERROR, "more than %d sequences are loaded", X2_SND_SEQUENCES);
        return Z_ERROR_RANGE;
    }
    seq = &x2_snd.sequences[index];
    memset(seq, 0, sizeof(*seq));
    seq->id = id;
    seq->data = copy;
    seq->size = size;
    seq->division = division;
    position = CHUNK_HEADER_BYTES + x2_snd_be32(copy + 4);
    while (position + CHUNK_HEADER_BYTES <= size && seq->track_count < X2_SND_SEQUENCE_TRACKS) {
        uint32_t length = x2_snd_be32(copy + position + 4);
        size_t body = position + CHUNK_HEADER_BYTES;

        if (body + length > size)
            length = (uint32_t)(size - body);
        if (memcmp(copy + position, "MTrk", 4) == 0) {
            seq->track_start[seq->track_count] = (uint32_t)body;
            seq->track_end[seq->track_count] = (uint32_t)(body + length);
            seq->track_count++;
        }
        position = body + length;
    }
    seq->used = true;
    x2_snd_unlock();
    return Z_OK;
}

int x2_snd_sequence_load_file(int id, const char *path) {
    size_t size;
    void *data = x2_snd_read_file(path, &size);
    int result;

    if (data == NULL)
        return Z_ERROR_NOT_FOUND;
    result = x2_snd_sequence_load(id, data, size);
    zmem_free(data);
    return result;
}

void x2_snd_sequences_shutdown(void) {
    int i;

    for (i = 0; i < X2_SND_SEQUENCES; i++) {
        if (x2_snd.sequences[i].used)
            x2_snd_sequence_free(x2_snd.sequences[i].id);
    }
}

/* ---- Players ---- */

int x2_snd_sequence_play(int unit, int id, int player, int repeat) {
    X2SndPlayer *p;
    const X2SndSequence *seq;
    int index;
    int track;

    if (!player_valid(player) || unit < 0 || unit >= X2_SND_UNITS)
        return Z_ERROR_INVALID_ARGUMENT;
    x2_snd_lock();
    index = sequence_find(id);
    if (index < 0) {
        x2_snd_unlock();
        return Z_ERROR_NOT_FOUND;
    }
    p = &x2_snd.players[player];
    if (p->active)
        player_end(player);
    seq = &x2_snd.sequences[index];
    memset(p, 0, sizeof(*p));
    p->active = true;
    p->repeat = repeat != 0;
    p->unit = unit;
    p->sequence = index;
    p->tempo = TEMPO_DEFAULT;
    for (track = 0; track < seq->track_count; track++) {
        p->tracks[track].position = seq->track_start[track];
        track_next(seq, track, &p->tracks[track]);
    }
    x2_snd_unlock();
    return Z_OK;
}

void x2_snd_sequence_stop(int unit, int player) {
    if (!player_valid(player))
        return;
    x2_snd_lock();
    if (x2_snd.players[player].active && x2_snd.players[player].unit == unit)
        player_end(player);
    x2_snd_unlock();
}

void x2_snd_sequence_stop_all(void) {
    int player;

    x2_snd_lock();
    for (player = 0; player < X2_SND_PLAYERS; player++) {
        if (x2_snd.players[player].active)
            player_end(player);
    }
    x2_snd_unlock();
}

void x2_snd_sequence_pause(int player, int pause) {
    if (!player_valid(player))
        return;
    x2_snd_lock();
    x2_snd.players[player].paused = pause != 0;
    if (pause != 0)
        x2_snd_release_player(player);
    x2_snd_unlock();
}

int x2_snd_sequence_playing(int player) {
    int result;

    if (!player_valid(player))
        return 0;
    x2_snd_lock();
    result = x2_snd.players[player].active;
    x2_snd_unlock();
    return result;
}

int x2_snd_sequence_loops(int player) {
    int result;

    if (!player_valid(player))
        return 0;
    x2_snd_lock();
    result = x2_snd.players[player].loops;
    x2_snd_unlock();
    return result;
}
