#include "ssd/ssd_init.h"
#include "ssd/ssd_chan.h"
#include "ssd/ssd_data.h"
#include "ssd/ssd_dev.h"
#include "ssd/ssd_midi.h"
#include "ssd/ssd_pcm.h"
#include "ssd/ssd_sec.h"
#include "ssd/ssd_seq.h"
#include "ssd/ssd_vag.h"
#include "ssd/ssd_voic.h"
#include "x1_text.h"

#define SSD_RANDOM_SEED 0x12345678
#define SSD_REVERB_DEPTH 10240
#define SSD_REVERB_END_CORE1 0x1e0000

SsdGlobalWork x1_SsdWork;

unsigned int x1_SsdMainInterruptProcess(void *argument);
int x1_SsdInitInterrupt(void);
int x1_SsdInitTimer(void);
void x1_SsdQuitInterrupt(void);
void x1_SsdQuitTimer(void);

/* Name and version 2.5 of the driver, which the original carried as its module identity. */
typedef struct ModuleInfo {
    const char *name;
    unsigned short version;
} ModuleInfo;

ModuleInfo x1_ssd_Module = {X1_TEXT_CELL(X1_TEXT_SSD_SSD_MODULE_NAME_SUZUKISOUNDDRIVER), 0x0205};

/* Entry point of the original module: prints the driver version. The original also registered
 * the driver's functions as a library for the remote module. They are ordinary functions here. */
int x1_SsdStart(int argc, char **argv) {
    printf("SSD Ver 2.5.0.020108,%04x.%02x\n", 96, 1);
    return 0;
}

SsdGlobalWork *x1_SsdGetGlobalWorkPtr(void) {
    return &x1_SsdWork;
}

/*
 * Initializes the driver over memory (size bytes): resets the work area, sets up the
 * managers, interrupts, timer and output, and the two reverb cores. Returns 0 with an
 * error when the driver is already initialized.
 *
 * The hardware layer must be started first (x1_sound_hw_start). memory becomes the driver's
 * heap. Its records hold pointers of the host, so they are larger than in the original:
 * the caller should give about twice the 0x20000 bytes the game asked for.
 */
void *x1_ssd_SsdInit(void *memory, unsigned int size, int mode) {
    int flags;
    SsdReverbState *reverb;
    unsigned int reverb_size;
    printf("Ssd init  Suzuki sound driver  version 2.5\n");
    if ((x1_SsdWork.flags & SSD_FLAG_INITIALIZED) != 0) {
        x1_SsdErrorProc(SSD_ERROR_ALREADY_INITIALIZED, 0);
        return 0;
    }
    /* The tick starts part way through this function. It waits here until the driver is complete. */
    x1_sound_hw_lock();
    flags = SSD_FLAG_INITIALIZED | 0xe00 | SSD_FLAG_ENABLED;
    if (mode & SSD_INIT_TIMER_LOCKED)
        flags |= SSD_FLAG_TIMER_LOCKED;
    x1_SsdWork.flags = flags;
    x1_SsdWork.random_state = SSD_RANDOM_SEED;
    x1_SsdWork.sequences = 0;
    x1_SsdWork.effect_sequence = 0;
    x1_SsdWork.effect_sets = 0;
    x1_SsdWork.wave_banks = 0;
    x1_SsdWork.devices = 0;
    x1_SsdWork.interrupt_count = 0;
    x1_SsdWork.wave_interrupt_count = 0;
    x1_SsdWork.stream_interrupt_count = 0;
    x1_SsdWork.irq_interrupt_count = 0;
    x1_SsdWork.pcm_callback = 0;
    x1_SsdWork.vag_callback = 0;
    x1_SsdWork.irq_callback = 0;
    x1_SsdMidi.enabled = 0;
    x1_SsdInitMainMemoryManager(memory, size);
    reverb = &x1_SsdWork.cores.reverb[0];
    x1_SsdInitSpuMemoryManager();
    x1_SsdInitDmaManager();
    x1_SsdInitVoiceManager();
    x1_SsdInitTimer();
    x1_SsdInitInterrupt();
    x1_SsdInitOutputControl();
    x1_SsdWork.effect_sequence = x1_SsdMakeEffectSequenceRec(44, 0);
    x1_SsdLinkSequence(x1_SsdWork.effect_sequence);
    /*
     * The work areas of the two reverbs. The voice bank keeps the work buffers of its reverbs
     * itself and reads nothing from these ranges. They stay reserved so that the map of the
     * sound memory, and with it the place of every wave bank, is the original one.
     */
    reverb_size = x1_SpuReverbWorkSize[SSD_REVERB_ROOM_DEFAULT];
    x1_SsdWork.reverb_clear_result = 0;
    reverb->work_end = SSD_SPU_RAM_SIZE;
    reverb->mode = SSD_REVERB_MODE_NONE;
    reverb->work_handle = x1_SsdSpuMallocAdrs(reverb_size, SSD_SPU_RAM_SIZE - reverb_size, SSD_SPU_BLOCK_REVERB_CORE0);
    reverb = &x1_SsdWork.cores.reverb[1];
    reverb_size = x1_SpuReverbWorkSize[SSD_REVERB_ROOM_DEFAULT];
    reverb->work_end = SSD_REVERB_END_CORE1;
    reverb->mode = SSD_REVERB_MODE_NONE;
    reverb->work_handle =
        x1_SsdSpuMallocAdrs(reverb_size, SSD_REVERB_END_CORE1 - reverb_size, SSD_SPU_BLOCK_REVERB_CORE1);
    x1_ssd_SsdSetReverbParameter(SSD_REVERB_ROOM_DEFAULT, SSD_REVERB_DEPTH, 0, 0);
    x1_ssd_SsdSetReverbParameter(SSD_REVERB_MODE_CORE1 | SSD_REVERB_ROOM_DEFAULT, SSD_REVERB_DEPTH, 0, 0);
    x1_SsdSetReverb(0, 1);
    x1_SsdSetReverb(1, 1);
    x1_SsdReverbClearCompleted(1, 1);
    x1_SsdEnableReverbParam(0);
    x1_SsdEnableReverbParam(1);
    x1_SsdSpuMalloc(SSD_SPU_STREAM_BASE - SSD_SPU_SYSTEM_SIZE, SSD_SPU_BLOCK_DRIVER);
    x1_SsdWork.stream_buffer = x1_SsdSpuMalloc(SSD_SPU_STREAM_SIZE, SSD_SPU_BLOCK_STREAM);
    x1_SsdWork.stream_buffer_size = 32768;
    x1_sound_hw_unlock();
    return memory;
}

/* Shuts the driver down and returns the memory area it was initialized over, or 0 if it was not initialized. */
void *x1_ssd_SsdQuit(void) {
    void *memory;
    x1_sound_hw_lock();
    if (x1_SsdWork.flags & SSD_FLAG_INITIALIZED) {
        x1_SsdWork.flags = 0;
        x1_SsdQuitInterrupt();
        x1_SsdQuitTimer();
        x1_SsdCompellingKeyoff();
        memory = x1_SsdWork.main_memory.first;
        x1_SsdWork.errors.function_code = 0;
        x1_SsdWork.errors.sequence_code = 0;
        x1_SsdWork.errors.detail = 0;
    } else {
        x1_SsdErrorProc(SSD_ERROR_NOT_INITIALIZED, 0);
        memory = 0;
    }
    x1_sound_hw_unlock();
    return memory;
}

/* The hardware layer's handlers take one argument. These pass the calls on to the driver's handlers. */
static void SsdTimerHandler(void *argument) {
    x1_SsdMainInterruptProcess(argument);
}

static void SsdAddressHandler(void *argument) {
    x1_SsdIrqInterruptProcess(SSD_STREAM_CORE + 1, argument);
}

/*
 * Installs the handler of the interrupt at a sound memory address. The original also
 * installed the handler of finished wave transfers here. Transfers complete inside the
 * call that starts them, so that handler is called directly (see ssd_dma.c).
 */
int x1_SsdInitInterrupt(void) {
    x1_sound_hw_address_handler(SsdAddressHandler, &x1_SsdWork);
    return 0;
}

/*
 * Starts the driver's tick. The original set a hardware timer to 2 ms, so the driver ran
 * 500 times per second. Here the tick runs inside the mix every X1_SOUND_HW_TICK_FRAMES
 * output frames (96 at 48 kHz), which is the same 2 ms in sample time. timer_interval
 * holds that frame count instead of the timer's clock count.
 */
int x1_SsdInitTimer(void) {
    x1_SsdWork.timer_interval = X1_SOUND_HW_TICK_FRAMES;
    x1_SsdWork.timer_id = 0;
    x1_sound_hw_tick_set(SsdTimerHandler, &x1_SsdWork);
    return 0;
}

/* Removes the handler of the address interrupt. */
void x1_SsdQuitInterrupt(void) {
    x1_sound_hw_address_enable(0);
    x1_sound_hw_address_handler(0, 0);
}

/* Stops the tick. */
void x1_SsdQuitTimer(void) {
    x1_sound_hw_tick_set(0, 0);
    printf("SSD2 - Release timer interrupt.\n");
}

/* Resumes all devices and streams and restores the master volume. */
void x1_ssd_SsdResume(void) {
    x1_sound_hw_lock();
    x1_SsdResumeDeviceAll();
    x1_SsdResumePcmStream();
    x1_SsdResumeVagStream();
    x1_sound_hw_master_volume(0, x1_SsdWork.master_volume.left & 0x7fff, x1_SsdWork.master_volume.right & 0x7fff);
    x1_sound_hw_master_volume(1, x1_SsdWork.master_volume.left & 0x7fff, x1_SsdWork.master_volume.right & 0x7fff);
    x1_SsdWork.flags &= ~SSD_FLAG_SUSPENDED;
    x1_sound_hw_unlock();
    printf("Ssd resume\n");
}

/* Suspends all devices and streams and mutes the master volume. */
void x1_ssd_SsdSuspend(void) {
    x1_sound_hw_lock();
    x1_SsdSuspendDeviceAll();
    x1_SsdSuspendPcmStream();
    x1_SsdSuspendVagStream();
    x1_sound_hw_master_volume(0, 0, 0);
    x1_sound_hw_master_volume(1, 0, 0);
    x1_SsdWork.flags |= SSD_FLAG_SUSPENDED;
    x1_sound_hw_unlock();
    printf("Ssd suspend\n");
}

/* Starts the tick and sets the enabled flag, unless the timer is locked or the driver is already enabled. */
void x1_SsdEnable(void) {
    if (!(x1_SsdWork.flags & SSD_FLAG_TIMER_LOCKED)) {
        if (!(x1_SsdWork.flags & SSD_FLAG_ENABLED)) {
            x1_sound_hw_tick_run(1);
            x1_SsdWork.flags |= SSD_FLAG_ENABLED;
        }
    }
}

/* Stops the tick and clears the enabled flag, unless the timer is locked or the driver is not enabled. */
void x1_SsdDisable(void) {
    if (!(x1_SsdWork.flags & SSD_FLAG_TIMER_LOCKED)) {
        if (x1_SsdWork.flags & SSD_FLAG_ENABLED) {
            x1_sound_hw_tick_run(0);
            x1_SsdWork.flags &= ~SSD_FLAG_ENABLED;
        }
    }
}

/* Advances the random state and returns its low 15 bits. */
int x1_SsdGetRSRandom(void) {
    int state = x1_SsdWork.random_state;
    state ^= state << 17;
    state ^= state >> 15;
    x1_SsdWork.random_state = state;
    return state & 0x7fff;
}

/* The tick: runs the sequencer's interrupt process and returns the tick interval. */
unsigned int x1_SsdMainInterruptProcess(void *argument) {
    SsdGlobalWork *work = argument;
    x1_SsdSeqInterruptProcess(work);
    return work->timer_interval;
}

/* Appends process to the end of the process list and returns it. */
SsdProc *x1_SsdLinkProc(SsdProc *process, SsdProcCallback callback, void *argument) {
    SsdProc *tail;
    process->kind = SSD_PROC_LINKED;
    process->flags = 0;
    process->callback = callback;
    process->argument = argument;
    process->next = 0;
    tail = x1_SsdWork.processes;
    if (tail) {
        while (tail->next)
            tail = tail->next;
        tail->next = process;
    } else {
        x1_SsdWork.processes = process;
    }
    return process;
}

/* Removes process from the process list. */
void x1_SsdUnlinkProc(SsdProc *process) {
    SsdProc *previous = x1_SsdWork.processes;
    if (process == 0 || previous == 0) {
        if (process != 0) {
            process->next = 0;
            process->kind = 0;
        }
        return;
    }
    if (previous == process) {
        x1_SsdWork.processes = process->next;
    } else {
        while (previous->next != 0 && previous->next != process)
            previous = previous->next;
        if (previous->next == process)
            previous->next = process->next;
    }
    process->next = 0;
    process->kind = 0;
}

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(x1_ssd_Module.name, X1_TEXT_SSD_SSD_MODULE_NAME_SUZUKISOUNDDRIVER),
};
X1_TEXT_CELLS(x1_text_cells)
