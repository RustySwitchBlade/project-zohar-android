#include "achievements_module.h"

#include "zohar/zlog.h"

#include <SDL3/SDL.h>

#include <string>

namespace {

#if defined(_WIN32)
const char kFile[] = "zohar-achievements.dll";
#elif defined(__APPLE__)
const char kFile[] = "zohar-achievements.dylib";
#else
const char kFile[] = "zohar-achievements.so";
#endif

AchievementsModule g_module;
bool g_tried = false, g_loaded = false;

} // namespace

const AchievementsModule *achievements_module(int log) {
    if (g_tried)
        return g_loaded ? &g_module : nullptr;
    g_tried = true;
    const char *base = SDL_GetBasePath();
    const std::string path = std::string(base ? base : "") + kFile;
    SDL_SharedObject *library = SDL_LoadObject(path.c_str());
    if (!library) {
        zlog_write(log, ZLOG_WARN, "the module %s cannot be loaded: %s", path.c_str(), SDL_GetError());
        return nullptr;
    }
    AchievementsModule m;
    bool complete = true;
#define ACHIEVEMENTS_MODULE_FIND(name)                                                                                 \
    m.name = reinterpret_cast<decltype(m.name)>(SDL_LoadFunction(library, #name));                                     \
    if (!m.name) {                                                                                                     \
        zlog_write(log, ZLOG_WARN, "the module lacks %s", #name);                                        \
        complete = false;                                                                                              \
    }
    ACHIEVEMENTS_MODULE_FUNCTIONS(ACHIEVEMENTS_MODULE_FIND)
#undef ACHIEVEMENTS_MODULE_FIND
    if (!complete || m.zach_interface_version() != ZACH_INTERFACE_VERSION) {
        if (complete)
            zlog_write(log, ZLOG_WARN, "the module is of another version");
        SDL_UnloadObject(library);
        return nullptr;
    }
    g_module = m;
    g_loaded = true;
    return &g_module;
}
