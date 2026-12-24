#include "zohar/zlog.h"

#include "zohar/zdbg_problems.h"

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace {

constexpr int kMaxChannels = 64;

struct Channel {
    std::string name;
    std::atomic<int> level{ZLOG_INFO};
};

struct SinkEntry {
    int handle;
    ZlogSink sink;
    void *user;
    FILE *owned_file;
};

struct State {
    std::mutex mutex;
    std::atomic<uint64_t (*)(void)> frame_source{nullptr};
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    Channel channels[kMaxChannels];
    std::atomic<int> channel_count{0};
    std::vector<SinkEntry> sinks;
    int next_handle = 1;
    ZdbgAssertHandler assert_handler = nullptr;
    void *assert_user = nullptr;
    std::atomic<uint64_t> assert_counts[3] = {};
};

State &state() {
    static State s;
    return s;
}

const char *level_name(int level) {
    switch (level) {
    case ZLOG_TRACE: return "trace";
    case ZLOG_DEBUG: return "debug";
    case ZLOG_INFO: return "info";
    case ZLOG_WARN: return "warn";
    case ZLOG_ERROR: return "error";
    case ZLOG_OFF: return "off";
    default: return "?";
    }
}

void console_sink(void *, int channel, int level, const char *text) {
#ifdef __ANDROID__
    /* Android shows no terminal: the lines go to the system's log under the tag zohar
     * (adb logcat -s zohar). */
    const int priority = level >= ZLOG_ERROR  ? ANDROID_LOG_ERROR
                         : level == ZLOG_WARN ? ANDROID_LOG_WARN
                         : level == ZLOG_INFO ? ANDROID_LOG_INFO
                                              : ANDROID_LOG_DEBUG;
    __android_log_print(priority, "zohar", "%s: %s", zlog_channel_name(channel), text);
#else
    std::fprintf(level >= ZLOG_WARN ? stderr : stdout, "[%s] %s: %s\n", level_name(level), zlog_channel_name(channel),
                 text);
#endif
}

void file_sink(void *user, int channel, int level, const char *text) {
    FILE *f = static_cast<FILE *>(user);
    std::fprintf(f, "[%s] %s: %s\n", level_name(level), zlog_channel_name(channel), text);
    if (level >= ZLOG_WARN)
        std::fflush(f);
}

/* The run file's lines: "[   12.345 f1234] [warn] channel: text". Called under the state's lock. */
void run_file_sink(void *user, int channel, int level, const char *text) {
    FILE *f = static_cast<FILE *>(user);
    State &s = state();
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - s.start).count();
    uint64_t (*frame)(void) = s.frame_source.load();
    if (frame)
        std::fprintf(f, "[%9.3f f%llu] [%s] %s: %s\n", seconds, static_cast<unsigned long long>(frame()),
                     level_name(level), zlog_channel_name(channel), text);
    else
        std::fprintf(f, "[%9.3f] [%s] %s: %s\n", seconds, level_name(level), zlog_channel_name(channel), text);
#ifdef __ANDROID__
    /* The system can end the program at any time, and a report of a problem reads the file from outside: every
     * line reaches it at once. The run's lines are few, those of the debug level aside. */
    if (level >= ZLOG_INFO)
#else
    if (level >= ZLOG_WARN)
#endif
        std::fflush(f);
}

} // namespace

int zlog_channel(const char *name) {
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    int count = s.channel_count.load();
    for (int i = 0; i < count; i++) {
        if (s.channels[i].name == name)
            return i;
    }
    if (count >= kMaxChannels)
        return 0;
    s.channels[count].name = name;
    s.channels[count].level.store(ZLOG_INFO);
    s.channel_count.store(count + 1);
    return count;
}

const char *zlog_channel_name(int channel) {
    State &s = state();
    if (channel < 0 || channel >= s.channel_count.load())
        return "?";
    return s.channels[channel].name.c_str();
}

void zlog_set_level(int channel, int level) {
    State &s = state();
    if (channel >= 0 && channel < s.channel_count.load())
        s.channels[channel].level.store(level);
}

int zlog_get_level(int channel) {
    State &s = state();
    if (channel < 0 || channel >= s.channel_count.load())
        return ZLOG_OFF;
    return s.channels[channel].level.load();
}

bool zlog_enabled(int channel, int level) {
    return level >= zlog_get_level(channel) && level < ZLOG_OFF;
}

void zlog_write(int channel, int level, const char *format, ...) {
    if (!zlog_enabled(channel, level))
        return;
    char stack_buffer[512];
    va_list args;
    va_start(args, format);
    va_list copy;
    va_copy(copy, args);
    int needed = std::vsnprintf(stack_buffer, sizeof(stack_buffer), format, args);
    va_end(args);
    std::string heap_buffer;
    const char *text = stack_buffer;
    if (needed >= static_cast<int>(sizeof(stack_buffer))) {
        heap_buffer.resize(static_cast<size_t>(needed) + 1);
        std::vsnprintf(heap_buffer.data(), heap_buffer.size(), format, copy);
        text = heap_buffer.c_str();
    }
    va_end(copy);

    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    for (const SinkEntry &entry : s.sinks)
        entry.sink(entry.user, channel, level, text);
}

int zlog_add_sink(ZlogSink sink, void *user) {
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    int handle = s.next_handle++;
    s.sinks.push_back({handle, sink, user, nullptr});
    return handle;
}

void zlog_remove_sink(int handle) {
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    for (size_t i = 0; i < s.sinks.size(); i++) {
        if (s.sinks[i].handle == handle) {
            if (s.sinks[i].owned_file)
                std::fclose(s.sinks[i].owned_file);
            s.sinks.erase(s.sinks.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

int zlog_add_console_sink(void) {
    return zlog_add_sink(console_sink, nullptr);
}

int zlog_add_file_sink(const char *path) {
    FILE *f = std::fopen(path, "w");
    if (!f)
        return Z_ERROR_IO;
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    int handle = s.next_handle++;
    s.sinks.push_back({handle, file_sink, f, f});
    return handle;
}

int zlog_open_run_file(const char *folder, const char *name, int keep_older, char *path_out, size_t size) {
    std::string base = std::string(folder ? folder : "") + (name ? name : "zohar");
    auto numbered = [&](int n) { return n == 0 ? base + ".log" : base + "." + std::to_string(n) + ".log"; };
    if (keep_older < 0)
        keep_older = 0;
    std::remove(numbered(keep_older).c_str());
    for (int n = keep_older; n > 0; n--)
        std::rename(numbered(n - 1).c_str(), numbered(n).c_str());
    std::string path = numbered(0);
    if (path_out && size)
        std::snprintf(path_out, size, "%s", path.c_str());
    FILE *f = std::fopen(path.c_str(), "w");
    if (!f)
        return Z_ERROR_IO;
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    int handle = s.next_handle++;
    s.sinks.push_back({handle, run_file_sink, f, f});
    return handle;
}

void zlog_flush(void) {
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    for (const SinkEntry &entry : s.sinks) {
        if (entry.owned_file)
            std::fflush(entry.owned_file);
    }
}

void zlog_set_frame_source(uint64_t (*frame)(void)) {
    state().frame_source.store(frame);
}

int zlog_channel_count(void) {
    return state().channel_count.load();
}

const char *zlog_level_name(int level) {
    return level_name(level);
}

int zlog_level_from_name(const char *name) {
    for (int level = ZLOG_TRACE; level <= ZLOG_OFF; level++) {
        if (name && !std::strcmp(name, level_name(level)))
            return level;
    }
    return -1;
}

int zlog_apply_levels(const char *text) {
    std::string all = text ? text : "";
    size_t at = 0;
    while (at < all.size()) {
        size_t end = all.find(',', at);
        if (end == std::string::npos)
            end = all.size();
        std::string part = all.substr(at, end - at);
        at = end + 1;
        if (part.empty())
            continue;
        size_t equals = part.find('=');
        int level = equals == std::string::npos ? -1 : zlog_level_from_name(part.c_str() + equals + 1);
        if (equals == 0 || level < 0)
            return Z_ERROR_INVALID_ARGUMENT;
        std::string channel = part.substr(0, equals);
        if (channel == "*") {
            for (int i = 0; i < zlog_channel_count(); i++)
                zlog_set_level(i, level);
        } else {
            zlog_set_level(zlog_channel(channel.c_str()), level);
        }
    }
    return Z_OK;
}

void zdbg_set_assert_handler(ZdbgAssertHandler handler, void *user) {
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.assert_handler = handler;
    s.assert_user = user;
}

uint64_t zdbg_assert_count(int kind) {
    if (kind < 0 || kind > 2)
        return 0;
    return state().assert_counts[kind].load();
}

void zdbg_assert_fail(int kind, const char *file, int line, const char *text) {
    State &s = state();
    if (kind >= 0 && kind <= 2)
        s.assert_counts[kind].fetch_add(1);
    static const int channel = zlog_channel("assert");
    static const char *const kind_names[] = {"invariant", "limit", "original bug"};
    const char *kind_name = (kind >= 0 && kind <= 2) ? kind_names[kind] : "?";
    zlog_write(channel, kind == ZDBG_KIND_INVARIANT ? ZLOG_ERROR : ZLOG_WARN, "%s: %s (%s:%d)", kind_name, text, file,
               line);
    /* The problems hub counts it with the others (zdbg_problems.h). */
    zdbg_problem_from_assert(kind, file, line, text);
    ZdbgAssertHandler handler;
    void *user;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        handler = s.assert_handler;
        user = s.assert_user;
    }
    bool handled = handler ? handler(user, kind, file, line, text) : false;
    /* Only a broken invariant stops the program. Limits and original bugs are reports. */
    if (kind == ZDBG_KIND_INVARIANT && !handled)
        std::abort();
}
