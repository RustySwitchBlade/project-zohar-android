/* Platform: window, displays, events, time, folders and process start.
 *
 * Window and event functions are for the main thread. Time functions may be
 * called from any thread. */
#ifndef ZOHAR_ZP_H
#define ZOHAR_ZP_H

#include "zohar/zbase.h"

#include <stdio.h>

ZOHAR_EXTERN_C_BEGIN

typedef struct ZpWindow ZpWindow;

enum { ZP_WINDOWED = 0, ZP_BORDERLESS = 1, ZP_EXCLUSIVE = 2 };

typedef struct ZpWindowDesc {
    const char *title;
    int width, height; /* client size in window units for ZP_WINDOWED */
    int mode;          /* ZP_WINDOWED, ZP_BORDERLESS or ZP_EXCLUSIVE */
    int display;       /* index into zp_display_list, -1 for the primary one */
    bool hidden;       /* create without showing, for tests and tools */
    /* Place a windowed window at x, y in desktop coordinates instead of the centre of its
     * display. Ignored when that place lies on no display, and on systems that do not let
     * applications place windows (Wayland). */
    bool positioned;
    int x, y;
} ZpWindowDesc;

typedef struct ZpDisplayInfo {
    char name[64];
    int x, y, width, height; /* desktop bounds */
    float content_scale;
    int refresh_millihertz; /* of the desktop mode, 0 if unknown */
    int mode_count;         /* exclusive fullscreen modes available */
} ZpDisplayInfo;

typedef struct ZpDisplayMode {
    int width, height, refresh_millihertz;
} ZpDisplayMode;

/* Kinds of native window handle, for the GPU surface. */
enum {
    ZP_NATIVE_NONE = 0,
    ZP_NATIVE_WIN32 = 1,   /* a = HWND, b = HINSTANCE */
    ZP_NATIVE_X11 = 2,     /* a = Display*, b = Window as integer */
    ZP_NATIVE_WAYLAND = 3, /* a = wl_display*, b = wl_surface* */
    ZP_NATIVE_METAL = 4,   /* a = CAMetalLayer* */
    ZP_NATIVE_ANDROID = 5  /* a = ANativeWindow* */
};

typedef struct ZpNativeHandle {
    int kind;
    void *a;
    uintptr_t b;
} ZpNativeHandle;

enum {
    ZP_EVENT_NONE = 0,
    ZP_EVENT_QUIT,
    ZP_EVENT_FOCUS_GAINED,
    ZP_EVENT_FOCUS_LOST,
    ZP_EVENT_RESIZED,         /* a = drawable width, b = drawable height */
    ZP_EVENT_DISPLAY_CHANGED, /* the window moved to another display or displays changed */
    ZP_EVENT_KEY_DOWN,        /* a = scancode, b = repeat flag, c = the modifier keys held (ZP_KEY_MOD_) */
    ZP_EVENT_KEY_UP,          /* a = scancode */
    ZP_EVENT_TEXT,            /* text holds UTF-8 */
    ZP_EVENT_MOUSE_MOVE,      /* x, y in drawable pixels, dx, dy the motion since the last one */
    ZP_EVENT_MOUSE_BUTTON,    /* a = button (1 left, 2 middle, 3 right), b = down flag */
    ZP_EVENT_MOUSE_WHEEL,     /* x, y = amounts */
    ZP_EVENT_GAMEPAD_ADDED,   /* a = device id, b = player index + 1 (0 when unknown), text = model (zp_gamepad_model) */
    ZP_EVENT_GAMEPAD_REMOVED, /* a = device id */
    ZP_EVENT_GAMEPAD_BUTTON,  /* a = device id, b = button, c = down flag */
    ZP_EVENT_GAMEPAD_AXIS     /* a = device id, b = axis, c = value -32768..32767 */
};

/* The modifier keys held when a key went down (c of ZP_EVENT_KEY_DOWN). AltGr counts as Control and Alt. */
enum { ZP_KEY_MOD_ALT = 1, ZP_KEY_MOD_CTRL = 2, ZP_KEY_MOD_SHIFT = 4, ZP_KEY_MOD_GUI = 8 };

typedef struct ZpEvent {
    int type;
    int a, b, c;
    float x, y;
    char text[32];
    /* The platform library's own event, for code that must forward it (the debug overlay). */
    const void *native;
    /* ZP_EVENT_MOUSE_MOVE: the motion in drawable pixels, also while the pointer is held in place
     * by zp_window_set_relative_mouse. */
    float dx, dy;
} ZpEvent;

typedef struct ZpDateTime {
    int year, month, day, hour, minute, second, weekday; /* local time, weekday 0 = Sunday */
} ZpDateTime;

enum {
    ZP_PATH_EXECUTABLE = 0, /* folder of the executable, with trailing separator */
    ZP_PATH_USER_DATA = 1,  /* saves, packs by default */
    ZP_PATH_CONFIG = 2,     /* settings files */
    ZP_PATH_CACHE = 3,      /* data that can be rebuilt */
    ZP_PATH_MODS = 4        /* the user's mods, a folder per game id below it */
};

/* First in main. Windows gives a program without a console no output, also when it was started from a
 * terminal: this connects the standard output and the error stream to that terminal. Output that was
 * sent to a file or a pipe stays there. Nothing on other systems, or without a terminal. */
void zp_attach_console(void);
/* Starts the platform library. Portable mode is on when the file
 * "portable.txt" sits next to the executable: every folder is then
 * a subfolder of the executable's folder. */
int zp_init(const char *app_name);
void zp_shutdown(void);
bool zp_is_portable(void);
/* Overrides every user folder with subfolders of root (for tests and the --data-dir option). */
void zp_set_data_root(const char *root);

ZpWindow *zp_window_create(const ZpWindowDesc *desc);
void zp_window_destroy(ZpWindow *w);
/* Sets the mode. Exclusive fullscreen picks the closest mode to the request and
 * falls back to borderless when the platform refuses it. Returns the mode set. */
int zp_window_set_mode(ZpWindow *w, int mode, int display, int width, int height, int refresh_millihertz);
int zp_window_get_mode(ZpWindow *w);
/* Moves the window to a display of zp_display_list, the primary one for an index that is not there, and keeps
 * its mode, and its size where it fits. A window that is on that display already stays where it is. Wayland
 * places a window itself: only a full screen moves there. */
void zp_window_move_to_display(ZpWindow *w, int display);
void zp_window_get_drawable(ZpWindow *w, int *width, int *height, float *scale);
int zp_window_native_handle(ZpWindow *w, ZpNativeHandle *out);
int zp_window_display(ZpWindow *w); /* index into zp_display_list */
/* Whether the window's display has HDR output enabled in the system settings. When non-null,
 * sdr_white_nits receives the SDR white reference luminance in nits (80 when unknown) and
 * max_nits receives the display's peak luminance in nits (sdr_white_nits when HDR is off or
 * unknown). Returns false safely when headless or no display is attached. */
bool zp_window_hdr_enabled(const ZpWindow *w, float *sdr_white_nits, float *max_nits);
/* The place and size the window has, or last had, in the windowed mode, in desktop coordinates
 * and window units: what a later zp_window_create should get to open it there again. */
void zp_window_windowed_rect(ZpWindow *w, int *x, int *y, int *width, int *height);
void zp_window_set_title(ZpWindow *w, const char *title);
void zp_window_show(ZpWindow *w);
/* Takes the window off the screen and the task bar until zp_window_show, which brings it back in its mode. */
void zp_window_hide(ZpWindow *w);
/* Brings the window in front of the others, also from the task bar, as far as the system lets a program. */
void zp_window_raise(ZpWindow *w);
/* Whether the program runs inside gamescope, as in the Steam Deck's Game Mode, where there is no desktop and each
 * window has the whole display. */
bool zp_in_gamescope(void);
/* False while nothing of the window can be seen: it is minimised, hidden or wholly covered. A
 * program has no picture to draw then. */
bool zp_window_shown(ZpWindow *w);
/* Whether the window currently holds keyboard/input focus. */
bool zp_window_focused(ZpWindow *w);
/* The platform library's own window object, for code that must hand it on (the debug overlay). */
void *zp_window_library_handle(ZpWindow *w);
/* The system's text input for the window: off, or on for a kind of text. The keyboard of a phone follows the kind: for
 * a name or a password it writes no capital letters by itself, corrects nothing and learns nothing. */
enum { ZP_TYPING_NONE = 0, ZP_TYPING_TEXT = 1, ZP_TYPING_USER_NAME, ZP_TYPING_PASSWORD, ZP_TYPING_PASSWORD_SHOWN };
void zp_window_text_input(ZpWindow *w, int typing);
/* Relative mouse mode: the pointer is hidden and held inside the window, and every motion arrives
 * as dx, dy of ZP_EVENT_MOUSE_MOVE with no limit at the window's edges. Off gives the pointer
 * back where it was. */
void zp_window_set_relative_mouse(ZpWindow *w, bool enabled);
bool zp_window_relative_mouse(ZpWindow *w);
/* The shape of the pointer over the application's windows. */
enum { ZP_CURSOR_DEFAULT = 0, ZP_CURSOR_POINTER = 1, ZP_CURSOR_TEXT = 2 };
void zp_set_cursor(int cursor);
/* Shows or hides the mouse cursor while it is over the application's windows. */
void zp_set_cursor_visible(bool visible);

int zp_display_list(ZpDisplayInfo *out, int max); /* returns the number of displays */
int zp_display_modes(int display, ZpDisplayMode *out, int max);
/* The index of the display with this name, or -1 when none has it. */
int zp_display_find(const char *name);

/* Gamepads are opened as they appear. Motor strengths are 0 to 65535. */
void zp_gamepad_rumble(int device, uint16_t low_frequency, uint16_t high_frequency, uint32_t duration_ms);
int zp_gamepad_name(int device, char *out, size_t size);
/* The model of a connected or just connected gamepad, the same for every pad of that model on
 * every connection: "pad-VVVV-PPPP" from the platform library's USB vendor and product ids in
 * hexadecimal, or "pad-g" and a 64-bit hash of the library's device GUID in hexadecimal when it
 * has no such ids. At most 31 characters, which ZpEvent.text holds. */
int zp_gamepad_model(int device, char *out, size_t size);
/* Whose layout a gamepad has, by the make the platform library recognises: it decides how the
 * buttons are called (the bottom face button is A on one, Cross on another). */
enum { ZP_GAMEPAD_GENERIC = 0, ZP_GAMEPAD_XBOX = 1, ZP_GAMEPAD_SHAPES = 2, ZP_GAMEPAD_NINTENDO = 3 };
int zp_gamepad_family(int device);
/* The platform's player index for a gamepad (0 for player 1, 1 for player 2, ...), or -1 when
 * unknown. Follows XInput user indices and Steam Input virtual gamepad slots when available. */
int zp_gamepad_player_index(int device);
/* Whether gamepad button and axis events are delivered while no window of the program has the
 * focus. Off by default. */
void zp_gamepad_set_background_events(bool allow);
bool zp_gamepad_background_events(void);
/* Opts out of OS background CPU/timer throttling (e.g. Windows 11 EcoQoS and unfocused timer
 * resolution throttling) while a game session is configured to keep running unfocused. */
void zp_set_background_execution(bool keep_active);

/* Returns 1 and fills out when an event was waiting, 0 otherwise. */
int zp_poll_event(ZpEvent *out);
/* While the user moves or resizes the window by its frame, or has its system menu open, Windows
 * keeps the thread of the window inside a loop of its own, within the event functions below: the
 * program's code does not run there until the user lets go, while the threads of the sound go on.
 * The callback is called on the thread of the window with held true as such a hold begins, from
 * inside that loop, and with held false once the event functions are back in the program's code,
 * so that the program can hold what would run on without it. Other systems keep no such loop and
 * never call it. Null removes the callback. */
typedef void (*ZpWindowHoldFn)(void *user, bool held);
void zp_set_window_hold_callback(ZpWindowHoldFn fn, void *user);
/* For a program that draws on the thread of the window: the callback is called on that thread, from
 * inside the event functions, as soon as the window has a new size in pixels, and again and again while
 * the system's own loop above holds the thread. It draws a frame at the size the window has then
 * (zp_window_get_drawable), so that the window never shows an old picture while it is dragged. It must
 * not call the event functions, and is not called again before it returns. Null removes it; it is
 * removed before the window is destroyed. */
typedef void (*ZpWindowRedrawFn)(void *user);
void zp_set_window_redraw_callback(ZpWindow *w, ZpWindowRedrawFn fn, void *user);

/* For a system that takes the surface of the window away while the program is not in front and gives it
 * another when it returns (Android). The callback is called on the thread of the window, from inside
 * zp_poll_event, zp_wait_event or zp_quit_waiting: with present false before the surface goes, when
 * whatever draws on it must have let go of it by the time the callback returns, and with present true
 * once zp_window_native_handle gives the new one. After the first call the system holds the thread of
 * the window in the call that took the events until the program is in front again. Never called on a
 * system whose windows keep their surface. Null ends it. */
typedef void (*ZpSurfaceFn)(void *user, bool present);
void zp_set_surface_callback(ZpSurfaceFn fn, void *user);
/* Sleeps until an event of the platform is waiting or the time has gone by, without taking the
 * event (zp_poll_event takes it). Returns 1 when an event is waiting. */
int zp_wait_event(uint64_t timeout_ns);
/* Takes the platform's new events into its queue and says whether a request to quit is among
 * them (the window's close button, a terminate signal), without taking any event: for the thread
 * of the window while the program's own event handling cannot run. */
bool zp_quit_waiting(void);

uint64_t zp_time_ns(void); /* monotonic */
/* Names the calling thread for the system's tools (process monitors, profilers, debuggers). At
 * most 15 characters are kept. */
void zp_thread_set_name(const char *name);
/* Sleeps until the monotonic time t without spinning for more than the last fraction of a millisecond. */
void zp_sleep_until_ns(uint64_t t);
void zp_wall_clock(ZpDateTime *out);
/* For deterministic runs: zp_wall_clock gives this date and time from now on instead of the
 * system's. Null gives the system's back. */
void zp_wall_clock_fix(const ZpDateTime *at);

/* Writes the folder with a trailing separator, creating it if needed. */
int zp_path(int which, char *out, size_t size);
/* Writes the path of an installed sans-serif system font with broad Unicode coverage (Greek,
 * Cyrillic, symbols) for fallback glyph rendering, or returns Z_ERROR_NOT_FOUND when none is
 * found. */
int zp_system_fallback_font(char *out, size_t size);
/* The languages the user prefers in the system's settings, best first, as ISO 639 codes with an
 * optional region after an underscore ("es", "pt_BR"), separated by commas. Empty when the
 * system names none. */
int zp_preferred_languages(char *out, size_t size);

/* Starts this executable again with the given arguments (argv[0] excluded,
 * null-terminated) and waits for it to end. */
int zp_spawn_self(const char *const *argv, int *exit_code);
/* Starts this executable again like zp_spawn_self and returns at once with a handle to the other
 * process, or null when it could not be started. zp_process_finished asks, without waiting,
 * whether it has ended and gives its exit status when it has. zp_process_free lets go of the
 * handle; it does not end the process. */
typedef struct ZpProcess ZpProcess;
ZpProcess *zp_spawn_self_start(const char *const *argv);
bool zp_process_finished(ZpProcess *process, int *exit_code);
/* Ends the process at once, for a job that was stopped. The handle stays to be freed. */
void zp_process_kill(ZpProcess *process);
/* Lets the process have the processor only when nothing else wants it, for work in the background. */
void zp_process_lower(ZpProcess *process);
/* The computer runs on its battery. */
bool zp_on_battery(void);
void zp_process_free(ZpProcess *process);
/* For a process started by zp_spawn_self_start: zp_parent_watch, at its start, remembers the process that started
 * it, and zp_parent_running says whether that one still runs. On Windows the latter also lets it bring its window
 * to the front (zp_window_raise). False without a watch. */
void zp_parent_watch(void);
bool zp_parent_running(void);
/* Tells the one that started this program the status it ends with, where the system does not carry a
 * program's exit status to it (Android, whose programs are activities). Called once, before main
 * returns; does nothing elsewhere. */
void zp_report_exit_status(int status);
/* Tells the gamepad on the screen (Android) that the program's settings over the game are open or closed:
 * while they are open it shows only its way back and lets every touch through. Does nothing elsewhere. */
void zp_touch_controls_menu(bool open);
/* Opens the screen on which the player moves and resizes the gamepad on the screen, over the program (Android).
 * False where there is none. */
bool zp_touch_controls_edit(void);
/* A document that the player chose in the system's file chooser (Android), which gives an address and no path:
 * "content://...", with "#" and the document's name after it, since the address does not always tell the name.
 * The address stays usable at the next start. zp_open_document opens one for reading, null when it is gone;
 * zp_document_name gives the part after the "#". Paths are no documents, on any system. */
bool zp_is_document(const char *path);
FILE *zp_open_document(const char *address);
const char *zp_document_name(const char *address);
/* Asks for a disc image: zp_open_file_dialog_filtered, and on Android a chooser of all files, since the system
 * does not know the kinds of disc images. chosen gets a path, or there a document's address. */
void zp_open_disc_dialog(ZpWindow *w, const char *title, const char *filter_name, const char *extensions,
                         void (*chosen)(void *user, const char *path), void *user);
/* A document that was chosen for a program which the system had ended while the chooser was open (Android): the
 * program that comes in its place gets its address here, once. False when there is none. */
bool zp_take_lost_document(char *out, size_t size);
/* The figures of the last second for the monitor on the screen (Android): pictures shown a second times 10,
 * the processor's share in percent of one core, the graphics card's time for a picture in hundredths of a
 * millisecond (0 when not measured), the program's memory in MiB. Does nothing elsewhere. */
void zp_perf_monitor(int fps_tenths, int cpu_percent, int gpu_hundredths_ms, int memory_mib);
/* The version of the installed package ("0.4.2-android7", Android). False, and an empty text, elsewhere. */
bool zp_package_version(char *out, size_t size);
/* The device's heat and battery in a few words, for the play log ("battery 81 % at 37.4 C, charging, heat light").
 * False, and an empty text, where the system does not say (every system but Android). */
bool zp_device_state(char *out, size_t size);
/* Opens the screen that reports a problem, over the program (Android). False where there is none. */
bool zp_report_problem(void);

/* Opens the system's file chooser for one existing file. The callback runs later, on the
 * main thread during event handling, with the chosen path or null when the user cancelled. */
void zp_open_file_dialog(ZpWindow *w, const char *title, void (*chosen)(void *user, const char *path), void *user);

/* The same for one existing file of a kind: only the files whose names end in one of the extensions
 * (separated by ';', without the dot: "zpk" or "png;jpg") are offered, under the description
 * filter_name. */
void zp_open_file_dialog_filtered(ZpWindow *w, const char *title, const char *filter_name, const char *extensions,
                                  void (*chosen)(void *user, const char *path), void *user);
/* Opens the system's chooser for a file to write, starting at default_name, with filter_count
 * kinds of file: names[i] and extensions[i] as for zp_open_file_dialog_filtered. The callback gets
 * the path, or null when the user cancelled, and the index of the kind chosen, or -1 when the
 * system does not say. */
void zp_save_file_dialog(ZpWindow *w, const char *title, const char *default_name, const char *const *names,
                         const char *const *extensions, int filter_count,
                         void (*chosen)(void *user, const char *path, int filter), void *user);
/* Opens the system's chooser for one existing folder, with the callback of zp_open_file_dialog. */
void zp_open_folder_dialog(ZpWindow *w, const char *title, void (*chosen)(void *user, const char *path), void *user);

/* Opens a folder in the system's file manager. Returns false when the system cannot open it. */
bool zp_open_folder(const char *path);

/* Opens a web URL (http:// or https://) in the system's browser. Returns false when the URL is
 * invalid or the system cannot open it. */
bool zp_open_url(const char *url);

/* Shows a blocking message box, for errors before a window exists. */
void zp_message_box(const char *title, const char *text, bool is_error);

ZOHAR_EXTERN_C_END

#endif
