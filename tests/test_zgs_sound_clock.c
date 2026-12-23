/* The frame clock that follows the sound of a movie (engine/zgs_sound_clock.h): a pause of the
 * program, during which the sound is paused too, must not move the clock. The test mixes the
 * voice bank itself, as the sound device would, and measures how long a logic frame lasts after
 * the pause. */
#include "ztest.h"

#include "engine/zgs_sound_clock.h"
#include "zohar/za.h"
#include "zohar/za_dev.h"
#include "zohar/zp.h"
#include "zohar/zrt.h"

#include <stdint.h>

static ZaBank *bank;

static ZaBank *test_bank(void) {
    return bank;
}

/* Mixes one block of the size a sound device asks for. */
static void mix_block(void) {
    static int16_t out[512 * 2];
    za_bank_render(bank, out, 512);
}

int main(void) {
    const uint64_t field_ns = 16666667ull;
    const uint64_t pause_ns = 300000000ull;
    int owner = 0;

    bank = za_bank_create(ZA_SOUND_MEMORY_SIZE, 48);
    ZTEST_CHECK(bank != 0);
    if (bank == 0)
        ZTEST_END();
    zrt_clock_set_field_period_ns(field_ns);
    zgs_sound_clock_follow(&owner, 1, test_bank);
    ZTEST_CHECK(zgs_sound_clock_following());

    /* The movie plays a few frames, the device mixing a block now and then. */
    mix_block();
    zrt_clock_wait_frame(1, 0);
    mix_block();
    zrt_clock_wait_frame(1, 0);

    /* The program pauses: the sound outputs mix nothing and no frame is waited for. Then the
     * frame clock forgets the pause, as the session does. */
    zp_sleep_until_ns(zp_time_ns() + pause_ns);
    zrt_clock_restart();
    zrt_clock_wait_frame(1, 0);

    /* The sound plays again. The next frame lasts about a field, not the length of the pause:
     * the clock waits only for the sound that the frame takes. */
    {
        uint64_t start, waited;
        mix_block();
        start = zp_time_ns();
        zrt_clock_wait_frame(1, 0);
        waited = zp_time_ns() - start;
        fprintf(stderr, "frame after the pause: %llu ms\n", (unsigned long long)(waited / 1000000));
        ZTEST_CHECK(waited < pause_ns / 2);
    }

    /* Scaled playback: interpolation advances proportionally to za_dev_effective_rate(). */
    {
        uint64_t start, waited_2x, waited_4x;

        zgs_sound_clock_follow(&owner, 0, test_bank);
        zgs_sound_clock_follow(&owner, 1, test_bank);
        za_dev_set_speed_scale(2.0);
        zrt_clock_set_speed(200);
        zrt_clock_wait_frame(2, 0);
        start = zp_time_ns();
        zrt_clock_wait_frame(2, 0);
        waited_2x = zp_time_ns() - start;

        zgs_sound_clock_follow(&owner, 0, test_bank);
        zgs_sound_clock_follow(&owner, 1, test_bank);
        za_dev_set_speed_scale(4.0);
        zrt_clock_set_speed(400);
        zrt_clock_wait_frame(2, 0);
        start = zp_time_ns();
        zrt_clock_wait_frame(2, 0);
        waited_4x = zp_time_ns() - start;

        za_dev_set_speed_scale(1.0);
        zrt_clock_set_speed(ZRT_SPEED_NORMAL);
        fprintf(stderr, "scaled 2-field frames: 2x=%llu ms, 4x=%llu ms\n",
                (unsigned long long)(waited_2x / 1000000), (unsigned long long)(waited_4x / 1000000));
        ZTEST_CHECK(waited_2x >= 10000000ull && waited_2x < 26000000ull);
        ZTEST_CHECK(waited_4x >= 4000000ull && waited_4x < 16000000ull);
        ZTEST_CHECK(waited_4x < waited_2x);
    }

    zgs_sound_clock_follow(&owner, 0, test_bank);
    ZTEST_CHECK(!zgs_sound_clock_following());
    za_bank_destroy(bank);
    ZTEST_END();
}
