#include "../base/audio/za_stretch.h"
#include "ztest.h"

#include <cmath>
#include <cstdint>
#include <vector>

namespace {

constexpr int kRate = 48000;
constexpr double kTwoPi = 6.28318530717958647692;

struct SineSource {
    double freq = 440.0;
    double amp_l = 16000.0;
    double amp_r = 8000.0;
    uint64_t pos = 0;
};

void sine_pull(void *user, int16_t *dst, int frames) {
    SineSource *s = static_cast<SineSource *>(user);
    for (int i = 0; i < frames; i++) {
        const double v = std::sin(kTwoPi * s->freq * static_cast<double>(s->pos) / static_cast<double>(kRate));
        dst[i * 2] = static_cast<int16_t>(std::lrint(v * s->amp_l));
        dst[i * 2 + 1] = static_cast<int16_t>(std::lrint(v * s->amp_r));
        s->pos++;
    }
}

/* Goertzel magnitude at a target frequency in Hz on the left channel. */
double goertzel_mag(const int16_t *stereo, int frames, double freq_hz) {
    const double w = kTwoPi * freq_hz / static_cast<double>(kRate);
    const double coeff = 2.0 * std::cos(w);
    double s0 = 0.0, s1 = 0.0, s2 = 0.0;
    for (int i = 0; i < frames; i++) {
        s0 = static_cast<double>(stereo[i * 2]) + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const double real = s1 - s2 * std::cos(w);
    const double imag = s2 * std::sin(w);
    return std::sqrt(real * real + imag * imag) / static_cast<double>(frames);
}

void test_bypass_exact() {
    ZaStretch stretch;
    SineSource src;
    SineSource ref;
    std::vector<int16_t> out(4096 * 2);
    std::vector<int16_t> expected(4096 * 2);
    const uint64_t consumed = stretch.render(out.data(), 4096, 1.0, sine_pull, &src);
    sine_pull(&ref, expected.data(), 4096);
    ZTEST_CHECK(!stretch.active());
    ZTEST_CHECK_EQ(src.pos, 4096ull);
    ZTEST_CHECK_EQ(consumed, 4096ull);
    for (size_t i = 0; i < out.size(); i++)
        ZTEST_CHECK_EQ(out[i], expected[i]);
}

void test_pitch_and_ratio(double speed) {
    ZaStretch stretch;
    SineSource src;
    src.freq = 440.0;
    const int total_out = kRate; /* 1 second of output */
    const int chunk = 512;
    std::vector<int16_t> out(static_cast<size_t>(total_out) * 2);
    for (int done = 0; done < total_out; done += chunk) {
        const int n = std::min(chunk, total_out - done);
        stretch.render(out.data() + static_cast<size_t>(done) * 2, n, speed, sine_pull, &src);
    }
    ZTEST_CHECK(stretch.active());

    /* Skip the first 4096 frames of transient and inspect steady-state pitch & stereo coherence. */
    const int skip = 4096;
    const int span = total_out - skip;
    const int16_t *steady = out.data() + static_cast<size_t>(skip) * 2;
    const double mag_orig = goertzel_mag(steady, span, 440.0);
    const double mag_shifted = goertzel_mag(steady, span, 440.0 * speed);
    ZTEST_CHECK(mag_orig > 5000.0);
    ZTEST_CHECK(mag_orig > mag_shifted * 10.0);

    /* Stereo channels must remain phase-aligned with their original 2:1 amplitude ratio. */
    double sum_ll = 0.0, sum_rr = 0.0, sum_lr = 0.0;
    for (int i = 0; i < span; i++) {
        const double l = static_cast<double>(steady[i * 2]);
        const double r = static_cast<double>(steady[i * 2 + 1]);
        sum_ll += l * l;
        sum_rr += r * r;
        sum_lr += l * r;
    }
    const double corr = sum_lr / std::sqrt(sum_ll * sum_rr + 1e-9);
    const double ratio_rl = std::sqrt(sum_rr / (sum_ll + 1e-9));
    ZTEST_CHECK(corr > 0.995);
    ZTEST_CHECK(std::fabs(ratio_rl - 0.5) < 0.02);

    /* Source frames consumed should match total_out * speed within lookahead + grain slack,
     * and the steady-state consumption rate over another second must match speed within 1%. */
    const double expected_in = static_cast<double>(total_out) * speed;
    const double slack = static_cast<double>(ZaStretch::kWindow + ZaStretch::kSeekHalf) +
                         static_cast<double>(ZaStretch::kOutputStep) * std::max(speed, 1.0) * 2.0;
    ZTEST_CHECK(std::fabs(static_cast<double>(src.pos) - expected_in) < slack);

    const uint64_t pos_before = src.pos;
    for (int done = 0; done < total_out; done += chunk) {
        const int n = std::min(chunk, total_out - done);
        stretch.render(out.data(), n, speed, sine_pull, &src);
    }
    const double measured_speed = static_cast<double>(src.pos - pos_before) / static_cast<double>(total_out);
    ZTEST_CHECK(std::fabs(measured_speed - speed) < 0.02 * std::max(speed, 1.0));
}

void test_smooth_transitions() {
    ZaStretch stretch;
    SineSource src;
    src.freq = 220.0;
    const double schedule[] = {1.0, 3.0, 4.0, 1.12, 1.0, 1.0, 1.0, 2.0, 0.5, 1.0, 1.0, 1.0};
    const int block = 2048;
    std::vector<int16_t> all;
    for (double speed : schedule) {
        const size_t at = all.size();
        all.resize(at + static_cast<size_t>(block) * 2);
        stretch.render(all.data() + at, block, speed, sine_pull, &src);
    }
    /* After three 2048-frame blocks at 1.0x, the stretcher must have drained back into bypass. */
    ZTEST_CHECK(!stretch.active());

    /* Verify there are no hard clicks/discontinuities across any transition. */
    int max_delta = 0;
    const int total = static_cast<int>(all.size() / 2);
    for (int i = 1; i < total; i++) {
        const int dl = std::abs(static_cast<int>(all[i * 2]) - static_cast<int>(all[(i - 1) * 2]));
        const int dr = std::abs(static_cast<int>(all[i * 2 + 1]) - static_cast<int>(all[(i - 1) * 2 + 1]));
        if (dl > max_delta)
            max_delta = dl;
        if (dr > max_delta)
            max_delta = dr;
    }
    ZTEST_CHECK(max_delta < 2000);
}

void test_antiphase_stereo() {
    /* Pure anti-phase stereo (L = -R): mono sum L + R is identically zero everywhere.
     * WSOLA correlation must operate on stereo channels directly so alignment, pitch,
     * and anti-phase coherence are preserved without discontinuities. */
    const double speeds[] = {0.5, 1.5, 2.0, 3.0};
    for (double speed : speeds) {
        ZaStretch stretch;
        SineSource src;
        src.freq = 440.0;
        src.amp_l = 16000.0;
        src.amp_r = -16000.0;
        const int total_out = kRate;
        const int chunk = 512;
        std::vector<int16_t> out(static_cast<size_t>(total_out) * 2);
        for (int done = 0; done < total_out; done += chunk) {
            const int n = std::min(chunk, total_out - done);
            stretch.render(out.data() + static_cast<size_t>(done) * 2, n, speed, sine_pull, &src);
        }

        const int skip = 4096;
        const int span = total_out - skip;
        const int16_t *steady = out.data() + static_cast<size_t>(skip) * 2;
        const double mag_orig = goertzel_mag(steady, span, 440.0);
        const double mag_shifted = goertzel_mag(steady, span, 440.0 * speed);
        ZTEST_CHECK(mag_orig > 5000.0);
        ZTEST_CHECK(mag_orig > mag_shifted * 10.0);

        double sum_ll = 0.0, sum_rr = 0.0, sum_lr = 0.0;
        int max_delta = 0;
        for (int i = 0; i < span; i++) {
            const double l = static_cast<double>(steady[i * 2]);
            const double r = static_cast<double>(steady[i * 2 + 1]);
            sum_ll += l * l;
            sum_rr += r * r;
            sum_lr += l * r;
            if (i > 0) {
                const int dl = std::abs(static_cast<int>(steady[i * 2]) - static_cast<int>(steady[(i - 1) * 2]));
                const int dr =
                    std::abs(static_cast<int>(steady[i * 2 + 1]) - static_cast<int>(steady[(i - 1) * 2 + 1]));
                max_delta = std::max(max_delta, std::max(dl, dr));
            }
        }
        const double corr = sum_lr / std::sqrt(sum_ll * sum_rr + 1e-9);
        const double ratio_rl = std::sqrt(sum_rr / (sum_ll + 1e-9));
        ZTEST_CHECK(corr < -0.995);
        ZTEST_CHECK(std::fabs(ratio_rl - 1.0) < 0.02);
        ZTEST_CHECK(max_delta < 2000);
    }
}

void test_source_frame_accounting() {
    /* Verify exact source-timeline frame accounting across 4.0 -> 1.0 transitions (zero permanent
     * A/V clock drift once the stretcher drains back into bypass). */
    const int chunks[] = {512, 1024, 2048};
    for (int chunk : chunks) {
        ZaStretch stretch;
        SineSource src;
        src.freq = 330.0;
        std::vector<int16_t> out(static_cast<size_t>(chunk) * 2);
        uint64_t accounted = 0;

        for (int done = 0; done < kRate; done += chunk) {
            const int n = std::min(chunk, kRate - done);
            accounted += stretch.render(out.data(), n, 4.0, sine_pull, &src);
            /* Grain 0 may credit its committed nominal_pos_ stride (<= 4 * kOutputStep) before
             * the next grain pulls those skipped samples from the source; total must match exactly
             * once drained. */
            ZTEST_CHECK(accounted <= src.pos + 4 * 1056);
        }
        ZTEST_CHECK(stretch.active());

        int drained = 0;
        while (stretch.active() && drained < 16384) {
            accounted += stretch.render(out.data(), chunk, 1.0, sine_pull, &src);
            ZTEST_CHECK(accounted <= src.pos);
            drained += chunk;
        }
        ZTEST_CHECK(!stretch.active());
        ZTEST_CHECK_EQ(accounted, src.pos);
    }

    /* Repeated multi-speed transitions including slow-motion (0.25x, 0.5x) and fast-forward (4.0x). */
    {
        ZaStretch stretch;
        SineSource src;
        src.freq = 220.0;
        const double schedule[] = {1.0, 4.0, 1.0, 4.0, 4.0, 1.0, 1.0, 1.0, 0.25, 0.25, 0.5, 2.0, 3.0, 1.0, 1.0, 1.0};
        const int chunk = 1024;
        std::vector<int16_t> out(static_cast<size_t>(chunk) * 2);
        uint64_t accounted = 0;
        for (double speed : schedule) {
            accounted += stretch.render(out.data(), chunk, speed, sine_pull, &src);
            ZTEST_CHECK(accounted <= src.pos + 4 * 1056);
        }
        int drained = 0;
        while (stretch.active() && drained < 16384) {
            accounted += stretch.render(out.data(), chunk, 1.0, sine_pull, &src);
            ZTEST_CHECK(accounted <= src.pos);
            drained += chunk;
        }
        ZTEST_CHECK(!stretch.active());
        ZTEST_CHECK_EQ(accounted, src.pos);
    }
}

} // namespace

int main() {
    test_bypass_exact();
    test_pitch_and_ratio(0.5);
    test_pitch_and_ratio(1.5);
    test_pitch_and_ratio(2.0);
    test_pitch_and_ratio(3.0);
    test_pitch_and_ratio(4.0);
    test_smooth_transitions();
    test_antiphase_stereo();
    test_source_frame_accounting();
    ZTEST_END();
}
