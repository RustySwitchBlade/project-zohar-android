/* The game speed of the frame clock: slower and faster fields in the timer mode, the pause with
 * its single steps, and the modes that keep their pace. */
#include "zohar/zp.h"
#include "zohar/zrt.h"
#include "ztest.h"

#include <cmath>
#include <cstdio>

namespace {

/* The time in milliseconds that frames of fields each take in the timer mode, after a first
 * frame that starts the clock. */
double frames_ms(int frames, int fields) {
    int late = 0;
    zrt_clock_wait_frame(fields, &late);
    const uint64_t start = zp_time_ns();
    for (int i = 0; i < frames; i++)
        zrt_clock_wait_frame(fields, &late);
    return static_cast<double>(zp_time_ns() - start) / 1e6;
}

} // namespace

int main() {
    zp_init("zohar-test");
    /* A field of 4 ms keeps the test short: 10 frames of 2 fields last 80 ms at the normal speed. */
    zrt_clock_set_field_period_ns(4000000);
    zrt_clock_set_mode(ZRT_CLOCK_TIMER);
    ZTEST_CHECK_EQ(zrt_clock_speed(), ZRT_SPEED_NORMAL);
    const double normal = frames_ms(10, 2);
    zrt_clock_set_speed(50);
    ZTEST_CHECK_EQ(zrt_clock_speed(), 50);
    const double half = frames_ms(10, 2);
    zrt_clock_set_speed(400);
    const double quadruple = frames_ms(10, 2);
    zrt_clock_set_speed(ZRT_SPEED_NORMAL);
    std::printf("speed: 10 frames in %.1f ms at the normal speed, %.1f ms at half, %.1f ms at four times\n", normal,
                half, quadruple);
    ZTEST_CHECK(std::fabs(normal - 80.0) < 8.0);
    ZTEST_CHECK(std::fabs(half - 160.0) < 12.0);
    ZTEST_CHECK(std::fabs(quadruple - 20.0) < 6.0);
    /* The field period itself does not change: the speed is the clock's own. */
    ZTEST_CHECK_EQ(zrt_clock_field_period_ns(), 4000000u);
    ZTEST_CHECK_EQ(zrt_clock_frame_fields(), 2);
    /* Out of range speeds are clamped. */
    zrt_clock_set_speed(1);
    ZTEST_CHECK_EQ(zrt_clock_speed(), 10);
    zrt_clock_set_speed(100000);
    ZTEST_CHECK_EQ(zrt_clock_speed(), 1000);
    zrt_clock_set_speed(ZRT_SPEED_NORMAL);

    /* A slower speed is not lateness: the frames report no late field. */
    int late = 0;
    zrt_clock_set_speed(25);
    zrt_clock_wait_frame(2, &late);
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK_EQ(late, 0);
    zrt_clock_set_speed(ZRT_SPEED_NORMAL);

    /* Pause and steps: the hold starts at once and each step lets exactly its frames run. */
    ZTEST_CHECK(!zrt_clock_holding());
    zrt_clock_set_paused(true);
    ZTEST_CHECK(zrt_clock_paused());
    ZTEST_CHECK(zrt_clock_holding());
    const uint64_t at = zrt_clock_frame_count();
    zrt_clock_step(1);
    ZTEST_CHECK(!zrt_clock_holding());
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK_EQ(zrt_clock_frame_count(), at + 1);
    ZTEST_CHECK(zrt_clock_holding());
    /* A field that lengthens a frame is not a logic frame and does not end a step. */
    zrt_clock_step(2);
    zrt_clock_wait_field(&late);
    ZTEST_CHECK(!zrt_clock_holding());
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK(!zrt_clock_holding());
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK(zrt_clock_holding());
    ZTEST_CHECK_EQ(zrt_clock_frame_count(), at + 3);
    /* Steps asked for one after the other add up. */
    zrt_clock_step(1);
    zrt_clock_step(1);
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK(!zrt_clock_holding());
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK(zrt_clock_holding());
    /* Going on ends the hold; a pause after that holds again at once, without an old step. */
    zrt_clock_set_paused(false);
    ZTEST_CHECK(!zrt_clock_paused());
    ZTEST_CHECK(!zrt_clock_holding());
    zrt_clock_wait_frame(2, &late);
    zrt_clock_set_paused(true);
    ZTEST_CHECK(zrt_clock_holding());
    zrt_clock_set_paused(false);
    /* A step while the game runs pauses it after that many frames. */
    zrt_clock_step(1);
    ZTEST_CHECK(zrt_clock_paused());
    ZTEST_CHECK(!zrt_clock_holding());
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK(zrt_clock_holding());
    zrt_clock_set_paused(false);

    /* Unscaled logic time accumulates raw field_ns regardless of speed, and ignores non-tick waits. */
    {
        zrt_clock_set_mode(ZRT_CLOCK_TIMER);
        zrt_clock_set_speed(400);
        const uint64_t logic_before = zrt_clock_logic_ns();
        for (int i = 0; i < 5; i++)
            zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK_EQ(zrt_clock_logic_ns() - logic_before, 5u * 2u * 4000000u);
        zrt_clock_wait_field(&late);
        ZTEST_CHECK_EQ(zrt_clock_logic_ns() - logic_before, 5u * 2u * 4000000u);
        zrt_clock_mark_span(2, false);
        ZTEST_CHECK_EQ(zrt_clock_logic_ns() - logic_before, 5u * 2u * 4000000u);
        zrt_clock_mark_span(2, true);
        ZTEST_CHECK_EQ(zrt_clock_logic_ns() - logic_before, 6u * 2u * 4000000u);
        /* Fractional fixed-rate spans (e.g. 60 FPS = 1/2 of a 2-field logic frame) advance
         * logic_ns smoothly by their exact share on each rendered frame. */
        zrt_clock_wait_span(2, 1, 2, true, &late);
        ZTEST_CHECK_EQ(zrt_clock_logic_ns() - logic_before, 6u * 2u * 4000000u + 4000000u);
        zrt_clock_wait_span(2, 1, 2, false, &late);
        ZTEST_CHECK_EQ(zrt_clock_logic_ns() - logic_before, 7u * 2u * 4000000u);
        zrt_clock_set_speed(ZRT_SPEED_NORMAL);

        /* High-FPS (240 FPS = 1/8 of a 2-field logic frame) with slow rendered frames:
         * when each frame takes ~3x its 1/8 share so a logic frame completes in 3 rendered
         * frames instead of 8, logic_ns must still credit every completed logic frame in full
         * (never drifting behind actual game logic). */
        const uint64_t slow_logic_start = zrt_clock_logic_ns();
        zrt_clock_wait_frame(2, &late); /* prime clock at 1x (8 ms per 2-field logic frame) */
        const uint64_t after_prime = zrt_clock_logic_ns();
        ZTEST_CHECK_EQ(after_prime - slow_logic_start, 8000000u);
        const int logic_frames = 10;
        for (int lf = 0; lf < logic_frames; lf++) {
            for (int sf = 0; sf < 3; sf++) {
                /* Each rendered frame takes ~2.7 ms (> 1.0 ms 1/8 budget), like 11-15 ms frames at 240 FPS. */
                zp_sleep_until_ns(zp_time_ns() + 2700000ull);
                const uint32_t actual = zrt_clock_wait_span(2, 1, 8, sf == 0, &late);
                ZTEST_CHECK(actual > 125000u);
            }
        }
        /* Flush the final open fractional frame by starting one whole frame. */
        zrt_clock_wait_frame(2, &late);
        const uint64_t slow_logic_delta = zrt_clock_logic_ns() - after_prime;
        /* Expected: logic_frames fractional frames + 1 final whole frame = (logic_frames + 1) * 8 ms. */
        ZTEST_CHECK_EQ(slow_logic_delta, static_cast<uint64_t>(logic_frames + 1) * 8000000u);
    }

    /* Toggling speed in timer mode preserves frame progress instead of skipping a frame wait on
     * every transition (which would inject ~33 ms of A/V desync per toggle). */
    {
        zrt_clock_set_mode(ZRT_CLOCK_TIMER);
        zrt_clock_set_speed(ZRT_SPEED_NORMAL);
        zrt_clock_wait_frame(2, &late);
        const uint64_t toggle_start = zp_time_ns();
        for (int i = 0; i < 6; i++) {
            zrt_clock_set_speed(300);
            zrt_clock_wait_frame(2, &late);
            zrt_clock_wait_frame(2, &late);
            zrt_clock_set_speed(ZRT_SPEED_NORMAL);
            zrt_clock_wait_frame(2, &late);
            zrt_clock_wait_frame(2, &late);
        }
        const double toggle_ms = static_cast<double>(zp_time_ns() - toggle_start) / 1e6;
        /* Expected: 6 * (2 * 2.67 + 2 * 8.0) = 128.0 ms. Skipping a frame per toggle would be ~64 ms. */
        std::printf("speed toggles: %.1f ms (expected ~128.0 ms)\n", toggle_ms);
        ZTEST_CHECK(toggle_ms >= 112.0 && toggle_ms <= 148.0);
    }

    /* Fast-forward catches up minor GPU draw overruns on subsequent fast (skipped-draw) frames so
     * heavy presented frames do not throttle fast-forward down to the single-frame draw rate. */
    {
        zrt_clock_set_mode(ZRT_CLOCK_TIMER);
        zrt_clock_set_speed(400); /* 2-field frame = 2.0 ms */
        zrt_clock_wait_frame(2, &late);
        const uint64_t ff_start = zp_time_ns();
        for (int cycle = 0; cycle < 4; cycle++) {
            /* Simulate one slow presented GPU frame (6 ms > 2 ms budget) followed by 5 fast frames. */
            zp_sleep_until_ns(zp_time_ns() + 6000000ull);
            zrt_clock_wait_frame(2, &late);
            ZTEST_CHECK_EQ(late, 0);
            for (int f = 0; f < 5; f++)
                zrt_clock_wait_frame(2, &late);
        }
        const double ff_ms = static_cast<double>(zp_time_ns() - ff_start) / 1e6;
        /* 24 frames at 2.0 ms each = 48.0 ms (without catch-up each cycle would take 16 ms = 64 ms). */
        std::printf("ff catchup: 24 frames with 4x 6ms stalls in %.1f ms (expected ~48.0 ms)\n", ff_ms);
        ZTEST_CHECK(ff_ms >= 44.0 && ff_ms <= 57.0);
        zrt_clock_set_speed(ZRT_SPEED_NORMAL);
    }

    /* Toggling speed in ZRT_CLOCK_AUDIO mode keeps frame_start intact (no skipped FMV frame). */
    {
        uint64_t fake_audio_ns = 0;
        const uint64_t field_ns = zrt_clock_field_period_ns();
        auto manual_audio = [](void *user) -> uint64_t { return *static_cast<uint64_t *>(user); };
        zrt_clock_set_audio_source(manual_audio, &fake_audio_ns);
        zrt_clock_set_mode(ZRT_CLOCK_AUDIO);
        zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK_EQ(late, 0);
        zrt_clock_set_speed(300);
        /* Advance 3 fields past frame 0's start (1 field past the 2-field deadline): because
         * frame_start stayed anchored at 0 instead of resetting started=false, late must be 1. */
        fake_audio_ns = field_ns * 3;
        zrt_clock_wait_frame(2, &late);
        ZTEST_CHECK_EQ(late, 1);
        zrt_clock_set_speed(ZRT_SPEED_NORMAL);
        zrt_clock_set_mode(ZRT_CLOCK_TIMER);
        zrt_clock_set_audio_source(nullptr, nullptr);
    }

    /* The step mode keeps its pace: the time of its frames does not follow the speed. */
    zrt_clock_set_mode(ZRT_CLOCK_STEP);
    zrt_clock_set_speed(400);
    const uint64_t step_before = zrt_clock_step_ns();
    zrt_clock_wait_frame(2, &late);
    ZTEST_CHECK_EQ(zrt_clock_step_ns() - step_before, 8000000u);
    zrt_clock_set_speed(ZRT_SPEED_NORMAL);
    zp_shutdown();
    ZTEST_END();
}
