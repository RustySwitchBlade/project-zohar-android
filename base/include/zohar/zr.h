/* Render services: frames, the 2D interface, runtime images, captures and presentation.
 *
 * A frame is built on a game thread and handed to the context, which executes it on the
 * render thread (or at once, in a context without a thread). States are given in the
 * original's terms and mapped to GPU states inside. 2D coordinates are pixels of the
 * ZR_GAME_WIDTH by ZR_GAME_HEIGHT picture, 0 at its top left: a caller that holds the
 * original's drawing space coordinates subtracts the drawing origin first.
 *
 * With a render thread the rules are these. One frame is in flight: zr_frame_submit hands
 * frame N over once frame N-1 has been executed and presented, so the caller builds the next
 * frame while the thread draws one, and never runs further ahead. Everything a frame
 * references is the frame's own once submitted (its arrays, the image work recorded before
 * it, its scene slot) or lives until the frame after it has been executed (an image given to
 * zr_image_destroy). Everything that reads a result (zr_target_read and its kin,
 * zr_context_read_window) and everything that changes what the thread reads outside a frame
 * (zr_context_resize, zr_context_set_overlay with a list) waits for the submitted frames first,
 * so it sees the same picture as without the thread. The caller must not submit a frame from
 * another thread while such a call runs: a program whose threads take turns (zrt_coop) meets
 * this by making these calls in a turn. Direct use of the device (zr_context_gpu) is allowed
 * under the same condition, after zr_context_finish. */
#ifndef ZOHAR_ZR_H
#define ZOHAR_ZR_H

#include "zohar/zbase.h"
#include "zohar/zp.h"
#include "zohar/zfs.h"
#include "zohar/zr_gpu.h"

ZOHAR_EXTERN_C_BEGIN

typedef struct ZrContext ZrContext;
typedef struct ZrFrame ZrFrame;
typedef struct ZrImage ZrImage;

#define ZR_GAME_WIDTH 512
#define ZR_GAME_HEIGHT 448
#define ZR_CAPTURE_SLOTS 12

/* Blend equations of the original, by name. Cs is the source color, Cd the destination,
 * As the source alpha and Ad the destination's, with 128 as 1.0, and FIX a constant on the same
 * scale. */
enum {
    ZR_BLEND_NONE = 0,               /* Cs */
    ZR_BLEND_NORMAL,                 /* (Cs - Cd) * As + Cd */
    ZR_BLEND_ADD,                    /* Cs * As + Cd */
    ZR_BLEND_SUBTRACT,               /* Cd - Cs * As */
    ZR_BLEND_FIXED,                  /* (Cs - Cd) * FIX + Cd */
    ZR_BLEND_FIXED_ADD,              /* Cs * FIX + Cd */
    ZR_BLEND_FIXED_SUBTRACT,         /* Cd - Cs * FIX */
    ZR_BLEND_DARKEN,                 /* Cd * As */
    ZR_BLEND_DARKEN_FIXED,           /* Cd * FIX */
    ZR_BLEND_DARKEN_FIXED_ADD,       /* Cd * FIX + Cs */
    ZR_BLEND_DIFFERENCE,             /* (Cs - Cd) * As */
    ZR_BLEND_KEEP,                   /* Cd: color stays, alpha and depth are still written */
    ZR_BLEND_ZERO,                   /* 0 */
    ZR_BLEND_DEST_ALPHA,             /* (Cd - Cs) * Ad + Cs */
    ZR_BLEND_BY_DEST_ALPHA,          /* (Cs - Cd) * Ad + Cd */
    ZR_BLEND_ADD_BY_DEST_ALPHA,      /* Cs * Ad + Cd */
    ZR_BLEND_SUBTRACT_BY_DEST_ALPHA, /* Cd - Cs * Ad */
    ZR_BLEND_SOURCE_BY_ALPHA,        /* Cs * As: the source scaled by its alpha takes the place of the destination */
    ZR_BLEND_COUNT
};
/* What happens to a pixel that fails the alpha test. */
enum { ZR_AFAIL_KEEP = 0, ZR_AFAIL_COLOR_ONLY = 1, ZR_AFAIL_DEPTH_ONLY = 2, ZR_AFAIL_RGB_ONLY = 3 };
/* The mask is the top alpha bit of the original frame buffer. */
enum {
    ZR_MASK_KEEP = 0,      /* leave the mask as it is */
    ZR_MASK_SET = 1,       /* set it on drawn pixels */
    ZR_MASK_CLEAR = 2,     /* clear it on drawn pixels */
    ZR_MASK_FROM_ALPHA = 3 /* set where source alpha is 128 or more, clear elsewhere (two draws) */
};
enum { ZR_MASKTEST_NONE = 0, ZR_MASKTEST_WHERE_SET = 1, ZR_MASKTEST_WHERE_CLEAR = 2 };
enum { ZR_WRITE_R = 1, ZR_WRITE_G = 2, ZR_WRITE_B = 4, ZR_WRITE_A = 8, ZR_WRITE_RGB = 7, ZR_WRITE_ALL = 15 };
/* ZR_TEXTURE_AUX is the auxiliary target of the last zr_target_aux_begin before the draw. */
enum { ZR_TEXTURE_NONE = 0, ZR_TEXTURE_IMAGE = 1, ZR_TEXTURE_CAPTURE = 2, ZR_TEXTURE_AUX = 3 };

typedef struct ZrTextureRef {
    uint8_t kind;   /* ZR_TEXTURE_ */
    uint8_t slot;   /* capture slot */
    ZrImage *image; /* runtime image */
} ZrTextureRef;

typedef struct ZrState {
    uint8_t blend;       /* ZR_BLEND_ */
    uint8_t fixed_alpha; /* FIX */
    uint8_t depth_test;  /* ZR_DEPTH_ALWAYS, ZR_DEPTH_GEQUAL, ZR_DEPTH_GREATER, ZR_DEPTH_NEVER */
    uint8_t depth_write;
    uint8_t alpha_test; /* ZR_ATEST_ */
    uint8_t alpha_ref;
    uint8_t alpha_fail;       /* ZR_AFAIL_ */
    uint8_t mask_write;       /* ZR_MASK_ */
    uint8_t mask_test;        /* ZR_MASKTEST_ */
    uint8_t color_mask;       /* ZR_WRITE_ bits. Red, green and blue are written together */
    uint8_t texture_function; /* ZR_TFX_ */
    uint8_t texture_alpha;    /* the texture's alpha takes part */
    uint8_t filter_linear, clamp_u, clamp_v;
    uint8_t fog;
    uint8_t fog_color[3];
    uint8_t scissor_enable;
    /* Where a 2D draw of this state lies across a picture wider than the original's (ZR_ANCHOR_,
     * see zr_context_set_present). Without effect on the original picture. */
    uint8_t anchor;
    /* 1: the texture function and the factor of the blends that scale the source alone (ZR_BLEND_ADD,
     * ZR_BLEND_SUBTRACT and their fixed forms) are taken in whole levels and rounded down, as the
     * original's rasteriser computed them: (texel x vertex color) / 128 and (color x factor) / 128,
     * each without its fraction. Chains of faint copies of a picture added up (a glow spread by
     * many shifted copies at a small factor) give the original's sums only with it. */
    uint8_t integer_color;
    /* 1: the positions are those of the original's rasteriser, whose pixel n has its middle at
     * unit n and its area from n - 0.5 to n + 0.5 (the screen effects that copy, shrink and
     * enlarge pictures of the screen into each other place a rectangle half a pixel up and to the
     * left of the area it covers). On a target of another size than its drawing space, each of
     * the target's pixels samples the drawing space at the middle of its own area so measured,
     * a sprite covers the areas of the original's pixels it covers there, and the texture
     * coordinates follow the original's: a copy keeps its place through any number of copies,
     * reductions and enlargements at any resolution. Without it, a target pixel samples the unit
     * at its own scaled position, half a target pixel off the scaled area's middle, which such
     * chains add up. Without effect on the original picture. */
    uint8_t area_scaled;
    /* When any weight is non-zero on a textured draw, the sampled RGB is replaced by
     * min((R * w0 + G * w1 + B * w2) / 128, 255) on all three channels before the texture function
     * runs, or min(floor(R * w0 / 128) + floor(G * w1 / 128) + floor(B * w2 / 128), 255) under
     * integer_color (matching the console's three-pass monochrome sum). Zero leaves the texel
     * unchanged. */
    uint8_t luma_weights[3];
    int16_t scissor[4]; /* x, y, width, height in pixels */
    ZrTextureRef texture;
} ZrState;

/* Placement of 2D draws across a wider picture. The picture keeps its lines and the shape of its
 * pixels and grows to the sides: the original's ZR_GAME_WIDTH units lie in its middle and it
 * runs E units further on each side. Coordinates stay those of the original picture, and the
 * anchor of the state says where they lie:
 *   ZR_ANCHOR_CENTRE  as given, in the middle (the default)
 *   ZR_ANCHOR_LEFT    as far from the left edge as from the original picture's left edge
 *   ZR_ANCHOR_RIGHT   the same for the right edge
 *   ZR_ANCHOR_SPAN    each vertex by its side: left of the original's middle as LEFT, right of it
 *                     as RIGHT, so a bar across the original picture runs across the wide one
 *   ZR_ANCHOR_FILL    scaled about the middle so the original's width covers the whole picture:
 *                     for what covers the screen and has no shape to distort (a fade, a fill)
 *   ZR_ANCHOR_PICTURE the coordinates are those of the wide picture itself, 0 at its left edge:
 *                     for a caller that works from the picture's own width (a camera's window)
 *   ZR_ANCHOR_COVER   each vertex by its side to the picture's own edge, whatever the interface
 *                     width: a rectangle over the original picture covers the wide one, and what
 *                     it is moved or widened by stays the same count of pixels (a copy of the
 *                     picture drawn back a little off its place)
 * LEFT, RIGHT and SPAN go as far as the interface width of the present options allows. The
 * scissor of the state is placed by the same rule. */
enum {
    ZR_ANCHOR_CENTRE = 0,
    ZR_ANCHOR_LEFT = 1,
    ZR_ANCHOR_RIGHT = 2,
    ZR_ANCHOR_SPAN = 3,
    ZR_ANCHOR_FILL = 4,
    ZR_ANCHOR_PICTURE = 5,
    ZR_ANCHOR_COVER = 6
};

/* A state with the original's reset values: opaque, no tests, everything written. */
void zr_state_default(ZrState *state);

/* x and y are picture pixels (0 at the top left) with 4 fraction bits. z uses 24 bits, larger is nearer. rgba has red
 * in the low byte and alpha on the original scale. s and t are normalised texture coordinates already divided by q, as
 * the device layer takes them. fog is 0 to 255, 255 for none. */
typedef struct Zr2dVertex {
    int32_t x, y;
    uint32_t z;
    uint32_t rgba;
    float s, t, q;
    uint8_t fog;
} Zr2dVertex;

typedef struct ZrContextDesc {
    const ZpNativeHandle *window; /* null for a context that only renders to its targets */
    int window_width, window_height;
    int backend;   /* ZR_GPU_BACKEND_ */
    bool threaded; /* execute frames on a render thread */
    bool menus_only; /* shows menus and no game: without what only a game's drawing needs (zr_gpu_create_for_menus) */
} ZrContextDesc;

/* Presentation. The game target is 512 x 448 pixels meant for a 4:3 display, so its pixels are
 * 7/6 times wider than tall (at another internal resolution it has the chosen size and is shown in
 * the same rectangle). Space around the picture is black. */
enum {
    ZR_SCALE_FIT = 0,           /* the largest 4:3 picture that fits */
    ZR_SCALE_INTEGER = 1,       /* whole factors only, in the proportions of integer_aspect */
    ZR_SCALE_SQUARE_PIXELS = 2, /* ZR_SCALE_INTEGER with ZR_ASPECT_SQUARE */
    ZR_SCALE_STRETCH = 3        /* the whole window */
};
/* Proportions of the integer scale. The largest picture that fits the window is taken, and a
 * window too small for one whole factor gets the fit picture. */
enum {
    ZR_ASPECT_4_3 = 0,       /* whole vertical factor, the width that gives 4:3 */
    ZR_ASPECT_SQUARE = 1,    /* one whole factor in both directions: square pixels, an 8:7 picture */
    ZR_ASPECT_640_448 = 2,   /* the picture taken as 640 x 448 first, then one whole factor: 10:7 */
    ZR_ASPECT_WHOLE_PAIR = 3 /* whole horizontal and vertical factors nearest to 640 x 448 proportions */
};
/* How the picture's own blend of two display lines is shown (zr_frame_line_blend). */
enum {
    ZR_LINE_BLEND_GAME = 0, /* as the game sets it */
    ZR_LINE_BLEND_OFF = 1,  /* never */
    ZR_LINE_BLEND_ON = 2    /* always, as the game's usual setting: one line, half and half */
};
typedef struct ZrPresentOptions {
    int scale_mode;     /* ZR_SCALE_ */
    int filter;         /* ZR_PRESENT_NEAREST, ZR_PRESENT_LINEAR or ZR_PRESENT_SHARP */
    int vsync;          /* ZR_VSYNC_ */
    int integer_aspect; /* ZR_ASPECT_, for ZR_SCALE_INTEGER */
    int line_blend;     /* ZR_LINE_BLEND_ */
    /* Frame limiter: presents are spaced by at least this period, num / den nanoseconds, on a
     * schedule that does not drift (zp_pace.h). den 0 for no limit. */
    uint64_t limit_period_num, limit_period_den;
    /* The picture's width in drawing units: 0 or ZR_GAME_WIDTH for the original picture, more
     * for a wider one (the same lines, the same pixel shape, more to the sides). Even values. */
    int picture_width;
    /* The width that the edge anchors of the 2D draws use, in drawing units: 0 for the
     * picture's own, less to keep the interface within the middle of a very wide picture. */
    int interface_width;
} ZrPresentOptions;
/* The picture width in drawing units for a display of the proportions x : y, an even value not
 * below ZR_GAME_WIDTH: ZR_GAME_WIDTH for 4 : 3, 682 for 16 : 9. */
int zr_picture_width_for(int aspect_x, int aspect_y);
/* The width of the picture of the frames begun now, and of a frame. */
int zr_context_picture_width(ZrContext *c);
int zr_frame_picture_width(const ZrFrame *f);
/* True when the frame's game target is larger than its 1x drawing space (internal resolution > 1x
 * or supersampling). */
bool zr_frame_is_scaled(const ZrFrame *f);
/* How far the picture of a frame runs beyond the original's on each side, in drawing units. */
int zr_frame_picture_extend(const ZrFrame *f);
/* How far the edge anchors of a frame reach from the original picture's sides: the extension,
 * or less when the interface width limits it. */
int zr_frame_picture_edge(const ZrFrame *f);
/* A copy of the picture drawn back one original line or pixel off its place and mixed in softens
 * the original picture, whose detail is no finer than that step. A picture of more pixels has finer
 * detail, and the same copy shows there as a second, sharp image beside the first. The effects
 * that draw such copies spread each one over the last original pixel of its step instead: several
 * pieces, each placed by zr_soft_copy_step and mixed over the picture with the fixed alpha of
 * zr_soft_copy_alpha. The picture then comes out mixed with the mean of the pieces by the copy's
 * alpha, as it came out mixed with the one copy. A copy moved by several pixels stays a second
 * image that far away, as soft as the original's.
 *
 * The number of pieces for a frame: 1 at the original size, else the rows in one line of the
 * original picture at the size chosen for the game target, before supersampling multiplies it,
 * rounded, and at most ZR_SOFT_COPIES_MAX because each piece is a draw over the whole picture.
 * 1 for a null frame. */
#define ZR_SOFT_COPIES_MAX 4
int zr_frame_soft_copies(const ZrFrame *f);
/* The fixed alpha (0x80 for 1.0) of piece (1 to copies) of a copy of the given alpha (0 to 0x80)
 * spread into copies pieces that are drawn one after the other and all read the picture as it was
 * before the first: each piece ends up with the share alpha / copies of the result. */
int zr_soft_copy_alpha(int alpha, int copies, int piece);
/* How far piece (1 to copies) of a copy is moved when the copy is moved by step, both in units of
 * which unit make one original pixel: the pieces lie evenly over the last pixel of the step and
 * the last piece lies at the step itself. A step shorter than a pixel is spread over its length. */
int zr_soft_copy_step(int step, int unit, int copies, int piece);
/* zr_present_rect for a picture of the given width. */
void zr_present_rect_wide(int window_width, int window_height, int scale_mode, int integer_aspect, int picture_width,
                          int out[4]);
/* zr_resolution_for_lines for a picture of the given width. */
void zr_resolution_for_picture(int lines, int picture_width, int *width, int *height);
/* The rectangle of a window of the given size that the picture takes: out gets x, y, width
 * and height. For tests and the input mapping of tools. */
void zr_present_rect(int window_width, int window_height, int scale_mode, int integer_aspect, int out[4]);

/* Internal resolution. The game draws in the ZR_GAME_WIDTH by ZR_GAME_HEIGHT drawing space and
 * never learns the size of the target: the services map that space onto a game target of the
 * chosen size and rasterise every draw there, scene and 2D alike, so the picture has that many
 * pixels of its own. The original size keeps everything as it was (the default). The picture is
 * meant for a display of the proportions ZR_PICTURE_ASPECT_X : ZR_PICTURE_ASPECT_Y, and a size
 * given by its lines takes the width those proportions need with square pixels. */
#define ZR_PICTURE_ASPECT_X 4
#define ZR_PICTURE_ASPECT_Y 3
enum {
    ZR_RESOLUTION_ORIGINAL = 0, /* 512 x 448 */
    ZR_RESOLUTION_WINDOW = -1   /* the size of the picture's rectangle in the window */
};
/* The largest game target in pixels (about 3840 x 2880). A larger size is reduced in proportion. */
#define ZR_RESOLUTION_MAX_PIXELS (3840 * 2880)
/* The largest game target of supersampling (ZR_ANTIALIASING_SSAA), which multiplies the chosen
 * size: 8192 x 8192 pixels in all, and the largest side of a texture the device makes. */
#define ZR_SUPERSAMPLE_MAX_PIXELS (8192 * 8192)
/* The size of a target of width x height drawn factor times larger on each side, at most max_side
 * a side and ZR_SUPERSAMPLE_MAX_PIXELS in all (reduced in proportion, never below the size given).
 * Returns 1 when a limit reduced it. */
int zr_supersample_size(int width, int height, float factor, int max_side, int out[2]);
/* The target size for a picture of the given lines: width = lines * ZR_PICTURE_ASPECT_X /
 * ZR_PICTURE_ASPECT_Y, rounded to whole pixels. */
void zr_resolution_for_lines(int lines, int *width, int *height);
/* The game target size for a choice: width and height as given to zr_context_set_resolution, the
 * picture's rectangle in the window (for ZR_RESOLUTION_WINDOW) and the largest side the device
 * takes. The result is at least 1 x 1, at most max_side a side and ZR_RESOLUTION_MAX_PIXELS in
 * all (reduced in proportion). Returns 1 when the size was reduced by a limit. */
int zr_resolution_choose(int width, int height, int rect_width, int rect_height, int max_side, int out[2]);
/* Chooses the game target's size: ZR_RESOLUTION_ORIGINAL (0, 0), ZR_RESOLUTION_WINDOW for the
 * picture's rectangle (followed when the window or the scale mode changes), or a size in pixels.
 * Applies from the next frame begun. A size the device cannot make gives the original size and a
 * line in the log, and is not tried again until another size is chosen. */
void zr_context_set_resolution(ZrContext *c, int width, int height);
/* The size of the game target of the last executed frame (the original size before the first). */
void zr_context_resolution(ZrContext *c, int *width, int *height);

ZrContext *zr_context_create(const ZrContextDesc *desc);
void zr_context_destroy(ZrContext *c);
ZrGpuDevice *zr_context_gpu(ZrContext *c);
void zr_context_resize(ZrContext *c, int window_width, int window_height);
/* The same without showing the last picture again at the new size, for a caller that submits a frame for
 * that size at once. */
void zr_context_resize_quietly(ZrContext *c, int window_width, int window_height);
/* Lets go of the window's surface (window null), or takes the surface of a window in its place, where the
 * system takes a window's surface away and gives it another (zp_set_surface_callback, zr_gpu_set_window).
 * Waits for the submitted frames first, as zr_context_resize does. */
bool zr_context_set_window(ZrContext *c, const ZpNativeHandle *window, int window_width, int window_height);
void zr_context_set_present(ZrContext *c, const ZrPresentOptions *options);
/* Sets the HDR / wide-color presentation mode (ZR_HDR_), whether the window's display has HDR
 * enabled, and the SDR paper-white reference luminance in nits (80..480). Applies at the next
 * frame / present. */
void zr_context_set_hdr(ZrContext *c, int mode, bool display_hdr, float paper_white);
/* Sets the display's reported HDR peak luminance in nits (0 when unknown, falling back to 1000
 * nits during HDR tone mapping). */
void zr_context_set_hdr_peak(ZrContext *c, float max_nits);
/* True when the window's surface is configured for extended linear HDR output (RGBA16Float). */
bool zr_context_hdr_active(const ZrContext *c);
/* The rectangle of the window that the picture takes with the current options. */
void zr_context_picture_rect(ZrContext *c, int *x, int *y, int *width, int *height);
/* The overlay drawn over the next presented frames, or null for none. The list is copied, and
 * a list waits for the submitted frames first. The overlay's textures belong to the caller,
 * who creates, writes and destroys them only with the render thread idle (after
 * zr_context_finish, with no frame submitted meanwhile), so that a present never sees a
 * texture of an overlay change half done. */
void zr_context_set_overlay(ZrContext *c, const ZrGpuUiList *list);
/* The player's menus (zui.h) drawn over the next presented frames, under the overlay, or null for
 * none. Copied, and waits for the submitted frames, as zr_context_set_overlay does; their textures
 * follow the same rule. */
void zr_context_set_interface(ZrContext *c, const ZrGpuStyledList *list);
/* Presents the current overlay over a black window before the first game frame (e.g. during
 * start-up shader compilation). Waits for submitted frames first. Nothing happens in a context
 * without a window or while the window is hidden. */
void zr_context_present_overlay(ZrContext *c);
/* Shows the picture on screen again with the overlay set last, while the game submits no frame
 * (a paused game whose overlay still changes). Waits for the submitted frames first. Nothing
 * happens before the first picture or in a context without a window. */
void zr_context_present_last(ZrContext *c);
/* Frames that come sooner than interval_ns after the last present are drawn but not shown: the
 * window shows the newest picture at the next present. For a game run faster than the display
 * can show its pictures, which would otherwise wait for every present. 0 (the default) shows
 * every frame. */
void zr_context_set_present_min_interval(ZrContext *c, uint64_t interval_ns);
/* Whether the window can be seen. While it cannot, frames are still drawn into the game target
 * but none is presented: a system that shows nothing of a window hands no picture back, and
 * presenting to it only piles pictures up. On by default. Any thread. */
void zr_context_set_window_shown(ZrContext *c, bool shown);
/* Whether the window has input focus. While unfocused at normal speed, if the OS or driver
 * throttles presentation (e.g. background frame-rate cap or composed flip), intermediate
 * presents are skipped adaptively so the game and FMV clock stay at full speed. On by default.
 * Any thread. */
void zr_context_set_window_focused(ZrContext *c, bool focused);
/* Skips GPU drawing and presenting for frames before the given frame count while still applying
 * texture uploads and releases, so hidden capture runs can reach a later frame quickly. Any thread. */
void zr_context_set_skip_draw_until(ZrContext *c, uint64_t frame);
/* Reads what the window shows (the picture and the overlay set last) as RGBA bytes, row by row
 * from the top, without presenting. width and height get the window's size. rgba_out may be
 * null to ask only for the size, else it holds width * height * 4 bytes. Waits for submitted
 * frames first. For captures. Z_ERROR_UNSUPPORTED in a context without a window. */
int zr_context_read_window(ZrContext *c, int *width, int *height, void *rgba_out);
/* Frames executed so far. */
uint64_t zr_context_frames(ZrContext *c);
/* Frames submitted so far. A read made now sees the last of them, also with a render thread
 * that has not executed it yet. */
uint64_t zr_context_submitted(ZrContext *c);
/* 1 for a context with a render thread. */
int zr_context_threaded(ZrContext *c);
/* Moves up to max of the times between two presents recorded since the last call, in
 * microseconds and in order, to out_us, and returns their number. At most 8192 are kept. */
int zr_context_take_present_intervals(ZrContext *c, uint32_t *out_us, int max);

/* Frame. Built on a game thread. */
ZrFrame *zr_frame_begin(ZrContext *c);
/* Takes the frame. It is drawn into the game target and shown. In a threaded context this
 * waits until the frame before has been executed and presented, hands the frame over and
 * returns before it is drawn. */
void zr_frame_submit(ZrFrame *frame);
/* The context a frame belongs to. */
ZrContext *zr_frame_context(ZrFrame *f);
/* One slot for the service that draws scenes into the frame (zr_scene.h). The frame calls
 * destroy on the data when it is freed, which can happen on the render thread. Like the
 * rest of a frame under construction, the slot is for the thread that builds the frame. */
void *zr_frame_scene_slot(ZrFrame *f);
void zr_frame_set_scene_slot(ZrFrame *f, void *data, void (*destroy)(void *));
/* Layers of a frame's picture. Every draw recorded in a frame belongs to the layer current
 * when it was recorded. A frame starts in the scene layer.
 *   ZR_LAYER_SCENE      the 3D scene and what the game draws within it
 *   ZR_LAYER_EFFECTS    effects that stand in the world and are drawn without writing depth
 *                       (particles, trails, effect objects)
 *   ZR_LAYER_INTERFACE  text, windows, menus, gauges and other screen-anchored interface
 *   ZR_LAYER_POST       full-screen passes over everything drawn before (fades, line mixing)
 * The marks only name the draws: the picture is drawn in the order of the draws, as without
 * them. A layer can be entered and left several times in a frame, and marks nest: an end
 * returns to the layer that was current at its begin. */
enum { ZR_LAYER_SCENE = 0, ZR_LAYER_EFFECTS = 1, ZR_LAYER_INTERFACE = 2, ZR_LAYER_POST = 3, ZR_LAYER_COUNT = 4 };
/* Begins a layer in the frame and ends it. Up to 8 marks can be open at once: a begin beyond
 * them still counts for its end but changes nothing, and an end without a begin is ignored.
 * Both accept a null frame. For the thread that builds the frame. */
void zr_frame_layer_begin(ZrFrame *f, int layer);
/* Keeping draws for later frames. A game that advances in steps shorter than its logic frames
 * has code that draws once per logic frame, and the frames between need those draws again.
 * zr_frame_keep_begin marks a place in the frame, and zr_frame_keep_end keeps the plain 2D draws
 * recorded since then under a slot of the context, with their state, texture and layer, in
 * place of what the slot held. zr_frame_keep_replay records a slot's draws again in another
 * frame, at the place of the call. A kept draw names its texture: the texture must still exist
 * when it is replayed. zr_context_keep_clear empties a slot, or every slot with -1. All accept a
 * null frame. For the thread that builds the frames. */
enum { ZR_KEEP_SLOTS = 32 };
void zr_frame_keep_begin(ZrFrame *f);
void zr_frame_keep_end(ZrFrame *f, int slot);
void zr_frame_keep_replay(ZrFrame *f, int slot);
void zr_context_keep_clear(ZrContext *c, int slot);
void zr_frame_layer_end(ZrFrame *f);
/* The layer current in the frame now. */
int zr_frame_layer(const ZrFrame *f);
/* Enables or suppresses cinematic post-processing (depth of field, lens flare)
 * for the current frame. Enabled by default; menu and battle-result screens pass 0 so 3D menu
 * backdrops and previews are never blurred or flared. */
void zr_frame_set_cinema(ZrFrame *f, int enabled);
/* Blocks until every submitted frame has been executed. */
void zr_context_finish(ZrContext *c);
/* Keeps showing the last frame: frames submitted while held are executed but not shown.
 * The switch is read when a frame is submitted. A held frame still draws into the game
 * target, which zr_target_read and captures see, and the window gets the picture shown
 * before the hold again (with the current overlay). ZR_SOURCE_SHOWN reads that picture. */
void zr_frame_hold(ZrContext *c, int enabled);
/* The display mixes the picture with a copy of itself moved up by lines rows, the picture with
 * the share weight / 255 and the copy with the rest, as a console blends two display circuits
 * that read one picture a line apart. lines 0 or weight 255 for the picture alone. The setting
 * is read when a frame is submitted, applies when that frame is shown and is subject to
 * ZrPresentOptions.line_blend. Captures and zr_target_read never see it. */
void zr_frame_line_blend(ZrContext *c, int lines, int weight);
/* The lines and the weight set last, for checks. Either pointer may be null. */
void zr_frame_line_blend_get(const ZrContext *c, int *lines, int *weight);
/* rgba: red in the low byte. The alpha byte goes to the target's alpha, its top bit to the mask. */
void zr_clear(ZrFrame *f, int color, int depth, uint32_t rgba);

void zr_2d_set_state(ZrFrame *f, const ZrState *state);
/* The anchor of the 2D draws that follow whose state names none (ZR_ANCHOR_CENTRE): a caller
 * sets it around the draws of an element and sets ZR_ANCHOR_CENTRE again after them. A frame
 * starts with ZR_ANCHOR_CENTRE. Accepts a null frame. */
void zr_frame_set_anchor(ZrFrame *f, int anchor);
/* A rectangle between two corners. It takes color, depth and fog from the second corner. */
void zr_2d_sprite(ZrFrame *f, const Zr2dVertex corners[2]);
void zr_2d_triangles(ZrFrame *f, const Zr2dVertex *vertices, int count);
/* Triangles whose corners are given by indices into vertices, three per triangle in drawing
 * order. Draws what zr_2d_triangles draws with the indexed vertices one after another. */
void zr_2d_indexed(ZrFrame *f, const Zr2dVertex *vertices, int vertex_count, const uint32_t *indices, int index_count);
void zr_2d_strip(ZrFrame *f, const Zr2dVertex *vertices, int count);
void zr_2d_fan(ZrFrame *f, const Zr2dVertex *vertices, int count);
void zr_2d_lines(ZrFrame *f, const Zr2dVertex *vertices, int count); /* pairs */

/* Copies the game target as it is at this point of the frame into a capture slot. */
void zr_target_capture(ZrFrame *f, int slot);
/* The same for the draws of this frame alone: the copy is left out when nothing after it in the
 * frame reads the slot (a draw of it, a page drawn into it, a capture of a page open in it, the glow
 * of it), so the slot may hold an older picture for later frames. */
void zr_target_capture_for_frame(ZrFrame *f, int slot);
/* The same for a part of the picture: only the pixels of the rectangle are copied (in pixels of the
 * original's picture, whose left edge is 0: a wider picture has some below 0 and from ZR_GAME_WIDTH
 * on), and the rest of the slot holds what it held. For draws that read the picture at their own place, as the
 * passes of a shadow volume do: a copy of the whole picture for each costs more than they do. */
void zr_target_capture_area(ZrFrame *f, int slot, float x0, float y0, float x1, float y1);
/* Reads pixels of the last executed frame's game target in the game's picture units: x, y, width
 * and height are pixels of the ZR_GAME_WIDTH by ZR_GAME_HEIGHT picture whatever the internal
 * resolution. A larger target gives, for each picture pixel, the target pixel whose sample lies
 * nearest to that pixel's own sample point (zr_target_pixel): what the original rasterised there,
 * without any filtering. Waits for submitted frames first. For the game's own read-backs. */
int zr_target_read(ZrContext *c, int x, int y, int width, int height, void *rgba_out);
/* The pixel of a target of target_size that samples the drawing space nearest to the point
 * position (in units of a drawing space of space_size): floor(position * target / space + 1/2),
 * clamped to the target. */
int zr_target_pixel(double position, int space_size, int target_size);

/* What zr_target_read_from and zr_target_size address. */
enum {
    ZR_SOURCE_FRAME = 0,   /* the game target of the last executed frame (what zr_target_read reads) */
    ZR_SOURCE_SHOWN = 1,   /* the picture on screen: the last frame that was not held */
    ZR_SOURCE_CAPTURE = 2, /* a capture slot, given by index */
    ZR_SOURCE_AUX = 3,     /* the auxiliary target used last */
    /* The picture of the debug views (zr_views.h) when a view is on, else ZR_SOURCE_SHOWN */
    ZR_SOURCE_VIEW = 4
};
/* Reads pixels of a source as RGBA bytes, row by row from the top, in the source's own pixels (a
 * game target of a raised internal resolution has more than the picture: zr_target_size).
 * Alpha is as the target stores it: 255 for the original's 128. Waits for submitted frames
 * first. Z_ERROR_RANGE for a source that does not exist or a rectangle outside it. For tests and
 * screenshots. */
int zr_target_read_from(ZrContext *c, int source, int index, int x, int y, int width, int height, void *rgba_out);
int zr_target_size(ZrContext *c, int source, int index, int *width, int *height);
/* Reads a part of ZR_SOURCE_FRAME or ZR_SOURCE_SHOWN brought down to width x height by the area filter
 * (every source pixel under a pixel of the result, weighted by the share of it that pixel covers,
 * colours averaged in linear light), as RGBA bytes row by row from the top. rect is x0, y0, x1, y1 in
 * the pixels zr_target_size gives, fractions allowed; a supersampled picture is brought down from its
 * full size, so the result keeps all of its detail. The part must lie inside the picture and be at
 * least as large as the result along each side, and the result at most 4096 pixels a side. Waits
 * for submitted frames first. Z_ERROR_RANGE for a source or a rectangle that does not qualify,
 * Z_ERROR_UNSUPPORTED when the device cannot run the filter. For pictures of the frame kept beside
 * a save. */
int zr_target_read_area(ZrContext *c, int source, const float rect[4], int width, int height, void *rgba_out);
/* The extra outputs (ZR_GPU_OUTPUT_ of zr_gpu.h) are drawn beside the game target only while a
 * reader asks for them: captures of the outputs, a test, a feature of the picture that reads them.
 * zr_context_outputs_ask adds a request for each kind of a set (bit k: kind k) and returns the set
 * the device can draw; zr_context_outputs_release takes the requests back. The frames begun while a
 * kind has a request draw it, and once none has, its texture is freed. From any thread. */
int zr_context_outputs_ask(ZrContext *c, int kinds);
void zr_context_outputs_release(ZrContext *c, int kinds);
/* Reads the extra output of a kind (ZR_GPU_OUTPUT_ of zr_gpu.h) that the frame executed last left
 * beside the game target: its pixels as stored, zr_gpu_format_bytes of the kind's format each, row
 * by row from the top, at the game target's size. With out null, only the size. Waits for
 * submitted frames first. Z_ERROR_UNSUPPORTED when the game target has no output of that kind:
 * the device cannot draw it, or no reader asked for it (zr_context_outputs_ask).
 * For tests and debug pictures. */
int zr_target_read_output(ZrContext *c, int kind, int *width, int *height, void *out);

/* Improvements of the picture beyond the original's, each off by default (video.dither,
 * video.occlusion, video.glow_light): with all off nothing of them runs and the picture is the
 * original's. See zr_picture.h of the render services.
 *   dither            noise below one level in the scene's and the effects' draws, in the passes
 *                     below and at presentation, so that smooth gradients do not round into bands
 *   occlusion         ambient occlusion of the scene's surfaces, applied after the frame's last
 *                     draw that writes depth into the game target, so that the glow, the effects
 *                     and the blended draws after it are not darkened
 *   occlusion_map     its strength on the places, whose light is painted (0 to 1)
 *   occlusion_object  its strength on characters and objects (0 to 1)
 *   occlusion_radius  its reach for creases and contacts, in heights of a standing character
 *                     (zr_picture::kCharacterHeight); the scene's larger shapes reach six times as far
 *   glow              the parts the game draws into its glow (zr_frame_glow) light the surfaces
 *                     around them, and their bloom is the original glow's halo drawn smoothly at
 *                     the picture's resolution
 *   glow_light        the strength of that light on the surfaces (0 to 2)
 *   glow_bloom        the strength of the bloom against the original glow's (0 to 2, 1 the same)
 *   picture_rate      the pictures shown per second, for how long the occlusion's history lasts
 *   antialiasing      the smoothing of edges (ZR_ANTIALIASING_), off by default
 *   antialiasing_level its level (ZR_ANTIALIASING_2X to 8X), what it means for each kind in
 *                     zr_antialiasing_level
 *   reflections       screen-space reflections of the scene on the surfaces that the game draws
 *                     with a reflection strip, laid over the picture and its strip at the point of
 *                     the occlusion (zr_reflect.h of the render services), in the frames whose game
 *                     asks for them (zr_frame_reflections)
 *   reflection_strength their strength (0 to 2, 0.3 default, 1 the share the original gave each strip)
 *   bounce            the places near the surfaces lit by the scene's lights (characters, objects)
 *                     throw their painted colour on them as added light, gathered in screen space at
 *                     the occlusion's point and before it (zr_bounce.h); the places are not changed
 *   bounce_strength   the strength of that light (0 to 2)
 *   bounce_radius     its reach in heights of a standing character (zr_picture::kCharacterHeight)
 *   bounce_scenery    with bounce, the places take a tint of the colours of the other surfaces near
 *                     them too (their neighbours' colour beyond grey), at the same strength
 *   tone_mapping      tone mapping of the HDR game target (ZR_TONE_MAPPING_): classic (0, default)
 *                     keeps the original's [0, 255] lighting and clamps without an extra pass; agx
 *                     and aces unclamp HDR highlights and map the 3D scene, effects and glow before
 *                     the interface layer
 *   materials         material shading model (ZR_MATERIALS_): classic (0, default) keeps the
 *                     original Phong lighting (mod normal/height maps apply with per-pixel
 *                     lighting and roughness maps with reflections; full PBR metallic/roughness
 *                     shading requires pbr); pbr enables GGX specular, physical
 *                     roughness/metallic derivation, character skin subsurface scattering,
 *                     subtle close-up micro-detail, and roughness-aware SSR
 *   dof               physical HDR depth-of-field bokeh (ZR_DOF_), off by default
 *   lens_flare        anamorphic HDR lens flare streaks and ghosts (0 off, 1 on), off by default
 * The occlusion, glow and depth of field ask for the base color output, the bounce for the base
 * color and normal outputs, TAA for the motion output, and the contact shadows for the id output
 * while they are on (zr_context_outputs_ask). From the game thread; from the next frame begun. */
enum {
    ZR_TONE_MAPPING_CLASSIC = 0,
    ZR_TONE_MAPPING_AGX = 1,
    ZR_TONE_MAPPING_ACES = 2,
    ZR_TONE_MAPPING_COUNT = 3
};

enum {
    ZR_MATERIALS_CLASSIC = 0,
    ZR_MATERIALS_PBR = 1,
    ZR_MATERIALS_COUNT = 2
};

enum {
    ZR_DOF_OFF = 0,
    ZR_DOF_CUTSCENES = 1,
    ZR_DOF_ON = 2,
    ZR_DOF_COUNT = 3
};

/* Optional scaling filter for movie draws (video.fmv_filter). Original keeps each game's own
 * sampling (bilinear in Episode I, nearest in Episodes II and III). */
enum {
    ZR_FMV_FILTER_ORIGINAL = 0,
    ZR_FMV_FILTER_BILINEAR = 1,
    ZR_FMV_FILTER_BICUBIC = 2,
    ZR_FMV_FILTER_LANCZOS = 3,
    ZR_FMV_FILTER_COUNT = 4
};

typedef struct ZrPictureOptions {
    int dither;
    int occlusion;
    float occlusion_map, occlusion_object, occlusion_radius;
    int glow;
    float glow_light, glow_bloom;
    int picture_rate;
    int antialiasing;
    int antialiasing_level;
    int reflections;
    float reflection_strength;
    int bounce;
    float bounce_strength, bounce_radius;
    int bounce_scenery;
    int tone_mapping;
    int materials;
    int dof;
    int lens_flare;
    int fmv_filter; /* ZR_FMV_FILTER_ */
} ZrPictureOptions;

/* The kinds of anti-aliasing (video.antialiasing).
 *   SSAA  the frame is drawn that many times larger on each side and brought down to its place
 *         by the area filter: every source pixel under a pixel of the window, weighted by the
 *         share of it the pixel covers, averaged in linear light. Captures and the picture hashes
 *         read the game target brought down the same way to the size without the factor.
 *   SMAA  the morphological anti-aliasing of Jimenez et al. (SMAA 1x) over the scene, after the
 *         frame's last draw of the scene that writes depth: the effects, the glow and the
 *         interface drawn after it are not touched.
 *   TAA   the scene moves by a different part of a pixel at every picture, and the pictures
 *         before, followed by the motion output, are mixed into the new one at the same point
 *         as SMAA. */
enum {
    ZR_ANTIALIASING_OFF = 0,
    ZR_ANTIALIASING_SSAA = 1,
    ZR_ANTIALIASING_SMAA = 2,
    ZR_ANTIALIASING_TAA = 3,
    ZR_ANTIALIASING_KINDS
};
enum { ZR_ANTIALIASING_2X = 0, ZR_ANTIALIASING_4X = 1, ZR_ANTIALIASING_8X = 2, ZR_ANTIALIASING_LEVELS };
/* What a level means for each kind, about that many samples for each pixel in all of them:
 *   supersample   SSAA: the factor on each side, 1.5, 2 or 3 (2.25, 4 or 9 pixels drawn for one)
 *   smaa_quality  SMAA: the preset of the reference, 1 medium, 2 high, 3 ultra
 *   taa_positions TAA: the positions of the jitter, 2, 4 or 8, and the share of the new picture
 *                 in the mix, 1 / positions (at least 1 / 8) */
typedef struct ZrAntialiasingLevel {
    float supersample;
    int smaa_quality;
    int taa_positions;
} ZrAntialiasingLevel;
void zr_antialiasing_level(int level, ZrAntialiasingLevel *out);
void zr_context_set_picture_options(ZrContext *c, const ZrPictureOptions *options);
void zr_context_picture_options(ZrContext *c, ZrPictureOptions *out);
/* Builds the device's draw programs and active picture/effect/post-processing programs that the
 * frames can need with the lighting, the shadows and the picture's options set so far
 * (zr_gpu_warm_draw_programs plus the active occlusion, glow, anti-aliasing, tone mapping,
 * cinematic, bounce, contact-shadow and reflection passes), on a device where warm-up is enabled
 * (zr_gpu_warm_up_pays), so that the frames of the game do not wait for them.
 * reflections and glow say that the game's frames ask for the reflections (zr_frame_reflections)
 * and give glowing parts (zr_frame_glow), as the game's picture additions tell. With the
 * reflections' option on, the programs of the scene's passes are built for both sets of extra
 * outputs of such a game, without the reflections' (a frame none of whose surfaces reflects) and
 * with them; the glow's option counts for the output it reads only in a game that gives glowing
 * parts. Waits for the submitted frames. From the game thread, at a moment it waits anyway (the
 * session calls it at start-up, after the display settings and before its first turn). The
 * programs are built in the float mode of game code (zrt_float_mode_enter), whatever the caller's:
 * the frames of a game build theirs in it, and a program built under another rounding draws single
 * pixels a level apart. between and user as for zr_gpu_warm_draw_programs; between is called in
 * the caller's float environment. Returns the number of draw programs built. A program left out,
 * or needed after a later change of a setting, is built by its first draw. */
int zr_context_warm_draw_programs(ZrContext *c, bool reflections, bool glow, bool (*between)(void *user), void *user);
/* Progress callback for zr_context_warm_programs: called before the first build (done = 0) and as
 * programs finish (0 <= done <= total). Returning false stops the warm-up early. */
typedef bool (*ZrWarmProgressFn)(int done, int total, void *user);
int zr_context_warm_programs(ZrContext *c, bool reflections, bool glow, ZrWarmProgressFn progress, void *user);
/* The glow of a frame: the game drew the parts that glow into the capture slot's page, and the glow
 * of them is drawn here, over the picture: with options.glow, the light they throw on the surfaces
 * around them and their bloom, made by the render services. True when the services draw it, and the
 * game then leaves out its own spreading of the page (the original's pyramid of blurs). False with
 * the option off: the game draws its own. */
bool zr_frame_glow(ZrFrame *f, int slot);
/* The reflections of a frame: the game says, right after zr_frame_begin, that its scene's reflection
 * strips are worth following on the screen. With options.reflections, the frame's surfaces then
 * write the reflect and normal outputs (ZR_GPU_OUTPUT_REFLECT, ZR_GPU_OUTPUT_NORMAL) and the
 * reflections are drawn at the point of the occlusion: true. False with the option off, and nothing
 * of them runs. A game that never calls it (Episode I, whose strips are too faint to show a
 * reflection) asks for no output and pays nothing, whatever the option says. */
bool zr_frame_reflections(ZrFrame *f);

/* The auxiliary target: between begin and end the frame's clears and draws (2D and scene) go
 * to an off-screen target of the given size, in that target's own pixel coordinates (at a raised
 * internal resolution the target has the size times the game target's scale in each direction,
 * and the given size stays its drawing space), with its
 * own depth and mask. It starts empty at each begin: color and alpha 0, farthest depth, mask
 * clear. After the end, draws go to the game target again and ZR_TEXTURE_AUX in a state
 * samples the picture, in this frame and in later ones until the next begin. A begin with
 * another size selects another target. Sizes are limited to 1 to 4096. The pair does not
 * nest. A frame submitted with the target open ends it. */
void zr_target_aux_begin(ZrFrame *f, int width, int height);
void zr_target_aux_end(ZrFrame *f);

/* A page of an effect: a picture other than the frame's, kept in a capture slot, that an effect
 * draws into. Between zr_target_page_begin and zr_target_page_end the clears and draws go into the
 * picture of the capture slot instead of the game target, with the game target's depth and mask,
 * at the game target's size and drawing space; another begin moves them to another slot's page. A
 * capture made meanwhile copies the page (a capture into the page's own slot changes nothing), and
 * a draw cannot sample the page it draws into: the caller copies it into another slot first. The
 * game target keeps the frame's picture all along. The render views and the pick tool leave the
 * page's commands out, as they leave out the auxiliary target. An end without a begin is ignored,
 * and the page ends with the frame. Not inside the auxiliary target. */
void zr_target_page_begin(ZrFrame *f, int slot);
/* Like zr_target_page_begin, but opens the capture slot at 1x game resolution (picture_width x
 * ZR_GAME_HEIGHT) with no depth or mask attachment. For effects whose blur pyramids depend on the
 * original texel density. */
void zr_target_page_begin_native(ZrFrame *f, int slot);
void zr_target_page_end(ZrFrame *f);
/* Box-downsamples a capture slot into a 1x game-resolution capture slot (picture_width x
 * ZR_GAME_HEIGHT) using a multi-tap bilinear average over each destination texel's footprint. */
void zr_target_downsample(ZrFrame *f, int from_slot, int to_slot);

/* Shifted copies of a capture added into the page of an effect in one pass (the chains of the glow
 * of Episode II): what count zr_2d_sprite calls of the state would draw, one after another, with
 * the corners moved by offsets[i] whole units in x and y. The state adds the copies with its fixed
 * alpha (ZR_BLEND_FIXED_ADD) in whole levels (integer_color), samples a capture slot linearly and
 * clamped with ZR_TFX_MODULATE, writes red, green and blue alone and tests nothing; the corners
 * give one color (that of the second). Returns false, drawing nothing, for another state, outside
 * a page (zr_target_page_begin), while draws are kept (zr_frame_keep_begin) or for more than
 * ZR_FX_COPIES_MAX copies. */
enum { ZR_FX_COPIES_MAX = 8 };
bool zr_fx_add_copies(ZrFrame *f, const ZrState *state, const Zr2dVertex corners[2], const int16_t offsets[][2],
                      int count);

/* Draws a capture slot over the whole current target. uv_rect is the part of the capture as
 * u0, v0, u1, v1 from 0 to 1, or null for all of it. state gives blend, tests and filtering,
 * its texture reference is replaced by the slot. A null state is an opaque copy without
 * filtering that takes alpha from rgba. rgba is the vertex color: 128 per channel leaves the
 * capture as it is under ZR_TFX_MODULATE. The frame's 2D state is left as it was. */
void zr_fx_draw_capture(ZrFrame *f, int slot, const ZrState *state, const float uv_rect[4], uint32_t rgba);
/* One piece of a capture drawn as a rectangle. */
typedef struct ZrFxRect {
    int32_t x0, y0, x1, y1; /* destination corners, 4 fraction bits */
    float u0, v0, u1, v1;   /* the part of the capture, 0 to 1 */
    uint32_t rgba;
    uint32_t z;
} ZrFxRect;
/* The same for a list of rectangles with one state: a capture cut into cells that move,
 * shrink or fade on their own. */
void zr_fx_draw_capture_rects(ZrFrame *f, int slot, const ZrState *state, const ZrFxRect *rects, int count);

/* Runtime images: decoded pictures, movie frames, generated textures. RGBA, alpha on the
 * original scale. May be called from a game thread: the work is done with the next frame. */
ZrImage *zr_image_create(ZrContext *c, int width, int height);
void zr_image_update(ZrImage *image, const void *rgba_pixels); /* the pixels are copied */
/* An image with levels - 1 smaller levels, level n of each side halved n times, at least 1. Its
 * updates take the pixels of every level, level 0 first, one after the other. Draws sample level 0
 * unless the scene asks for a level (zr_frame_scene_texture_levels). */
ZrImage *zr_image_create_levels(ZrContext *c, int width, int height, int levels);
/* An update of an image with levels levels from now on (level 0 first, one after the other), which
 * replaces its texture with one of that many levels. The image's level 0 must stay what it was. */
void zr_image_update_levels(ZrImage *image, int levels, const void *rgba_pixels);
void zr_image_destroy(ZrImage *image);
/* Marks an image as carrying decoded movie frames so video.fmv_filter applies when it is drawn. */
void zr_image_set_movie(ZrImage *image, bool movie);
/* The image's own size, the one it was made with: a replacement stored larger (zr_image_update_twin)
 * does not change it, and every texture coordinate is computed for it. */
void zr_image_size(const ZrImage *image, int *width, int *height);
/* The integer scale factor of the image's active replacement (zr_image_update_twin), or 1 when
 * using the image's original pixels or a 1x replacement (and 1 for a null image). */
int zr_image_scale(const ZrImage *image);

/* ---- Image replacement (docs/base/texture-replacement.md) ----
 *
 * The images made from the pixels of the twins can be replaced by pictures a mod holds, one PNG per
 * image, by the game path of the file the twin belongs to and the image's index in the twin:
 * <path>.edit\NN.png through the file system (data\char\pc\kosmos.xtx.edit\03.png), in the folder of the
 * path's editable forms (zmod.h), so that the highest mount that holds a picture wins and mods that
 * replace different pictures of one file combine. */

/* Where an image of a twin comes from. */
typedef struct ZrTwinImage {
    /* The game path of the file or member the twin belongs to, as the twin's path entry names it
     * (data\char\pc\kosmos.xtx, data\scene\ST0210.a#2, data\char\pc\kosmos.lex#set): null when the
     * code that made the image does not know it, and the image is then neither replaced nor dumped. */
    const char *path;
    int index; /* the image's place in the twin, from 0 */
    /* What the image is, for the dump's index: its window, palette and the like. May be null. */
    const char *window;
} ZrTwinImage;
/* The characters of a picture's name with its terminating zero. */
enum { ZR_TWIN_IMAGE_NAME_CHARS = 16 };
/* The name of picture index of a twin in its file's folder: the index in decimal with at least two
 * digits, and .png (03.png, 41.png, 120.png). */
void zr_twin_image_name(int index, char name[ZR_TWIN_IMAGE_NAME_CHARS]);
/* The alpha scale of a picture's PNG, decided by the original picture alone, so that the export and
 * the loading of a replacement agree without anything stored in the file. A picture whose alpha
 * stays within 0 to 128 (128 opaque on the original's scale) is written with the ordinary scale, 255
 * opaque. A picture with an alpha above 128 (beyond opaque: the original's blending takes it as a
 * factor above one) keeps the original's values as they are, 128 being opaque, since the ordinary
 * scale has no room above opaque. True for the second kind. */
bool zr_image_png_keeps_alpha(const void *rgba, int width, int height);
/* The alpha of a replacement's PNG on the original's scale. With keeps (zr_image_png_keeps_alpha of
 * the original picture) it is the value itself; otherwise the nearest whole value of alpha * 128 /
 * 255, a half up. */
uint8_t zr_image_alpha_from_png(uint8_t alpha, bool keeps);
/* The alpha of the original's scale in a PNG: with keeps the value itself; otherwise the nearest
 * whole value of alpha * 255 / 128, a half up, which every value from 0 to 128 comes back from
 * unchanged through zr_image_alpha_from_png. */
uint8_t zr_image_alpha_to_png(uint8_t alpha, bool keeps);
/* Writes a picture (alpha on the original's scale) as an RGBA PNG, its alpha on the scale that
 * zr_image_png_keeps_alpha chooses for it. Z_OK or Z_ERROR_IO. */
int zr_image_write_png(const char *path, int width, int height, const void *rgba);
/* Writes RGBA pixels as a PNG exactly as given, the alpha included, as an image editor saves a picture
 * it opened. Z_OK or Z_ERROR_IO. */
int zr_image_write_png_as_is(const char *path, int width, int height, const void *rgba);
/* Decodes a PNG held in memory into RGBA, 8 bits per channel, its alpha as the file has it (0 to
 * 255); a picture of fewer channels is expanded. Z_OK with the pixels in *rgba, which
 * zr_image_free_png frees, or Z_ERROR_FORMAT. channels and sixteen, when not null, receive the
 * channels the file holds and whether it has 16 bits per channel. */
int zr_image_read_png(const void *png, size_t size, int *width, int *height, int *channels, bool *sixteen,
                      uint8_t **rgba);
void zr_image_free_png(uint8_t *rgba);
/* Whether a PNG or DDS held in memory may replace a picture of width by height pixels, by the rule
 * zr_image_update_twin applies: 8-bit RGBA PNG or supported color DDS (BC1/BC2/BC3/BC7/RGBA8/BGRA8/
 * RGBX8/BGRX8/RGB8/BGR8), the picture's size times one whole factor on both sides, no side above
 * 8192. Z_OK with the factor in *scale (when not null), or Z_ERROR_FORMAT with the reason in why. */
int zr_image_check_replacement(const void *data, size_t size, int width, int height, int *scale, char *why,
                               size_t why_size);
/* Checks whether data (size bytes) is accepted as a companion PBR data map (_n, _r, _m, _orm, _h)
 * for a picture of width x height: 8-bit 1- to 4-channel PNG or supported 2D UNORM DDS (including
 * BC1/BC2/BC3/BC4/BC5/BC7), whole integer scale on both sides, at most 8192 a side. */
int zr_image_check_companion(const void *data, size_t size, int width, int height, int *scale, char *why,
                             size_t why_size);
/* The file system the context's images look their replacements up in (null for none). It is asked
 * once, here, whether a mount above the game's packs (ZFS_OVERRIDE_PRIORITY and up) holds a .png
 * or .dds file: without one no picture is looked up and an update of a twin's image costs what
 * zr_image_update costs. The file system must outlive the context. Mount the mods before. */
void zr_context_set_image_files(ZrContext *c, ZfsSystem *files);
/* A folder that receives every picture given to zr_image_update_twin from now on, in the layout of
 * a mod folder: folder/textures/<path as folders>/NN.png with its alpha from 0 to 255, and a line per
 * picture in folder/textures/<path>/index.txt (its name, size, window and palette). A picture whose file
 * exists already is not written again, so several runs into one folder gather their pictures. Null
 * or empty stops the dump. */
void zr_context_set_image_dump(ZrContext *c, const char *folder);
/* Whether the context's twins' images are looked up or dumped, so that the game path of a twin is
 * of use: code that must work to find the path of a twin (zr_texture_set_set_path) does it only then. */
bool zr_context_images_named(ZrContext *c);
/* zr_image_update for an image made from a twin's pixels (rgba is its level 0 followed by its
 * smaller levels, as zr_image_update takes them). With a replacement found for the picture the image
 * is stored as the replacement, its own size times the replacement's factor, and an image with levels
 * gets levels made from the replacement in place of its own; zr_image_size and the drawing's texture
 * coordinates keep the own size. A replacement that is not an 8-bit RGBA PNG, or whose size is not
 * the own size times one whole factor on both sides, is refused with a line on the log naming the
 * file and why, and the image keeps its pixels. twin says where the picture comes from (null as a
 * null path). A later zr_image_update of the image stores the given pixels at the own size again. */
void zr_image_update_twin(ZrImage *image, const void *rgba, const ZrTwinImage *twin);
/* zr_image_update_twin for a grid atlas (columns x rows cells of cell_width x cell_height) whose
 * GPU image adds a clamped edge border of `border` texels on each side of every cell (so the GPU
 * image's own size is columns * (cell_width + 2 * border) by rows * (cell_height + 2 * border)).
 * Replacements and dumps use the unpadded grid size (columns * cell_width by rows * cell_height);
 * both the original unpadded_rgba and any scaled replacement are padded cell-by-cell with their
 * clamped edges before upload so linear filtering never bleeds across neighbouring cells. */
void zr_image_update_twin_padded(ZrImage *image, const void *unpadded_rgba, int columns, int rows, int cell_width,
                                 int cell_height, int border, const ZrTwinImage *twin);

ZOHAR_EXTERN_C_END

#endif
