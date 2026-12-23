/* Runtime: cooperative threads, the frame clock and the float mode of game code. */
#ifndef ZOHAR_ZRT_H
#define ZOHAR_ZRT_H

#include "zohar/zbase.h"

ZOHAR_EXTERN_C_BEGIN

/* ---- Cooperative threads ----
 * The game's system threads run one at a time and hand over at fixed points.
 * Here they are operating system threads that pass a baton: exactly one runs,
 * the others sleep in the kernel, so game code still needs no locks. */
typedef struct ZrtCoop ZrtCoop;

/* Creates the threads. They start when zrt_coop_run is called, thread 0 first.
 * Every thread enters the float mode of game code before its entry runs. */
ZrtCoop *zrt_coop_create(int count, void (*const entries[])(void), const size_t stack_sizes[]);
/* Runs the threads and returns the exit reason once one of them asks to exit.
 * The calling thread only waits. The other threads stay parked for the rest of the process. */
int zrt_coop_run(ZrtCoop *c);
/* Gives the thread that calls zrt_coop_run a turn after the last cooperative thread of each
 * round: the function runs there while every cooperative thread waits. The platform's event
 * handling lives on that thread. Set before zrt_coop_run. */
void zrt_coop_set_main_turn(ZrtCoop *c, void (*turn)(void *user), void *user);
/* Hands the baton to the next thread in order and returns when it comes back. */
void zrt_coop_yield(void);
/* Asks zrt_coop_run to return. Does not come back when called from a cooperative thread. */
void zrt_coop_request_exit(int reason);
/* Index of the calling cooperative thread, or -1 on any other thread. */
int zrt_coop_current(void);
/* Number of hand-overs so far. */
uint64_t zrt_coop_rotations(const ZrtCoop *c);
/* Who holds the baton now, for a watcher on another thread (zrt_watchdog.h): the index of a
 * cooperative thread, ZRT_COOP_MAIN_TURN while the thread that called zrt_coop_run has its turn,
 * or -1 when no threads run. Any thread. */
enum { ZRT_COOP_MAIN_TURN = -2 };
int zrt_coop_holder(void);
/* Calls idle(user) on the thread that runs zrt_coop_run while it waits for a round that has
 * lasted longer than period_ns, then again every period_ns until the round ends: the platform's
 * events can still be looked at there while a cooperative thread does not hand over. idle must
 * not touch what the cooperative threads use. Applies to every runner of the process, from its
 * next wait; null stops it. Any thread. */
void zrt_coop_set_idle(uint64_t period_ns, void (*idle)(void *user), void *user);

/* ---- Frame clock ----
 * The clock decides when the next logic frame may start. A frame takes the
 * number of display fields asked for, or more when the work was late. */
typedef enum ZrtClockMode {
    ZRT_CLOCK_TIMER = 0,   /* a high-resolution timer */
    ZRT_CLOCK_DISPLAY = 1, /* meant to follow presentation. Nothing drives it: it waits on the timer */
    ZRT_CLOCK_AUDIO = 2,   /* follows the audio device's sample count */
    ZRT_CLOCK_STEP = 3     /* deterministic: every frame is on time and nothing waits */
} ZrtClockMode;

/* The field period in nanoseconds. The default is 1001/60000 s (59.94 fields per second). */
void zrt_clock_set_field_period_ns(uint64_t period_ns);
uint64_t zrt_clock_field_period_ns(void);
void zrt_clock_set_mode(ZrtClockMode mode);
ZrtClockMode zrt_clock_mode(void);
/* The time source of the audio mode: nanoseconds of sound played since the stream started. */
void zrt_clock_set_audio_source(uint64_t (*played_ns)(void *user), void *user);
/* Blocks, without spinning, until the frame that began at the previous call has lasted
 * fields_per_frame fields. When the work took longer, returns at once and stores in *late
 * the number of extra fields that went by. */
void zrt_clock_wait_frame(int fields_per_frame, int *late);
/* The same for a rendered frame that lasts num / den of fields_per_frame fields. A logic frame is
 * counted only when tick is set. A frame that ends late is not stretched to a field: the next one
 * starts at once, and *late gets the whole fields that went by. Returns what the frame lasted in
 * millionths of a frame of fields_per_frame fields, at most 1000000: its share when it ended on
 * time and more when it was late, so that the game can take the time it lost in its next step. */
uint32_t zrt_clock_wait_span(int fields_per_frame, uint32_t num, uint32_t den, bool tick, int *late);
/* Ends a rendered frame without waiting, for a picture rate that nothing fixes, and returns
 * how long it lasted in millionths of a frame of fields_per_frame fields, 1 to 1000000. The first
 * frame after a start or a restart of the clock counts as a 60th of a second. A logic frame is
 * counted only when tick is set. */
uint32_t zrt_clock_mark_span(int fields_per_frame, bool tick);
/* Lengthens the frame that the last wait ended by one field, the same way, without counting a
 * logic frame: for a frame that must end on a field of a given parity. */
void zrt_clock_wait_field(int *late);
/* Forgets the previous frame's start, after a pause or a long load. */
void zrt_clock_restart(void);
/* Logic frames counted since the start. */
uint64_t zrt_clock_frame_count(void);
/* The time that the frames of the step mode have lasted so far: the sum of the fields each of
 * them asked for. It stands in for the wall clock in a deterministic run and does not move in
 * the other modes. */
uint64_t zrt_clock_step_ns(void);
/* Cumulative unscaled logic/game time in nanoseconds across all counted logic frames. */
uint64_t zrt_clock_logic_ns(void);
/* The work time of the logic frames that ended since the last call, oldest first, in
 * microseconds: for each frame the time from the end of the previous frame's wait to the start
 * of its own, which is what the frame cost without the pacing. At most max are written and their
 * count is returned. The clock keeps the last 8192 between calls. */
int zrt_clock_take_work_us(uint32_t *out, int max);
/* The fields that the last logic frame asked for: 2 for a game that runs at half the field
 * rate. 0 before the first frame. */
int zrt_clock_frame_fields(void);

/* ---- Game speed, for testing ----
 * The program's clock runs the game slower or faster, or holds it, without the game knowing:
 * a frame still asks for its fields, and the timer waits for fields that are shorter or longer.
 * Only the timer and display modes change. The step mode, where nothing waits, and the audio
 * mode, where a movie follows its own sound, keep their pace. Changing speed preserves the
 * current frame's progress (and keeps the audio timeline continuous in audio mode) so toggling
 * speed neither drops a frame wait nor counts a frame as late. Any thread. */
#define ZRT_SPEED_NORMAL 100
/* The speed in percent of the normal pace, 10 to 1000: 50 for half speed, 200 for double. */
void zrt_clock_set_speed(int percent);
int zrt_clock_speed(void);
/* Pausing holds the game between two logic frames: the program asks zrt_clock_holding at its
 * turn and keeps the game's threads waiting while it is true. */
void zrt_clock_set_paused(bool paused);
bool zrt_clock_paused(void);
/* Lets this many more logic frames run and then holds again: pauses first when the game runs. */
void zrt_clock_step(int frames);
/* True while the game is paused and the frames that zrt_clock_step allowed have run. */
bool zrt_clock_holding(void);
/* Running totals of the clock since the start, read without taking anything away, so that any
 * number of watchers can follow them by differences. Any thread. */
typedef struct ZrtClockCounters {
    uint64_t frames;          /* logic frames (zrt_clock_frame_count) */
    uint64_t late_frames;     /* frames whose wait began after their deadline: the pacing slipped */
    uint64_t late_fields;     /* the extra fields those frames lasted */
    uint64_t slow_frames;     /* frames whose own work took longer than the fields they asked for */
    uint32_t last_work_us;    /* the work time of the latest frame */
    uint32_t last_budget_us;  /* what the latest frame asked for: its fields times the field period */
    uint64_t restarts;        /* restarts of the clock: pauses, long loads, changes of the game speed */
    int speed_percent;        /* zrt_clock_speed */
    bool paused;              /* zrt_clock_paused */
} ZrtClockCounters;
void zrt_clock_counters(ZrtClockCounters *out);

/* ---- Float mode ----
 * Game code runs with the console's float behavior where the processor can provide it:
 * results rounded toward zero and tiny values flushed to zero. */
void zrt_float_mode_enter(void);
/* Leaves the float mode for a computation that the console did in software with ordinary
 * rounding (its double arithmetic). Returns a token for zrt_float_mode_resume. */
uint32_t zrt_float_mode_suspend(void);
void zrt_float_mode_resume(uint32_t token);
/* True when the calling thread is in the float mode of zrt_float_mode_enter: rounding toward
 * zero, and tiny results and inputs flushed to zero where the processor has those controls. A
 * read of the control register: cheap enough for every call of a stage, not for every value. */
bool zrt_float_mode_active(void);
/* ---- The float trap, for developers ----
 * The console's float units have no infinity and no not-a-number, so an operation of a game that
 * would make or meet one on the host gives another result than on the console. With the trap the
 * processor reports every such operation of the cooperative threads: a division by zero, or an
 * invalid operation (0 / 0, infinity times 0, the root of a negative number, a comparison with a
 * not-a-number, a conversion to an integer that does not hold the value). The operation then gives its ordinary
 * result, and the run goes on as without the trap. In code built without ZOHAR_FLOAT_TRAP the
 * compiler may compute lanes or branches that the code does not ask for, which are reported too.
 * Linux on x86-64 only. */
typedef struct ZrtFloatSite {
    uint64_t address;        /* of the instruction, from the start of the program: what addr2line takes */
    bool division_by_zero;   /* else an invalid operation */
    const char *operation;   /* "divide", "multiply", "compare", "convert" and so on */
    bool packed;             /* an instruction on several lanes: a lane that nobody reads may be the cause */
    uint64_t count;
    uint64_t callers[8];     /* of the first time, the nearest first */
    int caller_count;
} ZrtFloatSite;
/* Before zrt_coop_create. False where the trap does not exist. */
bool zrt_float_trap_start(void);
bool zrt_float_trap_running(void);
/* Turns the trap on for the calling thread when it runs. The cooperative threads do it themselves. */
void zrt_float_trap_enter(void);
/* Copies up to max of the places met so far and returns how many there are. Any thread. */
int zrt_float_trap_sites(ZrtFloatSite *out, int max);
/* Float to integer conversion with the console's rule: toward zero, saturating, not-a-number gives the largest value of
 * its sign bit. */
int32_t zrt_float_to_int(float value);

ZOHAR_EXTERN_C_END

#endif
