/* Parallel execution with deterministic ordered emission, shared by the games' converters. */
#ifndef ZOHAR_ZGC_PARALLEL_H
#define ZOHAR_ZGC_PARALLEL_H

#include "zohar/zbase.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <functional>
#include <thread>
#include <vector>

namespace zgc {

/* Resolves the worker thread count from an option (0 means one per hardware thread, clamped to 1..64). */
inline unsigned worker_threads(unsigned requested) {
    unsigned threads = requested ? requested : std::thread::hardware_concurrency();
    return std::max(1u, std::min(threads, 64u));
}

/* Runs work(i) for every i below count on several threads, and emit(i) on the calling
 * thread in the order of i. The work is done in batches, so that only the results of one
 * batch are in memory at a time. emit returns a ZError and stops the run when it is not
 * Z_OK. */
template <typename Work, typename Emit>
int run_ordered(size_t count, unsigned threads, const std::function<bool()> &stop_requested, Work work, Emit emit) {
    threads = std::max(1u, threads);
    const size_t batch = std::max<size_t>(1, static_cast<size_t>(threads) * 4);
    for (size_t start = 0; start < count; start += batch) {
        if (stop_requested && stop_requested())
            return Z_ERROR_BUSY;
        const size_t end = std::min(count, start + batch);
        std::atomic<size_t> next{start};
        auto loop = [&]() {
            for (size_t i = next.fetch_add(1); i < end; i = next.fetch_add(1))
                work(i);
        };
        std::vector<std::thread> pool;
        for (size_t t = 1; t < threads && t < end - start; t++)
            pool.emplace_back(loop);
        loop();
        for (std::thread &t : pool)
            t.join();
        for (size_t i = start; i < end; i++) {
            int result = emit(i);
            if (result != Z_OK)
                return result;
        }
    }
    return Z_OK;
}

} // namespace zgc

#endif
