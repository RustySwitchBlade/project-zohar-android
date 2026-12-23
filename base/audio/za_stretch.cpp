#include "za_stretch.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kBypassEps = 1e-4;
constexpr int kCompactThreshold = 8192;

inline int16_t clamp_s16(float v) {
    if (v >= 32767.0f)
        return 32767;
    if (v <= -32768.0f)
        return -32768;
    return static_cast<int16_t>(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

} // namespace

ZaStretch::ZaStretch() {
    in_buf_.reserve(16384 * 2);
    out_buf_.reserve(4096 * 2);
    for (int i = 0; i < kOverlap; i++) {
        const double phase = kPi * (static_cast<double>(i) + 0.5) / static_cast<double>(kOverlap);
        fade_in_[i] = static_cast<float>(0.5 - 0.5 * std::cos(phase));
    }
}

void ZaStretch::reset() {
    active_ = false;
    has_tail_ = false;
    last_end_ = 0;
    nominal_pos_ = 0.0;
    in_origin_ = 0;
    src_cursor_ = 0;
    in_buf_.clear();
    in_head_ = 0;
    out_buf_.clear();
    out_head_ = 0;
    out_span_head_ = 0;
    out_span_count_ = 0;
}

void ZaStretch::pull_source(int min_frames, SourceFn source, void *user) {
    const int have = input_frames();
    if (have >= min_frames)
        return;
    const int need = min_frames - have;
    if (in_head_ > 0 && (in_head_ >= kCompactThreshold || in_buf_.size() + static_cast<size_t>(need) * 2 > in_buf_.capacity())) {
        if (have > 0)
            std::memmove(in_buf_.data(), in_buf_.data() + static_cast<size_t>(in_head_) * 2,
                         static_cast<size_t>(have) * 4);
        in_buf_.resize(static_cast<size_t>(have) * 2);
        in_head_ = 0;
    }
    const size_t old_size = in_buf_.size();
    in_buf_.resize(old_size + static_cast<size_t>(need) * 2);
    source(user, in_buf_.data() + old_size, need);
}

void ZaStretch::drop_input(int frames) {
    if (frames <= 0)
        return;
    const int have = input_frames();
    const int actual = std::min(frames, have);
    if (actual == have) {
        in_buf_.clear();
        in_head_ = 0;
    } else {
        in_head_ += actual;
        if (in_head_ >= kCompactThreshold) {
            const int remain = input_frames();
            std::memmove(in_buf_.data(), in_buf_.data() + static_cast<size_t>(in_head_) * 2,
                         static_cast<size_t>(remain) * 4);
            in_buf_.resize(static_cast<size_t>(remain) * 2);
            in_head_ = 0;
        }
    }
    in_origin_ += actual;
    last_end_ -= actual;
    nominal_pos_ -= static_cast<double>(actual);
}

int64_t ZaStretch::consume_out_spans(int frames) {
    int64_t src_consumed = 0;
    int left = frames;
    while (left > 0 && out_span_count_ > 0) {
        OutSpan &front = out_spans_[out_span_head_];
        if (left >= front.out_frames) {
            src_consumed += front.src_frames;
            left -= front.out_frames;
            out_span_head_ = (out_span_head_ + 1) & (kMaxOutSpans - 1);
            out_span_count_--;
        } else {
            const int new_out = front.out_frames - left;
            const int64_t new_src =
                front.orig_out_frames > 0 ? (front.orig_src_frames * new_out) / front.orig_out_frames : 0;
            const int64_t consumed = front.src_frames > new_src ? front.src_frames - new_src : 0;
            front.out_frames = new_out;
            front.src_frames = new_src;
            src_consumed += consumed;
            left = 0;
        }
    }
    return src_consumed;
}

int ZaStretch::find_best_offset(int lo, int hi, int nominal) const {
    if (lo >= hi)
        return lo;

    int64_t ref_energy_full_i = 0;
    int64_t ref_energy_coarse_i = 0;
    for (int i = 0; i < kOverlap; i++) {
        const int32_t l = tail_[i * 2];
        const int32_t r = tail_[i * 2 + 1];
        const int64_t sq = static_cast<int64_t>(l * l) + static_cast<int64_t>(r * r);
        ref_energy_full_i += sq;
        if ((i & 3) == 0)
            ref_energy_coarse_i += sq;
    }

    const int clamped_nom = std::clamp(nominal, lo, hi);
    if (ref_energy_full_i == 0)
        return clamped_nom;

    const float ref_energy_coarse = static_cast<float>(ref_energy_coarse_i);
    const float ref_energy_full = static_cast<float>(ref_energy_full_i);

    /* Stage 1: coarse normalized stereo correlation (stride 4 in both lag and sample). */
    int best_coarse = clamped_nom;
    float best_score = -2.0f;
    const float inv_seek = 1.0f / static_cast<float>(std::max(kSeekHalf, 1));
    for (int c = lo; c <= hi; c += 4) {
        const int16_t *p = in_ptr(c);
        int64_t dot_i = 0;
        int64_t energy_i = 0;
        for (int i = 0; i < kOverlap; i += 4) {
            const int32_t rl = tail_[i * 2];
            const int32_t rr = tail_[i * 2 + 1];
            const int32_t sl = p[i * 2];
            const int32_t sr = p[i * 2 + 1];
            dot_i += static_cast<int64_t>(rl * sl) + static_cast<int64_t>(rr * sr);
            energy_i += static_cast<int64_t>(sl * sl) + static_cast<int64_t>(sr * sr);
        }
        const float penalty = 1e-5f * static_cast<float>(std::abs(c - clamped_nom)) * inv_seek;
        const float score = (2.0f * static_cast<float>(dot_i)) / (ref_energy_coarse + static_cast<float>(energy_i) + 1.0f) -
                            penalty;
        if (score > best_score) {
            best_score = score;
            best_coarse = c;
        }
    }

    /* Stage 2: exact single-sample refinement around the coarse peak (contiguous stereo pairs). */
    const int fine_lo = std::max(lo, best_coarse - 4);
    const int fine_hi = std::min(hi, best_coarse + 4);
    int best = best_coarse;
    best_score = -2.0f;
    const int16_t *ref = tail_;
    for (int c = fine_lo; c <= fine_hi; c++) {
        const int16_t *p = in_ptr(c);
        int64_t dot_i = 0;
        int64_t energy_i = 0;
        for (int k = 0; k < kOverlap * 2; k++) {
            const int32_t r = ref[k];
            const int32_t s = p[k];
            dot_i += static_cast<int64_t>(r * s);
            energy_i += static_cast<int64_t>(s * s);
        }
        const float penalty = 1e-5f * static_cast<float>(std::abs(c - clamped_nom)) * inv_seek;
        const float score = (2.0f * static_cast<float>(dot_i)) / (ref_energy_full + static_cast<float>(energy_i) + 1.0f) -
                            penalty;
        if (score > best_score) {
            best_score = score;
            best = c;
        }
    }
    return best;
}

void ZaStretch::emit_grain(double speed_scale, SourceFn source, void *user, bool drop_prefix) {
    if (out_head_ > 0 && out_head_ >= kCompactThreshold) {
        const int remain = output_frames();
        if (remain > 0)
            std::memmove(out_buf_.data(), out_buf_.data() + static_cast<size_t>(out_head_) * 2,
                         static_cast<size_t>(remain) * 4);
        out_buf_.resize(static_cast<size_t>(remain) * 2);
        out_head_ = 0;
    }

    if (!has_tail_) {
        pull_source(kWindow, source, user);
        const size_t at = out_buf_.size();
        out_buf_.resize(at + static_cast<size_t>(kOutputStep) * 2);
        std::memcpy(out_buf_.data() + at, in_ptr(0), static_cast<size_t>(kOutputStep) * 4);
        std::memcpy(tail_, in_ptr(kOutputStep), static_cast<size_t>(kOverlap) * 4);
        last_end_ = kOutputStep;
        nominal_pos_ = static_cast<double>(kOutputStep) * speed_scale;
        has_tail_ = true;
    } else {
        const int nom = static_cast<int>(std::floor(nominal_pos_ + 0.5));
        const int lo = std::max(0, nom - kSeekHalf);
        const int hi = std::max(lo, nom + kSeekHalf);
        pull_source(hi + kWindow, source, user);

        const int best = find_best_offset(lo, hi, nom);
        const size_t at = out_buf_.size();
        out_buf_.resize(at + static_cast<size_t>(kOutputStep) * 2);
        int16_t *dst = out_buf_.data() + at;
        const int16_t *src = in_ptr(best);

        for (int i = 0; i < kOverlap; i++) {
            const float w_in = fade_in_[i];
            const float w_out = 1.0f - w_in;
            dst[i * 2] = clamp_s16(static_cast<float>(tail_[i * 2]) * w_out + static_cast<float>(src[i * 2]) * w_in);
            dst[i * 2 + 1] =
                clamp_s16(static_cast<float>(tail_[i * 2 + 1]) * w_out + static_cast<float>(src[i * 2 + 1]) * w_in);
        }
        std::memcpy(dst + static_cast<size_t>(kOverlap) * 2, src + static_cast<size_t>(kOverlap) * 2,
                    static_cast<size_t>(kOutputStep - kOverlap) * 4);
        std::memcpy(tail_, in_ptr(best + kOutputStep), static_cast<size_t>(kOverlap) * 4);
        last_end_ = best + kOutputStep;
        nominal_pos_ += static_cast<double>(kOutputStep) * speed_scale;
    }

    /* Credit each stretching grain with the source advance committed by nominal_pos_ (so grain 0
     * reflects speed_scale immediately rather than deferring the jump into the splice grain on
     * exit to 1.0x). For the exit splice grain (drop_prefix == false), advance to last_end_ so
     * src_cursor_ aligns exactly with the subsequent drop_input(last_end_). */
    const int64_t grain_target =
        in_origin_ + (drop_prefix ? static_cast<int64_t>(std::llround(nominal_pos_)) : static_cast<int64_t>(last_end_));
    int64_t src_adv = 0;
    if (grain_target > src_cursor_) {
        src_adv = grain_target - src_cursor_;
        src_cursor_ = grain_target;
    }
    if (out_span_count_ < kMaxOutSpans) {
        out_spans_[(out_span_head_ + out_span_count_) & (kMaxOutSpans - 1)] = {kOutputStep, kOutputStep, src_adv, src_adv};
        out_span_count_++;
    } else {
        OutSpan &back = out_spans_[(out_span_head_ + out_span_count_ - 1) & (kMaxOutSpans - 1)];
        back.out_frames += kOutputStep;
        back.orig_out_frames += kOutputStep;
        back.src_frames += src_adv;
        back.orig_src_frames += src_adv;
    }

    if (drop_prefix) {
        const int drop = std::max(0, static_cast<int>(std::floor(nominal_pos_)) - kSeekHalf);
        if (drop > 0)
            drop_input(drop);
    }
}

uint64_t ZaStretch::render(int16_t *out, int out_frames, double speed_scale, SourceFn source, void *user) {
    if (out_frames <= 0)
        return 0;
    speed_scale = std::clamp(speed_scale, 0.25, 4.0);
    const bool bypass = std::fabs(speed_scale - 1.0) < kBypassEps;

    if (bypass && !active_) {
        source(user, out, out_frames);
        return static_cast<uint64_t>(out_frames);
    }

    if (bypass) {
        /* Returning to 1.0x: splice smoothly once if the prior grain's tail was already dropped,
         * then drain buffered output and remaining source lookahead before re-entering bypass. */
        if (has_tail_) {
            if (last_end_ < 0 || last_end_ > input_frames())
                emit_grain(1.0, source, user, false);
            if (last_end_ > 0)
                drop_input(last_end_);
            has_tail_ = false;
            nominal_pos_ = 0.0;
        }
        uint64_t src_total = 0;
        int written = 0;
        const int from_out = std::min(out_frames - written, output_frames());
        if (from_out > 0) {
            std::memcpy(out, out_buf_.data() + static_cast<size_t>(out_head_) * 2, static_cast<size_t>(from_out) * 4);
            out_head_ += from_out;
            written += from_out;
            src_total += static_cast<uint64_t>(consume_out_spans(from_out));
            if (output_frames() == 0) {
                out_buf_.clear();
                out_head_ = 0;
            }
        }
        const int from_in = std::min(out_frames - written, input_frames());
        if (from_in > 0) {
            std::memcpy(out + static_cast<size_t>(written) * 2, in_ptr(0), static_cast<size_t>(from_in) * 4);
            drop_input(from_in);
            written += from_in;
            if (in_origin_ > src_cursor_) {
                src_total += static_cast<uint64_t>(in_origin_ - src_cursor_);
                src_cursor_ = in_origin_;
            }
        }
        if (written < out_frames) {
            const int direct = out_frames - written;
            source(user, out + static_cast<size_t>(written) * 2, direct);
            in_origin_ += direct;
            if (in_origin_ > src_cursor_) {
                src_total += static_cast<uint64_t>(in_origin_ - src_cursor_);
                src_cursor_ = in_origin_;
            }
        }
        if (output_frames() == 0 && input_frames() == 0)
            reset();
        return src_total;
    }

    active_ = true;
    while (output_frames() < out_frames)
        emit_grain(speed_scale, source, user);

    std::memcpy(out, out_buf_.data() + static_cast<size_t>(out_head_) * 2, static_cast<size_t>(out_frames) * 4);
    out_head_ += out_frames;
    const uint64_t src_total = static_cast<uint64_t>(consume_out_spans(out_frames));
    if (output_frames() == 0) {
        out_buf_.clear();
        out_head_ = 0;
    }
    return src_total;
}
