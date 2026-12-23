#include "ssd/ssd_pcm.h"
#include "ssd/ssd_dma.h"
#include "ssd/ssd_init.h"
#include "ssd/ssd_mem.h"

/* Stream data is interleaved in 512-byte runs per channel. */
#define SSD_PCM_INTERLEAVE_BYTES 512
#define SSD_PCM_BLOCK_BYTES 1024

typedef struct SsdPcmStreamState {
    unsigned char flags;
    unsigned char playing;
    unsigned char transfer_busy;
    unsigned char reset_control;
    unsigned char active_buffer;
    unsigned char dma_channel;
    unsigned char stop_on_fade;
    void *buffers[2];
    int buffer_bytes;
    void (*fill_callback)(void *context);
    void *callback_context;
    SsdRamp volume;
    SsdProc process;
} SsdPcmStreamState;

SsdPcmStreamState x1_SsdPcmStrWork;

void x1_SsdPcmStreamVolumeFadeProc(SsdGlobalWork *work, void *context);
void x1_SsdPcmStreamCallback(int result, void *argument);
void x1_SsdStreamMonoCopyMemory(unsigned char *destination, const void *source_buffer, int bytes);
void x1_SsdStreamClearMemory(void *buffer, int bytes);

/* The block input played one half of the buffer to its end: the driver's stream handler runs. */
static void SsdPcmBlockHandler(void *argument) {
    x1_SsdStreamInterruptProcess(x1_SsdPcmStrWork.dma_channel, argument);
}

/*
 * Sets up the PCM stream with two buffer halves of buffer_bytes each, from one
 * allocation. The fill callback runs each time a half has been played, while playing.
 */
void x1_ssd_SsdInitPcmStream(int buffer_bytes, void (*callback)(void *), void *context) {
    x1_SsdPcmStrWork.flags = SSD_STREAM_FLAG_OPEN;
    x1_SsdPcmStrWork.playing = SSD_STREAM_STOPPED;
    x1_SsdPcmStrWork.transfer_busy = 0;
    x1_SsdPcmStrWork.reset_control = 0;
    x1_SsdPcmStrWork.active_buffer = 0;
    x1_SsdPcmStrWork.dma_channel = 1;
    x1_SsdPcmStrWork.stop_on_fade = 0;
    x1_sound_hw_lock();
    x1_SsdPcmStrWork.buffers[0] = x1_SsdNewPtr(buffer_bytes * 2);
    x1_sound_hw_unlock();
    if (!x1_SsdPcmStrWork.buffers[0]) {
        printf("Ssd lack of memory  pcm stream dma buffer !  Alloc=%x  Free=%x\n", buffer_bytes * 2,
               x1_ssd_SsdGetMemoryFreeSize());
    } else {
        unsigned char *buffer = x1_SsdPcmStrWork.buffers[0];
        x1_SsdPcmStrWork.buffers[1] = buffer + buffer_bytes;
        x1_SsdPcmStrWork.buffer_bytes = buffer_bytes;
        x1_SsdPcmStrWork.fill_callback = callback;
        x1_SsdPcmStrWork.callback_context = context;
        x1_ssd_SsdSetPcmStreamVolume(0, 0);
        x1_sound_hw_lock();
        x1_SsdSetPcmStreamCallback(x1_SsdPcmStreamCallback);
        x1_sound_hw_block_handler(SsdPcmBlockHandler, &x1_SsdWork);
        x1_SsdLinkProc(&x1_SsdPcmStrWork.process, x1_SsdPcmStreamVolumeFadeProc, &x1_SsdPcmStrWork);
        x1_sound_hw_unlock();
    }
}

/* Stops playback, detaches the block input and callback hooks, and frees the buffer. */
void x1_ssd_SsdDisposePcmStream(void) {
    if (x1_SsdPcmStrWork.playing == SSD_STREAM_PLAYING)
        x1_ssd_SsdStopPcmStream(0);
    x1_sound_hw_block_volume(0, 0);
    x1_sound_hw_lock();
    x1_SsdUnlinkProc(&x1_SsdPcmStrWork.process);
    x1_sound_hw_block_handler(0, 0);
    x1_SsdSetPcmStreamCallback(0);
    x1_sound_hw_unlock();
    if (x1_SsdPcmStrWork.buffers[0]) {
        x1_SsdDisposePtr(x1_SsdPcmStrWork.buffers[0]);
        x1_SsdPcmStrWork.buffers[0] = 0;
    }
    x1_SsdPcmStrWork.flags = 0;
    x1_SsdPcmStrWork.stop_on_fade = 0;
}

/* Clears the suspended flag and restarts the looped block input while playing. */
void x1_SsdResumePcmStream(void) {
    if (x1_SsdPcmStrWork.playing == SSD_STREAM_PLAYING) {
        x1_SsdPcmStrWork.transfer_busy = 1;
        x1_sound_hw_lock();
        x1_SsdPcmStrWork.flags &= ~SSD_STREAM_FLAG_SUSPENDED;
        x1_sound_hw_block_start(x1_SsdPcmStrWork.buffers[0], x1_SsdPcmStrWork.buffer_bytes * 2);
        x1_sound_hw_unlock();
        x1_SsdPcmStrWork.transfer_busy = 0;
    }
}

/* Stops the block input and marks the stream suspended while playing. */
void x1_SsdSuspendPcmStream(void) {
    if (x1_SsdPcmStrWork.playing == SSD_STREAM_PLAYING) {
        x1_SsdPcmStrWork.transfer_busy = 1;
        x1_sound_hw_lock();
        x1_SsdPcmStrWork.flags |= SSD_STREAM_FLAG_SUSPENDED;
        x1_sound_hw_block_stop();
        x1_sound_hw_unlock();
        x1_SsdPcmStrWork.transfer_busy = 0;
    }
}

/*
 * Starts playback at volume, ramped over duration. When the stream was not
 * playing, its buffer is cleared and the looped block input is restarted.
 */
void x1_ssd_SsdPlayPcmStream(int volume, int duration) {
    x1_SsdPcmStrWork.volume.remaining = 0;
    x1_SsdPcmStrWork.stop_on_fade = 0;
    if (x1_SsdPcmStrWork.playing != SSD_STREAM_PLAYING) {
        x1_SsdStreamClearMemory(x1_SsdPcmStrWork.buffers[0], x1_SsdPcmStrWork.buffer_bytes * 2);
        x1_SsdPcmStrWork.transfer_busy = 1;
        x1_SsdPcmStrWork.volume.current.value = 0;
        x1_sound_hw_block_volume(0, 0);
        x1_sound_hw_lock();
        x1_sound_hw_block_start(x1_SsdPcmStrWork.buffers[0], x1_SsdPcmStrWork.buffer_bytes * 2);
        x1_sound_hw_unlock();
        x1_SsdPcmStrWork.transfer_busy = 0;
    }
    x1_ssd_SsdSetPcmStreamVolume(volume, duration);
    x1_SsdPcmStrWork.playing = SSD_STREAM_PLAYING;
}

/*
 * Ramps the volume to zero over duration. With duration 0 the block input is
 * also stopped when the stream is playing.
 */
void x1_ssd_SsdStopPcmStream(int duration) {
    x1_sound_hw_lock();
    x1_ssd_SsdSetPcmStreamVolume(0, duration);
    if (!duration) {
        x1_SsdPcmStrWork.stop_on_fade = 0;
        if (x1_SsdPcmStrWork.playing == SSD_STREAM_PLAYING) {
            x1_SsdPcmStrWork.transfer_busy = 1;
            x1_SsdPcmStrWork.playing = SSD_STREAM_STOPPED;
            x1_sound_hw_block_stop();
            x1_SsdPcmStrWork.transfer_busy = 0;
        }
    } else if (x1_SsdPcmStrWork.playing == SSD_STREAM_PLAYING) {
        x1_SsdPcmStrWork.stop_on_fade = 1;
    }
    x1_sound_hw_unlock();
}

int x1_ssd_SsdGetPcmStreamStatus(void) {
    return x1_SsdPcmStrWork.playing;
}

/*
 * Copies source (silence when null) into the buffer half that is not being played.
 * Mono expansion is used when output_mode is 0.
 */
void x1_ssd_SsdSetPcmStreamData(const void *source) {
    int active;
    void *destination;
    int bytes;
    active = x1_sound_hw_block_half();
    x1_SsdPcmStrWork.active_buffer = active;
    destination = x1_SsdPcmStrWork.buffers[active ^ 1];
    bytes = x1_SsdPcmStrWork.buffer_bytes;
    if (source) {
        if (!x1_SsdWork.output_mode)
            x1_SsdStreamMonoCopyMemory(destination, source, bytes);
        else
            x1_SsdStreamCopyMemory(destination, source, bytes);
    } else {
        x1_SsdStreamClearMemory(destination, bytes);
    }
}

/* Sets the volume at once when duration is 0, otherwise ramps to it over duration. */
void x1_ssd_SsdSetPcmStreamVolume(int volume, int duration) {
    int target = volume << 16;
    x1_SsdPcmStrWork.stop_on_fade = 0;
    if (!duration) {
        int level;
        x1_SsdPcmStrWork.volume.current.value = target;
        target >>= 16;
        target = target * target * 2;
        level = target;
        x1_sound_hw_block_volume(level, level);
    } else {
        int difference = target - x1_SsdPcmStrWork.volume.current.value;
        x1_SsdPcmStrWork.volume.step = difference / duration;
    }
    /* In the immediate path, target holds the squared amplitude when it is stored below. */
    x1_SsdPcmStrWork.volume.target = target;
    x1_SsdPcmStrWork.volume.remaining = duration;
}

/* Per-frame proc: advances the volume ramp and writes its squared level to both channels. */
void x1_SsdPcmStreamVolumeFadeProc(SsdGlobalWork *work, void *context) {
    SsdPcmStreamState *stream = context;
    int volume;
    int level;

    if (stream->volume.remaining) {
        x1_SsdCalculateModulate(&stream->volume);
        volume = stream->volume.current.value;
        level = volume >> 16;
        level = (level * level) << 1;
        x1_sound_hw_block_volume(level, level);
        if (stream->volume.remaining == 0 && stream->stop_on_fade) {
            stream->stop_on_fade = 0;
            if (stream->playing == SSD_STREAM_PLAYING) {
                stream->transfer_busy = 1;
                stream->playing = SSD_STREAM_STOPPED;
                x1_sound_hw_block_stop();
                stream->transfer_busy = 0;
            }
        }
    }
}

/* Runs when a half of the buffer has been played: calls the fill callback while the stream plays and is not suspended.
 */
void x1_SsdPcmStreamCallback(int result, void *argument) {
    if (x1_SsdPcmStrWork.flags & SSD_STREAM_FLAG_SUSPENDED)
        return;
    if (x1_SsdPcmStrWork.playing != SSD_STREAM_PLAYING)
        return;
    if (x1_SsdPcmStrWork.fill_callback)
        x1_SsdPcmStrWork.fill_callback(x1_SsdPcmStrWork.callback_context);
}

/* Writes each 1024-byte source block to destination as two copies of its first 512 bytes. */
void x1_SsdStreamMonoCopyMemory(unsigned char *destination, const void *source_buffer, int bytes) {
    const unsigned char *source = source_buffer;
    int block;
    for (block = 0; block < bytes / SSD_PCM_BLOCK_BYTES; block++) {
        x1_SsdStreamCopyMemory(destination, source, SSD_PCM_INTERLEAVE_BYTES);
        destination += SSD_PCM_INTERLEAVE_BYTES;
        x1_SsdStreamCopyMemory(destination, source, SSD_PCM_INTERLEAVE_BYTES);
        destination += SSD_PCM_INTERLEAVE_BYTES;
        source += SSD_PCM_BLOCK_BYTES;
    }
}

/* Copies bytes from source to destination 16 bytes at a time. */
void x1_SsdStreamCopyMemory(void *destination_buffer, const void *source_buffer, int bytes) {
    unsigned int *destination = destination_buffer;
    const unsigned int *source = source_buffer;
    while (bytes > 0) {
        unsigned int first;
        unsigned int second;
        unsigned int third;
        unsigned int fourth;
        bytes -= 16;
        first = source[0];
        second = source[1];
        third = source[2];
        fourth = source[3];
        destination[0] = first;
        destination[1] = second;
        destination[2] = third;
        destination[3] = fourth;
        source += 4;
        destination += 4;
    }
}

/* Zeroes bytes of buffer 16 bytes at a time. */
void x1_SsdStreamClearMemory(void *buffer, int bytes) {
    unsigned int *destination = buffer;
    while (bytes > 0) {
        bytes -= 16;
        destination[3] = 0;
        destination[2] = 0;
        destination[1] = 0;
        destination[0] = 0;
        destination += 4;
    }
}
