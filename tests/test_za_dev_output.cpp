/* The choice of the output device and of the buffer, on the platform library's dummy output: the
 * list of devices, a chosen name that does not exist (the default plays and a notice is made, then
 * a notice when a device of that name is there), a change of the buffer size and of the choice while
 * sound plays, and that the sound clock goes on across the changes. */
#include "zohar/za_dev.h"
#include "zohar/zp.h"
#include "ztest.h"

#include <cstring>

namespace {

void wait_ms(uint64_t ms) {
    zp_sleep_until_ns(zp_time_ns() + ms * 1000000ull);
}

} // namespace

int main() {
    zp_init("zohar-test");
    ZaDevOutput list[32];
    const int listed = za_dev_list_outputs(list, 32);
    printf("%d output devices", listed);
    for (int i = 0; i < listed; i++)
        printf(", '%s'", list[i].name);
    printf("\n");
    if (za_dev_list_outputs(nullptr, 4) != 0)
        ZTEST_CHECK(false);
    if (ztest_failures) {
        zp_shutdown();
        ZTEST_END();
    }

    /* A name no device has: the default plays, and one notice says so. */
    za_dev_set_output("There is no such device");
    ZaBank *bank = za_bank_create(2u << 20, 48);
    ZaDevice *device = za_dev_open(bank);
    if (!device) {
        printf("no audio output on this machine, skipped\n");
        za_bank_destroy(bank);
        zp_shutdown();
        return 77;
    }
    ZaDevEvent event;
    ZTEST_CHECK(za_dev_poll_event(&event));
    ZTEST_CHECK_EQ(event.type, ZA_DEV_EVENT_FELL_BACK);
    ZTEST_CHECK_EQ(std::strcmp(event.name, "There is no such device"), 0);
    ZTEST_CHECK(!za_dev_poll_event(&event));
    wait_ms(150);
    ZTEST_CHECK(za_bank_frames_rendered(bank) > 0);
    /* Looking again changes nothing and makes no second notice. */
    za_dev_service(true);
    za_dev_service(true);
    ZTEST_CHECK(!za_dev_poll_event(&event));

    /* The buffer size changes while it plays: the output is opened again and the clock goes on. */
    const uint64_t played_before = za_dev_played_ns(device);
    za_dev_set_latency(ZA_DEV_LATENCY_LOW);
    wait_ms(150);
    const uint64_t rendered_low = za_bank_frames_rendered(bank);
    ZTEST_CHECK(za_dev_played_ns(device) >= played_before);
    za_dev_set_latency(ZA_DEV_LATENCY_HIGH);
    wait_ms(150);
    ZTEST_CHECK(za_bank_frames_rendered(bank) > rendered_low);
    za_dev_set_latency(ZA_DEV_LATENCY_NORMAL);
    wait_ms(100);
    ZTEST_CHECK(za_dev_played_ns(device) >= played_before);

    /* A device the system lists is chosen by its name; the notice of the missing name does not return
     * (the new choice has not failed), and the active output is that device. */
    if (listed > 0) {
        za_dev_set_output(list[0].name);
        wait_ms(150);
        char active[ZA_DEV_NAME_MAX];
        za_dev_active_output(active, sizeof(active));
        printf("active output: '%s'\n", active);
        ZTEST_CHECK_EQ(std::strcmp(active, list[0].name), 0);
        ZTEST_CHECK(!za_dev_poll_event(&event));
        const uint64_t played = za_dev_played_ns(device);
        wait_ms(100);
        ZTEST_CHECK(za_dev_played_ns(device) > played);
    }
    /* Back to the default. */
    za_dev_set_output("");
    wait_ms(100);
    ZTEST_CHECK(!za_dev_poll_event(&event));

    /* Pausing and the rate survive a change of output. */
    za_dev_pause(device, true);
    za_dev_set_latency(ZA_DEV_LATENCY_LOW);
    const uint64_t frozen = za_dev_played_ns(device);
    wait_ms(200);
    ZTEST_CHECK_EQ(za_dev_played_ns(device), frozen);
    za_dev_pause(device, false);
    wait_ms(150);
    ZTEST_CHECK(za_dev_played_ns(device) > frozen);

    /* za_dev_rendered_ns stays monotonic and closely tracks real playback without overshooting
     * across rapid speed-scale drops (4x -> 1x -> 2x -> 1x). */
    {
        za_dev_set_speed_scale(1.0);
        wait_ms(40);
        uint64_t prev = za_dev_rendered_ns();
        ZTEST_CHECK(prev > 0);
        const double scales[] = {4.0, 1.0, 2.0, 1.0};
        for (double s : scales) {
            za_dev_set_speed_scale(s);
            for (int step = 0; step < 8; step++) {
                wait_ms(5);
                const uint64_t cur = za_dev_rendered_ns();
                ZTEST_CHECK(cur >= prev);
                prev = cur;
            }
        }
        /* After dropping back to 1.0x, rendered_ns must keep advancing (not stall behind an overshoot). */
        const uint64_t before_1x = za_dev_rendered_ns();
        wait_ms(120);
        const uint64_t after_1x = za_dev_rendered_ns();
        const double advance_ms = static_cast<double>(after_1x - before_1x) / 1e6;
        printf("rendered_ns after 4x->1x drop: advanced %.1f ms in 120 ms wall\n", advance_ms);
        ZTEST_CHECK(advance_ms >= 60.0 && advance_ms <= 200.0);
        za_dev_set_speed_scale(1.0);
    }

    za_dev_close(device);
    za_bank_destroy(bank);
    zp_shutdown();
    ZTEST_END();
}
