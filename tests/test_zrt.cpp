#include "zohar/zp.h"
#include "zohar/zrt.h"
#include "ztest.h"

#include <cfenv>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static std::vector<int> order;
static const int kRounds = 10000;
static int rounds_done[4];
static float tiny_result[4];
static int rounding_mode[4];

static void body(int index) {
    /* The float mode is set before the entry runs: tiny results flush to zero, rounding is toward zero. */
    volatile float tiny = 1e-38f;
    volatile float divisor = 1e10f;
    tiny_result[index] = tiny / divisor;
    volatile float one = 1.0f, three = 3.0f;
    rounding_mode[index] = (one / three) * three < 1.0f; /* toward zero leaves the product below one */
    for (int i = 0; i < kRounds; i++) {
        if (order.size() < 64)
            order.push_back(index);
        rounds_done[index]++;
        if (index == 3 && i == kRounds - 1)
            zrt_coop_request_exit(42);
        zrt_coop_yield();
    }
}
static void entry0() {
    body(0);
}
static void entry1() {
    body(1);
}
static void entry2() {
    body(2);
}
static void entry3() {
    body(3);
}

/* The processor time of this process. (On Windows std::clock is the wall time since the start.) */
static double cpu_seconds() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    auto seconds = [](const FILETIME &t) {
        return static_cast<double>((static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 1e7;
    };
    return seconds(kernel) + seconds(user);
#else
    return static_cast<double>(std::clock()) / CLOCKS_PER_SEC;
#endif
}

int main() {
    zp_init("zohar-test");

    /* ---- Four threads in the original order for 10,000 rotations each ---- */
    void (*const entries[4])(void) = {entry0, entry1, entry2, entry3};
    ZrtCoop *coop = zrt_coop_create(4, entries, nullptr);
    static int main_turns = 0;
    zrt_coop_set_main_turn(coop, [](void *) { main_turns++; }, nullptr);
    ZTEST_CHECK_EQ(zrt_coop_current(), -1);
    uint64_t wall_start = zp_time_ns();
    double cpu_start = cpu_seconds();
    int reason = zrt_coop_run(coop);
    double cpu_used = cpu_seconds() - cpu_start;
    double wall_used = static_cast<double>(zp_time_ns() - wall_start) / 1e9;
    ZTEST_CHECK_EQ(reason, 42);
    for (int i = 0; i < 4; i++) {
        ZTEST_CHECK_EQ(rounds_done[i], kRounds);
        ZTEST_CHECK(tiny_result[i] == 0.0f);
        ZTEST_CHECK_EQ(rounding_mode[i], 1);
    }
    bool in_order = order.size() == 64;
    for (size_t i = 0; i < order.size(); i++)
        in_order = in_order && order[i] == static_cast<int>(i % 4);
    ZTEST_CHECK(in_order);
    /* The calling thread got one turn per round, while no game thread ran. */
    ZTEST_CHECK(main_turns >= kRounds - 1 && main_turns <= kRounds);
    ZTEST_CHECK(zrt_coop_rotations(coop) >= static_cast<uint64_t>(kRounds) * 4 - 1);
    /* Exactly one thread runs at a time, the rest sleep: processor time stays near wall time
     * instead of four times it. */
    std::printf("coop: %.3f s wall, %.3f s processor\n", wall_used, cpu_used);
    ZTEST_CHECK(cpu_used < wall_used * 2.0 + 0.05);

    /* ---- Float to integer conversion with the console's rule ---- */
    ZTEST_CHECK_EQ(zrt_float_to_int(1.9f), 1);
    ZTEST_CHECK_EQ(zrt_float_to_int(-1.9f), -1);
    ZTEST_CHECK_EQ(zrt_float_to_int(3e9f), INT32_MAX);
    ZTEST_CHECK_EQ(zrt_float_to_int(-3e9f), INT32_MIN);
    ZTEST_CHECK_EQ(zrt_float_to_int(std::nanf("")), INT32_MAX);
    ZTEST_CHECK_EQ(zrt_float_to_int(-std::nanf("")), INT32_MIN);

    /* ---- Frame clock ---- */
    ZTEST_CHECK_EQ(zrt_clock_field_period_ns(), 16683333);
    /* Deterministic mode never waits. */
    zrt_clock_set_mode(ZRT_CLOCK_STEP);
    uint64_t a = zp_time_ns();
    int late = -1;
    for (int i = 0; i < 1000; i++)
        zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK(zp_time_ns() - a < 50000000);
    ZTEST_CHECK_EQ(late, 0);

    /* Timer mode: 30 frames of two fields take 30 * 2 * 16.683 ms, without spinning. */
    zrt_clock_set_mode(ZRT_CLOCK_TIMER);
    zrt_clock_wait_frame(2, &late);
    a = zp_time_ns();
    cpu_start = cpu_seconds();
    for (int i = 0; i < 30; i++) {
        zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK_EQ(late, 0);
    }
    double elapsed_ms = static_cast<double>(zp_time_ns() - a) / 1e6;
    cpu_used = cpu_seconds() - cpu_start;
    std::printf("clock: 30 frames in %.3f ms (expected 1001.000), %.3f s processor\n", elapsed_ms, cpu_used);
    ZTEST_CHECK(std::fabs(elapsed_ms - 1001.0) < 2.0);
    ZTEST_CHECK(cpu_used < 0.2);

    /* A late frame: work that overruns by two and a half fields reports the extra fields and the clock stays on the field grid. */
    a = zp_time_ns();
    zp_sleep_until_ns(a + 16683333ull * 9 / 2); /* four and a half fields: two and a half over the two allowed */
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK_EQ(late, 3);
    double grid = static_cast<double>(zp_time_ns() - a) / 16683333.0;
    ZTEST_CHECK(std::fabs(grid - std::round(grid)) < 0.1);
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK_EQ(late, 0);

    /* A field wait lengthens the frame by one field and counts no frame. */
    uint64_t frames_before = zrt_clock_frame_count();
    a = zp_time_ns();
    zrt_clock_wait_field(&late);
    ZTEST_CHECK_EQ(late, 0);
    ZTEST_CHECK_EQ(zrt_clock_frame_count(), frames_before);
    elapsed_ms = static_cast<double>(zp_time_ns() - a) / 1e6;
    ZTEST_CHECK(std::fabs(elapsed_ms - 16.683) < 2.0);
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK_EQ(zrt_clock_frame_count(), frames_before + 1);

    /* zrt_clock_mark_span in audio mode stays in the audio time base so wait_frame does not hang. */
    {
        struct FakeAudio {
            uint64_t origin_wall_ns;
        } fake_audio = {zp_time_ns()};
        auto audio_played = [](void *user) -> uint64_t {
            const uint64_t now = zp_time_ns();
            const uint64_t origin = static_cast<FakeAudio *>(user)->origin_wall_ns;
            return now > origin ? now - origin : 0;
        };
        zrt_clock_set_audio_source(audio_played, &fake_audio);
        zrt_clock_set_mode(ZRT_CLOCK_AUDIO);
        const uint32_t first_span = zrt_clock_mark_span(2, true);
        ZTEST_CHECK(first_span >= 1 && first_span <= 1000000);
        const uint64_t wait_start = zp_time_ns();
        zrt_clock_wait_frame(2, &late);
        const double wait_ms = static_cast<double>(zp_time_ns() - wait_start) / 1e6;
        ZTEST_CHECK(wait_ms < 500.0);
        ZTEST_CHECK_EQ(late, 0);
        zp_sleep_until_ns(zp_time_ns() + 16683333ull);
        const uint32_t second_span = zrt_clock_mark_span(2, true);
        ZTEST_CHECK(second_span > 200000 && second_span <= 1000000);
        zrt_clock_set_mode(ZRT_CLOCK_TIMER);
        zrt_clock_set_audio_source(nullptr, nullptr);
    }

    /* In audio mode, a minor late frame keeps frame_start at the original deadline so the next
     * frame catches right back up to the audio timeline instead of falling permanently behind.
     * Also verify the extended catch-up window (~1 s = 60 fields <= 120 fields) catches up
     * cleanly, while a huge stall (> 120 fields) re-anchors to now. */
    {
        uint64_t fake_audio_ns = 0;
        const uint64_t field_ns = zrt_clock_field_period_ns();
        auto manual_audio = [](void *user) -> uint64_t { return *static_cast<uint64_t *>(user); };
        zrt_clock_set_audio_source(manual_audio, &fake_audio_ns);
        zrt_clock_set_mode(ZRT_CLOCK_AUDIO);
        /* Frame 0 starts the clock at 0. */
        zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK_EQ(late, 0);
        /* Frame 1 arrives 1.5 fields past its 2-field deadline (2 extra fields late). */
        fake_audio_ns = field_ns * 7 / 2;
        zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK_EQ(late, 2);
        /* Frame 2 arrives right at 4 fields: because next_start stayed at 2*field_ns, its
         * deadline is 4*field_ns and it completes immediately without falling behind. */
        fake_audio_ns = field_ns * 4;
        const uint64_t catchup_start = zp_time_ns();
        zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK_EQ(late, 0);
        ZTEST_CHECK(zp_time_ns() - catchup_start < 50000000ull);

        /* A 60-field (~1 s) focus-loss hitch in whole-frame audio mode preserves catch-up debt. */
        fake_audio_ns = field_ns * 66; /* 60 fields past deadline (6 * field_ns) */
        zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK_EQ(late, 60);
        /* Next call advances deadline to 8 * field_ns (still behind 66 * field_ns -> late = 58). */
        zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK_EQ(late, 58);

        /* Same in span audio mode (zrt_clock_wait_span): a 60-field stall carries debt instead of dropping sync. */
        fake_audio_ns = field_ns * 66;
        const uint32_t span_m = zrt_clock_wait_span(2, 1, 2, true, &late);
        ZTEST_CHECK_EQ(span_m, 1000000u);
        ZTEST_CHECK(late > 30);
        /* frame_start moved by 2 fields to 10 * field_ns, so another immediate span still sees debt. */
        const uint32_t span_m2 = zrt_clock_wait_span(2, 1, 2, false, &late);
        ZTEST_CHECK_EQ(span_m2, 1000000u);
        ZTEST_CHECK(late > 30);

        /* A huge stall (> 120 fields) re-anchors to now instead of catching up forever. */
        fake_audio_ns = field_ns * 300;
        zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK(late > 120);
        /* Next frame at fake_audio_ns + 2 fields completes on time (late == 0). */
        fake_audio_ns = field_ns * 302;
        zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK_EQ(late, 0);

        zrt_clock_set_mode(ZRT_CLOCK_TIMER);
        zrt_clock_set_audio_source(nullptr, nullptr);
    }

    /* Audio clock waits sleep in the kernel instead of busy-spinning 100% CPU. */
    {
        struct FakeAudio {
            uint64_t origin_wall_ns;
        } fake_audio = {zp_time_ns()};
        auto audio_played = [](void *user) -> uint64_t {
            const uint64_t now = zp_time_ns();
            const uint64_t origin = static_cast<FakeAudio *>(user)->origin_wall_ns;
            return now > origin ? now - origin : 0;
        };
        zrt_clock_set_audio_source(audio_played, &fake_audio);
        zrt_clock_set_mode(ZRT_CLOCK_AUDIO);
        zrt_clock_wait_frame(2, &late);
        const uint64_t audio_wall_start = zp_time_ns();
        const double audio_cpu_start = cpu_seconds();
        for (int i = 0; i < 15; i++) {
            zrt_clock_wait_frame(2, &late);
            ZTEST_CHECK_EQ(late, 0);
        }
        const double audio_wall_s = static_cast<double>(zp_time_ns() - audio_wall_start) / 1e9;
        const double audio_cpu_s = cpu_seconds() - audio_cpu_start;
        std::printf("audio clock: 15 frames in %.3f s wall, %.3f s processor\n", audio_wall_s, audio_cpu_s);
        ZTEST_CHECK(audio_wall_s > 0.45 && audio_wall_s < 0.65);
        ZTEST_CHECK(audio_cpu_s < audio_wall_s * 0.5);
        zrt_clock_set_mode(ZRT_CLOCK_TIMER);
        zrt_clock_set_audio_source(nullptr, nullptr);
    }

    zp_shutdown();
    ZTEST_END();
}
