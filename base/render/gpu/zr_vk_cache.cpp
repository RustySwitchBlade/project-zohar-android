#include "zr_vk_cache.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <xxhash.h>

#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

/* The linker's names for the function that --wrap=dlsym replaces. */
extern "C" void *__real_dlsym(void *handle, const char *name);
extern "C" void *__wrap_dlsym(void *handle, const char *name);

namespace {

using Clock = std::chrono::steady_clock;

/* While pipelines are being built the file is written this often: a start that is ended halfway keeps most of
 * what it built. */
constexpr auto kSaveEvery = std::chrono::seconds(20);
constexpr auto kLookEvery = std::chrono::seconds(2);
/* What older versions of the shaders left behind stays in the file. From this size on it is begun anew. */
constexpr uint64_t kLargestFile = 192ull << 20;
/* A start with a loaded file counts as a good one once the device has lived this long or ended in order. After so
 * many starts in a row that did not, the file is suspected and thrown away. */
constexpr auto kGoodAfter = std::chrono::seconds(20);
constexpr int kBadStarts = 2;

/* What the driver must have in common with the one that wrote the file. The driver checks its own header in the
 * data too; not every one is known to survive data that is cut short. */
struct FileHeader {
    char magic[8];
    uint32_t vendor, device, driver, api;
    uint8_t uuid[VK_UUID_SIZE];
    uint64_t size, checksum;
};
const char kMagic[8] = {'Z', 'V', 'K', 'C', 'A', 'C', 'H', '1'};

struct Cache {
    VkDevice device = VK_NULL_HANDLE;
    VkPipelineCache handle = VK_NULL_HANDLE;
    PFN_vkGetPipelineCacheData get_data = nullptr;
    PFN_vkDestroyPipelineCache destroy = nullptr;
    FileHeader header = {};
    std::string path;                 /* empty: nothing is written */
    std::atomic<uint64_t> made{0};    /* pipelines built with the cache */
    std::atomic<uint64_t> made_ns{0}; /* the time the driver took for them, summed over the threads */
    uint64_t saved_size = 0;          /* of the data in the file */
    std::thread saver;
    std::mutex mutex;
    std::condition_variable wake, done;
    bool stop = false, marked = false; /* marked: the file is on trial (kGoodAfter) */
    bool good = false;                 /* it has passed: the program left the front or ended in order */
    uint64_t asked = 0, answered = 0;  /* saves asked for with save_soon and save_now */
};

std::mutex g_mutex; /* making and ending a device, and g_name */
std::string g_name = "game";
std::atomic<Cache *> g_cache{nullptr};

std::atomic<PFN_vkGetInstanceProcAddr> g_instance_proc{nullptr};
std::atomic<PFN_vkGetDeviceProcAddr> g_device_proc{nullptr};
std::atomic<VkInstance> g_instance{VK_NULL_HANDLE};
std::atomic<PFN_vkCreateDevice> g_create_device{nullptr};
std::atomic<PFN_vkDestroyDevice> g_destroy_device{nullptr};
std::atomic<PFN_vkCreateGraphicsPipelines> g_graphics{nullptr};
std::atomic<PFN_vkCreateComputePipelines> g_compute{nullptr};

int log_channel() {
    static const int channel = zlog_channel("gpu");
    return channel;
}

/* Holds the number of starts in a row with this file that have not come to a good end yet. */
std::string mark_path(const std::string &path) {
    return path + ".trial";
}

int read_mark(const std::string &path) {
    int starts = 0;
    if (std::FILE *f = std::fopen(mark_path(path).c_str(), "rb")) {
        if (std::fscanf(f, "%d", &starts) != 1)
            starts = 0;
        std::fclose(f);
    }
    return starts;
}

bool write_mark(const std::string &path, int starts) {
    std::FILE *f = std::fopen(mark_path(path).c_str(), "wb");
    if (!f)
        return false;
    std::fprintf(f, "%d", starts);
    return std::fclose(f) == 0;
}

void remove_file(const std::string &path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

/* The file's data when it belongs to this driver and is whole, else nothing. */
std::vector<uint8_t> read_cache(const std::string &path, const FileHeader &wanted) {
    std::vector<uint8_t> data;
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
        return data;
    FileHeader h = {};
    const char *why = nullptr;
    if (std::fread(&h, sizeof(h), 1, f) != 1 || std::memcmp(h.magic, kMagic, sizeof(kMagic)) != 0)
        why = "it is not one of this program";
    else if (h.vendor != wanted.vendor || h.device != wanted.device || h.driver != wanted.driver ||
             h.api != wanted.api || std::memcmp(h.uuid, wanted.uuid, sizeof(h.uuid)) != 0)
        why = "the graphics driver is another one now";
    else if (h.size == 0 || h.size > kLargestFile)
        why = "it has grown too large";
    if (!why) {
        data.resize(static_cast<size_t>(h.size));
        if (std::fread(data.data(), 1, data.size(), f) != data.size() ||
            XXH3_64bits(data.data(), data.size()) != h.checksum)
            why = "it is damaged";
    }
    std::fclose(f);
    if (why) {
        zlog_write(log_channel(), ZLOG_INFO, "saved shaders: the file is thrown away, %s", why);
        data.clear();
        remove_file(path);
    }
    return data;
}

/* Writes what the cache holds, unless the file has it all. False when that failed and is worth another try. On the
 * saver's thread. */
bool save(Cache &c) {
    const auto start = Clock::now();
    std::vector<uint8_t> data;
    VkResult result = VK_INCOMPLETE;
    for (int attempt = 0; attempt < 4 && result == VK_INCOMPLETE; attempt++) {
        size_t size = 0;
        if (c.get_data(c.device, c.handle, &size, nullptr) != VK_SUCCESS || size == 0)
            return false;
        if (size == c.saved_size)
            return true;
        data.resize(size + (size >> 4)); /* others go on building meanwhile */
        size = data.size();
        result = c.get_data(c.device, c.handle, &size, data.data());
        data.resize(size);
    }
    if (result != VK_SUCCESS || data.empty())
        return false;
    if (data.size() > kLargestFile) {
        /* The next start begins a new file, with what it needs and nothing older. */
        remove_file(c.path);
        zlog_write(log_channel(), ZLOG_INFO, "saved shaders: %.1f MiB are too many, the next start begins anew",
                   static_cast<double>(data.size()) / 1048576.0);
        c.saved_size = data.size();
        return true;
    }
    FileHeader h = c.header;
    h.size = data.size();
    h.checksum = XXH3_64bits(data.data(), data.size());
    const std::string next = c.path + ".new";
    std::FILE *f = std::fopen(next.c_str(), "wb");
    bool ok = f != nullptr;
    if (f) {
        ok = std::fwrite(&h, sizeof(h), 1, f) == 1 && std::fwrite(data.data(), 1, data.size(), f) == data.size();
        ok = std::fclose(f) == 0 && ok;
    }
    std::error_code ec;
    if (ok)
        std::filesystem::rename(next, c.path, ec);
    if (!ok || ec) {
        remove_file(next);
        zlog_write(log_channel(), ZLOG_WARN, "saved shaders: %s cannot be written", c.path.c_str());
        return false;
    }
    c.saved_size = data.size();
    zlog_write(log_channel(), ZLOG_INFO, "saved shaders: %.1f MiB written, %.0f ms",
               static_cast<double>(data.size()) / 1048576.0,
               std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    return true;
}

void end_trial(Cache &c) {
    if (!c.marked)
        return;
    c.marked = false;
    remove_file(mark_path(c.path));
}

void saver_main(Cache *c) {
    zp_thread_set_name("shader saver");
    setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 10);
    const auto start = Clock::now();
    auto last = start;
    uint64_t seen = 0;
    std::unique_lock<std::mutex> lock(c->mutex);
    for (;;) {
        c->wake.wait_for(lock, kLookEvery, [c]() { return c->stop || c->asked != c->answered; });
        const bool stop = c->stop;
        const uint64_t asked = c->asked;
        const bool wanted = stop || asked != c->answered;
        const bool good = stop || c->good;
        lock.unlock();
        if (good || Clock::now() - start >= kGoodAfter)
            end_trial(*c);
        const uint64_t made = c->made.load(std::memory_order_relaxed);
        if (made != seen && (wanted || Clock::now() - last >= kSaveEvery)) {
            zlog_write(log_channel(), ZLOG_INFO, "saved shaders: %llu pipelines made so far, %.1f s of the driver's time",
                       static_cast<unsigned long long>(made),
                       static_cast<double>(c->made_ns.load(std::memory_order_relaxed)) / 1e9);
            if (save(*c))
                seen = made;
            last = Clock::now();
        }
        lock.lock();
        c->answered = asked;
        c->done.notify_all();
        if (stop)
            return;
    }
}

/* Makes the cache of a new device. Without one the program runs as it would have. */
void begin(VkPhysicalDevice physical, VkDevice device) {
    const PFN_vkGetInstanceProcAddr instance_proc = g_instance_proc.load();
    const PFN_vkGetDeviceProcAddr device_proc = g_device_proc.load();
    const VkInstance instance = g_instance.load();
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_cache.load() || !instance_proc || !device_proc || !instance)
        return;
    /* ZOHAR_VK_CACHE=0: as without this file, to compare or to find a fault. */
    if (const char *env = std::getenv("ZOHAR_VK_CACHE"); env && !std::strcmp(env, "0"))
        return;
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        instance_proc(instance, "vkGetPhysicalDeviceProperties"));
    const auto create =
        reinterpret_cast<PFN_vkCreatePipelineCache>(device_proc(device, "vkCreatePipelineCache"));
    auto c = std::make_unique<Cache>();
    c->device = device;
    c->get_data = reinterpret_cast<PFN_vkGetPipelineCacheData>(device_proc(device, "vkGetPipelineCacheData"));
    c->destroy = reinterpret_cast<PFN_vkDestroyPipelineCache>(device_proc(device, "vkDestroyPipelineCache"));
    if (!properties || !create || !c->get_data || !c->destroy)
        return;

    VkPhysicalDeviceProperties p = {};
    properties(physical, &p);
    std::memcpy(c->header.magic, kMagic, sizeof(kMagic));
    c->header.vendor = p.vendorID;
    c->header.device = p.deviceID;
    c->header.driver = p.driverVersion;
    c->header.api = p.apiVersion;
    std::memcpy(c->header.uuid, p.pipelineCacheUUID, sizeof(c->header.uuid));

    const auto start = Clock::now();
    std::vector<uint8_t> data;
    char root[1024];
    if (zp_path(ZP_PATH_CACHE, root, sizeof(root)) == Z_OK) {
        const std::string folder = std::string(root) + "shaders";
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        if (!ec) {
            c->path = folder + "/" + g_name + ".vkcache";
            if (read_mark(c->path) >= kBadStarts) {
                zlog_write(log_channel(), ZLOG_WARN,
                           "saved shaders: the program ended early with them %d times in a row; they are thrown away",
                           kBadStarts);
                remove_file(c->path);
                remove_file(mark_path(c->path));
            }
            data = read_cache(c->path, c->header);
            if (data.empty())
                remove_file(mark_path(c->path)); /* it was that of a file that is gone */
        }
    }

    VkPipelineCacheCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    if (!data.empty()) {
        c->marked = write_mark(c->path, read_mark(c->path) + 1);
        info.initialDataSize = data.size();
        info.pInitialData = data.data();
    }
    VkResult result = create(device, &info, nullptr, &c->handle);
    if (result != VK_SUCCESS && !data.empty()) {
        data.clear();
        info.initialDataSize = 0;
        info.pInitialData = nullptr;
        result = create(device, &info, nullptr, &c->handle);
    }
    if (result != VK_SUCCESS || c->handle == VK_NULL_HANDLE) {
        end_trial(*c);
        zlog_write(log_channel(), ZLOG_WARN, "saved shaders: the driver makes no cache (%d)", static_cast<int>(result));
        return;
    }
    c->saved_size = data.size();
    if (data.empty())
        zlog_write(log_channel(), ZLOG_INFO, "saved shaders: none yet for %s, they are compiled and saved",
                   g_name.c_str());
    else
        zlog_write(log_channel(), ZLOG_INFO, "saved shaders: %.1f MiB loaded for %s, %.0f ms",
                   static_cast<double>(data.size()) / 1048576.0, g_name.c_str(),
                   std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    if (!c->path.empty())
        c->saver = std::thread(saver_main, c.get());
    g_cache.store(c.release(), std::memory_order_release);
}

/* Saves and ends the cache of a device that goes. The library builds nothing with it any more. */
void end(VkDevice device) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Cache *c = g_cache.load();
    if (!c || c->device != device)
        return;
    g_cache.store(nullptr);
    if (c->saver.joinable()) {
        {
            std::lock_guard<std::mutex> hold(c->mutex);
            c->stop = true;
        }
        c->wake.notify_all();
        c->saver.join();
    }
    c->destroy(device, c->handle, nullptr);
    delete c;
}

/* The cache for a call of the library that names none. */
Cache *cache_for(VkDevice device, VkPipelineCache given) {
    Cache *c = given == VK_NULL_HANDLE ? g_cache.load(std::memory_order_acquire) : nullptr;
    return c && c->device == device ? c : nullptr;
}

void count(Cache *c, VkResult result, uint32_t pipelines, Clock::time_point start) {
    if (!c || result != VK_SUCCESS)
        return;
    c->made_ns.fetch_add(static_cast<uint64_t>(std::chrono::nanoseconds(Clock::now() - start).count()),
                         std::memory_order_relaxed);
    c->made.fetch_add(pipelines, std::memory_order_relaxed);
}

VKAPI_ATTR VkResult VKAPI_CALL create_graphics(VkDevice device, VkPipelineCache cache, uint32_t n,
                                               const VkGraphicsPipelineCreateInfo *infos,
                                               const VkAllocationCallbacks *allocator, VkPipeline *out) {
    Cache *c = cache_for(device, cache);
    const auto start = Clock::now();
    const VkResult result = g_graphics.load()(device, c ? c->handle : cache, n, infos, allocator, out);
    count(c, result, n, start);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL create_compute(VkDevice device, VkPipelineCache cache, uint32_t n,
                                              const VkComputePipelineCreateInfo *infos,
                                              const VkAllocationCallbacks *allocator, VkPipeline *out) {
    Cache *c = cache_for(device, cache);
    const auto start = Clock::now();
    const VkResult result = g_compute.load()(device, c ? c->handle : cache, n, infos, allocator, out);
    count(c, result, n, start);
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_device(VkDevice device, const VkAllocationCallbacks *allocator) {
    end(device);
    g_destroy_device.load()(device, allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                             const VkAllocationCallbacks *allocator, VkDevice *device) {
    const VkResult result = g_create_device.load()(physical, info, allocator, device);
    if (result == VK_SUCCESS)
        begin(physical, *device);
    return result;
}

PFN_vkVoidFunction as_void(void *function) {
    return reinterpret_cast<PFN_vkVoidFunction>(function);
}

/* Keeps the driver's function in slot and answers with the one of this file. */
template <typename F>
PFN_vkVoidFunction instead(PFN_vkVoidFunction driver, std::atomic<F> &slot, F ours) {
    if (!driver)
        return nullptr;
    slot.store(reinterpret_cast<F>(driver));
    return as_void(reinterpret_cast<void *>(ours));
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice device, const char *name);

/* The functions this file answers for, whichever way they are asked for. */
PFN_vkVoidFunction ours(const char *name, PFN_vkVoidFunction driver) {
    if (!std::strcmp(name, "vkCreateGraphicsPipelines"))
        return instead(driver, g_graphics, &create_graphics);
    if (!std::strcmp(name, "vkCreateComputePipelines"))
        return instead(driver, g_compute, &create_compute);
    if (!std::strcmp(name, "vkDestroyDevice"))
        return instead(driver, g_destroy_device, &destroy_device);
    if (!std::strcmp(name, "vkGetDeviceProcAddr"))
        return instead(driver, g_device_proc, &device_proc);
    return driver;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice device, const char *name) {
    const PFN_vkVoidFunction driver = g_device_proc.load()(device, name);
    return name ? ours(name, driver) : driver;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL instance_proc(VkInstance instance, const char *name) {
    const PFN_vkVoidFunction driver = g_instance_proc.load()(instance, name);
    if (!name)
        return driver;
    if (instance)
        g_instance.store(instance);
    if (!std::strcmp(name, "vkGetInstanceProcAddr"))
        return as_void(reinterpret_cast<void *>(&instance_proc));
    if (!std::strcmp(name, "vkCreateDevice"))
        return instead(driver, g_create_device, &create_device);
    return ours(name, driver);
}

} // namespace

void *__wrap_dlsym(void *handle, const char *name) {
    void *found = __real_dlsym(handle, name);
    if (!found || !name || std::strcmp(name, "vkGetInstanceProcAddr") != 0)
        return found;
    g_instance_proc.store(reinterpret_cast<PFN_vkGetInstanceProcAddr>(found));
    return reinterpret_cast<void *>(&instance_proc);
}

void zr_vk_cache::use(const char *name) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_name = name;
}

void zr_vk_cache::save_soon(bool good) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Cache *c = g_cache.load();
    if (!c || !c->saver.joinable())
        return;
    {
        std::lock_guard<std::mutex> hold(c->mutex);
        c->asked++;
        c->good = c->good || good;
    }
    c->wake.notify_all();
}

void zr_vk_cache::save_now() {
    std::lock_guard<std::mutex> lock(g_mutex);
    Cache *c = g_cache.load();
    if (!c || !c->saver.joinable())
        return;
    std::unique_lock<std::mutex> hold(c->mutex);
    const uint64_t mine = ++c->asked;
    c->good = true;
    c->wake.notify_all();
    c->done.wait_for(hold, std::chrono::seconds(3), [c, mine]() { return c->answered >= mine; });
}
