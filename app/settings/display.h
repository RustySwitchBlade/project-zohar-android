/* The display options of the program: window, waiting for the display, frame limiter, field
 * rate, scaling, filter and the line blend. They live in the settings registry under video.*,
 * with descriptions that the saved file shows. A running session applies a change of any of
 * them at once, whether it comes through the display_set_ functions or through the registry. */
#ifndef ZOHAR_APP_DISPLAY_H
#define ZOHAR_APP_DISPLAY_H

#include "zohar/zcfg.h"
#include "zohar/zp.h"
#include "zohar/zr.h"

#include <cstdint>
#include <string>
#include <vector>

/* The field rate the game is clocked at. */
enum { DISPLAY_RATE_CONSOLE = 0, DISPLAY_RATE_WHOLE = 1 };
/* video.frame_rate: the rate of rendered frames. The first values are frames per second, the
 * first of them the game's own rate. */
enum {
    DISPLAY_FRAME_RATE_ORIGINAL = 0,
    DISPLAY_FRAME_RATE_DISPLAY = 10,   /* the refresh rate of the window's display */
    DISPLAY_FRAME_RATE_UNLIMITED = 11, /* as many as the machine draws */
    DISPLAY_FRAME_RATE_COUNT = 12
};
/* The value of video.window_x and video.window_y for a window at the centre of its display. */
enum { DISPLAY_CENTERED = -32768 };

struct DisplayOptions {
    ZcfgOption *window_mode = nullptr;  /* ZP_WINDOWED, ZP_BORDERLESS, ZP_EXCLUSIVE */
    ZcfgOption *window_width = nullptr; /* windowed size, window units */
    ZcfgOption *window_height = nullptr;
    ZcfgOption *window_x = nullptr; /* windowed place, DISPLAY_CENTERED for the centre */
    ZcfgOption *window_y = nullptr;
    ZcfgOption *display = nullptr;              /* index, -1 for the primary display */
    ZcfgOption *display_name = nullptr;         /* name of the display, found first when present */
    ZcfgOption *exclusive_resolution = nullptr; /* "desktop" or "WIDTHxHEIGHT" or "WIDTHxHEIGHT@HZ" */
    ZcfgOption *backend = nullptr;
    ZcfgOption *vsync = nullptr;           /* ZR_VSYNC_ */
    ZcfgOption *field_rate = nullptr;      /* DISPLAY_RATE_ */
    ZcfgOption *frame_rate = nullptr;      /* DISPLAY_FRAME_RATE_ */
    ZcfgOption *scale = nullptr;           /* ZR_SCALE_ FIT, INTEGER, STRETCH */
    ZcfgOption *integer_aspect = nullptr;  /* ZR_ASPECT_ */
    ZcfgOption *aspect = nullptr;          /* the picture's shape, an index of the list of video.aspect */
    ZcfgOption *cutscene_aspect = nullptr; /* 0 match video.aspect, else 1..5 for 4:3..32:9 during cutscenes */
    ZcfgOption *interface_width = nullptr; /* 0 the middle 16:9, 1 the picture's edges */
    ZcfgOption *filter = nullptr;          /* ZR_PRESENT_ */
    ZcfgOption *line_blend = nullptr;      /* ZR_LINE_BLEND_ */
    ZcfgOption *hdr = nullptr;             /* ZR_HDR_, applied at the next present */
    ZcfgOption *hdr_paper_white = nullptr; /* float 80 to 480 nits, applied at the next present */
    ZcfgOption *pause_unfocused = nullptr; /* bool, followed by the session (session.cpp) */
    ZcfgOption *vertex_stage = nullptr;    /* ZR_VERTEX_STAGE_, applied at the next frame */
    ZcfgOption *resolution = nullptr;      /* DISPLAY_RESOLUTION_, applied at the next frame */
    ZcfgOption *steady_60 = nullptr;       /* bool, Android only: 60 pictures a second before the costly effects */
    ZcfgOption *lighting = nullptr;        /* ZR_LIGHTING_, applied at the next frame */
    ZcfgOption *mipmaps = nullptr;         /* ZR_MIPMAPS_, applied at the next frame */
    ZcfgOption *anisotropy = nullptr;      /* off, 2x, 4x, 8x, 16x, applied at the next frame */

    ZcfgOption *shadows = nullptr;         /* ZR_SHADOWS_, applied at the next frame */
    ZcfgOption *shadow_quality = nullptr;  /* the shadow map's size (kShadowSizes), at the next frame */
    ZcfgOption *shadow_strength = nullptr; /* float 0 to 2, applied at the next frame */
    ZcfgOption *shadow_softness = nullptr; /* float 0 to 2, applied at the next frame */

    /* The picture's improvements beyond the original (ZrPictureOptions of zr.h), at the next frame. */
    ZcfgOption *dither = nullptr;             /* bool */
    ZcfgOption *occlusion = nullptr;          /* bool */
    ZcfgOption *occlusion_places = nullptr;   /* float 0 to 1 */
    ZcfgOption *occlusion_characters = nullptr; /* float 0 to 1 */
    ZcfgOption *occlusion_radius = nullptr;   /* float 0.1 to 1, in heights of a character */
    ZcfgOption *glow = nullptr;               /* bool */
    ZcfgOption *glow_light = nullptr;         /* float 0 to 2 */
    ZcfgOption *glow_bloom = nullptr;         /* float 0 to 2 */
    ZcfgOption *antialiasing = nullptr;       /* ZR_ANTIALIASING_ */
    ZcfgOption *antialiasing_level = nullptr; /* ZR_ANTIALIASING_2X to 8X */
    ZcfgOption *reflections = nullptr;         /* bool */
    ZcfgOption *reflection_strength = nullptr; /* float 0 to 2 */
    ZcfgOption *bounce_light = nullptr;       /* bool */
    ZcfgOption *bounce_light_strength = nullptr; /* float 0 to 2 */
    ZcfgOption *bounce_light_radius = nullptr; /* float 1 to 6, in heights of a character */
    ZcfgOption *bounce_light_scenery = nullptr; /* bool */
    ZcfgOption *tone_mapping = nullptr;         /* ZR_TONE_MAPPING_, applied at the next frame */
    ZcfgOption *materials = nullptr;            /* ZR_MATERIALS_, applied at the next frame */
    ZcfgOption *dof = nullptr;                  /* ZR_DOF_, applied at the next frame */
    ZcfgOption *lens_flare = nullptr;           /* bool (off / on), applied at the next frame */
    /* Pre-rendered movie (FMV) post-processing options, applied immediately. */
    ZcfgOption *fmv_chroma_smoothing = nullptr; /* bool, luma-guided bilateral chroma smoothing */
    ZcfgOption *fmv_deblocking = nullptr;       /* ZV_DEBLOCK_, block-boundary deblocking */
    ZcfgOption *fmv_filter = nullptr;           /* ZR_FMV_FILTER_, movie scaling filter */
};

/* The values of video.resolution, the internal resolution, in the order of the setting. */
enum {
    DISPLAY_RESOLUTION_240P = 0,
    DISPLAY_RESOLUTION_ORIGINAL = 1,
    DISPLAY_RESOLUTION_480P = 2,
    DISPLAY_RESOLUTION_720P = 3,
    DISPLAY_RESOLUTION_1080P = 4,
    DISPLAY_RESOLUTION_1440P = 5,
    DISPLAY_RESOLUTION_2160P = 6,
    DISPLAY_RESOLUTION_WINDOW = 7,
    DISPLAY_RESOLUTION_COUNT = 8
};
/* The size a video.resolution value asks the render context for (zr_context_set_resolution):
 * 0 x 0 for the original, ZR_RESOLUTION_WINDOW for the window, else the lines' 4:3 size. */
void display_resolution_size(int value, int *width, int *height);

/* Registers the options in the registry (once per registry) and returns them. */
void display_register_options(ZcfgRegistry *r, DisplayOptions *out);
/* The names of the graphics backends in the order of ZR_GPU_BACKEND_. */
extern const char *const kDisplayBackends[4];

/* Parses video.exclusive_resolution: "desktop" (zeros) or "WxH" or "WxH@HZ" with HZ in hertz,
 * fractions allowed. Returns false for anything else, with the outputs set to zeros. */
bool display_parse_resolution(const char *text, int *width, int *height, int *refresh_millihertz);
/* The field period for the game's field rate in millihertz and a DISPLAY_RATE_ choice, as the
 * fraction num / den nanoseconds. The console's rate is the NTSC 60000/1001 fields per second
 * for 59940 millihertz, the rate given for any other. The whole rate is the console's rounded
 * to whole fields per second: 60 for NTSC. */
void display_field_period(int field_rate_millihertz, int rate, uint64_t *num, uint64_t *den);
/* The window's description from the options: size, place, mode and display. */
/* The chosen display as an index of zp_display_list: the one with the chosen name, else the number. -1 for the
 * primary one. */
int display_chosen(const DisplayOptions &o);
void display_window_desc(const DisplayOptions &o, ZpWindowDesc *desc);
/* The present options from the settings. step: a deterministic run, which waits for nothing.
 * cutscene: true while an in-engine cutscene is on screen, applying video.cutscene_aspect. */
ZrPresentOptions display_present_options(const DisplayOptions &o, int field_rate_millihertz, bool step,
                                         bool cutscene = false);

/* Command line overrides: KEY=VALUE pairs set after the settings file is read and held for the
 * run (zcfg_hold_for_run), so that a file written during the run or at its end keeps the values
 * from before. An override that the settings page changes is the user's choice and stays. */
struct DisplayOverrides {
    struct Entry {
        ZcfgOption *option;
        std::string before;
    };
    std::vector<Entry> entries;
};
/* Sets each KEY=VALUE. Returns the number that failed (unknown key or bad value), each logged. */
int display_apply_overrides(ZcfgRegistry *r, const std::vector<std::string> &pairs, DisplayOverrides *out, int log);
void display_restore_overrides(DisplayOverrides *o);

/* A session's display: the window and the render context it drives. */
struct DisplayRuntime;
/* Applies the options to the window, the context, the frame clock and the sound, and follows
 * their changes. field_rate_millihertz: the game's data. step: a deterministic run, whose clock,
 * sound and presentation stay as the step mode sets them (the options are kept for the file). */
DisplayRuntime *display_start(const DisplayOptions &o, ZpWindow *window, ZrContext *render, int field_rate_millihertz,
                              int fields_per_frame, bool step, int log);
/* Writes the window's windowed size and place back to the options and stops applying changes.
 * The runtime stays allocated: the registry's change callbacks keep its address. */
void display_stop(DisplayRuntime *d);
/* With video.steady_60, once per period of the statistics while the game is played: takes the resolution down when the
 * graphics chip cannot keep 60 pictures a second or nearly so, to a step that fits the heaviest moment of the last two
 * minutes too, and goes up again step by step later. seconds is the period's length, pictures its rate, graphics_ms
 * the time of a picture on the chip. The setting video.resolution keeps its value. */
void display_steady_turn(DisplayRuntime *d, double seconds, double pictures, double graphics_ms);

/* One function per option for the settings pages. Each sets the option and so applies it. */
void display_set_window_mode(DisplayRuntime *d, int mode); /* ZP_ */
void display_set_display(DisplayRuntime *d, int index);    /* index into zp_display_list, -1 primary */
void display_set_vsync(DisplayRuntime *d, int vsync);      /* ZR_VSYNC_ */
void display_set_field_rate(DisplayRuntime *d, int rate);       /* DISPLAY_RATE_ */
void display_set_scale(DisplayRuntime *d, int scale);           /* ZR_SCALE_ */
void display_set_integer_aspect(DisplayRuntime *d, int aspect); /* ZR_ASPECT_ */
void display_set_filter(DisplayRuntime *d, int filter);         /* ZR_PRESENT_ */
void display_set_line_blend(DisplayRuntime *d, int mode);       /* ZR_LINE_BLEND_ */
void display_set_resolution(DisplayRuntime *d, int value);      /* DISPLAY_RESOLUTION_ */
/* The next window mode: windowed, borderless, exclusive (the F11 key). */
void display_cycle_window_mode(DisplayRuntime *d);
/* Refreshes the display-matched frame rate and picture options after a display change event. */
void display_on_display_changed(DisplayRuntime *d);
/* Updates whether an in-engine cutscene is on screen, switching video.cutscene_aspect at once. */
void display_set_cutscene_active(DisplayRuntime *d, bool active);
/* Gives the graphics driver a folder of the program's own for the shaders it has compiled, where
 * the driver keeps all programs' shaders in one of limited size: once that is full it stores no
 * more, and every run compiles its shaders again as they are first used. Before the first context.
 * A folder the player has set stays. */
void display_own_shader_cache();
/* True while the stage chosen in video.vertex_stage cannot run on this session's graphics card
 * and another one runs in its place: the settings page says so beside the option. */
bool display_vertex_stage_replaced();

#endif
