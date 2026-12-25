/* The program's statistics of a session: the periodic statistics line (--stats-every) and the
 * Performance panel of the debug overlay. */
#include "perf_stats.h"

#include "zohar/zdbg.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zp.h"
#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"
#include "zohar/zreport.h"
#include "zohar/zrt.h"
#include "zohar/zstep.h"
#include "zohar/zstr.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* A row of the Performance panel: a translated label, its value in a sentence, the colour of
 * the value's verdict and a tooltip that says what the figure measures and what is normal. */
struct PerfRow {
    std::string label, value, tip;
    ZdbgState state = ZDBG_STATE_PLAIN;
};

/* The frames that the plots of the Performance panel show. */
const int kPlotFrames = 240;

struct PerfStats {
    ZrContext *render = nullptr;
    ZdbgOverlay *overlay = nullptr;
    const ZGameModule *game = nullptr;
    int log = 0;
    uint64_t session_start_ns = 0;
    /* The periodic statistics line (--stats-every): its period, the game's own counters, and
     * the sums of the current period. */
    uint64_t stats_period_ns = 0;
    bool stats_log = false; /* --stats-every was given: the line goes to the log */
    PerfFigures figures;
    /* The rows of the Performance panel: the last period's figures, a name and a value each. */
    std::vector<PerfRow> perf_rows;
    /* The last frames' work time and the last times between two pictures, in milliseconds, for
     * the plots, and the budget of a frame when the rows were made. */
    float plot_work[kPlotFrames] = {}, plot_present[kPlotFrames] = {};
    int plot_work_next = 0, plot_present_next = 0;
    float budget_ms = 0;
    uint64_t stats_start_ns = 0, stats_last_turn_ns = 0, stats_session_start_ns = 0;
    uint64_t stats_turns = 0, stats_turn_sum_ns = 0, stats_turn_max_ns = 0, stats_frames_start = 0;
    uint64_t stats_upload_bytes = 0, stats_draws = 0;
    uint64_t stats_vertex_bytes = 0, stats_index_bytes = 0, stats_uniform_bytes = 0, stats_texture_bytes = 0;
    uint64_t stats_cpu_start_ns = 0, stats_logic_start = 0, stats_skipped_bytes = 0;
    uint64_t stats_scene_vertices = 0, stats_scene_triangles = 0, stats_scene_us = 0, stats_scene_strips = 0,
             stats_scene_layers = 0, stats_scene_items = 0, stats_scene_prepared = 0;
    /* What the game culled itself, what the scene frustum test culled, and the 2D draws that wrote
     * depth after the scene. */
    uint64_t stats_culled_models = 0, stats_culled_blocks = 0, stats_culled_frustum = 0, stats_depth_after_scene = 0;
    /* Blocks given to the views' test and those it did not draw. */
    uint64_t stats_blocks_given = 0, stats_blocks_hidden = 0;
    /* Views whose camera did not follow on from the frame before, and of them those that only the
     * scene service's own check found. */
    uint64_t stats_camera_cuts = 0, stats_camera_cuts_detected = 0;
    /* The vertex stage on the card: vertices it ran, the parameters built and sent, the model
     * arrays sent, and the sum and number of the card times seen. */
    uint64_t stats_card_vertices = 0, stats_param_bytes = 0, stats_param_sent = 0, stats_array_sent = 0;
    uint64_t stats_card_ns = 0, stats_card_times = 0, stats_card_runs = 0;
    /* The device's sums of the time of the passes (ZrGpuStats.timed_ns) at the start of the period,
     * and as the last picture left them. */
    ZrGpuStats stats_timing_start = {}, stats_timing_now = {};
    ZpkCounters stats_reads_start = {};
    std::vector<uint32_t> stats_work_us;    /* the work time of each logic frame of the period */
    std::vector<uint32_t> stats_present_us; /* the time between two presents, of the period */
    std::string stats_state;             /* the game's state as its statistics text names it */
    bool first_picture_logged = false;
    /* The optional bench summary (ZOHAR_BENCH=1): sums over the whole run after the first picture,
     * written once at the end by perf_stats_end. */
    bool bench = false, bench_started = false;
    uint64_t bench_start_ns = 0, bench_cpu_start_ns = 0, bench_logic_start = 0, bench_frames_start = 0;
    uint64_t bench_turns = 0, bench_work_us = 0, bench_work_n = 0, bench_scene_us = 0, bench_card_ns = 0;
    uint64_t bench_phase_start[ZR_GPU_PHASES] = {}, stats_phase_start[ZR_GPU_PHASES] = {};
    ZrGpuStats bench_timing_start = {};
};

namespace {

const char *const kStageNames[ZR_VERTEX_STAGE_COUNT] = {"precise", "fast", "very_fast", "compare"};

/* A number as text, for the placeholders of a translated sentence. */
std::string number(const char *format, ...) ZOHAR_PRINTF(1, 2);
std::string number(const char *format, ...) {
    char text[64];
    va_list list;
    va_start(list, format);
    std::vsnprintf(text, sizeof(text), format, list);
    va_end(list);
    return text;
}

/* The sentence of a key in the reader's language with its placeholders filled. */
std::string say(const char *key, std::initializer_list<std::string> values) {
    const char *args[9];
    int count = 0;
    for (const std::string &v : values)
        if (count < 9)
            args[count++] = v.c_str();
    char text[512];
    zstr_format(text, sizeof(text), key, args, count);
    return text;
}

/* The comparison of the vertex stage on the card with the processor's, since the start: per
 * family and variant that the card ran, the vertices compared and those that differ, then per
 * field the count and the largest difference, and the triangle decisions. */
void stats_compare_line(PerfStats *s) {
    static const char *const kFields[ZR_VSTAGE_FIELDS] = {"x",  "y", "xy", "z", "q", "s",   "t",
                                                          "r",  "g", "b",  "a", "fog", "clip"};
    static const char *const kVariants[ZR_VSTAGE_VARIANTS] = {"vertex-color", "light", "highlight", "two-strips",
                                                               "reflection"};
    ZrVertexStageCompare c = {};
    zr_scene_vertex_stage_compare(&c);
    for (int side = 0; side < 2; side++)
        for (int family = 0; family < ZR_FAMILY_COUNT; family++)
            for (int variant = 0; variant < ZR_VSTAGE_VARIANTS; variant++) {
                const ZrVertexStageDiff &d = side ? c.native[family][variant] : c.integer[family][variant];
                if (!d.vertices)
                    continue;
                std::string fields;
                for (int k = 0; k < ZR_VSTAGE_FIELDS; k++) {
                    char text[64];
                    std::snprintf(text, sizeof(text), " %s=%llu/%llu/%llu", kFields[k],
                                  static_cast<unsigned long long>(d.field_differ[k]),
                                  static_cast<unsigned long long>(d.field_max[k]),
                                  static_cast<unsigned long long>(d.field_over_bar[k]));
                    fields += text;
                }
                zlog_write(s->log, ZLOG_INFO,
                           "stats: vertex stage compare %s family=%d %s frames=%llu vertices=%llu differ=%llu "
                           "triangles=%llu triangles-differ=%llu (now kept %llu, now dropped %llu) fields "
                           "(count/largest/beyond the native bar):%s",
                           side ? "native" : "integer", family, kVariants[variant],
                           static_cast<unsigned long long>(c.frames), static_cast<unsigned long long>(d.vertices),
                           static_cast<unsigned long long>(d.differ), static_cast<unsigned long long>(d.triangles),
                           static_cast<unsigned long long>(d.triangles_differ),
                           static_cast<unsigned long long>(d.triangles_now_kept),
                           static_cast<unsigned long long>(d.triangles_now_dropped), fields.c_str());
            }
}

/* The processor time the process has used so far, every thread and the system's share. */
uint64_t process_cpu_ns() {
#ifdef _WIN32
    /* The kernel and user times, in units of 100 nanoseconds. */
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        return 0;
    const uint64_t kernel_units = (static_cast<uint64_t>(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime;
    const uint64_t user_units = (static_cast<uint64_t>(user.dwHighDateTime) << 32) | user.dwLowDateTime;
    return (kernel_units + user_units) * 100;
#else
    std::timespec t = {};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t) != 0)
        return 0;
    return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec);
#endif
}

/* The resident memory of the process in KiB, 0 where the system does not say. */
uint64_t resident_kib() {
#ifdef __linux__
    FILE *status = std::fopen("/proc/self/status", "r");
    uint64_t kib = 0;
    if (!status)
        return 0;
    char line[256];
    while (std::fgets(line, sizeof(line), status)) {
        unsigned long long value = 0;
        if (std::sscanf(line, "VmRSS: %llu kB", &value) == 1) {
            kib = value;
            break;
        }
    }
    std::fclose(status);
    return kib;
#else
    return 0;
#endif
}

/* Empties the sums of the statistics period. */
void stats_clear(PerfStats *s) {
    s->stats_turns = s->stats_turn_sum_ns = s->stats_turn_max_ns = 0;
    s->stats_upload_bytes = s->stats_draws = 0;
    s->stats_vertex_bytes = s->stats_index_bytes = s->stats_uniform_bytes = s->stats_texture_bytes = 0;
    s->stats_skipped_bytes = 0;
    s->stats_scene_vertices = s->stats_scene_triangles = s->stats_scene_us = s->stats_scene_strips = 0;
    s->stats_scene_layers = 0;
    s->stats_scene_items = 0;
    s->stats_scene_prepared = 0;
    s->stats_culled_models = s->stats_culled_blocks = s->stats_culled_frustum = s->stats_depth_after_scene = 0;
    s->stats_blocks_given = s->stats_blocks_hidden = 0;
    s->stats_camera_cuts = s->stats_camera_cuts_detected = 0;
    s->stats_card_vertices = s->stats_param_bytes = s->stats_param_sent = s->stats_array_sent = 0;
    s->stats_card_ns = s->stats_card_times = s->stats_card_runs = 0;
    s->stats_work_us.clear();
    s->stats_present_us.clear();
}

/* Adds this turn to the statistics and writes one line per period of wall time: the turns and the
 * pictures of the period, the average and the longest time between two turns, the resident memory,
 * the game memory, the draws and the uploads per turn, the textures, the pack reads of the period
 * (reads, KiB delivered, KiB expanded, the time spent expanding and the whole time spent in pack
 * reads, summed over threads) and the game's own counters.
 * The render counters are those of the last picture, sampled once per turn. */
void stats_turn(PerfStats *s) {
    /* The figures are gathered for the log line (--stats-every) and for the Performance panel
     * while the debug panels are shown, which takes a period of one second without the line. */
#if defined(__ANDROID__)
    /* The monitor on the screen (zp_perf_monitor) takes the figures every second, as the panel does. */
    const bool panel = true;
#else
    const bool panel = s->overlay && zdbg_overlay_visible(s->overlay);
#endif
    if (!s->stats_log && !panel && !s->bench) {
        zr_gpu_set_pass_timing(0);
        zpk_set_timing_enabled(false);
        zr_scene_set_debug_stats(zreport_running() ? 1 : 0);
        if (s->stats_start_ns)
            stats_clear(s);
        s->stats_start_ns = 0;
        return;
    }
#if defined(__ANDROID__)
    /* The monitor alone needs neither the scene's record of each part nor the time of every eighth picture. */
    const bool monitor_only = !s->stats_log && !s->bench && !(s->overlay && zdbg_overlay_visible(s->overlay));
#else
    const bool monitor_only = false;
#endif
    zr_scene_set_debug_stats(!monitor_only || zreport_running() ? 1 : 0);
    zpk_set_timing_enabled(!monitor_only);
    {
        static const uint32_t sample_every = []() -> uint32_t {
            if (const char *env = std::getenv("ZOHAR_PASS_TIMING_EVERY")) {
                int v = std::atoi(env);
                if (v >= 0)
                    return static_cast<uint32_t>(v);
            }
            return 8u;
        }();
        /* About three timed pictures a second are enough for the monitor, whatever the rate, and none would leave
         * its figure empty. */
        const uint32_t sparse = std::clamp<uint32_t>(static_cast<uint32_t>(s->figures.pictures / 3.0), 8u, 30u);
        zr_gpu_set_pass_timing(monitor_only && sample_every != 0 ? std::max(sample_every, sparse) : sample_every);
    }
    const uint64_t period_ns = s->stats_log ? s->stats_period_ns : 1000000000ull;
    uint64_t now = zp_time_ns();
    if (s->stats_log && !s->first_picture_logged && zr_context_frames(s->render) > 0) {
        s->first_picture_logged = true;
        zlog_write(s->log, ZLOG_INFO, "stats: first game picture %.0f ms after the session started",
                   static_cast<double>(now - s->session_start_ns) / 1e6);
    }
    /* Each change of the game's state, with the session time and the logic frame. */
    if (s->stats_log && s->game && s->game->stats_text) {
        char text[256] = "";
        s->game->stats_text(text, sizeof(text));
        const char *bar = std::strchr(text, '|');
        if (bar) {
            std::string state(text, static_cast<size_t>(bar - text));
            if (state != s->stats_state) {
                s->stats_state = state;
                zlog_write(s->log, ZLOG_INFO, "stats: state %s at %.3f s, frame %llu", state.c_str(),
                           static_cast<double>(now - s->session_start_ns) / 1e9,
                           static_cast<unsigned long long>(zrt_clock_frame_count()));
            }
        }
    }
    if (!s->stats_start_ns) {
        s->stats_start_ns = s->stats_session_start_ns = s->stats_last_turn_ns = now;
        zr_gpu_phase_ns(s->stats_phase_start);
        s->stats_frames_start = zr_context_frames(s->render);
        s->stats_cpu_start_ns = process_cpu_ns();
        s->stats_logic_start = zrt_clock_frame_count();
        zpk_counters(&s->stats_reads_start);
        uint32_t discard[64];
        while (zrt_clock_take_work_us(discard, 64) == 64) {
        }
        while (zr_context_take_present_intervals(s->render, discard, 64) == 64) {
        }
        return;
    }
    {
        uint32_t taken[256];
        int n = zrt_clock_take_work_us(taken, 256);
        s->stats_work_us.insert(s->stats_work_us.end(), taken, taken + n);
        if (s->bench_started)
            for (int i = 0; i < n; i++)
                s->bench_work_us += taken[i];
        if (s->bench_started)
            s->bench_work_n += static_cast<uint64_t>(n);
        for (int i = 0; i < n; i++) {
            s->plot_work[s->plot_work_next] = static_cast<float>(taken[i]) / 1000.0f;
            s->plot_work_next = (s->plot_work_next + 1) % kPlotFrames;
        }
        n = zr_context_take_present_intervals(s->render, taken, 256);
        s->stats_present_us.insert(s->stats_present_us.end(), taken, taken + n);
        for (int i = 0; i < n; i++) {
            s->plot_present[s->plot_present_next] = static_cast<float>(taken[i]) / 1000.0f;
            s->plot_present_next = (s->plot_present_next + 1) % kPlotFrames;
        }
    }
    if (s->bench && !s->bench_started && zr_context_frames(s->render) > 0) {
        /* The run's steady part starts at the first picture: the start-up is left out. */
        s->bench_started = true;
        s->bench_start_ns = now;
        s->bench_cpu_start_ns = process_cpu_ns();
        s->bench_logic_start = zrt_clock_frame_count();
        s->bench_frames_start = zr_context_frames(s->render);
        zr_gpu_phase_ns(s->bench_phase_start);
        zr_gpu_last_stats(&s->bench_timing_start);
    }
    uint64_t interval = now - s->stats_last_turn_ns;
    s->stats_last_turn_ns = now;
    s->stats_turns++;
    s->stats_turn_sum_ns += interval;
    s->stats_turn_max_ns = std::max(s->stats_turn_max_ns, interval);
    ZrGpuStats gpu = {};
    zr_gpu_last_stats(&gpu);
    s->stats_timing_now = gpu;
    s->stats_upload_bytes += gpu.vertex_bytes + gpu.index_bytes + gpu.uniform_bytes + gpu.texture_write_bytes -
                             gpu.upload_skipped_bytes + gpu.storage_bytes - gpu.storage_skipped_bytes +
                             gpu.buffer_write_bytes;
    s->stats_param_sent += gpu.storage_bytes - gpu.storage_skipped_bytes;
    s->stats_array_sent += gpu.buffer_write_bytes;
    if (gpu.compute_ns) {
        s->stats_card_ns += gpu.compute_ns;
        s->stats_card_times++;
    }
    s->stats_skipped_bytes += gpu.upload_skipped_bytes;
    ZrSceneStats scene = {};
    zr_scene_last_stats(&scene);
    s->stats_scene_vertices += scene.vertices_in;
    s->stats_scene_triangles += scene.triangles_out;
    s->stats_scene_us += scene.cpu_microseconds;
    if (s->bench_started) {
        s->bench_scene_us += scene.cpu_microseconds;
        s->bench_turns++;
    }
    s->stats_scene_strips += scene.highlight_strips + scene.reflection_strips;
    s->stats_scene_layers += scene.second_layers;
    s->stats_scene_items += scene.items;
    s->stats_scene_prepared += scene.items_prepared;
    s->stats_culled_models += scene.models_culled_by_caller;
    s->stats_culled_blocks += scene.blocks_culled_by_caller + scene.items_culled;
    s->stats_culled_frustum += scene.items_culled;
    s->stats_blocks_given += scene.blocks_given;
    s->stats_blocks_hidden += scene.blocks_hidden;
    s->stats_depth_after_scene += scene.depth_writes_after_scene;
    s->stats_camera_cuts += scene.camera_cuts;
    s->stats_camera_cuts_detected += scene.camera_cuts_detected;
    s->stats_card_vertices += scene.vertices_card;
    s->stats_card_runs += scene.runs_card;
    s->stats_param_bytes += scene.card_param_bytes;
    s->stats_vertex_bytes += gpu.vertex_bytes;
    s->stats_index_bytes += gpu.index_bytes;
    s->stats_uniform_bytes += gpu.uniform_bytes;
    s->stats_texture_bytes += gpu.texture_write_bytes;
    s->stats_draws += gpu.draws;
    if (now - s->stats_start_ns < period_ns)
        return;
    uint64_t frames = zr_context_frames(s->render);
    uint64_t pictures = frames - s->stats_frames_start;
    double turns = static_cast<double>(std::max<uint64_t>(s->stats_turns, 1));
    ZmemInfo memory = {};
    zmem_info(&memory);
    char game_text[256] = "";
    if (s->game && s->game->stats_text)
        s->game->stats_text(game_text, sizeof(game_text));
    /* The device time of a picture's passes, over the pictures of the period whose times came back:
     * the whole, by kind, the longest pass, the span from the first pass's start to the last one's
     * end, and the passes. */
    const ZrGpuStats &timing_now = s->stats_timing_now, &timing_start = s->stats_timing_start;
    const uint64_t timed = timing_now.timed_frames - timing_start.timed_frames;
    double timed_ms[ZR_GPU_TIMED_KINDS] = {}, timed_all_ms = 0, timed_longest_ms = 0, timed_span_ms = 0,
           timed_passes = 0;
    if (timed > 0 && timing_now.timed_frames >= timing_start.timed_frames) {
        const double per = 1.0 / (static_cast<double>(timed) * 1e6);
        for (int k = 0; k < ZR_GPU_TIMED_KINDS; k++) {
            timed_ms[k] = static_cast<double>(timing_now.timed_ns[k] - timing_start.timed_ns[k]) * per;
            timed_all_ms += timed_ms[k];
        }
        timed_longest_ms = static_cast<double>(timing_now.timed_longest_ns - timing_start.timed_longest_ns) * per;
        timed_span_ms = static_cast<double>(timing_now.timed_span_ns - timing_start.timed_span_ns) * per;
        timed_passes = static_cast<double>(timing_now.timed_passes - timing_start.timed_passes) / static_cast<double>(timed);
    }
    s->stats_timing_start = timing_now;
    /* The work time of the logic frames: average, median, 99th percentile and longest. */
    std::vector<uint32_t> &work = s->stats_work_us;
    double work_avg = 0, work_p50 = 0, work_p99 = 0, work_max = 0;
    if (!work.empty()) {
        uint64_t sum = 0;
        for (uint32_t w : work)
            sum += w;
        std::sort(work.begin(), work.end());
        work_avg = static_cast<double>(sum) / static_cast<double>(work.size()) / 1000.0;
        work_p50 = work[work.size() / 2] / 1000.0;
        work_p99 = work[std::min(work.size() - 1, work.size() * 99 / 100)] / 1000.0;
        work_max = work.back() / 1000.0;
    }
    /* The time between two presents: average, shortest, median, 99th percentile, longest and
     * the standard deviation, which show how evenly the pictures are paced. */
    std::vector<uint32_t> &presents = s->stats_present_us;
    double present_avg = 0, present_min = 0, present_p50 = 0, present_p99 = 0, present_max = 0, present_sd = 0;
    if (!presents.empty()) {
        double sum = 0, squares = 0;
        for (uint32_t p : presents) {
            sum += p;
            squares += static_cast<double>(p) * p;
        }
        const double n = static_cast<double>(presents.size());
        std::sort(presents.begin(), presents.end());
        present_avg = sum / n / 1000.0;
        present_sd = std::sqrt(std::max(0.0, squares / n - (sum / n) * (sum / n))) / 1000.0;
        present_min = presents.front() / 1000.0;
        present_p50 = presents[presents.size() / 2] / 1000.0;
        present_p99 = presents[std::min(presents.size() - 1, presents.size() * 99 / 100)] / 1000.0;
        present_max = presents.back() / 1000.0;
    }
    uint64_t logic = zrt_clock_frame_count();
    double logic_frames = static_cast<double>(std::max<uint64_t>(logic - s->stats_logic_start, 1));
    uint64_t cpu = process_cpu_ns();
    double cpu_share = static_cast<double>(cpu - s->stats_cpu_start_ns) / static_cast<double>(now - s->stats_start_ns);
    ZpkCounters reads = {};
    zpk_counters(&reads);
    {
        /* The rows of the Performance panel, in the reader's language, each with the reference
         * that tells whether its figure is normal. */
        const double seconds = static_cast<double>(now - s->stats_start_ns) / 1e9;
        const double kib = 1.0 / 1024.0, mib = 1.0 / 1048576.0;
        const bool deterministic = zrt_clock_mode() == ZRT_CLOCK_STEP;
        /* The time a logic frame may take: the fields it asks for at the current speed, and the
         * time a rendered frame may take when rendered frames are shorter than logic frames. */
        const int fields = zrt_clock_frame_fields();
        const int speed = zrt_clock_speed();
        const double logic_budget = fields > 0
                                        ? static_cast<double>(fields) * static_cast<double>(zrt_clock_field_period_ns()) /
                                              1e6 * ZRT_SPEED_NORMAL / static_cast<double>(speed)
                                        : 0.0;
        const double budget = logic_budget > 0.0 && zstep_active() && !zstep_measured()
                                  ? logic_budget * static_cast<double>(zstep_frame_millionths()) / 1000000.0
                                  : logic_budget;
        s->budget_ms = static_cast<float>(budget);
        auto &rows = s->perf_rows;
        rows.clear();
        auto row = [&rows](const char *label_key, std::string value, const char *tip_key, ZdbgState state) {
            rows.push_back({zstr_get(label_key), std::move(value), zstr_get(tip_key), state});
        };
        row("perf.row.period", say("perf.value.period", {number("%.1f", seconds)}), "perf.tip.period",
            ZDBG_STATE_PLAIN);
        if (zrt_clock_paused())
            row("perf.row.speed", zstr_get("perf.value.speed_paused"), "perf.tip.speed", ZDBG_STATE_WARNING);
        else if (speed != ZRT_SPEED_NORMAL)
            row("perf.row.speed", say("perf.value.speed", {number("%g", speed / 100.0)}), "perf.tip.speed",
                ZDBG_STATE_WARNING);
        {
            const double rate = static_cast<double>(logic - s->stats_logic_start) / seconds;
            if (logic_budget > 0 && !deterministic) {
                const double expected = 1000.0 / logic_budget;
                ZdbgState state = rate >= expected * 0.97  ? ZDBG_STATE_GOOD
                                  : rate >= expected * 0.9 ? ZDBG_STATE_WARNING
                                                           : ZDBG_STATE_ERROR;
                if (zrt_clock_paused())
                    state = ZDBG_STATE_INACTIVE;
                row("perf.row.logic", say("perf.value.logic", {number("%.1f", rate), number("%.2f", expected)}),
                    "perf.tip.logic", state);
            } else {
                row("perf.row.logic", say("perf.value.logic_plain", {number("%.1f", rate)}), "perf.tip.logic",
                    ZDBG_STATE_PLAIN);
            }
        }
        /* The pictures that reached the window: the presents, which in fast forward are fewer than
         * the frames drawn. */
        row("perf.row.pictures",
            say("perf.value.pictures",
                {number("%.1f", static_cast<double>(presents.empty() ? pictures : presents.size()) / seconds)}),
            "perf.tip.pictures", ZDBG_STATE_PLAIN);
        row("perf.row.present",
            say("perf.value.present",
                {number("%.2f", present_avg), number("%.2f", present_p99), number("%.1f", present_max)}),
            "perf.tip.present", ZDBG_STATE_PLAIN);
        if (budget > 0 && !deterministic) {
            /* Red when the slowest 1 % of the frames take longer than a frame may, yellow when one did. */
            ZdbgState state = work_p99 > budget   ? ZDBG_STATE_ERROR
                              : work_max > budget ? ZDBG_STATE_WARNING
                                                  : ZDBG_STATE_GOOD;
            row("perf.row.work",
                say("perf.value.work", {number("%.2f", work_avg), number("%.0f", work_avg / budget * 100.0),
                                        number("%.1f", budget), number("%.2f", work_p99), number("%.1f", work_max)}),
                "perf.tip.work", state);
        } else {
            row("perf.row.work",
                say("perf.value.work_plain",
                    {number("%.2f", work_avg), number("%.2f", work_p99), number("%.1f", work_max)}),
                "perf.tip.work", ZDBG_STATE_PLAIN);
        }
        row("perf.row.cpu",
            say("perf.value.cpu",
                {number("%.1f", cpu_share * 100.0),
                 number("%.2f", static_cast<double>(cpu - s->stats_cpu_start_ns) / logic_frames / 1e6)}),
            "perf.tip.cpu", ZDBG_STATE_PLAIN);
        row("perf.row.memory",
            say("perf.value.memory", {number("%.0f", static_cast<double>(resident_kib()) / 1024.0),
                                      number("%.0f", static_cast<double>(memory.live_bytes) * mib)}),
            "perf.tip.memory", ZDBG_STATE_PLAIN);
        row("perf.row.gpu_memory",
            say("perf.value.gpu_memory",
                {number("%u", gpu.textures), number("%.1f", static_cast<double>(gpu.texture_bytes) * mib),
                 number("%.1f", static_cast<double>(gpu.buffer_bytes) * mib),
                 number("%.1f", static_cast<double>(scene.card_array_bytes) * mib)}),
            "perf.tip.gpu_memory", ZDBG_STATE_PLAIN);
        row("perf.row.upload",
            say("perf.value.upload", {number("%.0f", static_cast<double>(s->stats_upload_bytes) / turns * kib),
                                      number("%.0f", static_cast<double>(s->stats_skipped_bytes) / turns * kib)}),
            "perf.tip.upload", ZDBG_STATE_PLAIN);
        row("perf.row.draws", number("%.0f", static_cast<double>(s->stats_draws) / turns), "perf.tip.draws",
            ZDBG_STATE_PLAIN);
        if (timed > 0)
            row("perf.row.gpu_time",
                say("perf.value.gpu_time",
                    {number("%.2f", timed_all_ms), number("%.2f", timed_ms[ZR_GPU_TIMED_DEPTH]),
                     number("%.2f", timed_ms[ZR_GPU_TIMED_SHADOW]),
                     number("%.2f", timed_all_ms - timed_ms[ZR_GPU_TIMED_DEPTH] - timed_ms[ZR_GPU_TIMED_SHADOW]),
                     number("%.2f", timed_span_ms)}),
                "perf.tip.gpu_time", ZDBG_STATE_PLAIN);
        row("perf.row.scene",
            say("perf.value.scene", {number("%.0f", static_cast<double>(s->stats_scene_vertices) / turns),
                                     number("%.0f", static_cast<double>(s->stats_scene_triangles) / turns)}),
            "perf.tip.scene", ZDBG_STATE_PLAIN);
        row("perf.row.model_vertices",
            say("perf.value.model_vertices",
                {number("%.0f", static_cast<double>(s->stats_card_vertices) / turns),
                 number("%.0f", static_cast<double>(s->stats_scene_vertices - s->stats_card_vertices) / turns),
                 kStageNames[zr_scene_vertex_stage(s->render) % ZR_VERTEX_STAGE_COUNT]}),
            "perf.tip.model_vertices", ZDBG_STATE_PLAIN);
        row("perf.row.vertex_work",
            say("perf.value.vertex_work",
                {number("%.2f", static_cast<double>(s->stats_scene_us) / turns / 1000.0),
                 number("%.3f", s->stats_card_times ? static_cast<double>(s->stats_card_ns) /
                                                          static_cast<double>(s->stats_card_times) / 1e6
                                                    : 0.0)}),
            "perf.tip.vertex_work", ZDBG_STATE_PLAIN);
        row("perf.row.reads",
            say("perf.value.reads",
                {number("%llu", static_cast<unsigned long long>(reads.reads - s->stats_reads_start.reads)),
                 number("%.0f", static_cast<double>(reads.bytes - s->stats_reads_start.bytes) * kib),
                 number("%.1f", static_cast<double>(reads.read_ns - s->stats_reads_start.read_ns) / 1e6)}),
            "perf.tip.reads", ZDBG_STATE_PLAIN);
        /* The game's state in a sentence, when the game gives one. */
        if (s->game && s->game->state_text) {
            char state_text[256] = "";
            s->game->state_text(state_text, sizeof(state_text), 1);
            if (state_text[0])
                row("perf.row.game", state_text, "perf.tip.game", ZDBG_STATE_PLAIN);
        }
    }
    s->figures.number++;
    s->figures.seconds = static_cast<double>(now - s->stats_start_ns) / 1e9;
    s->figures.pictures = static_cast<double>(pictures) / std::max(s->figures.seconds, 1e-3);
    s->figures.graphics_ms = timed_all_ms > 0 && s->stats_card_times > 0
                                 ? timed_all_ms + static_cast<double>(s->stats_card_ns) /
                                                      static_cast<double>(s->stats_card_times) / 1e6
                                 : timed_all_ms;
    s->figures.longest_ms = static_cast<double>(s->stats_turn_max_ns) / 1e6;
    zp_perf_monitor(static_cast<int>(static_cast<double>(pictures) * 1e10 / static_cast<double>(now - s->stats_start_ns)),
                    static_cast<int>(cpu_share * 100.0), static_cast<int>(timed_all_ms * 100.0),
                    static_cast<int>(resident_kib() / 1024));
    if (s->stats_log)
        zlog_write(
            s->log, ZLOG_INFO,
            "stats: t=%.0fs turns=%llu pictures=%llu logic=%llu turn-ms avg=%.2f max=%.1f "
            "work-ms avg=%.2f p50=%.2f p99=%.2f max=%.1f "
            "present-ms avg=%.2f min=%.2f p50=%.2f p99=%.2f max=%.1f sd=%.2f "
            "cpu=%.0f%% cpu-ms/frame=%.2f rss=%.1fMiB game-mem=%.1fMiB "
            "draws/turn=%.0f gpu-ms=%.2f (depth=%.2f flat=%.2f shadow=%.2f views=%.2f present=%.2f occlusion=%.2f "
            "glow=%.2f aa=%.2f reflect=%.2f contact=%.2f bounce=%.2f longest=%.2f "
            "span=%.2f passes=%.1f) "
            "upload-KiB/turn=%.1f (vtx=%.1f idx=%.1f uni=%.1f tex=%.1f, unchanged and not sent=%.1f) "
            "textures=%u (%.1fMiB) "
            "gpu-buffers=%.1fMiB scene: vertices=%.0f triangles=%.0f second-strips=%.0f (layered %.0f) items=%.0f (prepared %.0f) vertex-stage-ms=%.2f "
            "culled-models=%.1f culled-blocks=%.1f (frustum %.1f) blocks-given=%.1f blocks-hidden=%.1f depth-writes-after-scene=%.1f "
            "camera-cuts=%llu (detected %llu) "
            "card: stage=%s vertices=%.0f strips=%.0f cpu-vertices=%.0f params-KiB=%.1f (sent %.1f) "
            "arrays-sent-KiB=%.1f "
            "arrays-held=%.1fMiB card-ms=%.3f inherited-state-draws=%llu "
            "items-on-card=%u kept-wide=%u kept-joints=%u kept-room=%u "
            "reads=%llu read-KiB=%.0f expanded-KiB=%.0f expand-ms=%.1f read-ms=%.1f %s",
            static_cast<double>(now - s->stats_session_start_ns) / 1e9, static_cast<unsigned long long>(s->stats_turns),
            static_cast<unsigned long long>(pictures), static_cast<unsigned long long>(logic - s->stats_logic_start),
            static_cast<double>(s->stats_turn_sum_ns) / turns / 1e6, static_cast<double>(s->stats_turn_max_ns) / 1e6,
            work_avg, work_p50, work_p99, work_max, present_avg, present_min, present_p50, present_p99, present_max,
            present_sd, cpu_share * 100.0, static_cast<double>(cpu - s->stats_cpu_start_ns) / logic_frames / 1e6,
            static_cast<double>(resident_kib()) / 1024.0, static_cast<double>(memory.live_bytes) / 1048576.0,
            static_cast<double>(s->stats_draws) / turns, timed_all_ms, timed_ms[ZR_GPU_TIMED_DEPTH],
            timed_ms[ZR_GPU_TIMED_FLAT], timed_ms[ZR_GPU_TIMED_SHADOW], timed_ms[ZR_GPU_TIMED_VIEWS],
            timed_ms[ZR_GPU_TIMED_PRESENT], timed_ms[ZR_GPU_TIMED_OCCLUSION], timed_ms[ZR_GPU_TIMED_GLOW],
            timed_ms[ZR_GPU_TIMED_ANTIALIAS], timed_ms[ZR_GPU_TIMED_REFLECT], timed_ms[ZR_GPU_TIMED_CONTACT],
            timed_ms[ZR_GPU_TIMED_BOUNCE], timed_longest_ms, timed_span_ms, timed_passes,
            static_cast<double>(s->stats_upload_bytes) / turns / 1024.0,
            static_cast<double>(s->stats_vertex_bytes) / turns / 1024.0,
            static_cast<double>(s->stats_index_bytes) / turns / 1024.0,
            static_cast<double>(s->stats_uniform_bytes) / turns / 1024.0,
            static_cast<double>(s->stats_texture_bytes) / turns / 1024.0,
            static_cast<double>(s->stats_skipped_bytes) / turns / 1024.0, gpu.textures,
            static_cast<double>(gpu.texture_bytes) / 1048576.0, static_cast<double>(gpu.buffer_bytes) / 1048576.0,
            static_cast<double>(s->stats_scene_vertices) / turns, static_cast<double>(s->stats_scene_triangles) / turns,
            static_cast<double>(s->stats_scene_strips) / turns, static_cast<double>(s->stats_scene_layers) / turns,
            static_cast<double>(s->stats_scene_items) / turns, static_cast<double>(s->stats_scene_prepared) / turns,
            static_cast<double>(s->stats_scene_us) / turns / 1000.0,
            static_cast<double>(s->stats_culled_models) / turns, static_cast<double>(s->stats_culled_blocks) / turns,
            static_cast<double>(s->stats_culled_frustum) / turns,
            static_cast<double>(s->stats_blocks_given) / turns, static_cast<double>(s->stats_blocks_hidden) / turns,
            static_cast<double>(s->stats_depth_after_scene) / turns,
            static_cast<unsigned long long>(s->stats_camera_cuts),
            static_cast<unsigned long long>(s->stats_camera_cuts_detected),
            kStageNames[zr_scene_vertex_stage(s->render) % ZR_VERTEX_STAGE_COUNT],
            static_cast<double>(s->stats_card_vertices) / turns, static_cast<double>(s->stats_card_runs) / turns,
            static_cast<double>(s->stats_scene_vertices - s->stats_card_vertices) / turns,
            static_cast<double>(s->stats_param_bytes) / turns / 1024.0,
            static_cast<double>(s->stats_param_sent) / turns / 1024.0,
            static_cast<double>(s->stats_array_sent) / turns / 1024.0,
            static_cast<double>(scene.card_array_bytes) / 1048576.0,
            s->stats_card_times ? static_cast<double>(s->stats_card_ns) / static_cast<double>(s->stats_card_times) / 1e6
                                : 0.0,
            static_cast<unsigned long long>(zr_scene_inherited_state_draws()), scene.items_by_stage[ZR_ITEM_STAGE_CARD],
            scene.items_by_stage[ZR_ITEM_STAGE_WIDE], scene.items_by_stage[ZR_ITEM_STAGE_JOINTS],
            scene.items_by_stage[ZR_ITEM_STAGE_ROOM],
            static_cast<unsigned long long>(reads.reads - s->stats_reads_start.reads),
            static_cast<double>(reads.bytes - s->stats_reads_start.bytes) / 1024.0,
            static_cast<double>(reads.bytes_expanded - s->stats_reads_start.bytes_expanded) / 1024.0,
            static_cast<double>(reads.expand_ns - s->stats_reads_start.expand_ns) / 1e6,
            static_cast<double>(reads.read_ns - s->stats_reads_start.read_ns) / 1e6, game_text);
    if (s->stats_log && s->bench) {
        uint64_t phase[ZR_GPU_PHASES];
        zr_gpu_phase_ns(phase);
        double ms[ZR_GPU_PHASES];
        for (int i = 0; i < ZR_GPU_PHASES; i++) {
            ms[i] = static_cast<double>(phase[i] - s->stats_phase_start[i]) / 1e6 /
                    static_cast<double>(std::max<uint64_t>(pictures, 1));
            s->stats_phase_start[i] = phase[i];
        }
        zlog_write(s->log, ZLOG_INFO,
                   "calls: ms a picture: encode=%.2f finish=%.2f submit=%.2f acquire=%.2f present=%.2f wait=%.2f",
                   ms[ZR_GPU_PHASE_ENCODE], ms[ZR_GPU_PHASE_FINISH], ms[ZR_GPU_PHASE_SUBMIT],
                   ms[ZR_GPU_PHASE_ACQUIRE], ms[ZR_GPU_PHASE_PRESENT], ms[ZR_GPU_PHASE_WAIT]);
    }
    stats_clear(s);
    if (s->stats_log && zr_scene_vertex_stage(s->render) == ZR_VERTEX_STAGE_COMPARE)
        stats_compare_line(s);
    s->stats_start_ns = now;
    s->stats_frames_start = frames;
    s->stats_cpu_start_ns = cpu;
    s->stats_logic_start = logic;
    s->stats_reads_start = reads;
}

/* The Performance panel of the debug overlay: the figures of the last period in sentences with
 * their references, then the frame times of the last frames against the time a frame may take. */
void draw_performance(void *user) {
    PerfStats *s = static_cast<PerfStats *>(user);
    if (zrt_clock_mode() == ZRT_CLOCK_STEP)
        zdbg_text_wrapped("%s", zstr_get("perf.deterministic"));
    if (s->perf_rows.empty()) {
        zdbg_text("%s", zstr_get("perf.measuring"));
        return;
    }
    if (zdbg_begin_table("performance", 2, 0)) {
        for (const PerfRow &r : s->perf_rows) {
            zdbg_value_row(r.label.c_str(), r.value.c_str(), r.state);
            zdbg_tooltip(r.tip.c_str());
        }
        zdbg_end_table();
    }
    if (!zdbg_collapsing_header(zstr_get("perf.frames.header"), true))
        return;
    /* The plots reach twice the budget, so that the line of the budget sits in their middle. */
    const float budget = s->budget_ms;
    const float top = budget > 0 ? budget * 2.0f : 50.0f;
    std::string caption = say("perf.frames.work", {number("%.1f", static_cast<double>(budget))});
    zdbg_text_wrapped("%s", caption.c_str());
    zdbg_tooltip(zstr_get("perf.tip.frames.work"));
    zdbg_plot_budget("##work", s->plot_work, kPlotFrames, s->plot_work_next, top, budget, 60.0f, nullptr);
    caption = say("perf.frames.present", {number("%.1f", static_cast<double>(budget))});
    zdbg_text_wrapped("%s", caption.c_str());
    zdbg_tooltip(zstr_get("perf.tip.frames.present"));
    zdbg_plot_budget("##present", s->plot_present, kPlotFrames, s->plot_present_next, top, budget, 60.0f, nullptr);
    ZrGpuDevice *gpu = zr_context_gpu(s->render);
    ZrGpuInfo info;
    zr_gpu_get_info(gpu, &info);
    caption = say("perf.frames.adapter", {info.adapter, info.backend});
    zdbg_text("%s", caption.c_str());
    const uint64_t errors = zr_gpu_error_count(gpu);
    caption = say("perf.frames.errors", {number("%llu", static_cast<unsigned long long>(errors))});
    zdbg_text_state(errors ? ZDBG_STATE_ERROR : ZDBG_STATE_GOOD, "%s", caption.c_str());
    zdbg_tooltip(zstr_get("perf.tip.frames.errors"));
    caption = say("perf.frames.pipelines", {number("%d", zr_gpu_pipeline_count(gpu))});
    zdbg_text("%s", caption.c_str());
    zdbg_tooltip(zstr_get("perf.tip.frames.pipelines"));
}

} // namespace

PerfStats *perf_stats_create(ZrContext *render, const ZGameModule *game, int log, uint64_t session_start_ns) {
    PerfStats *s = new PerfStats();
    s->render = render;
    s->game = game;
    s->log = log;
    s->session_start_ns = session_start_ns;
    const char *bench = std::getenv("ZOHAR_BENCH");
    s->bench = bench && bench[0] == '1';
    /* The phase timers of the device read the clock only for the bench. */
    if (s->bench)
        zr_gpu_set_phase_timing(true);
    return s;
}

void perf_stats_set_overlay(PerfStats *s, ZdbgOverlay *overlay) {
    s->overlay = overlay;
}

void perf_stats_set_period(PerfStats *s, int seconds) {
    s->stats_period_ns = static_cast<uint64_t>(seconds) * 1000000000ull;
    s->stats_log = seconds > 0;
}

void perf_stats_turn(PerfStats *s) {
    stats_turn(s);
}

void perf_stats_end(PerfStats *s) {
    /* The comparison's totals over the whole run. */
    if (zr_scene_vertex_stage(s->render) == ZR_VERTEX_STAGE_COMPARE)
        stats_compare_line(s);
    if (!s->bench || !s->bench_started)
        return;
    /* The bench summary: where the wall time of a frame went, per logic frame, after the first
     * picture. work = the game's logic frames, scene = the scene service's processor time, the gpu
     * phases are the wall time of the calls on the thread that draws, gpu-pass = the device's own
     * time of the passes (timestamps). The phases overlap the work of other threads. */
    const uint64_t now = zp_time_ns();
    const double wall_s = static_cast<double>(now - s->bench_start_ns) / 1e9;
    const double logic = static_cast<double>(std::max<uint64_t>(zrt_clock_frame_count() - s->bench_logic_start, 1));
    const double pictures = static_cast<double>(zr_context_frames(s->render) - s->bench_frames_start);
    uint64_t phase[ZR_GPU_PHASES];
    zr_gpu_phase_ns(phase);
    double ph[ZR_GPU_PHASES];
    for (int i = 0; i < ZR_GPU_PHASES; i++)
        ph[i] = static_cast<double>(phase[i] - s->bench_phase_start[i]) / logic / 1e6;
    ZrGpuStats gpu = {};
    zr_gpu_last_stats(&gpu);
    double pass_ms = 0;
    const uint64_t timed = gpu.timed_frames - s->bench_timing_start.timed_frames;
    if (timed > 0)
        for (int k = 0; k < ZR_GPU_TIMED_KINDS; k++)
            pass_ms += static_cast<double>(gpu.timed_ns[k] - s->bench_timing_start.timed_ns[k]) / 1e6 /
                       static_cast<double>(timed);
    const double cpu_ms = static_cast<double>(process_cpu_ns() - s->bench_cpu_start_ns) / logic / 1e6;
    const double work_ms =
        s->bench_work_n ? static_cast<double>(s->bench_work_us) / static_cast<double>(s->bench_work_n) / 1000.0 : 0.0;
    zlog_write(s->log, ZLOG_INFO,
               "bench: wall=%.2fs logic=%.0f pictures=%.0f logic-fps=%.1f frame-ms=%.3f | per logic frame: "
               "work=%.3f scene-cpu=%.3f cpu-total=%.3f | gpu calls: encode=%.3f finish=%.3f acquire=%.3f submit=%.3f "
               "present=%.3f wait=%.3f | gpu-pass=%.3f (timed pictures %llu)",
               wall_s, logic, pictures, logic / wall_s, wall_s * 1000.0 / logic, work_ms,
               static_cast<double>(s->bench_scene_us) / std::max<double>(static_cast<double>(s->bench_turns), 1.0) /
                   1000.0,
               cpu_ms, ph[ZR_GPU_PHASE_ENCODE], ph[ZR_GPU_PHASE_FINISH], ph[ZR_GPU_PHASE_ACQUIRE], ph[ZR_GPU_PHASE_SUBMIT],
               ph[ZR_GPU_PHASE_PRESENT], ph[ZR_GPU_PHASE_WAIT], pass_ms, static_cast<unsigned long long>(timed));
}

const PerfFigures &perf_stats_figures(const PerfStats *s) {
    return s->figures;
}

void perf_stats_draw_panel(void *user) {
    draw_performance(user);
}

uint64_t perf_resident_kib(void) {
    return resident_kib();
}
