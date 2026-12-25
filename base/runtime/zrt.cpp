#include "zohar/zrt.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zp_perf_hint.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <condition_variable>
#include <memory>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#include <immintrin.h>
#define ZRT_X86 1
#endif

/* ---- Float mode ---- */

void zrt_float_mode_enter(void) {
#if defined(ZRT_X86)
    /* Round toward zero, flush results to zero, treat tiny inputs as zero. */
    unsigned int csr = _mm_getcsr();
    csr |= 0x6000; /* rounding control: toward zero */
    csr |= 0x8000; /* flush to zero */
    csr |= 0x0040; /* denormals are zero */
    _mm_setcsr(csr);
#elif defined(__aarch64__)
    uint64_t fpcr;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
    fpcr |= (3ull << 22); /* rounding mode: toward zero */
    fpcr |= (1ull << 24); /* flush to zero */
    __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
#else
    std::fesetround(FE_TOWARDZERO);
#endif
}

uint32_t zrt_float_mode_suspend(void) {
#if defined(ZRT_X86)
    unsigned int csr = _mm_getcsr();
    /* Round to nearest, no flushing, and no stops of the float trap: a not-a-number is a value there. */
    _mm_setcsr((csr & ~(0x6000u | 0x8000u | 0x0040u)) | 0x1f80u);
    return csr;
#elif defined(__aarch64__)
    uint64_t fpcr;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
    uint64_t plain = fpcr & ~((3ull << 22) | (1ull << 24));
    __asm__ __volatile__("msr fpcr, %0" : : "r"(plain));
    return static_cast<uint32_t>(fpcr);
#else
    int mode = std::fegetround();
    std::fesetround(FE_TONEAREST);
    return static_cast<uint32_t>(mode);
#endif
}

void zrt_float_mode_resume(uint32_t token) {
#if defined(ZRT_X86)
    _mm_setcsr(token);
#elif defined(__aarch64__)
    uint64_t fpcr = token;
    __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
#else
    std::fesetround(static_cast<int>(token));
#endif
}

bool zrt_float_mode_active(void) {
#if defined(ZRT_X86)
    return (_mm_getcsr() & (0x6000u | 0x8000u | 0x0040u)) == (0x6000u | 0x8000u | 0x0040u);
#elif defined(__aarch64__)
    uint64_t fpcr;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
    return (fpcr & ((3ull << 22) | (1ull << 24))) == ((3ull << 22) | (1ull << 24));
#else
    return std::fegetround() == FE_TOWARDZERO;
#endif
}

int32_t zrt_float_to_int(float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    if (std::isnan(value))
        return (bits & 0x80000000u) ? INT32_MIN : INT32_MAX;
    if (value >= 2147483648.0f)
        return INT32_MAX;
    if (value <= -2147483648.0f)
        return INT32_MIN;
    return static_cast<int32_t>(value);
}

/* ---- Cooperative threads ---- */

struct ZrtCoop {
    std::mutex mutex;
    /* One per thread: passing the baton wakes only the thread that takes it. */
    std::unique_ptr<std::condition_variable[]> turn;
    std::condition_variable finished;
    int count = 0;
    int baton = -1; /* index of the thread that may run, -1 before the start */
    bool exit_requested = false;
    int exit_reason = 0;
    std::atomic<uint64_t> rotations{0};
    std::vector<std::thread> threads;
    std::vector<void (*)(void)> entries;
    void (*main_turn)(void *) = nullptr;
    void *main_user = nullptr;
};

namespace {
const int kMainTurn = -2; /* the baton is with the thread that called zrt_coop_run */
}

namespace {

thread_local ZrtCoop *t_coop = nullptr;
thread_local int t_index = -1;
ZrtCoop *g_coop = nullptr;
/* The baton's holder as zrt_coop_holder tells it, for watchers on other threads. */
std::atomic<int> g_holder{-1};

/* zrt_coop_set_idle */
struct Idle {
    std::mutex mutex;
    void (*idle)(void *) = nullptr;
    void *user = nullptr;
    uint64_t period_ns = 0;
} g_idle;

/* Parks the calling cooperative thread for the rest of the process. */
[[noreturn]] void park_forever(std::unique_lock<std::mutex> &lock, ZrtCoop *c) {
    for (;;)
        c->turn[t_index].wait(lock, [] { return false; });
}

/* Gives the baton to a cooperative thread. The mutex is held. */
void pass_baton(ZrtCoop *c, int index) {
    c->baton = index;
    g_holder.store(index, std::memory_order_relaxed);
    c->turn[index].notify_one();
}

void thread_main(ZrtCoop *c, int index) {
    t_coop = c;
    t_index = index;
    char name[16];
    std::snprintf(name, sizeof(name), "game-%d", index);
    zp_thread_set_name(name);
    zp_perf_hint_thread(ZP_PERF_GAME);
    zrt_float_mode_enter();
    zrt_float_trap_enter();
    {
        std::unique_lock<std::mutex> lock(c->mutex);
        c->turn[index].wait(lock, [&] { return c->baton == index || c->exit_requested; });
        if (c->exit_requested)
            park_forever(lock, c);
    }
    c->entries[static_cast<size_t>(index)]();
    /* An entry that returns ends its thread's part: the baton moves on for good. */
    std::unique_lock<std::mutex> lock(c->mutex);
    pass_baton(c, (index + 1) % c->count);
    park_forever(lock, c);
}

} // namespace

ZrtCoop *zrt_coop_create(int count, void (*const entries[])(void), const size_t stack_sizes[]) {
    /* The system's default stack is larger than any the original asked for. */
    (void)stack_sizes;
    ZrtCoop *c = new ZrtCoop();
    c->count = count;
    c->turn.reset(new std::condition_variable[static_cast<size_t>(count)]);
    for (int i = 0; i < count; i++)
        c->entries.push_back(entries[i]);
    g_coop = c;
    for (int i = 0; i < count; i++)
        c->threads.emplace_back(thread_main, c, i);
    return c;
}

int zrt_coop_run(ZrtCoop *c) {
    zp_perf_hint_thread(ZP_PERF_GAME); /* its turn is part of every round */
    std::unique_lock<std::mutex> lock(c->mutex);
    pass_baton(c, 0);
    auto round_over = [&] { return c->exit_requested || c->baton == kMainTurn; };
    for (;;) {
        uint64_t idle_period_ns;
        {
            std::lock_guard<std::mutex> idle_lock(g_idle.mutex);
            idle_period_ns = g_idle.idle ? g_idle.period_ns : 0;
        }
        if (idle_period_ns) {
            /* A round that lasts long lets this thread look at the platform's events meanwhile. */
            const auto period = std::chrono::nanoseconds(idle_period_ns);
            while (!c->finished.wait_for(lock, period, round_over)) {
                void (*idle)(void *);
                void *idle_user;
                {
                    std::lock_guard<std::mutex> idle_lock(g_idle.mutex);
                    idle = g_idle.idle;
                    idle_user = g_idle.user;
                }
                if (!idle)
                    continue;
                lock.unlock();
                idle(idle_user);
                lock.lock();
            }
        } else {
            c->finished.wait(lock, round_over);
        }
        if (c->exit_requested)
            break;
        /* The round is complete: this thread takes its turn, then the first thread runs again. */
        lock.unlock();
        c->main_turn(c->main_user);
        lock.lock();
        if (c->exit_requested)
            break;
        pass_baton(c, 0);
    }
    g_holder.store(-1, std::memory_order_relaxed);
    int reason = c->exit_reason;
    lock.unlock();
    /* The game threads never unwind: a session ends with its process. */
    for (std::thread &t : c->threads)
        t.detach();
    return reason;
}

void zrt_coop_set_main_turn(ZrtCoop *c, void (*turn)(void *user), void *user) {
    std::lock_guard<std::mutex> lock(c->mutex);
    c->main_turn = turn;
    c->main_user = user;
}

void zrt_coop_set_idle(uint64_t period_ns, void (*idle)(void *user), void *user) {
    std::lock_guard<std::mutex> lock(g_idle.mutex);
    g_idle.idle = idle;
    g_idle.user = user;
    g_idle.period_ns = idle ? period_ns : 0;
}

void zrt_coop_yield(void) {
    ZrtCoop *c = t_coop;
    if (!c)
        return;
    std::unique_lock<std::mutex> lock(c->mutex);
    if (c->exit_requested)
        park_forever(lock, c);
    int next = (t_index + 1) % c->count;
    if (next == 0 && c->main_turn) {
        c->baton = kMainTurn;
        g_holder.store(kMainTurn, std::memory_order_relaxed);
        c->finished.notify_all();
    } else {
        pass_baton(c, next);
    }
    c->rotations.fetch_add(1, std::memory_order_relaxed);
    c->turn[t_index].wait(lock, [&] { return c->baton == t_index || c->exit_requested; });
    if (c->exit_requested)
        park_forever(lock, c);
}

void zrt_coop_request_exit(int reason) {
    ZrtCoop *c = t_coop ? t_coop : g_coop;
    if (!c)
        return;
    std::unique_lock<std::mutex> lock(c->mutex);
    if (!c->exit_requested) {
        c->exit_requested = true;
        c->exit_reason = reason;
    }
    c->finished.notify_all();
    if (t_coop)
        park_forever(lock, c);
}

int zrt_coop_current(void) {
    return t_index;
}

uint64_t zrt_coop_rotations(const ZrtCoop *c) {
    return c->rotations.load();
}

int zrt_coop_holder(void) {
    return g_holder.load(std::memory_order_relaxed);
}

/* ---- Frame clock ---- */

namespace {

struct Clock {
    std::mutex mutex;
    ZrtClockMode mode = ZRT_CLOCK_TIMER;
    uint64_t field_ns = 1001000000000ull / 60000ull;
    bool started = false;
    bool on_time = false;     /* a span met its deadline and none after it took the late way (slightly_late) */
    uint64_t frame_start = 0; /* in the mode's own time base */
    uint64_t last_end_ns = 0; /* wall time when the last wait returned */
    std::atomic<uint64_t> frames{0};
    std::atomic<uint64_t> step_ns{0};
    std::atomic<uint64_t> logic_ns{0};
    /* Fractional logic-frame accumulator (guarded by mutex) so zrt_clock_logic_ns stays smooth
     * across sub-frames AND never loses time when high-FPS frames run late (actual > planned). */
    bool logic_frac_open = false;
    uint64_t logic_frac_total_ns = 0;
    uint64_t logic_frac_added_ns = 0;
    std::atomic<int> frame_fields{0};
    /* Game speed: the percent of the normal pace, the pause, and the logic frame up to which a
     * paused game may still run. */
    std::atomic<int> speed{ZRT_SPEED_NORMAL};
    std::atomic<bool> paused{false};
    std::atomic<uint64_t> release_frame{0};
    uint64_t (*audio_ns)(void *) = nullptr;
    void *audio_user = nullptr;
};

Clock g_clock;

/* The work time of the frames since zrt_clock_take_work_us last took it. */
struct WorkTimes {
    std::mutex mutex;
    uint64_t wait_end_ns = 0; /* when the last wait returned, 0 before the first */
    std::vector<uint32_t> us;
} g_work;

const size_t kWorkKept = 8192;

/* zrt_clock_counters: running totals, written by the thread that waits for the frames. */
struct Counters {
    std::atomic<uint64_t> late_frames{0}, late_fields{0}, slow_frames{0}, restarts{0};
    std::atomic<uint32_t> last_work_us{0}, last_budget_us{0};
} g_counters;

} // namespace

void zrt_clock_set_field_period_ns(uint64_t period_ns) {
    std::lock_guard<std::mutex> lock(g_clock.mutex);
    if (period_ns > 0)
        g_clock.field_ns = period_ns;
}

uint64_t zrt_clock_field_period_ns(void) {
    std::lock_guard<std::mutex> lock(g_clock.mutex);
    return g_clock.field_ns;
}

void zrt_clock_set_mode(ZrtClockMode mode) {
    std::lock_guard<std::mutex> lock(g_clock.mutex);
    if (g_clock.mode != mode) {
        g_clock.mode = mode;
        g_clock.started = false; /* the time base changes */
        g_clock.last_end_ns = 0;
    }
}

ZrtClockMode zrt_clock_mode(void) {
    std::lock_guard<std::mutex> lock(g_clock.mutex);
    return g_clock.mode;
}

void zrt_clock_set_audio_source(uint64_t (*played_ns)(void *user), void *user) {
    std::lock_guard<std::mutex> lock(g_clock.mutex);
    g_clock.audio_ns = played_ns;
    g_clock.audio_user = user;
    if (g_clock.mode == ZRT_CLOCK_AUDIO) {
        g_clock.started = false;
        g_clock.last_end_ns = 0;
    }
}

void zrt_clock_restart(void) {
    {
        std::lock_guard<std::mutex> lock(g_clock.mutex);
        g_clock.started = false;
        g_clock.last_end_ns = 0;
        g_clock.logic_frac_open = false;
        g_clock.logic_frac_total_ns = 0;
        g_clock.logic_frac_added_ns = 0;
    }
    g_counters.restarts.fetch_add(1, std::memory_order_relaxed);
    zp_perf_hint_forget();
    /* The pause is not the work of the frame that follows it. */
    std::lock_guard<std::mutex> lock(g_work.mutex);
    g_work.wait_end_ns = 0;
}

uint64_t zrt_clock_frame_count(void) {
    return g_clock.frames.load();
}

uint64_t zrt_clock_step_ns(void) {
    return g_clock.step_ns.load();
}

uint64_t zrt_clock_logic_ns(void) {
    return g_clock.logic_ns.load();
}

int zrt_clock_frame_fields(void) {
    return g_clock.frame_fields.load();
}

void zrt_clock_set_speed(int percent) {
    percent = std::clamp(percent, 10, 1000);
    std::lock_guard<std::mutex> lock(g_clock.mutex);
    const int old_speed = g_clock.speed.exchange(percent);
    if (old_speed == percent)
        return;
    g_counters.restarts.fetch_add(1, std::memory_order_relaxed);
    if (!g_clock.started)
        return;
    /* In audio mode the time base is unscaled audio nanoseconds: changing speed does not alter
     * the frame grid, so keep frame_start intact to avoid skipping a frame on every toggle. */
    if (g_clock.mode == ZRT_CLOCK_AUDIO || g_clock.mode == ZRT_CLOCK_STEP)
        return;
    /* In timer/display mode, preserve the fractional progress already made in the current frame
     * at old_speed so toggling speed never skips a frame wait or injects a ~33 ms A/V step.
     * Any unrecovered catch-up debt from before last_end_ns is dropped on speed transitions. */
    const uint64_t now = zp_time_ns();
    const uint64_t origin = std::max(g_clock.frame_start, g_clock.last_end_ns);
    if (now < origin || now - origin > 500000000ull) {
        g_clock.started = false;
        g_clock.last_end_ns = 0;
        return;
    }
    const uint64_t dt = now - origin;
    const uint64_t scaled_dt =
        dt <= UINT64_MAX / static_cast<uint64_t>(old_speed)
            ? dt * static_cast<uint64_t>(old_speed) / static_cast<uint64_t>(percent)
            : static_cast<uint64_t>(static_cast<double>(dt) * static_cast<double>(old_speed) /
                                    static_cast<double>(percent));
    const int last_fields = std::max(g_clock.frame_fields.load(), 1);
    const uint64_t new_frame_ns =
        std::max<uint64_t>(1, static_cast<uint64_t>(last_fields) * g_clock.field_ns * ZRT_SPEED_NORMAL /
                                  static_cast<uint64_t>(percent));
    const uint64_t clamped_dt = std::min(scaled_dt, new_frame_ns);
    g_clock.frame_start = now > clamped_dt ? now - clamped_dt : 0;
    g_clock.last_end_ns = now;
}

int zrt_clock_speed(void) {
    return g_clock.speed.load();
}

void zrt_clock_set_paused(bool paused) {
    std::lock_guard<std::mutex> lock(g_clock.mutex);
    if (g_clock.paused.exchange(paused) == paused)
        return;
    /* A pause holds at once, and a frame allowed by an earlier step is forgotten. */
    g_clock.release_frame = g_clock.frames.load();
    g_clock.started = false;
    g_clock.last_end_ns = 0;
    g_counters.restarts.fetch_add(1, std::memory_order_relaxed);
}

bool zrt_clock_paused(void) {
    return g_clock.paused.load();
}

void zrt_clock_step(int frames) {
    if (frames < 1)
        return;
    std::lock_guard<std::mutex> lock(g_clock.mutex);
    const uint64_t now = g_clock.frames.load();
    if (!g_clock.paused.exchange(true))
        g_clock.release_frame = now;
    g_clock.release_frame = std::max(g_clock.release_frame.load(), now) + static_cast<uint64_t>(frames);
    g_clock.started = false;
    g_clock.last_end_ns = 0;
    g_counters.restarts.fetch_add(1, std::memory_order_relaxed);
}

bool zrt_clock_holding(void) {
    return g_clock.paused.load() && g_clock.frames.load() >= g_clock.release_frame.load();
}

namespace {

uint32_t elapsed_millionths(uint64_t elapsed, uint64_t frame_ns, uint32_t min_val) {
    if (frame_ns == 0 || elapsed >= frame_ns)
        return 1000000;
    const uint64_t m =
        elapsed <= UINT64_MAX / 1000000ull
            ? elapsed * 1000000ull / frame_ns
            : static_cast<uint64_t>(static_cast<double>(elapsed) * 1000000.0 / static_cast<double>(frame_ns));
    return static_cast<uint32_t>(std::clamp<uint64_t>(m, static_cast<uint64_t>(min_val), 1000000ull));
}

void record_work_locked(uint64_t wall_now, uint64_t budget_ns) {
    if (!g_work.wait_end_ns)
        return;
    const uint64_t diff_ns = wall_now > g_work.wait_end_ns ? wall_now - g_work.wait_end_ns : 0;
    const uint32_t work_us = static_cast<uint32_t>(std::min<uint64_t>(diff_ns / 1000, UINT32_MAX));
    if (g_work.us.size() < kWorkKept)
        g_work.us.push_back(work_us);
    const uint64_t budget_us = budget_ns / 1000;
    g_counters.last_work_us.store(work_us, std::memory_order_relaxed);
    g_counters.last_budget_us.store(static_cast<uint32_t>(std::min<uint64_t>(budget_us, UINT32_MAX)),
                                    std::memory_order_relaxed);
    if (work_us > budget_us)
        g_counters.slow_frames.fetch_add(1, std::memory_order_relaxed);
}

void advance_logic_ns_locked(bool whole, bool count, bool span, uint64_t frame_ns_raw, uint64_t step_ns) {
    uint64_t delta = 0;
    if (whole) {
        if (count || span) {
            /* Both counted whole frames and whole-span uncounted waits (e.g. Episode II's 60 Hz
             * X2_RENDER_PACE_FIELD screens) advance game time in lockstep with fields, whereas
             * zrt_clock_wait_field() (count == false && span == false) is odd-field padding that
             * lengthens an already-counted frame. */
            if (g_clock.logic_frac_open) {
                delta += g_clock.logic_frac_total_ns - g_clock.logic_frac_added_ns;
                g_clock.logic_frac_open = false;
                g_clock.logic_frac_total_ns = 0;
                g_clock.logic_frac_added_ns = 0;
            }
            delta += frame_ns_raw;
        }
    } else {
        const uint64_t clamped_step = std::min(step_ns, frame_ns_raw);
        if (count) {
            if (g_clock.logic_frac_open)
                delta += g_clock.logic_frac_total_ns - g_clock.logic_frac_added_ns;
            g_clock.logic_frac_open = true;
            g_clock.logic_frac_total_ns = frame_ns_raw;
            g_clock.logic_frac_added_ns = clamped_step;
            delta += clamped_step;
        } else if (g_clock.logic_frac_open) {
            const uint64_t room = g_clock.logic_frac_total_ns - g_clock.logic_frac_added_ns;
            const uint64_t add = std::min(clamped_step, room);
            g_clock.logic_frac_added_ns += add;
            delta += add;
        } else {
            delta += clamped_step;
        }
    }
    if (delta > 0)
        g_clock.logic_ns.fetch_add(delta);
}

/* Waits until the frame that began at the previous wait has lasted num / den of the given fields.
 * A new logic frame is counted only when count is set. A whole frame (num == den) that is late
 * ends on a field boundary, a part of one ends at once. */
void clock_wait_fields(int fields_per_frame, int *late, bool count, uint32_t num = 1, uint32_t den = 1,
                       uint32_t *actual_millionths = nullptr) {
    if (den == 0 || num == 0 || num > den)
        num = den = 1;
    if (fields_per_frame < 1)
        fields_per_frame = 1;
    const bool whole = num == den;
    auto span_of = [&](uint64_t field) {
        return static_cast<uint64_t>(fields_per_frame) * field * num / den;
    };
    const uint64_t wall_start = count ? zp_time_ns() : 0;

    ZrtClockMode mode;
    uint64_t field_ns, frame_start;
    bool started, on_time;
    uint64_t carried; /* what the span before this one ended after its deadline and left to this one */
    uint64_t (*audio_ns)(void *);
    void *audio_user;
    int speed;
    {
        std::lock_guard<std::mutex> lock(g_clock.mutex);
        mode = g_clock.mode;
        field_ns = g_clock.field_ns;
        speed = g_clock.speed.load();
        frame_start = g_clock.frame_start;
        started = g_clock.started;
        on_time = started && g_clock.on_time;
        carried = started && g_clock.last_end_ns > frame_start ? g_clock.last_end_ns - frame_start : 0;
        audio_ns = g_clock.audio_ns;
        audio_user = g_clock.audio_user;
    }
    const uint64_t raw_field_ns = field_ns;
    /* The display mode waits on the timer like the timer mode: no presenter reports to the clock. */
    const bool audio = mode == ZRT_CLOCK_AUDIO && audio_ns != nullptr;
    /* A changed game speed makes the timer's fields shorter or longer. The audio and step modes
     * keep their own pace. */
    const uint64_t paced_field_ns =
        mode != ZRT_CLOCK_STEP && !audio && speed != ZRT_SPEED_NORMAL
            ? std::max<uint64_t>(1, raw_field_ns * ZRT_SPEED_NORMAL / static_cast<uint64_t>(speed))
            : raw_field_ns;

    if (count) {
        std::lock_guard<std::mutex> lock(g_work.mutex);
        record_work_locked(wall_start, span_of(paced_field_ns));
    }
    struct WaitEnd {
        ~WaitEnd() {
            uint64_t end = zp_time_ns();
            std::lock_guard<std::mutex> lock(g_work.mutex);
            g_work.wait_end_ns = end;
            zp_perf_hint_begin(ZP_PERF_GAME);
        }
    } wait_end;
    if (late)
        *late = 0;
    /* What the frame lasted, in millionths of a whole frame: its share when it ended on time. */
    if (actual_millionths)
        *actual_millionths = static_cast<uint32_t>(1000000ull * num / den);
    if (count) {
        g_clock.frames.fetch_add(1);
        g_clock.frame_fields.store(fields_per_frame);
    }
    const uint64_t frame_ns_raw = static_cast<uint64_t>(fields_per_frame) * raw_field_ns;
    const uint64_t planned_span_ns = span_of(raw_field_ns);

    if (mode == ZRT_CLOCK_STEP) {
        {
            std::lock_guard<std::mutex> lock(g_clock.mutex);
            advance_logic_ns_locked(whole, count, actual_millionths != nullptr, frame_ns_raw, planned_span_ns);
        }
        g_clock.step_ns.fetch_add(planned_span_ns);
        return;
    }
    field_ns = paced_field_ns;
    /* A field that only lengthens the frame before it is no picture of its own. */
    if (count || actual_millionths) {
        zp_perf_hint_period(speed == ZRT_SPEED_NORMAL ? span_of(paced_field_ns) : 0);
        zp_perf_hint_end(ZP_PERF_GAME);
    }
    auto now_in_base = [&]() -> uint64_t { return audio ? audio_ns(audio_user) : zp_time_ns(); };

    uint64_t now = now_in_base();
    uint64_t next_start;
    if (!started) {
        next_start = now;
    } else {
        uint64_t deadline = frame_start + span_of(field_ns);
        if (now <= deadline) {
            on_time = true;
            if (audio) {
                /* The audio position advances in device blocks, so wait in short timer sleeps.
                 * Convert remaining audio time to wall time when speed > normal, and cap each
                 * step above zp_sleep_until_ns()'s 0.5 ms spin margin so the wait actually sleeps
                 * in the kernel instead of busy-spinning 100% CPU (which starves unfocused
                 * execution and competes with the audio/GPU threads). */
                const uint64_t max_step = speed > ZRT_SPEED_NORMAL ? 1000000ull : 2000000ull;
                for (;;) {
                    const uint64_t cur = audio_ns(audio_user);
                    if (cur >= deadline)
                        break;
                    const uint64_t left = deadline - cur;
                    const uint64_t left_wall =
                        speed > ZRT_SPEED_NORMAL
                            ? std::max<uint64_t>(1, left * ZRT_SPEED_NORMAL / static_cast<uint64_t>(speed))
                            : left;
                    zp_sleep_until_ns(zp_time_ns() + (left_wall < max_step ? left_wall : max_step));
                }
            } else {
                zp_sleep_until_ns(deadline);
            }
            next_start = deadline;
        } else {
            /* Late: the frame ends at the next field boundary after now. */
            uint64_t over = now - deadline;
            /* During fast-forward in timer/display mode, a presented frame may take longer on
             * the GPU than a single sped-up frame budget while subsequent non-presented frames
             * skip GPU drawing and finish in <1 ms. Keep frame_start at deadline for minor
             * overruns (<= 150 ms) so those skipped frames catch right back up to the requested
             * fast-forward rate instead of discarding the overrun and throttling to the GPU's
             * single-frame draw rate. Leave *late = 0 and *actual_millionths at planned so
             * callers neither pad an extra interlaced field nor double-count catch-up. */
            const bool ff_catchup = !audio && speed > ZRT_SPEED_NORMAL && over <= 150000000ull;
#ifdef __ANDROID__
            /* A picture that is late by less than half its time moves nothing: the next one is due when it would have
             * been. Without this every small delay is added to all that follow, and a rate the phone does reach on
             * average is never held. More than that counts as late, as elsewhere, and so does everything after it
             * until a picture is on time again: a phone that cannot keep the rate would else be late by turns, a
             * little and a lot, and the movement would jerk. */
            /* ZOHAR_LATE_SPAN: how late a picture may be and move nothing, in percent of its time. */
            static const uint64_t late_share = [] {
                const char *env = std::getenv("ZOHAR_LATE_SPAN");
                return static_cast<uint64_t>(std::clamp(env ? std::atoi(env) : 50, 0, 100));
            }();
            const bool slightly_late = on_time && !audio && actual_millionths && speed == ZRT_SPEED_NORMAL &&
                                       over <= span_of(field_ns) * late_share / 100;
            on_time = slightly_late;
#else
            const bool slightly_late = false;
            (void)carried;
#endif
            if (ff_catchup || slightly_late) {
                next_start = deadline;
            } else {
                uint64_t extra = (over + field_ns - 1) / field_ns;
                if (late)
                    *late = static_cast<int>(extra > 1000 ? 1000 : extra);
                if (count) {
                    g_counters.late_frames.fetch_add(1, std::memory_order_relaxed);
                    g_counters.late_fields.fetch_add(extra, std::memory_order_relaxed);
                }
                next_start = deadline + extra * field_ns;
                /* After a long stall, or for a span wait that returns at once, start the next frame now.
                 * In span mode (actual_millionths != nullptr), catch-up is driven by the caller via
                 * *actual_millionths (e.g. xglStepLate), so always report elapsed_millionths and in
                 * audio mode cap next_start at frame_start + frame_ns on minor >1-frame spikes so the
                 * remainder carries cleanly into the next frame without losing audio sync.
                 * In whole-frame audio mode, keep next_start at deadline on minor late frames (including
                 * fast-forward) so non-presented frames catch back up to the exact audio timeline. */
                /* Allow up to ~2 s (120 NTSC fields) of audio catch-up so transient focus-loss or
                 * DWM stalls do not permanently throw away FMV audio/video sync, while still
                 * re-anchoring after huge pauses. */
                constexpr uint64_t kAudioCatchupMaxFields = 120;
                if (actual_millionths) {
                    const uint64_t frame_ns = static_cast<uint64_t>(fields_per_frame) * field_ns;
                    const uint64_t elapsed = now > frame_start ? now - frame_start : 0;
                    *actual_millionths = elapsed_millionths(elapsed, frame_ns, 0);
                    next_start =
                        (audio && extra <= kAudioCatchupMaxFields && elapsed > frame_ns) ? (frame_start + frame_ns)
                                                                                         : now;
#ifdef __ANDROID__
                    /* More than a whole frame is not told to the caller. What of it comes from the slightly late
                     * picture before is left to the next one, so that the game does not fall behind its sound. */
                    if (!audio && speed == ZRT_SPEED_NORMAL && elapsed > frame_ns)
                        next_start = now - std::min(elapsed - frame_ns, carried);
#endif
                } else {
                    if (audio) {
                        next_start = extra > kAudioCatchupMaxFields ? now : deadline;
                    } else if (extra > 30 || !whole || speed > ZRT_SPEED_NORMAL) {
                        next_start = now;
                    }
                    if (!audio)
                        zp_sleep_until_ns(next_start);
                }
            }
        }
    }
    uint64_t logic_step_ns = planned_span_ns;
    if (!whole && actual_millionths) {
        const uint32_t planned_m = static_cast<uint32_t>(1000000ull * num / den);
        if (*actual_millionths > planned_m) {
            logic_step_ns = static_cast<uint64_t>(
                (static_cast<double>(frame_ns_raw) * static_cast<double>(*actual_millionths)) / 1000000.0);
            logic_step_ns = std::clamp(logic_step_ns, planned_span_ns, frame_ns_raw);
        }
    }
    const uint64_t end_wall = zp_time_ns();
    std::lock_guard<std::mutex> lock(g_clock.mutex);
    advance_logic_ns_locked(whole, count, actual_millionths != nullptr, frame_ns_raw, logic_step_ns);
    if (g_clock.mode == mode) {
        g_clock.frame_start = next_start;
        g_clock.last_end_ns = end_wall;
        g_clock.started = true;
        g_clock.on_time = on_time;
    }
}

} // namespace

int zrt_clock_take_work_us(uint32_t *out, int max) {
    std::lock_guard<std::mutex> lock(g_work.mutex);
    int n = static_cast<int>(std::min<size_t>(g_work.us.size(), max > 0 ? static_cast<size_t>(max) : 0));
    if (n > 0)
        std::memcpy(out, g_work.us.data(), static_cast<size_t>(n) * sizeof(uint32_t));
    g_work.us.clear();
    return n;
}

void zrt_clock_counters(ZrtClockCounters *out) {
    if (!out)
        return;
    out->frames = g_clock.frames.load();
    out->late_frames = g_counters.late_frames.load(std::memory_order_relaxed);
    out->late_fields = g_counters.late_fields.load(std::memory_order_relaxed);
    out->slow_frames = g_counters.slow_frames.load(std::memory_order_relaxed);
    out->last_work_us = g_counters.last_work_us.load(std::memory_order_relaxed);
    out->last_budget_us = g_counters.last_budget_us.load(std::memory_order_relaxed);
    out->restarts = g_counters.restarts.load(std::memory_order_relaxed);
    out->speed_percent = g_clock.speed.load();
    out->paused = g_clock.paused.load();
}

void zrt_clock_wait_frame(int fields_per_frame, int *late) {
    clock_wait_fields(fields_per_frame, late, true);
}

uint32_t zrt_clock_wait_span(int fields_per_frame, uint32_t num, uint32_t den, bool tick, int *late) {
    uint32_t actual = 0;
    clock_wait_fields(fields_per_frame, late, tick, num, den, &actual);
    return actual;
}

uint32_t zrt_clock_mark_span(int fields_per_frame, bool tick) {
    if (fields_per_frame < 1)
        fields_per_frame = 1;
    const uint64_t wall_now = zp_time_ns();

    ZrtClockMode mode;
    uint64_t field_ns, frame_start;
    bool started;
    uint64_t (*audio_ns)(void *);
    void *audio_user;
    int speed;
    {
        std::lock_guard<std::mutex> lock(g_clock.mutex);
        mode = g_clock.mode;
        field_ns = g_clock.field_ns;
        speed = g_clock.speed.load();
        frame_start = g_clock.frame_start;
        started = g_clock.started;
        audio_ns = g_clock.audio_ns;
        audio_user = g_clock.audio_user;
    }
    const uint64_t raw_field_ns = field_ns;
    const bool audio = mode == ZRT_CLOCK_AUDIO && audio_ns != nullptr;
    if (mode != ZRT_CLOCK_STEP && !audio && speed != ZRT_SPEED_NORMAL)
        field_ns = std::max<uint64_t>(1, raw_field_ns * ZRT_SPEED_NORMAL / static_cast<uint64_t>(speed));
    const uint64_t frame_ns = static_cast<uint64_t>(fields_per_frame) * field_ns;

    {
        std::lock_guard<std::mutex> lock(g_work.mutex);
        if (tick)
            record_work_locked(wall_now, frame_ns);
        g_work.wait_end_ns = wall_now;
    }
    if (tick) {
        g_clock.frames.fetch_add(1);
        g_clock.frame_fields.store(fields_per_frame);
    }

    const uint64_t now = audio ? audio_ns(audio_user) : wall_now;
    const uint64_t elapsed = started && mode != ZRT_CLOCK_STEP && now >= frame_start
                                 ? now - frame_start
                                 : 1000000000ull / 60;
    /* During fast-forward in unlimited-FPS mode, a presented frame can overrun a single sped-up
     * frame budget while subsequent skipped-draw frames finish quickly. Keep frame_start at
     * frame_start + frame_ns for minor overruns (<= 150 ms) so those skipped frames catch back
     * up to the requested fast-forward speed instead of discarding the overrun. In audio mode,
     * preserve up to ~2 s (120 fields) of catch-up debt across transient stalls. */
    uint64_t next_start = now;
    if (audio && started && now > frame_start + frame_ns &&
        (now - (frame_start + frame_ns)) <= 120ull * field_ns) {
        next_start = frame_start + frame_ns;
    } else if (!audio && mode != ZRT_CLOCK_STEP && speed > ZRT_SPEED_NORMAL && started &&
               now > frame_start + frame_ns && (now - (frame_start + frame_ns)) <= 150000000ull) {
        next_start = frame_start + frame_ns;
    }
    {
        std::lock_guard<std::mutex> lock(g_clock.mutex);
        if (tick) {
            const uint64_t frame_ns_raw = static_cast<uint64_t>(fields_per_frame) * raw_field_ns;
            advance_logic_ns_locked(true, true, false, frame_ns_raw, frame_ns_raw);
        }
        if (g_clock.mode == mode) {
            g_clock.frame_start = next_start;
            g_clock.last_end_ns = wall_now;
            g_clock.started = true;
        }
    }
    return elapsed_millionths(elapsed, frame_ns, 1);
}

void zrt_clock_wait_field(int *late) {
    clock_wait_fields(1, late, false);
}
