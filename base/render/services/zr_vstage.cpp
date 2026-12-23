/* The vertex stage on the graphics card: the passes, the model arena, the parameters of a frame
 * and the comparison with the processor's stage. See zr_vstage.h. */
#include "zr_vstage.h"

#include "zohar/zlog.h"

#include <algorithm>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <string>
#include <thread>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

extern const char zr_gpu_shader_soft_float[];
extern const char zr_gpu_shader_vstage_integer[];
extern const char zr_gpu_shader_vstage_native[];
extern const char zr_gpu_shader_vstage_vertices[];
extern const char zr_gpu_shader_vstage_triangles[];

namespace zr_vstage {

std::atomic<uint64_t> inherited_state_draws{0};

namespace {

int log_channel() {
    static const int channel = zlog_channel("render.vstage");
    return channel;
}

/* The outputs of the passes of one variant: the device vertices, the flags and the positions
 * after the shape blend and the joints of the vertex pass, the indices and the per item triangle
 * counts of the triangle pass. */
struct Outputs {
    ZrGpuBuffer *vertices = nullptr, *flags = nullptr, *positions = nullptr, *indices = nullptr, *counts = nullptr;
    ZrGpuBuffer *surface = nullptr; /* a ZrGpuSurface per output vertex */
};

/* The comparison counters since the start. */
struct CompareTotals {
    std::mutex mutex;
    ZrVertexStageCompare totals = {};
    int logged = 0; /* differing vertices written to the log so far */
};
CompareTotals compare_state;

/* A float's place among the floats, for distances in units in the last place. */
int64_t float_order(uint32_t bits) {
    return (bits & 0x80000000u) ? -static_cast<int64_t>(bits & 0x7FFFFFFFu) : static_cast<int64_t>(bits);
}

float float_of(uint32_t bits) {
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}

uint32_t bits_of(float v) {
    uint32_t b;
    std::memcpy(&b, &v, 4);
    return b;
}

void grow(ZrGpuDevice *d, ZrGpuBuffer *&b, uint64_t bytes, int uses) {
    if (b && zr_gpu_buffer_size(b) >= bytes)
        return;
    uint64_t size = b ? zr_gpu_buffer_size(b) : 64 * 1024;
    while (size < bytes)
        size *= 2;
    if (b)
        zr_gpu_buffer_destroy(d, b);
    b = zr_gpu_buffer_create_for(d, size, uses);
}

/* Two dimensions of workgroups for a count that may exceed one axis. */
void split_groups(uint64_t groups, uint32_t axis, uint32_t *x, uint32_t *y) {
    if (groups == 0) {
        *x = *y = 0;
        return;
    }
    *x = static_cast<uint32_t>(std::min<uint64_t>(groups, axis));
    *y = static_cast<uint32_t>((groups + *x - 1) / *x);
}

} // namespace

struct Context {
    ZrGpuDevice *gpu = nullptr;
    ZrGpuComputeCaps caps = {};
    std::atomic<int> requested{ZR_VERTEX_STAGE_PRECISE}, active{ZR_VERTEX_STAGE_PRECISE}, card{0}, native{0};
    ZrGpuCompute *vertex_pass[kVariants] = {}, *triangle_pass[kVariants] = {};
    int built[kVariants] = {}; /* 0 not tried, 1 built, -1 failed */

    /* The arena's allocation, for the thread that builds frames: free ranges by offset. */
    std::mutex arena_mutex;
    std::map<uint64_t, uint64_t> free_ranges;
    struct Pending {
        uint64_t offset, words, submitted;
    };
    std::vector<Pending> pending; /* freed while a frame that may read them was being built */
    uint64_t top = 0, live = 0, limit = 0; /* words */

    /* The thread that executes frames. */
    ZrGpuBuffer *arena = nullptr;
    ZrGpuBuffer *params = nullptr;
    Outputs out[kVariants];
    std::vector<uint32_t> words, zeros;
    /* The comparison's read back outputs. */
    std::vector<uint32_t> read_vertices, read_flags, read_indices;
    /* The reads of the triangle counts by frame serial: the ticket and the number of items. */
    std::mutex counts_mutex;
    struct CountRead {
        uint64_t ticket;
        uint32_t items;
    };
    std::map<uint64_t, CountRead> count_reads;
    std::atomic<uint64_t> serials{0};
    /* The frames whose records wait for their counts, oldest first. */
    std::mutex deferred_mutex;
    std::deque<Deferred> deferred;
};

Context *context_create(ZrGpuDevice *gpu) {
    Context *c = new Context();
    c->gpu = gpu;
    zr_gpu_compute_caps(gpu, &c->caps);
    uint64_t binding = std::min(c->caps.max_storage_binding_bytes, c->caps.max_buffer_bytes);
    binding = std::min<uint64_t>(binding, 1ull << 30);
    c->limit = binding / 4;
    return c;
}

void context_destroy(Context *c) {
    if (!c)
        return;
    for (int v = 0; v < kVariants; v++) {
        zr_gpu_compute_destroy(c->gpu, c->vertex_pass[v]);
        zr_gpu_compute_destroy(c->gpu, c->triangle_pass[v]);
        zr_gpu_buffer_destroy(c->gpu, c->out[v].vertices);
        zr_gpu_buffer_destroy(c->gpu, c->out[v].flags);
        zr_gpu_buffer_destroy(c->gpu, c->out[v].positions);
        zr_gpu_buffer_destroy(c->gpu, c->out[v].indices);
        zr_gpu_buffer_destroy(c->gpu, c->out[v].counts);
        zr_gpu_buffer_destroy(c->gpu, c->out[v].surface);
    }
    zr_gpu_buffer_destroy(c->gpu, c->arena);
    zr_gpu_buffer_destroy(c->gpu, c->params);
    delete c;
}

ZrGpuDevice *context_gpu(Context *c) {
    return c->gpu;
}

std::atomic<int> &requested_mode(Context *c) {
    return c->requested;
}

std::atomic<int> &active_mode(Context *c) {
    return c->active;
}

std::atomic<int> &card_state(Context *c) {
    return c->card;
}

std::atomic<int> &compare_native(Context *c) {
    return c->native;
}

bool build(Context *c, int variant) {
    if (c->built[variant] != 0)
        return c->built[variant] > 0;
    c->built[variant] = -1;
    /* Both passes compute with the operations of the variant (the face test is in the triangle
     * pass). */
    std::string operations;
    if (variant == kInteger)
        operations = std::string(zr_gpu_shader_soft_float) + zr_gpu_shader_vstage_integer;
    else
        operations = zr_gpu_shader_vstage_native;
    const std::string vertices = operations + zr_gpu_shader_vstage_vertices;
    const std::string triangles = operations + zr_gpu_shader_vstage_triangles;
    bool parallel = std::thread::hardware_concurrency() > 1;
    if (const char *threads_env = std::getenv("ZOHAR_GPU_WARM_THREADS")) {
        char *end = nullptr;
        const long val = std::strtol(threads_env, &end, 10);
        if (end != threads_env && *end == '\0' && val >= 0)
            parallel = val > 1;
    }
    long long vertex_ms = 0, triangle_ms = 0;
    if (parallel) {
        std::fenv_t caller_fenv;
        std::fegetenv(&caller_fenv);
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
        const unsigned int caller_mxcsr = _mm_getcsr();
#endif
        ZrGpuCompute *tri_built = nullptr;
        std::thread tri_thread([&] {
            std::fesetenv(&caller_fenv);
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
            _mm_setcsr(caller_mxcsr);
#endif
            const auto ts = std::chrono::steady_clock::now();
            tri_built = zr_gpu_compute_create(c->gpu, triangles.c_str(), "triangle_pass");
            triangle_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - ts).count();
        });
        const auto vs = std::chrono::steady_clock::now();
        c->vertex_pass[variant] = zr_gpu_compute_create(c->gpu, vertices.c_str(), "vertex_pass");
        vertex_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - vs).count();
        tri_thread.join();
        c->triangle_pass[variant] = tri_built;
    } else {
        const auto t0 = std::chrono::steady_clock::now();
        c->vertex_pass[variant] = zr_gpu_compute_create(c->gpu, vertices.c_str(), "vertex_pass");
        const auto t1 = std::chrono::steady_clock::now();
        c->triangle_pass[variant] = zr_gpu_compute_create(c->gpu, triangles.c_str(), "triangle_pass");
        const auto t2 = std::chrono::steady_clock::now();
        vertex_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        triangle_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
    }
    zlog_write(log_channel(), ZLOG_INFO,
               "the %s passes of the vertex stage built: vertex pass %lld ms, triangle pass %lld ms",
               variant == kInteger ? "integer" : "native", vertex_ms, triangle_ms);
    if (!c->vertex_pass[variant] || !c->triangle_pass[variant]) {
        zlog_write(log_channel(), ZLOG_WARN, "the %s passes of the vertex stage cannot be built on this device",
                   variant == kInteger ? "integer" : "native");
        return false;
    }
    c->built[variant] = 1;
    return true;
}

namespace {

/* Gives a range back to the free ranges, joined with its neighbours. The arena mutex is held. */
void release_range(Context *c, uint64_t offset, uint64_t words) {
    auto it = c->free_ranges.emplace(offset, words).first;
    auto next = std::next(it);
    if (next != c->free_ranges.end() && it->first + it->second == next->first) {
        it->second += next->second;
        c->free_ranges.erase(next);
    }
    if (it != c->free_ranges.begin()) {
        auto before = std::prev(it);
        if (before->first + before->second == it->first) {
            before->second += it->second;
            c->free_ranges.erase(it);
            it = before;
        }
    }
    if (it->first + it->second == c->top) {
        c->top = it->first;
        c->free_ranges.erase(it);
    }
}

} // namespace

bool arena_alloc(Context *c, uint64_t words, uint64_t *offset, uint64_t submitted) {
    words = (words + 3) & ~3ull; /* 16-byte steps */
    std::lock_guard<std::mutex> lock(c->arena_mutex);
    for (size_t i = 0; i < c->pending.size();) {
        if (submitted > c->pending[i].submitted) {
            release_range(c, c->pending[i].offset, c->pending[i].words);
            c->pending[i] = c->pending.back();
            c->pending.pop_back();
        } else {
            i++;
        }
    }
    for (auto it = c->free_ranges.begin(); it != c->free_ranges.end(); ++it) {
        if (it->second < words)
            continue;
        *offset = it->first;
        uint64_t rest = it->second - words;
        uint64_t start = it->first + words;
        c->free_ranges.erase(it);
        if (rest)
            c->free_ranges[start] = rest;
        c->live += words;
        return true;
    }
    if (c->top + words > c->limit)
        return false;
    *offset = c->top;
    c->top += words;
    c->live += words;
    return true;
}

void arena_free(Context *c, uint64_t offset, uint64_t words, uint64_t submitted) {
    words = (words + 3) & ~3ull;
    std::lock_guard<std::mutex> lock(c->arena_mutex);
    c->live -= words;
    c->pending.push_back({offset, words, submitted});
}

uint64_t arena_live_words(Context *c) {
    std::lock_guard<std::mutex> lock(c->arena_mutex);
    return c->live;
}

uint64_t arena_size_words(Context *c) {
    std::lock_guard<std::mutex> lock(c->arena_mutex);
    return c->top;
}

uint64_t frame_vertex_limit(Context *c) {
    return c->limit * 4 / sizeof(ZrGpuVertex);
}

uint64_t next_serial(Context *c) {
    return c->serials.fetch_add(1) + 1;
}

namespace {

/* Writes the frame's uploads and parameters and records the passes of a variant into out. */
bool record(Context *c, Frame *f, int variant, Outputs &out) {
    ZrGpuDevice *d = c->gpu;
    if (!build(c, variant))
        return false;
    grow(d, out.vertices, (static_cast<uint64_t>(f->vertices) + f->seconds + 1) * sizeof(ZrGpuVertex),
         ZR_GPU_BUFFER_VERTEX);
    grow(d, out.surface, (static_cast<uint64_t>(f->vertices) + f->seconds + 1) * sizeof(ZrGpuSurface),
         ZR_GPU_BUFFER_VERTEX);
    grow(d, out.flags, std::max<uint64_t>(f->vertices, 1) * 4, 0);
    grow(d, out.positions, std::max<uint64_t>(f->vertices, 1) * 12, 0);
    grow(d, out.indices, std::max<uint64_t>(f->triangles, 1) * 12, ZR_GPU_BUFFER_INDEX);
    const uint64_t items = f->items.size() / kItemWords;
    const uint64_t count_bytes = f->count_triangles ? std::max<uint64_t>(items, 1) * kCounterWords * 4 : 16;
    grow(d, out.counts, count_bytes, 0);
    if (!out.vertices || !out.surface || !out.flags || !out.positions || !out.indices || !out.counts || !c->arena ||
        !c->params)
        return false;
    /* The counts start from 0 when triangle counting is enabled. The write lands after the work
     * submitted before, so the read of an earlier frame's counts still sees that frame's. */
    if (f->count_triangles) {
        c->zeros.assign(static_cast<size_t>(std::max<uint64_t>(items, 1) * kCounterWords), 0);
        zr_gpu_buffer_write(d, out.counts, 0, c->zeros.data(), c->zeros.size() * 4);
    }
    ZrGpuBuffer *vertex_buffers[6] = {c->params, c->arena, out.vertices, out.flags, out.positions, out.surface};
    ZrGpuBuffer *triangle_buffers[6] = {c->params, c->arena, out.flags, out.positions, out.indices, out.counts};
    const uint32_t axis = std::max<uint32_t>(c->caps.max_workgroups_per_dimension, 1);
    uint32_t gx = 0, gy = 0;
    split_groups(f->groups.size(), axis, &gx, &gy);
    zr_gpu_compute_record(d, c->vertex_pass[variant], vertex_buffers, 6, gx, gy, 1, 1);
    split_groups((f->vertices + kGroupSize - 1) / kGroupSize, axis, &gx, &gy);
    zr_gpu_compute_record(d, c->triangle_pass[variant], triangle_buffers, 6, gx, gy, 1, 2);
    return true;
}

} // namespace

bool apply_uploads(Context *c, Frame *f) {
    if (!f)
        return false;
    ZrGpuDevice *d = c->gpu;
    /* The arena grows to what the frame's arrays need. What it holds goes along. */
    const uint64_t needed = f->arena_words * 4;
    bool wrote = false;
    if (needed > 0 && (!c->arena || zr_gpu_buffer_size(c->arena) < needed)) {
        uint64_t size = c->arena ? zr_gpu_buffer_size(c->arena) * 2 : 4ull << 20;
        while (size < needed)
            size *= 2;
        size = std::min(size, c->limit * 4);
        ZrGpuBuffer *grown = zr_gpu_buffer_create_for(d, size, 0);
        if (grown && c->arena)
            zr_gpu_buffer_copy_now(d, c->arena, 0, grown, 0, zr_gpu_buffer_size(c->arena));
        zr_gpu_buffer_destroy(d, c->arena);
        c->arena = grown;
        wrote = true;
    }
    if (!c->arena)
        return wrote;
    for (const Upload &u : f->uploads) {
        zr_gpu_buffer_write(d, c->arena, u.offset * 4, u.words.data(), u.words.size() * 4);
        wrote = true;
    }
    return wrote;
}

void execute_before(Context *c, Frame *f) {
    if (!f)
        return;
    apply_uploads(c, f);
    if (!c->arena || f->vertices == 0)
        return;
    ZrGpuDevice *d = c->gpu;

    /* The parameters: the header, the fog and normal tables, the tables of the frame, from the
     * steadiest to the one that changes most, so that a still scene sends the least. The fog
     * values are those convert computes, in the float mode of the thread that submitted the
     * frame, which this thread executes it in. */
    std::vector<uint32_t> &w = c->words;
    w.assign(kHeaderWords + kFogWords + kNormalTableWords, 0);
    for (uint32_t i = 0; i < kFogWords; i++)
        w[kHeaderWords + i] = bits_of(static_cast<float>(i) / 255.0f);
    const float *normal_table = zr_scene_normal_table();
    for (uint32_t i = 0; i < kNormalTableWords; i++)
        w[kHeaderWords + kFogWords + i] = bits_of(normal_table[i]);
    auto table = [&w](const std::vector<uint32_t> &t) {
        uint32_t at = static_cast<uint32_t>(w.size());
        w.insert(w.end(), t.begin(), t.end());
        return at;
    };
    w[kHeadFog] = kHeaderWords;
    w[kHeadNormalTable] = kHeaderWords + kFogWords;
    w[kHeadViews] = table(f->views);
    w[kHeadLights] = table(f->lights);
    w[kHeadMaterials] = table(f->materials);
    w[kHeadItems] = table(f->items);
    w[kHeadItemExtras] = table(f->item_extras);
    w[kHeadRuns] = table(f->runs);
    w[kHeadGroups] = table(f->groups);
    w[kHeadBoneLists] = table(f->bone_lists);
    w[kHeadBones] = table(f->bones);
    w[kHeadPrevious] = table(f->previous);
    w[kHeadPreviousRecords] = table(f->previous_records);
    w[kHeadGroupCount] = static_cast<uint32_t>(f->groups.size());
    w[kHeadVertices] = f->vertices;
    w[kHeadRunCount] = static_cast<uint32_t>(f->runs.size() / kRunWords);
    w[kHeadSeconds] = f->seconds;
    w[kHeadFlags] = (f->no_snap ? 1u : 0u) | (f->count_triangles ? 2u : 0u) | (f->motion ? 4u : 0u);
    w[kHeadJitter] = bits_of(f->jitter[0]);
    w[kHeadJitter + 1] = bits_of(f->jitter[1]);
    grow(d, c->params, w.size() * 4, 0);
    if (!c->params)
        return;
    zr_gpu_buffer_write_changed(d, c->params, 0, w.data(), w.size() * 4);
    if (f->compare) {
        record(c, f, kInteger, c->out[kInteger]);
        if (f->compare_native)
            record(c, f, kNative, c->out[kNative]);
        return;
    }
    if (!record(c, f, f->variant, c->out[0]) || !f->count_triangles || f->serial == 0)
        return;
    /* The per item counts come back without a wait, for the frame's records. */
    const uint64_t items = f->items.size() / kItemWords;
    const uint64_t ticket = items ? zr_gpu_readback_record(d, c->out[0].counts, 0, items * kCounterWords * 4) : 0;
    if (ticket) {
        std::lock_guard<std::mutex> lock(c->counts_mutex);
        /* Reads that were never taken (a frame whose records went elsewhere) are given up. */
        while (c->count_reads.size() >= 16)
            c->count_reads.erase(c->count_reads.begin());
        c->count_reads[f->serial] = {ticket, static_cast<uint32_t>(items)};
    }
}

int take_counts(Context *c, uint64_t serial, std::vector<uint32_t> &counts, bool wait) {
    Context::CountRead read;
    {
        std::lock_guard<std::mutex> lock(c->counts_mutex);
        auto it = c->count_reads.find(serial);
        if (it == c->count_reads.end())
            return -1;
        read = it->second;
    }
    counts.resize(static_cast<size_t>(read.items) * kCounterWords);
    const int result = zr_gpu_readback_take(c->gpu, read.ticket, counts.data(), counts.size() * 4, wait ? 1 : 0);
    if (result == Z_ERROR_BUSY)
        return 0;
    std::lock_guard<std::mutex> lock(c->counts_mutex);
    c->count_reads.erase(serial);
    return result == Z_OK ? 1 : -1;
}

void draw_buffers(Context *c, ZrGpuBuffer **vertices, ZrGpuBuffer **indices) {
    *vertices = c->out[0].vertices;
    *indices = c->out[0].indices;
}

ZrGpuBuffer *surface_buffer(Context *c) {
    return c->out[0].surface;
}

namespace {

void compare_variant(Context *c, Frame *f, Outputs &out, ZrVertexStageDiff (*diffs)[ZR_VSTAGE_VARIANTS],
                     const char *name) {
    ZrGpuDevice *d = c->gpu;
    const uint64_t outputs = static_cast<uint64_t>(f->vertices) + f->seconds;
    c->read_vertices.resize(static_cast<size_t>(outputs) * 8);
    c->read_flags.resize(f->vertices);
    c->read_indices.resize(static_cast<size_t>(f->triangles) * 3);
    if (zr_gpu_buffer_read(d, out.vertices, 0, outputs * 32ull, c->read_vertices.data()) != Z_OK ||
        zr_gpu_buffer_read(d, out.flags, 0, f->vertices * 4ull, c->read_flags.data()) != Z_OK ||
        (f->triangles && zr_gpu_buffer_read(d, out.indices, 0, f->triangles * 12ull, c->read_indices.data()) != Z_OK)) {
        zlog_write(log_channel(), ZLOG_WARN, "the comparison could not read the card's outputs back");
        return;
    }
    const uint32_t runs = static_cast<uint32_t>(f->runs.size() / kRunWords);
    for (uint32_t r = 0; r < runs; r++) {
        const uint32_t *run = &f->runs[static_cast<size_t>(r) * kRunWords];
        const uint32_t n = run[kRunCount], first = run[kRunFirst];
        const uint32_t family = f->run_family[r] < ZR_FAMILY_COUNT ? f->run_family[r] : 0;
        ZrVertexStageDiff &D = diffs[family][f->run_variant[r] < ZR_VSTAGE_VARIANTS ? f->run_variant[r] : 0];
        /* The run's own vertices, then those of its second strip. */
        const uint32_t second = run[kRunSecond];
        for (uint32_t k = 0; k < (second == kNone ? n : 2 * n); k++) {
            const uint32_t i = k < n ? k : k - n;
            const uint32_t v = first + i;
            const uint32_t *g = &c->read_vertices[static_cast<size_t>(k < n ? v : f->vertices + second + i) * 8];
            uint32_t e[8];
            std::memcpy(e, k < n ? &f->expected[v] : &f->expected_second[second + i], 32);
            const bool g_clip = c->read_flags[v] & 1, e_clip = f->expected_flags[v] & 1;
            D.vertices++;
            bool differ = std::memcmp(g, e, 32) != 0 || g_clip != e_clip;
            uint64_t delta[ZR_VSTAGE_FIELDS] = {};
            if (g_clip != e_clip) {
                delta[ZR_VSTAGE_CLIP] = 1;
            } else if (!g_clip) {
                auto scaled_delta = [](uint32_t ga, uint32_t ea, double scale) -> uint64_t {
                    if (ga == ea)
                        return 0;
                    const double a = static_cast<double>(float_of(ga)) * scale;
                    const double b = static_cast<double>(float_of(ea)) * scale;
                    if (!(std::fabs(a) < 1e17 && std::fabs(b) < 1e17))
                        return static_cast<uint64_t>(std::min(std::fabs(a - b), 1e18));
                    return static_cast<uint64_t>(std::llabs(std::llround(a) - std::llround(b)));
                };
                delta[ZR_VSTAGE_X] = scaled_delta(g[0], e[0], 16.0);
                delta[ZR_VSTAGE_Y] = scaled_delta(g[1], e[1], 16.0);
                delta[ZR_VSTAGE_XY] = std::max(delta[ZR_VSTAGE_X], delta[ZR_VSTAGE_Y]);
                delta[ZR_VSTAGE_Z] = scaled_delta(g[2], e[2], 1.0);
                delta[ZR_VSTAGE_Q] = static_cast<uint64_t>(std::llabs(float_order(g[3]) - float_order(e[3])));
                /* s and t in 1/65536 of the texture, rounded up: units in the last place say
                 * little near 0, where most coordinates of a repeated texture lie. */
                for (int k = 0; k < 2; k++) {
                    const double diff = std::fabs(static_cast<double>(float_of(g[4 + k])) -
                                                  static_cast<double>(float_of(e[4 + k])));
                    delta[ZR_VSTAGE_S + k] =
                        g[4 + k] == e[4 + k] ? 0 : static_cast<uint64_t>(std::min(std::ceil(diff * 65536.0), 1e18));
                }
                for (int k = 0; k < 4; k++)
                    delta[ZR_VSTAGE_R + k] = static_cast<uint64_t>(
                        std::abs(static_cast<int>((g[6] >> (k * 8)) & 0xFF) - static_cast<int>((e[6] >> (k * 8)) & 0xFF)));
                delta[ZR_VSTAGE_FOG] = static_cast<uint64_t>(
                    std::llabs(std::llround(static_cast<double>(float_of(g[7])) * 255.0) -
                               std::llround(static_cast<double>(float_of(e[7])) * 255.0)));
            }
            /* The looser bar of the native variant, per field (0: no bar). */
            static const uint64_t kBar[ZR_VSTAGE_FIELDS] = {1, 1, 1, 4, 0, 0, 0, 1, 1, 1, 1, 1, 0};
            for (int k = 0; k < ZR_VSTAGE_FIELDS; k++) {
                if (delta[k]) {
                    D.field_differ[k]++;
                    D.field_max[k] = std::max(D.field_max[k], delta[k]);
                    if (kBar[k] && delta[k] > kBar[k])
                        D.field_over_bar[k]++;
                }
            }
            if (differ) {
                D.differ++;
                std::lock_guard<std::mutex> lock(compare_state.mutex);
                if (compare_state.logged < 8 && std::strcmp(name, "integer") == 0) {
                    compare_state.logged++;
                    zlog_write(log_channel(), ZLOG_WARN,
                               "the %s pass differs at run %u (family %u, variant %u) vertex %u of %u%s: card "
                               "%08x %08x %08x %08x %08x %08x %08x %08x clip %d, processor %08x %08x %08x %08x %08x "
                               "%08x %08x %08x clip %d",
                               name, r, f->run_family[r], f->run_variant[r], i, n, k < n ? "" : " (second strip)", g[0],
                               g[1], g[2], g[3], g[4], g[5], g[6], g[7], g_clip ? 1 : 0, e[0], e[1], e[2], e[3], e[4],
                               e[5], e[6], e[7], e_clip ? 1 : 0);
                }
            }
        }
        /* The triangles: run r's start 2 (r + 1) places before the index of their last vertex. */
        for (uint32_t i = 2; i < n; i++) {
            const uint32_t v = first + i;
            const uint32_t t = v - 2 * (r + 1);
            const uint32_t *tri = &c->read_indices[static_cast<size_t>(t) * 3];
            const bool card_dropped = tri[0] == v && tri[1] == v && tri[2] == v;
            const bool card_right = card_dropped || (tri[0] == v - 2 && tri[1] == v - 1 && tri[2] == v);
            const uint8_t *ef = &f->expected_flags[v - 2];
            const bool cpu_dropped = ((ef[0] | ef[1] | ef[2]) & 1) || (ef[2] & 2);
            D.triangles++;
            if (card_dropped != cpu_dropped || !card_right) {
                D.triangles_differ++;
                if (card_dropped)
                    D.triangles_now_dropped++;
                else
                    D.triangles_now_kept++;
            }
        }
    }
}

} // namespace

void execute_after(Context *c, Frame *f) {
    if (!f || !f->compare || f->vertices == 0)
        return;
    ZrVertexStageCompare local = {};
    compare_variant(c, f, c->out[kInteger], local.integer, "integer");
    if (f->compare_native && c->built[kNative] > 0)
        compare_variant(c, f, c->out[kNative], local.native, "native");
    std::lock_guard<std::mutex> lock(compare_state.mutex);
    ZrVertexStageCompare &t = compare_state.totals;
    t.frames++;
    for (int family = 0; family < ZR_FAMILY_COUNT; family++)
        for (int variant = 0; variant < ZR_VSTAGE_VARIANTS; variant++)
            for (int side = 0; side < 2; side++) {
                ZrVertexStageDiff &to = side ? t.native[family][variant] : t.integer[family][variant];
                const ZrVertexStageDiff &from = side ? local.native[family][variant] : local.integer[family][variant];
                to.vertices += from.vertices;
                to.differ += from.differ;
                for (int k = 0; k < ZR_VSTAGE_FIELDS; k++) {
                    to.field_differ[k] += from.field_differ[k];
                    to.field_max[k] = std::max(to.field_max[k], from.field_max[k]);
                    to.field_over_bar[k] += from.field_over_bar[k];
                }
                to.triangles += from.triangles;
                to.triangles_differ += from.triangles_differ;
                to.triangles_now_kept += from.triangles_now_kept;
                to.triangles_now_dropped += from.triangles_now_dropped;
            }
}

void defer(Context *c, Deferred &&d) {
    std::lock_guard<std::mutex> lock(c->deferred_mutex);
    c->deferred.push_back(std::move(d));
}

void collect(Context *c, std::vector<Deferred> &out, bool wait) {
    std::lock_guard<std::mutex> lock(c->deferred_mutex);
    while (!c->deferred.empty()) {
        Deferred &d = c->deferred.front();
        const int result = take_counts(c, d.serial, d.counts, wait);
        /* The counts come within two frames (the device layer waits for the frame two back), so
         * a frame that waits longer than eight is given up on. */
        if (result == 0 && c->deferred.size() <= 8)
            break;
        d.state = result == 1 ? 1 : -1;
        out.push_back(std::move(d));
        c->deferred.pop_front();
    }
}

bool run_now(Context *c, Frame *f, int variant, std::vector<uint32_t> &vertices, std::vector<uint32_t> &flags,
             std::vector<uint32_t> &indices, std::vector<uint32_t> &counts) {
    f->compare = false;
    f->variant = variant;
    f->serial = 0;
    f->count_triangles = true;
    f->motion = !f->previous_records.empty();
    execute_before(c, f);
    Outputs &out = c->out[0];
    if (!c->vertex_pass[variant] || !out.vertices || !out.flags || !out.indices || !out.counts)
        return false;
    const uint64_t outputs = static_cast<uint64_t>(f->vertices) + f->seconds;
    const uint64_t items = f->items.size() / kItemWords;
    vertices.resize(static_cast<size_t>(outputs) * 8);
    flags.resize(f->vertices);
    indices.resize(static_cast<size_t>(f->triangles) * 3);
    counts.resize(static_cast<size_t>(items) * kCounterWords);
    return zr_gpu_buffer_read(c->gpu, out.vertices, 0, outputs * 32ull, vertices.data()) == Z_OK &&
           zr_gpu_buffer_read(c->gpu, out.flags, 0, f->vertices * 4ull, flags.data()) == Z_OK &&
           (f->triangles == 0 ||
            zr_gpu_buffer_read(c->gpu, out.indices, 0, f->triangles * 12ull, indices.data()) == Z_OK) &&
           (items == 0 || zr_gpu_buffer_read(c->gpu, out.counts, 0, items * kCounterWords * 4, counts.data()) == Z_OK);
}

void compare_totals(ZrVertexStageCompare *out) {
    std::lock_guard<std::mutex> lock(compare_state.mutex);
    *out = compare_state.totals;
}

void compare_reset() {
    std::lock_guard<std::mutex> lock(compare_state.mutex);
    compare_state.totals = ZrVertexStageCompare{};
    compare_state.logged = 0;
}

} // namespace zr_vstage
