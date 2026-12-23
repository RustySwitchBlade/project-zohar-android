/* The play log (play_log.h). */
#include "play_log.h"

#include "perf_stats.h"
#include "problem_report.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zrt.h"

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <string>

namespace {

constexpr uint64_t kSecondNs = 1000000000ull;
constexpr uint64_t kPeriodNs = 30 * kSecondNs;
/* A turn of a game at 30 pictures a second has 33 ms: from three of them on a player sees a stop. */
constexpr uint64_t kLongNs = kSecondNs / 10;
/* Loading makes many long turns in a row: the first ones of a period have lines, the rest are counted. */
constexpr int kLongLines = 5;

} // namespace

struct PlayLog {
    ZrContext *render = nullptr;
    const ZGameModule *game = nullptr;
    const ZcfgOption *on = nullptr;
    int log = 0;
    bool paused = false;
    uint64_t last_ns = 0; /* the last turn, 0 when the next one has nothing to be measured from */
    /* The period of the next summary: played time only. */
    uint64_t played_ns = 0, longest_ns = 0, long_ns = 0;
    int long_turns = 0;
    uint64_t pictures_start = 0;
    std::clock_t cpu_start = 0;
    /* The second that runs, and the slowest whole one of the period. */
    uint64_t second_ns = 0, second_pictures = 0;
    double slowest = -1.0;
};

namespace {

void begin_period(PlayLog *p) {
    p->played_ns = p->longest_ns = p->long_ns = p->second_ns = 0;
    p->long_turns = 0;
    p->slowest = -1.0;
    p->pictures_start = p->second_pictures = zr_context_frames(p->render);
    p->cpu_start = std::clock();
}

std::string where(const PlayLog *p) {
    char text[256] = "";
    problem_where_text(p->game, text, sizeof(text));
    return text[0] ? text : "the game does not say where the play is";
}

void write_summary(PlayLog *p) {
    const double seconds = static_cast<double>(p->played_ns) / 1e9;
    if (seconds < 1.0)
        return;
    const double pictures = static_cast<double>(zr_context_frames(p->render) - p->pictures_start) / seconds;
    const double cpu = static_cast<double>(std::clock() - p->cpu_start) / CLOCKS_PER_SEC / seconds * 100.0;
    char device[160] = "";
    const bool has_device = zp_device_state(device, sizeof(device));
    zlog_write(p->log, ZLOG_INFO,
               "%.0f s: %.1f pictures a second, slowest second %.0f, longest turn %.0f ms, %d long ones (%.1f s in all), "
               "processor %.0f %%, memory %llu MiB%s%s. %s",
               seconds, pictures, p->slowest < 0.0 ? pictures : p->slowest, static_cast<double>(p->longest_ns) / 1e6,
               p->long_turns, static_cast<double>(p->long_ns) / 1e9, cpu,
               static_cast<unsigned long long>(perf_resident_kib() / 1024), has_device ? ", " : "", device,
               where(p).c_str());
}

} // namespace

PlayLog *play_log_create(ZrContext *render, const ZGameModule *game, const ZcfgOption *on) {
    PlayLog *p = new PlayLog;
    p->render = render;
    p->game = game;
    p->on = on;
    p->log = zlog_channel("play");
    begin_period(p);
    return p;
}

void play_log_destroy(PlayLog *p) {
    if (p && p->on && zcfg_get_bool(p->on))
        write_summary(p);
    delete p;
}

void play_log_turn(PlayLog *p) {
    if (!p || p->paused)
        return;
    if (!p->on || !zcfg_get_bool(p->on)) {
        p->last_ns = 0;
        return;
    }
    const uint64_t now = zp_time_ns();
    if (p->last_ns == 0) {
        begin_period(p);
        p->last_ns = now;
        return;
    }
    const uint64_t turn = now - p->last_ns;
    p->last_ns = now;
    p->played_ns += turn;
    p->longest_ns = std::max(p->longest_ns, turn);
    if (turn >= kLongNs) {
        p->long_ns += turn;
        if (p->long_turns++ < kLongLines)
            zlog_write(p->log, ZLOG_INFO, "a turn of %.0f ms. %s", static_cast<double>(turn) / 1e6, where(p).c_str());
    }
    p->second_ns += turn;
    if (p->second_ns >= kSecondNs) {
        const uint64_t pictures = zr_context_frames(p->render);
        const double rate = static_cast<double>(pictures - p->second_pictures) * 1e9 / static_cast<double>(p->second_ns);
        p->slowest = p->slowest < 0.0 ? rate : std::min(p->slowest, rate);
        p->second_pictures = pictures;
        p->second_ns = 0;
    }
    if (p->played_ns >= kPeriodNs) {
        write_summary(p);
        begin_period(p);
    }
}

void play_log_pause(PlayLog *p, const char *why) {
    if (!p || p->paused)
        return;
    p->paused = true;
    if (!p->on || !zcfg_get_bool(p->on))
        return;
    write_summary(p);
    zlog_write(p->log, ZLOG_INFO, "%s", why);
}

void play_log_resume(PlayLog *p) {
    if (!p || !p->paused)
        return;
    p->paused = false;
    p->last_ns = 0;
}
