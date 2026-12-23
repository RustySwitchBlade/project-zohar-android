#include "ssd/ssd_strm.h"
#include "ssd/ssd_pcm.h"
#include "ssd/ssd_vag.h"
#include "x1_original_defect.h"
#include "zohar/zlog.h"

/* SsdStreamWork.mode */
#define RSSD_STREAM_MODE_NONE 0
#define RSSD_STREAM_MODE_PCM 1
#define RSSD_STREAM_MODE_VAG_MONO 2
#define RSSD_STREAM_MODE_VAG_STEREO 3

/* Empty polls after the last queued block before a channel reports "finished". */
#define RSSD_STREAM_DRAIN_COUNT 2

/* Stereo VAG data arrives as interleaved 1024-byte blocks, left then right. */
#define RSSD_VAG_INTERLEAVE_SIZE 1024

/* A ring of capacity slots of block_size bytes. Each slot remembers the size it was given. */
typedef struct RingBuffer {
    int capacity;
    int count;
    int input;
    int output;
    int block_size;
    int *sizes;
    unsigned char *data;
} RingBuffer;

typedef struct StreamChannel {
    short format;
    unsigned char active;
    unsigned char drain_count;
    int chunk_size;
    RingBuffer *ring;
} StreamChannel;

/* The streams the game feeds: the ring buffers between the game and the driver's stream
 * callbacks, one for the PCM stream or one per VAG channel. */
typedef struct SsdStreamWork {
    short initialized;
    unsigned char mode;
    unsigned char channel_count;
    int chunk_size;
    StreamChannel pcm;
    StreamChannel vag[SSD_EE_VAG_CHANNEL_MAX];
    /* Channels whose data ran out since the game last asked, one bit per channel. */
    int finished;
} SsdStreamWork;

/* Defined in ssd_vag.c with these parameters. */
void x1_ssd_SsdSetVagStreamDataStereo(const void *source);

void x1_SsdEEVagStreamCallbackStereo(void *argument);
void x1_SsdEEVagStreamCallbackMono(void *argument);
void x1_SsdEEPcmStreamCallback(void *argument);

SsdStreamWork x1_ssd_RssdStrWork;

/*
 * The calls below check that the stream they act on is there. The original checked only that
 * a stream was initialised: a call for the other kind of stream, for a channel the stream does
 * not have, without data, or on a stream whose rings the allocator refused, read the rings
 * through a null or stray pointer of the sound processor's memory. The port reports such a
 * call once through the fault channel and does nothing.
 */
#define STREAM_GUARD(what)                                                                                             \
    do {                                                                                                               \
        static int reported;                                                                                           \
                                                                                                                       \
        if (!reported) {                                                                                               \
            reported = 1;                                                                                              \
            X1_ORIGINAL_DEFECT(B11, what);                                                                             \
        }                                                                                                              \
    } while (0)

/* Allocates a ring of capacity slots of blockSize bytes each. Returns 0 when memory is short. */
static RingBuffer *InitRingBuffer(int blockSize, int capacity) {
    RingBuffer *ring = 0;

    /* The original asked for capacity * (blockSize + 8) + 16 bytes in one block: a ring without
     * slots or with empty slots was made, a negative size was refused. */
    if (blockSize >= 0 && capacity >= 0)
        ring = x1_sound_hw_alloc(sizeof(RingBuffer));
    if (ring) {
        ring->sizes = x1_sound_hw_alloc(capacity > 0 ? (unsigned int)capacity * sizeof(int) : 1u);
        ring->data = x1_sound_hw_alloc(capacity > 0 && blockSize > 0 ? (unsigned int)capacity * (unsigned int)blockSize : 1u);
    }
    if (!ring || !ring->sizes || !ring->data) {
        printf("Rssd lack of memory  ring buffer !\n");
        if (ring) {
            x1_sound_hw_free(ring->sizes);
            x1_sound_hw_free(ring->data);
            x1_sound_hw_free(ring);
        }
        return 0;
    }
    ring->capacity = capacity;
    ring->count = 0;
    ring->input = 0;
    ring->output = 0;
    ring->block_size = blockSize;
    return ring;
}

static void DisposeRingBuffer(RingBuffer *ring) {
    if (ring) {
        x1_sound_hw_free(ring->sizes);
        x1_sound_hw_free(ring->data);
        x1_sound_hw_free(ring);
    }
}

/* Returns the data pointer of the next free slot, or 0 when the ring is full. */
static unsigned char *GetRingInBufferPtr(RingBuffer *ring) {
    if (ring->count == ring->capacity)
        return 0;
    return ring->data + ring->input * ring->block_size;
}

/* Records size in the next free slot and advances the input index. */
static void IncRingInBufferPtr(RingBuffer *ring, int size) {
    int input = ring->input;

    ring->sizes[input] = size;
    if (++input >= ring->capacity)
        input = 0;
    ring->input = input;
    ring->count++;
}

/* Copies size bytes from source into the next free slot. Returns 0 when the ring is full, else 1. */
static int InRingBuffer(RingBuffer *ring, const void *source, int size) {
    unsigned char *slot = GetRingInBufferPtr(ring);

    if (!slot)
        return 0;
    /* A slot holds block_size bytes. */
    memcpy(slot, source, (size_t)(size < ring->block_size ? size : ring->block_size));
    IncRingInBufferPtr(ring, size);
    return 1;
}

/* Removes the oldest slot: returns its data and stores its size in *size, or returns 0 when the ring is empty. */
static void *OutRingBuffer(RingBuffer *ring, int *size) {
    int output;
    void *data;

    if (!ring->count)
        return 0;
    output = ring->output;
    *size = ring->sizes[output];
    data = ring->data + output * ring->block_size;
    if (++output >= ring->capacity)
        output = 0;
    ring->output = output;
    ring->count--;
    return data;
}

static void ClearRingBuffer(RingBuffer *ring) {
    ring->count = 0;
    ring->input = 0;
    ring->output = 0;
}

static void InitStreamChannel(StreamChannel *channel, int chunk_size, int slots) {
    channel->ring = InitRingBuffer(chunk_size, slots);
    channel->chunk_size = chunk_size;
    channel->format = slots;
    channel->active = 0;
    channel->drain_count = 0;
}

/* Creates the PCM ring buffer and starts the driver's PCM stream, once. */
void x1_SsdInitEEPcmStream(int chunk_size, int slots) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;

    if (!work->initialized) {
        InitStreamChannel(&work->pcm, chunk_size, slots);
        if (!work->pcm.ring) {
            STREAM_GUARD("SsdInitEEPcmStream: the stream starts without its ring buffer");
            return;
        }
        work->initialized = 1;
        work->mode = RSSD_STREAM_MODE_PCM;
        work->chunk_size = chunk_size;
        work->finished = 0;
        x1_ssd_SsdInitPcmStream(chunk_size, x1_SsdEEPcmStreamCallback, &work->pcm);
    }
}

/* Stops the PCM stream and frees its ring buffer. */
void x1_SsdDisposeEEPcmStream(void) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;

    if (work->initialized && work->mode == RSSD_STREAM_MODE_PCM) {
        x1_ssd_SsdDisposePcmStream();
        DisposeRingBuffer(work->pcm.ring);
        work->pcm.ring = 0;
        work->initialized = 0;
        work->mode = RSSD_STREAM_MODE_NONE;
    }
}

/* Queues as many whole chunks of the data as the PCM ring accepts, and returns their count. */
int x1_SsdSetEEPcmStreamData(const void *source, int size) {
    const unsigned char *data = source;
    int left = size;
    int chunk_size = x1_ssd_RssdStrWork.pcm.chunk_size;
    int count = 0;

    if (!x1_ssd_RssdStrWork.initialized)
        return 0;
    if (x1_ssd_RssdStrWork.mode != RSSD_STREAM_MODE_PCM) {
        STREAM_GUARD("SsdSetEEPcmStreamData: no PCM stream");
        return 0;
    }
    x1_sound_hw_lock();
    while (left > 0) {
        if (!InRingBuffer(x1_ssd_RssdStrWork.pcm.ring, data, chunk_size))
            break;
        left -= chunk_size;
        data += chunk_size;
        count++;
    }
    if (count) {
        x1_ssd_RssdStrWork.pcm.active = 1;
        x1_ssd_RssdStrWork.pcm.drain_count = RSSD_STREAM_DRAIN_COUNT;
    }
    x1_sound_hw_unlock();
    return count;
}

/* Returns the PCM stream status with the free ring slots from bit 8 up, or -1 when not initialized. */
int x1_SsdGetEEPcmStreamStatus(void) {
    if (!x1_ssd_RssdStrWork.initialized)
        return -1;
    if (x1_ssd_RssdStrWork.mode != RSSD_STREAM_MODE_PCM) {
        STREAM_GUARD("SsdGetEEPcmStreamStatus: no PCM stream");
        return -1;
    }
    {
        int status;

        x1_sound_hw_lock();
        status = x1_ssd_SsdGetPcmStreamStatus() |
                 ((x1_ssd_RssdStrWork.pcm.ring->capacity - x1_ssd_RssdStrWork.pcm.ring->count)
                  << SSD_EE_STREAM_STATUS_FREE_SHIFT);
        x1_sound_hw_unlock();
        return status;
    }
}

/*
 * Feeds the next PCM block to the driver's stream. After the drain count of empty polls,
 * it reports the stream as finished. Runs inside the mix.
 */
void x1_SsdEEPcmStreamCallback(void *argument) {
    StreamChannel *channel = argument;
    int size;
    int drain_count;
    void *data = OutRingBuffer(channel->ring, &size);

    x1_ssd_SsdSetPcmStreamData(data);
    drain_count = channel->drain_count;
    if (!data && drain_count) {
        int remaining = drain_count - 1;

        channel->drain_count = remaining;
        if (!remaining) {
            x1_ssd_RssdStrWork.finished |= 1;
            channel->active = 0;
        }
    }
}

/* Creates the ring buffer of channel 0 and starts the stereo VAG stream, once. */
void x1_SsdInitEEVagStreamStereo(int chunk_size, int slots) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;

    if (!work->initialized) {
        InitStreamChannel(&work->vag[0], chunk_size, slots);
        if (!work->vag[0].ring) {
            STREAM_GUARD("SsdInitEEVagStreamStereo: the stream starts without its ring buffer");
            return;
        }
        work->initialized = 1;
        work->channel_count = 1;
        work->mode = RSSD_STREAM_MODE_VAG_STEREO;
        work->chunk_size = chunk_size;
        work->finished = 0;
        x1_ssd_SsdInitVagStreamStereo(chunk_size, x1_SsdEEVagStreamCallbackStereo, work);
    }
}

/* Creates one ring buffer per channel and starts the mono VAG stream, once. */
void x1_SsdInitEEVagStreamMono(int chunk_size, int channels, int slots) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;
    int i;

    if (!work->initialized) {
        if (channels < 0 || channels > SSD_EE_VAG_CHANNEL_MAX) {
            printf("Ssd init vag stream  Error NumChannel=%d\n", channels);
            STREAM_GUARD("SsdInitEEVagStreamMono: more channels than the stream has");
            return;
        }
        for (i = 0; i < channels; i++) {
            InitStreamChannel(&work->vag[i], chunk_size, slots);
            if (!work->vag[i].ring) {
                STREAM_GUARD("SsdInitEEVagStreamMono: the stream starts without its ring buffers");
                while (--i >= 0) {
                    DisposeRingBuffer(work->vag[i].ring);
                    work->vag[i].ring = 0;
                }
                return;
            }
        }
        work->channel_count = channels;
        work->initialized = 1;
        work->mode = RSSD_STREAM_MODE_VAG_MONO;
        work->chunk_size = chunk_size;
        work->finished = 0;
        x1_ssd_SsdInitVagStreamMono(chunk_size, channels, x1_SsdEEVagStreamCallbackMono, work);
    }
}

/* Stops the VAG stream and frees the ring buffers of its channels. */
void x1_SsdDisposeEEVagStream(void) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;
    StreamChannel *channel = work->vag;
    int i;

    if (work->initialized && work->mode == RSSD_STREAM_MODE_PCM)
        STREAM_GUARD("SsdDisposeEEVagStream: no VAG stream");
    if (work->initialized && work->mode != RSSD_STREAM_MODE_PCM) {
        x1_ssd_SsdDisposeVagStream();
        for (i = 0; i < work->channel_count; i++) {
            DisposeRingBuffer(channel->ring);
            channel->ring = 0;
            channel++;
        }
        work->initialized = 0;
        work->mode = RSSD_STREAM_MODE_NONE;
    }
}

/* Starts the VAG stream and clears the state of each channel. */
void x1_SsdPlayEEVagStream(int volume, int ticks, int pitch) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;
    StreamChannel *channel;
    int i;

    if (!work->initialized)
        return;
    if (work->mode == RSSD_STREAM_MODE_PCM) {
        STREAM_GUARD("SsdPlayEEVagStream: no VAG stream");
        return;
    }
    x1_sound_hw_lock();
    channel = work->vag;
    for (i = 0; i < work->channel_count; i++) {
        channel->active = 0;
        channel->drain_count = 0;
        channel++;
    }
    x1_sound_hw_unlock();
    x1_ssd_SsdPlayVagStream(volume, ticks, pitch);
}

/* Stops the VAG stream over ticks. A stop at once also clears every ring buffer. */
void x1_SsdStopEEVagStream(int ticks) {
    if (!x1_ssd_RssdStrWork.initialized)
        return;
    if (x1_ssd_RssdStrWork.mode == RSSD_STREAM_MODE_PCM) {
        STREAM_GUARD("SsdStopEEVagStream: no VAG stream");
        return;
    }
    x1_ssd_SsdStopVagStream(ticks);
    if (!ticks)
        x1_SsdEEClearRingBuffer(-1);
}

/*
 * Queues stereo VAG data. In stereo mode the data goes to channel 0. Otherwise the
 * interleaved data is split into two mono channels starting at channel_index.
 */
int x1_SsdSetEEVagStreamDataStereo(int channel_index, const void *source, int size) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;
    int chunk_size = work->chunk_size;
    int pair_index;
    int count;
    int left;
    int length;
    int copied;
    const unsigned char *data;
    unsigned char *output;

    if (!work->initialized)
        return 0;
    if (work->mode == RSSD_STREAM_MODE_PCM || source == 0) {
        STREAM_GUARD("SsdSetEEVagStreamDataStereo: no VAG stream or no data");
        return 0;
    }
    x1_sound_hw_lock();
    if (work->mode == RSSD_STREAM_MODE_VAG_STEREO) {
        StreamChannel *channel = work->vag;

        count = 0;
        left = size;
        data = source;
        for (; left > 0; count++) {
            if (!InRingBuffer(channel->ring, data, chunk_size))
                break;
            left -= chunk_size;
            data += chunk_size;
        }
        if (count) {
            channel->active = 1;
            channel->drain_count = RSSD_STREAM_DRAIN_COUNT;
        }
    } else {
        if (channel_index < 0 || channel_index + 2 > work->channel_count) {
            x1_sound_hw_unlock();
            STREAM_GUARD("SsdSetEEVagStreamDataStereo: a channel pair the stream does not have");
            return 0;
        }
        /* Each pass copies one channel's 1024-byte blocks out of the interleaved data. */
        for (pair_index = 0; pair_index < 2; pair_index++) {
            StreamChannel *channel = &work->vag[channel_index + pair_index];

            count = 0;
            left = size >> 1;
            data = (const unsigned char *)source + pair_index * RSSD_VAG_INTERLEAVE_SIZE;
            while (left > 0) {
                length = chunk_size;
                if (left < length)
                    length = left;
                output = GetRingInBufferPtr(channel->ring);
                if (!output)
                    break;
                for (copied = length; copied > 0;) {
                    memcpy(output, data, RSSD_VAG_INTERLEAVE_SIZE);
                    copied -= RSSD_VAG_INTERLEAVE_SIZE;
                    output += RSSD_VAG_INTERLEAVE_SIZE;
                    data += 2 * RSSD_VAG_INTERLEAVE_SIZE;
                }
                IncRingInBufferPtr(channel->ring, length);
                left -= length;
                count++;
            }
            if (count) {
                channel->active = 1;
                channel->drain_count = RSSD_STREAM_DRAIN_COUNT;
            }
        }
    }
    x1_sound_hw_unlock();
    return 0;
}

/* Returns the status of the stereo stream (channel 0), or -1 when not initialized. */
int x1_SsdGetEEVagStreamStatusStereo(void) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;
    StreamChannel *channel;
    int status;
    RingBuffer *ring;

    if (!work->initialized)
        return -1;
    if (work->mode == RSSD_STREAM_MODE_PCM) {
        STREAM_GUARD("SsdGetEEVagStreamStatusStereo: no VAG stream");
        return -1;
    }
    x1_sound_hw_lock();
    channel = work->vag;
    status = x1_SsdGetVagStreamStatus();
    ring = channel->ring;
    status |= (ring->capacity - ring->count) << SSD_EE_STREAM_STATUS_FREE_SHIFT;
    if (channel->active)
        status |= SSD_EE_STREAM_STATUS_ACTIVE;
    x1_sound_hw_unlock();
    return status;
}

/*
 * Feeds the next stereo block to the driver's stream. After the drain count of empty polls,
 * it reports the stream as finished. Runs inside the mix.
 */
void x1_SsdEEVagStreamCallbackStereo(void *argument) {
    SsdStreamWork *work = argument;
    int size;
    unsigned char drain_count;
    void *data = OutRingBuffer(work->vag[0].ring, &size);

    x1_ssd_SsdSetVagStreamDataStereo(data);
    drain_count = work->vag[0].drain_count;
    if (!data && drain_count) {
        work->vag[0].drain_count = --drain_count;
        if (!drain_count) {
            work->finished |= 1;
            work->vag[0].active = 0;
        }
    }
}

/* Queues as many chunks of mono data as the ring of the channel accepts. Returns 0. */
int x1_SsdSetEEVagStreamDataMono(int channel_index, const void *source, int size) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;
    const unsigned char *data = source;
    int count = 0;
    int left = size;
    StreamChannel *channel;

    if (!work->initialized)
        return 0;
    if (work->mode == RSSD_STREAM_MODE_PCM || source == 0 || channel_index < 0 || channel_index >= work->channel_count) {
        STREAM_GUARD("SsdSetEEVagStreamDataMono: no VAG stream, no data or a channel the stream does not have");
        return 0;
    }
    x1_sound_hw_lock();
    channel = &work->vag[channel_index];
    while (left > 0) {
        int length = work->chunk_size;

        if (left < length)
            length = left;
        if (!InRingBuffer(channel->ring, data, length))
            break;
        left -= length;
        data += length;
        count++;
    }
    if (count) {
        channel->active = 1;
        channel->drain_count = RSSD_STREAM_DRAIN_COUNT;
    }
    x1_sound_hw_unlock();
    return 0;
}

/* Returns the status of one channel and stores its pitch, volume and pan, or returns -1 when not initialized. */
int x1_SsdGetEEVagStreamStatusMono(int channel, int *pitch, int *volume, int *pan) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;
    int status;
    RingBuffer *ring;

    if (!work->initialized)
        return -1;
    if (work->mode == RSSD_STREAM_MODE_PCM || channel < 0 || channel >= work->channel_count) {
        STREAM_GUARD("SsdGetEEVagStreamStatusMono: no VAG stream or a channel the stream does not have");
        return -1;
    }
    x1_sound_hw_lock();
    status = x1_ssd_SsdGetVagStreamParam(channel, pitch, volume, pan);
    if (work->vag[channel].active)
        status |= SSD_EE_STREAM_STATUS_ACTIVE;
    ring = work->vag[channel].ring;
    status |= (ring->capacity - ring->count) << SSD_EE_STREAM_STATUS_FREE_SHIFT;
    x1_sound_hw_unlock();
    return status;
}

/* Stores the status of every channel, up to capacity of them, and returns 0, or -1 when not initialized. */
int x1_SsdGetEEVagStreamStatusAll(int *status_out, int capacity) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;
    int i;

    if (!work->initialized)
        return -1;
    if (work->mode == RSSD_STREAM_MODE_PCM) {
        STREAM_GUARD("SsdGetEEVagStreamStatusAll: no VAG stream");
        return -1;
    }
    x1_sound_hw_lock();
    for (i = 0; i < work->channel_count && i < capacity; i++) {
        RingBuffer *ring = work->vag[i].ring;
        int status = x1_SsdGetVagStreamStatus();

        if (work->vag[i].active)
            status |= SSD_EE_STREAM_STATUS_ACTIVE;
        status |= (ring->capacity - ring->count) << SSD_EE_STREAM_STATUS_FREE_SHIFT;
        status_out[i] = status;
    }
    x1_sound_hw_unlock();
    return 0;
}

/* Clears the ring buffer and state of one channel, or of all channels when index is negative. */
void x1_SsdEEClearRingBuffer(int index) {
    SsdStreamWork *work = &x1_ssd_RssdStrWork;
    int channels;
    StreamChannel *channel;

    if (!work->initialized || work->mode == RSSD_STREAM_MODE_PCM || index >= work->channel_count) {
        /* Without a stream and for all channels of none, the original did nothing either. */
        if (work->initialized || index >= 0 || work->channel_count > 0)
            STREAM_GUARD("SsdEEClearRingBuffer: no VAG stream or a channel the stream does not have");
        return;
    }
    if (index >= 0) {
        channel = &work->vag[index];
        channels = 1;
    } else {
        channel = work->vag;
        channels = work->channel_count;
    }
    x1_sound_hw_lock();
    for (index = 0; index < channels; index++, channel++) {
        ClearRingBuffer(channel->ring);
        channel->active = 0;
        channel->drain_count = 0;
    }
    x1_sound_hw_unlock();
}

/* Feeds the next block to each mono channel and notes the channels that finished as a bit mask. Runs inside the mix. */
void x1_SsdEEVagStreamCallbackMono(void *argument) {
    SsdStreamWork *work = argument;
    StreamChannel *channel = work->vag;
    int size = 0;
    int i;

    for (i = 0; i < work->channel_count; i++) {
        unsigned char drain_count;
        void *data = OutRingBuffer(channel->ring, &size);

        x1_ssd_SsdSetVagStreamDataMono(i, data, size);
        drain_count = channel->drain_count;
        if (!data && drain_count) {
            channel->drain_count = --drain_count;
            if (!drain_count) {
                work->finished |= 1 << i;
                channel->active = 0;
            }
        }
        channel++;
    }
}

/*
 * Returns the channels whose data ran out since the last call, one bit per channel, and
 * forgets them. The original sent this mask to the game from the stream's fill callback.
 * Here the game asks for it once per frame, so that nothing of the game runs inside the mix.
 */
int x1_SsdEETakeStreamFinished(void) {
    int finished;

    x1_sound_hw_lock();
    finished = x1_ssd_RssdStrWork.finished;
    x1_ssd_RssdStrWork.finished = 0;
    x1_sound_hw_unlock();
    return finished;
}
