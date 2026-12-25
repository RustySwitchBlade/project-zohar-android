#include "zohar/zp.h"
#include "zp_perf_hint.h"

#include "zohar/zlog.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#else
#include <sys/resource.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#if defined(__linux__)
#include <cstdlib>
#include <pthread.h>
#endif
#if defined(__ANDROID__)
#include <jni.h>
#endif

struct ZpWindow {
    SDL_Window *window = nullptr;
#if defined(SDL_PLATFORM_MACOS)
    SDL_MetalView metal_view = nullptr;
#endif
    int mode = ZP_WINDOWED;
    int windowed_width = 0, windowed_height = 0;
    bool windowed_placed = false; /* windowed_x and windowed_y hold a place */
    int windowed_x = 0, windowed_y = 0;
};

namespace {

struct State {
    bool started = false;
    bool portable = false;
    std::string app_name = "zohar";
    std::string data_root;
    SDL_Event last_event;
    /* zp_set_window_hold_callback: what is called, and whether a hold has begun and not ended */
    ZpWindowHoldFn hold_fn = nullptr;
    void *hold_user = nullptr;
    bool held = false;
    /* zp_set_window_redraw_callback */
    ZpWindowRedrawFn redraw_fn = nullptr;
    void *redraw_user = nullptr;
    SDL_WindowID redraw_window = 0;
    bool redrawing = false;
    SDL_Cursor *cursors[3] = {};
    int cursor = ZP_CURSOR_DEFAULT;
    std::map<SDL_JoystickID, int> pad_player_index;
    /* zp_set_surface_callback */
    ZpSurfaceFn surface_fn = nullptr;
    void *surface_user = nullptr;
};

State g;

/* Sees the library's notice that the program leaves the front or is back there, as it is made: the
 * library holds the thread once the first is queued, so the surface is let go of from in here. */
bool SDLCALL surface_watch(void *, SDL_Event *e) {
    if (!g.surface_fn || (e->type != SDL_EVENT_DID_ENTER_BACKGROUND && e->type != SDL_EVENT_DID_ENTER_FOREGROUND))
        return true;
    g.surface_fn(g.surface_user, e->type == SDL_EVENT_DID_ENTER_FOREGROUND);
    return true;
}

/* Sees the library's events as they are made, also inside the system's loop, where the program cannot
 * poll them. The library sends an exposure with data1 set for each turn of its timer in that loop. */
bool SDLCALL redraw_watch(void *, SDL_Event *e) {
    const bool wanted = e->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
                        (e->type == SDL_EVENT_WINDOW_EXPOSED && e->window.data1 == 1);
    if (!wanted || !g.redraw_fn || g.redrawing || e->window.windowID != g.redraw_window || !SDL_IsMainThread())
        return true;
    g.redrawing = true;
    g.redraw_fn(g.redraw_user);
    g.redrawing = false;
    return true;
}

/* The thread of the window is back in the program's own code: a hold of the system's loop, if
 * one began, is over. */
void end_window_hold() {
    if (!g.held)
        return;
    g.held = false;
    if (g.hold_fn)
        g.hold_fn(g.hold_user, false);
}

#ifdef _WIN32
/* Windows runs a loop of its own inside the platform library's event pump while the user moves or
 * resizes the window by its frame, or has its system menu open. The library hands the message that
 * begins it to this hook, from inside that loop, before anything else of the loop happens. */
bool SDLCALL window_message_hook(void *, MSG *msg) {
    if ((msg->message == WM_ENTERSIZEMOVE || msg->message == WM_ENTERMENULOOP) && !g.held) {
        g.held = true;
        if (g.hold_fn)
            g.hold_fn(g.hold_user, true);
    }
    return true;
}
#endif

int log_channel() {
    static const int channel = zlog_channel("platform");
    return channel;
}

/* The key of an event as the program knows it. On Android the system's back gesture or button comes
 * as a key of its own: it stands for Escape, which opens and closes the settings over the game and
 * leaves a screen of the launcher, on a device without a keyboard. */
int key_scancode(SDL_Scancode code) {
#if defined(__ANDROID__)
    if (code == SDL_SCANCODE_AC_BACK)
        return static_cast<int>(SDL_SCANCODE_ESCAPE);
#endif
    return static_cast<int>(code);
}

#if defined(__ANDROID__)
/* Android: the program is a library inside the application's package, and its own files (the
 * project packs, the interface language files, the launcher's documents and fonts) are assets of the
 * package, which only the system's asset reader opens. The program reads its files by path, so they
 * are written once to the folder program/ of the application's private storage, and again whenever
 * the package brings another list of them (zohar/manifest.txt, whose first line names the build). */
std::string android_load_text(const char *path) {
    std::string text;
    size_t size = 0;
    if (void *data = SDL_LoadFile(path, &size)) {
        text.assign(static_cast<const char *>(data), size);
        SDL_free(data);
    }
    return text;
}

void android_unpack_program_files(const std::string &dir) {
    const std::string wanted = android_load_text("zohar/manifest.txt");
    if (wanted.empty()) {
        zlog_write(log_channel(), ZLOG_WARN, "the package has no zohar/manifest.txt: the program's own files are missing");
        return;
    }
    if (android_load_text((dir + "manifest.txt").c_str()) == wanted)
        return;
    int written = 0, failed = 0;
    size_t line_start = wanted.find('\n');
    while (line_start != std::string::npos && line_start + 1 < wanted.size()) {
        line_start++;
        size_t line_end = wanted.find('\n', line_start);
        if (line_end == std::string::npos)
            line_end = wanted.size();
        std::string name = wanted.substr(line_start, line_end - line_start);
        while (!name.empty() && (name.back() == '\r' || name.back() == ' '))
            name.pop_back();
        line_start = line_end < wanted.size() ? line_end : std::string::npos;
        if (name.empty() || name.find("..") != std::string::npos)
            continue;
        size_t size = 0;
        void *data = SDL_LoadFile(("zohar/" + name).c_str(), &size);
        const std::string target = dir + name;
        const size_t slash = target.rfind('/');
        bool ok = data != nullptr;
        if (ok && slash != std::string::npos)
            SDL_CreateDirectory(target.substr(0, slash).c_str());
        ok = ok && SDL_SaveFile(target.c_str(), data, size);
        SDL_free(data);
        if (ok)
            written++;
        else {
            failed++;
            zlog_write(log_channel(), ZLOG_WARN, "could not write the program's file %s: %s", name.c_str(), SDL_GetError());
        }
    }
    /* The list is kept only when every file is there, so that a failed run is tried again. */
    if (failed == 0)
        SDL_SaveFile((dir + "manifest.txt").c_str(), wanted.data(), wanted.size());
    zlog_write(log_channel(), ZLOG_INFO, "the program's files were written to %s (%d files, %d failed)", dir.c_str(),
               written, failed);
}

/* The folder of the program's own files, written from the package at the first call: whoever asks
 * for the folder finds the files, also before zp_init. */
std::string android_program_dir() {
    static std::mutex mutex;
    static std::string dir;
    std::lock_guard<std::mutex> lock(mutex);
    if (dir.empty()) {
        const char *internal = SDL_GetAndroidInternalStoragePath();
        dir = std::string(internal ? internal : ".") + "/program/";
        SDL_CreateDirectory(dir.c_str());
        android_unpack_program_files(dir);
    }
    return dir;
}

/* The activity (android/: ZoharActivity) and the environment of the calling thread. The caller lets
 * go of the activity's reference. */
bool android_activity(JNIEnv **env, jobject *activity) {
    *env = static_cast<JNIEnv *>(SDL_GetAndroidJNIEnv());
    *activity = *env ? static_cast<jobject>(SDL_GetAndroidActivity()) : nullptr;
    return *env && *activity;
}

/* Calls a method of the activity that takes one int and returns one. missing when it cannot be called. */
int android_call_int(const char *method, int argument, int missing) {
    JNIEnv *env = nullptr;
    jobject activity = nullptr;
    if (!android_activity(&env, &activity))
        return missing;
    int result = missing;
    jclass cls = env->GetObjectClass(activity);
    if (jmethodID id = env->GetMethodID(cls, method, "(I)I"))
        result = env->CallIntMethod(activity, id, static_cast<jint>(argument));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        result = missing;
    }
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    return result;
}
#endif

int millihertz(const SDL_DisplayMode *mode) {
    if (!mode)
        return 0;
    if (mode->refresh_rate_denominator > 0)
        return static_cast<int>(static_cast<int64_t>(mode->refresh_rate_numerator) * 1000 /
                                mode->refresh_rate_denominator);
    return static_cast<int>(std::lround(static_cast<double>(mode->refresh_rate) * 1000.0));
}

SDL_DisplayID display_id_at(int index) {
    int count = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&count);
    SDL_DisplayID id = 0;
    if (ids && index >= 0 && index < count)
        id = ids[index];
    else
        id = SDL_GetPrimaryDisplay();
    SDL_free(ids);
    return id;
}

int display_index_of(SDL_DisplayID id) {
    int count = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&count);
    int index = 0;
    for (int i = 0; ids && i < count; i++) {
        if (ids[i] == id)
            index = i;
    }
    SDL_free(ids);
    return index;
}

/* The display whose bounds hold the point, or 0 when none does. */
SDL_DisplayID display_at_point(int x, int y) {
    SDL_Point point = {x, y};
    int count = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&count);
    SDL_DisplayID found = 0;
    for (int i = 0; ids && i < count && !found; i++) {
        SDL_Rect bounds;
        if (SDL_GetDisplayBounds(ids[i], &bounds) && SDL_PointInRect(&point, &bounds))
            found = ids[i];
    }
    SDL_free(ids);
    return found;
}

/* Keeps the place and size of a windowed window for the next return to the windowed mode. */
void remember_windowed(ZpWindow *w) {
    if (w->mode != ZP_WINDOWED)
        return;
    int x = 0, y = 0, width = 0, height = 0;
    if (SDL_GetWindowPosition(w->window, &x, &y)) {
        w->windowed_x = x;
        w->windowed_y = y;
        w->windowed_placed = true;
    }
    if (SDL_GetWindowSize(w->window, &width, &height) && width > 0 && height > 0) {
        w->windowed_width = width;
        w->windowed_height = height;
    }
}

int copy_path(const std::string &path, char *out, size_t size) {
    if (path.size() + 1 > size)
        return Z_ERROR_RANGE;
    std::memcpy(out, path.c_str(), path.size() + 1);
    return Z_OK;
}

/* Parses a trailing Steam virtual gamepad slot number (e.g. "Microsoft X-Box 360 pad 0" -> 0),
 * or -1 when the name does not end in a space followed by a slot 0..15. */
int parse_trailing_slot(const char *name) {
    if (!name || !name[0])
        return -1;
    size_t len = std::strlen(name);
    while (len > 0 && (name[len - 1] == ' ' || name[len - 1] == '\n' || name[len - 1] == '\r'))
        len--;
    const size_t end = len;
    while (len > 0 && name[len - 1] >= '0' && name[len - 1] <= '9')
        len--;
    if (len == end || len == 0 || name[len - 1] != ' ')
        return -1;
    int slot = 0;
    for (size_t i = len; i < end; i++) {
        slot = slot * 10 + (name[i] - '0');
        if (slot > 15)
            return -1;
    }
    return slot;
}

#if defined(__linux__)
/* On Linux/SteamOS, Steam Input creates uinput virtual gamepads (VID 28de, PID 11ff) named
 * "Microsoft X-Box 360 pad <slot>". Read the slot from sysfs even if SDL renamed the device via
 * SteamVirtualGamepadInfo or opened higher evdev numbers first. */
int linux_steam_virtual_slot(SDL_JoystickID id) {
    const char *path = SDL_GetGamepadPathForID(id);
    if (!path)
        path = SDL_GetJoystickPathForID(id);
    static const char kPrefix[] = "/dev/input/event";
    if (!path || std::strncmp(path, kPrefix, sizeof(kPrefix) - 1) != 0)
        return -1;
    const char *node = path + sizeof("/dev/input/") - 1;
    const char *digits = path + sizeof(kPrefix) - 1;
    if (!*digits)
        return -1;
    for (const char *p = digits; *p; p++) {
        if (*p < '0' || *p > '9')
            return -1;
    }
    auto read_line = [](const std::string &file, std::string &out) {
        std::FILE *f = std::fopen(file.c_str(), "r");
        if (!f)
            return false;
        char buf[256] = {};
        const bool ok = std::fgets(buf, sizeof(buf), f) != nullptr;
        std::fclose(f);
        if (!ok)
            return false;
        out = buf;
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
            out.pop_back();
        return true;
    };
    const std::string base = std::string("/sys/class/input/") + node + "/device/";
    std::string vendor, product, name;
    if (!read_line(base + "id/vendor", vendor) || !read_line(base + "id/product", product))
        return -1;
    if (SDL_strcasecmp(vendor.c_str(), "28de") != 0 || SDL_strcasecmp(product.c_str(), "11ff") != 0)
        return -1;
    if (!read_line(base + "name", name))
        return -1;
    return parse_trailing_slot(name.c_str());
}
#endif

/* Determines a gamepad's platform player index before SDL_OpenGamepad can assign an arbitrary
 * open-order index. Prefers the Steam Input virtual pad slot when present, then SDL's driver
 * player index. Returns -1 when unknown. */
int detect_gamepad_player_index(SDL_JoystickID id) {
    if (!g.started)
        return -1;
    if (SDL_GetGamepadVendorForID(id) == 0x28de && SDL_GetGamepadProductForID(id) == 0x11ff) {
        const char *name = SDL_GetGamepadNameForID(id);
        if (!name)
            name = SDL_GetJoystickNameForID(id);
        const int slot = parse_trailing_slot(name);
        if (slot >= 0)
            return slot;
    }
#if defined(__linux__)
    const int linux_slot = linux_steam_virtual_slot(id);
    if (linux_slot >= 0)
        return linux_slot;
#endif
    const int sdl_index = SDL_GetGamepadPlayerIndexForID(id);
    return sdl_index >= 0 ? sdl_index : -1;
}

} // namespace

int zp_init(const char *app_name) {
    if (g.started)
        return Z_OK;
    if (app_name)
        g.app_name = app_name;
#if defined(__linux__)
    /* On Wayland, libdecor-gtk loads title-bar button icons through GTK/gdk-pixbuf/GIO.
     * Without this, GIO loads libgvfsdbus and makes synchronous D-Bus calls to gvfsd on the
     * main thread inside SDL_PollEvent, which can freeze the window (e.g. clicking Close). */
    setenv("GIO_USE_VFS", "local", 0);
#endif
    SDL_SetAppMetadata(g.app_name.c_str(), nullptr, nullptr);
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
#if defined(__ANDROID__)
    /* The game is played with the screen lying on its side, either way up. */
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    /* The back gesture comes as a key (key_scancode) and does not close the program. */
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) {
        /* Tools and tests run without a display: time and folders still work. */
        zlog_write(log_channel(), ZLOG_WARN, "video start failed (%s), continuing without a display", SDL_GetError());
        if (!SDL_Init(SDL_INIT_EVENTS))
            return Z_ERROR_GENERIC;
    }
#if defined(__ANDROID__)
    android_program_dir();
#else
    const char *base = SDL_GetBasePath();
    if (base) {
        std::string marker = std::string(base) + "portable.txt";
        g.portable = SDL_GetPathInfo(marker.c_str(), nullptr);
    }
#endif
    g.started = true;
    return Z_OK;
}

void zp_shutdown(void) {
    if (!g.started)
        return;
    for (SDL_Cursor *&c : g.cursors) {
        if (c) {
            SDL_DestroyCursor(c);
            c = nullptr;
        }
    }
    g.cursor = ZP_CURSOR_DEFAULT;
    g.pad_player_index.clear();
    if (!SDL_CursorVisible())
        SDL_ShowCursor();
    zp_set_background_execution(false);
    SDL_Quit();
    g.started = false;
}

bool zp_is_portable(void) {
    return g.portable;
}

void zp_set_data_root(const char *root) {
    g.data_root = root ? root : "";
    if (!g.data_root.empty() && g.data_root.back() != '/' && g.data_root.back() != '\\')
        g.data_root += '/';
}

ZpWindow *zp_window_create(const ZpWindowDesc *desc) {
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (desc->hidden)
        flags |= SDL_WINDOW_HIDDEN;
#if defined(__ANDROID__)
    /* The window is the screen: as a full-screen window it also covers the system's bars. */
    flags |= SDL_WINDOW_FULLSCREEN;
#endif
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, desc->title ? desc->title : "");
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, desc->width);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, desc->height);
    SDL_DisplayID display = display_id_at(desc->display);
    /* A remembered place is used when its top left corner (and so the title bar) is on a
     * display: a display that was unplugged since must not leave the window out of sight. */
    bool placed = desc->positioned && desc->mode == ZP_WINDOWED && display_at_point(desc->x, desc->y) != 0;
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER,
                          placed ? desc->x : static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(display)));
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER,
                          placed ? desc->y : static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(display)));
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, static_cast<Sint64>(flags));
#if defined(__ANDROID__)
    /* The graphics library draws on the system's window itself: the platform library must not make an
     * OpenGL ES surface on it, which a window gets by default on Android and which would keep the
     * graphics library's own surface from being made. */
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_EXTERNAL_GRAPHICS_CONTEXT_BOOLEAN, true);
#endif
    SDL_Window *window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!window) {
        zlog_write(log_channel(), ZLOG_ERROR, "window creation failed: %s", SDL_GetError());
        return nullptr;
    }
    ZpWindow *w = new ZpWindow();
    w->window = window;
    w->windowed_width = desc->width;
    w->windowed_height = desc->height;
    remember_windowed(w);
    /* A window that opens in a full screen mode goes to the remembered place when it leaves it. */
    if (desc->positioned && display_at_point(desc->x, desc->y) != 0) {
        w->windowed_x = desc->x;
        w->windowed_y = desc->y;
        w->windowed_placed = true;
    }
    if (desc->mode != ZP_WINDOWED)
        zp_window_set_mode(w, desc->mode, desc->display, 0, 0, 0);
    return w;
}

void zp_window_destroy(ZpWindow *w) {
    if (!w)
        return;
#if defined(SDL_PLATFORM_MACOS)
    if (w->metal_view) {
        SDL_Metal_DestroyView(w->metal_view);
        w->metal_view = nullptr;
    }
#endif
    SDL_DestroyWindow(w->window);
    delete w;
}

int zp_window_set_mode(ZpWindow *w, int mode, int display, int width, int height, int refresh_millihertz) {
#if defined(__ANDROID__)
    /* The window is the screen in every mode (zp_window_create). */
    (void)display, (void)width, (void)height, (void)refresh_millihertz;
    w->mode = mode;
    return mode;
#endif
    SDL_DisplayID id = display >= 0 ? display_id_at(display) : SDL_GetDisplayForWindow(w->window);
    if (!id)
        id = SDL_GetPrimaryDisplay();
    remember_windowed(w);

    if (mode == ZP_WINDOWED) {
        SDL_SetWindowFullscreen(w->window, false);
        if (width > 0 && height > 0) {
            w->windowed_width = width;
            w->windowed_height = height;
        }
        SDL_SetWindowSize(w->window, w->windowed_width, w->windowed_height);
        /* Back to the remembered place, unless another display was asked for. */
        bool placed = w->windowed_placed && display_at_point(w->windowed_x, w->windowed_y) != 0 &&
                      (display < 0 || display_at_point(w->windowed_x, w->windowed_y) == id);
        if (placed)
            SDL_SetWindowPosition(w->window, w->windowed_x, w->windowed_y);
        else if (display >= 0)
            SDL_SetWindowPosition(w->window, SDL_WINDOWPOS_CENTERED_DISPLAY(id), SDL_WINDOWPOS_CENTERED_DISPLAY(id));
        SDL_SyncWindow(w->window);
        w->mode = ZP_WINDOWED;
        return w->mode;
    }

    /* A fullscreen window opens on the display that holds it, so move it first. */
    if (SDL_GetDisplayForWindow(w->window) != id) {
        SDL_SetWindowFullscreen(w->window, false);
        SDL_SetWindowPosition(w->window, SDL_WINDOWPOS_CENTERED_DISPLAY(id), SDL_WINDOWPOS_CENTERED_DISPLAY(id));
        SDL_SyncWindow(w->window);
    }

    if (mode == ZP_EXCLUSIVE) {
        const SDL_DisplayMode *desktop = SDL_GetDesktopDisplayMode(id);
        int want_w = width > 0 ? width : (desktop ? desktop->w : 0);
        int want_h = height > 0 ? height : (desktop ? desktop->h : 0);
        float want_rate = refresh_millihertz > 0 ? static_cast<float>(refresh_millihertz) / 1000.0f
                                                 : (desktop ? desktop->refresh_rate : 0.0f);
        /* From the borderless mode the window leaves fullscreen first: some systems (X11, Wayland) do not
         * change a fullscreen window's mode in place and the exclusive mode was then refused. */
        if (w->mode == ZP_BORDERLESS) {
            SDL_SetWindowFullscreen(w->window, false);
            SDL_SyncWindow(w->window);
        }
        SDL_DisplayMode closest;
        bool ok = SDL_GetClosestFullscreenDisplayMode(id, want_w, want_h, want_rate, true, &closest) &&
                  SDL_SetWindowFullscreenMode(w->window, &closest) && SDL_SetWindowFullscreen(w->window, true) &&
                  SDL_SyncWindow(w->window);
        if (ok && SDL_GetWindowFullscreenMode(w->window) != nullptr) {
            w->mode = ZP_EXCLUSIVE;
            return w->mode;
        }
        zlog_write(log_channel(), ZLOG_WARN, "exclusive fullscreen refused (%s), using borderless", SDL_GetError());
    }

    SDL_SetWindowFullscreenMode(w->window, nullptr);
    SDL_SetWindowFullscreen(w->window, true);
    SDL_SyncWindow(w->window);
    w->mode = ZP_BORDERLESS;
    return w->mode;
}

void zp_window_move_to_display(ZpWindow *w, int display) {
    const SDL_DisplayID id = display_id_at(display);
    if (!id || SDL_GetDisplayForWindow(w->window) == id)
        return;
    const int centered = static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(id));
    SDL_Rect room = {};
    const bool known = SDL_GetDisplayUsableBounds(id, &room);
    if (w->mode != ZP_WINDOWED) {
        SDL_SetWindowPosition(w->window, centered, centered);
        SDL_SyncWindow(w->window);
        /* The windowed mode comes back on the new display too. */
        if (known) {
            w->windowed_width = std::min(w->windowed_width, room.w);
            w->windowed_height = std::min(w->windowed_height, room.h);
            w->windowed_x = room.x + (room.w - w->windowed_width) / 2;
            w->windowed_y = room.y + (room.h - w->windowed_height) / 2;
            w->windowed_placed = true;
        }
        return;
    }
    /* The system does not move a maximised window. */
    const bool maximized = (SDL_GetWindowFlags(w->window) & SDL_WINDOW_MAXIMIZED) != 0;
    if (maximized) {
        SDL_RestoreWindow(w->window);
        SDL_SyncWindow(w->window);
    }
    int width = 0, height = 0, top = 0, left = 0, bottom = 0, right = 0;
    SDL_GetWindowSize(w->window, &width, &height);
    SDL_GetWindowBordersSize(w->window, &top, &left, &bottom, &right);
    if (known) {
        const int across = std::min(width, room.w - left - right), down = std::min(height, room.h - top - bottom);
        if (across != width || down != height)
            SDL_SetWindowSize(w->window, across, down);
        SDL_SetWindowPosition(w->window, room.x + left + (room.w - left - right - across) / 2,
                              room.y + top + (room.h - top - bottom - down) / 2);
    } else {
        SDL_SetWindowPosition(w->window, centered, centered);
    }
    SDL_SyncWindow(w->window);
    if (maximized)
        SDL_MaximizeWindow(w->window);
}

int zp_window_get_mode(ZpWindow *w) {
    return w->mode;
}

void zp_window_get_drawable(ZpWindow *w, int *width, int *height, float *scale) {
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(w->window, &pw, &ph);
    if (width)
        *width = pw;
    if (height)
        *height = ph;
    if (scale)
        *scale = SDL_GetWindowDisplayScale(w->window);
}

int zp_window_native_handle(ZpWindow *w, ZpNativeHandle *out) {
    out->kind = ZP_NATIVE_NONE;
    out->a = nullptr;
    out->b = 0;
#if defined(SDL_PLATFORM_WIN32)
    SDL_PropertiesID props = SDL_GetWindowProperties(w->window);
    out->a = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    out->b =
        reinterpret_cast<uintptr_t>(SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, nullptr));
    if (out->a)
        out->kind = ZP_NATIVE_WIN32;
#elif defined(SDL_PLATFORM_MACOS)
    if (!w->metal_view)
        w->metal_view = SDL_Metal_CreateView(w->window);
    out->a = w->metal_view ? SDL_Metal_GetLayer(w->metal_view) : nullptr;
    if (out->a)
        out->kind = ZP_NATIVE_METAL;
#elif defined(SDL_PLATFORM_ANDROID)
    /* The system's window, which Android takes away while the program is in the background and gives
     * anew when it comes back: the handle is that of the present one. */
    SDL_PropertiesID props = SDL_GetWindowProperties(w->window);
    out->a = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
    if (out->a) {
        out->kind = ZP_NATIVE_ANDROID;
        zp_perf_hint_window(out->a);
    }
#else
    SDL_PropertiesID props = SDL_GetWindowProperties(w->window);
    const char *driver = SDL_GetCurrentVideoDriver();
    if (driver && !std::strcmp(driver, "wayland")) {
        out->a = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        out->b = reinterpret_cast<uintptr_t>(
            SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
        if (out->a && out->b)
            out->kind = ZP_NATIVE_WAYLAND;
    } else if (driver && !std::strcmp(driver, "x11")) {
        out->a = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
        out->b = static_cast<uintptr_t>(SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
        if (out->a && out->b)
            out->kind = ZP_NATIVE_X11;
    }
#endif
    return out->kind == ZP_NATIVE_NONE ? Z_ERROR_UNSUPPORTED : Z_OK;
}

int zp_window_display(ZpWindow *w) {
    return display_index_of(SDL_GetDisplayForWindow(w->window));
}

bool zp_window_hdr_enabled(const ZpWindow *w, float *sdr_white_nits, float *max_nits) {
    if (sdr_white_nits)
        *sdr_white_nits = 80.0f;
    if (max_nits)
        *max_nits = 80.0f;
    if (!w || !w->window)
        return false;
    bool hdr = false;
    float sdr_level = 1.0f;
    float headroom = 1.0f;
    if (SDL_PropertiesID wprops = SDL_GetWindowProperties(w->window)) {
        hdr = SDL_GetBooleanProperty(wprops, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
        sdr_level = SDL_GetFloatProperty(wprops, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 1.0f);
        headroom = SDL_GetFloatProperty(wprops, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f);
    }
    if (!hdr) {
        if (SDL_DisplayID display = SDL_GetDisplayForWindow(w->window)) {
            if (SDL_PropertiesID dprops = SDL_GetDisplayProperties(display))
                hdr = SDL_GetBooleanProperty(dprops, SDL_PROP_DISPLAY_HDR_ENABLED_BOOLEAN, false);
        }
        if (hdr) {
            /* Display reports HDR, but window HDR luminance properties are not populated yet. */
            if (sdr_white_nits)
                *sdr_white_nits = 0.0f;
            if (max_nits)
                *max_nits = 0.0f;
            return true;
        }
    }
    if (!std::isfinite(sdr_level) || sdr_level <= 0.0f)
        sdr_level = 1.0f;
    if (!std::isfinite(headroom) || headroom < 1.0f)
        headroom = 1.0f;
    const float white_nits = sdr_level * 80.0f;
    if (sdr_white_nits)
        *sdr_white_nits = white_nits;
    if (max_nits)
        *max_nits = white_nits * headroom;
    return hdr;
}

void zp_window_windowed_rect(ZpWindow *w, int *x, int *y, int *width, int *height) {
    remember_windowed(w);
    if (x)
        *x = w->windowed_x;
    if (y)
        *y = w->windowed_y;
    if (width)
        *width = w->windowed_width;
    if (height)
        *height = w->windowed_height;
}

void zp_window_set_title(ZpWindow *w, const char *title) {
    SDL_SetWindowTitle(w->window, title);
}

void zp_window_show(ZpWindow *w) {
    SDL_ShowWindow(w->window);
}

void zp_window_hide(ZpWindow *w) {
    SDL_HideWindow(w->window);
}

void zp_window_raise(ZpWindow *w) {
    if (SDL_GetWindowFlags(w->window) & SDL_WINDOW_MINIMIZED)
        SDL_RestoreWindow(w->window);
    SDL_RaiseWindow(w->window);
}

bool zp_in_gamescope(void) {
    const char *desktop = SDL_getenv("XDG_CURRENT_DESKTOP");
    const char *display = SDL_getenv("GAMESCOPE_WAYLAND_DISPLAY");
    return (desktop && !SDL_strcasecmp(desktop, "gamescope")) || (display && *display);
}

bool zp_window_shown(ZpWindow *w) {
    return (SDL_GetWindowFlags(w->window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN | SDL_WINDOW_OCCLUDED)) == 0;
}

bool zp_window_focused(ZpWindow *w) {
    return w && w->window && (SDL_GetWindowFlags(w->window) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

void *zp_window_library_handle(ZpWindow *w) {
    return w->window;
}

void zp_window_text_input(ZpWindow *w, int typing) {
    if (typing == ZP_TYPING_NONE) {
        SDL_StopTextInput(w->window);
        return;
    }
#if defined(__ANDROID__)
    /* A keyboard that is open takes another kind of text only when it is opened anew. */
    static int open_for = ZP_TYPING_NONE;
    if (SDL_TextInputActive(w->window)) {
        if (open_for == typing && SDL_ScreenKeyboardShown(w->window))
            return;
        SDL_StopTextInput(w->window);
        /* The system closes it on another thread. Asked for before that, the new one would not open. */
        for (int wait = 0; wait < 50 && SDL_ScreenKeyboardShown(w->window); wait++)
            SDL_Delay(10);
    }
    open_for = typing;
    const bool plain = typing == ZP_TYPING_TEXT;
    const SDL_PropertiesID props = SDL_CreateProperties();
    /* A user name as a password that is shown: the only kind of text that keyboards neither complete nor learn. */
    SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_TYPE_NUMBER,
                          plain                          ? SDL_TEXTINPUT_TYPE_TEXT
                          : typing == ZP_TYPING_PASSWORD ? SDL_TEXTINPUT_TYPE_TEXT_PASSWORD_HIDDEN
                                                         : SDL_TEXTINPUT_TYPE_TEXT_PASSWORD_VISIBLE);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_CAPITALIZATION_NUMBER,
                          plain ? SDL_CAPITALIZE_SENTENCES : SDL_CAPITALIZE_NONE);
    SDL_SetBooleanProperty(props, SDL_PROP_TEXTINPUT_AUTOCORRECT_BOOLEAN, plain);
    SDL_SetBooleanProperty(props, SDL_PROP_TEXTINPUT_MULTILINE_BOOLEAN, false);
    SDL_StartTextInputWithProperties(w->window, props);
    SDL_DestroyProperties(props);
#else
    if (!SDL_TextInputActive(w->window))
        SDL_StartTextInput(w->window);
#endif
}

void zp_window_set_relative_mouse(ZpWindow *w, bool enabled) {
    if (w && w->window)
        SDL_SetWindowRelativeMouseMode(w->window, enabled);
}

bool zp_window_relative_mouse(ZpWindow *w) {
    return w && w->window && SDL_GetWindowRelativeMouseMode(w->window);
}

void zp_set_cursor(int cursor) {
    if (cursor < ZP_CURSOR_DEFAULT || cursor > ZP_CURSOR_TEXT)
        cursor = ZP_CURSOR_DEFAULT;
    if (cursor == g.cursor)
        return;
    g.cursor = cursor;
    if (!g.started)
        return;
    if (!g.cursors[cursor]) {
        static const SDL_SystemCursor kIds[3] = {SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_POINTER,
                                                 SDL_SYSTEM_CURSOR_TEXT};
        g.cursors[cursor] = SDL_CreateSystemCursor(kIds[cursor]);
    }
    if (g.cursors[cursor])
        SDL_SetCursor(g.cursors[cursor]);
}

void zp_set_cursor_visible(bool visible) {
    if (!g.started)
        return;
    if (visible) {
        if (!SDL_CursorVisible())
            SDL_ShowCursor();
    } else {
        if (SDL_CursorVisible())
            SDL_HideCursor();
    }
}

int zp_display_list(ZpDisplayInfo *out, int max) {
    int count = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&count);
    if (!ids)
        return 0;
    for (int i = 0; i < count && i < max; i++) {
        ZpDisplayInfo &info = out[i];
        std::memset(&info, 0, sizeof(info));
        const char *name = SDL_GetDisplayName(ids[i]);
        std::snprintf(info.name, sizeof(info.name), "%s", name ? name : "display");
        SDL_Rect bounds;
        if (SDL_GetDisplayBounds(ids[i], &bounds)) {
            info.x = bounds.x;
            info.y = bounds.y;
            info.width = bounds.w;
            info.height = bounds.h;
        }
        info.content_scale = SDL_GetDisplayContentScale(ids[i]);
        info.refresh_millihertz = millihertz(SDL_GetDesktopDisplayMode(ids[i]));
        int mode_count = 0;
        SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(ids[i], &mode_count);
        info.mode_count = modes ? mode_count : 0;
        SDL_free(modes);
    }
    SDL_free(ids);
    return count;
}

int zp_display_modes(int display, ZpDisplayMode *out, int max) {
    int count = 0;
    SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(display_id_at(display), &count);
    if (!modes)
        return 0;
    for (int i = 0; i < count && i < max; i++) {
        out[i].width = modes[i]->w;
        out[i].height = modes[i]->h;
        out[i].refresh_millihertz = millihertz(modes[i]);
    }
    SDL_free(modes);
    return count;
}

int zp_display_find(const char *name) {
    if (!name || !name[0])
        return -1;
    int count = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&count);
    int found = -1;
    for (int i = 0; ids && i < count && found < 0; i++) {
        const char *display_name = SDL_GetDisplayName(ids[i]);
        if (display_name && !std::strcmp(display_name, name))
            found = i;
    }
    SDL_free(ids);
    return found;
}

void zp_set_window_hold_callback(ZpWindowHoldFn fn, void *user) {
    g.hold_fn = fn;
    g.hold_user = user;
#ifdef _WIN32
    SDL_SetWindowsMessageHook(fn ? window_message_hook : nullptr, nullptr);
#endif
}

void zp_set_surface_callback(ZpSurfaceFn fn, void *user) {
    SDL_RemoveEventWatch(surface_watch, nullptr);
    g.surface_fn = fn;
    g.surface_user = user;
    if (fn && !SDL_AddEventWatch(surface_watch, nullptr))
        zlog_write(log_channel(), ZLOG_WARN, "the window's surface is not followed: %s", SDL_GetError());
}

void zp_set_window_redraw_callback(ZpWindow *w, ZpWindowRedrawFn fn, void *user) {
    SDL_RemoveEventWatch(redraw_watch, nullptr);
    g.redraw_fn = fn;
    g.redraw_user = user;
    g.redraw_window = w ? SDL_GetWindowID(w->window) : 0;
    if (fn && !SDL_AddEventWatch(redraw_watch, nullptr))
        zlog_write(log_channel(), ZLOG_WARN, "the window is not drawn while it is resized: %s", SDL_GetError());
}

int zp_wait_event(uint64_t timeout_ns) {
    uint64_t ms = (timeout_ns + 999999) / 1000000;
    const bool waiting = SDL_WaitEventTimeout(nullptr, static_cast<Sint32>(ms > 0x7fffffff ? 0x7fffffff : ms));
    end_window_hold();
    return waiting ? 1 : 0;
}

bool zp_quit_waiting(void) {
#if !defined(__ANDROID__)
    SDL_PumpEvents();
#endif
    /* Not on Android: taking the system's events there is also what lets it take the window's surface away
     * and hold this thread (zp_set_surface_callback), which may only happen in the program's own turn, not
     * while a game thread still draws. Android has no close button to look for either. */
    end_window_hold();
    return SDL_HasEvent(SDL_EVENT_QUIT) || SDL_HasEvent(SDL_EVENT_WINDOW_CLOSE_REQUESTED);
}

int zp_poll_event(ZpEvent *out) {
    while (SDL_PollEvent(&g.last_event)) {
        end_window_hold();
        const SDL_Event &e = g.last_event;
        std::memset(out, 0, sizeof(*out));
        out->native = &g.last_event;
        switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: out->type = ZP_EVENT_QUIT; return 1;
        case SDL_EVENT_WINDOW_FOCUS_GAINED: out->type = ZP_EVENT_FOCUS_GAINED; return 1;
        case SDL_EVENT_WINDOW_FOCUS_LOST: out->type = ZP_EVENT_FOCUS_LOST; return 1;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            out->type = ZP_EVENT_RESIZED;
            out->a = e.window.data1;
            out->b = e.window.data2;
            return 1;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_WINDOW_HDR_STATE_CHANGED:
        case SDL_EVENT_DISPLAY_ADDED:
        case SDL_EVENT_DISPLAY_REMOVED: out->type = ZP_EVENT_DISPLAY_CHANGED; return 1;
        case SDL_EVENT_KEY_DOWN:
            out->type = ZP_EVENT_KEY_DOWN;
            out->a = key_scancode(e.key.scancode);
            out->b = e.key.repeat ? 1 : 0;
            out->c = ((e.key.mod & SDL_KMOD_ALT) ? ZP_KEY_MOD_ALT : 0) |
                     ((e.key.mod & SDL_KMOD_CTRL) ? ZP_KEY_MOD_CTRL : 0) |
                     ((e.key.mod & SDL_KMOD_SHIFT) ? ZP_KEY_MOD_SHIFT : 0) |
                     ((e.key.mod & SDL_KMOD_GUI) ? ZP_KEY_MOD_GUI : 0);
            return 1;
        case SDL_EVENT_KEY_UP:
            out->type = ZP_EVENT_KEY_UP;
            out->a = key_scancode(e.key.scancode);
            return 1;
        case SDL_EVENT_TEXT_INPUT:
            out->type = ZP_EVENT_TEXT;
            std::snprintf(out->text, sizeof(out->text), "%s", e.text.text);
            return 1;
        case SDL_EVENT_MOUSE_MOTION: {
            out->type = ZP_EVENT_MOUSE_MOVE;
            SDL_Window *window = SDL_GetWindowFromID(e.motion.windowID);
            float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
            out->x = e.motion.x * density;
            out->y = e.motion.y * density;
            out->dx = e.motion.xrel * density;
            out->dy = e.motion.yrel * density;
            return 1;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            out->type = ZP_EVENT_MOUSE_BUTTON;
            out->a = e.button.button;
            out->b = e.button.down ? 1 : 0;
            SDL_Window *window = SDL_GetWindowFromID(e.button.windowID);
            float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
            out->x = e.button.x * density;
            out->y = e.button.y * density;
            return 1;
        }
        case SDL_EVENT_MOUSE_WHEEL:
            out->type = ZP_EVENT_MOUSE_WHEEL;
            out->x = e.wheel.x;
            out->y = e.wheel.y;
            return 1;
        case SDL_EVENT_GAMEPAD_ADDED: {
            const int player_index = detect_gamepad_player_index(e.gdevice.which);
            g.pad_player_index[e.gdevice.which] = player_index;
            /* A gamepad sends button and axis events only while it is open. */
            if (!SDL_OpenGamepad(e.gdevice.which))
                zlog_write(log_channel(), ZLOG_WARN, "gamepad %d could not be opened: %s",
                           static_cast<int>(e.gdevice.which), SDL_GetError());
            out->type = ZP_EVENT_GAMEPAD_ADDED;
            out->a = static_cast<int>(e.gdevice.which);
            out->b = player_index >= 0 ? player_index + 1 : 0;
            zp_gamepad_model(out->a, out->text, sizeof(out->text));
            return 1;
        }
        case SDL_EVENT_GAMEPAD_REMOVED:
            g.pad_player_index.erase(e.gdevice.which);
            if (SDL_Gamepad *pad = SDL_GetGamepadFromID(e.gdevice.which))
                SDL_CloseGamepad(pad);
            out->type = ZP_EVENT_GAMEPAD_REMOVED;
            out->a = static_cast<int>(e.gdevice.which);
            return 1;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
            out->type = ZP_EVENT_GAMEPAD_BUTTON;
            out->a = static_cast<int>(e.gbutton.which);
            out->b = e.gbutton.button;
            out->c = e.gbutton.down ? 1 : 0;
            return 1;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            out->type = ZP_EVENT_GAMEPAD_AXIS;
            out->a = static_cast<int>(e.gaxis.which);
            out->b = e.gaxis.axis;
            out->c = e.gaxis.value;
            return 1;
        default: break; /* not an event the base reports */
        }
    }
    end_window_hold();
    return 0;
}

void zp_gamepad_rumble(int device, uint16_t low_frequency, uint16_t high_frequency, uint32_t duration_ms) {
    if (SDL_Gamepad *pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(device)))
        SDL_RumbleGamepad(pad, low_frequency, high_frequency, duration_ms);
}

int zp_gamepad_name(int device, char *out, size_t size) {
    SDL_Gamepad *pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(device));
    const char *name = pad ? SDL_GetGamepadName(pad) : nullptr;
    if (!name)
        return Z_ERROR_NOT_FOUND;
    std::snprintf(out, size, "%s", name);
    return Z_OK;
}

int zp_gamepad_model(int device, char *out, size_t size) {
    SDL_JoystickID id = static_cast<SDL_JoystickID>(device);
    Uint16 vendor = SDL_GetGamepadVendorForID(id), product = SDL_GetGamepadProductForID(id);
    if (vendor || product) {
        std::snprintf(out, size, "pad-%04x-%04x", vendor, product);
        return Z_OK;
    }
    SDL_GUID guid = SDL_GetGamepadGUIDForID(id);
    char text[33] = "";
    SDL_GUIDToString(guid, text, sizeof(text));
    /* The GUID does not fit an event's text: its 64-bit FNV-1a hash stands for it. */
    bool any = false;
    uint64_t hash = 0xcbf29ce484222325ull;
    for (const char *c = text; *c; c++) {
        any |= *c != '0';
        hash = (hash ^ static_cast<uint8_t>(*c)) * 0x100000001b3ull;
    }
    if (!any)
        return Z_ERROR_NOT_FOUND;
    std::snprintf(out, size, "pad-g%016llx", static_cast<unsigned long long>(hash));
    return Z_OK;
}

int zp_gamepad_family(int device) {
#if defined(__ANDROID__)
    /* The pad drawn on the screen has the four shapes on its buttons (android/, TouchControls.java) and no maker
     * that would tell. */
    const char *name = SDL_GetGamepadNameForID(static_cast<SDL_JoystickID>(device));
    if (name && !std::strcmp(name, "Zohar Touch Controls"))
        return ZP_GAMEPAD_SHAPES;
#endif
    switch (SDL_GetGamepadTypeForID(static_cast<SDL_JoystickID>(device))) {
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE: return ZP_GAMEPAD_XBOX;
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5: return ZP_GAMEPAD_SHAPES;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return ZP_GAMEPAD_NINTENDO;
    default: return ZP_GAMEPAD_GENERIC;
    }
}

int zp_gamepad_player_index(int device) {
    const SDL_JoystickID id = static_cast<SDL_JoystickID>(device);
    auto it = g.pad_player_index.find(id);
    if (it != g.pad_player_index.end())
        return it->second;
    return detect_gamepad_player_index(id);
}

void zp_gamepad_set_background_events(bool allow) {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, allow ? "1" : "0");
}

bool zp_gamepad_background_events(void) {
    return SDL_GetHintBoolean(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, false);
}

void zp_set_background_execution(bool keep_active) {
#ifdef _WIN32
    /* On Windows 11, an unfocused window (e.g. clicking onto a second monitor while playing with
     * "Gamepad in the background") triggers EcoQoS CPU throttling (E-core/clock demotion),
     * timer-resolution throttling (clamping sleeps to 15.6 ms), and foreground priority boost for
     * the focused app that can starve background execution. Opt out of power throttling and raise
     * process priority from Normal to Above Normal while keeping unfocused execution active
     * (without clobbering a priority class externally raised by the user, e.g. High). */
    HANDLE proc = GetCurrentProcess();
    static bool elevated_priority = false;
    const DWORD prio = GetPriorityClass(proc);
    if (keep_active) {
        if (prio == NORMAL_PRIORITY_CLASS && SetPriorityClass(proc, ABOVE_NORMAL_PRIORITY_CLASS))
            elevated_priority = true;
    } else if (elevated_priority) {
        if (prio == ABOVE_NORMAL_PRIORITY_CLASS)
            SetPriorityClass(proc, NORMAL_PRIORITY_CLASS);
        elevated_priority = false;
    }

    struct PowerThrottlingState {
        ULONG version;
        ULONG control_mask;
        ULONG state_mask;
    };
    using SetProcessInfoFn = BOOL(WINAPI *)(HANDLE, UINT, LPVOID, DWORD);
    static const auto set_info = reinterpret_cast<SetProcessInfoFn>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation"));
    if (set_info) {
        constexpr UINT kProcessPowerThrottling = 4;
        constexpr ULONG kVersion = 1;
        constexpr ULONG kExecutionSpeed = 0x1;
        constexpr ULONG kIgnoreTimerResolution = 0x4;
        PowerThrottlingState state = {kVersion, keep_active ? (kExecutionSpeed | kIgnoreTimerResolution) : 0ul, 0ul};
        if (!set_info(proc, kProcessPowerThrottling, &state, sizeof(state)) && keep_active) {
            /* Windows 10 does not recognize IGNORE_TIMER_RESOLUTION; fall back to EXECUTION_SPEED alone. */
            state.control_mask = kExecutionSpeed;
            set_info(proc, kProcessPowerThrottling, &state, sizeof(state));
        }
    }
#else
    (void)keep_active;
#endif
}

uint64_t zp_time_ns(void) {
    return SDL_GetTicksNS();
}

void zp_thread_set_name(const char *name) {
#if defined(__linux__)
    char kept[16];
    std::snprintf(kept, sizeof(kept), "%s", name);
    pthread_setname_np(pthread_self(), kept);
#else
    (void)name;
#endif
}

void zp_sleep_until_ns(uint64_t t) {
    /* Sleep in the kernel up to the last half millisecond, then yield. No long spin:
     * the design target has two cores. */
    const uint64_t margin = 500000;
    for (;;) {
        uint64_t now = SDL_GetTicksNS();
        if (now >= t)
            return;
        uint64_t left = t - now;
        if (left > margin)
            SDL_DelayNS(left - margin);
        else
            SDL_DelayPrecise(left);
    }
}

namespace {
std::mutex g_fixed_clock_mutex;
bool g_fixed_clock_set = false;
ZpDateTime g_fixed_clock;
} // namespace

void zp_wall_clock_fix(const ZpDateTime *at) {
    std::lock_guard<std::mutex> lock(g_fixed_clock_mutex);
    g_fixed_clock_set = at != nullptr;
    if (at)
        g_fixed_clock = *at;
}

void zp_wall_clock(ZpDateTime *out) {
    {
        std::lock_guard<std::mutex> lock(g_fixed_clock_mutex);
        if (g_fixed_clock_set) {
            *out = g_fixed_clock;
            return;
        }
    }
    std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    out->year = local.tm_year + 1900;
    out->month = local.tm_mon + 1;
    out->day = local.tm_mday;
    out->hour = local.tm_hour;
    out->minute = local.tm_min;
    out->second = local.tm_sec;
    out->weekday = local.tm_wday;
}

int zp_path(int which, char *out, size_t size) {
#if defined(__ANDROID__)
    /* The program's own files lie where android_unpack_program_files wrote them. The user's folders
     * lie in the application's folder of the shared storage (Android/data/<package>/files), which
     * needs no permission and which a computer reaches over USB, to bring converted game data and to
     * take saves and logs: the private storage is closed to it. */
    const std::string exe_dir = android_program_dir();
    if (g.data_root.empty()) {
        if (const char *shared = SDL_GetAndroidExternalStoragePath())
            g.data_root = std::string(shared) + "/";
    }
#else
    const char *base = SDL_GetBasePath();
    std::string exe_dir = base ? base : "./";
#endif
    if (which == ZP_PATH_EXECUTABLE)
        return copy_path(exe_dir, out, size);

    static const char *const kSub[] = {"", "data/", "config/", "cache/", "mods/"};
    if (which < ZP_PATH_USER_DATA || which > ZP_PATH_MODS)
        return Z_ERROR_INVALID_ARGUMENT;

    std::string path;
    if (!g.data_root.empty()) {
        path = g.data_root + kSub[which];
    } else if (g.portable) {
        path = exe_dir + kSub[which];
    } else {
        char *pref = SDL_GetPrefPath(nullptr, g.app_name.c_str());
        if (!pref)
            return Z_ERROR_IO;
        path = std::string(pref) + kSub[which];
        SDL_free(pref);
    }
    if (!SDL_CreateDirectory(path.c_str()))
        return Z_ERROR_IO;
    return copy_path(path, out, size);
}

int zp_system_fallback_font(char *out, size_t size) {
    auto readable = [](const std::string &path) {
        std::FILE *f = std::fopen(path.c_str(), "rb");
        if (!f)
            return false;
        std::fclose(f);
        return true;
    };
#if defined(_WIN32)
    const char *windir = std::getenv("WINDIR");
    const std::string base = (windir && windir[0]) ? std::string(windir) + "\\Fonts\\" : "C:\\Windows\\Fonts\\";
    static const char *const kNames[] = {"segoeui.ttf", "arial.ttf"};
    for (const char *name : kNames) {
        const std::string path = base + name;
        if (readable(path))
            return copy_path(path, out, size);
    }
#elif defined(__APPLE__)
    static const char *const kPaths[] = {
        "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
        "/System/Library/Fonts/Supplemental/Arial.ttf",
        "/System/Library/Fonts/Helvetica.ttc",
    };
    for (const char *path : kPaths) {
        if (readable(path))
            return copy_path(path, out, size);
    }
#else
    static const char *const kPaths[] = {
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/gnu-free/FreeSans.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
    };
    for (const char *path : kPaths) {
        if (readable(path))
            return copy_path(path, out, size);
    }
#endif
    return Z_ERROR_NOT_FOUND;
}

int zp_preferred_languages(char *out, size_t size) {
    std::string list;
    int count = 0;
    if (SDL_Locale **locales = SDL_GetPreferredLocales(&count)) {
        for (int i = 0; i < count && locales[i]; i++) {
            if (!locales[i]->language)
                continue;
            if (!list.empty())
                list += ',';
            list += locales[i]->language;
            if (locales[i]->country)
                list += std::string("_") + locales[i]->country;
        }
        SDL_free(locales);
    }
    return copy_path(list, out, size);
}

void zp_attach_console(void) {
#ifdef _WIN32
    const auto has = [](DWORD which) {
        const HANDLE handle = GetStdHandle(which);
        return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
    };
    const bool out = has(STD_OUTPUT_HANDLE), err = has(STD_ERROR_HANDLE);
    if ((out && err) || !AttachConsole(ATTACH_PARENT_PROCESS))
        return;
    FILE *opened = nullptr;
    if (!out)
        freopen_s(&opened, "CONOUT$", "w", stdout);
    if (!err)
        freopen_s(&opened, "CONOUT$", "w", stderr);
#endif
}

#if defined(__ANDROID__)
/* Android has no program file to start again: the launcher and a game session are two activities of
 * the application, each in a process of its own (android/: ZoharActivity and ZoharGameActivity), and
 * the activity of this process starts the other one with the arguments. A handle holds the number the
 * activity gave that start. A run without a window (--hidden) has no activity to be in, and is not
 * started: the launcher's artwork runs are left out on Android. */
struct ZpProcess {
    int token;
};

/* What the activity's programStatus answers while the other one still runs. */
constexpr int kAndroidRunning = -1000;

ZpProcess *zp_spawn_self_start(const char *const *argv) {
    int count = 0;
    for (; argv && argv[count]; count++) {
        if (!std::strcmp(argv[count], "--hidden"))
            return nullptr;
    }
    JNIEnv *env = nullptr;
    jobject activity = nullptr;
    if (!android_activity(&env, &activity))
        return nullptr;
    jint token = 0;
    jclass cls = env->GetObjectClass(activity);
    jclass string_class = env->FindClass("java/lang/String");
    jmethodID start = env->GetMethodID(cls, "startProgram", "([Ljava/lang/String;)I");
    if (start && string_class) {
        jobjectArray list = env->NewObjectArray(count, string_class, nullptr);
        for (int i = 0; i < count; i++) {
            jstring text = env->NewStringUTF(argv[i]);
            env->SetObjectArrayElement(list, i, text);
            env->DeleteLocalRef(text);
        }
        token = env->CallIntMethod(activity, start, list);
        env->DeleteLocalRef(list);
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        token = 0;
    }
    if (string_class)
        env->DeleteLocalRef(string_class);
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    if (token <= 0) {
        zlog_write(log_channel(), ZLOG_ERROR, "the activity could not start the program again");
        return nullptr;
    }
    return new ZpProcess{token};
}

bool zp_process_finished(ZpProcess *process, int *exit_code) {
    const int status = android_call_int("programStatus", process->token, kAndroidRunning);
    if (status == kAndroidRunning)
        return false;
    if (exit_code)
        *exit_code = status;
    return true;
}

void zp_process_kill(ZpProcess *process) {
    android_call_int("endProgram", process->token, 0);
}

void zp_process_lower(ZpProcess *) {
}

bool zp_on_battery(void) {
    return SDL_GetPowerInfo(nullptr, nullptr) == SDL_POWERSTATE_ON_BATTERY;
}

void zp_process_free(ZpProcess *process) {
    delete process;
}

/* A session that the launcher's activity started lies above it: when the session's activity ends,
 * the system shows the launcher's again, and makes it anew when it had to close it meanwhile. */
static bool g_started_by_program = false;

void zp_parent_watch(void) {
    g_started_by_program = android_call_int("startedByProgram", 0, 0) != 0;
}

bool zp_parent_running(void) {
    return g_started_by_program;
}

void zp_report_exit_status(int status) {
    android_call_int("reportExitStatus", status, 0);
}

void zp_touch_controls_menu(bool open) {
    android_call_int("menuState", open ? 1 : 0, 0);
}

bool zp_touch_controls_edit(void) {
    return android_call_int("editTouchControls", 0, 0) != 0;
}

/* Calls a method of the activity that takes nothing and returns a text. */
static bool android_call_text(const char *method, char *out, size_t size) {
    if (!out || !size)
        return false;
    out[0] = 0;
    JNIEnv *env = nullptr;
    jobject activity = nullptr;
    if (!android_activity(&env, &activity))
        return false;
    jclass cls = env->GetObjectClass(activity);
    jstring text = nullptr;
    if (jmethodID id = env->GetMethodID(cls, method, "()Ljava/lang/String;"))
        text = static_cast<jstring>(env->CallObjectMethod(activity, id));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        text = nullptr;
    }
    if (text) {
        if (const char *chars = env->GetStringUTFChars(text, nullptr)) {
            std::snprintf(out, size, "%s", chars);
            env->ReleaseStringUTFChars(text, chars);
        }
        env->DeleteLocalRef(text);
    }
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    return out[0] != 0;
}

bool zp_device_state(char *out, size_t size) {
    return android_call_text("deviceState", out, size);
}

bool zp_package_version(char *out, size_t size) {
    return android_call_text("appVersion", out, size);
}

bool zp_report_problem(void) {
    return android_call_int("reportProblem", 0, 0) != 0;
}

/* The request the open file chooser answers. The activity shows one at a time. */
static std::mutex g_disc_lock;
static void (*g_disc_chosen)(void *, const char *) = nullptr;
static void *g_disc_user = nullptr;
static std::string g_disc_lost; /* chosen, but nobody waits: zp_take_lost_document */

static void disc_answer(const char *address) {
    void (*chosen)(void *, const char *) = nullptr;
    void *user = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_disc_lock);
        std::swap(chosen, g_disc_chosen);
        std::swap(user, g_disc_user);
        if (!chosen && address)
            g_disc_lost = address;
    }
    if (chosen)
        chosen(user, address && address[0] ? address : nullptr);
}

/* Called by the activity on its own thread: the address of the chosen document and its name, or an empty text. */
extern "C" JNIEXPORT void JNICALL
Java_io_github_projectzohar_android_ZoharActivity_nativeDiscChosen(JNIEnv *env, jclass, jstring address) {
    const char *chars = address ? env->GetStringUTFChars(address, nullptr) : nullptr;
    disc_answer(chars);
    if (chars)
        env->ReleaseStringUTFChars(address, chars);
}

void zp_open_disc_dialog(ZpWindow *, const char *, const char *, const char *,
                         void (*chosen)(void *user, const char *path), void *user) {
    {
        std::lock_guard<std::mutex> lock(g_disc_lock);
        g_disc_chosen = chosen;
        g_disc_user = user;
    }
    if (android_call_int("chooseDisc", 0, 0) == 0)
        disc_answer(nullptr);
}

bool zp_take_lost_document(char *out, size_t size) {
    std::lock_guard<std::mutex> lock(g_disc_lock);
    if (g_disc_lost.empty() || g_disc_lost.size() >= size)
        return false;
    std::snprintf(out, size, "%s", g_disc_lost.c_str());
    g_disc_lost.clear();
    return true;
}

FILE *zp_open_document(const char *address) {
    JNIEnv *env = nullptr;
    jobject activity = nullptr;
    if (!zp_is_document(address) || !android_activity(&env, &activity))
        return nullptr;
    const std::string plain(address, std::strcspn(address, "#"));
    int fd = -1;
    jclass cls = env->GetObjectClass(activity);
    jstring text = env->NewStringUTF(plain.c_str());
    if (jmethodID id = env->GetMethodID(cls, "openDocument", "(Ljava/lang/String;)I"))
        fd = env->CallIntMethod(activity, id, text);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        fd = -1;
    }
    if (text)
        env->DeleteLocalRef(text);
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    FILE *file = fd >= 0 ? fdopen(fd, "rb") : nullptr;
    if (!file && fd >= 0)
        close(fd);
    return file;
}

void zp_perf_monitor(int fps_tenths, int cpu_percent, int gpu_hundredths_ms, int memory_mib) {
    JNIEnv *env = nullptr;
    jobject activity = nullptr;
    if (!android_activity(&env, &activity))
        return;
    jclass cls = env->GetObjectClass(activity);
    if (jmethodID id = env->GetMethodID(cls, "perfStats", "(IIII)V"))
        env->CallVoidMethod(activity, id, static_cast<jint>(fps_tenths), static_cast<jint>(cpu_percent),
                            static_cast<jint>(gpu_hundredths_ms), static_cast<jint>(memory_mib));
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
}

int zp_spawn_self(const char *const *argv, int *exit_code) {
    ZpProcess *process = zp_spawn_self_start(argv);
    if (!process)
        return Z_ERROR_IO;
    int code = -1;
    while (!zp_process_finished(process, &code)) {
        SDL_PumpEvents();
        SDL_Delay(50);
    }
    zp_process_free(process);
    if (exit_code)
        *exit_code = code;
    return Z_OK;
}
#else
ZpProcess *zp_spawn_self_start(const char *const *argv) {
    const char *base = SDL_GetBasePath();
    if (!base)
        return nullptr;
    /* The executable's own path: the base folder plus the name the system reports. */
    std::string exe;
#if defined(__linux__)
    char link[4096];
    ssize_t n = readlink("/proc/self/exe", link, sizeof(link) - 1);
    if (n > 0) {
        exe.assign(link, static_cast<size_t>(n));
        /* On Linux, replacing the executable on disk (e.g. rebuilding or updating while the
         * launcher stays open) makes /proc/self/exe report "<path> (deleted)". Prefer the new
         * executable at the original path if present, otherwise fall back to /proc/self/exe. */
        static constexpr const char kDeleted[] = " (deleted)";
        static constexpr size_t kDeletedLen = sizeof(kDeleted) - 1;
        if (access(exe.c_str(), X_OK) != 0 && exe.size() > kDeletedLen &&
            exe.compare(exe.size() - kDeletedLen, kDeletedLen, kDeleted) == 0) {
            std::string replaced = exe.substr(0, exe.size() - kDeletedLen);
            exe = access(replaced.c_str(), X_OK) == 0 ? std::move(replaced) : "/proc/self/exe";
        }
    }
#elif defined(_WIN32)
    /* The module's own file name: the program's name in the metadata is not the file's name for a
     * program that was renamed, or for a test program. */
    std::wstring wide(32768, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, wide.data(), static_cast<DWORD>(wide.size()));
    if (length > 0 && length < wide.size()) {
        int bytes =
            WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(length), nullptr, 0, nullptr, nullptr);
        if (bytes > 0) {
            exe.resize(static_cast<size_t>(bytes));
            WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(length), exe.data(), bytes, nullptr, nullptr);
        }
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 1) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) == 0) {
            exe = buf.c_str();
        }
    }
#endif
    if (exe.empty()) {
        const char *name = SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING);
        exe = std::string(base) + (name ? name : "zohar");
#ifdef _WIN32
        exe += ".exe";
#endif
    }
    std::vector<const char *> args;
    args.push_back(exe.c_str());
    for (int i = 0; argv && argv[i]; i++)
        args.push_back(argv[i]);
    args.push_back(nullptr);
    SDL_Process *process = SDL_CreateProcess(args.data(), false);
    if (!process)
        zlog_write(log_channel(), ZLOG_ERROR, "could not start %s: %s", exe.c_str(), SDL_GetError());
    return reinterpret_cast<ZpProcess *>(process);
}

bool zp_process_finished(ZpProcess *process, int *exit_code) {
    int code = -1;
    if (!SDL_WaitProcess(reinterpret_cast<SDL_Process *>(process), false, &code))
        return false;
    if (exit_code)
        *exit_code = code;
    return true;
}

void zp_process_kill(ZpProcess *process) {
    SDL_KillProcess(reinterpret_cast<SDL_Process *>(process), true);
}

void zp_process_lower(ZpProcess *process) {
    const Sint64 pid = SDL_GetNumberProperty(SDL_GetProcessProperties(reinterpret_cast<SDL_Process *>(process)),
                                             SDL_PROP_PROCESS_PID_NUMBER, 0);
    if (pid <= 0)
        return;
#ifdef _WIN32
    HANDLE handle = OpenProcess(PROCESS_SET_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (handle) {
        SetPriorityClass(handle, IDLE_PRIORITY_CLASS);
        CloseHandle(handle);
    }
#else
    setpriority(PRIO_PROCESS, static_cast<id_t>(pid), 19);
#endif
}

bool zp_on_battery(void) {
    return SDL_GetPowerInfo(nullptr, nullptr) == SDL_POWERSTATE_ON_BATTERY;
}

void zp_process_free(ZpProcess *process) {
    SDL_DestroyProcess(reinterpret_cast<SDL_Process *>(process));
}

#ifdef _WIN32
static HANDLE g_parent = nullptr;

void zp_parent_watch(void) {
    if (g_parent)
        return;
    HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (list == INVALID_HANDLE_VALUE)
        return;
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    DWORD parent = 0;
    for (BOOL more = Process32FirstW(list, &entry); more && !parent; more = Process32NextW(list, &entry))
        if (entry.th32ProcessID == GetCurrentProcessId())
            parent = entry.th32ParentProcessID;
    CloseHandle(list);
    /* The open handle keeps the id from going to another process. */
    if (parent)
        g_parent = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent);
}

bool zp_parent_running(void) {
    if (!g_parent || WaitForSingleObject(g_parent, 0) != WAIT_TIMEOUT)
        return false;
    AllowSetForegroundWindow(GetProcessId(g_parent));
    return true;
}
#else
static pid_t g_parent = 0;

void zp_parent_watch(void) {
    g_parent = getppid();
}

bool zp_parent_running(void) {
    return g_parent > 1 && getppid() == g_parent;
}
#endif

int zp_spawn_self(const char *const *argv, int *exit_code) {
    ZpProcess *process = zp_spawn_self_start(argv);
    if (!process)
        return Z_ERROR_IO;
    int code = -1;
    SDL_WaitProcess(reinterpret_cast<SDL_Process *>(process), true, &code);
    zp_process_free(process);
    if (exit_code)
        *exit_code = code;
    return Z_OK;
}

void zp_report_exit_status(int) {
}

void zp_touch_controls_menu(bool) {
}

bool zp_touch_controls_edit(void) {
    return false;
}

void zp_open_disc_dialog(ZpWindow *w, const char *title, const char *filter_name, const char *extensions,
                         void (*chosen)(void *user, const char *path), void *user) {
    zp_open_file_dialog_filtered(w, title, filter_name, extensions, chosen, user);
}

FILE *zp_open_document(const char *) {
    return nullptr;
}

bool zp_take_lost_document(char *, size_t) {
    return false;
}

void zp_perf_monitor(int, int, int, int) {
}

bool zp_device_state(char *out, size_t size) {
    if (out && size)
        out[0] = 0;
    return false;
}

bool zp_package_version(char *out, size_t size) {
    if (out && size)
        out[0] = 0;
    return false;
}

bool zp_report_problem(void) {
    return false;
}
#endif

bool zp_is_document(const char *path) {
#if defined(__ANDROID__)
    return path && !std::strncmp(path, "content://", 10);
#else
    (void)path;
    return false;
#endif
}

const char *zp_document_name(const char *address) {
    const char *name = address ? std::strchr(address, '#') : nullptr;
    return name && name[1] ? name + 1 : "";
}

namespace {
struct DialogRequest {
    void (*chosen)(void *, const char *);
    void *user;
    /* A filter's strings, which the system's dialog may read until it is done. */
    std::string filter_name, filter_pattern;
    SDL_DialogFileFilter filter = {};
};
void SDLCALL dialog_done(void *userdata, const char *const *files, int) {
    DialogRequest *request = static_cast<DialogRequest *>(userdata);
    request->chosen(request->user, (files && files[0]) ? files[0] : nullptr);
    delete request;
}
} // namespace

void zp_open_file_dialog(ZpWindow *w, const char *title, void (*chosen)(void *user, const char *path), void *user) {
    (void)title;
    SDL_ShowOpenFileDialog(dialog_done, new DialogRequest{chosen, user, {}, {}}, w ? w->window : nullptr, nullptr, 0, nullptr,
                           false);
}

void zp_open_file_dialog_filtered(ZpWindow *w, const char *title, const char *filter_name, const char *extensions,
                                  void (*chosen)(void *user, const char *path), void *user) {
    (void)title;
    DialogRequest *request = new DialogRequest{chosen, user, filter_name, extensions};
    request->filter = {request->filter_name.c_str(), request->filter_pattern.c_str()};
    SDL_ShowOpenFileDialog(dialog_done, request, w ? w->window : nullptr, &request->filter, 1, nullptr, false);
}

namespace {
struct SaveDialogRequest {
    void (*chosen)(void *, const char *, int);
    void *user;
    std::vector<std::string> names, patterns;
    std::vector<SDL_DialogFileFilter> filters;
    std::string default_name;
};
void SDLCALL save_dialog_done(void *userdata, const char *const *files, int filter) {
    SaveDialogRequest *request = static_cast<SaveDialogRequest *>(userdata);
    request->chosen(request->user, (files && files[0]) ? files[0] : nullptr, filter);
    delete request;
}
} // namespace

void zp_save_file_dialog(ZpWindow *w, const char *title, const char *default_name, const char *const *names,
                         const char *const *extensions, int filter_count,
                         void (*chosen)(void *user, const char *path, int filter), void *user) {
    (void)title;
    SaveDialogRequest *request = new SaveDialogRequest{chosen, user, {}, {}, {}, default_name ? default_name : ""};
    for (int i = 0; i < filter_count; i++) {
        request->names.emplace_back(names[i]);
        request->patterns.emplace_back(extensions[i]);
    }
    for (int i = 0; i < filter_count; i++)
        request->filters.push_back({request->names[i].c_str(), request->patterns[i].c_str()});
    SDL_ShowSaveFileDialog(save_dialog_done, request, w ? w->window : nullptr, request->filters.data(), filter_count,
                           request->default_name.empty() ? nullptr : request->default_name.c_str());
}

void zp_open_folder_dialog(ZpWindow *w, const char *title, void (*chosen)(void *user, const char *path), void *user) {
    (void)title;
    SDL_ShowOpenFolderDialog(dialog_done, new DialogRequest{chosen, user, {}, {}}, w ? w->window : nullptr, nullptr, false);
}

bool zp_open_folder(const char *path) {
    /* A file: URL, with the characters a URL does not carry as they are written as %XX. */
    if (!path || !path[0])
        return false;
    std::string folder = path;
    {
        std::error_code ec;
        const std::filesystem::path abs =
            std::filesystem::absolute(std::filesystem::path(std::u8string(folder.begin(), folder.end())), ec);
        if (!ec) {
            const std::u8string u8 = abs.u8string();
            folder.assign(u8.begin(), u8.end());
        }
    }
    for (char &c : folder) {
        if (c == '\\')
            c = '/';
    }
    std::string url = "file://";
    const bool is_unc = folder.size() >= 2 && folder[0] == '/' && folder[1] == '/';
    if (is_unc) {
        /* Windows UNC path //server/share/... -> file://server/share/... */
        folder.erase(0, 2);
    } else if (folder.empty() || folder[0] != '/') {
        url += "/";
    }
    for (const char c : folder) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || std::strchr("/-_.~:", c)) {
            url += c;
        } else {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", u);
            url += hex;
        }
    }
    return SDL_OpenURL(url.c_str());
}

bool zp_open_url(const char *url) {
    if (!url)
        return false;
    const size_t prefix = std::strncmp(url, "https://", 8) == 0 ? 8 : std::strncmp(url, "http://", 7) == 0 ? 7 : 0;
    if (prefix == 0 || url[prefix] == '\0')
        return false;
    for (const char *p = url; *p; ++p) {
        const unsigned char u = static_cast<unsigned char>(*p);
        if (u <= 0x20u || u >= 0x7Fu)
            return false;
    }
    return SDL_OpenURL(url);
}

void zp_message_box(const char *title, const char *text, bool is_error) {
    SDL_ShowSimpleMessageBox(is_error ? SDL_MESSAGEBOX_ERROR : SDL_MESSAGEBOX_INFORMATION, title, text, nullptr);
}
