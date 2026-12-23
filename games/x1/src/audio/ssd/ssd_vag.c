#include "ssd/ssd_vag.h"
#include "ssd/ssd_chan.h"
#include "ssd/ssd_dma.h"
#include "ssd/ssd_init.h"
#include "ssd/ssd_mem.h"
#include "ssd/ssd_pcm.h"
#include "ssd/ssd_voic.h"

/* Streams of up to four mono channels, each double-buffered in the sound memory at SSD_SPU_STREAM_BASE. */
#define SSD_VAG_MAX_CHANNELS 4
#define SSD_VAG_CHUNK_BYTES 1024
#define SSD_VAG_VOICE_STRIDE (SSD_VAG_CHUNK_BYTES * 2)
#define SSD_VAG_PACKETS_PER_CHUNK 64
#define SSD_VAG_FIRST_VOICE (SSD_VOICE_COUNT - SSD_VAG_MAX_CHANNELS)
#define SSD_VAG_VOICE_PRIORITY 0xa0000

/* SsdVagWork.flags bits: a start waits for the address interrupt, a transfer chain is running. */
#define SSD_VAG_FLAG_START_PENDING 0x10
#define SSD_VAG_FLAG_TRANSFERRING 0x20

/* SsdVagChannel.data_flags: the application has supplied data for the next half. */
#define SSD_VAG_DATA_READY 0x10

/* VAG packet flags */
#define SSD_VAG_PACKET_LOOP_END 0x1
#define SSD_VAG_PACKET_LOOP 0x2
#define SSD_VAG_PACKET_LOOP_START 0x4

/* Silent packet: coding byte 0x0c, flags byte 0x02. */
#define SSD_VAG_SILENT_HEADER 0x20c

/* The IRQ address sits on the second packet of the chunk being played. */
#define SSD_VAG_IRQ_OFFSET 0x10

typedef struct SsdVagChannel {
    SsdVoice *voice;
    unsigned char voice_state[4];
    unsigned char data_flags, channel_state;
    short pitch;
    SsdRamp controls[2];
    unsigned char effect, flags;
} SsdVagChannel;

typedef struct SsdVagWork {
    unsigned char flags;
    unsigned char status;
    unsigned char buffer_selector;
    unsigned char dma_channel;
    unsigned char mode;
    signed char channel_count;
    signed char dma_channel_index;
    unsigned char process_state[4];
    SsdRamp master_volume;
    unsigned char transfer_state[4];
    unsigned char *buffers[2];
    int buffer_bytes;
    int half_buffer_bytes;
    int transfer_stride;
    void (*callback)(void *);
    void *callback_arg;
    unsigned char *transfer_source;
    unsigned char total_blocks;
    unsigned char half_blocks;
    unsigned char completed_blocks;
    unsigned char buffer_index;
    SsdVagChannel channels[SSD_VAG_MAX_CHANNELS];
    SsdProc update_proc;
} SsdVagWork;

typedef struct SsdVagBlock {
    unsigned int header;
    unsigned int samples[3];
} SsdVagBlock;

typedef struct SsdVagPacket {
    unsigned char coding, flags;
    unsigned char samples[14];
} SsdVagPacket;

SsdVagWork x1_SsdVagStrWork;

void x1_SsdInitVagStream(int bytes_per_channel, int channels, void (*callback)(void *), void *arg);

void x1_ssd_SsdSetVagStreamDataStereo(const void *source);

void x1_SsdVagStreamCallback(int result, void *argument);

void x1_SsdVagStreamClearMemory(void *buffer, int bytes);

void x1_SsdVagStreamIrqCallback(int result, void *argument);

void x1_SsdVagStreamDmaCallback(int first, void *context);

void x1_SsdVagStreamInitTrans(void *source, int bytes);

void x1_SsdVagStreamBlockTrans(int channel, int x1_start, void *buffer, int bytes);

void x1_SsdVagStreamSpuTransfer(void);

void x1_SsdVagStreamDmaTransfer(int first);

int x1_SsdVagStreamTransferStatus(int channel, int wait);

void x1_SsdInitVagStreamVoice(int channel);

void x1_ssd_SsdSetVagStreamPitch(int channel, int pitch);

void x1_ssd_SsdSetVagStreamPanpot(int channel, int pan);

void x1_SsdSetVagStreamHWEffect(int channel, int control, int dirty);

void x1_SsdSetVagStreamMasterVolume(int volume, int ticks);

void x1_SsdVagStreamVolumeFadeProc(SsdGlobalWork *global_work, void *context);

void x1_SsdAllocVoiceVagStream(void);

void x1_SsdFreeVoiceVagStream(void);

/* Starts a stereo VAG stream and sets the default pitch, volume and pan of its two channels. */
void x1_ssd_SsdInitVagStreamStereo(int bytes, void (*callback)(void *), void *arg) {
    x1_SsdInitVagStream(bytes / 2, 2, callback, arg);
    x1_SsdVagStrWork.channels[0].pitch = SSD_VOICE_PITCH_NORMAL;
    x1_SsdVagStrWork.channels[0].controls[0].current.value = SSD_MIDI_VALUE_MAX * 65536;
    x1_SsdVagStrWork.channels[0].controls[1].current.value = 0;
    x1_SsdVagStrWork.channels[0].effect = SSD_VOICE_EFFECT_DRY;
    x1_SsdVagStrWork.channels[0].flags = 0;
    x1_SsdVagStrWork.channels[1].pitch = SSD_VOICE_PITCH_NORMAL;
    x1_SsdVagStrWork.channels[1].controls[0].current.value = SSD_MIDI_VALUE_MAX * 65536;
    x1_SsdVagStrWork.channels[1].controls[1].current.value = SSD_MIDI_VALUE_MAX * 65536;
    x1_SsdVagStrWork.channels[1].effect = SSD_VOICE_EFFECT_DRY;
    x1_SsdVagStrWork.channels[1].flags = 0;
}

/* Starts a mono VAG stream of up to SSD_VAG_MAX_CHANNELS channels and resets their defaults. */
void x1_ssd_SsdInitVagStreamMono(int bytes, int channels, void (*callback)(void *), void *arg) {
    int channel;

    if (channels > SSD_VAG_MAX_CHANNELS) {
        printf("Ssd init vag stream  Error NumChannel=%d\n", channels);
        return;
    }
    x1_SsdInitVagStream(bytes, channels, callback, arg);
    for (channel = 0; channel < channels; channel++) {
        x1_SsdVagStrWork.channels[channel].pitch = SSD_VOICE_PITCH_NORMAL;
        x1_SsdVagStrWork.channels[channel].controls[0].current.value = SSD_MIDI_VALUE_MAX * 65536;
        x1_SsdVagStrWork.channels[channel].controls[1].current.value = SSD_MIDI_PAN_CENTER * 65536;
        x1_SsdVagStrWork.channels[channel].effect = SSD_VOICE_EFFECT_DRY;
        x1_SsdVagStrWork.channels[channel].flags = 0;
    }
}

/* Allocates the double buffer the stream is fed from, then installs its callbacks and update proc. */
void x1_SsdInitVagStream(int bytes_per_channel, int channels, void (*callback)(void *), void *arg) {
    int half_bytes = bytes_per_channel * channels;
    int total_bytes = half_bytes * 2;
    int channel;

    x1_SsdVagStrWork.flags = SSD_STREAM_FLAG_OPEN;
    x1_SsdVagStrWork.status = SSD_STREAM_STOPPED;
    x1_SsdVagStrWork.buffer_selector = 0;
    x1_SsdVagStrWork.dma_channel = 1;
    x1_SsdVagStrWork.mode = 1;
    x1_SsdVagStrWork.channel_count = channels;
    x1_sound_hw_lock();
    x1_SsdVagStrWork.buffers[0] = x1_SsdNewPtr(total_bytes);
    x1_sound_hw_unlock();
    if (!x1_SsdVagStrWork.buffers[0]) {
        x1_SsdVagStrWork.channel_count = 0;
        x1_SsdVagStrWork.flags = 0;
        x1_SsdVagStrWork.buffers[1] = 0;
        x1_SsdVagStrWork.buffer_bytes = 0;
        x1_SsdVagStrWork.half_buffer_bytes = 0;
        x1_SsdVagStrWork.transfer_source = 0;
        printf("Ssd lack of memory  vag stream dma buffer!\n");
        return;
    }
    x1_SsdVagStrWork.buffers[1] = x1_SsdVagStrWork.buffers[0] + half_bytes;
    x1_SsdVagStrWork.buffer_bytes = total_bytes;
    x1_SsdVagStrWork.half_buffer_bytes = half_bytes;
    x1_SsdVagStrWork.callback = callback;
    x1_SsdVagStrWork.callback_arg = arg;
    x1_SsdVagStrWork.transfer_stride = channels * SSD_VAG_CHUNK_BYTES;
    x1_SsdVagStreamClearMemory(x1_SsdVagStrWork.buffers[0], total_bytes);
    x1_SsdVagStreamInitTrans(x1_SsdVagStrWork.buffers[0], bytes_per_channel);
    x1_SsdVagStrWork.master_volume.current.value = 0;
    x1_SsdVagStrWork.master_volume.remaining = 0;
    for (channel = 0; channel < SSD_VAG_MAX_CHANNELS; channel++) {
        x1_SsdVagStrWork.channels[channel].controls[0].remaining = 0;
        x1_SsdVagStrWork.channels[channel].controls[1].remaining = 0;
    }
    x1_SsdAllocVoiceVagStream();
    x1_sound_hw_lock();
    x1_SsdSetVagStreamCallback(x1_SsdVagStreamCallback);
    x1_SsdLinkProc(&x1_SsdVagStrWork.update_proc, x1_SsdVagStreamVolumeFadeProc, &x1_SsdVagStrWork);
    x1_sound_hw_unlock();
}

/* Stops the stream if it plays, releases its voices, removes its callbacks and update proc, and frees its buffer. */
void x1_ssd_SsdDisposeVagStream(void) {
    if (x1_SsdVagStrWork.status == SSD_STREAM_PLAYING)
        x1_ssd_SsdStopVagStream(0);
    x1_sound_hw_lock();
    x1_SsdFreeVoiceVagStream();
    x1_SsdSetVagStreamCallback(0);
    x1_SsdUnlinkProc(&x1_SsdVagStrWork.update_proc);
    x1_sound_hw_unlock();
    if (x1_SsdVagStrWork.buffers[0]) {
        x1_SsdDisposePtr(x1_SsdVagStrWork.buffers[0]);
        x1_SsdVagStrWork.buffers[0] = 0;
    }
    x1_SsdVagStrWork.channel_count = 0;
    x1_SsdVagStrWork.flags = 0;
}

void x1_SsdResumeVagStream(void) {
    if (x1_SsdVagStrWork.status == SSD_STREAM_PLAYING) {
        x1_SsdVagStrWork.flags &= ~SSD_STREAM_FLAG_SUSPENDED;
        x1_sound_hw_lock();
        x1_SsdVagStreamBlockTrans(x1_SsdVagStrWork.dma_channel, 1, 0, 0);
        x1_sound_hw_unlock();
    }
}

void x1_SsdSuspendVagStream(void) {
    if (x1_SsdVagStrWork.status == SSD_STREAM_PLAYING) {
        x1_SsdVagStrWork.flags |= SSD_STREAM_FLAG_SUSPENDED;
        x1_sound_hw_lock();
        x1_SsdVagStreamBlockTrans(x1_SsdVagStrWork.dma_channel, 0, 0, 0);
        x1_sound_hw_unlock();
    }
}

/*
 * Starts the stream with the given pitch and fades the master volume to volume over ticks.
 * When the stream already plays, only the master volume changes.
 */
void x1_ssd_SsdPlayVagStream(int volume, int ticks, int pitch) {
    int channels = x1_SsdVagStrWork.channel_count;
    int channel;

    if (!x1_SsdVagStrWork.buffers[0] || channels <= 0)
        return;
    if (x1_SsdVagStrWork.status != SSD_STREAM_PLAYING) {
        x1_SsdVagStreamClearMemory(x1_SsdVagStrWork.buffers[0], x1_SsdVagStrWork.buffer_bytes);
        x1_SsdSetVagStreamMasterVolume(0, 0);
        for (channel = 0; channel < channels; channel++) {
            x1_SsdVagStrWork.channels[channel].data_flags &= ~SSD_VAG_DATA_READY;
            x1_SsdVagStrWork.channels[channel].pitch = pitch;
        }
        x1_SsdVagStrWork.status = SSD_STREAM_PLAYING;
        x1_SsdSetVagStreamMasterVolume(volume, ticks);
        x1_sound_hw_lock();
        x1_SsdVagStreamBlockTrans(x1_SsdVagStrWork.dma_channel, 1, 0, 0);
        x1_sound_hw_unlock();
    } else {
        x1_SsdSetVagStreamMasterVolume(volume, ticks);
    }
}

/* Fades the master volume to 0 over ticks. With ticks 0 the stream stops at once and its buffer is cleared. */
void x1_ssd_SsdStopVagStream(int ticks) {
    if (x1_SsdVagStrWork.status) {
        x1_SsdSetVagStreamMasterVolume(0, ticks);
        if (ticks == 0) {
            x1_sound_hw_lock();
            x1_SsdVagStrWork.status = SSD_STREAM_STOPPED;
            x1_SsdVagStreamBlockTrans(x1_SsdVagStrWork.dma_channel, 0, 0, 0);
            x1_SsdVagStreamClearMemory(x1_SsdVagStrWork.buffers[0], x1_SsdVagStrWork.buffer_bytes);
            x1_sound_hw_unlock();
        }
    }
}

int x1_SsdGetVagStreamStatus(void) {
    return x1_SsdVagStrWork.status;
}

int x1_ssd_SsdGetVagStreamParam(int channel, int *pitch, int *volume, int *pan) {
    SsdVagChannel *stream;

    if (channel < 0 || channel >= SSD_VAG_MAX_CHANNELS)
        return x1_SsdVagStrWork.status;
    stream = &x1_SsdVagStrWork.channels[channel];

    if (pitch)
        *pitch = stream->pitch;
    if (volume)
        *volume = stream->controls[0].current.parts.integer;
    if (pan)
        *pan = stream->controls[1].current.parts.integer;
    return x1_SsdVagStrWork.status;
}

/* Copies the next half buffer of stereo data into the buffer not being played, or clears it when source is null. */
void x1_ssd_SsdSetVagStreamDataStereo(const void *source) {
    unsigned char *buffer;
    int selector;

    selector = x1_SsdVagStreamTransferStatus(x1_SsdVagStrWork.dma_channel, 0) >> 24;
    x1_SsdVagStrWork.buffer_selector = selector;
    buffer = x1_SsdVagStrWork.buffers[selector ^ 1];
    if (source) {
        x1_SsdStreamCopyMemory(buffer, source, x1_SsdVagStrWork.half_buffer_bytes);
        x1_SsdVagStrWork.channels[0].data_flags |= SSD_VAG_DATA_READY;
        x1_SsdVagStrWork.channels[1].data_flags |= SSD_VAG_DATA_READY;
    } else {
        x1_SsdVagStreamClearMemory(buffer, x1_SsdVagStrWork.half_buffer_bytes);
        x1_SsdVagStrWork.channels[0].data_flags &= ~SSD_VAG_DATA_READY;
        x1_SsdVagStrWork.channels[1].data_flags &= ~SSD_VAG_DATA_READY;
    }
}

/* Copies mono data for one channel into the buffer not being played, one chunk per block. Clears it when source is
 * null. */
void x1_ssd_SsdSetVagStreamDataMono(int channel, const unsigned char *source, int bytes) {
    int block;
    unsigned char *buffer;

    block = x1_SsdVagStreamTransferStatus(x1_SsdVagStrWork.dma_channel, 0) >> 24;
    x1_SsdVagStrWork.buffer_selector = block;
    block ^= 1;
    buffer = x1_SsdVagStrWork.buffers[block] + channel * SSD_VAG_CHUNK_BYTES;
    if (source) {
        for (block = 0; block < x1_SsdVagStrWork.half_blocks; block++) {
            int chunk = SSD_VAG_CHUNK_BYTES;

            if (bytes < chunk) {
                chunk = bytes;
                x1_SsdVagStreamClearMemory(buffer, SSD_VAG_CHUNK_BYTES);
            }
            if (chunk) {
                x1_SsdStreamCopyMemory(buffer, source, chunk);
                bytes -= chunk;
                source += SSD_VAG_CHUNK_BYTES;
            }
            buffer += x1_SsdVagStrWork.transfer_stride;
        }
        x1_SsdVagStrWork.channels[channel].data_flags |= SSD_VAG_DATA_READY;
    } else {
        for (block = 0; block < x1_SsdVagStrWork.half_blocks; block++) {
            x1_SsdVagStreamClearMemory(buffer, SSD_VAG_CHUNK_BYTES);
            buffer += x1_SsdVagStrWork.transfer_stride;
        }
        x1_SsdVagStrWork.channels[channel].data_flags &= ~SSD_VAG_DATA_READY;
    }
}

void x1_SsdVagStreamCallback(int result, void *argument) {
    if (x1_SsdVagStrWork.flags & SSD_STREAM_FLAG_SUSPENDED)
        return;
    if (x1_SsdVagStrWork.status != SSD_STREAM_PLAYING)
        return;
    if (x1_SsdVagStrWork.callback)
        x1_SsdVagStrWork.callback(x1_SsdVagStrWork.callback_arg);
}

/* Fills bytes of buffer with silent VAG blocks, 16 bytes each. */
void x1_SsdVagStreamClearMemory(void *buffer, int bytes) {
    SsdVagBlock *blocks = buffer;
    int index;
    int count = bytes >> 4;

    for (index = 0; index < count; index++) {
        blocks->header = SSD_VAG_SILENT_HEADER;
        blocks->samples[0] = blocks->samples[1] = blocks->samples[2] = 0;
        blocks++;
    }
}

void x1_SsdVagStreamIrqCallback(int result, void *argument) {
    x1_SsdVagStreamSpuTransfer();
}

/*
 * Continues the DMA chain with the next channel. After the last channel it arms the IRQ
 * and, when the chain started the stream, keys on the stream voices.
 */
void x1_SsdVagStreamDmaCallback(int first, void *context) {
    if (x1_SsdVagStrWork.flags & SSD_VAG_FLAG_TRANSFERRING) {
        int channel;
        int start_voices;

        first = (x1_SsdVagStrWork.flags >> 4) & 1;
        start_voices = first;
        if (++x1_SsdVagStrWork.dma_channel_index < x1_SsdVagStrWork.channel_count) {
            x1_SsdVagStreamDmaTransfer(first);
            return;
        }
        x1_sound_hw_address_enable(0);
        x1_SsdVagStrWork.flags &= ~SSD_VAG_FLAG_START_PENDING;
        x1_sound_hw_address_set(SSD_SPU_STREAM_BASE + SSD_VAG_IRQ_OFFSET + (x1_SsdVagStrWork.buffer_index << 10));
        x1_sound_hw_address_enable(1);
        if (start_voices) {
            for (channel = 0; channel < x1_SsdVagStrWork.channel_count; channel++) {
                if (x1_SsdVagStrWork.channels[channel].voice != 0)
                    x1_SsdKeyonVoice(x1_SsdVagStrWork.channels[channel].voice);
            }
        }
    }
}

void x1_SsdVagStreamInitTrans(void *source, int bytes) {
    int blocks;

    x1_SsdVagStrWork.transfer_source = source;
    blocks = bytes / SSD_VAG_CHUNK_BYTES;
    x1_SsdVagStrWork.total_blocks = blocks * 2;
    x1_SsdVagStrWork.half_blocks = blocks;
    x1_SsdVagStrWork.completed_blocks = 0;
}

/* Starts (start 1) or stops (start 0) the stream's DMA chain and its voice connections. */
void x1_SsdVagStreamBlockTrans(int channel, int x1_start, void *buffer, int bytes) {
    int voice;
    if (x1_start == 1) {
        x1_SsdVagStrWork.flags |= SSD_VAG_FLAG_TRANSFERRING | SSD_VAG_FLAG_START_PENDING;
        x1_SsdVagStrWork.buffer_index = 0;
        x1_SsdVagStrWork.completed_blocks = 0;
        x1_sound_hw_address_enable(0);
        x1_SsdSetIrqCallback(x1_SsdVagStreamIrqCallback);
        x1_SsdSetPcmStreamCallback(x1_SsdVagStreamDmaCallback);
        for (voice = 0; voice < x1_SsdVagStrWork.channel_count; voice++)
            x1_SsdInitVagStreamVoice(voice);
        x1_SsdVagStrWork.dma_channel_index = 0;
        x1_SsdVagStreamDmaTransfer(1);
    } else {
        x1_SsdVagStrWork.flags &= ~(SSD_VAG_FLAG_TRANSFERRING | SSD_VAG_FLAG_START_PENDING);
        x1_SsdSetPcmStreamCallback(0);
        for (voice = 0; voice < x1_SsdVagStrWork.channel_count; voice++) {
            if (x1_SsdVagStrWork.channels[voice].voice != 0)
                x1_SsdCutoffUnlinkVoice(x1_SsdVagStrWork.channels[voice].voice);
        }
        x1_sound_hw_address_enable(0);
    }
}

/*
 * Advances the completed block count, calls the VAG callback at each half-buffer
 * boundary and starts the next DMA transfer.
 */
void x1_SsdVagStreamSpuTransfer(void) {
    int completedIndex;
    int nextIndex;

    x1_sound_hw_address_enable(0);
    x1_SsdVagStrWork.dma_channel_index = 0;
    completedIndex = x1_SsdVagStrWork.completed_blocks;
    nextIndex = completedIndex + 1;
    if (nextIndex == x1_SsdVagStrWork.total_blocks) {
        nextIndex = 0;
    }
    x1_SsdVagStrWork.completed_blocks = nextIndex;
    x1_SsdVagStrWork.buffer_index = !x1_SsdVagStrWork.buffer_index;
    if (completedIndex == 0 || completedIndex == x1_SsdVagStrWork.half_blocks) {
        SsdGlobalWork *work = x1_SsdGetGlobalWorkPtr();
        if (work->vag_callback != 0) {
            work->vag_callback(x1_SsdVagStrWork.dma_channel, work->vag_argument);
        }
    }
    x1_SsdVagStreamDmaTransfer(0);
}

/* Transfers one VAG chunk of the current channel and buffer to the sound memory. First marks it as the loop start. */
void x1_SsdVagStreamDmaTransfer(int first) {
    SsdVagPacket *packet;
    SsdVagPacket *last_packet;
    unsigned int destination;
    int buffer_index;
    unsigned int spu_start;
    {
        int block = x1_SsdVagStrWork.completed_blocks;
        do {
            int stride = x1_SsdVagStrWork.transfer_stride;
            int block_byte_offset = stride * block;
            unsigned char *block_source = x1_SsdVagStrWork.transfer_source;
            int channel = x1_SsdVagStrWork.dma_channel_index;
            int channel_offset = channel * SSD_VAG_CHUNK_BYTES;
            buffer_index = x1_SsdVagStrWork.buffer_index;
            block_source += block_byte_offset;
            spu_start = channel * SSD_VAG_VOICE_STRIDE + SSD_SPU_STREAM_BASE;
            packet = (SsdVagPacket *)&block_source[channel_offset];
        } while (0);
        destination = buffer_index * SSD_VAG_CHUNK_BYTES + spu_start;
    }
    /* Sanitize interior ADPCM block flags so stray END or LOOP_START bits in an unaligned or
     * re-muxed stream cannot stop the stream voices or break the double-buffer IRQ loop.
     * Sony's VAG encoder appends a 16-byte EOF sentinel (00 07 77 77 ...) after the final
     * END block; with flags cleared the voice plays into it and decodes 28 samples of +28672
     * DC rail (a loud pop), so silence any such terminator block before clearing flags. */
    {
        int i;

        for (i = 0; i < SSD_VAG_PACKETS_PER_CHUNK; i++) {
            if (packet[i].coding == 0x00 &&
                packet[i].flags == (SSD_VAG_PACKET_LOOP_END | SSD_VAG_PACKET_LOOP | SSD_VAG_PACKET_LOOP_START)) {
                int j;
                int is_sentinel = 1;

                for (j = 0; j < 14; j++) {
                    if (packet[i].samples[j] != 0x77) {
                        is_sentinel = 0;
                        break;
                    }
                }
                if (is_sentinel) {
                    packet[i].coding = 0x0c;
                    for (j = 0; j < 14; j++)
                        packet[i].samples[j] = 0;
                }
            }
            if (i < SSD_VAG_PACKETS_PER_CHUNK - 1)
                packet[i].flags = 0;
        }
    }
    if (first || buffer_index == 0)
        packet[0].flags = SSD_VAG_PACKET_LOOP | SSD_VAG_PACKET_LOOP_START;
    last_packet = &packet[SSD_VAG_PACKETS_PER_CHUNK - 1];
    if (buffer_index)
        last_packet->flags = SSD_VAG_PACKET_LOOP | SSD_VAG_PACKET_LOOP_END;
    else
        last_packet->flags = SSD_VAG_PACKET_LOOP;
    /*
     * The original started a transfer on the stream's DMA channel here and its completion
     * interrupt called the stream handler. The chunk is written at once, so the handler is
     * called directly. It transfers the next channel's chunk the same way, which nests one
     * call per channel.
     */
    x1_sound_hw_write(destination, packet, SSD_VAG_CHUNK_BYTES);
    x1_SsdStreamInterruptProcess(x1_SsdVagStrWork.dma_channel, &x1_SsdWork);
}

/* Returns 1 << 24 once completed_blocks reaches half_blocks, otherwise 0. */
int x1_SsdVagStreamTransferStatus(int channel, int wait) {
    return (x1_SsdVagStrWork.completed_blocks >= x1_SsdVagStrWork.half_blocks) << 24;
}

/* Copies a stream channel's pitch, volume, pan and effect settings into its voice. */
void x1_SsdInitVagStreamVoice(int channel) {
    SsdVagChannel *stream = &x1_SsdVagStrWork.channels[channel];
    SsdVoice *voice = stream->voice;

    if (voice == 0)
        return;
    if (voice->channel != 0)
        x1_SsdUnlinkChannelVoice(voice);
    voice->allocation.priority = (voice->allocation.priority & 0xffff) | SSD_VAG_VOICE_PRIORITY;
    voice->pitch = stream->pitch;
    x1_SsdCalcDirectVoiceVolume(&voice->left_volume,
                                (stream->controls[0].current.value >> 16) *
                                    (x1_SsdVagStrWork.master_volume.current.value >> 16) / SSD_MIDI_VALUE_MAX,
                                stream->controls[1].current.value >> 16);
    voice->flags = 0;
    voice->effects = stream->effect;
    voice->attributes = stream->flags;
    voice->adsr1 = SSD_VOICE_ADSR1_RAW;
    voice->reserved_volume[0] = 0;
    voice->reserved_volume[1] = 0;
    voice->modulation = 0;
    voice->sample_start = SSD_SPU_STREAM_BASE + channel * SSD_VAG_VOICE_STRIDE;
    voice->adsr2 = SSD_VOICE_ADSR2_RAW;
}

/* Sets a channel's pitch. Applies only when the stream has fewer than two channels. */
void x1_ssd_SsdSetVagStreamPitch(int channel, int pitch) {
    if (x1_SsdVagStrWork.channel_count < 2 && channel >= 0 && channel < x1_SsdVagStrWork.channel_count) {
        SsdVagChannel *stream = &x1_SsdVagStrWork.channels[channel];
        SsdVoice *voice = stream->voice;

        stream->pitch = pitch;
        if (voice != 0) {
            voice->pitch = pitch;
            voice->flags |= SSD_VOICE_FLAG_PITCH;
        }
    }
}

/*
 * Sets the volume of one channel, or of all channels when channel is negative.
 * The change fades over ticks. With ticks 0 it applies at once.
 */
void x1_ssd_SsdSetVagStreamVolume(int channel, int volume, int ticks) {
    int end;
    int fixed_volume;
    SsdVagChannel *stream;

    if (channel < 0) {
        end = x1_SsdVagStrWork.channel_count;
        channel = 0;
    } else {
        if (channel >= x1_SsdVagStrWork.channel_count)
            return;
        end = channel + 1;
    }
    fixed_volume = volume << 16;
    while (channel < end) {
        stream = &x1_SsdVagStrWork.channels[channel];
        stream->controls[0].target = fixed_volume;
        stream->controls[0].remaining = ticks;
        if (ticks == 0) {
            int level;
            SsdVoice *voice;
            stream->controls[0].current.value = fixed_volume;
            level = volume * (x1_SsdVagStrWork.master_volume.current.value >> 16) / SSD_MIDI_VALUE_MAX;
            voice = stream->voice;
            if (voice != 0) {
                x1_SsdCalcDirectVoiceVolume(&voice->left_volume, level, stream->controls[1].current.value >> 16);
                voice->flags |= SSD_VOICE_FLAG_VOLUME;
            }
        } else {
            stream->controls[0].step = (fixed_volume - stream->controls[0].current.value) / ticks;
        }
        channel++;
    }
}

/* Sets the pan of one channel, or of all channels when channel is negative, and refreshes their voice volumes. */
void x1_ssd_SsdSetVagStreamPanpot(int channel, int pan) {
    int end;
    int fixed_pan;
    int level;
    SsdVagChannel *stream;
    SsdVoice *voice;

    if (channel < 0) {
        end = x1_SsdVagStrWork.channel_count;
        channel = 0;
    } else {
        if (channel >= x1_SsdVagStrWork.channel_count)
            return;
        end = channel + 1;
    }
    if (channel >= end)
        return;
    fixed_pan = pan << 16;
    do {
        int channel_volume;
        int master_volume;

        stream = &x1_SsdVagStrWork.channels[channel];
        channel_volume = stream->controls[0].current.value >> 16;
        stream->controls[1].current.value = fixed_pan;
        master_volume = x1_SsdVagStrWork.master_volume.current.value >> 16;
        level = channel_volume * master_volume / SSD_MIDI_VALUE_MAX;
        voice = stream->voice;
        if (voice != 0) {
            x1_SsdCalcDirectVoiceVolume(&voice->left_volume, level, pan);
            voice->flags |= SSD_VOICE_FLAG_VOLUME;
        }
        ++channel;
    } while (channel < end);
}

/* Sets the pitch, volume and pan of one channel at once and refreshes its voice. */
void x1_ssd_SsdSetVagStreamParam(int channel, int pitch, int volume, int pan) {
    SsdVagChannel *stream;
    SsdVoice *voice;

    if (channel < 0 || channel >= x1_SsdVagStrWork.channel_count)
        return;
    stream = &x1_SsdVagStrWork.channels[channel];
    voice = stream->voice;

    stream->controls[0].current.value = volume * 65536;
    stream->pitch = pitch;
    stream->controls[1].current.value = pan * 65536;
    if (voice != 0) {
        voice->pitch = pitch;
        x1_SsdCalcDirectVoiceVolume(
            &voice->left_volume, volume * (x1_SsdVagStrWork.master_volume.current.value >> 16) / SSD_MIDI_VALUE_MAX, pan);
        voice->flags |= SSD_VOICE_FLAG_PITCH | SSD_VOICE_FLAG_VOLUME;
    }
}

/* Refreshes a channel's voice effect setting and sets the voice flags in dirty. */
void x1_SsdSetVagStreamHWEffect(int channel, int control, int dirty) {
    SsdVagChannel *stream;
    SsdVoice *voice;

    if (channel < 0 || channel >= x1_SsdVagStrWork.channel_count)
        return;
    stream = &x1_SsdVagStrWork.channels[channel];
    voice = stream->voice;

    if (voice != 0) {
        voice->effects = stream->effect;
        voice->flags |= dirty;
    }
}

/*
 * Sets the master volume, fading it over ticks. With ticks 0 the channel voices
 * are updated at once.
 */
void x1_SsdSetVagStreamMasterVolume(int volume, int ticks) {
    int fixed_volume;
    int channel;
    SsdVagChannel *stream;
    SsdVoice *voice;
    int level;

    x1_SsdVagStrWork.master_volume.target = fixed_volume = volume << 16;
    if (ticks == 0) {
        x1_SsdVagStrWork.master_volume.current.value = fixed_volume;
        stream = &x1_SsdVagStrWork.channels[0];
        channel = 0;
        if (channel < x1_SsdVagStrWork.channel_count) {
            do {
                level = (stream->controls[0].current.value >> 16) * volume / SSD_MIDI_VALUE_MAX;
                voice = stream->voice;
                if (voice != 0) {
                    x1_SsdCalcDirectVoiceVolume(&voice->left_volume, level, stream->controls[1].current.value >> 16);
                    voice->flags |= SSD_VOICE_FLAG_VOLUME;
                }
                stream++;
                channel++;
            } while (channel < x1_SsdVagStrWork.channel_count);
        }
    } else {
        x1_SsdVagStrWork.master_volume.step = (fixed_volume - x1_SsdVagStrWork.master_volume.current.value) / ticks;
    }
    x1_SsdVagStrWork.master_volume.remaining = ticks;
}

/*
 * Per-frame update: advances the master and channel volume ramps and refreshes the
 * voice volumes that changed. Stops the stream when the master volume reaches 0.
 */
void x1_SsdVagStreamVolumeFadeProc(SsdGlobalWork *global_work, void *context) {
    SsdVagWork *work = context;
    unsigned char changed[4];
    int channel;
    if (work->status == SSD_STREAM_PLAYING) {
        if (work->master_volume.remaining != 0) {
            x1_SsdCalculateModulate(&work->master_volume);
            if (work->master_volume.current.value == 0) {
                x1_SsdVagStreamBlockTrans(work->dma_channel, 0, 0, 0);
                work->status = SSD_STREAM_STOPPED;
                /* The original printed "Stream stop !" here. This runs inside the tick, which makes no call
                 * that can block. */
            }
            changed[0] = changed[1] = changed[2] = changed[3] = 1;
        } else {
            changed[0] = changed[1] = changed[2] = changed[3] = 0;
        }
        channel = 0;
        if (channel < work->channel_count) {
            unsigned char *modulated_channels = changed;
            do {
                SsdVagChannel *fading_channel = &work->channels[channel];
                if (fading_channel->controls[0].remaining != 0) {
                    x1_SsdCalculateModulate(&fading_channel->controls[0]);
                    modulated_channels[channel] = 1;
                }
                channel++;
            } while (channel < work->channel_count);
        }
        channel = 0;
        if (channel < work->channel_count) {
            unsigned char *changed_channels = changed;
            do {
                if (changed_channels[channel]) {
                    SsdVagChannel *stream = &work->channels[channel];
                    SsdVoice *voice = stream->voice;
                    if (voice != 0) {
                        x1_SsdCalcDirectVoiceVolume(&voice->left_volume,
                                                    (stream->controls[0].current.value >> 16) *
                                                        (work->master_volume.current.value >> 16) / SSD_MIDI_VALUE_MAX,
                                                    stream->controls[1].current.value >> 16);
                        voice->flags |= SSD_VOICE_FLAG_VOLUME;
                    }
                }
                channel++;
            } while (channel < work->channel_count);
        }
    }
}

/* Takes the top voices for the stream channels and marks them with the stream priority. */
void x1_SsdAllocVoiceVagStream(void) {
    int channelIndex;
    int firstVoice;

    x1_sound_hw_lock();
    channelIndex = 0;
    firstVoice = SSD_VAG_FIRST_VOICE;
    if (x1_SsdVagStrWork.channel_count > 0) {
        do {
            SsdVoice *voice = &x1_SsdWork.voices[firstVoice + channelIndex];
            unsigned int streamFlags = SSD_VAG_VOICE_PRIORITY;
            x1_SsdUnlinkChannelVoice(voice);
            x1_SsdVagStrWork.channels[channelIndex].voice = voice;
            voice->allocation.priority = (voice->allocation.priority & 0xffff) | streamFlags;
            channelIndex++;
        } while (channelIndex < x1_SsdVagStrWork.channel_count);
    }
    x1_sound_hw_unlock();
}

void x1_SsdFreeVoiceVagStream(void) {
    int channel;

    for (channel = 0; channel < x1_SsdVagStrWork.channel_count; channel++) {
        SsdVoice *voice = x1_SsdVagStrWork.channels[channel].voice;
        if (voice != 0) {
            if (voice->channel == 0)
                x1_SsdCutoffUnlinkVoice(voice);
            x1_SsdVagStrWork.channels[channel].voice = 0;
        }
    }
}
