/* Hint sessions (zp_perf_hint.h). Android only.
 *
 * The threads that work only leave their times behind. One thread of its own ("perf hint") owns the sessions and makes
 * every call to the system, which can go through another process: no picture waits for it, and no lock is held during
 * a call. It wakes once per picture, when the game's part ends, and takes the render part's last time along.
 *
 * The functions are looked up by name: the program starts on Android 10, the sessions came with 13 (API 33), changing
 * a session's threads with 14 (34), the graphics chip's time with 15 (35), the notice of a new load with 16 (36). */
#include "zp_perf_hint.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <dirent.h>
#include <dlfcn.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

/* ---- The system's functions, declared here: the NDK's header hides them below API 33 ---- */

struct Manager;
struct Session;
struct WorkDuration;

struct Api {
    Manager *(*get_manager)() = nullptr;
    Session *(*create)(Manager *, const int32_t *tids, size_t count, int64_t target_ns) = nullptr;
    int (*set_target)(Session *, int64_t target_ns) = nullptr;
    int (*report)(Session *, int64_t actual_ns) = nullptr;
    void (*close)(Session *) = nullptr;
    int (*set_threads)(Session *, const pid_t *tids, size_t count) = nullptr; /* 34 */
    int (*report2)(Session *, WorkDuration *) = nullptr;                      /* 35, and those below */
    WorkDuration *(*work_create)() = nullptr;
    void (*work_start)(WorkDuration *, int64_t) = nullptr;
    void (*work_total)(WorkDuration *, int64_t) = nullptr;
    void (*work_cpu)(WorkDuration *, int64_t) = nullptr;
    void (*work_gpu)(WorkDuration *, int64_t) = nullptr;
    int (*load_reset)(Session *, bool cpu, bool gpu, const char *name) = nullptr; /* 36 */
    int32_t (*set_frame_rate)(void *window, float rate, int8_t compatibility) = nullptr; /* 30 */
};

template <typename F> void look_up(void *library, const char *name, F &out) {
    out = library ? reinterpret_cast<F>(dlsym(library, name)) : nullptr;
}

const Api &api() {
    static const Api found = [] {
        Api a;
        void *lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        look_up(lib, "APerformanceHint_getManager", a.get_manager);
        look_up(lib, "APerformanceHint_createSession", a.create);
        look_up(lib, "APerformanceHint_updateTargetWorkDuration", a.set_target);
        look_up(lib, "APerformanceHint_reportActualWorkDuration", a.report);
        look_up(lib, "APerformanceHint_closeSession", a.close);
        look_up(lib, "APerformanceHint_setThreads", a.set_threads);
        look_up(lib, "APerformanceHint_reportActualWorkDuration2", a.report2);
        look_up(lib, "AWorkDuration_create", a.work_create);
        look_up(lib, "AWorkDuration_setWorkPeriodStartTimestampNanos", a.work_start);
        look_up(lib, "AWorkDuration_setActualTotalDurationNanos", a.work_total);
        look_up(lib, "AWorkDuration_setActualCpuDurationNanos", a.work_cpu);
        look_up(lib, "AWorkDuration_setActualGpuDurationNanos", a.work_gpu);
        look_up(lib, "APerformanceHint_notifyWorkloadReset", a.load_reset);
        look_up(lib, "ANativeWindow_setFrameRate", a.set_frame_rate);
        return a;
    }();
    return found;
}

int env_number(const char *name, int missing, int low, int high) {
    const char *text = std::getenv(name);
    return text && text[0] ? std::clamp(std::atoi(text), low, high) : missing;
}

struct Options {
    int mode = env_number("ZOHAR_PERF_HINT", 1, 0, 2);
    int share = env_number("ZOHAR_PERF_HINT_SHARE", 85, 50, 100);
    bool log = env_number("ZOHAR_PERF_HINT_LOG", 0, 0, 1) != 0;
    int nice_value = env_number("ZOHAR_THREAD_PRIORITY", -8, -20, 19);
    int screen_rate = env_number("ZOHAR_SCREEN_RATE", 0, 0, 240);
};

const Options &options() {
    static const Options o;
    return o;
}

int log_channel() {
    static const int channel = zlog_channel("perf");
    return channel;
}

/* The clock that the sessions count in. */
int64_t monotonic_ns() {
    timespec t = {};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<int64_t>(t.tv_sec) * 1000000000 + t.tv_nsec;
}

/* ---- What the working threads leave behind ---- */

constexpr int kMostThreads = 16;
constexpr int kMostCores = 16;
/* A picture that took this many times its share (a load) says nothing about the pictures after it. */
constexpr uint64_t kLongest = 10;

struct Part {
    std::atomic<uint64_t> begun{0}; /* 0: no picture is being worked on */
    std::atomic<uint64_t> waited{0};
    std::atomic<uint32_t> cores[kMostCores] = {}; /* the pictures that ended on each core (log) */
};

/* Never destroyed: threads of the program outlive its static objects. */
struct State {
    Part parts[ZP_PERF_PARTS];
    std::atomic<uint64_t> period{0};
    std::atomic<uint64_t> graphics{0}, graphics_at{0};
    std::atomic<bool> resumed{true};

    std::mutex mutex;
    std::condition_variable wake;
    /* Under the mutex. */
    std::vector<pid_t> tids[ZP_PERF_PARTS];
    uint32_t tids_version[ZP_PERF_PARTS] = {};
    uint64_t work[ZP_PERF_PARTS] = {}; /* of the last picture, 0 once taken */
    bool started = false, wanted = false;
};

State &state() {
    static State *const s = new State;
    return *s;
}

thread_local int t_part = -1;

bool wants_times() {
    static const bool wants = options().mode > 0 || options().log;
    return wants;
}

/* ---- The sessions, owned by the "perf hint" thread ---- */

class HintSession {
public:
    explicit HintSession(const char *name) : name_(name) {}

    bool ready(Manager *manager, const std::vector<pid_t> &tids, uint32_t version, int64_t target) {
        if (!manager || tids.empty() || target <= 0 || given_up_)
            return false;
        if (session_ && version != version_) {
            if (!api().set_threads || api().set_threads(session_, tids.data(), tids.size()) != 0)
                close();
        }
        if (!session_) {
            if (pause_ > 0) {
                pause_--;
                return false;
            }
            session_ = api().create(manager, tids.data(), tids.size(), target);
            target_ = target;
            if (!session_) {
                pause_ = 300; /* pictures until it is asked again */
                given_up_ = ++dropped_ >= 3;
                zlog_write(log_channel(), ZLOG_INFO, "hints: the system gives no session for %s", name_);
                return false;
            }
            zlog_write(log_channel(), ZLOG_INFO, "hints: %s, %d threads, %.1f ms a picture", name_,
                       static_cast<int>(tids.size()), static_cast<double>(target) / 1e6);
        }
        version_ = version;
        /* Forgets what the system learned, so only for a real change. */
        if (std::abs(target - target_) > target_ / 100) {
            count(api().set_target(session_, target));
            target_ = target;
        }
        return session_ != nullptr;
    }

    void load_reset() {
        if (session_ && api().load_reset)
            api().load_reset(session_, true, false, "zohar resumed");
    }

    void report(int64_t work) {
        if (session_ && work > 0)
            count(api().report(session_, work));
    }

    void report_graphics(WorkDuration *w, int64_t work) {
        if (!session_ || !w || work <= 0)
            return;
        api().work_start(w, monotonic_ns() - work);
        api().work_total(w, work);
        api().work_cpu(w, 0);
        api().work_gpu(w, work);
        count(api().report2(session_, w));
    }

    void close() {
        if (session_)
            api().close(session_);
        session_ = nullptr;
    }

private:
    /* A session whose calls keep failing is dropped, and a new one is asked for a few times. */
    void count(int result) {
        failures_ = result == 0 ? 0 : failures_ + 1;
        if (failures_ < 30)
            return;
        failures_ = 0;
        close();
        if (++dropped_ >= 3) {
            given_up_ = true;
            zlog_write(log_channel(), ZLOG_WARN, "hints: the calls for %s fail (%d), no more of them", name_, result);
        }
    }

    const char *name_;
    Session *session_ = nullptr;
    int64_t target_ = 0;
    uint32_t version_ = 0;
    int failures_ = 0, dropped_ = 0, pause_ = 0;
    bool given_up_ = false;
};

/* ---- The log: who uses the processor ---- */

struct ThreadUse {
    uint64_t run = 0, queued = 0; /* ns on a core, and ns ready to run without one */
};

std::map<pid_t, ThreadUse> read_threads() {
    std::map<pid_t, ThreadUse> all;
    DIR *dir = opendir("/proc/self/task");
    if (!dir)
        return all;
    while (const dirent *entry = readdir(dir)) {
        const pid_t tid = static_cast<pid_t>(std::atoi(entry->d_name));
        if (tid <= 0)
            continue;
        char path[64];
        std::snprintf(path, sizeof(path), "/proc/self/task/%d/schedstat", static_cast<int>(tid));
        std::FILE *f = std::fopen(path, "r");
        if (!f)
            continue;
        unsigned long long run = 0, queued = 0;
        if (std::fscanf(f, "%llu %llu", &run, &queued) == 2)
            all[tid] = {run, queued};
        std::fclose(f);
    }
    closedir(dir);
    return all;
}

std::string thread_name(pid_t tid) {
    char path[64], name[32] = "";
    std::snprintf(path, sizeof(path), "/proc/self/task/%d/comm", static_cast<int>(tid));
    if (std::FILE *f = std::fopen(path, "r")) {
        if (!std::fgets(name, sizeof(name), f))
            name[0] = '\0';
        std::fclose(f);
    }
    name[std::strcspn(name, "\n")] = '\0';
    return name;
}

struct Log {
    uint64_t since = 0;
    std::map<pid_t, ThreadUse> before;
    uint64_t sum[ZP_PERF_PARTS] = {}, most[ZP_PERF_PARTS] = {};
    uint32_t pictures[ZP_PERF_PARTS] = {}, over[ZP_PERF_PARTS] = {};

    void add(int part, uint64_t work, uint64_t target) {
        sum[part] += work;
        most[part] = std::max(most[part], work);
        pictures[part]++;
        over[part] += work > target ? 1 : 0;
    }

    void turn(uint64_t target) {
        const uint64_t now = zp_time_ns();
        if (since == 0) {
            since = now;
            before = read_threads();
            return;
        }
        if (now - since < 5000000000ull || pictures[ZP_PERF_GAME] == 0)
            return;
        const double per = 1e-6 / pictures[ZP_PERF_GAME];
        for (int p = 0; p < ZP_PERF_PARTS; p++) {
            std::string cores;
            for (int c = 0; c < kMostCores; c++)
                if (const uint32_t n = state().parts[p].cores[c].exchange(0))
                    cores += " " + std::to_string(c) + ":" + std::to_string(n);
            if (pictures[p])
                zlog_write(log_channel(), ZLOG_INFO,
                           "hints: %s work-ms avg=%.2f max=%.2f, over %.1f ms: %u of %u pictures, cores%s",
                           p == ZP_PERF_GAME ? "game" : "render", static_cast<double>(sum[p]) / pictures[p] / 1e6,
                           static_cast<double>(most[p]) / 1e6, static_cast<double>(target) / 1e6, over[p], pictures[p],
                           cores.c_str());
        }
        std::map<pid_t, ThreadUse> after = read_threads();
        std::vector<std::pair<uint64_t, pid_t>> busiest;
        uint64_t all = 0;
        for (const auto &[tid, use] : after) {
            const uint64_t ran = use.run - std::min(use.run, before[tid].run);
            all += ran;
            busiest.push_back({ran, tid});
        }
        std::sort(busiest.rbegin(), busiest.rend());
        std::string text;
        for (size_t i = 0; i < busiest.size() && i < 10; i++) {
            const pid_t tid = busiest[i].second;
            const uint64_t queued = after[tid].queued - std::min(after[tid].queued, before[tid].queued);
            char one[96];
            std::snprintf(one, sizeof(one), " %s=%.2f(+%.2f)", thread_name(tid).c_str(),
                          static_cast<double>(busiest[i].first) * per, static_cast<double>(queued) * per);
            text += one;
        }
        zlog_write(log_channel(), ZLOG_INFO, "hints: processor-ms a picture (+waiting for a core): all=%.2f%s",
                   static_cast<double>(all) * per, text.c_str());
        before = std::move(after);
        since = now;
        std::fill(std::begin(sum), std::end(sum), 0ull);
        std::fill(std::begin(most), std::end(most), 0ull);
        std::fill(std::begin(pictures), std::end(pictures), 0u);
        std::fill(std::begin(over), std::end(over), 0u);
    }
};

/* ---- The "perf hint" thread ---- */

void hint_main() {
    State &s = state();
    zp_thread_set_name("perf hint");
    setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 0); /* a thread takes over that of its maker */
    const Api &a = api();
    const int mode = options().mode;
    Manager *manager = nullptr;
    if (mode > 0 && a.get_manager && a.create && a.set_target && a.report && a.close)
        manager = a.get_manager();
    if (mode > 0 && !manager)
        zlog_write(log_channel(), ZLOG_INFO, "hints: this system takes none");
    WorkDuration *graphics_work = nullptr;
    if (mode > 1 && manager && a.report2 && a.work_create && a.work_start && a.work_total && a.work_cpu && a.work_gpu)
        graphics_work = a.work_create();
    if (!manager && !options().log)
        return;

    HintSession sessions[ZP_PERF_PARTS] = {HintSession("the game"), HintSession("the drawing")};
    /* The chip's time goes with a session of its own that holds this thread only. In another one a slow chip would
     * raise the processor's clock too, and take from the chip the heat it can give off. */
    HintSession graphics("the graphics chip");
    const std::vector<pid_t> own = {gettid()};
    Log log;
    std::unique_lock<std::mutex> lock(s.mutex);
    for (;;) {
        /* Nothing for a while (a pause, the program in the background): the sessions end, and begin anew later. */
        if (!s.wake.wait_for(lock, std::chrono::seconds(3), [&s] { return s.wanted; })) {
            lock.unlock();
            for (HintSession &session : sessions)
                session.close();
            graphics.close();
            lock.lock();
            s.wake.wait(lock, [&s] { return s.wanted; });
        }
        s.wanted = false;
        uint64_t work[ZP_PERF_PARTS];
        uint32_t version[ZP_PERF_PARTS];
        std::vector<pid_t> tids[ZP_PERF_PARTS];
        for (int p = 0; p < ZP_PERF_PARTS; p++) {
            work[p] = s.work[p];
            s.work[p] = 0;
            version[p] = s.tids_version[p];
            tids[p] = s.tids[p];
        }
        lock.unlock();

        const uint64_t period = s.period.load(std::memory_order_relaxed);
        const uint64_t target = period * static_cast<uint64_t>(options().share) / 100;
        const bool resumed = s.resumed.exchange(false);
        for (int p = 0; p < ZP_PERF_PARTS && target > 0; p++) {
            if (work[p] == 0 || work[p] > target * kLongest)
                continue;
            if (options().log)
                log.add(p, work[p], target);
            if (!sessions[p].ready(manager, tids[p], version[p], static_cast<int64_t>(target)))
                continue;
            if (resumed)
                sessions[p].load_reset();
            sessions[p].report(static_cast<int64_t>(work[p]));
        }
        if (graphics_work && target > 0) {
            /* Only some pictures are timed. A time holds until the next one, but not for long. */
            const uint64_t at = s.graphics_at.load(std::memory_order_acquire);
            const uint64_t chip = s.graphics.load(std::memory_order_relaxed);
            const int64_t chip_target = static_cast<int64_t>(period * 90 / 100);
            if (at != 0 && zp_time_ns() - at < 1000000000ull && graphics.ready(manager, own, 1, chip_target))
                graphics.report_graphics(graphics_work, static_cast<int64_t>(chip));
        }
        if (options().log && target > 0)
            log.turn(target);
        lock.lock();
    }
}

} // namespace

void zp_perf_hint_thread(ZpPerfPart part) {
    t_part = part;
    const int nice_value = options().nice_value;
    if (nice_value != 0 && setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), nice_value) != 0)
        zlog_write(log_channel(), ZLOG_INFO, "the priority of a thread stays as it is");
    if (!wants_times())
        return;
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    std::vector<pid_t> &tids = s.tids[part];
    if (tids.size() < static_cast<size_t>(kMostThreads) && std::find(tids.begin(), tids.end(), gettid()) == tids.end())
        tids.push_back(gettid());
    s.tids_version[part]++;
}

void zp_perf_hint_period(uint64_t period_ns) {
    if (wants_times())
        state().period.store(period_ns, std::memory_order_relaxed);
}

void zp_perf_hint_begin(ZpPerfPart part) {
    if (!wants_times())
        return;
    Part &p = state().parts[part];
    p.waited.store(0, std::memory_order_relaxed);
    p.begun.store(zp_time_ns(), std::memory_order_relaxed);
}

void zp_perf_hint_end(ZpPerfPart part) {
    if (!wants_times())
        return;
    State &s = state();
    Part &p = s.parts[part];
    const uint64_t begun = p.begun.exchange(0, std::memory_order_relaxed);
    if (begun == 0 || s.period.load(std::memory_order_relaxed) == 0)
        return;
    const uint64_t taken = zp_time_ns() - begun;
    const uint64_t work = taken - std::min(taken, p.waited.load(std::memory_order_relaxed));
    if (options().log)
        if (const int core = sched_getcpu(); core >= 0 && core < kMostCores)
            p.cores[core].fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.work[part] = std::max<uint64_t>(work, 1);
        if (part != ZP_PERF_GAME)
            return;
        s.wanted = true;
        if (!s.started) {
            s.started = true;
            std::thread(hint_main).detach();
        }
    }
    s.wake.notify_one();
}

void zp_perf_hint_forget(void) {
    if (!wants_times())
        return;
    state().parts[ZP_PERF_GAME].begun.store(0, std::memory_order_relaxed);
    state().resumed.store(true, std::memory_order_relaxed);
}

void zp_perf_hint_graphics(uint64_t ns) {
    if (options().mode < 2)
        return;
    state().graphics.store(ns, std::memory_order_relaxed);
    state().graphics_at.store(zp_time_ns(), std::memory_order_release);
}

void zp_perf_hint_window(void *native_window) {
    const int rate = options().screen_rate;
    if (!native_window || rate == 0 || !api().set_frame_rate)
        return;
    const int result = api().set_frame_rate(native_window, static_cast<float>(rate), 0 /* default compatibility */);
    zlog_write(log_channel(), ZLOG_INFO, "the screen is asked for %d pictures a second (%d)", rate, result);
}

uint64_t zp_perf_hint_wait_begin(void) {
    return t_part >= 0 && wants_times() ? zp_time_ns() : 0;
}

void zp_perf_hint_wait_end(uint64_t mark) {
    if (mark != 0)
        state().parts[t_part].waited.fetch_add(zp_time_ns() - mark, std::memory_order_relaxed);
}
