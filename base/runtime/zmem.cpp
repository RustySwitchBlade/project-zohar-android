#include "zohar/zmem.h"

#include "zohar/zlog.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ZMEM_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define ZMEM_ASAN 1
#endif
#ifdef ZMEM_ASAN
#include <sanitizer/asan_interface.h>
#define ZMEM_POISON(p, n) ASAN_POISON_MEMORY_REGION(p, n)
#define ZMEM_UNPOISON(p, n) ASAN_UNPOISON_MEMORY_REGION(p, n)
#else
#define ZMEM_POISON(p, n) ((void)(p), (void)(n))
#define ZMEM_UNPOISON(p, n) ((void)(p), (void)(n))
#endif

namespace {

const uint32_t kGranule = 16;
const uint32_t kFirstOffset = 4096; /* offset 0 is the null reference, and the first page is never handed out */
const size_t kCommitStep = 1u << 20;
/* Where the range is asked for: 32 TiB, inside the user space of 64-bit Linux and Windows and
 * above the shadow memory of the address sanitizer. */
const uintptr_t kPreferredBase = static_cast<uintptr_t>(1) << 45;
[[maybe_unused]] const uint8_t kPoisonByte = 0xDD;

/* Under the address sanitizer the allocator makes overruns and late uses inside the range
 * visible. Every block is followed by a poisoned guard of kGuard bytes, only the bytes the
 * caller asked for are addressable (the rounding slack is poisoned too), linear allocations
 * are separated by poisoned gaps of kLinearGuard bytes, and freed blocks stay poisoned in a
 * quarantine of up to kQuarantineBytes before they are reused. */
#ifdef ZMEM_ASAN
const uint32_t kGuard = 32;
const size_t kLinearGuard = 16;
const size_t kQuarantineBytes = 64u << 20;
#else
const uint32_t kGuard = 0;
const size_t kLinearGuard = 0;
#endif

struct Block {
    uint32_t size; /* bytes, a multiple of the granule */
    bool used;
    uint32_t asked; /* the size the caller asked for */
    ZmemScope *scope;
    const char *tag;
    bool held = false; /* freed, waiting in the quarantine, neither used nor free */
};

} // namespace

struct ZmemScope {
    std::string name;
    int kind = 0;
    size_t live = 0, high_water = 0, limit = 0;
    std::set<uint32_t> blocks; /* offsets of the live blocks */
    std::vector<ZmemLinear *> linears;
    bool limit_reported = false;
};

struct ZmemLinear {
    ZmemScope *scope = nullptr;
    const char *tag = nullptr;
    struct Chunk {
        uint8_t *base;
        size_t size, used;
    };
    std::vector<Chunk> chunks;
    size_t initial = 0;
    size_t total_before_last = 0; /* bytes used in the chunks before the last one */
    /* Per-allocator fast lock (strictly ordered below g.mutex) so bump allocations and marks
     * never contend on the global allocator mutex while space fits in the active chunk. */
    mutable std::atomic_flag fast_lock = ATOMIC_FLAG_INIT;
    uint8_t *fast_base = nullptr;
    size_t fast_size = 0;
    size_t fast_used = 0;
};

struct LinearLock {
    std::atomic_flag &flag;
    explicit LinearLock(std::atomic_flag &f) : flag(f) {
        while (flag.test_and_set(std::memory_order_acquire)) {
        }
    }
    ~LinearLock() { flag.clear(std::memory_order_release); }
};

namespace {

struct State {
    std::mutex mutex;
    uint8_t *base = nullptr;
    size_t range = 0;
    size_t committed = 0;
    std::map<uint32_t, Block> blocks;               /* every block, used and free, by offset */
    std::multimap<uint32_t, uint32_t> free_by_size; /* size -> offset */
    std::vector<ZmemScope *> scopes;
    size_t live = 0, high_water = 0;
    uint32_t live_blocks = 0;
    void (*free_hook)(void *, size_t) = nullptr;
#ifdef ZMEM_ASAN
    std::deque<std::pair<uint32_t, uint32_t>> quarantine; /* offset, size, oldest first */
    size_t quarantine_bytes = 0;
#endif
};

State g;

int log_channel() {
    static const int channel = zlog_channel("mem");
    return channel;
}

bool commit_to(size_t end) {
    if (end <= g.committed)
        return true;
    size_t target = std::min(g.range, (end + kCommitStep - 1) / kCommitStep * kCommitStep);
#ifdef _WIN32
    if (!VirtualAlloc(g.base + g.committed, target - g.committed, MEM_COMMIT, PAGE_READWRITE))
        return false;
#else
    if (mprotect(g.base + g.committed, target - g.committed, PROT_READ | PROT_WRITE) != 0)
        return false;
#endif
    /* Fresh pages are zero. Everything not handed out is kept poisoned for the sanitizer. */
    ZMEM_POISON(g.base + g.committed, target - g.committed);
    g.committed = target;
    return true;
}

void free_index_remove(uint32_t offset, uint32_t size) {
    auto range = g.free_by_size.equal_range(size);
    for (auto it = range.first; it != range.second; ++it) {
        if (it->second == offset) {
            g.free_by_size.erase(it);
            return;
        }
    }
}

#if defined(NDEBUG) && !defined(ZMEM_ASAN)
size_t os_page_size() {
    static const size_t page = []() -> size_t {
        size_t sz = 4096;
#ifdef _WIN32
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        if (si.dwPageSize > 0)
            sz = static_cast<size_t>(si.dwPageSize);
#else
        const long r = sysconf(_SC_PAGESIZE);
        if (r > 0)
            sz = static_cast<size_t>(r);
#endif
        if (sz < 4096)
            sz = 4096;
        if ((sz & (sz - 1)) != 0)
            return 0;
        return sz;
    }();
    return page;
}
#endif

void add_free(uint32_t offset, uint32_t size) {
#if defined(NDEBUG) && !defined(ZMEM_ASAN)
    const uint32_t orig_offset = offset;
    const uint32_t orig_size = size;
#endif
    /* Merge with free neighbours. */
    auto next = g.blocks.find(offset + size);
    if (next != g.blocks.end() && !next->second.used && !next->second.held) {
        free_index_remove(next->first, next->second.size);
        size += next->second.size;
        g.blocks.erase(next);
    }
    auto self = g.blocks.lower_bound(offset);
    if (self != g.blocks.begin()) {
        auto prev = std::prev(self);
        if (!prev->second.used && !prev->second.held && prev->first + prev->second.size == offset) {
            free_index_remove(prev->first, prev->second.size);
            offset = prev->first;
            size += prev->second.size;
            g.blocks.erase(prev);
        }
    }
    g.blocks[offset] = {size, false, 0, nullptr, nullptr};
    g.free_by_size.emplace(size, offset);
#if defined(NDEBUG) && !defined(ZMEM_ASAN)
    /* Return newly freed full OS pages in large free runs to the OS without altering the VA
     * mapping, block offsets, or live allocations sharing boundary pages, and without re-advising
     * neighbour pages that were already free. */
    if (g.base && g.committed > 0 && orig_size > 0) {
        const size_t kPage = os_page_size();
        const size_t kMinAdvise = 64u << 10;
        if (kPage != 0) {
            const size_t merged_start = (static_cast<size_t>(offset) + kPage - 1) & ~(kPage - 1);
            const size_t merged_end =
                std::min<size_t>(static_cast<size_t>(offset) + size, g.committed) & ~(kPage - 1);
            if (merged_end > merged_start && merged_end - merged_start >= kMinAdvise) {
                const size_t orig_page_floor = static_cast<size_t>(orig_offset) & ~(kPage - 1);
                const size_t orig_page_ceil =
                    (static_cast<size_t>(orig_offset) + orig_size + kPage - 1) & ~(kPage - 1);
                const size_t advise_start = std::max(merged_start, orig_page_floor);
                const size_t advise_end = std::min(merged_end, orig_page_ceil);
                if (advise_end > advise_start) {
#ifdef _WIN32
                    VirtualAlloc(g.base + advise_start, advise_end - advise_start, MEM_RESET, PAGE_READWRITE);
#elif defined(MADV_FREE)
                    if (madvise(g.base + advise_start, advise_end - advise_start, MADV_FREE) != 0)
                        madvise(g.base + advise_start, advise_end - advise_start, MADV_DONTNEED);
#else
                    madvise(g.base + advise_start, advise_end - advise_start, MADV_DONTNEED);
#endif
                }
            }
        }
    }
#endif
}

#ifdef ZMEM_ASAN
/* Returns quarantined blocks to the free lists, oldest first, until at most keep bytes are held. */
void quarantine_drain(size_t keep) {
    while (g.quarantine_bytes > keep && !g.quarantine.empty()) {
        auto [offset, size] = g.quarantine.front();
        g.quarantine.pop_front();
        g.quarantine_bytes -= size;
        g.blocks.erase(offset);
        add_free(offset, size);
    }
}
#endif

void *alloc_locked(ZmemScope *scope, size_t size, size_t align, const char *tag);

void *alloc_try_locked(ZmemScope *scope, size_t size, size_t align, const char *tag) {
    if (!g.base || !scope)
        return nullptr;
    if (align == 0)
        align = kGranule;
    if (align < kGranule)
        align = kGranule;
    if ((align & (align - 1)) != 0 || align > 4096 || size > g.range)
        return nullptr;
    uint32_t need = static_cast<uint32_t>((std::max<size_t>(size, 1) + kGranule - 1) / kGranule * kGranule) + kGuard;
    /* The smallest free block that can hold the aligned allocation. */
    for (auto it = g.free_by_size.lower_bound(need); it != g.free_by_size.end(); ++it) {
        uint32_t offset = it->second, block_size = it->first;
        uint32_t aligned = static_cast<uint32_t>((static_cast<size_t>(offset) + align - 1) / align * align);
        if (aligned + need > offset + block_size)
            continue;
        if (!commit_to(static_cast<size_t>(aligned) + need))
            return nullptr;
        g.free_by_size.erase(it);
        g.blocks.erase(offset);
        if (aligned > offset)
            add_free(offset, aligned - offset);
        uint32_t tail = offset + block_size - (aligned + need);
        g.blocks[aligned] = {need, true, static_cast<uint32_t>(size), scope, tag};
        if (tail > 0) {
            g.blocks[aligned + need] = {tail, false, 0, nullptr, nullptr};
            g.free_by_size.emplace(tail, aligned + need);
        }
        scope->blocks.insert(aligned);
        scope->live += need - kGuard; /* the figures leave the sanitizer guard out */
        scope->high_water = std::max(scope->high_water, scope->live);
        g.live += need - kGuard;
        g.high_water = std::max(g.high_water, g.live);
        g.live_blocks++;
        if (scope->limit != 0 && scope->live > scope->limit && !scope->limit_reported) {
            scope->limit_reported = true;
            zlog_write(log_channel(), ZLOG_WARN, "scope '%s' holds %zu bytes, above its original limit of %zu",
                       scope->name.c_str(), scope->live, scope->limit);
            zdbg_assert_fail(ZDBG_KIND_LIMIT, __FILE__, __LINE__, scope->name.c_str());
        }
        uint8_t *p = g.base + aligned;
        ZMEM_UNPOISON(p, need);
        std::memset(p, 0, need);
        /* Only the bytes asked for are addressable. */
        ZMEM_POISON(p, need);
        ZMEM_UNPOISON(p, size);
        return p;
    }
    return nullptr;
}

void *alloc_locked(ZmemScope *scope, size_t size, size_t align, const char *tag) {
    void *p = alloc_try_locked(scope, size, align, tag);
#ifdef ZMEM_ASAN
    if (!p && g.base && scope && !g.quarantine.empty()) {
        quarantine_drain(0);
        p = alloc_try_locked(scope, size, align, tag);
    }
#endif
    if (p || !g.base || !scope)
        return p;
    zlog_write(log_channel(), ZLOG_ERROR, "the game range is full: %zu bytes asked for '%s'", size, tag ? tag : "");
    return nullptr;
}

void free_block_locked(uint32_t offset) {
    auto it = g.blocks.find(offset);
    if (it == g.blocks.end() || !it->second.used)
        return;
    Block block = it->second;
    if (g.free_hook)
        g.free_hook(g.base + offset, block.asked);
    block.scope->blocks.erase(offset);
    block.scope->live -= block.size - kGuard;
    g.live -= block.size - kGuard;
    g.live_blocks--;
#if !defined(NDEBUG) || defined(ZMEM_ASAN)
    ZMEM_UNPOISON(g.base + offset, block.size);
    std::memset(g.base + offset, kPoisonByte, block.size);
#endif
    ZMEM_POISON(g.base + offset, block.size);
    g.blocks.erase(it);
#ifdef ZMEM_ASAN
    g.blocks[offset] = {block.size, false, block.asked, nullptr, block.tag, true};
    g.quarantine.emplace_back(offset, block.size);
    g.quarantine_bytes += block.size;
    quarantine_drain(kQuarantineBytes);
#else
    add_free(offset, block.size);
#endif
}

/* The used block that contains the offset, or end(). */
std::map<uint32_t, Block>::iterator block_containing(uint32_t offset) {
    auto it = g.blocks.upper_bound(offset);
    if (it == g.blocks.begin())
        return g.blocks.end();
    --it;
    if (!it->second.used || offset >= it->first + it->second.size)
        return g.blocks.end();
    return it;
}

#ifdef ZMEM_ASAN
/* Adds to a sanitizer report about an address inside the range which allocation it
 * belongs to, because the sanitizer itself only knows that the bytes are poisoned. */
void describe_report(const char *report) {
    const char *at = std::strstr(report, " on address 0x");
    if (!at || !g.base)
        return;
    uintptr_t address = static_cast<uintptr_t>(std::strtoull(at + 12, nullptr, 16));
    uintptr_t base = reinterpret_cast<uintptr_t>(g.base);
    if (address < base || address >= base + g.range)
        return;
    std::unique_lock<std::mutex> lock(g.mutex, std::try_to_lock);
    if (!lock.owns_lock())
        return;
    uint32_t offset = static_cast<uint32_t>(address - base);
    auto it = g.blocks.upper_bound(offset);
    if (it == g.blocks.begin())
        return;
    --it;
    const Block &b = it->second;
    const char *state = b.used ? "live" : b.held ? "freed (in the quarantine)" : "free";
    uint32_t into = offset - it->first;
    if (!b.used && !b.held) {
        std::fprintf(stderr, "zmem: 0x%llx is in free memory of the game range, %u bytes into a free run of %u\n",
                     static_cast<unsigned long long>(address), into, b.size);
        return;
    }
    std::fprintf(stderr, "zmem: 0x%llx is %u bytes into the %s block '%s' of %u bytes asked (%s)\n",
                 static_cast<unsigned long long>(address), into, state, b.tag ? b.tag : "", b.asked,
                 into >= b.asked ? "behind its end" : "inside it");
}

struct ReportHook {
    ReportHook() { __asan_set_error_report_callback(describe_report); }
} report_hook;
#endif

} // namespace

int zmem_reserve(size_t range_size) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (g.base)
        return Z_ERROR_BUSY;
    /* References are 32 bits wide; rounded to kCommitStep the range must still stay below 2^32. */
    const size_t max_range = (static_cast<size_t>(1) << 32) - kCommitStep;
    if (range_size < kCommitStep || range_size > max_range)
        return Z_ERROR_INVALID_ARGUMENT;
    range_size = (range_size + kCommitStep - 1) / kCommitStep * kCommitStep;
    /* The range is asked for at the same address in every run. Game records keep addresses of
     * the range, and a record that a later one reuses without clearing keeps parts of them in
     * bytes the later one leaves alone, so a replay leaves the same bytes in the range only when
     * the range lies at the same place. When that address is taken, the system chooses one. */
    void *const preferred = reinterpret_cast<void *>(kPreferredBase);
#ifdef _WIN32
    void *p = VirtualAlloc(preferred, range_size, MEM_RESERVE, PAGE_NOACCESS);
    if (!p)
        p = VirtualAlloc(nullptr, range_size, MEM_RESERVE, PAGE_NOACCESS);
    if (!p)
        return Z_ERROR_OUT_OF_MEMORY;
#else
    /* Without a fixed flag the address is a hint: the system takes it when it is free. */
    void *p = mmap(preferred, range_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        return Z_ERROR_OUT_OF_MEMORY;
#endif
    g.base = static_cast<uint8_t *>(p);
    g.range = range_size;
    g.committed = 0;
    g.blocks.clear();
    g.free_by_size.clear();
    g.live = g.high_water = 0;
    g.live_blocks = 0;
    uint32_t free_size = static_cast<uint32_t>(range_size - kFirstOffset);
    g.blocks[kFirstOffset] = {free_size, false, 0, nullptr, nullptr};
    g.free_by_size.emplace(free_size, kFirstOffset);
    return Z_OK;
}

void zmem_release(void) {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (!g.base)
        return;
    for (ZmemScope *scope : g.scopes) {
        for (ZmemLinear *l : scope->linears)
            delete l;
        delete scope;
    }
    g.scopes.clear();
#ifdef ZMEM_ASAN
    g.quarantine.clear();
    g.quarantine_bytes = 0;
#endif
    ZMEM_UNPOISON(g.base, g.committed);
#ifdef _WIN32
    VirtualFree(g.base, 0, MEM_RELEASE);
#else
    munmap(g.base, g.range);
#endif
    g.base = nullptr;
    g.range = g.committed = 0;
    g.blocks.clear();
    g.free_by_size.clear();
    g.live = g.high_water = 0;
    g.live_blocks = 0;
}

void *zmem_range_base(void) {
    return g.base;
}

size_t zmem_range_size(void) {
    return g.range;
}

ZmemScope *zmem_scope_open(ZmemScopeKind kind, const char *name) {
    std::lock_guard<std::mutex> lock(g.mutex);
    ZmemScope *scope = new ZmemScope();
    scope->kind = kind;
    scope->name = name ? name : "";
    g.scopes.push_back(scope);
    return scope;
}

void zmem_scope_close(ZmemScope *scope) {
    if (!scope)
        return;
    std::lock_guard<std::mutex> lock(g.mutex);
    for (ZmemLinear *l : scope->linears)
        delete l;
    scope->linears.clear();
    while (!scope->blocks.empty())
        free_block_locked(*scope->blocks.begin());
    g.scopes.erase(std::remove(g.scopes.begin(), g.scopes.end(), scope), g.scopes.end());
    delete scope;
}

void zmem_scope_set_limit(ZmemScope *scope, size_t bytes) {
    std::lock_guard<std::mutex> lock(g.mutex);
    scope->limit = bytes;
    scope->limit_reported = false;
}

void *zmem_alloc(ZmemScope *scope, size_t size, size_t align, const char *tag) {
    std::lock_guard<std::mutex> lock(g.mutex);
    return alloc_locked(scope, size, align, tag);
}

void zmem_free(void *p) {
    if (!p)
        return;
    std::lock_guard<std::mutex> lock(g.mutex);
    uint8_t *byte = static_cast<uint8_t *>(p);
    if (byte < g.base || byte >= g.base + g.range) {
        zdbg_assert_fail(ZDBG_KIND_INVARIANT, __FILE__, __LINE__, "zmem_free of a pointer outside the game range");
        return;
    }
    uint32_t offset = static_cast<uint32_t>(byte - g.base);
    auto it = g.blocks.find(offset);
    if (it == g.blocks.end() || !it->second.used) {
        zdbg_assert_fail(ZDBG_KIND_INVARIANT, __FILE__, __LINE__,
                         "zmem_free of a pointer that is not a live allocation");
        return;
    }
    free_block_locked(offset);
}

ZmemLinear *zmem_linear_create(ZmemScope *scope, size_t initial, const char *tag) {
    std::lock_guard<std::mutex> lock(g.mutex);
    ZmemLinear *l = new ZmemLinear();
    l->scope = scope;
    l->tag = tag;
    l->initial = std::max<size_t>(initial, 4096);
    scope->linears.push_back(l);
    return l;
}

void *zmem_linear_alloc(ZmemLinear *l, size_t size, size_t align) {
    if (align == 0)
        align = kGranule;
    if ((align & (align - 1)) != 0 || align > 4096)
        return nullptr;
    /* Fast bump path without touching global g.mutex when space fits in the current chunk. */
    {
        LinearLock fast(l->fast_lock);
        if (l->fast_base) {
            const uintptr_t start = (reinterpret_cast<uintptr_t>(l->fast_base) + l->fast_used + align - 1) & ~(align - 1);
            const size_t offset = start - reinterpret_cast<uintptr_t>(l->fast_base);
            if (size <= l->fast_size && kLinearGuard <= l->fast_size - size &&
                offset <= l->fast_size - size - kLinearGuard) {
                l->fast_used = offset + size + kLinearGuard;
                ZMEM_UNPOISON(l->fast_base + offset, size);
                return l->fast_base + offset;
            }
        }
    }
    /* Slow path: acquire g.mutex then l->fast_lock (consistent lock order) to grow a chunk. */
    std::lock_guard<std::mutex> lock(g.mutex);
    LinearLock fast(l->fast_lock);
    if (!l->chunks.empty()) {
        ZmemLinear::Chunk &chunk = l->chunks.back();
        chunk.used = l->fast_used;
        const uintptr_t start = (reinterpret_cast<uintptr_t>(chunk.base) + chunk.used + align - 1) & ~(align - 1);
        const size_t offset = start - reinterpret_cast<uintptr_t>(chunk.base);
        if (size <= chunk.size && kLinearGuard <= chunk.size - size && offset <= chunk.size - size - kLinearGuard) {
            chunk.used = offset + size + kLinearGuard;
            l->fast_used = chunk.used;
            ZMEM_UNPOISON(chunk.base + offset, size);
            return chunk.base + offset;
        }
    }
    /* A new chunk. Earlier chunks stay where they are, so pointers into them stay valid. */
    size_t chunk_size = std::max(l->initial, size + align + kLinearGuard);
    if (!l->chunks.empty())
        chunk_size = std::max(chunk_size, l->chunks.back().size * 2);
    uint8_t *base = static_cast<uint8_t *>(alloc_locked(l->scope, chunk_size, 4096, l->tag));
    if (!base)
        return nullptr;
    if (!l->chunks.empty())
        l->total_before_last += l->chunks.back().used;
    l->chunks.push_back({base, chunk_size, 0});
    ZmemLinear::Chunk &chunk = l->chunks.back();
    uintptr_t start = (reinterpret_cast<uintptr_t>(chunk.base) + align - 1) & ~(align - 1);
    size_t offset = start - reinterpret_cast<uintptr_t>(chunk.base);
    chunk.used = offset + size + kLinearGuard;
    /* The unused part of a chunk stays poisoned until it is handed out. */
    ZMEM_POISON(chunk.base, chunk_size);
    ZMEM_UNPOISON(chunk.base + offset, size);
    l->fast_base = chunk.base;
    l->fast_size = chunk.size;
    l->fast_used = chunk.used;
    return chunk.base + offset;
}

size_t zmem_linear_mark(const ZmemLinear *l) {
    LinearLock fast(l->fast_lock);
    return l->fast_base ? l->total_before_last + l->fast_used : 0;
}

void zmem_linear_reset(ZmemLinear *l, size_t mark) {
    std::lock_guard<std::mutex> lock(g.mutex);
    LinearLock fast(l->fast_lock);
    if (!l->chunks.empty())
        l->chunks.back().used = l->fast_used;
    auto sync_fast = [&]() {
        if (l->chunks.empty()) {
            l->fast_base = nullptr;
            l->fast_size = 0;
            l->fast_used = 0;
        } else {
            l->fast_base = l->chunks.back().base;
            l->fast_size = l->chunks.back().size;
            l->fast_used = l->chunks.back().used;
        }
    };
    /* A reset to the start of an allocator that outgrew its first chunk gives every chunk back and
     * takes one chunk of the whole size at the next allocation, so that memory filled again and again
     * (the records of each frame) does not take, clear and free a chunk on every round. */
    if (mark == 0 && l->chunks.size() > 1) {
        const size_t total = l->total_before_last + l->chunks.back().used;
        for (const ZmemLinear::Chunk &chunk : l->chunks)
            free_block_locked(static_cast<uint32_t>(chunk.base - g.base));
        l->chunks.clear();
        l->total_before_last = 0;
        while (l->initial < total)
            l->initial *= 2;
        sync_fast();
        return;
    }
    /* Drop whole chunks that start at or after the mark, then cut the chunk that holds it. */
    while (!l->chunks.empty()) {
        ZmemLinear::Chunk &chunk = l->chunks.back();
        size_t chunk_start = l->total_before_last;
        if (mark > chunk_start || (mark == chunk_start && l->chunks.size() == 1)) {
            size_t keep = std::min(mark - chunk_start, chunk.used);
            /* The released part is zero again for its next use, and poisoned until then. */
            ZMEM_UNPOISON(chunk.base + keep, chunk.used - keep);
            std::memset(chunk.base + keep, 0, chunk.used - keep);
            ZMEM_POISON(chunk.base + keep, chunk.used - keep);
            chunk.used = keep;
            sync_fast();
            return;
        }
        free_block_locked(static_cast<uint32_t>(chunk.base - g.base));
        l->chunks.pop_back();
        l->total_before_last -= l->chunks.empty() ? 0 : l->chunks.back().used;
    }
    l->total_before_last = 0;
    sync_fast();
}

size_t zmem_block_size(const void *p) {
    std::lock_guard<std::mutex> lock(g.mutex);
    const uint8_t *byte = static_cast<const uint8_t *>(p);
    if (!g.base || byte < g.base || byte >= g.base + g.range)
        return 0;
    auto it = block_containing(static_cast<uint32_t>(byte - g.base));
    return it == g.blocks.end() ? 0 : it->second.asked;
}

void *zmem_block_base(const void *p) {
    std::lock_guard<std::mutex> lock(g.mutex);
    const uint8_t *byte = static_cast<const uint8_t *>(p);
    if (!g.base || byte < g.base || byte >= g.base + g.range)
        return nullptr;
    auto it = block_containing(static_cast<uint32_t>(byte - g.base));
    return it == g.blocks.end() ? nullptr : g.base + it->first;
}

void zmem_set_free_hook(void (*hook)(void *base, size_t size)) {
    std::lock_guard<std::mutex> lock(g.mutex);
    g.free_hook = hook;
}

void zmem_info(ZmemInfo *out) {
    std::lock_guard<std::mutex> lock(g.mutex);
    out->range_bytes = g.range;
    out->committed_bytes = g.committed;
    out->live_bytes = g.live;
    out->high_water_bytes = g.high_water;
    out->live_blocks = g.live_blocks;
    out->scope_count = static_cast<uint32_t>(g.scopes.size());
}

int zmem_scope_list(ZmemScopeInfo *out, int max) {
    std::lock_guard<std::mutex> lock(g.mutex);
    int count = 0;
    for (ZmemScope *scope : g.scopes) {
        if (count < max) {
            out[count].name = scope->name.c_str();
            out[count].kind = scope->kind;
            out[count].live_bytes = scope->live;
            out[count].high_water_bytes = scope->high_water;
            out[count].limit_bytes = scope->limit;
            out[count].live_blocks = static_cast<uint32_t>(scope->blocks.size());
        }
        count++;
    }
    return count;
}

zref zref_from_ptr(const void *p) {
    if (!p)
        return 0;
    const uint8_t *byte = static_cast<const uint8_t *>(p);
    if (byte < g.base || byte >= g.base + g.range) {
        zdbg_assert_fail(ZDBG_KIND_INVARIANT, __FILE__, __LINE__,
                         "a pointer outside the game range cannot become a reference");
        return 0;
    }
    return static_cast<zref>(byte - g.base);
}

void *zref_to_ptr(zref r) {
    return r == 0 ? nullptr : g.base + r;
}
