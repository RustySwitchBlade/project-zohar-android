/* Shared YUV-to-RGBA conversion and classic FMV post-processing (zv_convert.h):
 *   - Original bit-exact nearest chroma path when all filters are off.
 *   - Optional block-boundary deblocking in YUV space (8x8 light, 8x8+16x16 + flat-gradient
 *     debanding strong), using Q4 fixed-point integers, strictly mean-preserving and respecting
 *     pure black thresholds.
 *   - Optional luma-guided bilateral chroma smoothing respecting MPEG-2 left-cosited and MPEG-1
 *     centered chroma siting, preserving sharp luminance outlines without color bleed.
 *   - Fused L2-cache-resident row-strip pipeline with dynamic work-stealing across CPU cores for
 *     HD/4K frames (single dispatch per frame, minimal DRAM traffic). */
#include "zv_convert.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define ZV_HAVE_SSE2 1
#include <emmintrin.h>
#else
#define ZV_HAVE_SSE2 0
#endif

namespace zv {

struct StripBuffers {
    std::vector<int16_t> y;
    std::vector<int16_t> y_deb;
    std::vector<int16_t> u;
    std::vector<int16_t> v;
    std::vector<uint8_t> yc;
};

struct ConvertPool {
    std::mutex mutex;
    std::condition_variable cv_work;
    std::condition_variable cv_done;
    std::vector<std::thread> workers;
    std::vector<StripBuffers> thread_strips; /* indexed by tid: 0..workers.size() */
    uint64_t generation = 0;
    bool stop = false;
    int active_workers = 0;
    int active_strips = 0;
    void (*cur_fn)(void *, int, int) = nullptr;
    void *cur_ctx = nullptr;
    std::atomic<int> next_strip{0};
    std::atomic<int> remaining{0};

    explicit ConvertPool(int worker_count) : thread_strips(static_cast<size_t>(worker_count) + 1) {
        workers.reserve(static_cast<size_t>(worker_count));
        for (int i = 0; i < worker_count; i++)
            workers.emplace_back([this, i] { worker_loop(i); });
    }

    ~ConvertPool() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
        }
        cv_work.notify_all();
        for (std::thread &t : workers) {
            if (t.joinable())
                t.join();
        }
    }

    int total_threads() const {
        return static_cast<int>(workers.size()) + 1;
    }

    /* Runs fn(tid, strip_idx) for strip_idx in [0, num_strips) using dynamic work-stealing across
     * up to max_threads (caller thread = tid 0, pool workers = tid 1..active_workers). */
    template <typename Fn>
    void run_strips(int num_strips, int max_threads, Fn &&fn) {
        const int threads = std::min({total_threads(), max_threads, num_strips});
        if (threads <= 1) {
            for (int s = 0; s < num_strips; s++)
                fn(0, s);
            return;
        }
        const int use_workers = threads - 1;
        auto trampoline = [](void *ctx, int tid, int strip_idx) { (*static_cast<Fn *>(ctx))(tid, strip_idx); };
        {
            std::lock_guard<std::mutex> lock(mutex);
            cur_fn = trampoline;
            cur_ctx = &fn;
            active_workers = use_workers;
            active_strips = num_strips;
            next_strip.store(0, std::memory_order_relaxed);
            remaining.store(use_workers, std::memory_order_relaxed);
            generation++;
        }
        cv_work.notify_all();

        /* Calling thread participates as tid 0. */
        for (;;) {
            const int s = next_strip.fetch_add(1, std::memory_order_relaxed);
            if (s >= num_strips)
                break;
            fn(0, s);
        }

        if (remaining.load(std::memory_order_acquire) != 0) {
            std::unique_lock<std::mutex> lock(mutex);
            cv_done.wait(lock, [this] { return remaining.load(std::memory_order_acquire) == 0; });
        }
    }

  private:
    void worker_loop(int idx) {
        zp_thread_set_name("video-conv");
        const int tid = idx + 1;
        uint64_t seen = 0;
        for (;;) {
            std::unique_lock<std::mutex> lock(mutex);
            cv_work.wait(lock, [this, seen] { return stop || generation != seen; });
            if (stop)
                return;
            seen = generation;
            const int use_workers = active_workers;
            const int num_strips = active_strips;
            void (*const fn)(void *, int, int) = cur_fn;
            void *const ctx = cur_ctx;
            lock.unlock();

            if (idx < use_workers) {
                for (;;) {
                    const int s = next_strip.fetch_add(1, std::memory_order_relaxed);
                    if (s >= num_strips)
                        break;
                    fn(ctx, tid, s);
                }
                if (remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                    std::lock_guard<std::mutex> done_lock(mutex);
                    cv_done.notify_one();
                }
            }
        }
    }
};

ConvertScratch::~ConvertScratch() {
    delete pool;
}

ConvertScratch::ConvertScratch(ConvertScratch &&other) noexcept
    : y(std::move(other.y)), y_deb(std::move(other.y_deb)), u(std::move(other.u)), v(std::move(other.v)),
      yc(std::move(other.yc)), pool(other.pool) {
    other.pool = nullptr;
}

ConvertScratch &ConvertScratch::operator=(ConvertScratch &&other) noexcept {
    if (this != &other) {
        delete pool;
        y = std::move(other.y);
        y_deb = std::move(other.y_deb);
        u = std::move(other.u);
        v = std::move(other.v);
        yc = std::move(other.yc);
        pool = other.pool;
        other.pool = nullptr;
    }
    return *this;
}

} // namespace zv

namespace {

/* Minimum pixel count (512x512) before lazily spawning worker threads for strip parallelism.
 * Classic 512x448 PS2 FMVs stay single-threaded with zero synchronization overhead. */
constexpr int64_t kParallelMinPixels = 512 * 512;
constexpr int kMaxConvertThreads = 16;
/* Strip height (multiple of 8 so boundaries align with MPEG DCT 8x8 seams and fit in L2 cache). */
constexpr int kStripRows = 64;

std::atomic<int> g_chroma_smoothing{0};
std::atomic<int> g_deblocking{ZV_DEBLOCK_OFF};

zv::ConvertPool *get_pool(zv::ConvertScratch &scratch, int width, int height, int &max_threads) {
    const int64_t pixels = static_cast<int64_t>(width) * static_cast<int64_t>(height);
    if (pixels < kParallelMinPixels) {
        max_threads = 1;
        return nullptr;
    }
    const unsigned hw = std::thread::hardware_concurrency();
    const int hw_cap = std::min(static_cast<int>(hw > 0 ? hw : 1u), kMaxConvertThreads);
    if (hw_cap <= 1) {
        max_threads = 1;
        return nullptr;
    }
    if (!scratch.pool)
        scratch.pool = new zv::ConvertPool(hw_cap - 1);
    max_threads = pixels >= 1920 * 1080 ? hw_cap : std::min(hw_cap, 12);
    return scratch.pool;
}

inline uint8_t clamp8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
}

inline int clamp_idx(int v, int hi) {
    return v < 0 ? 0 : v > hi ? hi : v;
}

/* The coefficients of a matrix from YUV to RGB in units of 1/65536: brightness scale, red from
 * Cr, green from Cb and Cr, blue from Cb. */
struct Matrix {
    int luma, r_cr, g_cb, g_cr, b_cb;
    bool full_range;
};

const Matrix kStudio601 = {76309, 104597, 25675, 53279, 132201, false};
const Matrix kFull601 = {65536, 91881, 22554, 46802, 116130, true};
const Matrix kStudio709 = {76309, 117489, 13954, 34903, 138438, false};
const Matrix kFull709 = {65536, 103206, 12276, 30679, 121609, true};

const Matrix &select_matrix(bool hd, bool full_range) {
    return hd ? (full_range ? kFull709 : kStudio709) : (full_range ? kFull601 : kStudio601);
}

/* Exact original bit-for-bit nearest-chroma conversion path (strip-parallel for HD/4K). */
template <typename T, bool FullRange>
void convert_nearest_impl(int width, int height, const uint8_t *y_bytes, int y_stride, const uint8_t *u_bytes,
                          int u_stride, const uint8_t *v_bytes, int v_stride, int shift_x, int shift_y, int shift,
                          const Matrix &k, zv::ConvertPool *pool, int max_threads, std::vector<uint8_t> &out) {
    out.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    [[maybe_unused]] const int k_luma = k.luma;
    const int k_r_cr = k.r_cr, k_g_cb = k.g_cb, k_g_cr = k.g_cr, k_b_cb = k.b_cb;
    uint8_t *const out_data = out.data();
    const int strip_rows = 32;
    const int num_strips = (height + strip_rows - 1) / strip_rows;

    auto run_range = [&](int y_begin, int y_end) {
        if (shift_x == 1) {
            const int pairs = width >> 1;
            const bool has_tail = (width & 1) != 0;
            for (int y = y_begin; y < y_end; y++) {
                const T *row_y = reinterpret_cast<const T *>(y_bytes + static_cast<ptrdiff_t>(y) * y_stride);
                const T *row_u =
                    reinterpret_cast<const T *>(u_bytes + static_cast<ptrdiff_t>(y >> shift_y) * u_stride);
                const T *row_v =
                    reinterpret_cast<const T *>(v_bytes + static_cast<ptrdiff_t>(y >> shift_y) * v_stride);
                uint8_t *dst = out_data + static_cast<size_t>(y) * static_cast<size_t>(width) * 4;
                for (int cx = 0; cx < pairs; cx++) {
                    const int luma0 = row_y[cx * 2] >> shift;
                    const int luma1 = row_y[cx * 2 + 1] >> shift;
                    const int cb = (row_u[cx] >> shift) - 128;
                    const int cr = (row_v[cx] >> shift) - 128;
                    if constexpr (FullRange) {
                        const int r_off = (k_r_cr * cr + 32768) >> 16;
                        const int g_off = (k_g_cb * cb + k_g_cr * cr + 32768) >> 16;
                        const int b_off = (k_b_cb * cb + 32768) >> 16;
                        dst[0] = clamp8(luma0 + r_off);
                        dst[1] = clamp8(luma0 - g_off);
                        dst[2] = clamp8(luma0 + b_off);
                        dst[3] = 128;
                        dst[4] = clamp8(luma1 + r_off);
                        dst[5] = clamp8(luma1 - g_off);
                        dst[6] = clamp8(luma1 + b_off);
                        dst[7] = 128;
                    } else {
                        const int r_off = k_r_cr * cr + 32768;
                        const int g_off = -k_g_cb * cb - k_g_cr * cr + 32768;
                        const int b_off = k_b_cb * cb + 32768;
                        const int c0 = k_luma * (luma0 - 16);
                        const int c1 = k_luma * (luma1 - 16);
                        dst[0] = clamp8((c0 + r_off) >> 16);
                        dst[1] = clamp8((c0 + g_off) >> 16);
                        dst[2] = clamp8((c0 + b_off) >> 16);
                        dst[3] = 128;
                        dst[4] = clamp8((c1 + r_off) >> 16);
                        dst[5] = clamp8((c1 + g_off) >> 16);
                        dst[6] = clamp8((c1 + b_off) >> 16);
                        dst[7] = 128;
                    }
                    dst += 8;
                }
                if (has_tail) {
                    const int luma = row_y[width - 1] >> shift;
                    const int cb = (row_u[pairs] >> shift) - 128;
                    const int cr = (row_v[pairs] >> shift) - 128;
                    if constexpr (FullRange) {
                        dst[0] = clamp8(luma + ((k_r_cr * cr + 32768) >> 16));
                        dst[1] = clamp8(luma - ((k_g_cb * cb + k_g_cr * cr + 32768) >> 16));
                        dst[2] = clamp8(luma + ((k_b_cb * cb + 32768) >> 16));
                    } else {
                        const int c = k_luma * (luma - 16);
                        dst[0] = clamp8((c + k_r_cr * cr + 32768) >> 16);
                        dst[1] = clamp8((c - k_g_cb * cb - k_g_cr * cr + 32768) >> 16);
                        dst[2] = clamp8((c + k_b_cb * cb + 32768) >> 16);
                    }
                    dst[3] = 128;
                }
            }
            return;
        }
        for (int y = y_begin; y < y_end; y++) {
            const T *row_y = reinterpret_cast<const T *>(y_bytes + static_cast<ptrdiff_t>(y) * y_stride);
            const T *row_u = reinterpret_cast<const T *>(u_bytes + static_cast<ptrdiff_t>(y >> shift_y) * u_stride);
            const T *row_v = reinterpret_cast<const T *>(v_bytes + static_cast<ptrdiff_t>(y >> shift_y) * v_stride);
            uint8_t *dst = out_data + static_cast<size_t>(y) * static_cast<size_t>(width) * 4;
            for (int x = 0; x < width; x++) {
                const int luma = row_y[x] >> shift;
                const int cb = (row_u[x >> shift_x] >> shift) - 128;
                const int cr = (row_v[x >> shift_x] >> shift) - 128;
                if constexpr (FullRange) {
                    dst[0] = clamp8(luma + ((k_r_cr * cr + 32768) >> 16));
                    dst[1] = clamp8(luma - ((k_g_cb * cb + k_g_cr * cr + 32768) >> 16));
                    dst[2] = clamp8(luma + ((k_b_cb * cb + 32768) >> 16));
                } else {
                    const int c = k_luma * (luma - 16);
                    dst[0] = clamp8((c + k_r_cr * cr + 32768) >> 16);
                    dst[1] = clamp8((c - k_g_cb * cb - k_g_cr * cr + 32768) >> 16);
                    dst[2] = clamp8((c + k_b_cb * cb + 32768) >> 16);
                }
                dst[3] = 128;
                dst += 4;
            }
        }
    };

    if (pool && num_strips > 1) {
        pool->run_strips(num_strips, max_threads, [&](int, int s) {
            const int y0 = s * strip_rows;
            const int y1 = std::min(height, y0 + strip_rows);
            run_range(y0, y1);
        });
    } else {
        run_range(0, height);
    }
}

template <typename T>
void convert_nearest(int width, int height, const uint8_t *y_bytes, int y_stride, const uint8_t *u_bytes, int u_stride,
                     const uint8_t *v_bytes, int v_stride, int shift_x, int shift_y, int shift, const Matrix &k,
                     zv::ConvertPool *pool, int max_threads, std::vector<uint8_t> &out) {
    if (k.full_range)
        convert_nearest_impl<T, true>(width, height, y_bytes, y_stride, u_bytes, u_stride, v_bytes, v_stride, shift_x,
                                      shift_y, shift, k, pool, max_threads, out);
    else
        convert_nearest_impl<T, false>(width, height, y_bytes, y_stride, u_bytes, u_stride, v_bytes, v_stride, shift_x,
                                       shift_y, shift, k, pool, max_threads, out);
}

/* ---- Q4 fixed-point (1 unit = 16) strip-local deblocking and debanding ---- */

inline int round_div256(int v) {
    return (v + (v >= 0 ? 128 : -128)) / 256;
}

/* 1D slope-aware block-boundary deblocking across vertical seams x = block, 2*block, ...
 * Runs on a local strip buffer of strip_h rows. */
void deblock_vertical_strip_q4(int16_t *plane, int w, int strip_h, int block, int alpha_q4, int beta_q4,
                               int strength_q8, bool mb_boost) {
    if (block < 8 || w < block + 4 || strip_h <= 0)
        return;
    const int s = std::clamp(strength_q8, 0, 256);
    const int mb_stride = block * 2;
    const int kf0 = (102 * s + 128) >> 8;
    const int kf1 = (61 * s + 128) >> 8;
    const int kf2 = (26 * s + 128) >> 8;
    const int kn0 = (77 * s + 128) >> 8;
    const int kn1 = (26 * s + 128) >> 8;
    const int a_norm = alpha_q4;
    const int b_norm = beta_q4;
    const int a_mb = (alpha_q4 * 115) / 100;
    const int b_mb = (beta_q4 * 110) / 100;

    for (int y = 0; y < strip_h; y++) {
        int16_t *row = plane + static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int x = block; x <= w - 4; x += block) {
            const bool is_mb = mb_boost && (x % mb_stride == 0);
            const int a_lim = is_mb ? a_mb : a_norm;
            const int b_lim = is_mb ? b_mb : b_norm;

            const int p0 = row[x - 1];
            const int q0 = row[x + 0];
            const int d = q0 - p0;
            const int ad = std::abs(d);
            if (ad <= 16 || ad >= a_lim)
                continue;
            const int p1 = row[x - 2];
            const int q1 = row[x + 1];
            const int dp1 = p0 - p1;
            const int dq1 = q1 - q0;
            const int gp1 = std::abs(dp1);
            const int gq1 = std::abs(dq1);
            if (gp1 >= b_lim || gq1 >= b_lim || ad * 20 <= 27 * std::max(gp1, gq1) + 160)
                continue;

            const int slope = (dp1 + dq1) / 2;
            const int excess = d - slope;
            if ((d > 0 && excess <= 0) || (d < 0 && excess >= 0))
                continue;
            const int e = d > 0 ? std::min(excess, d) : std::max(excess, d);
            if (std::abs(e) <= 16)
                continue;

            const int p2 = row[x - 3];
            const int q2 = row[x + 2];
            const int p3 = row[x - 4];
            const int q3 = row[x + 3];
            const int gp2 = std::abs(p1 - p2);
            const int gq2 = std::abs(q2 - q1);
            const int gp3 = std::abs(p2 - p3);
            const int gq3 = std::abs(q3 - q2);
            const int b_flat = (b_lim * 45) / 100;
            const int b_flat2 = (b_lim * 60) / 100;

            if (ad * 100 < a_lim * 78 && gp1 < b_flat && gq1 < b_flat && gp2 < b_flat && gq2 < b_flat &&
                gp3 < b_flat2 && gq3 < b_flat2) {
                const int c0 = round_div256(e * kf0);
                const int c1 = round_div256(e * kf1);
                const int c2 = round_div256(e * kf2);
                row[x - 3] = static_cast<int16_t>(std::clamp(p2 + c2, 0, 4095));
                row[x - 2] = static_cast<int16_t>(std::clamp(p1 + c1, 0, 4095));
                row[x - 1] = static_cast<int16_t>(std::clamp(p0 + c0, 0, 4095));
                row[x + 0] = static_cast<int16_t>(std::clamp(q0 - c0, 0, 4095));
                row[x + 1] = static_cast<int16_t>(std::clamp(q1 - c1, 0, 4095));
                row[x + 2] = static_cast<int16_t>(std::clamp(q2 - c2, 0, 4095));
            } else {
                const int clamp0 = (a_lim * 30) / 100;
                const int c0 = std::clamp(round_div256(e * kn0), -clamp0, clamp0);
                row[x - 1] = static_cast<int16_t>(std::clamp(p0 + c0, 0, 4095));
                row[x + 0] = static_cast<int16_t>(std::clamp(q0 - c0, 0, 4095));
                if (gp2 < b_lim && gq2 < b_lim) {
                    const int clamp1 = (a_lim * 12) / 100;
                    const int c1 = std::clamp(round_div256(e * kn1), -clamp1, clamp1);
                    row[x - 2] = static_cast<int16_t>(std::clamp(p1 + c1, 0, 4095));
                    row[x + 1] = static_cast<int16_t>(std::clamp(q1 - c1, 0, 4095));
                }
            }
        }
    }
}

/* 1D slope-aware block-boundary deblocking across horizontal seams y = block, 2*block, ...
 * plane holds global rows [buf_y0, buf_y1) of a full plane of height full_h. */
void deblock_horizontal_strip_q4(int16_t *plane, int w, int full_h, int buf_y0, int buf_y1, int block, int alpha_q4,
                                 int beta_q4, int strength_q8, bool mb_boost) {
    if (block < 8 || full_h < block + 4)
        return;
    const int min_seam = std::max(block, ((buf_y0 + 4 + block - 1) / block) * block);
    const int max_seam = std::min(full_h - 4, buf_y1 - 4);
    if (min_seam > max_seam)
        return;

    const int s = std::clamp(strength_q8, 0, 256);
    const int mb_stride = block * 2;
    const size_t stride = static_cast<size_t>(w);
    const int kf0 = (102 * s + 128) >> 8;
    const int kf1 = (61 * s + 128) >> 8;
    const int kf2 = (26 * s + 128) >> 8;
    const int kn0 = (77 * s + 128) >> 8;
    const int kn1 = (26 * s + 128) >> 8;
    const int a_norm = alpha_q4;
    const int b_norm = beta_q4;
    const int a_mb = (alpha_q4 * 115) / 100;
    const int b_mb = (beta_q4 * 110) / 100;

    for (int y = min_seam; y <= max_seam; y += block) {
        const bool is_mb = mb_boost && (y % mb_stride == 0);
        const int a_lim = is_mb ? a_mb : a_norm;
        const int b_lim = is_mb ? b_mb : b_norm;
        const int b_flat = (b_lim * 45) / 100;
        const int b_flat2 = (b_lim * 60) / 100;
        const int clamp0 = (a_lim * 30) / 100;
        const int clamp1 = (a_lim * 12) / 100;
        const int a_flat = (a_lim * 78) / 100;

        const int ly = y - buf_y0;
        int16_t *rp3 = plane + static_cast<size_t>(ly - 4) * stride;
        int16_t *rp2 = plane + static_cast<size_t>(ly - 3) * stride;
        int16_t *rp1 = plane + static_cast<size_t>(ly - 2) * stride;
        int16_t *rp0 = plane + static_cast<size_t>(ly - 1) * stride;
        int16_t *rq0 = plane + static_cast<size_t>(ly + 0) * stride;
        int16_t *rq1 = plane + static_cast<size_t>(ly + 1) * stride;
        int16_t *rq2 = plane + static_cast<size_t>(ly + 2) * stride;
        int16_t *rq3 = plane + static_cast<size_t>(ly + 3) * stride;

        for (int x = 0; x < w; x++) {
            const int p0 = rp0[x];
            const int q0 = rq0[x];
            const int d = q0 - p0;
            const int ad = std::abs(d);
            if (ad <= 16 || ad >= a_lim)
                continue;
            const int p1 = rp1[x];
            const int q1 = rq1[x];
            const int dp1 = p0 - p1;
            const int dq1 = q1 - q0;
            const int gp1 = std::abs(dp1);
            const int gq1 = std::abs(dq1);
            if (gp1 >= b_lim || gq1 >= b_lim || ad * 20 <= 27 * std::max(gp1, gq1) + 160)
                continue;

            const int slope = (dp1 + dq1) / 2;
            const int excess = d - slope;
            if ((d > 0 && excess <= 0) || (d < 0 && excess >= 0))
                continue;
            const int e = d > 0 ? std::min(excess, d) : std::max(excess, d);
            if (std::abs(e) <= 16)
                continue;

            const int p2 = rp2[x];
            const int q2 = rq2[x];
            const int p3 = rp3[x];
            const int q3 = rq3[x];
            const int gp2 = std::abs(p1 - p2);
            const int gq2 = std::abs(q2 - q1);
            const int gp3 = std::abs(p2 - p3);
            const int gq3 = std::abs(q3 - q2);

            if (ad < a_flat && gp1 < b_flat && gq1 < b_flat && gp2 < b_flat && gq2 < b_flat && gp3 < b_flat2 &&
                gq3 < b_flat2) {
                const int c0 = round_div256(e * kf0);
                const int c1 = round_div256(e * kf1);
                const int c2 = round_div256(e * kf2);
                rp2[x] = static_cast<int16_t>(std::clamp(p2 + c2, 0, 4095));
                rp1[x] = static_cast<int16_t>(std::clamp(p1 + c1, 0, 4095));
                rp0[x] = static_cast<int16_t>(std::clamp(p0 + c0, 0, 4095));
                rq0[x] = static_cast<int16_t>(std::clamp(q0 - c0, 0, 4095));
                rq1[x] = static_cast<int16_t>(std::clamp(q1 - c1, 0, 4095));
                rq2[x] = static_cast<int16_t>(std::clamp(q2 - c2, 0, 4095));
            } else {
                const int c0 = std::clamp(round_div256(e * kn0), -clamp0, clamp0);
                rp0[x] = static_cast<int16_t>(std::clamp(p0 + c0, 0, 4095));
                rq0[x] = static_cast<int16_t>(std::clamp(q0 - c0, 0, 4095));
                if (gp2 < b_lim && gq2 < b_lim) {
                    const int c1 = std::clamp(round_div256(e * kn1), -clamp1, clamp1);
                    rp1[x] = static_cast<int16_t>(std::clamp(p1 + c1, 0, 4095));
                    rq1[x] = static_cast<int16_t>(std::clamp(q1 - c1, 0, 4095));
                }
            }
        }
    }
}

void deblock_strip_q4(int16_t *plane, int w, int full_h, int buf_y0, int buf_y1, int alpha_q4, int beta_q4,
                      int strength_q8, bool mb_boost) {
    deblock_vertical_strip_q4(plane, w, buf_y1 - buf_y0, 8, alpha_q4, beta_q4, strength_q8, mb_boost);
    deblock_horizontal_strip_q4(plane, w, full_h, buf_y0, buf_y1, 8, alpha_q4, beta_q4, strength_q8, mb_boost);
}

/* Precomputed 64x64 tile of deterministic interleaved gradient noise (Jimenez 2014):
 *   - taps[y][x_blk] gives one (dx, dy) per 8-pixel horizontal block per row so the inner
 *     8-pixel loop loads 4 contiguous SIMD vectors with zero gather/branch stalls.
 *   - dither[y][x] stays per-pixel so dithering retains full spatial frequency. */
struct DebandBlockTap {
    int8_t dx;
    int8_t dy;
};

struct DebandTile {
    DebandBlockTap block_taps[64][8];
    int8_t dither_q4[64][64];
};

const DebandTile &deband_tile() {
    static DebandTile tile;
    static std::once_flag once;
    std::call_once(once, [] {
        auto ign = [](int x, int y) {
            const float v = static_cast<float>(x) * 0.06711056f + static_cast<float>(y) * 0.00583715f;
            const float f = 52.9829189f * (v - std::floor(v));
            return f - std::floor(f);
        };
        for (int y = 0; y < 64; y++) {
            for (int bx = 0; bx < 8; bx++) {
                const int x = bx * 8;
                const float n1 = ign(x, y);
                const float n2 = ign(x + 17, y + 31);
                const float r = static_cast<float>(4 + static_cast<int>(n1 * 9.0f)); /* 4..12 */
                const int ti = std::min(static_cast<int>(n2 * 64.0f), 63);
                const float angle = (static_cast<float>(ti) + 0.5f) * (1.5707963f / 64.0f);
                const int dx = static_cast<int>(std::cos(angle) * r + 0.5f);
                const int dy = static_cast<int>(std::sin(angle) * r + 0.5f);
                tile.block_taps[y][bx] = {static_cast<int8_t>(dx), static_cast<int8_t>(dy)};
            }
            for (int x = 0; x < 64; x++) {
                const float n3 = ign(x + 47, y + 13);
                tile.dither_q4[y][x] = static_cast<int8_t>(std::lround((n3 - 0.5f) * 0.7f * 16.0f));
            }
        }
    });
    return tile;
}

/* Symmetric 4-tap flat-gradient debanding on a strip of Q4 luma.
 * src holds global rows [src_y0, src_y1) of a frame of height full_h; dst receives global rows
 * [out_y0, out_y1). Interior processes 8 pixels at a time branchlessly for auto-vectorization. */
void deband_luma_strip_q4(const int16_t *src, int w, int full_h, int src_y0, int out_y0, int out_y1, bool full_range,
                          std::vector<int16_t> &dst_vec) {
    const int out_h = out_y1 - out_y0;
    dst_vec.resize(static_cast<size_t>(out_h) * static_cast<size_t>(w));
    int16_t *const dst = dst_vec.data();
    if (w < 8 || full_h < 8) {
        std::copy(src + static_cast<size_t>(out_y0 - src_y0) * static_cast<size_t>(w),
                  src + static_cast<size_t>(out_y1 - src_y0) * static_cast<size_t>(w), dst);
        return;
    }

    const int black_guard = full_range ? 48 : 304;
    const int max_tap_diff = 88;
    const int max_avg_diff = 56;
    const int max_x = w - 1;
    const int max_y = full_h - 1;
    const DebandTile &tile = deband_tile();

    constexpr int kBorder = 12;
    ptrdiff_t row_off[kBorder + 1];
    for (int i = 0; i <= kBorder; i++)
        row_off[i] = static_cast<ptrdiff_t>(i) * static_cast<ptrdiff_t>(w);

    auto deband_pixel_clamped = [&](int x, int y, DebandBlockTap tap, int8_t dither, int c) -> int16_t {
        if (c <= black_guard)
            return static_cast<int16_t>(c);
        const int dx = tap.dx;
        const int dy = tap.dy;
        const int s0 = src[static_cast<size_t>(clamp_idx(y + dy, max_y) - src_y0) * static_cast<size_t>(w) +
                           static_cast<size_t>(clamp_idx(x + dx, max_x))];
        const int s1 = src[static_cast<size_t>(clamp_idx(y - dy, max_y) - src_y0) * static_cast<size_t>(w) +
                           static_cast<size_t>(clamp_idx(x - dx, max_x))];
        const int s2 = src[static_cast<size_t>(clamp_idx(y + dx, max_y) - src_y0) * static_cast<size_t>(w) +
                           static_cast<size_t>(clamp_idx(x - dy, max_x))];
        const int s3 = src[static_cast<size_t>(clamp_idx(y - dx, max_y) - src_y0) * static_cast<size_t>(w) +
                           static_cast<size_t>(clamp_idx(x + dy, max_x))];
        const int lo = std::min(std::min(s0, s1), std::min(s2, s3));
        const int hi = std::max(std::max(s0, s1), std::max(s2, s3));
        if (hi - c < max_tap_diff && c - lo < max_tap_diff) {
            const int avg = (s0 + s1 + s2 + s3 + 2) >> 2;
            if (std::abs(avg - c) < max_avg_diff)
                return static_cast<int16_t>(std::clamp(avg + static_cast<int>(dither), 0, 4080));
        }
        return static_cast<int16_t>(c);
    };

    /* Align interior SIMD blocks to multiples of 8 strictly inside [kBorder, w - kBorder]. */
    const int simd_x0 = w > 2 * kBorder + 8 ? ((kBorder + 7) & ~7) : w;
    const int simd_x1 = w > 2 * kBorder + 8 ? ((w - kBorder) & ~7) : w;
    for (int y = out_y0; y < out_y1; y++) {
        const int16_t *const cur = src + static_cast<size_t>(y - src_y0) * static_cast<size_t>(w);
        int16_t *const out_row = dst + static_cast<size_t>(y - out_y0) * static_cast<size_t>(w);
        const DebandBlockTap *const brow = tile.block_taps[y & 63];
        const int8_t *const drow = tile.dither_q4[y & 63];

        if (y < kBorder || y >= full_h - kBorder || simd_x0 >= simd_x1) {
            for (int x = 0; x < w; x++)
                out_row[x] = deband_pixel_clamped(x, y, brow[(x >> 3) & 7], drow[x & 63], cur[x]);
            continue;
        }
        for (int x = 0; x < simd_x0; x++)
            out_row[x] = deband_pixel_clamped(x, y, brow[(x >> 3) & 7], drow[x & 63], cur[x]);
        for (int x = simd_x0; x < simd_x1; x += 8) {
            const DebandBlockTap tap = brow[(x >> 3) & 7];
            const ptrdiff_t ody = row_off[tap.dy];
            const ptrdiff_t odx = row_off[tap.dx];
            const int16_t *const pc = cur + x;
            const int16_t *const p0 = pc + ody + tap.dx;
            const int16_t *const p1 = pc - ody - tap.dx;
            const int16_t *const p2 = pc + odx - tap.dy;
            const int16_t *const p3 = pc - odx + tap.dy;
            const int8_t *const pd = drow + (x & 63);
            int16_t *const po = out_row + x;
#if ZV_HAVE_SSE2
            const __m128i vc = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pc));
            const __m128i vs0 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p0));
            const __m128i vs1 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p1));
            const __m128i vs2 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p2));
            const __m128i vs3 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p3));
            const __m128i vlo = _mm_min_epi16(_mm_min_epi16(vs0, vs1), _mm_min_epi16(vs2, vs3));
            const __m128i vhi = _mm_max_epi16(_mm_max_epi16(vs0, vs1), _mm_max_epi16(vs2, vs3));
            const __m128i vsum = _mm_add_epi16(_mm_add_epi16(vs0, vs1),
                                               _mm_add_epi16(_mm_add_epi16(vs2, vs3), _mm_set1_epi16(2)));
            const __m128i vavg = _mm_srai_epi16(vsum, 2);
            const __m128i vblack = _mm_set1_epi16(static_cast<int16_t>(black_guard));
            const __m128i vtap = _mm_set1_epi16(static_cast<int16_t>(max_tap_diff));
            const __m128i vavg_lim = _mm_set1_epi16(static_cast<int16_t>(max_avg_diff));
            __m128i mask = _mm_cmpgt_epi16(vc, vblack);
            mask = _mm_and_si128(mask, _mm_cmpgt_epi16(vtap, _mm_sub_epi16(vhi, vc)));
            mask = _mm_and_si128(mask, _mm_cmpgt_epi16(vtap, _mm_sub_epi16(vc, vlo)));
            mask = _mm_and_si128(mask, _mm_cmpgt_epi16(vavg_lim, _mm_sub_epi16(vavg, vc)));
            mask = _mm_and_si128(mask, _mm_cmpgt_epi16(vavg_lim, _mm_sub_epi16(vc, vavg)));
            const __m128i vd8 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(pd));
            const __m128i vd16 = _mm_srai_epi16(_mm_unpacklo_epi8(vd8, vd8), 8);
            const __m128i vval = _mm_min_epi16(_mm_max_epi16(_mm_add_epi16(vavg, vd16), _mm_setzero_si128()),
                                               _mm_set1_epi16(4080));
            const __m128i vres = _mm_or_si128(_mm_and_si128(mask, vval), _mm_andnot_si128(mask, vc));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(po), vres);
#else
            for (int k = 0; k < 8; k++) {
                const int c = pc[k];
                const int s0 = p0[k];
                const int s1 = p1[k];
                const int s2 = p2[k];
                const int s3 = p3[k];
                const int lo = std::min(std::min(s0, s1), std::min(s2, s3));
                const int hi = std::max(std::max(s0, s1), std::max(s2, s3));
                const int avg = (s0 + s1 + s2 + s3 + 2) >> 2;
                const int ok = (c > black_guard) & (hi - c < max_tap_diff) & (c - lo < max_tap_diff) &
                               (avg - c < max_avg_diff) & (c - avg < max_avg_diff);
                const int val = std::clamp(avg + static_cast<int>(pd[k]), 0, 4080);
                po[k] = static_cast<int16_t>(ok ? val : c);
            }
#endif
        }
        for (int x = simd_x1; x < w; x++)
            out_row[x] = deband_pixel_clamped(x, y, brow[(x >> 3) & 7], drow[x & 63], cur[x]);
    }
}

/* ---- Integer bilateral chroma tables (Gaussian sigma = 14.0 + compact L1 reciprocal LUT) ---- */

struct BilateralLuts {
    uint16_t gauss[257]; /* round(64 * exp(-d^2 / (2 * 14^2))), in [0, 64] */
    uint32_t inv[1025];  /* round(2^18 / s) for s in [1, 1024] (4 KiB, fits in L1 cache) */
};

const BilateralLuts &bilateral_luts() {
    static BilateralLuts luts;
    static std::once_flag once;
    std::call_once(once, [] {
        const double inv_2s2 = 1.0 / (2.0 * 14.0 * 14.0);
        for (int i = 0; i <= 256; i++) {
            const double d = static_cast<double>(i);
            luts.gauss[i] = static_cast<uint16_t>(std::lround(64.0 * std::exp(-(d * d) * inv_2s2)));
        }
        luts.inv[0] = 0;
        for (int s = 1; s <= 1024; s++)
            luts.inv[s] = static_cast<uint32_t>(((1u << 18) + static_cast<uint32_t>(s >> 1)) /
                                                static_cast<uint32_t>(s));
    });
    return luts;
}

template <typename T>
inline int sample_to_q4(T v, int shift) {
    if constexpr (std::is_same_v<T, uint8_t>) {
        (void)shift;
        return static_cast<int>(v) << 4;
    } else {
        if (shift <= 4)
            return static_cast<int>(v) << (4 - shift);
        return static_cast<int>(v) >> (shift - 4);
    }
}

template <typename T>
inline int sample_to_u8(T v, int shift) {
    if constexpr (std::is_same_v<T, uint8_t>) {
        (void)shift;
        return static_cast<int>(v);
    } else {
        return clamp8(static_cast<int>(v) >> shift);
    }
}

template <typename T>
void copy_strip_to_q4(const uint8_t *src_bytes, int stride_bytes, int w, int y0, int y1, int shift,
                      std::vector<int16_t> &dst) {
    const int h = y1 - y0;
    dst.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
    int16_t *const out_data = dst.data();
    if constexpr (std::is_same_v<T, uint8_t>) {
        (void)shift;
        for (int y = 0; y < h; y++) {
            const uint8_t *row = src_bytes + static_cast<ptrdiff_t>(y0 + y) * stride_bytes;
            int16_t *out = out_data + static_cast<size_t>(y) * static_cast<size_t>(w);
            for (int x = 0; x < w; x++)
                out[x] = static_cast<int16_t>(static_cast<int>(row[x]) << 4);
        }
    } else if (shift <= 4) {
        const int lshift = 4 - shift;
        for (int y = 0; y < h; y++) {
            const T *row = reinterpret_cast<const T *>(src_bytes + static_cast<ptrdiff_t>(y0 + y) * stride_bytes);
            int16_t *out = out_data + static_cast<size_t>(y) * static_cast<size_t>(w);
            for (int x = 0; x < w; x++)
                out[x] = static_cast<int16_t>(static_cast<int>(row[x]) << lshift);
        }
    } else {
        const int rshift = shift - 4;
        for (int y = 0; y < h; y++) {
            const T *row = reinterpret_cast<const T *>(src_bytes + static_cast<ptrdiff_t>(y0 + y) * stride_bytes);
            int16_t *out = out_data + static_cast<size_t>(y) * static_cast<size_t>(w);
            for (int x = 0; x < w; x++)
                out[x] = static_cast<int16_t>(static_cast<int>(row[x]) >> rshift);
        }
    }
}

template <bool FullRange>
inline void write_rgba_q4(uint8_t *dst, int luma_q4, int u_q4, int v_q4, int k_luma, int k_r_cr, int k_g_cb,
                          int k_g_cr, int k_b_cb) {
    const int cb_q4 = u_q4 - 2048;
    const int cr_q4 = v_q4 - 2048;
    if constexpr (FullRange) {
        const int c = (luma_q4 << 16) + 524288;
        dst[0] = clamp8((c + k_r_cr * cr_q4) >> 20);
        dst[1] = clamp8((c - k_g_cb * cb_q4 - k_g_cr * cr_q4) >> 20);
        dst[2] = clamp8((c + k_b_cb * cb_q4) >> 20);
    } else {
        const int c = k_luma * (luma_q4 - 256) + 524288;
        dst[0] = clamp8((c + k_r_cr * cr_q4) >> 20);
        dst[1] = clamp8((c - k_g_cb * cb_q4 - k_g_cr * cr_q4) >> 20);
        dst[2] = clamp8((c + k_b_cb * cb_q4) >> 20);
    }
    dst[3] = 128;
}

#if ZV_HAVE_SSE2
struct Sse2Matrix {
    __m128i luma;
    __m128i r_cr;
    __m128i g_cb;
    __m128i g_cr;
    __m128i b_cb;
    __m128i c256;
    __m128i c2048;
    __m128i c8;
    __m128i a128;
};

inline Sse2Matrix make_sse2_matrix(const Matrix &k) {
    Sse2Matrix m;
    m.luma = _mm_set1_epi16(static_cast<int16_t>((k.luma + 4) >> 3));
    m.r_cr = _mm_set1_epi16(static_cast<int16_t>((k.r_cr + 4) >> 3));
    m.g_cb = _mm_set1_epi16(static_cast<int16_t>((k.g_cb + 4) >> 3));
    m.g_cr = _mm_set1_epi16(static_cast<int16_t>((k.g_cr + 4) >> 3));
    m.b_cb = _mm_set1_epi16(static_cast<int16_t>((k.b_cb + 4) >> 3));
    m.c256 = _mm_set1_epi16(256);
    m.c2048 = _mm_set1_epi16(2048);
    m.c8 = _mm_set1_epi16(8);
    m.a128 = _mm_set1_epi8(static_cast<char>(128));
    return m;
}

/* Converts 8 pixels of Q4 (y_q4, u_q4, v_q4) in int16_t XMM vectors directly into 32 bytes RGBA. */
template <bool FullRange>
inline void write_rgba_q4_8px_sse2(uint8_t *dst, __m128i y_q4, __m128i u_q4, __m128i v_q4, const Sse2Matrix &m) {
    __m128i c;
    if constexpr (FullRange) {
        c = y_q4;
    } else {
        c = _mm_mulhi_epi16(_mm_slli_epi16(_mm_sub_epi16(y_q4, m.c256), 3), m.luma);
    }
    const __m128i cb = _mm_slli_epi16(_mm_sub_epi16(u_q4, m.c2048), 3);
    const __m128i cr = _mm_slli_epi16(_mm_sub_epi16(v_q4, m.c2048), 3);
    const __m128i r_q4 = _mm_add_epi16(c, _mm_mulhi_epi16(cr, m.r_cr));
    const __m128i g_q4 =
        _mm_sub_epi16(_mm_sub_epi16(c, _mm_mulhi_epi16(cb, m.g_cb)), _mm_mulhi_epi16(cr, m.g_cr));
    const __m128i b_q4 = _mm_add_epi16(c, _mm_mulhi_epi16(cb, m.b_cb));

    const __m128i r8 = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(r_q4, m.c8), 4), _mm_setzero_si128());
    const __m128i g8 = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(g_q4, m.c8), 4), _mm_setzero_si128());
    const __m128i b8 = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(b_q4, m.c8), 4), _mm_setzero_si128());

    const __m128i rg = _mm_unpacklo_epi8(r8, g8);
    const __m128i ba = _mm_unpacklo_epi8(b8, m.a128);
    _mm_storeu_si128(reinterpret_cast<__m128i *>(dst), _mm_unpacklo_epi16(rg, ba));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + 16), _mm_unpackhi_epi16(rg, ba));
}

/* True when all 8 pixels in 4 pairs [k_x..k_x+3] have |luma8 - nearby_yc| <= 2, meaning the
 * bilateral Gaussian weights are constant (~63..64) and reduce to exact bilinear chroma. */
inline bool smooth_8px_left_sse2(__m128i luma8_lo, const uint8_t *ryc0, const uint8_t *ryc1, int k_x) {
    /* Load 5 bytes from ryc0[k_x..k_x+4] and ryc1[k_x..k_x+4] (safe when k_x + 4 < cw or using loadl_epi64
     * when k_x + 7 < cw). Compute per-pair min/max across {ryc0[i], ryc0[i+1], ryc1[i], ryc1[i+1]}. */
    const __m128i c0a = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(ryc0 + k_x));
    const __m128i c0b = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(ryc0 + k_x + 1));
    const __m128i c1a = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(ryc1 + k_x));
    const __m128i c1b = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(ryc1 + k_x + 1));
    const __m128i cmin4 = _mm_min_epu8(_mm_min_epu8(c0a, c0b), _mm_min_epu8(c1a, c1b));
    const __m128i cmax4 = _mm_max_epu8(_mm_max_epu8(c0a, c0b), _mm_max_epu8(c1a, c1b));
    const __m128i cmin8 = _mm_unpacklo_epi8(cmin4, cmin4);
    const __m128i cmax8 = _mm_unpacklo_epi8(cmax4, cmax4);
    const __m128i all_min = _mm_min_epu8(cmin8, luma8_lo);
    const __m128i all_max = _mm_max_epu8(cmax8, luma8_lo);
    const __m128i span = _mm_subs_epu8(_mm_sub_epi8(all_max, all_min), _mm_set1_epi8(2));
    return (_mm_movemask_epi8(_mm_cmpeq_epi8(span, _mm_setzero_si128())) & 0xFF) == 0xFF;
}
#endif

/* Representative 8-bit luma at chroma rows [cy0, cy1) from a Q4 luma strip starting at y_base. */
void compute_yc_strip_from_q4(const int16_t *yp, int y_base, int width, int height, int cw, int cy0, int cy1,
                              int shift_x, int shift_y, bool chroma_left, std::vector<uint8_t> &yc_out) {
    const int strip_ch = cy1 - cy0;
    yc_out.resize(static_cast<size_t>(cw) * static_cast<size_t>(strip_ch));
    uint8_t *const yc = yc_out.data();
    for (int cy = cy0; cy < cy1; cy++) {
        const int gy0 = clamp_idx(cy << shift_y, height - 1);
        const int gy1 = shift_y ? clamp_idx(gy0 + 1, height - 1) : gy0;
        const int16_t *ry0 = yp + static_cast<size_t>(gy0 - y_base) * static_cast<size_t>(width);
        const int16_t *ry1 = yp + static_cast<size_t>(gy1 - y_base) * static_cast<size_t>(width);
        uint8_t *out_yc = yc + static_cast<size_t>(cy - cy0) * static_cast<size_t>(cw);
        if (shift_x) {
            if (chroma_left) {
                const int last = cw - 1;
                {
                    const int xp = width > 1 ? 1 : 0;
                    const int sum = 3 * ry0[0] + ry0[xp] + 3 * ry1[0] + ry1[xp];
                    out_yc[0] = clamp8((sum + 64) >> 7);
                }
                for (int cx = 1; cx < last; cx++) {
                    const int x0 = cx << 1;
                    const int sum = ry0[x0 - 1] + 2 * ry0[x0] + ry0[x0 + 1] + ry1[x0 - 1] + 2 * ry1[x0] + ry1[x0 + 1];
                    out_yc[cx] = clamp8((sum + 64) >> 7);
                }
                if (last > 0) {
                    const int x0 = clamp_idx(last << 1, width - 1);
                    const int xm = clamp_idx(x0 - 1, width - 1);
                    const int xp = clamp_idx(x0 + 1, width - 1);
                    const int sum = ry0[xm] + 2 * ry0[x0] + ry0[xp] + ry1[xm] + 2 * ry1[x0] + ry1[xp];
                    out_yc[last] = clamp8((sum + 64) >> 7);
                }
            } else {
                const int last = cw - 1;
                for (int cx = 0; cx < last; cx++) {
                    const int x0 = cx << 1;
                    const int sum = ry0[x0] + ry0[x0 + 1] + ry1[x0] + ry1[x0 + 1];
                    out_yc[cx] = clamp8((sum + 32) >> 6);
                }
                if (cw > 0) {
                    const int x0 = clamp_idx(last << 1, width - 1);
                    const int x1 = clamp_idx(x0 + 1, width - 1);
                    const int sum = ry0[x0] + ry0[x1] + ry1[x0] + ry1[x1];
                    out_yc[last] = clamp8((sum + 32) >> 6);
                }
            }
        } else {
            for (int cx = 0; cx < cw; cx++)
                out_yc[cx] = clamp8((ry0[cx] + ry1[cx] + 16) >> 5);
        }
    }
}

/* Representative 8-bit luma at chroma rows [cy0, cy1) directly from raw Y plane (L1-resident strip). */
template <typename T>
void compute_yc_strip_from_raw(const uint8_t *y_bytes, int y_stride, int width, int height, int cw, int cy0, int cy1,
                               int shift_x, int shift_y, int shift, bool chroma_left, std::vector<uint8_t> &yc_out) {
    const int strip_ch = cy1 - cy0;
    yc_out.resize(static_cast<size_t>(cw) * static_cast<size_t>(strip_ch));
    uint8_t *const yc = yc_out.data();
    for (int cy = cy0; cy < cy1; cy++) {
        const int gy0 = clamp_idx(cy << shift_y, height - 1);
        const int gy1 = shift_y ? clamp_idx(gy0 + 1, height - 1) : gy0;
        const T *ry0 = reinterpret_cast<const T *>(y_bytes + static_cast<ptrdiff_t>(gy0) * y_stride);
        const T *ry1 = reinterpret_cast<const T *>(y_bytes + static_cast<ptrdiff_t>(gy1) * y_stride);
        uint8_t *out_yc = yc + static_cast<size_t>(cy - cy0) * static_cast<size_t>(cw);
        if (shift_x) {
            if (chroma_left) {
                const int last = cw - 1;
                {
                    const int xp = width > 1 ? 1 : 0;
                    const int sum = 3 * sample_to_u8(ry0[0], shift) + sample_to_u8(ry0[xp], shift) +
                                    3 * sample_to_u8(ry1[0], shift) + sample_to_u8(ry1[xp], shift);
                    out_yc[0] = static_cast<uint8_t>((sum + 4) >> 3);
                }
                for (int cx = 1; cx < last; cx++) {
                    const int x0 = cx << 1;
                    const int sum = sample_to_u8(ry0[x0 - 1], shift) + 2 * sample_to_u8(ry0[x0], shift) +
                                    sample_to_u8(ry0[x0 + 1], shift) + sample_to_u8(ry1[x0 - 1], shift) +
                                    2 * sample_to_u8(ry1[x0], shift) + sample_to_u8(ry1[x0 + 1], shift);
                    out_yc[cx] = static_cast<uint8_t>((sum + 4) >> 3);
                }
                if (last > 0) {
                    const int x0 = clamp_idx(last << 1, width - 1);
                    const int xm = clamp_idx(x0 - 1, width - 1);
                    const int xp = clamp_idx(x0 + 1, width - 1);
                    const int sum = sample_to_u8(ry0[xm], shift) + 2 * sample_to_u8(ry0[x0], shift) +
                                    sample_to_u8(ry0[xp], shift) + sample_to_u8(ry1[xm], shift) +
                                    2 * sample_to_u8(ry1[x0], shift) + sample_to_u8(ry1[xp], shift);
                    out_yc[last] = static_cast<uint8_t>((sum + 4) >> 3);
                }
            } else {
                const int last = cw - 1;
                for (int cx = 0; cx < last; cx++) {
                    const int x0 = cx << 1;
                    const int sum = sample_to_u8(ry0[x0], shift) + sample_to_u8(ry0[x0 + 1], shift) +
                                    sample_to_u8(ry1[x0], shift) + sample_to_u8(ry1[x0 + 1], shift);
                    out_yc[cx] = static_cast<uint8_t>((sum + 2) >> 2);
                }
                if (cw > 0) {
                    const int x0 = clamp_idx(last << 1, width - 1);
                    const int x1 = clamp_idx(x0 + 1, width - 1);
                    const int sum = sample_to_u8(ry0[x0], shift) + sample_to_u8(ry0[x1], shift) +
                                    sample_to_u8(ry1[x0], shift) + sample_to_u8(ry1[x1], shift);
                    out_yc[last] = static_cast<uint8_t>((sum + 2) >> 2);
                }
            }
        } else {
            for (int cx = 0; cx < cw; cx++)
                out_yc[cx] =
                    static_cast<uint8_t>((sample_to_u8(ry0[cx], shift) + sample_to_u8(ry1[cx], shift) + 1) >> 1);
        }
    }
}

/* Renders RGBA rows [y_begin, y_end) from strip-local Q4 Y/U/V and strip-local yc buffers. */
template <bool FullRange, bool SmoothChroma>
void render_strip_from_q4(int width, int cw, int ch, int y_begin, int y_end, const int16_t *yp, int y_base,
                          const int16_t *up, const int16_t *vp, int c_base, const uint8_t *yc, int yc_base, int shift_x,
                          int shift_y, const Matrix &k, bool chroma_left, uint8_t *out_data) {
    const int k_luma = k.luma, k_r_cr = k.r_cr, k_g_cb = k.g_cb, k_g_cr = k.g_cr, k_b_cb = k.b_cb;
    const int cw_max = cw - 1;
    const BilateralLuts &luts = bilateral_luts();
    const uint16_t *const glut = luts.gauss;
    const uint32_t *const inv_lut = luts.inv;
#if ZV_HAVE_SSE2
    const Sse2Matrix sm = make_sse2_matrix(k);
#endif

    for (int y = y_begin; y < y_end; y++) {
        const int16_t *row_y = yp + static_cast<size_t>(y - y_base) * static_cast<size_t>(width);
        uint8_t *dst = out_data + static_cast<size_t>(y) * static_cast<size_t>(width) * 4;

        if constexpr (!SmoothChroma) {
            const int cy0 = clamp_idx(y >> shift_y, ch - 1);
            const int16_t *ru0 = up + static_cast<size_t>(cy0 - c_base) * static_cast<size_t>(cw);
            const int16_t *rv0 = vp + static_cast<size_t>(cy0 - c_base) * static_cast<size_t>(cw);
            if (shift_x == 1) {
                const int pairs = width >> 1;
                int cx = 0;
#if ZV_HAVE_SSE2
                const int simd_pairs = std::min(pairs, cw) & ~3;
                for (; cx < simd_pairs; cx += 4) {
                    const __m128i yv = _mm_loadu_si128(reinterpret_cast<const __m128i *>(row_y + cx * 2));
                    const __m128i u4 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(ru0 + cx));
                    const __m128i v4 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(rv0 + cx));
                    const __m128i uv = _mm_unpacklo_epi16(u4, u4);
                    const __m128i vv = _mm_unpacklo_epi16(v4, v4);
                    write_rgba_q4_8px_sse2<FullRange>(dst, yv, uv, vv, sm);
                    dst += 32;
                }
#endif
                for (; cx < pairs; cx++) {
                    const int cxi = cx < cw_max ? cx : cw_max;
                    const int cb_q4 = ru0[cxi] - 2048;
                    const int cr_q4 = rv0[cxi] - 2048;
                    const int r_off = k_r_cr * cr_q4 + 524288;
                    const int g_off = -k_g_cb * cb_q4 - k_g_cr * cr_q4 + 524288;
                    const int b_off = k_b_cb * cb_q4 + 524288;
                    const int l0 = row_y[cx * 2];
                    const int l1 = row_y[cx * 2 + 1];
                    if constexpr (FullRange) {
                        const int c0 = l0 << 16;
                        const int c1 = l1 << 16;
                        dst[0] = clamp8((c0 + r_off) >> 20);
                        dst[1] = clamp8((c0 + g_off) >> 20);
                        dst[2] = clamp8((c0 + b_off) >> 20);
                        dst[3] = 128;
                        dst[4] = clamp8((c1 + r_off) >> 20);
                        dst[5] = clamp8((c1 + g_off) >> 20);
                        dst[6] = clamp8((c1 + b_off) >> 20);
                        dst[7] = 128;
                    } else {
                        const int c0 = k_luma * (l0 - 256);
                        const int c1 = k_luma * (l1 - 256);
                        dst[0] = clamp8((c0 + r_off) >> 20);
                        dst[1] = clamp8((c0 + g_off) >> 20);
                        dst[2] = clamp8((c0 + b_off) >> 20);
                        dst[3] = 128;
                        dst[4] = clamp8((c1 + r_off) >> 20);
                        dst[5] = clamp8((c1 + g_off) >> 20);
                        dst[6] = clamp8((c1 + b_off) >> 20);
                        dst[7] = 128;
                    }
                    dst += 8;
                }
                if (width & 1) {
                    const int cxi = pairs < cw_max ? pairs : cw_max;
                    write_rgba_q4<FullRange>(dst, row_y[width - 1], ru0[cxi], rv0[cxi], k_luma, k_r_cr, k_g_cb, k_g_cr,
                                             k_b_cb);
                }
            } else {
                for (int x = 0; x < width; x++) {
                    const int cx = clamp_idx(x, cw_max);
                    write_rgba_q4<FullRange>(dst, row_y[x], ru0[cx], rv0[cx], k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                    dst += 4;
                }
            }
            continue;
        } else {
            int cy0 = 0, cy1 = 0, fy0 = 4, fy1 = 0;
            if (shift_y) {
                if (y == 0) {
                    cy0 = cy1 = 0;
                    fy0 = 1;
                    fy1 = 3;
                } else {
                    const int iy0 = (y - 1) >> 1;
                    cy0 = clamp_idx(iy0, ch - 1);
                    cy1 = clamp_idx(iy0 + 1, ch - 1);
                    fy0 = (y & 1) ? 3 : 1;
                    fy1 = 4 - fy0;
                }
            } else {
                cy0 = cy1 = clamp_idx(y, ch - 1);
            }

            const int16_t *ru0 = up + static_cast<size_t>(cy0 - c_base) * static_cast<size_t>(cw);
            const int16_t *rv0 = vp + static_cast<size_t>(cy0 - c_base) * static_cast<size_t>(cw);
            const int16_t *ru1 = up + static_cast<size_t>(cy1 - c_base) * static_cast<size_t>(cw);
            const int16_t *rv1 = vp + static_cast<size_t>(cy1 - c_base) * static_cast<size_t>(cw);
            const uint8_t *ryc0 = yc + static_cast<size_t>(cy0 - yc_base) * static_cast<size_t>(cw);
            const uint8_t *ryc1 = yc + static_cast<size_t>(cy1 - yc_base) * static_cast<size_t>(cw);

            auto bilateral_4 = [&](int luma8, int cx0, int cx1, int sw00, int sw01, int sw10, int sw11, int sw_shift,
                                   int &u_q4, int &v_q4) {
                const int32_t w00 = sw00 * static_cast<int32_t>(glut[std::abs(luma8 - ryc0[cx0])]);
                const int32_t w01 = sw01 * static_cast<int32_t>(glut[std::abs(luma8 - ryc0[cx1])]);
                const int32_t w10 = sw10 * static_cast<int32_t>(glut[std::abs(luma8 - ryc1[cx0])]);
                const int32_t w11 = sw11 * static_cast<int32_t>(glut[std::abs(luma8 - ryc1[cx1])]);
                const int32_t wsum = w00 + w01 + w10 + w11;
                if (wsum != 0) {
                    const uint32_t inv = inv_lut[wsum];
                    const uint32_t us = static_cast<uint32_t>(w00 * ru0[cx0] + w01 * ru0[cx1] + w10 * ru1[cx0] +
                                                              w11 * ru1[cx1]);
                    const uint32_t vs = static_cast<uint32_t>(w00 * rv0[cx0] + w01 * rv0[cx1] + w10 * rv1[cx0] +
                                                              w11 * rv1[cx1]);
                    u_q4 = static_cast<int>((us * inv + (1u << 17)) >> 18);
                    v_q4 = static_cast<int>((vs * inv + (1u << 17)) >> 18);
                } else {
                    const int half = 1 << (sw_shift - 1);
                    u_q4 =
                        (sw00 * ru0[cx0] + sw01 * ru0[cx1] + sw10 * ru1[cx0] + sw11 * ru1[cx1] + half) >> sw_shift;
                    v_q4 =
                        (sw00 * rv0[cx0] + sw01 * rv0[cx1] + sw10 * rv1[cx0] + sw11 * rv1[cx1] + half) >> sw_shift;
                }
            };

            auto bilateral_2 = [&](int luma8, int cx0, int &u_q4, int &v_q4) {
                const int32_t w00 = fy0 * static_cast<int32_t>(glut[std::abs(luma8 - ryc0[cx0])]);
                const int32_t w10 = fy1 * static_cast<int32_t>(glut[std::abs(luma8 - ryc1[cx0])]);
                const int32_t wsum = w00 + w10;
                if (wsum != 0) {
                    const uint32_t inv = inv_lut[wsum];
                    const uint32_t us = static_cast<uint32_t>(w00 * ru0[cx0] + w10 * ru1[cx0]);
                    const uint32_t vs = static_cast<uint32_t>(w00 * rv0[cx0] + w10 * rv1[cx0]);
                    u_q4 = static_cast<int>((us * inv + (1u << 17)) >> 18);
                    v_q4 = static_cast<int>((vs * inv + (1u << 17)) >> 18);
                } else {
                    u_q4 = (fy0 * ru0[cx0] + fy1 * ru1[cx0] + 2) >> 2;
                    v_q4 = (fy0 * rv0[cx0] + fy1 * rv1[cx0] + 2) >> 2;
                }
            };

            if (shift_x == 1) {
                if (chroma_left) {
                    const int pairs = width >> 1;
                    const int safe_pairs = std::min(pairs, cw_max);
                    int k_x = 0;
#if ZV_HAVE_SSE2
                    const int simd_limit = std::min(safe_pairs, cw - 8);
                    const __m128i v_fy0 = _mm_set1_epi16(static_cast<int16_t>(fy0));
                    const __m128i v_fy1 = _mm_set1_epi16(static_cast<int16_t>(fy1));
                    const __m128i v_two = _mm_set1_epi16(2);
                    for (; k_x + 3 < simd_limit; k_x += 4) {
                        const __m128i yv = _mm_loadu_si128(reinterpret_cast<const __m128i *>(row_y + k_x * 2));
                        const __m128i y8 =
                            _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(yv, sm.c8), 4), _mm_setzero_si128());
                        if (smooth_8px_left_sse2(y8, ryc0, ryc1, k_x)) {
                            const __m128i u0 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(ru0 + k_x));
                            const __m128i u1 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(ru1 + k_x));
                            const __m128i ue = _mm_srai_epi16(
                                _mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(u0, v_fy0), _mm_mullo_epi16(u1, v_fy1)),
                                              v_two),
                                2);
                            const __m128i uo = _mm_avg_epu16(ue, _mm_srli_si128(ue, 2));
                            const __m128i uv = _mm_unpacklo_epi16(ue, uo);

                            const __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(rv0 + k_x));
                            const __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(rv1 + k_x));
                            const __m128i ve = _mm_srai_epi16(
                                _mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(v0, v_fy0), _mm_mullo_epi16(v1, v_fy1)),
                                              v_two),
                                2);
                            const __m128i vo = _mm_avg_epu16(ve, _mm_srli_si128(ve, 2));
                            const __m128i vv = _mm_unpacklo_epi16(ve, vo);

                            write_rgba_q4_8px_sse2<FullRange>(dst, yv, uv, vv, sm);
                            dst += 32;
                            continue;
                        }
                        for (int i = 0; i < 4; i++) {
                            const int kx = k_x + i;
                            int u_q4, v_q4;
                            const int l0 = row_y[kx * 2];
                            bilateral_2((l0 + 8) >> 4, kx, u_q4, v_q4);
                            write_rgba_q4<FullRange>(dst, l0, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                            const int l1 = row_y[kx * 2 + 1];
                            bilateral_4((l1 + 8) >> 4, kx, kx + 1, fy0, fy0, fy1, fy1, 3, u_q4, v_q4);
                            write_rgba_q4<FullRange>(dst + 4, l1, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                            dst += 8;
                        }
                    }
#endif
                    for (; k_x < safe_pairs; k_x++) {
                        int u_q4, v_q4;
                        const int l0 = row_y[k_x * 2];
                        bilateral_2((l0 + 8) >> 4, k_x, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, l0, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                        const int l1 = row_y[k_x * 2 + 1];
                        bilateral_4((l1 + 8) >> 4, k_x, k_x + 1, fy0, fy0, fy1, fy1, 3, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst + 4, l1, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                        dst += 8;
                    }
                    for (int k_x = safe_pairs; k_x < pairs; k_x++) {
                        const int cx0 = k_x < cw_max ? k_x : cw_max;
                        const int cx1 = k_x + 1 < cw_max ? k_x + 1 : cw_max;
                        int u_q4, v_q4;
                        const int l0 = row_y[k_x * 2];
                        bilateral_2((l0 + 8) >> 4, cx0, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, l0, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                        const int l1 = row_y[k_x * 2 + 1];
                        bilateral_4((l1 + 8) >> 4, cx0, cx1, fy0, fy0, fy1, fy1, 3, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst + 4, l1, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                        dst += 8;
                    }
                    if (width & 1) {
                        const int cx0 = pairs < cw_max ? pairs : cw_max;
                        int u_q4, v_q4;
                        const int l0 = row_y[width - 1];
                        bilateral_2((l0 + 8) >> 4, cx0, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, l0, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                    }
                } else {
                    const int sw0_q1 = fy0, sw0_q3 = fy0 * 3;
                    const int sw1_q1 = fy1, sw1_q3 = fy1 * 3;
                    {
                        int u_q4, v_q4;
                        const int l0 = row_y[0];
                        bilateral_2((l0 + 8) >> 4, 0, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, l0, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                        dst += 4;
                    }
                    if (width > 1) {
                        const int cx1 = 1 < cw_max ? 1 : cw_max;
                        int u_q4, v_q4;
                        const int l1 = row_y[1];
                        bilateral_4((l1 + 8) >> 4, 0, cx1, sw0_q3, sw0_q1, sw1_q3, sw1_q1, 4, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, l1, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                        dst += 4;
                    }
                    const int pairs = width >> 1;
                    const int safe_pairs = std::min(pairs, cw_max);
                    for (int k_x = 1; k_x < safe_pairs; k_x++) {
                        int u_q4, v_q4;
                        const int l0 = row_y[k_x * 2];
                        bilateral_4((l0 + 8) >> 4, k_x - 1, k_x, sw0_q1, sw0_q3, sw1_q1, sw1_q3, 4, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, l0, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                        const int l1 = row_y[k_x * 2 + 1];
                        bilateral_4((l1 + 8) >> 4, k_x, k_x + 1, sw0_q3, sw0_q1, sw1_q3, sw1_q1, 4, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst + 4, l1, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                        dst += 8;
                    }
                    for (int k_x = std::max(1, safe_pairs); k_x < pairs; k_x++) {
                        const int cx_prev = (k_x - 1) < cw_max ? (k_x - 1) : cw_max;
                        const int cx_cur = k_x < cw_max ? k_x : cw_max;
                        const int cx_next = (k_x + 1) < cw_max ? (k_x + 1) : cw_max;
                        int u_q4, v_q4;
                        const int l0 = row_y[k_x * 2];
                        bilateral_4((l0 + 8) >> 4, cx_prev, cx_cur, sw0_q1, sw0_q3, sw1_q1, sw1_q3, 4, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, l0, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                        const int l1 = row_y[k_x * 2 + 1];
                        bilateral_4((l1 + 8) >> 4, cx_cur, cx_next, sw0_q3, sw0_q1, sw1_q3, sw1_q1, 4, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst + 4, l1, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                        dst += 8;
                    }
                    if (width > 2 && (width & 1)) {
                        const int cx_prev = (pairs - 1) < cw_max ? (pairs - 1) : cw_max;
                        const int cx_cur = pairs < cw_max ? pairs : cw_max;
                        int u_q4, v_q4;
                        const int l0 = row_y[width - 1];
                        bilateral_4((l0 + 8) >> 4, cx_prev, cx_cur, sw0_q1, sw0_q3, sw1_q1, sw1_q3, 4, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, l0, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                    }
                }
            } else {
                for (int x = 0; x < width; x++) {
                    const int cx0 = clamp_idx(x, cw_max);
                    int u_q4, v_q4;
                    const int l = row_y[x];
                    bilateral_2((l + 8) >> 4, cx0, u_q4, v_q4);
                    write_rgba_q4<FullRange>(dst, l, u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr, k_b_cb);
                    dst += 4;
                }
            }
        }
    }
}

/* Zero-copy strip-fused bilateral chroma smoothing + RGBA directly from raw Y/U/V (deblocking OFF). */
template <typename T, bool FullRange>
void convert_chroma_only_impl(int width, int height, const uint8_t *y_bytes, int y_stride, const uint8_t *u_bytes,
                              int u_stride, const uint8_t *v_bytes, int v_stride, int shift_x, int shift_y, int shift,
                              const Matrix &k, bool chroma_left, zv::ConvertScratch &scratch, zv::ConvertPool *pool,
                              int max_threads, std::vector<uint8_t> &out) {
    const int cw = std::max(1, (width + (1 << shift_x) - 1) >> shift_x);
    const int ch = std::max(1, (height + (1 << shift_y) - 1) >> shift_y);
    out.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    uint8_t *const out_data = out.data();
    const int k_luma = k.luma, k_r_cr = k.r_cr, k_g_cb = k.g_cb, k_g_cr = k.g_cr, k_b_cb = k.b_cb;
    const int cw_max = cw - 1;
    const BilateralLuts &luts = bilateral_luts();
    const uint16_t *const glut = luts.gauss;
    const uint32_t *const inv_lut = luts.inv;
#if ZV_HAVE_SSE2
    const Sse2Matrix sm = make_sse2_matrix(k);
#endif

    auto run_strip = [&](std::vector<uint8_t> &yc_buf, int y_begin, int y_end) {
        const int cy_out0 = shift_y ? (y_begin == 0 ? 0 : clamp_idx((y_begin - 1) >> 1, ch - 1))
                                    : clamp_idx(y_begin, ch - 1);
        const int cy_out1 = shift_y ? std::min(ch, clamp_idx(((y_end - 1) >> 1) + 1, ch - 1) + 1)
                                    : std::min(ch, y_end);
        compute_yc_strip_from_raw<T>(y_bytes, y_stride, width, height, cw, cy_out0, cy_out1, shift_x, shift_y, shift,
                                     chroma_left, yc_buf);
        const uint8_t *const yc = yc_buf.data();

        for (int y = y_begin; y < y_end; y++) {
            const T *row_y = reinterpret_cast<const T *>(y_bytes + static_cast<ptrdiff_t>(y) * y_stride);
            uint8_t *dst = out_data + static_cast<size_t>(y) * static_cast<size_t>(width) * 4;

            int cy0 = 0, cy1 = 0, fy0 = 4, fy1 = 0;
            if (shift_y) {
                if (y == 0) {
                    cy0 = cy1 = 0;
                    fy0 = 1;
                    fy1 = 3;
                } else {
                    const int iy0 = (y - 1) >> 1;
                    cy0 = clamp_idx(iy0, ch - 1);
                    cy1 = clamp_idx(iy0 + 1, ch - 1);
                    fy0 = (y & 1) ? 3 : 1;
                    fy1 = 4 - fy0;
                }
            } else {
                cy0 = cy1 = clamp_idx(y, ch - 1);
            }

            const T *ru0 = reinterpret_cast<const T *>(u_bytes + static_cast<ptrdiff_t>(cy0) * u_stride);
            const T *rv0 = reinterpret_cast<const T *>(v_bytes + static_cast<ptrdiff_t>(cy0) * v_stride);
            const T *ru1 = reinterpret_cast<const T *>(u_bytes + static_cast<ptrdiff_t>(cy1) * u_stride);
            const T *rv1 = reinterpret_cast<const T *>(v_bytes + static_cast<ptrdiff_t>(cy1) * v_stride);
            const uint8_t *ryc0 = yc + static_cast<size_t>(cy0 - cy_out0) * static_cast<size_t>(cw);
            const uint8_t *ryc1 = yc + static_cast<size_t>(cy1 - cy_out0) * static_cast<size_t>(cw);

            auto bilateral_4 = [&](int luma8, int cx0, int cx1, int sw00, int sw01, int sw10, int sw11, int sw_shift,
                                   int &u_q4, int &v_q4) {
                const uint32_t w00 = static_cast<uint32_t>(sw00) * glut[std::abs(luma8 - ryc0[cx0])];
                const uint32_t w01 = static_cast<uint32_t>(sw01) * glut[std::abs(luma8 - ryc0[cx1])];
                const uint32_t w10 = static_cast<uint32_t>(sw10) * glut[std::abs(luma8 - ryc1[cx0])];
                const uint32_t w11 = static_cast<uint32_t>(sw11) * glut[std::abs(luma8 - ryc1[cx1])];
                const uint32_t wsum = w00 + w01 + w10 + w11;
                if constexpr (std::is_same_v<T, uint8_t>) {
                    if (wsum != 0) {
                        const uint32_t inv = inv_lut[wsum];
                        const uint32_t us = w00 * ru0[cx0] + w01 * ru0[cx1] + w10 * ru1[cx0] + w11 * ru1[cx1];
                        const uint32_t vs = w00 * rv0[cx0] + w01 * rv0[cx1] + w10 * rv1[cx0] + w11 * rv1[cx1];
                        u_q4 = static_cast<int>((us * inv + (1u << 13)) >> 14);
                        v_q4 = static_cast<int>((vs * inv + (1u << 13)) >> 14);
                    } else {
                        const int sum_u = sw00 * ru0[cx0] + sw01 * ru0[cx1] + sw10 * ru1[cx0] + sw11 * ru1[cx1];
                        const int sum_v = sw00 * rv0[cx0] + sw01 * rv0[cx1] + sw10 * rv1[cx0] + sw11 * rv1[cx1];
                        u_q4 = sum_u << (4 - sw_shift);
                        v_q4 = sum_v << (4 - sw_shift);
                    }
                } else {
                    const uint32_t u00 = static_cast<uint32_t>(sample_to_q4(ru0[cx0], shift));
                    const uint32_t u01 = static_cast<uint32_t>(sample_to_q4(ru0[cx1], shift));
                    const uint32_t u10 = static_cast<uint32_t>(sample_to_q4(ru1[cx0], shift));
                    const uint32_t u11 = static_cast<uint32_t>(sample_to_q4(ru1[cx1], shift));
                    const uint32_t v00 = static_cast<uint32_t>(sample_to_q4(rv0[cx0], shift));
                    const uint32_t v01 = static_cast<uint32_t>(sample_to_q4(rv0[cx1], shift));
                    const uint32_t v10 = static_cast<uint32_t>(sample_to_q4(rv1[cx0], shift));
                    const uint32_t v11 = static_cast<uint32_t>(sample_to_q4(rv1[cx1], shift));
                    if (wsum != 0) {
                        const uint32_t inv = inv_lut[wsum];
                        const uint32_t us = w00 * u00 + w01 * u01 + w10 * u10 + w11 * u11;
                        const uint32_t vs = w00 * v00 + w01 * v01 + w10 * v10 + w11 * v11;
                        u_q4 = static_cast<int>((us * inv + (1u << 17)) >> 18);
                        v_q4 = static_cast<int>((vs * inv + (1u << 17)) >> 18);
                    } else {
                        const int half = 1 << (sw_shift - 1);
                        u_q4 = (sw00 * static_cast<int>(u00) + sw01 * static_cast<int>(u01) +
                                sw10 * static_cast<int>(u10) + sw11 * static_cast<int>(u11) + half) >>
                               sw_shift;
                        v_q4 = (sw00 * static_cast<int>(v00) + sw01 * static_cast<int>(v01) +
                                sw10 * static_cast<int>(v10) + sw11 * static_cast<int>(v11) + half) >>
                               sw_shift;
                    }
                }
            };

            auto bilateral_2 = [&](int luma8, int cx0, int &u_q4, int &v_q4) {
                const uint32_t w00 = static_cast<uint32_t>(fy0) * glut[std::abs(luma8 - ryc0[cx0])];
                const uint32_t w10 = static_cast<uint32_t>(fy1) * glut[std::abs(luma8 - ryc1[cx0])];
                const uint32_t wsum = w00 + w10;
                if constexpr (std::is_same_v<T, uint8_t>) {
                    if (wsum != 0) {
                        const uint32_t inv = inv_lut[wsum];
                        const uint32_t us = w00 * ru0[cx0] + w10 * ru1[cx0];
                        const uint32_t vs = w00 * rv0[cx0] + w10 * rv1[cx0];
                        u_q4 = static_cast<int>((us * inv + (1u << 13)) >> 14);
                        v_q4 = static_cast<int>((vs * inv + (1u << 13)) >> 14);
                    } else {
                        u_q4 = (fy0 * ru0[cx0] + fy1 * ru1[cx0]) << 2;
                        v_q4 = (fy0 * rv0[cx0] + fy1 * rv1[cx0]) << 2;
                    }
                } else {
                    const uint32_t u00 = static_cast<uint32_t>(sample_to_q4(ru0[cx0], shift));
                    const uint32_t u10 = static_cast<uint32_t>(sample_to_q4(ru1[cx0], shift));
                    const uint32_t v00 = static_cast<uint32_t>(sample_to_q4(rv0[cx0], shift));
                    const uint32_t v10 = static_cast<uint32_t>(sample_to_q4(rv1[cx0], shift));
                    if (wsum != 0) {
                        const uint32_t inv = inv_lut[wsum];
                        const uint32_t us = w00 * u00 + w10 * u10;
                        const uint32_t vs = w00 * v00 + w10 * v10;
                        u_q4 = static_cast<int>((us * inv + (1u << 17)) >> 18);
                        v_q4 = static_cast<int>((vs * inv + (1u << 17)) >> 18);
                    } else {
                        u_q4 = (fy0 * static_cast<int>(u00) + fy1 * static_cast<int>(u10) + 2) >> 2;
                        v_q4 = (fy0 * static_cast<int>(v00) + fy1 * static_cast<int>(v10) + 2) >> 2;
                    }
                }
            };

            if (shift_x == 1) {
                if (chroma_left) {
                    const int pairs = width >> 1;
                    const int safe_pairs = std::min(pairs, cw_max);
                    int k_x = 0;
#if ZV_HAVE_SSE2
                    if constexpr (std::is_same_v<T, uint8_t>) {
                        const int simd_limit = std::min(safe_pairs, cw - 8);
                        const __m128i zero = _mm_setzero_si128();
                        const __m128i v_fy0 = _mm_set1_epi16(static_cast<int16_t>(fy0));
                        const __m128i v_fy1 = _mm_set1_epi16(static_cast<int16_t>(fy1));
                        for (; k_x + 3 < simd_limit; k_x += 4) {
                            const __m128i y8 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(row_y + k_x * 2));
                            if (smooth_8px_left_sse2(y8, ryc0, ryc1, k_x)) {
                                const __m128i yv = _mm_slli_epi16(_mm_unpacklo_epi8(y8, zero), 4);
                                const __m128i u0 = _mm_unpacklo_epi8(
                                    _mm_loadl_epi64(reinterpret_cast<const __m128i *>(ru0 + k_x)), zero);
                                const __m128i u1 = _mm_unpacklo_epi8(
                                    _mm_loadl_epi64(reinterpret_cast<const __m128i *>(ru1 + k_x)), zero);
                                const __m128i ue = _mm_slli_epi16(
                                    _mm_add_epi16(_mm_mullo_epi16(u0, v_fy0), _mm_mullo_epi16(u1, v_fy1)), 2);
                                const __m128i uo = _mm_avg_epu16(ue, _mm_srli_si128(ue, 2));
                                const __m128i uv = _mm_unpacklo_epi16(ue, uo);

                                const __m128i v0 = _mm_unpacklo_epi8(
                                    _mm_loadl_epi64(reinterpret_cast<const __m128i *>(rv0 + k_x)), zero);
                                const __m128i v1 = _mm_unpacklo_epi8(
                                    _mm_loadl_epi64(reinterpret_cast<const __m128i *>(rv1 + k_x)), zero);
                                const __m128i ve = _mm_slli_epi16(
                                    _mm_add_epi16(_mm_mullo_epi16(v0, v_fy0), _mm_mullo_epi16(v1, v_fy1)), 2);
                                const __m128i vo = _mm_avg_epu16(ve, _mm_srli_si128(ve, 2));
                                const __m128i vv = _mm_unpacklo_epi16(ve, vo);

                                write_rgba_q4_8px_sse2<FullRange>(dst, yv, uv, vv, sm);
                                dst += 32;
                                continue;
                            }
                            for (int i = 0; i < 4; i++) {
                                const int kx = k_x + i;
                                int u_q4, v_q4;
                                const T raw0 = row_y[kx * 2];
                                bilateral_2(sample_to_u8(raw0, shift), kx, u_q4, v_q4);
                                write_rgba_q4<FullRange>(dst, sample_to_q4(raw0, shift), u_q4, v_q4, k_luma, k_r_cr,
                                                         k_g_cb, k_g_cr, k_b_cb);
                                const T raw1 = row_y[kx * 2 + 1];
                                bilateral_4(sample_to_u8(raw1, shift), kx, kx + 1, fy0, fy0, fy1, fy1, 3, u_q4, v_q4);
                                write_rgba_q4<FullRange>(dst + 4, sample_to_q4(raw1, shift), u_q4, v_q4, k_luma, k_r_cr,
                                                         k_g_cb, k_g_cr, k_b_cb);
                                dst += 8;
                            }
                        }
                    }
#endif
                    for (; k_x < safe_pairs; k_x++) {
                        int u_q4, v_q4;
                        const T raw0 = row_y[k_x * 2];
                        bilateral_2(sample_to_u8(raw0, shift), k_x, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, sample_to_q4(raw0, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                        const T raw1 = row_y[k_x * 2 + 1];
                        bilateral_4(sample_to_u8(raw1, shift), k_x, k_x + 1, fy0, fy0, fy1, fy1, 3, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst + 4, sample_to_q4(raw1, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                        dst += 8;
                    }
                    for (int k_x = safe_pairs; k_x < pairs; k_x++) {
                        const int cx0 = k_x < cw_max ? k_x : cw_max;
                        const int cx1 = k_x + 1 < cw_max ? k_x + 1 : cw_max;
                        int u_q4, v_q4;
                        const T raw0 = row_y[k_x * 2];
                        bilateral_2(sample_to_u8(raw0, shift), cx0, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, sample_to_q4(raw0, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                        const T raw1 = row_y[k_x * 2 + 1];
                        bilateral_4(sample_to_u8(raw1, shift), cx0, cx1, fy0, fy0, fy1, fy1, 3, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst + 4, sample_to_q4(raw1, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                        dst += 8;
                    }
                    if (width & 1) {
                        const int cx0 = pairs < cw_max ? pairs : cw_max;
                        int u_q4, v_q4;
                        const T raw0 = row_y[width - 1];
                        bilateral_2(sample_to_u8(raw0, shift), cx0, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, sample_to_q4(raw0, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                    }
                } else {
                    const int sw0_q1 = fy0, sw0_q3 = fy0 * 3;
                    const int sw1_q1 = fy1, sw1_q3 = fy1 * 3;
                    {
                        int u_q4, v_q4;
                        const T raw0 = row_y[0];
                        bilateral_2(sample_to_u8(raw0, shift), 0, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, sample_to_q4(raw0, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                        dst += 4;
                    }
                    if (width > 1) {
                        const int cx1 = 1 < cw_max ? 1 : cw_max;
                        int u_q4, v_q4;
                        const T raw1 = row_y[1];
                        bilateral_4(sample_to_u8(raw1, shift), 0, cx1, sw0_q3, sw0_q1, sw1_q3, sw1_q1, 4, u_q4, v_q4);
                        write_rgba_q4<FullRange>(dst, sample_to_q4(raw1, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                        dst += 4;
                    }
                    const int pairs = width >> 1;
                    const int safe_pairs = std::min(pairs, cw_max);
                    for (int k_x = 1; k_x < safe_pairs; k_x++) {
                        int u_q4, v_q4;
                        const T raw0 = row_y[k_x * 2];
                        bilateral_4(sample_to_u8(raw0, shift), k_x - 1, k_x, sw0_q1, sw0_q3, sw1_q1, sw1_q3, 4, u_q4,
                                    v_q4);
                        write_rgba_q4<FullRange>(dst, sample_to_q4(raw0, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                        const T raw1 = row_y[k_x * 2 + 1];
                        bilateral_4(sample_to_u8(raw1, shift), k_x, k_x + 1, sw0_q3, sw0_q1, sw1_q3, sw1_q1, 4, u_q4,
                                    v_q4);
                        write_rgba_q4<FullRange>(dst + 4, sample_to_q4(raw1, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                        dst += 8;
                    }
                    for (int k_x = std::max(1, safe_pairs); k_x < pairs; k_x++) {
                        const int cx_prev = (k_x - 1) < cw_max ? (k_x - 1) : cw_max;
                        const int cx_cur = k_x < cw_max ? k_x : cw_max;
                        const int cx_next = (k_x + 1) < cw_max ? (k_x + 1) : cw_max;
                        int u_q4, v_q4;
                        const T raw0 = row_y[k_x * 2];
                        bilateral_4(sample_to_u8(raw0, shift), cx_prev, cx_cur, sw0_q1, sw0_q3, sw1_q1, sw1_q3, 4, u_q4,
                                    v_q4);
                        write_rgba_q4<FullRange>(dst, sample_to_q4(raw0, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                        const T raw1 = row_y[k_x * 2 + 1];
                        bilateral_4(sample_to_u8(raw1, shift), cx_cur, cx_next, sw0_q3, sw0_q1, sw1_q3, sw1_q1, 4, u_q4,
                                    v_q4);
                        write_rgba_q4<FullRange>(dst + 4, sample_to_q4(raw1, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                        dst += 8;
                    }
                    if (width > 2 && (width & 1)) {
                        const int cx_prev = (pairs - 1) < cw_max ? (pairs - 1) : cw_max;
                        const int cx_cur = pairs < cw_max ? pairs : cw_max;
                        int u_q4, v_q4;
                        const T raw0 = row_y[width - 1];
                        bilateral_4(sample_to_u8(raw0, shift), cx_prev, cx_cur, sw0_q1, sw0_q3, sw1_q1, sw1_q3, 4, u_q4,
                                    v_q4);
                        write_rgba_q4<FullRange>(dst, sample_to_q4(raw0, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb,
                                                 k_g_cr, k_b_cb);
                    }
                }
            } else {
                for (int x = 0; x < width; x++) {
                    const int cx0 = clamp_idx(x, cw_max);
                    int u_q4, v_q4;
                    const T raw0 = row_y[x];
                    bilateral_2(sample_to_u8(raw0, shift), cx0, u_q4, v_q4);
                    write_rgba_q4<FullRange>(dst, sample_to_q4(raw0, shift), u_q4, v_q4, k_luma, k_r_cr, k_g_cb, k_g_cr,
                                             k_b_cb);
                    dst += 4;
                }
            }
        }
    };

    const int strip_rows = 32;
    const int num_strips = (height + strip_rows - 1) / strip_rows;
    if (pool && num_strips > 1) {
        pool->run_strips(num_strips, max_threads, [&](int tid, int s) {
            const int y0 = s * strip_rows;
            const int y1 = std::min(height, y0 + strip_rows);
            run_strip(pool->thread_strips[static_cast<size_t>(tid)].yc, y0, y1);
        });
    } else {
        run_strip(scratch.yc, 0, height);
    }
}

/* Fused L2-resident strip pipeline for deblocking (+ optional debanding and chroma smoothing).
 * Each strip computes its own haloed Q4 Y/U/V, deblocks, optionally debands and computes yc, and
 * immediately renders its output RGBA rows in one pass — bit-exact with full-frame execution. */
template <typename T>
void convert_filtered(int width, int height, const uint8_t *y_bytes, int y_stride, const uint8_t *u_bytes, int u_stride,
                      const uint8_t *v_bytes, int v_stride, int shift_x, int shift_y, int shift, const Matrix &k,
                      bool chroma_left, const ZvFilterOptions &opt, zv::ConvertScratch &scratch,
                      zv::ConvertPool *pool, int max_threads, std::vector<uint8_t> &out) {
    const bool smooth_chroma = opt.chroma_smoothing != 0 && (shift_x > 0 || shift_y > 0);
    if (opt.deblocking == ZV_DEBLOCK_OFF) {
        if (k.full_range)
            convert_chroma_only_impl<T, true>(width, height, y_bytes, y_stride, u_bytes, u_stride, v_bytes, v_stride,
                                              shift_x, shift_y, shift, k, chroma_left, scratch, pool, max_threads, out);
        else
            convert_chroma_only_impl<T, false>(width, height, y_bytes, y_stride, u_bytes, u_stride, v_bytes, v_stride,
                                               shift_x, shift_y, shift, k, chroma_left, scratch, pool, max_threads,
                                               out);
        return;
    }

    const int cw = std::max(1, (width + (1 << shift_x) - 1) >> shift_x);
    const int ch = std::max(1, (height + (1 << shift_y) - 1) >> shift_y);
    out.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    uint8_t *const out_data = out.data();
    const bool strong = opt.deblocking == ZV_DEBLOCK_STRONG;

    auto run_strip = [&](std::vector<int16_t> &y_buf, std::vector<int16_t> &y_deb_buf, std::vector<int16_t> &u_buf,
                         std::vector<int16_t> &v_buf, std::vector<uint8_t> &yc_buf, int y0, int y1) {
        /* 1. Determine chroma rows needed for rendering [y0, y1). */
        int cy_out0, cy_out1;
        if (smooth_chroma) {
            cy_out0 = shift_y ? (y0 == 0 ? 0 : clamp_idx((y0 - 1) >> 1, ch - 1)) : clamp_idx(y0, ch - 1);
            cy_out1 = shift_y ? std::min(ch, clamp_idx(((y1 - 1) >> 1) + 1, ch - 1) + 1) : std::min(ch, y1);
        } else {
            cy_out0 = clamp_idx(y0 >> shift_y, ch - 1);
            cy_out1 = std::min(ch, clamp_idx((y1 - 1) >> shift_y, ch - 1) + 1);
        }

        /* 2. Determine luma rows needed after deband (for both rendering and yc). */
        int y_deb0 = y0, y_deb1 = y1;
        if (smooth_chroma) {
            const int yc_y0 = clamp_idx(cy_out0 << shift_y, height - 1);
            const int yc_y1 = std::min(height, clamp_idx(((cy_out1 - 1) << shift_y) + (shift_y ? 1 : 0), height - 1) + 1);
            y_deb0 = std::min(y_deb0, yc_y0);
            y_deb1 = std::max(y_deb1, yc_y1);
        }

        /* 3. Determine luma rows needed after deblocking (adding +/-12 halo for deband_luma). */
        const int y_need0 = strong ? std::max(0, y_deb0 - 12) : y_deb0;
        const int y_need1 = strong ? std::min(height, y_deb1 + 12) : y_deb1;

        /* 4. Expand to cover all 8x8 horizontal deblock seams touching [y_need0, y_need1) and [cy_out0, cy_out1). */
        const int y_buf0 = std::max(0, (y_need0 / 8) * 8 - 4);
        const int y_buf1 = std::min(height, ((y_need1 + 7) / 8) * 8 + 4);
        const int c_buf0 = std::max(0, (cy_out0 / 8) * 8 - 4);
        const int c_buf1 = std::min(ch, ((cy_out1 + 7) / 8) * 8 + 4);

        copy_strip_to_q4<T>(y_bytes, y_stride, width, y_buf0, y_buf1, shift, y_buf);
        copy_strip_to_q4<T>(u_bytes, u_stride, cw, c_buf0, c_buf1, shift, u_buf);
        copy_strip_to_q4<T>(v_bytes, v_stride, cw, c_buf0, c_buf1, shift, v_buf);

        /* 5. Deblock Y, U, V in L2 cache. */
        if (strong) {
            deblock_strip_q4(y_buf.data(), width, height, y_buf0, y_buf1, 26 * 16, 10 * 16, 243, true);
            deblock_strip_q4(u_buf.data(), cw, ch, c_buf0, c_buf1, 20 * 16, 8 * 16, 243, false);
            deblock_strip_q4(v_buf.data(), cw, ch, c_buf0, c_buf1, 20 * 16, 8 * 16, 243, false);
            deband_luma_strip_q4(y_buf.data(), width, height, y_buf0, y_deb0, y_deb1, k.full_range, y_deb_buf);
        } else {
            deblock_strip_q4(y_buf.data(), width, height, y_buf0, y_buf1, 18 * 16, 7 * 16, 179, false);
            deblock_strip_q4(u_buf.data(), cw, ch, c_buf0, c_buf1, 14 * 16, 5 * 16, 192, false);
            deblock_strip_q4(v_buf.data(), cw, ch, c_buf0, c_buf1, 14 * 16, 5 * 16, 192, false);
        }

        const int16_t *const y_final = strong ? y_deb_buf.data() : y_buf.data();
        const int y_final_base = strong ? y_deb0 : y_buf0;

        /* 6. Optional representative luma yc + bilateral chroma upsampling + RGBA output. */
        const uint8_t *yc_ptr = nullptr;
        if (smooth_chroma) {
            compute_yc_strip_from_q4(y_final, y_final_base, width, height, cw, cy_out0, cy_out1, shift_x, shift_y,
                                     chroma_left, yc_buf);
            yc_ptr = yc_buf.data();
        }

        if (k.full_range) {
            if (smooth_chroma)
                render_strip_from_q4<true, true>(width, cw, ch, y0, y1, y_final, y_final_base, u_buf.data(),
                                                 v_buf.data(), c_buf0, yc_ptr, cy_out0, shift_x, shift_y, k,
                                                 chroma_left, out_data);
            else
                render_strip_from_q4<true, false>(width, cw, ch, y0, y1, y_final, y_final_base, u_buf.data(),
                                                  v_buf.data(), c_buf0, nullptr, 0, shift_x, shift_y, k, chroma_left,
                                                  out_data);
        } else {
            if (smooth_chroma)
                render_strip_from_q4<false, true>(width, cw, ch, y0, y1, y_final, y_final_base, u_buf.data(),
                                                  v_buf.data(), c_buf0, yc_ptr, cy_out0, shift_x, shift_y, k,
                                                  chroma_left, out_data);
            else
                render_strip_from_q4<false, false>(width, cw, ch, y0, y1, y_final, y_final_base, u_buf.data(),
                                                   v_buf.data(), c_buf0, nullptr, 0, shift_x, shift_y, k, chroma_left,
                                                   out_data);
        }
    };

    const int num_strips = (height + kStripRows - 1) / kStripRows;
    if (pool && num_strips > 1) {
        pool->run_strips(num_strips, max_threads, [&](int tid, int s) {
            zv::StripBuffers &tb = pool->thread_strips[static_cast<size_t>(tid)];
            const int y0 = s * kStripRows;
            const int y1 = std::min(height, y0 + kStripRows);
            run_strip(tb.y, tb.y_deb, tb.u, tb.v, tb.yc, y0, y1);
        });
    } else {
        run_strip(scratch.y, scratch.y_deb, scratch.u, scratch.v, scratch.yc, 0, height);
    }
}

ZvFilterOptions active_options(const ZvFilterOptions *given) {
    if (given)
        return *given;
    ZvFilterOptions o = {};
    zv_filter_options(&o);
    return o;
}

} // namespace

void zv_set_filter_options(const ZvFilterOptions *options) {
    if (!options) {
        g_chroma_smoothing.store(0, std::memory_order_relaxed);
        g_deblocking.store(ZV_DEBLOCK_OFF, std::memory_order_relaxed);
        return;
    }
    g_chroma_smoothing.store(options->chroma_smoothing ? 1 : 0, std::memory_order_relaxed);
    g_deblocking.store(std::clamp(options->deblocking, static_cast<int>(ZV_DEBLOCK_OFF),
                                  static_cast<int>(ZV_DEBLOCK_COUNT - 1)),
                       std::memory_order_relaxed);
}

void zv_filter_options(ZvFilterOptions *out) {
    if (!out)
        return;
    out->chroma_smoothing = g_chroma_smoothing.load(std::memory_order_relaxed);
    out->deblocking = g_deblocking.load(std::memory_order_relaxed);
}

namespace zv {

void convert_planes_u8(int width, int height, const uint8_t *y_data, int y_stride, const uint8_t *u_data, int u_stride,
                       const uint8_t *v_data, int v_stride, int shift_x, int shift_y, bool full_range, bool hd,
                       bool chroma_left, const ZvFilterOptions *options, ConvertScratch &scratch,
                       std::vector<uint8_t> &out) {
    if (width <= 0 || height <= 0) {
        out.clear();
        return;
    }
    const ZvFilterOptions opt = active_options(options);
    const Matrix &k = select_matrix(hd, full_range);
    int max_threads = 1;
    ConvertPool *pool = get_pool(scratch, width, height, max_threads);
    const bool smooth_chroma = opt.chroma_smoothing != 0 && (shift_x > 0 || shift_y > 0);
    if (!smooth_chroma && opt.deblocking == ZV_DEBLOCK_OFF) {
        convert_nearest<uint8_t>(width, height, y_data, y_stride, u_data, u_stride, v_data, v_stride, shift_x, shift_y,
                                 0, k, pool, max_threads, out);
        return;
    }
    convert_filtered<uint8_t>(width, height, y_data, y_stride, u_data, u_stride, v_data, v_stride, shift_x, shift_y, 0,
                              k, chroma_left, opt, scratch, pool, max_threads, out);
}

void convert_planes_u16(int width, int height, const uint16_t *y_data, int y_stride_bytes, const uint16_t *u_data,
                        int u_stride_bytes, const uint16_t *v_data, int v_stride_bytes, int shift_x, int shift_y,
                        int shift, bool full_range, bool hd, bool chroma_left, const ZvFilterOptions *options,
                        ConvertScratch &scratch, std::vector<uint8_t> &out) {
    if (width <= 0 || height <= 0) {
        out.clear();
        return;
    }
    const ZvFilterOptions opt = active_options(options);
    const Matrix &k = select_matrix(hd, full_range);
    int max_threads = 1;
    ConvertPool *pool = get_pool(scratch, width, height, max_threads);
    const uint8_t *yb = reinterpret_cast<const uint8_t *>(y_data);
    const uint8_t *ub = reinterpret_cast<const uint8_t *>(u_data);
    const uint8_t *vb = reinterpret_cast<const uint8_t *>(v_data);
    const bool smooth_chroma = opt.chroma_smoothing != 0 && (shift_x > 0 || shift_y > 0);
    if (!smooth_chroma && opt.deblocking == ZV_DEBLOCK_OFF) {
        convert_nearest<uint16_t>(width, height, yb, y_stride_bytes, ub, u_stride_bytes, vb, v_stride_bytes, shift_x,
                                  shift_y, shift, k, pool, max_threads, out);
        return;
    }
    convert_filtered<uint16_t>(width, height, yb, y_stride_bytes, ub, u_stride_bytes, vb, v_stride_bytes, shift_x,
                               shift_y, shift, k, chroma_left, opt, scratch, pool, max_threads, out);
}

#ifdef ZOHAR_HAVE_FFMPEG
int convert_avframe(const AVFrame *f, bool probed_replacement, bool mpeg2_default_left, ConvertScratch &scratch,
                    std::vector<uint8_t> &out) {
    int shift_x = 1, shift_y = 1, bits = 8;
    bool full_range = f->color_range == AVCOL_RANGE_JPEG;
    switch (f->format) {
    case AV_PIX_FMT_YUVJ420P: full_range = true; break;
    case AV_PIX_FMT_YUV420P: break;
    case AV_PIX_FMT_YUV422P: shift_y = 0; break;
    case AV_PIX_FMT_YUV444P: shift_x = shift_y = 0; break;
    case AV_PIX_FMT_YUV420P10LE: bits = 10; break;
    case AV_PIX_FMT_YUV422P10LE: shift_y = 0; bits = 10; break;
    case AV_PIX_FMT_YUV444P10LE: shift_x = shift_y = 0; bits = 10; break;
    default:
        zlog_write(zlog_channel("video"), ZLOG_ERROR, "picture format %d is not handled", f->format);
        return Z_ERROR_UNSUPPORTED;
    }
    /* High-definition pictures of a replacement movie use the HD matrix unless the file names a
     * standard-definition one (including FCC, which PS2 MPEG-2 cutscenes often carry). */
    const bool hd = probed_replacement && f->height >= 720 && f->colorspace != AVCOL_SPC_BT470BG &&
                    f->colorspace != AVCOL_SPC_SMPTE170M && f->colorspace != AVCOL_SPC_FCC;
    const bool chroma_left = f->chroma_location == AVCHROMA_LOC_LEFT ||
                             (f->chroma_location == AVCHROMA_LOC_UNSPECIFIED && mpeg2_default_left);
    if (bits == 8) {
        convert_planes_u8(f->width, f->height, f->data[0], f->linesize[0], f->data[1], f->linesize[1], f->data[2],
                          f->linesize[2], shift_x, shift_y, full_range, hd, chroma_left, nullptr, scratch, out);
    } else {
        convert_planes_u16(f->width, f->height, reinterpret_cast<const uint16_t *>(f->data[0]), f->linesize[0],
                           reinterpret_cast<const uint16_t *>(f->data[1]), f->linesize[1],
                           reinterpret_cast<const uint16_t *>(f->data[2]), f->linesize[2], shift_x, shift_y, bits - 8,
                           full_range, hd, chroma_left, nullptr, scratch, out);
    }
    return Z_OK;
}
#endif

} // namespace zv
