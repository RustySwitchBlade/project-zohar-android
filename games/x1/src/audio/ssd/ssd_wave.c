#include "ssd/ssd_wave.h"
#include "ssd/ssd_chan.h"
#include "ssd/ssd_dma.h"
#include "ssd/ssd_err.h"
#include "ssd/ssd_init.h"
#include "ssd/ssd_mem.h"
#include "ssd/ssd_voic.h"

typedef struct SsdWaveChunk {
    unsigned short type;
    unsigned short size;
    unsigned char unmodeled_04[12];
} SsdWaveChunk;

typedef struct SsdWaveFileHeader {
    unsigned int signature;
    unsigned char unmodeled_04[12];
    unsigned short flags;
    unsigned short bank_id;
    unsigned char sample_count;
    unsigned char program_count;
    unsigned char unmodeled_16[10];
    unsigned int spu_address;
    unsigned int body_size;
    unsigned int body_offset;
    unsigned char unmodeled_2c[20];
    SsdWaveChunk first_chunk;
} SsdWaveFileHeader;

int x1_ssd_SsdNextWaveData(void *data, int size);
unsigned int x1_SsdSpuWaveMalloc(const SsdWaveFileHeader *header, unsigned int address);
int x1_SsdDisposeWaveData(SsdWaveBank *wave);
void x1_SsdSetWaveToVoiceControl(SsdVoice *voice, SsdWaveBank *bank, short sample_index);

/*
 * Loads a wave bank from a file image into the sound memory: checks the signature and that
 * the bank is not loaded yet, reserves SPU memory, starts the body transfer, then
 * copies the sample and program metadata into a new bank linked at the tail of the list.
 */
int x1_ssd_SsdAddWaveData(void *data, int size, int spu_address) {
    SsdWaveFileHeader *header;
    void *sample_data;
    void *program_data;
    int sample_size;
    int program_size;
    SsdWaveChunk *chunk;
    int scanning;
    int chunk_size;
    int transfer_size;
    SsdWaveBank *wave;
    char *metadata;
    SsdWaveBank **tail;

    x1_SsdWork.wave_transfer.next_spu_address = 0;
    header = data;
    if (header->signature != SSD_WAVE_FILE_SIGNATURE) {
        x1_SsdErrorProc(SSD_ERROR_BAD_SIGNATURE, x1_SsdPtrToOffset(header));
        if (x1_SsdWork.wave_transfer.callback != 0)
            x1_SsdWork.wave_transfer.callback(SSD_WAVE_RESULT_FAILED, x1_SsdWork.wave_transfer.argument);
        return -1;
    }
    if (x1_SsdGetWSPtrBank(header->bank_id) != 0) {
        x1_SsdWarringProc(SSD_WARNING_WAVE_BANK_LOADED, header->bank_id);
        if (x1_SsdWork.wave_transfer.callback != 0)
            x1_SsdWork.wave_transfer.callback(SSD_WAVE_RESULT_FAILED, x1_SsdWork.wave_transfer.argument);
        return header->bank_id;
    }
    /* Walk the chunk list for the sample and program metadata. The data after the END chunk is the body. */
    program_data = 0;
    sample_data = 0;
    program_size = 0;
    sample_size = 0;
    chunk = &header->first_chunk;
    scanning = 1;
    do {
        chunk_size = chunk->size;
        switch (chunk->type) {
        case SSD_WAVE_CHUNK_SAMPLES:
            sample_data = chunk + 1;
            sample_size = chunk_size - sizeof(SsdWaveChunk);
            break;
        case SSD_WAVE_CHUNK_PROGRAMS:
            program_data = chunk + 1;
            program_size = chunk_size - sizeof(SsdWaveChunk);
            break;
        case SSD_WAVE_CHUNK_END: scanning = 0; break;
        }
        /* Variable-size on-disk records advance by their declared byte length. */
        chunk = (SsdWaveChunk *)((char *)chunk + chunk_size);
    } while (scanning);

    spu_address = x1_SsdSpuWaveMalloc(header, spu_address);
    if (spu_address == 0) {
        x1_SsdErrorProc(SSD_ERROR_NO_SPU_MEMORY, header->bank_id);
        if (x1_SsdWork.wave_transfer.callback != 0)
            x1_SsdWork.wave_transfer.callback(SSD_WAVE_RESULT_FAILED, x1_SsdWork.wave_transfer.argument);
        return SSD_ERROR_NO_SPU_MEMORY;
    }
    wave = x1_SsdNewPtr2(sample_size + program_size + sizeof(SsdWaveBank));
    if (wave == 0) {
        x1_SsdSpuMFree(spu_address);
        x1_SsdErrorProc(SSD_ERROR_NO_MEMORY, header->bank_id);
        if (x1_SsdWork.wave_transfer.callback != 0)
            x1_SsdWork.wave_transfer.callback(SSD_WAVE_RESULT_FAILED, x1_SsdWork.wave_transfer.argument);
        return SSD_ERROR_NO_MEMORY;
    }
    /* Send the body bytes already in this buffer. SsdNextWaveData continues after them. The bytes are in the
     * sound memory, and the transfer callback has run, when the write returns. */
    transfer_size = size - header->body_offset;
    x1_SsdSpuDmaWrite(spu_address, chunk, transfer_size, x1_SsdWork.wave_transfer.callback,
                      x1_SsdWork.wave_transfer.argument);
    x1_SsdWork.wave_transfer.next_spu_address = spu_address + transfer_size;
    wave->signature = SSD_WAVE_BANK_SIGNATURE;
    wave->bank_id = header->bank_id;
    wave->sample_count = header->sample_count;
    wave->program_count = header->program_count;
    wave->spu_address = spu_address;
    wave->body_size = header->body_size;
    metadata = (char *)(wave + 1);
    wave->samples = (SsdWaveSample *)metadata;
    x1_SsdMemoryCopy(metadata, sample_data, sample_size);
    metadata += sample_size;
    wave->programs = metadata;
    x1_SsdMemoryCopy(metadata, program_data, program_size);
    /* Link the bank at the tail under the driver mutex, so the tick never sees the list half-updated. */
    x1_sound_hw_lock();
    tail = &x1_SsdWork.wave_banks;
    while (*tail != 0)
        tail = &(*tail)->next;
    *tail = wave;
    wave->next = 0;
    x1_sound_hw_unlock();
    x1_SsdWork.wave_transfer.bank_id = wave->bank_id;
    return wave->bank_id;
}

/* Sends the next block of wave body data to the SPU, at the address after the previous transfer. */
int x1_ssd_SsdNextWaveData(void *data, int size) {
    SsdWaveTransferState *state = &x1_SsdWork.wave_transfer;
    unsigned int address = state->next_spu_address;
    if (address == 0) {
        x1_SsdWarringProc(SSD_WARNING_NO_WAVE_TRANSFER, 0);
        if (state->callback != 0)
            state->callback(SSD_WAVE_RESULT_FAILED, state->argument);
        return SSD_WARNING_NO_WAVE_TRANSFER;
    }
    x1_SsdSpuDmaWrite(address, data, size, state->callback, state->argument);
    state->next_spu_address = address + size;
    return state->bank_id;
}

/*
 * Allocates SPU memory for the wave body and returns its address, or 0 when none is free.
 * SSD_WAVE_ADDRESS_ANY lets the allocator choose. Otherwise the header's address is used:
 * in a registered segment when it matches a segment mode, else as a dynamic address when
 * the header's dynamic-address flag is set, else as a fixed address.
 */
unsigned int x1_SsdSpuWaveMalloc(const SsdWaveFileHeader *header, unsigned int address) {
    unsigned int size;
    unsigned int result;
    unsigned int segment;
    int i;
    if (address == 0)
        address = header->spu_address;
    else if (address == SSD_WAVE_ADDRESS_ANY)
        address = 0;
    size = header->body_size;
    if (address == 0) {
        result = x1_SsdSpuMalloc(size, SSD_SPU_BLOCK_WAVE);
    } else {
        segment = 0;
        address = header->spu_address;
        for (i = 0; i < SSD_SEGMENT_MODE_COUNT; i++) {
            if (x1_SsdWork.segment_modes[i].address == address) {
                segment = x1_SsdWork.segment_modes[i].size;
                break;
            }
        }
        if (segment != 0) {
            result = x1_SsdSpuMallocAdrsSegment(size, address, segment, SSD_SPU_BLOCK_WAVE);
        } else if (header->flags & SSD_WAVE_FLAG_DYNAMIC_ADDRESS) {
            result = x1_SsdSpuMallocAdrsDynamic(size, address, SSD_SPU_BLOCK_WAVE);
        } else {
            result = x1_SsdSpuMallocAdrs(size, address, SSD_SPU_BLOCK_WAVE);
        }
    }
    return result;
}

/* Frees the loaded wave bank with the given id, or reports it as not found. */
int x1_ssd_SsdDisposeWaveBank(unsigned short bank) {
    int result;
    SsdWaveBank *wave = x1_SsdGetWSPtrBank(bank);
    if (wave != 0) {
        x1_SsdDisposeWaveData(wave);
        result = 0;
    } else {
        x1_SsdWarringProc(SSD_ERROR_WAVE_BANK_NOT_FOUND, bank);
        result = SSD_ERROR_WAVE_BANK_NOT_FOUND;
    }
    return result;
}

/* Unlinks a wave bank from the list, frees its SPU memory, then frees the bank itself. */
int x1_SsdDisposeWaveData(SsdWaveBank *wave) {
    SsdWaveBank *x1_cursor = x1_SsdWork.wave_banks;
    SsdWaveBank *previous = 0;
    while (x1_cursor != 0) {
        if (x1_cursor == wave)
            break;
        previous = x1_cursor;
        x1_cursor = previous->next;
    }
    if (x1_cursor == 0) {
        x1_SsdErrorProc(SSD_ERROR_WAVE_BANK_NOT_FOUND, x1_SsdPtrToOffset(wave));
        return SSD_ERROR_WAVE_BANK_NOT_FOUND;
    }
    x1_sound_hw_lock();
    if (previous != 0)
        previous->next = wave->next;
    else
        x1_SsdWork.wave_banks = wave->next;
    x1_sound_hw_unlock();
    if (wave->spu_address != x1_SsdSpuMFree(wave->spu_address))
        x1_SsdErrorProc(SSD_ERROR_WAVE_SPU_FREE, x1_SsdPtrToOffset(wave));
    x1_SsdDisposePtr(wave);
    return 0;
}

/* Returns the bank id when a wave bank with that id is loaded, else -1. */
int x1_ssd_SsdCheckWaveData(int bank) {
    SsdWaveBank *wave;
    for (wave = x1_SsdWork.wave_banks; wave != 0; wave = wave->next) {
        if (wave->bank_id == bank)
            return bank;
    }
    return -1;
}

SsdWaveBank *x1_SsdGetWSPtrSpuAdrs(unsigned int address) {
    SsdWaveBank *wave;
    for (wave = x1_SsdWork.wave_banks; wave != 0; wave = wave->next) {
        if (wave->spu_address == address)
            break;
    }
    return wave;
}

SsdWaveBank *x1_SsdGetWSPtrBank(int bank) {
    SsdWaveBank *wave;
    for (wave = x1_SsdWork.wave_banks; wave != 0; wave = wave->next) {
        if (wave->bank_id == bank)
            return wave;
    }
    return 0;
}

/*
 * Copies a sample's start and loop addresses, envelope, volume, pan and base pitch
 * into the voice, and clears its transpose. Does nothing when bank is null.
 */
void x1_SsdSetWaveToVoiceControl(SsdVoice *voice, SsdWaveBank *bank, short sample_index) {
    SsdWaveSample *sample;
    unsigned int body_offset;
    unsigned short adsr1;
    unsigned short adsr2;
    if (bank != 0) {
        sample = &bank->samples[sample_index];
        body_offset = sample->body_offset;
        voice->sample_start = body_offset + bank->spu_address;
        voice->loop_start = body_offset + sample->loop_offset;
        adsr1 = sample->adsr1;
        adsr2 = sample->adsr2;
        voice->wave_index = sample_index;
        voice->adsr2 = adsr2;
        voice->adsr1 = adsr1;
        voice->release_rate = adsr2 & SSD_ADSR2_RELEASE_RATE_MASK;
        voice->base_velocity = sample->volume;
        voice->base_panpot = sample->pan;
        voice->base_note = sample->base_pitch;
        voice->transpose = 0;
    }
}

/* Stores the callback and its argument for wave transfers. */
void x1_SsdSetWaveTransCallback(SsdWaveTransferCallback callback, void *argument) {
    x1_SsdWork.wave_transfer.callback = callback;
    x1_SsdWork.wave_transfer.argument = argument;
}
