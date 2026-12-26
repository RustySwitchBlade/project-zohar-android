/* Frames, the 2D interface, runtime images, captures and presentation on the device layer. */
#include "zohar/zr.h"

#include "zr_bounce.h"
#include "zr_cinema.h"
#include "zr_contact.h"
#include "zr_dds.h"
#include "zr_effects_internal.h"
#include "zr_picture.h"
#include "zr_reflect.h"
#include "zr_replace.h"
#include "zr_shadow.h"
#include "zr_views_internal.h"
#include "zr_vstage.h"
#include "zp_perf_hint.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zp_pace.h"
#include "zohar/zr_phone.h"
#include "zohar/zr_scene.h"
#include "zohar/zrt.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cfenv>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

namespace {

enum class CmdType { Clear, Draw, Capture, AuxBegin, AuxEnd, PageBegin, PageEnd, Glow, Copies, Downsample };

struct Cmd {
    CmdType type = CmdType::Draw;
    /* Clear */
    bool clear_color = false, clear_depth = false;
    uint32_t rgba = 0;
    /* Draw */
    ZrGpuPipelineDesc desc = {};
    ZrGpuDrawParams params = {};
    ZrTextureRef texture = {};
    int sampler = 0;
    uint32_t first = 0, count = 0;
    bool indexed = false; /* first and count address the frame's indices */
    bool card = false;    /* first and count address the indices of the card's vertex stage */
    /* A card draw of a second strip: its vertices lie this far from the strip's own, counted from
     * the end of the card's main vertices (zr_frame_card_draw). */
    bool card_second = false;
    int64_t card_delta = 0;
    /* The second layer's texture and sampler (ZrGpuDrawParams.second), a runtime image or none. */
    ZrTextureRef texture2 = {};
    int sampler2 = 0;
    /* What drew it, for the debug views: a scene item's draw with its record and family, or a
     * 2D draw. */
    bool scene = false;
    /* A scene draw whose vertices carry what the extra outputs know of them (ZrGpuSurface), and
     * whether it writes the outputs that describe a surface (normal, base color, identity) or the
     * motion alone. */
    bool surface = false, surface_outputs = false;
    int8_t family = -1;
    int32_t item = -1;
    uint32_t tag = 0;               /* the caller's tag of a 2D draw (zr_frame_set_tag), while the frame is kept */
    uint8_t layer = ZR_LAYER_SCENE; /* the frame's layer when the draw was recorded */
    /* A draw, clear or capture made into a page of an effect (zr_target_page_begin). */
    bool page = false;
    /* PageBegin: opens the page at 1x native drawing-space resolution without depth/mask. */
    bool page_native = false;
    /* The anchor of a 2D draw (ZR_ANCHOR_). A scene draw has none: 255. */
    uint8_t anchor = 255;
    /* A 3D world-projected effect draw (zr_frame_effect_draw). */
    bool world_effect = false;
    /* True when the draw's ZrState had alpha_fail == ZR_AFAIL_KEEP (no inverted companion draw). */
    bool alpha_fail_keep = false;
    /* Capture, PageBegin, Glow, Copies and Downsample: the slot (Downsample's source is from_slot). */
    int slot = 0;
    int from_slot = 0;
    /* Copies: its parameters in the frame's copies */
    uint32_t copies = 0;
    /* Capture: for the draws of this frame alone (zr_target_capture_for_frame) */
    bool frame_only = false;
    /* Capture: whether only the area is copied (zr_target_capture_area), in pixels of the picture
     * from its left edge */
    bool partial = false;
    float area[4] = {};
    /* Glow: normalized window (x0, y0, x1, y1) of the frame's active scissor */
    float glow_rect[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    /* AuxBegin: the size the game gave (the target's drawing space) and the target's own size */
    int aux_width = 0, aux_height = 0;
    int aux_target_width = 0, aux_target_height = 0;
};

/* An auxiliary target with its own depth and mask: its size in pixels, and the size the game
 * gave it, its drawing space. */
struct AuxTarget {
    int width = 0, height = 0;
    int space_width = 0, space_height = 0;
    ZrGpuTexture *color = nullptr, *depth = nullptr;
    uint64_t last_frame = 0;
};

const int kAuxMaxSize = 4096;
/* An auxiliary target scaled with the game target stays within the device's usual limit. */
const int kAuxMaxScaled = 8192;
const size_t kAuxMaxTargets = 8;

struct ImageOp {
    enum Kind { Update, Destroy } kind;
    ZrImage *image;
    std::vector<uint8_t> pixels;
    /* Optional shared replacement picture read directly when pixels is empty (zero-copy upload). */
    std::shared_ptr<const zr_replace::Picture> source;
    int levels = 0; /* the levels of an update of zr_image_update_levels, 0 for the image's own */
    /* The size of the pixels' level 0: the image's own, or its replacement's, which is the own size
     * times scale (zr_image_update_twin). */
    int width = 0, height = 0;
    int scale = 1;
    int gpu_format = ZR_GPU_FORMAT_RGBA8;
    bool alpha_norm = false;
    int alpha_high = -1; /* precomputed max alpha byte on RGBA8 level 0, or -1 if unknown */
    /* Optional linear PBR companion maps (normal map and packed RMH map) attached to this update. */
    std::shared_ptr<const zr_replace::Picture> pbr_normal;
    std::shared_ptr<const zr_replace::Picture> pbr_rmh;
};

/* The arrays of a frame, kept for the next frames when it is freed. */
struct FrameArrays {
    std::vector<ZrGpuVertex> vertices, seconds;
    std::vector<ZrGpuSurface> surface;
    std::vector<uint32_t> indices; /* into vertices */
    std::vector<Cmd> commands;
    std::vector<Zr2dVertex> placed_scratch;
};
const size_t kSpareArrays = 2;       /* a frame being drawn and one being built */
const size_t kPresentHistory = 8192; /* present intervals kept until they are taken */

/* One GPU draw that a state expands to. */
struct Variant {
    ZrGpuPipelineDesc desc;
    ZrGpuDrawParams params;
};

struct BlendMap {
    uint8_t enable, a, b, c, d, premultiply;
};

const BlendMap kBlend[ZR_BLEND_COUNT] = {
    {0, 0, 0, 0, 0, ZR_PREMULTIPLY_NONE},                                 /* none */
    {1, ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_CD, ZR_PREMULTIPLY_NONE}, /* normal */
    /* The additive and subtractive forms scale the source in the fragment stage, which also
     * serves factors above 1.0. */
    {1, ZR_SEL_CS, ZR_SEL_ZERO, ZR_SEL_ONE, ZR_SEL_CD, ZR_PREMULTIPLY_ALPHA},   /* add */
    {1, ZR_SEL_ZERO, ZR_SEL_CS, ZR_SEL_ONE, ZR_SEL_CD, ZR_PREMULTIPLY_ALPHA},   /* subtract */
    {1, ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_FIX, ZR_SEL_CD, ZR_PREMULTIPLY_NONE},      /* fixed */
    {1, ZR_SEL_CS, ZR_SEL_ZERO, ZR_SEL_ONE, ZR_SEL_CD, ZR_PREMULTIPLY_FIX},     /* fixed add */
    {1, ZR_SEL_ZERO, ZR_SEL_CS, ZR_SEL_ONE, ZR_SEL_CD, ZR_PREMULTIPLY_FIX},     /* fixed subtract */
    {1, ZR_SEL_CD, ZR_SEL_ZERO, ZR_SEL_AS, ZR_SEL_ZERO, ZR_PREMULTIPLY_NONE},   /* darken */
    {1, ZR_SEL_CD, ZR_SEL_ZERO, ZR_SEL_FIX, ZR_SEL_ZERO, ZR_PREMULTIPLY_NONE},  /* darken fixed */
    {1, ZR_SEL_CD, ZR_SEL_ZERO, ZR_SEL_FIX, ZR_SEL_CS, ZR_PREMULTIPLY_NONE},    /* darken fixed add */
    {1, ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_ZERO, ZR_PREMULTIPLY_NONE},     /* difference */
    {1, ZR_SEL_ZERO, ZR_SEL_ZERO, ZR_SEL_AS, ZR_SEL_CD, ZR_PREMULTIPLY_NONE},   /* keep */
    {1, ZR_SEL_ZERO, ZR_SEL_ZERO, ZR_SEL_AS, ZR_SEL_ZERO, ZR_PREMULTIPLY_NONE}, /* zero */
    {1, ZR_SEL_CD, ZR_SEL_CS, ZR_SEL_AD, ZR_SEL_CS, ZR_PREMULTIPLY_NONE},       /* destination alpha */
    {1, ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AD, ZR_SEL_CD, ZR_PREMULTIPLY_NONE},       /* by destination alpha */
    {1, ZR_SEL_CS, ZR_SEL_ZERO, ZR_SEL_AD, ZR_SEL_CD, ZR_PREMULTIPLY_NONE},     /* add by destination alpha */
    {1, ZR_SEL_ZERO, ZR_SEL_CS, ZR_SEL_AD, ZR_SEL_CD, ZR_PREMULTIPLY_NONE},     /* subtract by destination alpha */
    {1, ZR_SEL_CS, ZR_SEL_ZERO, ZR_SEL_AS, ZR_SEL_ZERO, ZR_PREMULTIPLY_NONE},   /* source by alpha */
};

int log_channel() {
    static const int channel = zlog_channel("render");
    return channel;
}

} // namespace

struct ZrImage {
    ZrContext *context = nullptr;
    int width = 0, height = 0;
    int levels = 1; /* zr_image_create_levels */
    int scale = 1;  /* integer scale of the active replacement (zr_image_update_twin), 1 when original */
    ZrGpuTexture *texture = nullptr;     /* owned by the render side */
    ZrGpuTexture *normal_tex = nullptr;  /* optional linear tangent-space normal map (_n) */
    ZrGpuTexture *pbr_rmh_tex = nullptr; /* optional linear packed roughness/metallic/height map */
    /* The replacement the last update took (zr_image_update_twin), kept only while mip levels may
     * still be generated later. Once full mip levels are uploaded, replacement is released and
     * replaced_complete stays true so zr_image_replaced_levels returns true without holding CPU RAM. */
    std::shared_ptr<const zr_replace::Picture> replacement;
    bool replaced_complete = false;
    bool movie = false; /* carries decoded movie frames (zr_image_set_movie) */
    /* The lowest alpha byte in the low byte and the highest in the next, over every update so
     * far (0x00FF before the first), so that it holds whichever update a draw sees. */
    std::atomic<uint32_t> alpha_range{0x00FFu};
};

struct ZrFrame {
    ZrContext *context = nullptr;
    std::vector<ZrGpuVertex> vertices;
    std::vector<Zr2dVertex> placed_scratch;
    /* The parameters of the frame's copies (zr_fx_add_copies), as glow_copies takes them. */
    std::vector<std::array<float, 4 * (3 + ZR_FX_COPIES_MAX)>> copies;
    /* The ZrGpuSurface of the vertices, from the first to the last scene or world effect vertex:
     * what the scene draws write to the extra outputs, and where each scene vertex lies in the
     * world. Only the ranges of surface_ranges (first vertex and count), those of the scene draws,
     * go to the device. The world effects' positions of the frame before are kept here too, though
     * their draws write no output and are not sent. */
    std::vector<ZrGpuSurface> surface;
    std::vector<std::pair<uint32_t, uint32_t>> surface_ranges;
    /* The second-layer vertices of the scene draws with a second layer, at the places of their
     * vertices: only the ranges of second_ranges (first vertex and count) go to the device. */
    std::vector<ZrGpuVertex> seconds;
    std::vector<std::pair<uint32_t, uint32_t>> second_ranges;
    std::vector<uint32_t> indices;
    std::vector<Cmd> commands;
    std::vector<ImageOp> image_ops;
    ZrState state = {};
    /* The second layer of the scene draws from now on (zr_frame_scene_second): its state, the one
     * draw of it that reaches pixels, and its lighting record. */
    bool second_on = false;
    ZrState second_state = {};
    Variant second_variant = {};
    uint32_t second_lighting = 0;
    /* What the last second state given expands to, kept for the runs after it with the same. */
    std::vector<Variant> second_variants;
    ZrState second_variants_state = {};
    bool second_variants_valid = false;
    std::vector<Variant> variants; /* what the current state expands to, per topology */
    int variants_topology = -1;
    bool hold = false; /* the hold switch as it was at submit */
    /* The float environment (rounding and flushing) of the thread that submitted the frame.
     * The render thread takes it while it executes the frame, so that the values it computes
     * for the device are those the submitting thread computes without a render thread. */
    std::fenv_t float_env = {};
    int blend_lines = 0, blend_weight = 255; /* zr_frame_line_blend as it was at submit */
    bool aux_open = false;                   /* draws go to the auxiliary target */
    bool page_open = false;                  /* draws go into a page of an effect */
    bool page_native = false;                /* the open page is 1x native resolution (no depth/mask) */
    int page_slot = -1;                      /* the capture slot of that page */
    int aux_width = 0, aux_height = 0;
    int aux_target_width = 0, aux_target_height = 0;
    /* The game target's size for this frame (the internal resolution when the frame began), and
     * its size without supersampling's factor. */
    int width = ZR_GAME_WIDTH, height = ZR_GAME_HEIGHT;
    int base_width = ZR_GAME_WIDTH, base_height = ZR_GAME_HEIGHT;
    /* The width of the game target's drawing space for this frame (the picture's width), how far
     * it runs beyond the original's on each side, and how far the edge anchors go. */
    int space_width = ZR_GAME_WIDTH, extend = 0, edge = 0;
    /* The anchor of states that name none (zr_frame_set_anchor). */
    int anchor = ZR_ANCHOR_CENTRE;
    /* The state as the caller gave it: the frame's state has its scissor placed. */
    ZrState given_state;
    bool given_valid = false;
    /* What the scene service keeps with the frame (zr_scene.h). */
    void *scene = nullptr;
    void (*scene_destroy)(void *) = nullptr;
    /* What the frame gives to the card's vertex stage, or null. */
    zr_vstage::Frame *vstage = nullptr;
    /* What the frame's shadow passes draw (zr_scene.h, ZR_SHADOWS_DYNAMIC), or null. */
    zr_shadow::Frame *shadow = nullptr;
    /* The current state was set by a scene draw, not by a 2D caller. */
    bool scene_state = false;
    /* The debug views (zr_views.h): what they keep of this frame (zr_views::Level, taken at its
     * start), the scene item whose draws are emitted now and the scene views of the frame. */
    int views_level = 0;
    bool emit_scene = false;
    bool emit_surface = false;      /* the draws emitted now carry their vertices' ZrGpuSurface */
    bool emit_world_effect = false; /* the draws emitted now come from zr_frame_effect_draw */
    bool surface_outputs = false;   /* zr_frame_scene_surface_outputs */
    uint8_t scene_reflect = 0;    /* zr_frame_scene_reflect */
    uint16_t scene_contact = 0;   /* zr_frame_scene_contact */
    bool reflections = false;     /* zr_frame_reflections */
    bool has_reflections = false; /* at least one reflective surface draw writes the reflect output */
    /* The lighting records of the frame's draws lit per pixel (zr_frame_scene_lighting), each once,
     * and the record of the scene draws emitted now: 1 + its index, 0 for none. */
    std::vector<ZrGpuLighting> lighting;
    std::unordered_map<uint64_t, uint32_t> lighting_index;
    uint32_t scene_lighting = 0;
    uint32_t scene_lighting_last = UINT32_MAX; /* the record given last, for the next run */
    /* The level of detail of the scene draws' texture from now on (zr_frame_scene_texture_levels). */
    ZrGpuTextureLevels scene_levels = {};
    int8_t scene_family = -1;
    int32_t scene_item = -1;
    uint32_t tag = 0; /* zr_frame_set_tag, kept with the draws while the views keep the frame */
    std::vector<ZrViewParams> views;
    /* A scene draw went into the game target: later 2D draws that write depth are counted. */
    bool scene_on_target = false;
    /* A movie image draw went into the game target (for video.fmv_filter at 1x resolution). */
    bool has_movie_draw = false;
    /* The number of commands after the last draw of the card's output whose state reached pixels in
     * one draw, that draw being the last command then (zr_frame_card_continue); 0 after any other. */
    size_t card_tail = 0;
    /* The layer draws are recorded in now (zr_frame_layer_begin), the layers to return to and
     * the number of open marks, which can exceed the places kept. */
    uint8_t layer = ZR_LAYER_SCENE;
    uint8_t layer_stack[8] = {};
    int layer_depth = 0;
    /* zr_frame_keep_begin: where the draws being kept start in the frame's arrays, -1 for none. */
    int64_t keep_command = -1;
    size_t keep_vertex = 0, keep_index = 0;
    /* The offset of the scene's vertices in pixels of the target (zr_frame_jitter), and the same in
     * units of the drawing space. */
    float jitter[2] = {0.0f, 0.0f}, jitter_space[2] = {0.0f, 0.0f};
    /* The extra outputs that readers asked for when the frame began (zr_context_outputs_ask), and
     * the subset requested by external readers (tests, --capture-outputs) that read outputs at the
     * end of the frame rather than at scene_point. */
    int outputs_wanted = 0;
    int external_outputs = 0;
    /* The picture's improvements as they were when the frame began (zr_context_set_picture_options),
     * and the main scene view of the frame for the occlusion: the view with a camera whose visible
     * window is largest. */
    ZrPictureOptions picture = {};
    bool cinema_enabled = true;
    bool picture_view_valid = false;
    float picture_view_area = 0.0f;
    ZrViewParams picture_view = {};
    ~ZrFrame() {
        if (scene && scene_destroy)
            scene_destroy(scene);
        delete vstage;
        delete shadow;
    }
};

/* Draws that a frame kept for the frames after it (zr_frame_keep_end): the commands with their
 * vertices and indices, addressed from the start of the kept arrays. */
struct KeptDraws {
    std::vector<Cmd> commands;
    std::vector<ZrGpuVertex> vertices;
    std::vector<uint32_t> indices;
};

/* Whether it pays to draw the depth of the scene's opaque parts first, in a pass of its own. The tiled graphics
 * chips of phones sort out what is hidden by themselves; there the pass only costs a second walk through the
 * scene, and the depth goes out to memory and back in. ZOHAR_ZPREPASS=0 or 1 overrides it, to compare. */
static bool depth_first_pays() {
    static const bool pays = []() {
        if (const char *env = std::getenv("ZOHAR_ZPREPASS"))
            return std::atoi(env) != 0;
#ifdef __ANDROID__
        return false;
#else
        return true;
#endif
    }();
    return pays;
}

/* Whether the scene's draws add the dither's noise themselves. It keeps a gradient from rounding into bands in an
 * 8-bit target. The game target holds 16-bit floats and the last pass dithers on the way to the window
 * (present.wgsl), so there a phone leaves it out: noise is what its card compresses worst. A capture of the
 * picture, which has 8 bits, then rounds without noise: by one level at most, in Episode III's fades. */
static bool scene_dither() {
    static const bool leaves_out = zr_phone_way("ZOHAR_NO_SCENE_DITHER");
    return !leaves_out;
}
/* The same for the passes over a target: whether they dither what they write into it. */
static bool target_dither(const ZrPictureOptions &options, const ZrGpuTexture *target) {
    return options.dither != 0 && (scene_dither() || zr_gpu_texture_format(target) != ZR_GPU_FORMAT_RGBA16F);
}

struct ZrContext {
    KeptDraws kept[ZR_KEEP_SLOTS];
    ZrGpuDevice *gpu = nullptr;
    /* The device draws a second strip as the second layer of its run's draw
     * (zr_gpu_second_layers_supported). */
    bool second_layers = false;
    bool has_window = false;
    int window_width = 0, window_height = 0;
    ZrGpuTexture *targets[2] = {};
    ZrGpuTexture *depth = nullptr;
    /* The extra outputs of the game target (zr_gpu.h), one texture per kind of output_set and
     * null for the others: per-pixel data of the surfaces the scene draws leave in the picture.
     * output_supported is the set the device can draw, chosen once (-1 before the first target);
     * output_set the kinds a reader asks for (zr_context_outputs_ask) as the frame executed last
     * took them, which are drawn; output_requests the readers' requests per kind. */
    ZrGpuTexture *outputs[ZR_GPU_OUTPUT_KINDS] = {};
    int output_supported = -1;
    int output_set = 0;
    std::atomic<uint32_t> output_requests[ZR_GPU_OUTPUT_KINDS] = {};
    std::atomic<uint32_t> internal_output_requests[ZR_GPU_OUTPUT_KINDS] = {};
    /* Makes the output textures of a set at the game target's size, freeing the others (render side). */
    void set_outputs(int set);
    /* Per pass opening of the frame being executed (plan_output_passes): which passes on the game
     * target attach the extra outputs. Kept between frames for its storage. */
    std::vector<uint8_t> output_passes;
    /* The picture's improvements (zr_context_set_picture_options) under picture_mutex, the outputs
     * they ask for, and on the render side the state of their passes. */
    std::mutex picture_mutex;
    ZrPictureOptions picture = {};
    int picture_outputs = 0;
    zr_picture::State *picture_state = nullptr;
    /* The state of the screen-space reflections' passes (render side), made on first use. */
    zr_reflect::State *reflect_state = nullptr;
    uint32_t reflect_idle_frames = 0;
    /* Whether the programs of the reflections are built ahead of the first reflective surface. */
    bool reflect_ahead = false;
    uint32_t secondary_target_idle = 0;
    /* Deferred end-of-frame full-target capture (e.g. X2/X3 SHOWN): kept lazily as a pointer to
     * targets[current_target] and only allocated/copied if the next frame reads it or does not
     * overwrite it. */
    int deferred_capture_slot = -1;
    ZrGpuTexture *deferred_capture_target = nullptr;
    /* The state of the light the scenery throws on the lit surfaces (zr_bounce.h), render side. */
    zr_bounce::State *bounce_state = nullptr;
    /* The state of optional cinematic HDR post-processing (zr_cinema.h), render side. */
    zr_cinema::State *cinema_state = nullptr;
    /* The dither of presentation (video.dither) and FMV filter (video.fmv_filter), for the render side. */
    std::atomic<bool> present_dither{false};
    std::atomic<int> present_fmv_filter{ZR_FMV_FILTER_ORIGINAL};
    /* The offset of the scene's vertices of the frames begun from now on (zr_context_set_jitter). */
    float jitter[2] = {0.0f, 0.0f};
    /* The pictures begun with TAA on, for the position of the next one's offset (game side). */
    uint64_t taa_pictures = 0;
    /* Made on first use at the game target's size, or 1x space_width x ZR_GAME_HEIGHT when capture_native[slot]. */
    ZrGpuTexture *captures[ZR_CAPTURE_SLOTS] = {};
    bool capture_native[ZR_CAPTURE_SLOTS] = {};
    /* The game target's size now (render side), the choice of zr_context_set_resolution and the
     * size that could not be made (not tried again until the choice changes), under options_mutex. */
    int target_width = ZR_GAME_WIDTH, target_height = ZR_GAME_HEIGHT;
    /* The width of the targets' drawing space (render side). */
    int space_width = ZR_GAME_WIDTH;
    int resolution_width = 0, resolution_height = 0;
    int failed_width = 0, failed_height = 0;
    int limited_width = 0, limited_height = 0; /* the last size reduced by the limit, logged once */
    int max_side = 0;
    /* The largest side of a texture the device makes, the limit of supersampling. */
    int device_max_side = 0;
    /* Supersampling: the size of the last supersampled target reduced by a limit (logged once), and
     * the size of the game target of the last executed frame without the factor (render side), which
     * the reads of whole pictures bring the target down to. */
    int supersample_limited_width = 0, supersample_limited_height = 0;
    int base_width = ZR_GAME_WIDTH, base_height = ZR_GAME_HEIGHT;
    int current_target = 0;  /* the target of the last executed frame */
    int shown_target = 0;    /* the target of the last frame that was shown */
    bool shown_once = false; /* a frame was presented: there is a picture to show again */
    std::vector<AuxTarget> aux;
    int aux_current = -1; /* the auxiliary target of the last zr_target_aux_begin */
    bool first_frame = true;
    std::atomic<bool> hold{false};
    std::atomic<uint64_t> present_min_interval{0};       /* zr_context_set_present_min_interval */
    uint64_t ff_last_draw_ns = 0;                        /* render side: last drawn frame time during FFW */
    bool ff_skipped_drawn = false;                       /* render side: a drawn frame was skipped since last draw */
    std::atomic<bool> window_shown{true};                /* zr_context_set_window_shown */
    std::atomic<bool> window_focused{true};              /* zr_context_set_window_focused */
    uint64_t unfocused_present_interval = 0;             /* render side: adaptive skip interval when unfocused */
    uint32_t unfocused_fast_presents = 0;                /* render side: consecutive fast presents while unfocused */
    std::atomic<int> line_blend{255};                    /* zr_frame_line_blend: lines << 8 | weight */
    int shown_blend_lines = 0, shown_blend_weight = 255; /* of the frame on screen */
    bool shown_has_movie = false;                        /* the frame on screen drew a movie image */
    ZpPacer limiter = {};                                /* render side: the frame limiter */
    uint64_t limiter_num = 0, limiter_den = 0;           /* its period as last set */
    std::atomic<uint64_t> frames{0};
    std::atomic<uint64_t> submitted{0};

    /* The time between two presents, kept for zr_context_take_present_intervals. */
    std::mutex present_mutex;
    std::vector<uint32_t> present_us;
    uint64_t last_present_ns = 0;

    std::mutex options_mutex;
    ZrPresentOptions present = {
        ZR_SCALE_FIT, ZR_PRESENT_LINEAR, ZR_VSYNC_ON, ZR_ASPECT_4_3, ZR_LINE_BLEND_GAME, 0, 0, 0, 0};
    int hdr_mode = ZR_HDR_OFF;
    bool hdr_display = false;
    float hdr_paper_white = 200.0f;
    std::atomic<float> hdr_max_nits{0.0f};
    bool present_dirty = true;
    std::vector<ZrGpuUiVertex> overlay_vertices;
    std::vector<uint32_t> overlay_indices;
    std::vector<ZrGpuUiCommand> overlay_commands;
    bool overlay_set = false;
    /* The player's menus (zr_context_set_interface), copied like the overlay. */
    std::vector<ZrGpuStyledVertex> styled_vertices;
    std::vector<uint32_t> styled_indices;
    std::vector<ZrGpuStyledOp> styled_ops;
    std::vector<float> styled_transforms;
    std::vector<ZrGpuStyledFilter> styled_filters;
    std::vector<ZrGpuStyledGradient> styled_gradients;
    bool styled_set = false;
    /* The copied list as the device reads it. Under options_mutex like the copies. */
    ZrGpuStyledList styled_list() const {
        ZrGpuStyledList list = {};
        list.vertices = styled_vertices.data();
        list.vertex_count = static_cast<uint32_t>(styled_vertices.size());
        list.indices = styled_indices.data();
        list.index_count = static_cast<uint32_t>(styled_indices.size());
        list.ops = styled_ops.data();
        list.op_count = static_cast<uint32_t>(styled_ops.size());
        list.transforms = styled_transforms.data();
        list.transform_count = static_cast<uint32_t>(styled_transforms.size() / 16);
        list.filters = styled_filters.data();
        list.filter_count = static_cast<uint32_t>(styled_filters.size());
        list.gradients = styled_gradients.data();
        list.gradient_count = static_cast<uint32_t>(styled_gradients.size());
        return list;
    }

    std::mutex ops_mutex;
    std::vector<ImageOp> pending_ops; /* image work recorded since the last submitted frame */
    /* The replacements of the twins' images and their dump (zr_context_set_image_files), null until
     * one of them is set. Set before the game makes images, read by every update after. */
    zr_replace::State *replace = nullptr;
    bool has_bc = false; /* device takes BC1..BC7 block-compressed textures (zr_gpu_has_bc7) */

    std::mutex spare_mutex;
    std::vector<FrameArrays> spare;               /* arrays of freed frames, emptied, with their capacity */
    std::vector<zr_vstage::Frame *> vstage_spare; /* the same for the card's records */

    zr_vstage::Context *vstage = nullptr;          /* the vertex stage on the card */
    std::atomic<int> lighting{ZR_LIGHTING_VERTEX}; /* zr_scene_set_lighting */
    std::atomic<int> lighting_supported{-1};       /* -1 unknown, 0 no, 1 yes */
    std::atomic<bool> pbr_lighting{false};         /* materials == pbr && lighting_supported */
    /* Shadows (zr_scene_set_shadows and its kin), the casters' arena as the frames are built, and on
     * the render side the map, the arena's buffers and their generation, and a spare frame record. */
    std::atomic<int> shadows{ZR_SHADOWS_ORIGINAL};
    std::atomic<int> shadow_size{2048};
    std::atomic<float> shadow_strength{1.0f};
    std::atomic<float> shadow_softness{1.0f};
    std::atomic<float> shadow_scale{1.0f};
    zr_shadow::Arena shadow_arena;
    ZrGpuShadowMap *shadow_map = nullptr;
    int shadow_map_size = 0;
    bool shadow_map_wide = false;
    /* The map of the size used before, kept where frames go between two (zr_shadow::Frame.windowed). */
    ZrGpuShadowMap *shadow_map_other = nullptr;
    int shadow_map_other_size = 0;
    bool shadow_map_other_wide = false;
    ZrGpuBuffer *shadow_vertices = nullptr, *shadow_indices = nullptr;
    uint64_t shadow_generation = 0;
    zr_shadow::Frame *shadow_spare = nullptr;
    /* The contact shadows of the dynamic shadows: on the render side the state of their passes. */
    zr_contact::State *contact_state = nullptr;
    zr_views::State *views = nullptr; /* the debug views */

    bool threaded = false;
    std::atomic<uint64_t> skip_draw_until{0};
    std::thread thread;
    std::mutex queue_mutex;
    std::condition_variable queue_changed;
    std::deque<ZrFrame *> queue;
    bool busy = false, stopping = false;
    /* Per command of the frame being executed: 1 for a capture that a later capture of the same frame
     * replaces before anything reads the slot (find_dead_captures). */
    std::vector<uint8_t> dead_captures;
    std::vector<int8_t> open_pages;
    /* Automatic Z-Prepass scratch: 1 for each draw already rasterised in its pass's depth prepass,
     * the sorted draw indices per epoch, and the epochs planned for the open pass. */
    struct ZPrepassEpoch {
        size_t start;
        size_t order_first;
        size_t order_count;
    };
    std::vector<uint8_t> zprepass_draw;
    std::vector<uint32_t> zprepass_order;
    std::vector<ZPrepassEpoch> zprepass_epochs;

    void apply_image_ops(ZrFrame *frame, std::vector<ZrImage *> &to_destroy);
    bool apply_shadow_uploads(ZrFrame *frame);
    void finish_frame(ZrFrame *frame, std::vector<ZrImage *> &to_destroy);
    void execute(ZrFrame *frame);
    /* The frame's shadow passes, and what its lit draws read of them. */
    void shadow_passes(ZrFrame *frame);
    int aux_get(int width, int height, int space_width, int space_height);
    /* Makes the game target, its depth and the captures of a size, keeping their pictures. */
    void set_target_size(int width, int height, int space);
    ZrGpuTexture *capture(int slot, bool native = false);
    ZrGpuTexture *capture_any(int slot);
    void run();
    /* Shows the picture of the shown target with the current overlay. pace: the frame limiter and
     * the minimum interval between presents apply, and the interval is recorded. */
    void present_picture(bool pace);
    /* A whole picture as the reads of whole pictures see it: a texture of the supersampled game
     * target's size brought down to the size without the factor by the area filter, any other as
     * it is. Call with the render thread idle. */
    ZrGpuTexture *resolved(ZrGpuTexture *texture);
};

namespace {

void picture_rect(const ZrContext *c, const ZrPresentOptions &options, int *x, int *y, int *w, int *h) {
    int r[4];
    zr_present_rect_wide(c->window_width, c->window_height, options.scale_mode, options.integer_aspect,
                         options.picture_width, r);
    *x = r[0];
    *y = r[1];
    *w = r[2];
    *h = r[3];
}

/* The present description for the options and the line blend of the frame on screen. */
void present_desc(const ZrContext *c, const ZrPresentOptions &options, ZrGpuPresentDesc *desc) {
    *desc = {};
    /* The picture on screen may have been begun before a change of the shape: it is shown in its own. */
    ZrPresentOptions shown = options;
    shown.picture_width = c->space_width;
    picture_rect(c, shown, &desc->dest_x, &desc->dest_y, &desc->dest_w, &desc->dest_h);
    desc->filter = options.filter;
    if (c->shown_has_movie) {
        const int fmv_filter = c->present_fmv_filter.load(std::memory_order_relaxed);
        if (fmv_filter != ZR_FMV_FILTER_ORIGINAL) {
            int tw = ZR_GAME_WIDTH, th = ZR_GAME_HEIGHT;
            if (c->targets[c->shown_target])
                zr_gpu_texture_size(c->targets[c->shown_target], &tw, &th);
            const int pw = options.picture_width > 0 ? options.picture_width : ZR_GAME_WIDTH;
            if (tw <= pw && th <= ZR_GAME_HEIGHT) {
                desc->filter = fmv_filter == ZR_FMV_FILTER_BILINEAR  ? ZR_PRESENT_LINEAR
                               : fmv_filter == ZR_FMV_FILTER_BICUBIC ? ZR_PRESENT_BICUBIC
                                                                     : ZR_PRESENT_LANCZOS;
            } else if ((desc->dest_w > tw || desc->dest_h > th) &&
                       (desc->filter == ZR_PRESENT_NEAREST || desc->filter == ZR_PRESENT_SHARP)) {
                /* Avoid re-pixelating an internally upscaled FMV when presenting to an even larger window. */
                desc->filter = ZR_PRESENT_LINEAR;
            }
        }
    }
    desc->dither = c->present_dither.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
    int lines = c->shown_blend_lines, weight = c->shown_blend_weight;
    if (options.line_blend == ZR_LINE_BLEND_OFF) {
        lines = 0;
    } else if (options.line_blend == ZR_LINE_BLEND_ON) {
        lines = 1;
        weight = 128;
    }
    if (lines > 0 && weight < 255) {
        /* Lines of the picture: at another internal resolution a line is target_height / 448
         * rows of the target, so the copy moves by the same distance on screen. */
        int th = ZR_GAME_HEIGHT;
        if (c->targets[c->shown_target])
            zr_gpu_texture_size(c->targets[c->shown_target], nullptr, &th);
        desc->blend_lines = th == ZR_GAME_HEIGHT ? static_cast<float>(lines)
                                                 : static_cast<float>(lines * static_cast<double>(th) / ZR_GAME_HEIGHT);
        desc->blend_copy = static_cast<float>(255 - weight) / 255.0f;
        desc->blend_line_rows = static_cast<float>(static_cast<double>(th) / ZR_GAME_HEIGHT);
    }
}

/* Whole-factor pairs: the horizontal factor nearest, by ratio, to 640 x 448 proportions for
 * each vertical factor from the largest down, the first that fits. Returns false when none does. */
bool whole_pair(int ww, int wh, int picture_width, int *kx_out, int *ky_out) {
    const double target = 640.0 / ZR_GAME_WIDTH;
    for (int ky = wh / ZR_GAME_HEIGHT; ky >= 1; ky--) {
        int best = 0;
        double best_error = 0.0;
        int low = static_cast<int>(std::floor(ky * target));
        for (int kx = std::max(low, 1); kx <= low + 1; kx++) {
            if (kx * picture_width > ww)
                continue;
            double error = std::fabs(std::log(static_cast<double>(kx) / ky / target));
            if (best == 0 || error < best_error) {
                best = kx;
                best_error = error;
            }
        }
        if (best > 0) {
            *kx_out = best;
            *ky_out = ky;
            return true;
        }
    }
    return false;
}

/* Expands a state into the GPU draws that give the original's result. */
void expand_state(const ZrState &s, int topology, std::vector<Variant> &out) {
    out.clear();
    const BlendMap &blend = kBlend[s.blend < ZR_BLEND_COUNT ? s.blend : 0];
    Variant base = {};
    base.desc.blend_enable = blend.enable;
    base.desc.blend_a = blend.a;
    base.desc.blend_b = blend.b;
    base.desc.blend_c = blend.c;
    base.desc.blend_d = blend.d;
    base.desc.depth_test = s.depth_test;
    base.desc.depth_write = s.depth_write;
    base.desc.mask_test = s.mask_test == ZR_MASKTEST_WHERE_SET     ? ZR_MASK_TEST_SET
                          : s.mask_test == ZR_MASKTEST_WHERE_CLEAR ? ZR_MASK_TEST_CLEAR
                                                                   : ZR_MASK_TEST_OFF;
    base.desc.mask_write = s.mask_write == ZR_MASK_SET     ? ZR_MASK_WRITE_SET
                           : s.mask_write == ZR_MASK_CLEAR ? ZR_MASK_WRITE_CLEAR
                                                           : ZR_MASK_WRITE_KEEP;
    base.desc.color_mask = static_cast<uint8_t>(((s.color_mask & ZR_WRITE_RGB) ? ZR_COLOR_MASK_RGB : 0) |
                                                ((s.color_mask & ZR_WRITE_A) ? ZR_COLOR_MASK_ALPHA : 0));
    base.desc.topology = static_cast<uint8_t>(topology);
    base.desc.has_depth = 1;
    base.params.tfx = s.texture_function;
    base.params.tcc = s.texture_alpha;
    base.params.alpha_test = ZR_ATEST_ALWAYS;
    base.params.fix = s.fixed_alpha;
    base.params.premultiply = blend.premultiply;
    base.params.integer_color = s.integer_color;
    base.params.luma_weights[0] = s.luma_weights[0];
    base.params.luma_weights[1] = s.luma_weights[1];
    base.params.luma_weights[2] = s.luma_weights[2];
    base.params.fog_enable = s.fog;
    base.params.fog_r = s.fog_color[0];
    base.params.fog_g = s.fog_color[1];
    base.params.fog_b = s.fog_color[2];
    base.params.scissor_enable = s.scissor_enable;
    base.params.scissor_x = s.scissor[0];
    base.params.scissor_y = s.scissor[1];
    base.params.scissor_w = s.scissor[2];
    base.params.scissor_h = s.scissor[3];

    /* The draw for pixels that fail the alpha test and still write something. */
    Variant fail = base;
    bool has_fail = s.alpha_fail != ZR_AFAIL_KEEP;
    switch (s.alpha_fail) {
    case ZR_AFAIL_COLOR_ONLY: fail.desc.depth_write = 0; break;
    case ZR_AFAIL_DEPTH_ONLY:
        fail.desc.color_mask = 0;
        fail.desc.mask_write = ZR_MASK_WRITE_KEEP;
        break;
    case ZR_AFAIL_RGB_ONLY:
        fail.desc.color_mask &= ZR_COLOR_MASK_RGB;
        fail.desc.depth_write = 0;
        fail.desc.mask_write = ZR_MASK_WRITE_KEEP;
        break;
    default: break;
    }

    /* The mask takes the top bit of the source alpha: one draw per value of that bit, for a
     * variant that draws without an alpha test of its own. */
    auto push_from_alpha = [&out](const Variant &v) {
        Variant set = v, clear = v;
        set.params.alpha_test = ZR_ATEST_GEQUAL;
        set.params.alpha_ref = 128;
        set.desc.mask_write = ZR_MASK_WRITE_SET;
        clear.params.alpha_test = ZR_ATEST_GEQUAL;
        clear.params.alpha_ref = 128;
        clear.params.alpha_test_invert = 1;
        clear.desc.mask_write = ZR_MASK_WRITE_CLEAR;
        out.push_back(set);
        out.push_back(clear);
    };
    if (s.alpha_test == ZR_ATEST_ALWAYS) {
        if (s.mask_write == ZR_MASK_FROM_ALPHA)
            push_from_alpha(base);
        else
            out.push_back(base);
        return;
    }
    if (s.alpha_test == ZR_ATEST_NEVER) {
        /* Every pixel fails. A failing pixel that writes the frame's alpha writes the mask
         * from it too. */
        if (has_fail) {
            if (s.mask_write == ZR_MASK_FROM_ALPHA && s.alpha_fail == ZR_AFAIL_COLOR_ONLY)
                push_from_alpha(fail);
            else
                out.push_back(fail);
        }
        return;
    }
    if (s.mask_write == ZR_MASK_FROM_ALPHA) {
        static bool reported = false;
        if (!reported) {
            reported = true;
            zlog_write(log_channel(), ZLOG_WARN,
                       "mask from alpha together with an alpha test is not mapped, the mask is kept");
        }
    }
    Variant pass = base;
    pass.params.alpha_test = s.alpha_test;
    pass.params.alpha_ref = s.alpha_ref;
    out.push_back(pass);
    if (has_fail) {
        fail.params.alpha_test = s.alpha_test;
        fail.params.alpha_ref = s.alpha_ref;
        fail.params.alpha_test_invert = 1;
        out.push_back(fail);
    }
}

ZrGpuVertex convert(const Zr2dVertex &v) {
    ZrGpuVertex out;
    out.x = static_cast<float>(v.x) / 16.0f;
    out.y = static_cast<float>(v.y) / 16.0f;
    out.z = static_cast<float>(v.z & 0xFFFFFFu);
    out.q = v.q;
    out.u = v.s;
    out.v = v.t;
    out.r = static_cast<uint8_t>(v.rgba);
    out.g = static_cast<uint8_t>(v.rgba >> 8);
    out.b = static_cast<uint8_t>(v.rgba >> 16);
    out.a = static_cast<uint8_t>(v.rgba >> 24);
    out.fog = static_cast<float>(v.fog) / 255.0f;
    return out;
}

/* The size of the target that the frame's draws go to now and of its drawing space. */
void pass_sizes(const ZrFrame *f, int *tw, int *th, int *sw, int *sh) {
    if (f->aux_open) {
        *tw = f->aux_target_width;
        *th = f->aux_target_height;
        *sw = f->aux_width;
        *sh = f->aux_height;
    } else if (f->page_open && f->page_native) {
        *tw = f->space_width;
        *th = ZR_GAME_HEIGHT;
        *sw = f->space_width;
        *sh = ZR_GAME_HEIGHT;
    } else {
        *tw = f->width;
        *th = f->height;
        *sw = f->space_width;
        *sh = ZR_GAME_HEIGHT;
    }
}

/* The pixel border of a target of target pixels a side on which an edge at v sixteenths of the
 * drawing space (space units a side) lands: the first pixel whose sample lies at or after the
 * edge, ceil(v * target / (16 * space)), as the rasteriser decides it. */
int64_t pixel_border(int32_t v, int target, int space) {
    const int64_t n = static_cast<int64_t>(v) * target, d = static_cast<int64_t>(space) * 16;
    return n >= 0 ? (n + d - 1) / d : -((-n) / d);
}

/* One direction of a rectangle with edges p0 and p1 (sixteenths of a drawing space of size units):
 * an edge that lies past the middle of the last pixel of the drawing space, which the original's
 * rasteriser took as the end of the picture, moves to the end of the picture, and the texture
 * coordinates c0 and c1 with it along the line through the given corners, so that every point
 * keeps its coordinate. The other edges keep their places between the pixels. */
void cover_picture_end(int32_t &p0, int32_t &p1, float &c0, float &c1, int size) {
    auto border = [size](int32_t v) { return v > (size - 1) * 16 && v < size * 16 ? size * 16 : v; };
    const int32_t b0 = border(p0), b1 = border(p1);
    if (p0 != p1) {
        const double slope = (static_cast<double>(c1) - c0) / (p1 - p0);
        const double n0 = c0 + (b0 - p0) * slope, n1 = c0 + (b1 - p0) * slope;
        c0 = static_cast<float>(n0);
        c1 = static_cast<float>(n1);
    }
    p0 = b0;
    p1 = b1;
}

/* The drawing space position that the device maps onto the target pixel border b. */
float border_position(int64_t b, int target, int space) {
    return static_cast<float>((static_cast<double>(b) - 0.5) * space / target);
}

/* One direction of a sprite on a target of another size than its drawing space. p0 and p1 are
 * its edges in sixteenths, c0 and c1 its texture coordinates there (0 to 1 over size texels).
 * When the original's rasteriser gives its pixels one texel each, in order or in reverse (which
 * many sprites reach with a texture span one texel longer or shorter than the sprite, unseen at
 * the original size, and text with edges half a pixel off the pixels), the sprite is a picture
 * of whole texels on whole picture pixels: its edges q[0] and q[1] (in units, for p0 and p1) are
 * placed on the borders of the picture pixels the original covered (target pixels target, space
 * units), and its coordinates become exactly one texel per unit, starting from the texel of its
 * first pixel. The texel of every picture pixel then covers that pixel's target pixels and
 * nothing else, so no texel is squeezed out, none repeats and no neighbour of an atlas shows, not
 * even in the part of a picture pixel that an edge between two pixels would leave. bias is the
 * device's point sampling bias for the target (zr_gpu_tie_bias), which a reversed sprite takes
 * back. A linear filter keeps the coordinate of the first pixel's sample instead of its texel. */
void unit_texels(int32_t p0, int32_t p1, float c0, float c1, int size, bool linear, float bias, int target, int space,
                 float q[2], float c[2], float held[2]) {
    if (p0 == p1 || size <= 0)
        return;
    const int32_t lo = std::min(p0, p1), hi = std::max(p0, p1);
    auto ceil16 = [](int32_t v) { return v >= 0 ? (v + 15) / 16 : -((-v) / 16); };
    const int32_t first = ceil16(lo), last = ceil16(hi) - 1;
    if (last < first)
        return;
    auto texel_at = [&](double unit) {
        return static_cast<double>(c0) * size +
               (unit * 16.0 - p0) * (static_cast<double>(c1) - c0) * size / static_cast<double>(p1 - p0);
    };
    const double u_first = texel_at(first), u_last = texel_at(last);
    /* The original takes the texel that holds the coordinate, however close to the next texel it
     * lies: a sprite one texel longer than its pixels reaches its last pixel a pixel's share of a
     * texel short of the texel after it (1/50 for a sprite 50 pixels tall), which a rounding to the
     * coordinates' sixteenths would wrongly carry over. The margin covers only the float error of
     * coordinates that lie exactly on a border. */
    const double tie = 1.0 / 1024.0;
    const double t_first = std::floor(u_first + tie), t_last = std::floor(u_last + tie);
    const double n = last - first;
    double sign;
    if (n == 0)
        sign = c1 >= c0 ? 1.0 : -1.0;
    else if (t_last - t_first == n)
        sign = 1.0;
    else if (t_first - t_last == n)
        sign = -1.0;
    else
        return;
    const double anchor = linear ? u_first : sign > 0 ? t_first : t_first + 1.0 - 2.0 * bias;
    const float low = border_position(pixel_border(first * 16, target, space), target, space);
    const float high = border_position(pixel_border((last + 1) * 16, target, space), target, space);
    q[0] = p0 < p1 ? low : high;
    q[1] = p0 < p1 ? high : low;
    for (int i = 0; i < 2; i++)
        c[i] = static_cast<float>((anchor + sign * (static_cast<double>(q[i]) - first)) / size);
    /* A linear filter samples between the texel of a picture pixel and its neighbour everywhere
     * but at the pixel's middle. Inside the sprite that is the next texel of the sprite; past the
     * middle of its first and last pixel it is a texel the original never showed (a row of the
     * next picture of an atlas, a line along the edge). There the coordinate holds the texel of
     * that pixel: held gives the units of the two middles, where the coordinate stops. */
    if (linear) {
        held[0] = static_cast<float>(p0 < p1 ? first : last);
        held[1] = static_cast<float>(p0 < p1 ? last : first);
    }
}

/* The runs of one direction of a sprite whose coordinate is held past the middles held[0] and
 * held[1] (unit_texels): the positions and coordinates from edge q[0] to edge q[1], with a run
 * of the held coordinate on each side. Returns the count of positions, 2 to 4. */
int held_runs(const float q[2], const float c[2], const float held[2], float pos[4], float coord[4]) {
    if (std::isnan(held[0]) || q[0] == q[1]) {
        pos[0] = q[0];
        pos[1] = q[1];
        coord[0] = c[0];
        coord[1] = c[1];
        return 2;
    }
    auto at = [&](float p) { return c[0] + (c[1] - c[0]) * (p - q[0]) / (q[1] - q[0]); };
    const float m0 = held[0], m1 = held[1];
    int n = 0;
    pos[n] = q[0];
    coord[n++] = at(m0);
    if (m0 != m1) {
        pos[n] = m0;
        coord[n++] = at(m0);
        pos[n] = m1;
        coord[n++] = at(m1);
    }
    pos[n] = q[1];
    coord[n++] = at(m1);
    /* A middle outside the edges (a pixel cut by the edge) leaves no run beyond it. */
    for (int i = 1; i + 1 < n; i++) {
        const bool inside = q[0] < q[1] ? pos[i] > q[0] && pos[i] < q[1] : pos[i] < q[0] && pos[i] > q[1];
        if (!inside) {
            pos[i] = i == 1 ? q[0] : q[1];
        }
    }
    return n;
}

/* A draw of a variant that discards every pixel changes nothing, which is known before it
 * is drawn when the alpha of every pixel falls on one side of the alpha test. The alpha the
 * fragment stage tests comes from the vertex alpha bytes between vertex_low and vertex_high
 * and, with the texture's alpha taking part, from the alpha bytes of an image, combined by the
 * texture function. A quarter of a step on each side covers the rounding of the
 * interpolation and the sampling, so that only draws that cannot reach a pixel are dropped. */
enum AlphaOutcome { kAlphaMixed = 0, kAlphaAllPass = 1, kAlphaNonePass = 2 };

AlphaOutcome alpha_outcome(const ZrState &state, const Variant &variant, int vertex_low, int vertex_high) {
    const ZrGpuDrawParams &p = variant.params;
    if (p.alpha_test == ZR_ATEST_ALWAYS)
        return p.alpha_test_invert ? kAlphaNonePass : kAlphaAllPass;
    if (p.alpha_test == ZR_ATEST_EQUAL || p.alpha_test == ZR_ATEST_NOTEQUAL)
        return kAlphaMixed;
    double low = vertex_low, high = vertex_high;
    if (state.texture.kind != ZR_TEXTURE_NONE && p.tcc) {
        if (state.texture.kind != ZR_TEXTURE_IMAGE || !state.texture.image)
            return kAlphaMixed; /* the alpha of a target is not known here */
        uint32_t range = state.texture.image->alpha_range.load(std::memory_order_relaxed);
        double texel_low = range & 0xFF, texel_high = (range >> 8) & 0xFF;
        if (texel_low > texel_high)
            return kAlphaMixed; /* no pixels yet */
        switch (p.tfx) {
        case ZR_TFX_MODULATE:
            low = std::min(texel_low * low / 128.0, 255.0);
            high = std::min(texel_high * high / 128.0, 255.0);
            break;
        case ZR_TFX_HIGHLIGHT:
            low = std::min(texel_low + low, 255.0);
            high = std::min(texel_high + high, 255.0);
            break;
        default:
            low = texel_low;
            high = texel_high;
            break;
        }
    }
    /* The test takes the alpha rounded to a whole number. With integer_color, modulate floors
     * products, which can drop low by up to 1.0 relative to the unfloored product. */
    const double low_margin = p.integer_color ? 1.0 : 0.25;
    const double whole_low = std::floor(low - low_margin + 0.5), whole_high = std::floor(high + 0.25 + 0.5);
    const double ref = p.alpha_ref;
    bool all_pass = false, none_pass = false;
    switch (p.alpha_test) {
    case ZR_ATEST_NEVER: none_pass = true; break;
    case ZR_ATEST_LESS:
        all_pass = whole_high < ref;
        none_pass = whole_low >= ref;
        break;
    case ZR_ATEST_LEQUAL:
        all_pass = whole_high <= ref;
        none_pass = whole_low > ref;
        break;
    case ZR_ATEST_GEQUAL:
        all_pass = whole_low >= ref;
        none_pass = whole_high < ref;
        break;
    case ZR_ATEST_GREATER:
        all_pass = whole_low > ref;
        none_pass = whole_high <= ref;
        break;
    default: return kAlphaMixed;
    }
    /* A pixel is discarded when the test's result equals the invert flag. */
    const bool drop = p.alpha_test_invert ? all_pass : none_pass;
    if (drop)
        return kAlphaNonePass;
    const bool keep_all = p.alpha_test_invert ? none_pass : all_pass;
    return keep_all ? kAlphaAllPass : kAlphaMixed;
}

bool draws_nothing(const ZrState &state, const Variant &variant, int vertex_low, int vertex_high) {
    return alpha_outcome(state, variant, vertex_low, vertex_high) == kAlphaNonePass;
}

/* Whether two draws' parameters are the same but for the highest vertex alpha, which a draw
 * that joins another takes the larger of. */
/* Whether two records hold the same bytes, as std::memcmp(&a, &b, sizeof(T)) == 0 says, for the small
 * records compared on every run and draw: compared as 8-byte words without a call, which the
 * compiler keeps in vector registers. */
template <typename T> inline bool same_bytes(const T &a, const T &b) {
    const unsigned char *x = reinterpret_cast<const unsigned char *>(&a);
    const unsigned char *y = reinterpret_cast<const unsigned char *>(&b);
    uint64_t differ = 0;
    size_t at = 0;
    for (; at + 8 <= sizeof(T); at += 8) {
        uint64_t u, v;
        std::memcpy(&u, x + at, 8);
        std::memcpy(&v, y + at, 8);
        differ |= u ^ v;
    }
    for (; at < sizeof(T); at++)
        differ |= static_cast<uint64_t>(x[at] ^ y[at]);
    return differ == 0;
}

bool same_params_but_alpha(const ZrGpuDrawParams &a, const ZrGpuDrawParams &b) {
    ZrGpuDrawParams c;
    std::memcpy(&c, &b, sizeof(c));
    c.vertex_alpha_high = a.vertex_alpha_high;
    return same_bytes(a, c);
}

/* Whether the frame's 2D draws are placed: a wider picture, and the game target (an auxiliary
 * target has a drawing space of its own). */
inline bool places(const ZrFrame *f) {
    return f->extend != 0 && !f->aux_open;
}

/* The anchor of the draws of the state set last: its own, or the frame's when it names none. */
inline int state_anchor(const ZrFrame *f) {
    const int own = f->given_valid ? f->given_state.anchor : ZR_ANCHOR_CENTRE;
    return own != ZR_ANCHOR_CENTRE ? own : f->anchor;
}

/* Adds the draws of the current state for vertices (or indices) first to first + count. The
 * vertices drawn lie in vertex_first to vertex_first + vertex_count. A draw of the card's output
 * (card) gives the range its vertex alphas lie in instead, card_low to card_high. Returns the
 * number of variants left out because they cannot reach a pixel. */
int emit(ZrFrame *f, int topology, uint32_t first, uint32_t count, bool indexed, uint32_t vertex_first,
         uint32_t vertex_count, bool card = false, bool card_second = false, int64_t card_delta = 0, int card_low = 0,
         int card_high = 255) {
    if (f->variants_topology != topology) {
        expand_state(f->state, topology, f->variants);
        f->variants_topology = topology;
    }
    int sampler = (f->state.filter_linear ? ZR_SAMPLER_LINEAR : 0) | (f->state.clamp_u ? ZR_SAMPLER_CLAMP_U : 0) |
                  (f->state.clamp_v ? ZR_SAMPLER_CLAMP_V : 0);
    uint8_t movie_sample_filter = 0;
    if (!f->emit_scene && !f->aux_open && !f->page_open && f->state.texture.kind == ZR_TEXTURE_IMAGE &&
        f->state.texture.image && f->state.texture.image->movie) {
        f->has_movie_draw = true;
        const int fmv_filter = f->picture.fmv_filter;
        if (fmv_filter != ZR_FMV_FILTER_ORIGINAL) {
            sampler |= ZR_SAMPLER_LINEAR;
            const bool upscaled =
                (f->width > f->space_width || f->height > ZR_GAME_HEIGHT) &&
                (f->width > f->state.texture.image->width || f->height > f->state.texture.image->height);
            if (upscaled && fmv_filter == ZR_FMV_FILTER_BICUBIC)
                movie_sample_filter = 1;
            else if (upscaled && fmv_filter == ZR_FMV_FILTER_LANCZOS)
                movie_sample_filter = 2;
        }
    }
    /* The variants that can draw something. */
    const Variant *drawn[4];
    bool drawn_all_pass[4] = {};
    size_t drawn_count = 0;
    bool tested = false;
    for (const Variant &variant : f->variants)
        tested = tested || variant.params.alpha_test != ZR_ATEST_ALWAYS;
    int vertex_low = 255, vertex_high = 0;
    if (tested && card) {
        /* The card's vertices are not known here: the range the scene service gave. */
        vertex_low = card_low;
        vertex_high = card_high;
    } else if (tested) {
        const ZrGpuVertex *v = f->vertices.data() + vertex_first;
        for (uint32_t i = 0; i < vertex_count; i++) {
            vertex_low = std::min<int>(vertex_low, v[i].a);
            vertex_high = std::max<int>(vertex_high, v[i].a);
        }
    }
    int left_out = 0;
    for (const Variant &variant : f->variants) {
        AlphaOutcome outcome = kAlphaMixed;
        if (tested && (vertex_count > 0 || card))
            outcome = alpha_outcome(f->state, variant, vertex_low, vertex_high);
        if (outcome == kAlphaNonePass)
            left_out++;
        else if (drawn_count < 4) {
            drawn_all_pass[drawn_count] = (outcome == kAlphaAllPass);
            drawn[drawn_count++] = &variant;
        }
    }
    if (!f->aux_open && drawn_count > 0) {
        if (f->emit_scene) {
            f->scene_on_target = true;
        } else if (f->scene_on_target) {
            bool writes_depth = false;
            for (size_t k = 0; k < drawn_count; k++)
                writes_depth = writes_depth || (drawn[k]->desc.has_depth && drawn[k]->desc.depth_write);
            if (writes_depth)
                zr_scene_note_depth_write_after_scene(f);
        }
    }
    /* What the debug views and soft-particle pass know of the draw's place: the anchor of a 2D draw of the game target. */
    const uint8_t draw_anchor = f->emit_scene || f->aux_open ? 255 : static_cast<uint8_t>(state_anchor(f));
    const bool alpha_fail_keep =
        f->state.alpha_test != ZR_ATEST_ALWAYS && f->state.alpha_fail == ZR_AFAIL_KEEP;
    /* The second layer of a scene draw (zr_frame_scene_second). */
    const bool second = f->second_on && f->emit_scene && drawn_count == 1;
    for (size_t k = 0; k < drawn_count; k++) {
        Variant variant = *drawn[k];
        if (movie_sample_filter != 0)
            variant.params.sample_filter = movie_sample_filter;
        if (drawn_all_pass[k]) {
            variant.params.alpha_test = ZR_ATEST_ALWAYS;
            variant.params.alpha_test_invert = 0;
        }
        if (f->emit_scene)
            variant.params.levels = f->scene_levels;
        if (f->emit_scene && f->scene_lighting) {
            variant.desc.lighting = 1;
            variant.params.lighting = f->scene_lighting;
        }
        /* The share of the surface's reflection strip, for the reflect output or PBR material derivation. */
        if (f->emit_scene && f->surface_outputs &&
            ((f->outputs_wanted & (1 << ZR_GPU_OUTPUT_REFLECT)) || f->picture.materials == ZR_MATERIALS_PBR)) {
            variant.params.reflect = f->scene_reflect;
            if (variant.params.reflect != 0 && (f->outputs_wanted & (1 << ZR_GPU_OUTPUT_REFLECT)) &&
                variant.desc.has_depth && variant.desc.depth_write && !f->aux_open && !f->page_open)
                f->has_reflections = true;
        }
        /* The packed contact-shadow receiver word, for the contact output while it is drawn. */
        if (f->emit_scene && f->surface_outputs && (f->outputs_wanted & (1 << ZR_GPU_OUTPUT_CONTACT)))
            variant.params.contact = f->scene_contact;
        if (second) {
            const ZrGpuDrawParams &s = f->second_variant.params;
            variant.desc.second = 1;
            if (f->state.blend == ZR_BLEND_NORMAL) {
                /* Proven opaque (alpha == 128): keep blend_enable = 1 so occlusion_point is
                 * unchanged, while writing One * src + Zero * dst so second-layer alpha cannot
                 * modulate the color. */
                variant.desc.blend_a = ZR_SEL_CS;
                variant.desc.blend_b = ZR_SEL_ZERO;
                variant.desc.blend_c = ZR_SEL_ONE;
                variant.desc.blend_d = ZR_SEL_ZERO;
            }
            /* The mask the second strip writes, on the pixels the first wrote. */
            if (variant.desc.mask_write == ZR_MASK_WRITE_KEEP)
                variant.desc.mask_write = f->second_variant.desc.mask_write;
            variant.params.second.tfx = s.tfx;
            variant.params.second.tcc = s.tcc;
            variant.params.second.alpha_test = s.alpha_test;
            variant.params.second.alpha_ref = s.alpha_ref;
            variant.params.second.fog_enable = s.fog_enable;
            variant.params.second.fog_r = s.fog_r;
            variant.params.second.fog_g = s.fog_g;
            variant.params.second.fog_b = s.fog_b;
            variant.params.second.fix = s.fix;
            variant.params.second.premultiply = s.premultiply;
            variant.params.second.integer_color = s.integer_color;
            variant.params.second.write_alpha = (f->second_variant.desc.color_mask & ZR_COLOR_MASK_ALPHA) ? 1 : 0;
            variant.params.second.blend = f->second_state.blend == ZR_BLEND_NORMAL  ? ZR_SECOND_BLEND_NORMAL
                                          : f->second_state.blend == ZR_BLEND_FIXED ? ZR_SECOND_BLEND_FIXED
                                                                                    : ZR_SECOND_BLEND_ADD;
            variant.params.second.lighting = f->second_lighting;
        }
        const ZrTextureRef texture2 = second ? f->second_state.texture : ZrTextureRef{};
        const int sampler2 = second ? (f->second_state.filter_linear ? ZR_SAMPLER_LINEAR : 0) |
                                          (f->second_state.clamp_u ? ZR_SAMPLER_CLAMP_U : 0) |
                                          (f->second_state.clamp_v ? ZR_SAMPLER_CLAMP_V : 0)
                                    : 0;
        /* The device does not see the card's vertices: the highest alpha of the range given. */
        if (card) {
            variant.params.vertex_alpha_known = 1;
            variant.params.vertex_alpha_high = static_cast<uint8_t>(std::clamp(card_high, 0, 255));
        }
        /* A draw that continues the previous one with the same state extends it, unless the
         * debug views keep the frame and the draws come from different items, or only one of the
         * two carries positions of the frame before. */
        if (drawn_count == 1 && !f->commands.empty() && static_cast<int64_t>(f->commands.size()) != f->keep_command) {
            Cmd &last = f->commands.back();
            if (last.type == CmdType::Draw && last.indexed == indexed && last.card == card && last.layer == f->layer &&
                last.page == f->page_open && last.scene == f->emit_scene && last.anchor == draw_anchor &&
                last.world_effect == f->emit_world_effect && last.alpha_fail_keep == alpha_fail_keep &&
                (f->views_level != zr_views::kFrame ||
                 ((!f->emit_scene || last.item == f->scene_item) && last.tag == f->tag)) &&
                last.surface == f->emit_surface && last.surface_outputs == f->surface_outputs &&
                last.card_second == card_second && last.card_delta == card_delta && last.first + last.count == first &&
                last.sampler == sampler && last.texture.kind == f->state.texture.kind &&
                last.texture.slot == f->state.texture.slot && last.texture.image == f->state.texture.image &&
                last.texture2.kind == texture2.kind && last.texture2.image == texture2.image &&
                last.sampler2 == sampler2 && same_bytes(last.desc, variant.desc) &&
                same_params_but_alpha(last.params, variant.params)) {
                last.count += count;
                last.params.vertex_alpha_high =
                    std::max(last.params.vertex_alpha_high, variant.params.vertex_alpha_high);
                continue;
            }
        }
        Cmd &cmd = f->commands.emplace_back();
        cmd.type = CmdType::Draw;
        cmd.desc = variant.desc;
        cmd.params = variant.params;
        cmd.texture = f->state.texture;
        cmd.sampler = sampler;
        cmd.texture2 = texture2;
        cmd.sampler2 = sampler2;
        cmd.first = first;
        cmd.count = count;
        cmd.indexed = indexed;
        cmd.card = card;
        cmd.card_second = card_second;
        cmd.card_delta = card_delta;
        cmd.layer = f->layer;
        cmd.page = f->page_open;
        cmd.anchor = draw_anchor;
        cmd.world_effect = f->emit_world_effect;
        cmd.alpha_fail_keep = alpha_fail_keep;
        cmd.surface = f->emit_surface;
        cmd.surface_outputs = f->emit_scene && f->surface_outputs;
        if (f->emit_scene) {
            cmd.scene = true;
            cmd.family = f->scene_family;
            cmd.item = f->scene_item;
        }
        if (f->views_level == zr_views::kFrame)
            cmd.tag = f->tag;
    }
    if (card)
        f->card_tail = drawn_count == 1 ? f->commands.size() : 0;
    return left_out;
}

/* One direction of a sprite whose state has area_scaled, on a target of another size than its
 * drawing space. Its edges p0 and p1 (sixteenths) cover the original's pixels whose middles lie
 * from p0 up to p1, so they are put on the borders of those pixels' areas, ceil(p / 16) units, the
 * area of the original's pixel n running from n - 0.5 to n + 0.5 of its positions. The texture
 * coordinates there are those of the original's line through c0 at p0 and c1 at p1, taken half a
 * unit before the border. q gets the drawing space positions that the device puts on the borders
 * (draw.wgsl: x * scale + 0.5 target pixels). */
void area_edges(int32_t p0, int32_t p1, float c0, float c1, int target, int space, float q[2], float c[2]) {
    auto ceil16 = [](int32_t v) { return v >= 0 ? (v + 15) / 16 : -((-v) / 16); };
    const int32_t p[2] = {p0, p1};
    const double half = 0.5 * space / target;
    for (int k = 0; k < 2; k++) {
        const double border = ceil16(p[k]);
        q[k] = static_cast<float>(border - half);
        c[k] = p0 == p1 ? (k ? c1 : c0)
                        : static_cast<float>(c0 + (border - 0.5 - p0 / 16.0) * (static_cast<double>(c1) - c0) /
                                                      ((p1 - p0) / 16.0));
    }
}

/* The positions that area_edges gives the middles of the first and last pixel a sprite covers,
 * from its edges q there (in the order of p0 and p1); NAN when it covers none. */
void area_middles(int32_t p0, int32_t p1, int target, int space, const float q[2], float held[2]) {
    auto ceil16 = [](int32_t v) { return v >= 0 ? (v + 15) / 16 : -((-v) / 16); };
    const int32_t lo = std::min(p0, p1), hi = std::max(p0, p1);
    const int32_t first = ceil16(lo), last = ceil16(hi) - 1;
    (void)target;
    (void)space;
    if (last < first) {
        held[0] = held[1] = NAN;
        return;
    }
    /* area_edges puts the border before pixel n at n - half: the middle of pixel n lies half a
     * unit after it. */
    const float before = p0 < p1 ? q[0] - static_cast<float>(first) : q[1] - static_cast<float>(first);
    const float m_first = static_cast<float>(first) + before + 0.5f, m_last = static_cast<float>(last) + before + 0.5f;
    held[0] = p0 < p1 ? m_first : m_last;
    held[1] = p0 < p1 ? m_last : m_first;
}

/* The vertices first to first + count of a draw whose state has area_scaled, moved on a target of
 * another size than its drawing space by half a unit less half a target pixel: the device puts a
 * unit's point x on the target pixel border x * scale + 0.5 (draw.wgsl), and the original's point x
 * is the middle of its pixel x, whose area starts half a unit before it. */
void area_scale(ZrFrame *f, uint32_t first, uint32_t count) {
    if (!f->state.area_scaled || count == 0)
        return;
    int tw, th, sw, sh;
    pass_sizes(f, &tw, &th, &sw, &sh);
    if (tw == sw && th == sh)
        return;
    const float dx = static_cast<float>(0.5 - 0.5 * sw / tw), dy = static_cast<float>(0.5 - 0.5 * sh / th);
    ZrGpuVertex *v = f->vertices.data() + first;
    for (uint32_t i = 0; i < count; i++) {
        v[i].x += dx;
        v[i].y += dy;
    }
}

void emit(ZrFrame *f, int topology, uint32_t first, uint32_t count) {
    area_scale(f, first, count);
    emit(f, topology, first, count, false, first, count);
}

/* Where an x of the original picture, in sixteenths, lies in the frame's wider picture for an
 * anchor (ZR_ANCHOR_). When area_scaled is set, ZR_ANCHOR_FILL preserves the original's -8
 * sixteenth (-0.5 pixel) pixel-centre bias so repeated page copies do not drift left across passes. */
inline int32_t placed_x(const ZrFrame *f, int anchor, int32_t x, bool area_scaled = false) {
    switch (anchor) {
    case ZR_ANCHOR_LEFT: return x + (f->extend - f->edge) * 16;
    case ZR_ANCHOR_RIGHT: return x + (f->extend + f->edge) * 16;
    case ZR_ANCHOR_SPAN: return x + (x < ZR_GAME_WIDTH * 8 ? f->extend - f->edge : f->extend + f->edge) * 16;
    case ZR_ANCHOR_FILL: {
        const int64_t bias = area_scaled ? 8 : 0;
        const int64_t v = static_cast<int64_t>(x) + bias;
        const int64_t scaled = v >= 0 ? (v * f->space_width + ZR_GAME_WIDTH / 2) / ZR_GAME_WIDTH
                                      : -((-v * f->space_width + ZR_GAME_WIDTH / 2) / ZR_GAME_WIDTH);
        return static_cast<int32_t>(scaled - bias);
    }
    case ZR_ANCHOR_PICTURE: return x;
    case ZR_ANCHOR_COVER: return x < ZR_GAME_WIDTH * 8 ? x : x + f->extend * 32;
    default: return x + f->extend * 16;
    }
}

/* The vertices of a 2D draw where they lie in the frame's picture: the caller's own when
 * nothing is placed, else a copy in the scratch array. */
const Zr2dVertex *placed(ZrFrame *f, const Zr2dVertex *vertices, int count, std::vector<Zr2dVertex> &scratch) {
    if (!places(f) || count <= 0)
        return vertices;
    const int anchor = state_anchor(f);
    const bool area_scaled = f->state.area_scaled != 0;
    scratch.assign(vertices, vertices + count);
    for (Zr2dVertex &v : scratch)
        v.x = placed_x(f, anchor, v.x, area_scaled);
    return scratch.data();
}

/* Appends converted vertices to the frame and returns where they start. */
uint32_t add_vertices(ZrFrame *f, const Zr2dVertex *vertices, size_t count) {
    const size_t first = f->vertices.size();
    f->vertices.resize(first + count);
    ZrGpuVertex *out = f->vertices.data() + first;
    for (size_t i = 0; i < count; i++)
        out[i] = convert(vertices[i]);
    return static_cast<uint32_t>(first);
}

} // namespace

/* The auxiliary target of a size, created on first use. Returns its index or -1. */
int ZrContext::aux_get(int width, int height, int space_width, int space_height) {
    for (size_t i = 0; i < aux.size(); i++) {
        if (aux[i].width == width && aux[i].height == height && aux[i].space_width == space_width &&
            aux[i].space_height == space_height) {
            aux[i].last_frame = frames.load(std::memory_order_relaxed);
            return static_cast<int>(i);
        }
    }
    if (aux.size() >= kAuxMaxTargets) {
        zlog_write(log_channel(), ZLOG_WARN, "too many auxiliary target sizes in one frame");
        return -1;
    }
    AuxTarget t;
    t.width = width;
    t.height = height;
    t.space_width = space_width;
    t.space_height = space_height;
    const bool scaled = width != space_width || height != space_height;
    if (scaled) {
        t.color = zr_gpu_texture_try_create(gpu, width, height, ZR_GPU_FORMAT_RGBA8,
                                            ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE);
        t.depth =
            t.color ? zr_gpu_texture_try_create(gpu, width, height, ZR_GPU_FORMAT_DEPTH24_STENCIL8, ZR_GPU_USAGE_TARGET)
                    : nullptr;
    } else {
        t.color = zr_gpu_texture_create(gpu, width, height, ZR_GPU_FORMAT_RGBA8,
                                        ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE);
        t.depth = zr_gpu_texture_create(gpu, width, height, ZR_GPU_FORMAT_DEPTH24_STENCIL8, ZR_GPU_USAGE_TARGET);
    }
    if (scaled && (!t.color || !t.depth)) {
        /* The scaled size cannot be made: the target keeps the size the game gave. */
        zr_gpu_texture_destroy(gpu, t.color);
        zr_gpu_texture_destroy(gpu, t.depth);
        zlog_write(log_channel(), ZLOG_WARN, "no auxiliary target of %d x %d, using %d x %d", width, height,
                   space_width, space_height);
        return aux_get(space_width, space_height, space_width, space_height);
    }
    zr_gpu_texture_set_space(t.color, space_width, space_height);
    zr_gpu_texture_set_space(t.depth, space_width, space_height);
    if (!t.color || !t.depth) {
        zr_gpu_texture_destroy(gpu, t.color);
        zr_gpu_texture_destroy(gpu, t.depth);
        zlog_write(log_channel(), ZLOG_WARN, "no auxiliary target of %d x %d", width, height);
        return -1;
    }
    t.last_frame = frames.load(std::memory_order_relaxed);
    aux.push_back(t);
    return static_cast<int>(aux.size() - 1);
}

namespace {

/* Draws a whole picture into another target of another size, filtered linearly: the pictures a
 * frame starts from and the captures keep what they showed when the internal resolution or the
 * picture's width changes. from_space is the width of the picture's drawing space. Only at such a
 * change. */
void scaled_copy(ZrGpuDevice *gpu, ZrGpuTexture *from, ZrGpuTexture *to, int from_space) {
    int sw = 0, sh = 0;
    zr_gpu_texture_space(to, &sw, &sh);
    /* A picture of another width keeps its shape about the middle: the wider one starts black
     * at its sides, the narrower one loses the sides. */
    const float left = static_cast<float>(sw - from_space) * 0.5f;
    ZrGpuVertex v[6] = {};
    const float xs[6] = {0, 1, 0, 0, 1, 1}, ys[6] = {0, 0, 1, 1, 0, 1};
    for (int i = 0; i < 6; i++) {
        v[i].x = left + xs[i] * static_cast<float>(from_space);
        v[i].y = ys[i] * static_cast<float>(sh);
        v[i].q = 1.0f;
        v[i].u = xs[i];
        v[i].v = ys[i];
        v[i].r = v[i].g = v[i].b = v[i].a = 128;
        v[i].fog = 1.0f;
    }
    const uint32_t first = zr_gpu_vertices(gpu, v, 6);
    ZrGpuClear black = {};
    black.clear_color = true;
    zr_gpu_pass_begin(gpu, to, nullptr, from_space < sw ? &black : nullptr);
    ZrGpuPipelineDesc desc = {};
    desc.topology = ZR_TOPOLOGY_TRIANGLES;
    desc.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
    desc.color_format = zr_gpu_texture_format(to) == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    ZrGpuDrawParams p = {};
    p.tfx = ZR_TFX_DECAL;
    p.tcc = 1;
    p.alpha_test = ZR_ATEST_ALWAYS;
    p.fix = 128;
    p.texture_is_target = 1;
    zr_gpu_draw(gpu, zr_gpu_pipeline_get(gpu, &desc), from, ZR_SAMPLER_LINEAR | ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V,
                first, 6, &p);
    zr_gpu_pass_end(gpu);
}

int target_usage() {
    return ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_COPY_DEST |
           (zr_cinema::composite_draws() ? 0 : ZR_GPU_USAGE_STORAGE);
}
/* The extra outputs the game target has: every kind. */
const int kOutputSet = (1 << ZR_GPU_OUTPUT_KINDS) - 1;
/* The outputs that describe a surface, which only the draws of a surface's main items write. */
const int kSurfaceOutputs = kOutputSet & ~(1 << ZR_GPU_OUTPUT_MOTION);
const int kCaptureUsage = ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST | ZR_GPU_USAGE_COPY_SOURCE;

/* Flags of a pass opening in plan_output_passes. */
const uint8_t kPassWrites = 1; /* a draw of the pass writes the extra outputs */
const uint8_t kPassLast = 2;   /* the frame's last pass on the game target */

/* Whether a draw on the game target writes its extra outputs: the draws that write depth. */
inline bool writes_outputs(const Cmd &cmd) {
    return cmd.type == CmdType::Draw && cmd.desc.has_depth && cmd.desc.depth_write;
}

/* Marks the pass openings on the game target of a frame's commands: index 0 for the pass the
 * frame starts with, 1 + i for command i when it opens a pass there (a clear, a live capture, the
 * end of an auxiliary target or page). A pass that has no draw writing the extra outputs opens
 * without them, so that it neither loads nor stores them. */
void plan_output_passes(const std::vector<Cmd> &commands, const std::vector<uint8_t> &dead,
                        std::vector<uint8_t> &plan, size_t occlusion_after, size_t tonemap_before) {
    plan.assign(commands.size() + 1, 0);
    bool in_aux = false, in_page = false;
    size_t open = 0, last = 0;
    for (size_t i = 0; i < commands.size(); i++) {
        const Cmd &cmd = commands[i];
        const bool on_target = !in_aux && !in_page;
        if (i == tonemap_before && on_target)
            open = last = i;
        switch (cmd.type) {
        case CmdType::Clear:
        case CmdType::Glow:
            if (on_target)
                open = last = i + 1;
            break;
        case CmdType::Capture:
            if (on_target && (i >= dead.size() || !dead[i]))
                open = last = i + 1;
            break;
        case CmdType::AuxBegin:
            in_aux = true;
            break;
        case CmdType::AuxEnd:
            in_aux = false;
            if (!in_page)
                open = last = i + 1;
            break;
        case CmdType::PageBegin:
            in_page = true;
            break;
        case CmdType::Copies:
            /* Only inside a page: the pass it ends is the page's. */
            break;
        case CmdType::Downsample:
            if (on_target)
                open = last = i + 1;
            break;
        case CmdType::PageEnd:
            in_page = false;
            if (!in_aux)
                open = last = i + 1;
            break;
        case CmdType::Draw:
            if (on_target && writes_outputs(cmd))
                plan[open] |= kPassWrites;
            /* The occlusion's passes end the pass after this draw: the next opens at 1 + i, which a
             * draw never takes otherwise. */
            if (i == occlusion_after)
                open = last = i + 1;
            break;
        }
    }
    plan[last] |= kPassLast;
}

/* The command after which the frame's occlusion runs: the last draw into the game target, outside
 * the auxiliary targets and the pages of effects, of the scene layer, from a scene item, that writes
 * depth without blending (opaque and alpha-tested surfaces; translucent Z-writing models such as
 * SEF break/explosion effects run in the translucent pass and must not pull occlusion, bounce,
 * contact shadows, or reflections past earlier translucent draws). SIZE_MAX for none. */
size_t occlusion_point(const std::vector<Cmd> &commands) {
    size_t point = SIZE_MAX;
    bool in_aux = false, in_page = false;
    for (size_t i = 0; i < commands.size(); i++) {
        const Cmd &cmd = commands[i];
        if (cmd.type == CmdType::AuxBegin)
            in_aux = true;
        else if (cmd.type == CmdType::AuxEnd)
            in_aux = false;
        else if (cmd.type == CmdType::PageBegin)
            in_page = true;
        else if (cmd.type == CmdType::PageEnd)
            in_page = false;
        else if (cmd.type == CmdType::Draw && !in_aux && !in_page && cmd.scene && cmd.layer == ZR_LAYER_SCENE &&
                 writes_outputs(cmd) && !cmd.desc.blend_enable)
            point = i;
    }
    return point;
}

} // namespace

namespace {

/* Marks the captures that copy a picture nobody sees: a later capture of the same frame into the same
 * slot replaces it before a draw reads the slot, a page is drawn into it, a capture copies the page
 * open in it or the glow reads it, or a capture for the frame alone (zr_target_capture_for_frame)
 * that nothing after it reads. The last capture into a slot is otherwise kept, since later frames
 * and reads between frames may take it. */
void find_dead_captures(const std::vector<Cmd> &commands, std::vector<uint8_t> &dead, std::vector<int8_t> &open) {
    dead.assign(commands.size(), 0);
    /* open: the slot of the page open at each command, or -1. */
    open.resize(commands.size());
    int page = -1;
    for (size_t i = 0; i < commands.size(); i++) {
        if (commands[i].type == CmdType::PageBegin)
            page = commands[i].slot;
        else if (commands[i].type == CmdType::PageEnd)
            page = -1;
        open[i] = static_cast<int8_t>(page);
    }
    /* What the rest of the frame does with each slot after a command: nothing, replaces it before
     * reading it, or reads it. */
    enum : uint8_t { kNothing, kReplaced, kRead };
    uint8_t later[ZR_CAPTURE_SLOTS] = {};
    for (size_t i = commands.size(); i-- > 0;) {
        const Cmd &cmd = commands[i];
        switch (cmd.type) {
        case CmdType::Capture:
            if (cmd.slot >= 0 && cmd.slot < ZR_CAPTURE_SLOTS) {
                const uint8_t after = later[cmd.slot];
                dead[i] = (after == kReplaced || (after == kNothing && cmd.frame_only)) && open[i] != cmd.slot;
                /* A part leaves the rest of the slot to the captures before it. */
                if (!cmd.partial)
                    later[cmd.slot] = kReplaced;
            }
            if (open[i] >= 0 && open[i] < ZR_CAPTURE_SLOTS)
                later[open[i]] = kRead;
            break;
        case CmdType::Draw:
            if (cmd.texture.kind == ZR_TEXTURE_CAPTURE && cmd.texture.slot < ZR_CAPTURE_SLOTS)
                later[cmd.texture.slot] = kRead;
            break;
        case CmdType::PageBegin:
        case CmdType::Glow:
        case CmdType::Copies:
            if (cmd.slot >= 0 && cmd.slot < ZR_CAPTURE_SLOTS)
                later[cmd.slot] = kRead;
            break;
        case CmdType::Downsample:
            if (cmd.slot >= 0 && cmd.slot < ZR_CAPTURE_SLOTS)
                later[cmd.slot] = kReplaced;
            if (cmd.from_slot >= 0 && cmd.from_slot < ZR_CAPTURE_SLOTS)
                later[cmd.from_slot] = kRead;
            break;
        default: break;
        }
    }
}

/* The bytes of an image's pixels with its smaller levels. */
size_t image_bytes(const ZrImage *image) {
    size_t bytes = 0;
    for (int level = 0; level < image->levels; level++)
        bytes += static_cast<size_t>(std::max(image->width >> level, 1)) *
                 static_cast<size_t>(std::max(image->height >> level, 1)) * 4;
    return bytes;
}

/* Whether a texture has the size of an update's level 0. */
bool texture_of_size(const ZrGpuTexture *texture, const ImageOp &op) {
    int width = 0, height = 0;
    zr_gpu_texture_size(texture, &width, &height);
    return width == op.width && height == op.height;
}

/* Returns the pixel/block byte span for an Update op (either its owned pixels or zero-copy source). */
void op_pixel_bytes(const ImageOp &op, const uint8_t **data_out, size_t *size_out) {
    if (!op.pixels.empty()) {
        *data_out = op.pixels.data();
        *size_out = op.pixels.size();
        return;
    }
    if (op.source) {
        const std::vector<uint8_t> &buf =
            op.gpu_format != ZR_GPU_FORMAT_RGBA8 ? op.source->compressed : op.source->rgba;
        *data_out = buf.data();
        *size_out = buf.size();
        return;
    }
    *data_out = nullptr;
    *size_out = 0;
}

/* Releases CPU pixel/block buffers carried by an ImageOp as soon as the GPU upload finishes. */
void clear_op_buffers(ImageOp &op) {
    std::vector<uint8_t>().swap(op.pixels);
    op.source.reset();
    op.pbr_normal.reset();
    op.pbr_rmh.reset();
}

/* An update of an image with smaller levels or block-compressed format: every level from the update's data.
 * Returns total bytes uploaded so the caller can flush staging periodically. */
size_t write_image_levels(ZrGpuDevice *gpu, ImageOp &op) {
    ZrImage *image = op.image;
    const int levels = op.levels > 0 ? op.levels : image->levels;
    /* An image given levels later (video.mipmaps), or another size or format (a replacement), gets
     * a texture with them in place of its own. */
    if (image->texture && (zr_gpu_texture_levels(image->texture) != levels || !texture_of_size(image->texture, op) ||
                           zr_gpu_texture_format(image->texture) != op.gpu_format)) {
        zr_gpu_texture_destroy(gpu, image->texture);
        image->texture = nullptr;
    }
    if (!image->texture) {
        image->texture = zr_gpu_texture_create_levels(gpu, op.width, op.height, op.gpu_format,
                                                      ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST, levels);
        if (!image->texture)
            return 0;
    }
    zr_gpu_texture_set_scale(image->texture, op.scale);
    zr_gpu_texture_set_alpha_norm(image->texture, op.alpha_norm);
    const uint8_t *data = nullptr;
    size_t data_size = 0;
    op_pixel_bytes(op, &data, &data_size);
    const uint32_t block = zr_dds::gpu_block_bytes(op.gpu_format);
    size_t at = 0;
    for (int level = 0; level < levels && data && at < data_size; level++) {
        const uint32_t lw = static_cast<uint32_t>(std::max(op.width >> level, 1));
        const uint32_t lh = static_cast<uint32_t>(std::max(op.height >> level, 1));
        if (block) {
            zr_gpu_texture_write_blocks_level(gpu, image->texture, level, data + at);
            at += static_cast<size_t>((lw + 3u) / 4u) * static_cast<size_t>((lh + 3u) / 4u) * block;
        } else {
            zr_gpu_texture_write_level_alpha(gpu, image->texture, level, data + at, level == 0 ? op.alpha_high : -1);
            at += static_cast<size_t>(lw) * static_cast<size_t>(lh) * 4;
        }
    }
    return at;
}

/* Uploads or clears one linear PBR companion texture (normal_tex or pbr_rmh_tex) on the
 * render thread, using GPU-native BC blocks (BC5/BC7/etc.) or compact RG8 when available,
 * or building a mip chain when multi-level filtering is active. Returns uploaded bytes. */
size_t sync_pbr_texture(ZrGpuDevice *gpu, ZrGpuTexture *&slot, const std::shared_ptr<const zr_replace::Picture> &pic,
                        bool is_normal, int base_levels) {
    if (!pic || !pic->has_pixels() || pic->width <= 0 || pic->height <= 0) {
        if (slot) {
            zr_gpu_texture_destroy(gpu, slot);
            slot = nullptr;
        }
        return 0;
    }
    const uint32_t block = zr_dds::gpu_block_bytes(pic->gpu_format);
    if (block && zr_gpu_has_bc7(gpu) && (base_levels <= 1 || pic->mip_levels > 1)) {
        const int levels = std::max(pic->mip_levels, 1);
        if (slot) {
            int w = 0, h = 0;
            zr_gpu_texture_size(slot, &w, &h);
            if (w != pic->width || h != pic->height || zr_gpu_texture_levels(slot) != levels ||
                zr_gpu_texture_format(slot) != pic->gpu_format) {
                zr_gpu_texture_destroy(gpu, slot);
                slot = nullptr;
            }
        }
        if (!slot) {
            slot = zr_gpu_texture_create_levels(gpu, pic->width, pic->height, pic->gpu_format,
                                                ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST, levels);
            if (!slot)
                return 0;
        }
        if (!is_normal)
            zr_gpu_texture_set_rmh_flags(slot, pic->rmh_flags);
        size_t at = 0;
        for (int level = 0; level < levels && at < pic->compressed.size(); level++) {
            const uint32_t lw = static_cast<uint32_t>(std::max(pic->width >> level, 1));
            const uint32_t lh = static_cast<uint32_t>(std::max(pic->height >> level, 1));
            zr_gpu_texture_write_blocks_level(gpu, slot, level, pic->compressed.data() + at);
            at += static_cast<size_t>((lw + 3u) / 4u) * static_cast<size_t>((lh + 3u) / 4u) * block;
        }
        return at;
    }
    const bool is_rg8 = !is_normal && ((pic->gpu_format == ZR_GPU_FORMAT_RG8 && pic->channels == 2) ||
                                       (pic->gpu_format == ZR_GPU_FORMAT_BC5));
    const int upload_fmt = is_rg8 ? ZR_GPU_FORMAT_RG8 : ZR_GPU_FORMAT_RGBA8;
    const size_t stride = is_rg8 ? 2u : 4u;
    const uint8_t *pixel_src = nullptr;
    std::vector<uint8_t> decoded;
    int pre_mips = 1;
    if (block) {
        decoded.resize(static_cast<size_t>(pic->width) * static_cast<size_t>(pic->height) * stride);
        const bool ok = is_rg8
                            ? zr_dds::decode_bc5_to_rg8(pic->width, pic->height, pic->compressed.data(), decoded.data())
                            : zr_dds::decode_bc_to_rgba(pic->gpu_format, pic->width, pic->height,
                                                        pic->compressed.data(), is_normal, decoded.data());
        if (!ok)
            return 0;
        pixel_src = decoded.data();
    } else {
        pixel_src = pic->rgba.data();
        pre_mips = std::max(pic->mip_levels, 1);
    }
    int levels = 1;
    if (pre_mips > 1) {
        levels = pre_mips;
    } else if (base_levels > 1) {
        int m = std::max(pic->width, pic->height);
        while (m > 1 && levels < 8) {
            m >>= 1;
            levels++;
        }
    }
    if (slot) {
        int w = 0, h = 0;
        zr_gpu_texture_size(slot, &w, &h);
        if (w != pic->width || h != pic->height || zr_gpu_texture_levels(slot) != levels ||
            zr_gpu_texture_format(slot) != upload_fmt) {
            zr_gpu_texture_destroy(gpu, slot);
            slot = nullptr;
        }
    }
    if (!slot) {
        slot = zr_gpu_texture_create_levels(gpu, pic->width, pic->height, upload_fmt,
                                            ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST, levels);
        if (!slot)
            return 0;
    }
    if (!is_normal)
        zr_gpu_texture_set_rmh_flags(slot, pic->rmh_flags);
    if (pre_mips > 1) {
        size_t at = 0;
        for (int level = 0; level < levels && at < pic->rgba.size(); level++) {
            const int lw = std::max(pic->width >> level, 1);
            const int lh = std::max(pic->height >> level, 1);
            zr_gpu_texture_write_level(gpu, slot, level, pic->rgba.data() + at);
            at += static_cast<size_t>(lw) * static_cast<size_t>(lh) * stride;
        }
        return at;
    }
    zr_gpu_texture_write_level(gpu, slot, 0, pixel_src);
    size_t uploaded = static_cast<size_t>(pic->width) * static_cast<size_t>(pic->height) * stride;
    if (levels <= 1)
        return uploaded;
    int prev_w = pic->width, prev_h = pic->height;
    std::vector<uint8_t> prev;
    std::vector<uint8_t> next;
    for (int level = 1; level < levels; level++) {
        const uint8_t *src = (level == 1) ? pixel_src : prev.data();
        const int cur_w = std::max(prev_w >> 1, 1);
        const int cur_h = std::max(prev_h >> 1, 1);
        next.resize(static_cast<size_t>(cur_w) * static_cast<size_t>(cur_h) * stride);
        for (int y = 0; y < cur_h; y++) {
            const int y0 = std::min(y * 2, prev_h - 1);
            const int y1 = std::min(y * 2 + 1, prev_h - 1);
            const uint8_t *row0 = src + static_cast<size_t>(y0) * static_cast<size_t>(prev_w) * stride;
            const uint8_t *row1 = src + static_cast<size_t>(y1) * static_cast<size_t>(prev_w) * stride;
            uint8_t *dst_row = next.data() + static_cast<size_t>(y) * static_cast<size_t>(cur_w) * stride;
            for (int x = 0; x < cur_w; x++) {
                const int x0 = std::min(x * 2, prev_w - 1);
                const int x1 = std::min(x * 2 + 1, prev_w - 1);
                const uint8_t *p00 = row0 + static_cast<size_t>(x0) * stride;
                const uint8_t *p10 = row0 + static_cast<size_t>(x1) * stride;
                const uint8_t *p01 = row1 + static_cast<size_t>(x0) * stride;
                const uint8_t *p11 = row1 + static_cast<size_t>(x1) * stride;
                uint8_t *dst = dst_row + static_cast<size_t>(x) * stride;
                if (is_normal) {
                    auto decode = [](uint8_t v) { return static_cast<float>(v) * (2.0f / 255.0f) - 1.0f; };
                    float nx = decode(p00[0]) + decode(p10[0]) + decode(p01[0]) + decode(p11[0]);
                    float ny = decode(p00[1]) + decode(p10[1]) + decode(p01[1]) + decode(p11[1]);
                    float nz = decode(p00[2]) + decode(p10[2]) + decode(p01[2]) + decode(p11[2]);
                    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                    if (len > 1e-5f) {
                        nx /= len;
                        ny /= len;
                        nz /= len;
                    } else {
                        nx = 0.0f;
                        ny = 0.0f;
                        nz = 1.0f;
                    }
                    auto encode = [](float v) -> uint8_t {
                        return static_cast<uint8_t>(std::clamp(std::lround((v * 0.5f + 0.5f) * 255.0f), 0l, 255l));
                    };
                    dst[0] = encode(nx);
                    dst[1] = encode(ny);
                    dst[2] = encode(nz);
                    dst[3] = 255;
                } else if (is_rg8) {
                    dst[0] = static_cast<uint8_t>((p00[0] + p10[0] + p01[0] + p11[0] + 2) >> 2);
                    dst[1] = static_cast<uint8_t>((p00[1] + p10[1] + p01[1] + p11[1] + 2) >> 2);
                } else {
                    dst[0] = static_cast<uint8_t>((p00[0] + p10[0] + p01[0] + p11[0] + 2) >> 2);
                    dst[1] = static_cast<uint8_t>((p00[1] + p10[1] + p01[1] + p11[1] + 2) >> 2);
                    dst[2] = static_cast<uint8_t>((p00[2] + p10[2] + p01[2] + p11[2] + 2) >> 2);
                    /* Preserve RMH channel-presence bitmask in alpha across mip levels. */
                    dst[3] = p00[3];
                }
            }
        }
        zr_gpu_texture_write_level(gpu, slot, level, next.data());
        uploaded += next.size();
        prev.swap(next);
        prev_w = cur_w;
        prev_h = cur_h;
    }
    return uploaded;
}

/* Synchronises an image's optional PBR companion GPU textures with an Update op and attaches them
 * to image->texture. Zero GPU work when neither old nor new companions exist. */
size_t sync_image_pbr(ZrGpuDevice *gpu, ZrImage *image, const ImageOp &op) {
    if (!image->texture)
        return 0;
    const bool has_old = image->normal_tex != nullptr || image->pbr_rmh_tex != nullptr;
    const bool has_new = (op.pbr_normal && op.pbr_normal->has_pixels()) ||
                         (op.pbr_rmh && op.pbr_rmh->has_pixels());
    if (!has_old && !has_new)
        return 0;
    const int base_levels = std::max(op.levels > 0 ? op.levels : image->levels, 1);
    zr_gpu_texture_set_pbr(gpu, image->texture, nullptr, nullptr);
    size_t uploaded = 0;
    uploaded += sync_pbr_texture(gpu, image->normal_tex, op.pbr_normal, true, base_levels);
    uploaded += sync_pbr_texture(gpu, image->pbr_rmh_tex, op.pbr_rmh, false, base_levels);
    zr_gpu_texture_set_pbr(gpu, image->texture, image->normal_tex, image->pbr_rmh_tex);
    return uploaded;
}

} // namespace

ZrGpuTexture *ZrContext::capture(int slot, bool native) {
    if (slot < 0 || slot >= ZR_CAPTURE_SLOTS)
        return nullptr;
    if (captures[slot] && capture_native[slot] != native) {
        zr_gpu_flush(gpu);
        zr_gpu_texture_destroy(gpu, captures[slot]);
        captures[slot] = nullptr;
    }
    if (!captures[slot]) {
        const int w = native ? space_width : target_width;
        const int h = native ? ZR_GAME_HEIGHT : target_height;
        const bool original = w == space_width && h == ZR_GAME_HEIGHT;
        /* A capture can be drawn into as a page of an effect (zr_target_page_begin). */
        captures[slot] = original ? zr_gpu_texture_create(gpu, w, h, ZR_GPU_FORMAT_RGBA8,
                                                          kCaptureUsage | ZR_GPU_USAGE_TARGET)
                                  : zr_gpu_texture_try_create(gpu, w, h, ZR_GPU_FORMAT_RGBA8,
                                                              kCaptureUsage | ZR_GPU_USAGE_TARGET);
        if (!captures[slot])
            zlog_write(log_channel(), ZLOG_WARN, "no capture of %d x %d", w, h);
        zr_gpu_texture_set_space(captures[slot], space_width, ZR_GAME_HEIGHT);
        capture_native[slot] = native;
    }
    return captures[slot];
}

ZrGpuTexture *ZrContext::capture_any(int slot) {
    if (slot < 0 || slot >= ZR_CAPTURE_SLOTS)
        return nullptr;
    if (deferred_capture_slot == slot && deferred_capture_target)
        return deferred_capture_target;
    return captures[slot] ? captures[slot] : capture(slot, false);
}

void ZrContext::set_target_size(int width, int height, int space) {
    if (width == target_width && height == target_height && space == space_width && targets[current_target])
        return;
    const bool original = width == space && height == ZR_GAME_HEIGHT;
    auto make = [&](int format, int usage) {
        return original ? zr_gpu_texture_create(gpu, width, height, format, usage)
                        : zr_gpu_texture_try_create(gpu, width, height, format, usage);
    };
    const bool had = targets[0] != nullptr || targets[1] != nullptr;
    const bool need0 = !had || targets[0] != nullptr;
    const bool need1 = had && targets[1] != nullptr;
    ZrGpuTexture *made[2] = {nullptr, nullptr};
    bool targets_made = true;
    if (need0) {
        made[0] = make(ZR_GPU_FORMAT_RGBA16F, target_usage());
        targets_made = made[0] != nullptr;
    }
    if (targets_made && need1) {
        made[1] = make(ZR_GPU_FORMAT_RGBA16F, target_usage());
        targets_made = made[1] != nullptr;
    }
    /* The depth can be sampled, which changes nothing it draws. */
    ZrGpuTexture *made_depth =
        targets_made ? make(ZR_GPU_FORMAT_DEPTH24_STENCIL8, ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED) : nullptr;
    if (output_supported < 0)
        output_supported = zr_gpu_outputs_supported(gpu, kOutputSet)                  ? kOutputSet
                           : zr_gpu_outputs_supported(gpu, 1 << ZR_GPU_OUTPUT_MOTION) ? 1 << ZR_GPU_OUTPUT_MOTION
                                                                                      : 0;
    ZrGpuTexture *made_outputs[ZR_GPU_OUTPUT_KINDS] = {};
    bool outputs_made = made_depth != nullptr;
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS && outputs_made; k++) {
        if (output_set & (1 << k)) {
            made_outputs[k] =
                make(zr_gpu_output_format(k), ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_SAMPLED);
            outputs_made = made_outputs[k] != nullptr;
        }
    }
    if (!targets_made || !made_depth || !outputs_made) {
        zr_gpu_texture_destroy(gpu, made[0]);
        zr_gpu_texture_destroy(gpu, made[1]);
        zr_gpu_texture_destroy(gpu, made_depth);
        for (ZrGpuTexture *t : made_outputs)
            zr_gpu_texture_destroy(gpu, t);
        zlog_write(log_channel(), ZLOG_WARN, "the internal resolution %d x %d cannot be made on this graphics card, %s",
                   width, height, original ? "nothing is drawn" : "the original 512 x 448 is used");
        {
            std::lock_guard<std::mutex> lock(options_mutex);
            failed_width = width;
            failed_height = height;
        }
        if (!original)
            set_target_size(space, ZR_GAME_HEIGHT, space);
        return;
    }
    for (ZrGpuTexture *t : {made[0], made[1], made_depth})
        if (t)
            zr_gpu_texture_set_space(t, space, ZR_GAME_HEIGHT);
    for (ZrGpuTexture *t : made_outputs)
        zr_gpu_texture_set_space(t, space, ZR_GAME_HEIGHT);
    const int space_before = space_width;
    space_width = space;
    target_width = width;
    target_height = height;
    if (had) {
        /* The pictures of the live targets and of the captures stay, drawn at the new size. The
         * depth and the mask start cleared. */
        if (!first_frame) {
            if (targets[0] && made[0])
                scaled_copy(gpu, targets[0], made[0], space_before);
            if (targets[1] && made[1])
                scaled_copy(gpu, targets[1], made[1], space_before);
        }
        for (int slot = 0; slot < ZR_CAPTURE_SLOTS; slot++) {
            ZrGpuTexture *&old = captures[slot];
            if (!old)
                continue;
            if (capture_native[slot]) {
                if (space == space_before)
                    continue;
                ZrGpuTexture *grown = zr_gpu_texture_create(gpu, space, ZR_GAME_HEIGHT, ZR_GPU_FORMAT_RGBA8,
                                                            kCaptureUsage | ZR_GPU_USAGE_TARGET);
                if (grown) {
                    zr_gpu_texture_set_space(grown, space, ZR_GAME_HEIGHT);
                    scaled_copy(gpu, old, grown, space_before);
                }
                zr_gpu_texture_destroy(gpu, old);
                old = grown;
                continue;
            }
            ZrGpuTexture *grown = original ? zr_gpu_texture_create(gpu, width, height, ZR_GPU_FORMAT_RGBA8,
                                                                   kCaptureUsage | ZR_GPU_USAGE_TARGET)
                                           : zr_gpu_texture_try_create(gpu, width, height, ZR_GPU_FORMAT_RGBA8,
                                                                       kCaptureUsage | ZR_GPU_USAGE_TARGET);
            if (grown) {
                zr_gpu_texture_set_space(grown, space, ZR_GAME_HEIGHT);
                scaled_copy(gpu, old, grown, space_before);
            }
            zr_gpu_texture_destroy(gpu, old);
            old = grown;
        }
        zr_gpu_flush(gpu);
        zr_gpu_texture_destroy(gpu, targets[0]);
        zr_gpu_texture_destroy(gpu, targets[1]);
        zr_gpu_texture_destroy(gpu, depth);
        for (ZrGpuTexture *t : outputs)
            zr_gpu_texture_destroy(gpu, t);
        zlog_write(log_channel(), ZLOG_INFO, "internal resolution %d x %d", width, height);
    }
    targets[0] = made[0];
    targets[1] = made[1];
    depth = made_depth;
    /* The outputs start cleared: every frame clears them at its start. */
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
        outputs[k] = made_outputs[k];
    zr_views::set_size(views, width, height, space);
}

void ZrContext::set_outputs(int set) {
    set &= std::max(output_supported, 0);
    if (set == output_set)
        return;
    /* Recorded work may still draw into the textures of the set before. */
    zr_gpu_flush(gpu);
    const bool original = target_width == space_width && target_height == ZR_GAME_HEIGHT;
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++) {
        const bool wanted = (set & (1 << k)) != 0;
        if (wanted == (outputs[k] != nullptr))
            continue;
        zr_gpu_texture_destroy(gpu, outputs[k]);
        outputs[k] = nullptr;
        if (!wanted)
            continue;
        /* Sampled by the passes of the picture's improvements (zr_picture.h). */
        const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_COPY_SOURCE | ZR_GPU_USAGE_SAMPLED;
        outputs[k] = original
                         ? zr_gpu_texture_create(gpu, target_width, target_height, zr_gpu_output_format(k), usage)
                         : zr_gpu_texture_try_create(gpu, target_width, target_height, zr_gpu_output_format(k), usage);
        if (outputs[k])
            zr_gpu_texture_set_space(outputs[k], space_width, ZR_GAME_HEIGHT);
        else
            set &= ~(1 << k);
    }
    output_set = set;
}

void ZrContext::apply_image_ops(ZrFrame *frame, std::vector<ZrImage *> &to_destroy) {
    /* Image work recorded before this frame was submitted. Skip an earlier Update when a later
     * Update for the same image exists in the same frame (e.g. lazy level-0 creation immediately
     * followed by scenery mipmap generation), avoiding a throwaway GPU texture creation + upload. */
    const size_t op_count = frame->image_ops.size();
    /* Cap in-flight staging memory during giant scene loads by flushing every 48 MiB uploaded. */
    constexpr size_t kUploadFlushBytes = 48u << 20;
    size_t uploaded_since_flush = 0;
    for (size_t op_i = 0; op_i < op_count; op_i++) {
        ImageOp &op = frame->image_ops[op_i];
        if (op.kind == ImageOp::Update) {
            bool superseded = false;
            for (size_t j = op_i + 1; j < op_count; j++) {
                if (frame->image_ops[j].image == op.image && frame->image_ops[j].kind == ImageOp::Update) {
                    superseded = true;
                    break;
                }
            }
            if (superseded) {
                clear_op_buffers(op);
                continue;
            }
            if (op.image->levels > 1 || op.levels > 1 || op.gpu_format != ZR_GPU_FORMAT_RGBA8) {
                uploaded_since_flush += write_image_levels(gpu, op);
                uploaded_since_flush += sync_image_pbr(gpu, op.image, op);
                clear_op_buffers(op);
                if (uploaded_since_flush >= kUploadFlushBytes) {
                    zr_gpu_flush_uploads(gpu, true);
                    uploaded_since_flush = 0;
                }
                continue;
            }
            /* A replacement, or the own pixels after one, comes with another size or format. */
            if (op.image->texture && (!texture_of_size(op.image->texture, op) ||
                                      zr_gpu_texture_levels(op.image->texture) != 1 ||
                                      zr_gpu_texture_format(op.image->texture) != ZR_GPU_FORMAT_RGBA8)) {
                zr_gpu_texture_destroy(gpu, op.image->texture);
                op.image->texture = nullptr;
            }
            if (!op.image->texture) {
                op.image->texture = zr_gpu_texture_create(gpu, op.width, op.height, ZR_GPU_FORMAT_RGBA8,
                                                          ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
                if (!op.image->texture) {
                    clear_op_buffers(op);
                    continue;
                }
            }
            zr_gpu_texture_set_scale(op.image->texture, op.scale);
            zr_gpu_texture_set_alpha_norm(op.image->texture, false);
            const uint8_t *data = nullptr;
            size_t data_size = 0;
            op_pixel_bytes(op, &data, &data_size);
            if (data) {
                zr_gpu_texture_write_alpha(gpu, op.image->texture, 0, 0, op.width, op.height, data, op.alpha_high);
                uploaded_since_flush += static_cast<size_t>(op.width) * static_cast<size_t>(op.height) * 4u;
            }
            uploaded_since_flush += sync_image_pbr(gpu, op.image, op);
            clear_op_buffers(op);
            if (uploaded_since_flush >= kUploadFlushBytes) {
                zr_gpu_flush_uploads(gpu, true);
                uploaded_since_flush = 0;
            }
        } else {
            to_destroy.push_back(op.image);
        }
    }
}

void ZrContext::finish_frame(ZrFrame *frame, std::vector<ZrImage *> &to_destroy) {
    for (ZrImage *image : to_destroy) {
        if (image->texture)
            zr_gpu_texture_destroy(gpu, image->texture);
        if (image->normal_tex)
            zr_gpu_texture_destroy(gpu, image->normal_tex);
        if (image->pbr_rmh_tex)
            zr_gpu_texture_destroy(gpu, image->pbr_rmh_tex);
        delete image;
    }
    frames.fetch_add(1);
    {
        /* The frame's arrays serve a later frame, which then does not grow them again. */
        std::lock_guard<std::mutex> lock(spare_mutex);
        if (spare.size() < kSpareArrays) {
            FrameArrays &arrays = spare.emplace_back();
            auto recycle = [](auto &dst, auto &src) {
                const size_t used = src.size();
                const size_t cap = src.capacity();
                dst.swap(src);
                dst.clear();
                /* Release oversized capacity after transient spikes (e.g. heavy battle/cutscene). */
                if (cap * sizeof(dst[0]) > (2u << 20) && cap > std::max<size_t>(used, 1) * 4)
                    dst.shrink_to_fit();
            };
            recycle(arrays.vertices, frame->vertices);
            recycle(arrays.seconds, frame->seconds);
            recycle(arrays.surface, frame->surface);
            recycle(arrays.indices, frame->indices);
            recycle(arrays.commands, frame->commands);
            recycle(arrays.placed_scratch, frame->placed_scratch);
        }
        if (frame->vstage && vstage_spare.size() < kSpareArrays) {
            frame->vstage->clear();
            vstage_spare.push_back(frame->vstage);
            frame->vstage = nullptr;
        }
        if (frame->shadow && !shadow_spare) {
            frame->shadow->clear();
            shadow_spare = frame->shadow;
            frame->shadow = nullptr;
        }
    }
    delete frame;
}

void ZrContext::execute(ZrFrame *frame) {
    const bool empty_repeat =
        frame->commands.empty() && !frame->scene && !frame->vstage && !frame->shadow && !frame->hold;
    bool skip_draw = frames.load(std::memory_order_relaxed) < skip_draw_until.load(std::memory_order_relaxed);
    if (!skip_draw && has_window && shown_once && window_shown.load(std::memory_order_relaxed) && !frame->hold &&
        frame->external_outputs == 0 && zr_views::level(views) == zr_views::kNone &&
        (!frame->vstage || !frame->vstage->compare) && frame->width == target_width &&
        frame->height == target_height && frame->space_width == space_width) {
        if (const uint64_t min_interval = present_min_interval.load(std::memory_order_relaxed)) {
            uint64_t last = 0;
            {
                std::lock_guard<std::mutex> lock(present_mutex);
                last = last_present_ns;
            }
            /* While fast-forward is active, skip GPU drawing for intermediate frames that will
             * not be presented anyway. Never let an empty repeat frame (x{1,2,3}_frame_repeat)
             * hijack a present slot and reset last_present_ns with a stale target while newly
             * drawn frames (e.g. FMV pictures) were skipped or are arriving. On heavy GPU scenes
             * where one drawn frame takes longer than min_interval, extend the skip window up to
             * min(ff_last_draw_ns, 60 ms) so the game thread can reach full fast-forward speed
             * while still updating the display smoothly. */
            const uint64_t effective_interval =
                std::max(min_interval, std::min<uint64_t>(ff_last_draw_ns, 60000000ull));
            const uint64_t now = zp_time_ns();
            if (empty_repeat && (ff_skipped_drawn || (last != 0 && now >= last && now - last < 50000000ull))) {
                skip_draw = true;
            } else if (last != 0 && now >= last && now - last < effective_interval) {
                bool uninitialized_capture = false;
                for (const Cmd &c : frame->commands) {
                    if (c.type == CmdType::Capture && c.slot >= 0 && c.slot < ZR_CAPTURE_SLOTS &&
                        !captures[c.slot] && deferred_capture_slot != c.slot) {
                        uninitialized_capture = true;
                        break;
                    }
                }
                if (!uninitialized_capture)
                    skip_draw = true;
            }
        } else {
            ff_last_draw_ns = 0;
            ff_skipped_drawn = false;
        }
    }
    if (skip_draw) {
        if (!empty_repeat)
            ff_skipped_drawn = true;
        std::vector<ZrImage *> to_destroy;
        apply_image_ops(frame, to_destroy);
        const bool vstage_wrote = zr_vstage::apply_uploads(vstage, frame->vstage);
        const bool shadow_wrote = apply_shadow_uploads(frame);
        if (!frame->image_ops.empty() || vstage_wrote || shadow_wrote)
            zr_gpu_flush(gpu);
        finish_frame(frame, to_destroy);
        return;
    }
    if (!empty_repeat)
        ff_skipped_drawn = false;
    const uint64_t exec_start_ns = zp_time_ns();
    /* Snapshot paper white under options_mutex and flush pending present/HDR updates before
     * rendering so run_tonemap() sees the current HDR state without a 1-frame lag or data race. */
    float frame_hdr_paper_white = 200.0f;
    {
        int flush_vsync = ZR_VSYNC_ON;
        int flush_hdr_mode = ZR_HDR_OFF;
        bool flush_hdr_display = false;
        bool flush_present = false;
        {
            std::lock_guard<std::mutex> lock(options_mutex);
            frame_hdr_paper_white = hdr_paper_white;
            if (present_dirty) {
                flush_vsync = present.vsync;
                flush_hdr_mode = hdr_mode;
                flush_hdr_display = hdr_display;
                flush_present = true;
                present_dirty = false;
            }
        }
        if (flush_present) {
            zr_gpu_set_vsync_mode(gpu, flush_vsync);
            zr_gpu_set_hdr(gpu, flush_hdr_mode, flush_hdr_display, frame_hdr_paper_white);
        }
    }
    /* Resolve any deferred trailing full-target capture from the previous frame before resizing or
     * overwriting the target. If this frame never reads the slot before overwriting it whole, the
     * copy (and capture allocation) is skipped completely. */
    if (deferred_capture_slot >= 0) {
        const int slot = deferred_capture_slot;
        ZrGpuTexture *src = deferred_capture_target;
        deferred_capture_slot = -1;
        deferred_capture_target = nullptr;
        const bool resizing =
            frame->width != target_width || frame->height != target_height || frame->space_width != space_width;
        const bool want_keep = !frame->hold && zr_views::level(views) == zr_views::kFrame;
        bool must_materialize = resizing || frame->hold || want_keep || !src;
        if (!must_materialize) {
            bool overwritten = false;
            for (const Cmd &c : frame->commands) {
                if ((c.type == CmdType::Draw &&
                     ((c.texture.kind == ZR_TEXTURE_CAPTURE && c.texture.slot == slot) ||
                      (c.texture2.kind == ZR_TEXTURE_CAPTURE && c.texture2.slot == slot))) ||
                    ((c.type == CmdType::Glow || c.type == CmdType::Copies || c.type == CmdType::PageBegin) &&
                     c.slot == slot) ||
                    (c.type == CmdType::Downsample && c.from_slot == slot)) {
                    must_materialize = true;
                    break;
                }
                if (c.type == CmdType::Capture && c.slot == slot) {
                    if (c.partial || c.frame_only)
                        must_materialize = true;
                    else
                        overwritten = true;
                    break;
                }
                if (c.type == CmdType::Downsample && c.slot == slot) {
                    overwritten = true;
                    break;
                }
            }
            if (!overwritten)
                must_materialize = true;
        }
        if (must_materialize && src) {
            if (ZrGpuTexture *dst = capture(slot, false)) {
                if (dst != src) {
                    if (!picture_state && zr_gpu_texture_format(src) != zr_gpu_texture_format(dst))
                        picture_state = zr_picture::create();
                    zr_picture::copy_format(gpu, picture_state, src, dst);
                }
            }
        } else if (!must_materialize && captures[slot]) {
            zr_gpu_flush(gpu);
            zr_gpu_texture_destroy(gpu, captures[slot]);
            captures[slot] = nullptr;
        }
    }
    /* The game target of the frame's size, and the extra outputs its readers ask for. */
    set_target_size(frame->width, frame->height, frame->space_width);
    set_outputs(frame->outputs_wanted);
    /* The size the reads of whole pictures bring a supersampled target down to: the frame's size
     * without the factor, or the target's own when it could not be made at the frame's size. */
    const bool made = target_width == frame->width && target_height == frame->height;
    base_width = made ? frame->base_width : target_width;
    base_height = made ? frame->base_height : target_height;
    /* The picture's improvements of the frame: the occlusion runs after its point when the outputs it
     * reads are drawn and the frame has a main view; the passes of an option that is off keep
     * nothing. */
    const ZrPictureOptions &picture_options = frame->picture;
    const int occlusion_kinds = 1 << ZR_GPU_OUTPUT_BASE_COLOR;
    const bool occlusion_on =
        picture_options.occlusion && frame->picture_view_valid && (output_set & occlusion_kinds) == occlusion_kinds;
    /* The anti-aliasing of the scene (SMAA, TAA) at the same point, after the occlusion. */
    const bool antialias_at_point =
        picture_options.antialiasing == ZR_ANTIALIASING_SMAA || picture_options.antialiasing == ZR_ANTIALIASING_TAA;
    /* The contact shadows at the same point, after the occlusion and before the anti-aliasing: with the
     * frame's dynamic shadows, its main view and the contact-id (or legacy id) output. */
    /* Without a surface that can cast one the passes find nothing and the picture stays as it is: a phone leaves
     * them out, and with them the output they read. The legacy id output does not tell. */
    static const bool contact_skips = zr_phone_way("ZOHAR_CONTACT_SKIP") && !std::getenv("ZOHAR_CONTACT_VIEW");
    const bool contact_casters = !contact_skips || (output_set & (1 << ZR_GPU_OUTPUT_CONTACT)) == 0 ||
                                 (frame->shadow && frame->shadow->has_contact_casters);
    const bool contact_on = frame->shadow && frame->shadow->contact && frame->shadow->cascades > 0 &&
                            frame->picture_view_valid && contact_casters &&
                            (output_set & ((1 << ZR_GPU_OUTPUT_CONTACT) | (1 << ZR_GPU_OUTPUT_ID))) != 0;
    /* The light the scenery throws on the lit surfaces at the same point, before the occlusion, when the
     * outputs it reads are drawn and the frame has a main view. */
    const int bounce_kinds = (1 << ZR_GPU_OUTPUT_BASE_COLOR) | (1 << ZR_GPU_OUTPUT_NORMAL);
    const bool bounce_on =
        picture_options.bounce && frame->picture_view_valid && (output_set & bounce_kinds) == bounce_kinds;
    /* The screen-space reflections at the same point, after the occlusion and before the
     * anti-aliasing, when the outputs they read are drawn, the frame has reflective surface draws
     * and the frame has a main view. */
    const int reflect_kinds = (1 << ZR_GPU_OUTPUT_REFLECT) | (1 << ZR_GPU_OUTPUT_NORMAL);
    const bool reflect_on = frame->reflections && frame->has_reflections && frame->picture_view_valid &&
                            (output_set & reflect_kinds) == reflect_kinds;
    const size_t scene_point =
        (occlusion_on || antialias_at_point || contact_on || bounce_on || reflect_on)
            ? occlusion_point(frame->commands)
            : SIZE_MAX;
    const size_t occlusion_after = occlusion_on ? scene_point : SIZE_MAX;
    const size_t antialias_after = antialias_at_point ? scene_point : SIZE_MAX;
    const size_t contact_after = contact_on ? scene_point : SIZE_MAX;
    if (contact_state && shadows.load() != ZR_SHADOWS_DYNAMIC)
        zr_contact::release(gpu, contact_state);
    if (contact_after != SIZE_MAX && !contact_state)
        contact_state = zr_contact::create();
    /* Whether the occlusion ran at the point, which the contact shadows and post-occlusion
     * translucent scene draws then take into account. */
    bool occluded = false;
    bool occluded_done = false;
    const size_t bounce_after = bounce_on ? scene_point : SIZE_MAX;
    if (bounce_state && !picture_options.bounce)
        zr_bounce::release(gpu, bounce_state);
    if (bounce_after != SIZE_MAX && !bounce_state)
        bounce_state = zr_bounce::create();
    if (picture_state && !picture_options.occlusion) {
        zr_gpu_set_occlusion(gpu, nullptr, nullptr, 0.0f, 0.0f, 0.0f);
        zr_picture::release_occlusion(gpu, picture_state);
    }
    if (picture_state && !picture_options.glow)
        zr_picture::release_glow(gpu, picture_state);
    const bool tonemap_on = picture_options.tone_mapping != ZR_TONE_MAPPING_CLASSIC;
    const bool pbr_active = picture_options.materials == ZR_MATERIALS_PBR &&
                            lighting.load(std::memory_order_relaxed) == ZR_LIGHTING_PIXEL &&
                            pbr_lighting.load(std::memory_order_relaxed);
    const bool cinema_configured = picture_options.dof != ZR_DOF_OFF || picture_options.lens_flare != 0;
    const bool cinema_on = cinema_configured && frame->cinema_enabled;
    if (cinema_state && !cinema_configured)
        zr_cinema::release(gpu, cinema_state);
    if (cinema_on && !cinema_state)
        cinema_state = zr_cinema::create();
    if (picture_state && !antialias_at_point)
        zr_picture::release_antialias(
            gpu, picture_state,
            tonemap_on || cinema_on || picture_options.bounce || picture_options.reflections || picture_options.glow);
    if ((occlusion_after != SIZE_MAX || antialias_after != SIZE_MAX || picture_options.glow || tonemap_on ||
         cinema_on) &&
        !picture_state)
        picture_state = zr_picture::create();
    const size_t reflect_after = reflect_on ? scene_point : SIZE_MAX;
    if (reflect_on) {
        reflect_idle_frames = 0;
    } else if (reflect_state) {
        if (!frame->reflections || ++reflect_idle_frames >= 60) {
            zr_reflect::release(gpu, reflect_state);
            reflect_idle_frames = 0;
        }
    }
    if (reflect_after != SIZE_MAX && !reflect_state)
        reflect_state = zr_reflect::create();
    std::vector<ZrImage *> to_destroy;
    apply_image_ops(frame, to_destroy);

    /* Auxiliary targets of sizes that went out of use are released between frames: idle ones after
     * 120 frames, or oldest first when the list is full. */
    const uint64_t now_frame = frames.load(std::memory_order_relaxed);
    for (size_t i = 0; i < aux.size();) {
        if (now_frame > aux[i].last_frame + 120) {
            zr_gpu_texture_destroy(gpu, aux[i].color);
            zr_gpu_texture_destroy(gpu, aux[i].depth);
            aux.erase(aux.begin() + static_cast<std::ptrdiff_t>(i));
            if (aux_current == static_cast<int>(i))
                aux_current = -1;
            else if (aux_current > static_cast<int>(i))
                aux_current--;
        } else {
            i++;
        }
    }
    while (aux.size() >= kAuxMaxTargets) {
        size_t victim = aux_current == 0 ? 1 : 0;
        zr_gpu_texture_destroy(gpu, aux[victim].color);
        zr_gpu_texture_destroy(gpu, aux[victim].depth);
        aux.erase(aux.begin() + static_cast<std::ptrdiff_t>(victim));
        if (aux_current > static_cast<int>(victim))
            aux_current--;
    }

    /* A frame draws in place into the picture of the frame before it. While held, the shown target
     * stays as it is: the first held frame draws into the other target (allocated lazily) from a
     * copy of the picture, and the held frames after it in place there. */
    const bool held = frame->hold;
    const bool copy = held && current_target == shown_target;
    int target_index = copy ? current_target ^ 1 : current_target;
    if (!targets[target_index]) {
        const bool original = target_width == space_width && target_height == ZR_GAME_HEIGHT;
        targets[target_index] = original ? zr_gpu_texture_create(gpu, target_width, target_height,
                                                                 ZR_GPU_FORMAT_RGBA16F, target_usage())
                                         : zr_gpu_texture_try_create(gpu, target_width, target_height,
                                                                     ZR_GPU_FORMAT_RGBA16F, target_usage());
        if (targets[target_index])
            zr_gpu_texture_set_space(targets[target_index], space_width, ZR_GAME_HEIGHT);
        else
            target_index = current_target;
    }
    if (held) {
        secondary_target_idle = 0;
    } else if (targets[target_index ^ 1] && ++secondary_target_idle >= 120) {
        zr_gpu_flush(gpu);
        zr_gpu_texture_destroy(gpu, targets[target_index ^ 1]);
        targets[target_index ^ 1] = nullptr;
        secondary_target_idle = 0;
    }
    ZrGpuTexture *target = targets[target_index];
    /* The programs of the reflections, built ahead (reflect_ahead) in the first frame that asks for
     * the reflections, so that the frame that first draws a reflective surface, in the middle of a
     * scene, finds them built. The last pass has a form with the occlusion's factor and one without,
     * and a copy of each that reads the shadow map: the form for the options as they are is built,
     * and its copy only with dynamic shadows, so the first frame after the occlusion or the shadows
     * change builds what is missing for them, if anything. After that the call tests a few flags. */
    if (reflect_ahead && frame->reflections && (output_set & reflect_kinds) == reflect_kinds && target) {
        if (!reflect_state)
            reflect_state = zr_reflect::create();
        zr_reflect::prepare(gpu, reflect_state, zr_gpu_texture_format(target),
                            picture_options.occlusion && (output_set & occlusion_kinds) == occlusion_kinds,
                            shadows.load() == ZR_SHADOWS_DYNAMIC);
    }
    /* The debug views keep the frame's draws, or its scene views, or nothing (the normal case). */
    const int views_level = held ? zr_views::kNone : zr_views::level(views);
    zr_views::Kept *kept = views_level == zr_views::kFrame ? zr_views::begin_keep(views) : nullptr;
    /* A frame starts from the picture of the frame before it, as drawing into the same
     * buffer did. The very first frame starts from black. */
    ZrGpuClear clear = {};
    if (first_frame) {
        clear.clear_color = clear.clear_depth = clear.clear_mask = true;
        first_frame = false;
        if (kept)
            kept->start_black = true;
    } else {
        if (copy)
            zr_gpu_copy(gpu, targets[current_target], target);
        if (kept)
            zr_views::keep_start_picture(views, target);
    }
    /* The pass that draws take part in: the game target or an auxiliary target. A pass on the game
     * target has its extra outputs when one of its draws writes them. A clear of the outputs waits
     * for the next pass that has them, since no pass between writes them, or for the frame's last
     * pass on the game target. */
    ZrGpuTexture *pass_color = target, *pass_depth = depth;
    /* The page of an effect that the draws go into (zr_target_page_begin), or null. */
    ZrGpuTexture *page_color = nullptr;
    bool page_is_native = false;
    /* The views draw the frame again from its captures, so they keep every one. */
    if (kept)
        dead_captures.assign(frame->commands.size(), 0);
    else
        find_dead_captures(frame->commands, dead_captures, open_pages);
    /* The last Glow command on the game target (which reads ZR_GPU_OUTPUT_BASE_COLOR), or 0 if none. */
    size_t last_glow = 0;
    if (picture_options.glow && (output_set & (1 << ZR_GPU_OUTPUT_BASE_COLOR))) {
        for (size_t i = 0; i < frame->commands.size(); i++)
            if (frame->commands[i].type == CmdType::Glow)
                last_glow = i + 1;
    }
    /* When tone mapping (AgX / ACES) or cinematic HDR effects are active, run them on the HDR 3D
     * scene, effects and glow before the first interface / post-layer draw (or after the last HDR
     * draw/glow when a frame has no UI). */
    size_t post_before = SIZE_MAX;
    if ((tonemap_on || cinema_on) && frame->picture_view_valid) {
        const size_t last_scene = scene_point != SIZE_MAX ? scene_point : occlusion_point(frame->commands);
        bool in_aux_scan = false, in_page_scan = false, saw_hdr = false;
        size_t last_hdr = SIZE_MAX, first_ui = SIZE_MAX;
        for (size_t i = 0; i < frame->commands.size(); i++) {
            const Cmd &c = frame->commands[i];
            if (c.type == CmdType::AuxBegin)
                in_aux_scan = true;
            else if (c.type == CmdType::AuxEnd)
                in_aux_scan = false;
            else if (c.type == CmdType::PageBegin)
                in_page_scan = true;
            else if (c.type == CmdType::PageEnd)
                in_page_scan = false;
            else if (!in_aux_scan && !in_page_scan) {
                const bool post_scene_ui =
                    (c.type == CmdType::Draw &&
                     (c.layer >= ZR_LAYER_INTERFACE ||
                      (last_scene != SIZE_MAX && i > last_scene && !c.scene && !c.world_effect &&
                       c.layer != ZR_LAYER_EFFECTS && c.anchor != ZR_ANCHOR_PICTURE &&
                       (c.desc.color_mask & ZR_COLOR_MASK_RGB) != 0))) ||
                    (c.type == CmdType::Capture && c.layer >= ZR_LAYER_INTERFACE);
                if (post_scene_ui && saw_hdr && first_ui == SIZE_MAX &&
                    (last_scene == SIZE_MAX || i > last_scene) && i >= last_glow) {
                    first_ui = i;
                } else if (!post_scene_ui && ((c.type == CmdType::Draw && c.layer < ZR_LAYER_INTERFACE) ||
                                              c.type == CmdType::Glow)) {
                    saw_hdr = true;
                    last_hdr = i;
                }
            }
        }
        if (saw_hdr)
            post_before = first_ui != SIZE_MAX ? first_ui : (last_hdr + 1);
    }
    const size_t tonemap_before = tonemap_on ? post_before : SIZE_MAX;
    bool hdr_active = tonemap_before != SIZE_MAX;
    bool cinema_pending = cinema_on && post_before != SIZE_MAX;
    const int external_set = frame->external_outputs & output_set;
    int scene_outputs = external_set;
    if (occlusion_on || bounce_on || last_glow > 0 || (cinema_on && picture_options.dof != ZR_DOF_OFF))
        scene_outputs |= output_set & (1 << ZR_GPU_OUTPUT_BASE_COLOR);
    if (bounce_on || reflect_on)
        scene_outputs |= output_set & (1 << ZR_GPU_OUTPUT_NORMAL);
    if (reflect_on)
        scene_outputs |= output_set & (1 << ZR_GPU_OUTPUT_REFLECT);
    if (contact_on)
        scene_outputs |= output_set & ((1 << ZR_GPU_OUTPUT_CONTACT) | (1 << ZR_GPU_OUTPUT_ID));
    if (picture_options.antialiasing == ZR_ANTIALIASING_TAA)
        scene_outputs |= output_set & (1 << ZR_GPU_OUTPUT_MOTION);
    auto needed_outputs = [&](size_t opening) -> int {
        if (scene_point == SIZE_MAX || opening <= scene_point)
            return scene_outputs;
        int need = external_set;
        if (opening < last_glow)
            need |= output_set & (1 << ZR_GPU_OUTPUT_BASE_COLOR);
        return need;
    };
    bool aux_failed = false; /* inside an auxiliary target that could not be created */
    uint32_t base = frame->vertices.empty()
                        ? 0
                        : zr_gpu_vertices(gpu, frame->vertices.data(), static_cast<uint32_t>(frame->vertices.size()));
    uint32_t index_base = frame->indices.empty() ? 0
                                                 : zr_gpu_indices(gpu, frame->indices.data(),
                                                                  static_cast<uint32_t>(frame->indices.size()), base);
    if (output_set > 0 || !frame->lighting.empty())
        for (const std::pair<uint32_t, uint32_t> &range : frame->surface_ranges)
            zr_gpu_vertex_surface(gpu, base + range.first, frame->surface.data() + range.first, range.second);
    for (const std::pair<uint32_t, uint32_t> &range : frame->second_ranges)
        zr_gpu_second_vertices(gpu, base + range.first, frame->seconds.data() + range.first, range.second);
    /* The lighting records of the draws lit per pixel, after those the device holds already. */
    const uint32_t lighting_base =
        frame->lighting.empty()
            ? 0
            : zr_gpu_lighting(gpu, frame->lighting.data(), static_cast<uint32_t>(frame->lighting.size()));
    /* The card's vertex stage runs before the frame's first pass, and so do the shadow passes. */
    zr_vstage::execute_before(vstage, frame->vstage);
    shadow_passes(frame);
    ZrGpuBuffer *card_vertices = nullptr, *card_indices = nullptr;
    zr_vstage::draw_buffers(vstage, &card_vertices, &card_indices);
    ZrGpuBuffer *card_surface = zr_vstage::surface_buffer(vstage);
    /* The second strips' vertices follow the frame's main card vertices. */
    const int64_t card_main_vertices = frame->vstage ? frame->vstage->vertices : 0;

    zprepass_draw.clear();
    zprepass_order.clear();
    zprepass_epochs.clear();
    size_t zprepass_next = 0;
    int pass_deferred_outputs = 0;
    if (!kept)
        zprepass_draw.assign(frame->commands.size(), 0);
    auto resolve_draw_texture = [&](const Cmd &cmd) -> ZrGpuTexture * {
        if (cmd.texture.kind == ZR_TEXTURE_IMAGE && cmd.texture.image)
            return cmd.texture.image->texture;
        if (cmd.texture.kind == ZR_TEXTURE_CAPTURE && cmd.texture.slot < ZR_CAPTURE_SLOTS)
            return capture_any(cmd.texture.slot);
        if (cmd.texture.kind == ZR_TEXTURE_AUX && aux_current >= 0)
            return aux[static_cast<size_t>(aux_current)].color;
        return nullptr;
    };
    auto is_active_draw = [&](const Cmd &cmd) -> bool {
        if (cmd.type != CmdType::Draw || cmd.count == 0)
            return false;
        if (cmd.texture.kind != ZR_TEXTURE_NONE) {
            ZrGpuTexture *t = resolve_draw_texture(cmd);
            if (!t || t == target)
                return false;
        }
        if (cmd.desc.lighting && (cmd.params.lighting == 0 || cmd.params.lighting > frame->lighting.size()))
            return false;
        return true;
    };
    auto emit_zprepass_epoch = [&](const ZPrepassEpoch &epoch, const ZrGpuClear &zclear) {
        zr_gpu_pass_begin(gpu, nullptr, pass_depth, &zclear);
        ZrGpuPipeline *zp_pipelines[3] = {};
        const size_t order_end = epoch.order_first + epoch.order_count;
        for (size_t k = epoch.order_first; k < order_end; k++) {
            const Cmd &cmd = frame->commands[zprepass_order[k]];
            const uint8_t topo = cmd.desc.topology % 3;
            if (!zp_pipelines[topo]) {
                ZrGpuPipelineDesc zdesc = {};
                zdesc.depth_test = ZR_DEPTH_GEQUAL;
                zdesc.depth_write = 1;
                zdesc.topology = topo;
                zdesc.has_depth = 1;
                zdesc.depth_only = 1;
                zp_pipelines[topo] = zr_gpu_pipeline_get(gpu, &zdesc);
            }
            ZrGpuDrawParams zparams = {};
            zparams.scissor_enable = cmd.params.scissor_enable;
            zparams.scissor_x = cmd.params.scissor_x;
            zparams.scissor_y = cmd.params.scissor_y;
            zparams.scissor_w = cmd.params.scissor_w;
            zparams.scissor_h = cmd.params.scissor_h;
            if (cmd.card)
                zr_gpu_draw_indexed_from(gpu, zp_pipelines[topo], nullptr, 0, card_vertices, card_indices, cmd.first,
                                         cmd.count,
                                         cmd.card_second ? static_cast<int32_t>(card_main_vertices + cmd.card_delta)
                                                         : 0,
                                         &zparams);
            else if (cmd.indexed)
                zr_gpu_draw_indexed(gpu, zp_pipelines[topo], nullptr, 0, index_base + cmd.first, cmd.count, &zparams);
            else
                zr_gpu_draw(gpu, zp_pipelines[topo], nullptr, 0, base + cmd.first, cmd.count, &zparams);
        }
        zr_gpu_pass_end(gpu);
    };
    /* Plans depth-only Z-Prepass epochs for strictly opaque scene draws within the pass starting
     * at `opening` on the game target. Preamble draws such as Ep2/Ep3's fullscreen clear quad
     * (depth_test=ALWAYS, depth_write=1, mask_write=CLEAR) run before the first epoch, so they
     * neither inhibit Z-Prepass nor pollute the epoch's alpha/mask channel tracking. */
    auto plan_pass_zprepass = [&](size_t opening, bool pass_has_outputs, bool can_defer_mrt) {
        static constexpr size_t kZPrepassMinDraws = 8;
        static constexpr size_t kZPrepassMinDrawsSplitMrt = 24;
        zprepass_epochs.clear();
        zprepass_order.clear();
        zprepass_next = 0;
        if (kept || pass_color != target || pass_depth != depth || !depth_first_pays())
            return;
        if (scene_point != SIZE_MAX && opening > scene_point)
            return;
        const size_t cmd_count = frame->commands.size();
        size_t pass_end = opening;
        for (; pass_end < cmd_count; pass_end++) {
            const Cmd &cmd = frame->commands[pass_end];
            if (cmd.type == CmdType::Clear || cmd.type == CmdType::Glow || cmd.type == CmdType::Downsample ||
                cmd.type == CmdType::AuxBegin || cmd.type == CmdType::PageBegin)
                break;
            if (cmd.type == CmdType::Capture && (pass_end >= dead_captures.size() || !dead_captures[pass_end]))
                break;
            if (pass_end == post_before)
                break;
            if (pass_end == scene_point) {
                pass_end++;
                break;
            }
        }
        auto is_eligible_opaque = [&](const Cmd &cmd) -> bool {
            return cmd.scene && cmd.layer == ZR_LAYER_SCENE && cmd.desc.has_depth && cmd.desc.depth_write &&
                   !cmd.desc.blend_enable && cmd.desc.depth_test == ZR_DEPTH_GEQUAL &&
                   cmd.params.alpha_test == ZR_ATEST_ALWAYS && !cmd.params.alpha_test_invert &&
                   cmd.desc.mask_test == ZR_MASK_TEST_OFF && cmd.desc.view == ZR_GPU_VIEW_NONE &&
                   (cmd.desc.color_mask & ZR_COLOR_MASK_RGB) != 0 && (!pass_has_outputs || cmd.surface_outputs);
        };
        bool seen_surface_writer = false;
        size_t i = opening;
        while (i < pass_end) {
            const Cmd &start_cmd = frame->commands[i];
            if (!is_active_draw(start_cmd) || !is_eligible_opaque(start_cmd)) {
                if (start_cmd.type == CmdType::Draw && writes_outputs(start_cmd) &&
                    (start_cmd.card || start_cmd.surface))
                    seen_surface_writer = true;
                i++;
                continue;
            }
            const size_t epoch_start = i;
            const size_t order_first = zprepass_order.size();
            const bool cheap_start =
                epoch_start == opening || !pass_has_outputs ||
                (can_defer_mrt && !seen_surface_writer && zprepass_epochs.empty());
            const size_t min_draws = cheap_start ? kZPrepassMinDraws : kZPrepassMinDrawsSplitMrt;
            bool epoch_wrote_alpha = false;
            bool epoch_wrote_mask = false;
            size_t j = epoch_start;
            for (; j < pass_end; j++) {
                const Cmd &cmd = frame->commands[j];
                if (!is_active_draw(cmd))
                    continue;
                const bool writes_alpha = (cmd.desc.color_mask & ZR_COLOR_MASK_ALPHA) != 0;
                const bool writes_mask = cmd.desc.mask_write != ZR_MASK_WRITE_KEEP;
                if (cmd.desc.has_depth && cmd.desc.depth_write) {
                    /* Every depth-writing draw in the epoch must use GEQUAL without blending or
                     * stencil gating, and must overwrite every channel that earlier draws in the
                     * epoch may have written (RGB, plus Alpha/Stencil if already written in this
                     * epoch, plus surface MRTs when extra outputs are attached). */
                    const bool covers_channels = (cmd.desc.color_mask & ZR_COLOR_MASK_RGB) != 0 &&
                                                 (!epoch_wrote_alpha || writes_alpha) &&
                                                 (!epoch_wrote_mask || writes_mask);
                    const bool safe_opaque_or_cutout =
                        !cmd.desc.blend_enable && cmd.desc.depth_test == ZR_DEPTH_GEQUAL &&
                        cmd.desc.mask_test == ZR_MASK_TEST_OFF && covers_channels &&
                        (!pass_has_outputs || !cmd.scene || cmd.surface_outputs);
                    if (!safe_opaque_or_cutout)
                        break;
                    if (is_eligible_opaque(cmd))
                        zprepass_order.push_back(static_cast<uint32_t>(j));
                }
                if (writes_alpha)
                    epoch_wrote_alpha = true;
                if (writes_mask)
                    epoch_wrote_mask = true;
                if (writes_outputs(cmd) && (cmd.card || cmd.surface))
                    seen_surface_writer = true;
            }
            const size_t count = zprepass_order.size() - order_first;
            if (count >= min_draws) {
                for (size_t k = order_first; k < order_first + count; k++)
                    zprepass_draw[zprepass_order[k]] = 1;
                /* Depth max (GEQUAL) is commutative and associative: sort prepass draws to minimise
                 * pipeline/buffer/scissor switches and maximise contiguous draw merging in push_draw. */
                std::sort(zprepass_order.begin() + static_cast<std::ptrdiff_t>(order_first),
                          zprepass_order.begin() + static_cast<std::ptrdiff_t>(order_first + count),
                          [&](uint32_t a_idx, uint32_t b_idx) {
                              const Cmd &a = frame->commands[a_idx];
                              const Cmd &b = frame->commands[b_idx];
                              if (a.desc.topology != b.desc.topology)
                                  return a.desc.topology < b.desc.topology;
                              if (a.params.scissor_enable != b.params.scissor_enable)
                                  return a.params.scissor_enable < b.params.scissor_enable;
                              if (a.params.scissor_enable) {
                                  if (a.params.scissor_x != b.params.scissor_x)
                                      return a.params.scissor_x < b.params.scissor_x;
                                  if (a.params.scissor_y != b.params.scissor_y)
                                      return a.params.scissor_y < b.params.scissor_y;
                                  if (a.params.scissor_w != b.params.scissor_w)
                                      return a.params.scissor_w < b.params.scissor_w;
                                  if (a.params.scissor_h != b.params.scissor_h)
                                      return a.params.scissor_h < b.params.scissor_h;
                              }
                              const int src_a = a.card ? 0 : (a.indexed ? 1 : 2);
                              const int src_b = b.card ? 0 : (b.indexed ? 1 : 2);
                              if (src_a != src_b)
                                  return src_a < src_b;
                              if (a.card) {
                                  const int64_t bv_a = a.card_second ? card_main_vertices + a.card_delta : 0;
                                  const int64_t bv_b = b.card_second ? card_main_vertices + b.card_delta : 0;
                                  if (bv_a != bv_b)
                                      return bv_a < bv_b;
                              }
                              return a.first < b.first;
                          });
                zprepass_epochs.push_back({epoch_start, order_first, count});
            } else {
                zprepass_order.resize(order_first);
            }
            i = j > epoch_start ? j : j + 1;
        }
    };

    int pass_outputs = 0, outputs_clear = 0;
    bool pass_depth_ro = false;
    ZrViewDepthMapping soft_mapping = {};
    const bool soft_view_ok =
        frame->picture_view_valid && depth != nullptr &&
        zr_views_depth_mapping(frame->picture_view.clip_matrix, frame->picture_view.screen_scale[2],
                               frame->picture_view.screen_offset[2], &soft_mapping) &&
        soft_mapping.linear;
    static constexpr float kSoftParticleFadeDist = 0.15f;
    if (soft_view_ok)
        zr_gpu_set_soft_depth(gpu, depth, soft_mapping.k, soft_mapping.c, kSoftParticleFadeDist);
    else
        zr_gpu_set_soft_depth(gpu, nullptr, 0.0f, 0.0f, 0.0f);
    if (output_set > 0)
        plan_output_passes(frame->commands, dead_captures, output_passes, scene_point, post_before);
    auto reopen_pass = [&](bool depth_ro) {
        zr_gpu_pass_end(gpu);
        if (pass_outputs != 0) {
            ZrGpuTexture *pass_outs[ZR_GPU_OUTPUT_KINDS] = {};
            for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
                if (pass_outputs & (1 << k))
                    pass_outs[k] = outputs[k];
            if (depth_ro)
                zr_gpu_pass_begin_depth_read_only(gpu, pass_color, pass_outs, pass_depth);
            else {
                ZrGpuClear reload = {};
                zr_gpu_pass_begin_outputs(gpu, pass_color, pass_outs, pass_depth, &reload);
            }
        } else if (depth_ro) {
            zr_gpu_pass_begin_depth_read_only(gpu, pass_color, nullptr, pass_depth);
        } else {
            ZrGpuClear reload = {};
            zr_gpu_pass_begin(gpu, pass_color, pass_depth, &reload);
        }
        pass_depth_ro = depth_ro;
    };
    auto pass_begin = [&](const ZrGpuClear *pass_clear, size_t opening) {
        pass_outputs = 0;
        pass_deferred_outputs = 0;
        pass_depth_ro = false;
        ZrGpuClear c = pass_clear ? *pass_clear : ZrGpuClear{};
        if (pass_color != target || output_set <= 0) {
            plan_pass_zprepass(opening, false, false);
            if (zprepass_next < zprepass_epochs.size() && zprepass_epochs[zprepass_next].start == opening) {
                ZrGpuClear zclear = {};
                zclear.clear_depth = c.clear_depth;
                zclear.clear_mask = c.clear_mask;
                zclear.z = c.z;
                zclear.mask = c.mask;
                emit_zprepass_epoch(zprepass_epochs[zprepass_next++], zclear);
                c.clear_depth = false;
                c.clear_mask = false;
            }
            zr_gpu_pass_begin(gpu, pass_color, pass_depth, &c);
            return;
        }
        if (c.clear_outputs)
            outputs_clear |= output_set;
        const int need = needed_outputs(opening);
        const uint8_t plan = opening < output_passes.size() ? output_passes[opening] : kPassWrites;
        const int clear_now = outputs_clear & need;
        const bool attach_outputs = need != 0 && ((plan & kPassWrites) || (clear_now != 0 && (plan & kPassLast)));
        plan_pass_zprepass(opening, attach_outputs, attach_outputs && clear_now == need);
        if (zprepass_next < zprepass_epochs.size() && zprepass_epochs[zprepass_next].start == opening) {
            ZrGpuClear zclear = {};
            zclear.clear_depth = c.clear_depth;
            zclear.clear_mask = c.clear_mask;
            zclear.z = c.z;
            zclear.mask = c.mask;
            emit_zprepass_epoch(zprepass_epochs[zprepass_next++], zclear);
            c.clear_depth = false;
            c.clear_mask = false;
        }
        /* When the first Z-Prepass epoch starts after a 2D-only preamble (e.g. Ep2/Ep3's
         * fullscreen clear quad) and all extra outputs are pending clear, defer attaching and
         * clearing the extra outputs until the post-prepass color+MRT pass so the preamble does
         * not store and reload 6 full-resolution MRTs. */
        bool defer_mrt = false;
        if (attach_outputs && clear_now == need && zprepass_next < zprepass_epochs.size() &&
            zprepass_epochs[zprepass_next].start > opening) {
            defer_mrt = true;
            for (size_t k = opening; k < zprepass_epochs[zprepass_next].start; k++) {
                const Cmd &cmd = frame->commands[k];
                if (cmd.type == CmdType::Draw && writes_outputs(cmd) && (cmd.card || cmd.surface)) {
                    defer_mrt = false;
                    break;
                }
            }
        }
        if (attach_outputs && !defer_mrt) {
            ZrGpuTexture *pass_outs[ZR_GPU_OUTPUT_KINDS] = {};
            for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
                if (need & (1 << k))
                    pass_outs[k] = outputs[k];
            c.clear_outputs = clear_now != 0;
            if (clear_now != 0)
                outputs_clear &= ~need;
            pass_outputs = need;
            zr_gpu_pass_begin_outputs(gpu, pass_color, pass_outs, pass_depth, &c);
        } else {
            if (defer_mrt)
                pass_deferred_outputs = need;
            c.clear_outputs = false;
            zr_gpu_pass_begin(gpu, pass_color, pass_depth, &c);
        }
    };
    if (kept) {
        kept->vertices = frame->vertices;
        kept->indices = frame->indices;
        kept->views = frame->views;
        kept->space_width = frame->space_width;
        kept->extend = frame->extend;
        kept->edge = frame->edge;
        zr_scene_frame_records(frame, kept->items);
        if (frame->vstage) {
            kept->card_vertices = card_vertices;
            kept->card_indices = card_indices;
        }
    }
    /* The pipeline of the last draw, for the next draw with the same description. */
    ZrGpuPipelineDesc last_desc = {};
    bool last_known = false;
    ZrGpuPipeline *last_pipeline = nullptr;
    auto hdr_peak_for_display = [&]() -> float {
        const float paper_white = std::max(frame_hdr_paper_white, 80.0f);
        const float max_nits = hdr_max_nits.load(std::memory_order_relaxed);
        const float peak_nits = (max_nits > paper_white * 1.25f) ? max_nits : 1000.0f;
        return std::clamp(peak_nits / paper_white, 1.5f, 8.0f);
    };
    auto run_cinema = [&]() {
        if (!cinema_pending)
            return;
        cinema_pending = false;
        /* Flush any pending clears for outputs read by cinema (e.g., if no depth-writing draw
         * occurred before post_before) so DoF never reads stale previous-frame data. */
        int cinema_need = 0;
        if (picture_options.dof != ZR_DOF_OFF && outputs[ZR_GPU_OUTPUT_BASE_COLOR])
            cinema_need |= 1 << ZR_GPU_OUTPUT_BASE_COLOR;
        const int stale_clear = outputs_clear & cinema_need;
        if (stale_clear != 0) {
            ZrGpuTexture *clear_outs[ZR_GPU_OUTPUT_KINDS] = {};
            for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
                if (stale_clear & (1 << k))
                    clear_outs[k] = outputs[k];
            ZrGpuClear oc = {};
            oc.clear_outputs = true;
            zr_gpu_pass_begin_outputs(gpu, target, clear_outs, depth, &oc);
            zr_gpu_pass_end(gpu);
            outputs_clear &= ~stale_clear;
        }
        if (!cinema_state)
            cinema_state = zr_cinema::create();
        zr_cinema::Inputs in;
        in.target = target;
        in.depth = depth;
        in.base = outputs[ZR_GPU_OUTPUT_BASE_COLOR];
        in.view = frame->picture_view;
        in.view_valid = frame->picture_view_valid;
        in.width = target_width;
        in.height = target_height;
        in.space_width = space_width;
        in.dof = picture_options.dof;
        in.lens_flare = picture_options.lens_flare != 0;
        in.dither = target_dither(picture_options, target);
        in.hdr = hdr_active;
        in.tone_mapping = hdr_active ? picture_options.tone_mapping : ZR_TONE_MAPPING_CLASSIC;
        in.hdr_display = hdr_active && zr_gpu_hdr_active(gpu);
        if (in.hdr_display)
            in.hdr_peak_ratio = hdr_peak_for_display();
        if (!kept) {
            if (!picture_state)
                picture_state = zr_picture::create();
            in.target_swap = &targets[target_index];
            in.swap_scratch = zr_picture::target_swap_scratch(gpu, picture_state, target_width, target_height);
        }
        in.picture_rate = picture_options.picture_rate;
        in.frame = frames.load() + 1;
        if (zr_cinema::apply(gpu, cinema_state, in)) {
            if (in.tone_mapping != ZR_TONE_MAPPING_CLASSIC)
                hdr_active = false;
            target = targets[target_index];
            if (target != in.target)
                zr_gpu_texture_set_space(target, space_width, ZR_GAME_HEIGHT);
            pass_color = target;
        }
    };
    auto run_tonemap = [&]() {
        if (!hdr_active)
            return;
        hdr_active = false;
        if (!picture_state)
            picture_state = zr_picture::create();
        zr_picture::TonemapInputs in;
        in.target = target;
        in.mode = picture_options.tone_mapping;
        in.dither = target_dither(picture_options, target);
        in.hdr_display = zr_gpu_hdr_active(gpu);
        if (in.hdr_display)
            in.hdr_peak_ratio = hdr_peak_for_display();
        if (!kept)
            in.target_swap = &targets[target_index];
        zr_picture::tonemap(gpu, picture_state, in);
        target = targets[target_index];
        if (target != in.target)
            zr_gpu_texture_set_space(target, space_width, ZR_GAME_HEIGHT);
        pass_color = target;
    };
    auto run_post = [&]() {
        zr_gpu_pass_end(gpu);
        run_cinema();
        run_tonemap();
    };
    /* The frame's extra outputs start cleared: a pixel no draw of the frame writes has no motion. */
    clear.clear_outputs = true;
    pass_begin(&clear, 0);
    for (size_t command = 0; command < frame->commands.size(); command++) {
        if (command == post_before) {
            run_post();
            pass_begin(nullptr, command);
        }
        if (zprepass_next < zprepass_epochs.size() && zprepass_epochs[zprepass_next].start == command) {
            /* Mid-pass Z-Prepass epoch (e.g. immediately after Ep2/Ep3's fullscreen clear quad
             * or a depth-only/skybox preamble). End the current color pass, run the depth-only
             * prepass loading existing depth, then reopen the color+MRT pass. */
            zr_gpu_pass_end(gpu);
            pass_depth_ro = false;
            ZrGpuClear zload = {};
            emit_zprepass_epoch(zprepass_epochs[zprepass_next++], zload);
            ZrGpuClear reload = {};
            if (pass_deferred_outputs != 0) {
                const int need = pass_deferred_outputs;
                pass_deferred_outputs = 0;
                ZrGpuTexture *pass_outs[ZR_GPU_OUTPUT_KINDS] = {};
                for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
                    if (need & (1 << k))
                        pass_outs[k] = outputs[k];
                reload.clear_outputs = true;
                outputs_clear &= ~need;
                pass_outputs = need;
                zr_gpu_pass_begin_outputs(gpu, pass_color, pass_outs, pass_depth, &reload);
            } else if (pass_outputs != 0) {
                ZrGpuTexture *pass_outs[ZR_GPU_OUTPUT_KINDS] = {};
                for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
                    if (pass_outputs & (1 << k))
                        pass_outs[k] = outputs[k];
                zr_gpu_pass_begin_outputs(gpu, pass_color, pass_outs, pass_depth, &reload);
            } else {
                zr_gpu_pass_begin(gpu, pass_color, pass_depth, &reload);
            }
        }
        const Cmd &cmd = frame->commands[command];
        switch (cmd.type) {
        case CmdType::Clear: {
            ZrGpuClear c = {};
            c.clear_color = cmd.clear_color;
            c.clear_depth = cmd.clear_depth;
            c.clear_mask = cmd.clear_color;
            uint8_t alpha = static_cast<uint8_t>(cmd.rgba >> 24);
            c.r = static_cast<float>(cmd.rgba & 0xFF) / 255.0f;
            c.g = static_cast<float>((cmd.rgba >> 8) & 0xFF) / 255.0f;
            c.b = static_cast<float>((cmd.rgba >> 16) & 0xFF) / 255.0f;
            c.a = static_cast<float>(std::min<int>(alpha, 128)) / 128.0f;
            c.mask = alpha >= 128 ? 1 : 0;
            c.z = 0;
            /* A cleared picture has no surfaces left. */
            c.clear_outputs = cmd.clear_color;
            if (!aux_failed)
                pass_begin(&c, command + 1);
            if (kept) {
                zr_views::Record &r = kept->records.emplace_back();
                r.op = zr_views::Op::Clear;
                r.page = cmd.page;
                r.clear_color = cmd.clear_color;
                r.clear_depth = cmd.clear_depth;
                r.rgba = cmd.rgba;
            }
            break;
        }
        case CmdType::Draw: {
            if (aux_failed)
                break;
            ZrGpuTexture *texture = resolve_draw_texture(cmd);
            if (cmd.texture.kind != ZR_TEXTURE_NONE && !texture)
                break; /* an image that never received pixels draws nothing */
            if (texture && texture == pass_color)
                break; /* a target is not its own texture */
            ZrGpuDrawParams params = cmd.params;
            params.texture_is_target = cmd.texture.kind == ZR_TEXTURE_CAPTURE || cmd.texture.kind == ZR_TEXTURE_AUX;
            if (cmd.texture2.kind == ZR_TEXTURE_IMAGE && cmd.texture2.image) {
                /* An image that never received pixels draws nothing: neither does the layer. */
                params.second.texture = cmd.texture2.image->texture;
                params.second.sampler = cmd.sampler2;
                if (!params.second.texture)
                    params.second.alpha_test = ZR_ATEST_NEVER;
            }
            if (params.lighting)
                params.lighting += lighting_base;
            /* On the game target, a draw that writes depth writes the extra outputs too, so that
             * they describe the surface the depth holds: the draw of a surface's main item all of
             * them from its vertices, another scene draw (a shadow made of geometry, a surface
             * drawn again, a second strip) its motion and leaves the surface's own as they are, a
             * 2D draw zero to all. The other draws leave them as they are. */
            ZrGpuPipelineDesc desc = cmd.desc;
            desc.color_format = zr_gpu_texture_format(pass_color) == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
            if (hdr_active && pass_color == target && cmd.layer < ZR_LAYER_INTERFACE)
                params.hdr = 1;
            const bool surface_blend =
                !desc.blend_enable ||
                (desc.blend_a == ZR_SEL_CS &&
                 ((desc.blend_b == ZR_SEL_CD && desc.blend_d == ZR_SEL_CD) ||
                  (desc.second && desc.blend_b == ZR_SEL_ZERO && desc.blend_c == ZR_SEL_ONE &&
                   desc.blend_d == ZR_SEL_ZERO)));
            if (pbr_active && pass_color == target && cmd.scene && cmd.layer < ZR_LAYER_INTERFACE &&
                (surface_blend || !cmd.surface_outputs))
                params.pbr = 1;
            if (!pass_depth) {
                desc.has_depth = 0;
                desc.depth_write = 0;
            }
            if (pass_color == target && pass_outputs != 0) {
                desc.outputs = static_cast<uint8_t>(pass_outputs);
                if (desc.has_depth && desc.depth_write) {
                    const bool vertex = cmd.card || cmd.surface;
                    desc.output_write = static_cast<uint8_t>(
                        cmd.scene && !cmd.surface_outputs ? pass_outputs & ~kSurfaceOutputs : pass_outputs);
                    desc.output_source = vertex ? ZR_GPU_OUTPUT_VERTEX : ZR_GPU_OUTPUT_ZERO;
                }
            }
            /* The dither of the scene's and the effects' draws into the game target. */
            if (picture_options.dither && (scene_dither() || desc.color_format == 0) && pass_color == target &&
                desc.has_depth && desc.depth_write &&
                (cmd.layer == ZR_LAYER_SCENE || cmd.layer == ZR_LAYER_EFFECTS))
                desc.dither = 1;
            /* Post-occlusion ambient occlusion for normal-blended translucent scene draws on the
             * game target (terrain blend skirts, floor decals) so they match the darkened opaque
             * floor seamlessly while leaving additive lights/glows untouched. */
            if (occluded_done && pass_color == target && !aux_failed && !page_color && cmd.scene &&
                cmd.layer == ZR_LAYER_SCENE && cmd.surface_outputs && !desc.depth_write && desc.blend_enable &&
                desc.blend_a == ZR_SEL_CS && desc.blend_b == ZR_SEL_CD && desc.blend_d == ZR_SEL_CD &&
                (desc.color_mask & ZR_COLOR_MASK_RGB))
                desc.occlude = 1;
            if (command < zprepass_draw.size() && zprepass_draw[command]) {
                desc.depth_test = ZR_DEPTH_EQUAL;
                desc.depth_write = 0;
            }
            /* Analytical fwidth edge smoothing for alpha-tested 3D scene cutouts at raised internal
             * resolution: removes hard cutout steps on hair, foliage, and grates without breaking
             * opaque sorting or 1x exact-arithmetic rendering. */
            if (!kept && pass_color == target && !aux_failed && !page_color &&
                (target_width > space_width || target_height > ZR_GAME_HEIGHT) && cmd.scene &&
                !params.integer_color && texture && params.tcc != 0 && cmd.alpha_fail_keep &&
                desc.mask_write == ZR_MASK_WRITE_KEEP &&
                (params.alpha_test == ZR_ATEST_GEQUAL || params.alpha_test == ZR_ATEST_GREATER) &&
                !params.alpha_test_invert && params.alpha_ref > 0 && desc.blend_enable &&
                desc.blend_a == ZR_SEL_CS && desc.blend_b == ZR_SEL_CD && desc.blend_c == ZR_SEL_AS &&
                desc.blend_d == ZR_SEL_CD && (desc.color_mask & ZR_COLOR_MASK_RGB) != 0)
                params.alpha_aa = desc.depth_write ? 2 : 1;
            /* Soft particles via read-only depth attachment: zero copies and zero extra VRAM.
             * Transitions cleanly into a depthReadOnly pass for depth-tested normal-blended 3D
             * effects (smoke, dust, clouds) and back to a normal writable-depth pass if a later
             * draw writes depth/mask or leaves ZR_LAYER_EFFECTS.
             * Additive/subtractive effects (thruster glows, light halos, magic circles, sparks)
             * are excluded: they sit flush against emitter surfaces and have no opaque seam, so
             * depth-fading would erase them. */
            const bool want_soft =
                soft_view_ok && pass_color == target && pass_depth == depth && !aux_failed && !page_color &&
                pass_deferred_outputs == 0 && (scene_point == SIZE_MAX || command > scene_point) &&
                cmd.layer == ZR_LAYER_EFFECTS && !cmd.scene &&
                (cmd.anchor == ZR_ANCHOR_PICTURE || cmd.world_effect) && desc.has_depth && !desc.depth_write &&
                desc.depth_test != ZR_DEPTH_ALWAYS && desc.mask_write == ZR_MASK_WRITE_KEEP && desc.blend_enable &&
                (desc.color_mask & ZR_COLOR_MASK_RGB) != 0 && !params.integer_color && !desc.lighting &&
                !desc.occlude && params.premultiply == ZR_PREMULTIPLY_NONE &&
                desc.blend_a == ZR_SEL_CS && desc.blend_b == ZR_SEL_CD && desc.blend_c == ZR_SEL_AS &&
                desc.blend_d == ZR_SEL_CD;
            if (want_soft && !pass_depth_ro)
                reopen_pass(true);
            else if (pass_depth_ro &&
                     (desc.depth_write || desc.mask_write != ZR_MASK_WRITE_KEEP || cmd.layer != ZR_LAYER_EFFECTS))
                reopen_pass(false);
            if (want_soft)
                desc.soft_particle = 1;
            if (!last_known || !same_bytes(last_desc, desc)) {
                last_pipeline = zr_gpu_pipeline_get(gpu, &desc);
                last_desc = desc;
                last_known = true;
            }
            if (cmd.card)
                zr_gpu_draw_indexed_from_surface(
                    gpu, last_pipeline, texture, cmd.sampler, card_vertices, card_surface, card_indices, cmd.first,
                    cmd.count, cmd.card_second ? static_cast<int32_t>(card_main_vertices + cmd.card_delta) : 0,
                    static_cast<uint32_t>(card_main_vertices), &params);
            else if (cmd.indexed)
                zr_gpu_draw_indexed(gpu, last_pipeline, texture, cmd.sampler, index_base + cmd.first, cmd.count,
                                    &params);
            else
                zr_gpu_draw(gpu, last_pipeline, texture, cmd.sampler, base + cmd.first, cmd.count, &params);
            if (kept) {
                zr_views::Record &r = kept->records.emplace_back();
                r.desc = cmd.desc;
                r.params = params;
                /* The views draw again without the frame's surfaces: a draw lit per pixel takes the
                 * vertex stage's own light there. */
                r.desc.lighting = 0;
                r.params.lighting = 0;
                r.params.hdr = 0;
                r.params.pbr = 0;
                r.params.alpha_aa = 0;
                r.texture = texture;
                r.texture_kind = cmd.texture.kind;
                r.capture_slot = cmd.texture.kind == ZR_TEXTURE_CAPTURE ? static_cast<int8_t>(cmd.texture.slot) : -1;
                r.sampler = cmd.sampler;
                r.first = cmd.first;
                r.count = cmd.count;
                r.indexed = cmd.indexed && !cmd.card;
                r.card = cmd.card;
                r.base_vertex =
                    cmd.card && cmd.card_second ? static_cast<int32_t>(card_main_vertices + cmd.card_delta) : 0;
                r.kind = cmd.scene ? ZR_DRAW_KIND_SCENE
                         : (cmd.texture.kind == ZR_TEXTURE_CAPTURE || cmd.texture.kind == ZR_TEXTURE_AUX)
                             ? ZR_DRAW_KIND_EFFECT
                             : ZR_DRAW_KIND_2D;
                r.family = cmd.family;
                r.item = cmd.item;
                r.tag = cmd.tag;
                r.layer = cmd.layer;
                r.page = cmd.page;
                r.anchor = cmd.anchor;
            }
            if (command == occlusion_after || command == antialias_after || command == contact_after ||
                command == reflect_after || command == bounce_after) {
                /* The occlusion and the anti-aliasing over the surfaces drawn so far, before the draws
                 * that do not write depth after them: glow, effects, the interface. */
                /* What the occlusion and the contact shadows darken waits for the last pass of SMAA and is
                 * drawn into its picture, which the device then does in one pass: the picture goes to the
                 * card's memory and back once instead of three times. */
                static const bool joins = zr_phone_way("ZOHAR_JOIN_PASSES");
                ZrWaitingPass occlusion_later, contact_later;
                const bool later = joins && !kept && command == antialias_after && command != reflect_after &&
                                   picture_options.antialiasing == ZR_ANTIALIASING_SMAA;
                if (command == bounce_after) {
                    zr_bounce::Inputs in;
                    in.target = target;
                    in.depth = depth;
                    in.base = outputs[ZR_GPU_OUTPUT_BASE_COLOR];
                    in.normal = outputs[ZR_GPU_OUTPUT_NORMAL];
                    in.view = frame->picture_view;
                    in.width = target_width;
                    in.height = target_height;
                    in.space_width = space_width;
                    in.strength = picture_options.bounce_strength;
                    in.radius = picture_options.bounce_radius * zr_picture::kCharacterHeight;
                    in.scenery = picture_options.bounce_scenery ? picture_options.bounce_strength : 0.0f;
                    in.dither = target_dither(picture_options, target);
                    in.hdr = hdr_active;
                    in.picture_rate = picture_options.picture_rate;
                    if (!kept) {
                        if (!picture_state)
                            picture_state = zr_picture::create();
                        in.target_swap = &targets[target_index];
                        in.swap_scratch = zr_picture::target_swap_scratch(gpu, picture_state, target_width,
                                                                          target_height);
                    }
                    zr_bounce::run(gpu, bounce_state, in);
                    target = targets[target_index];
                    if (target != in.target)
                        zr_gpu_texture_set_space(target, space_width, ZR_GAME_HEIGHT);
                    pass_color = target;
                }
                if (command == occlusion_after) {
                    zr_picture::OcclusionInputs in;
                    in.target = target;
                    in.depth = depth;
                    in.base = outputs[ZR_GPU_OUTPUT_BASE_COLOR];
                    in.view = frame->picture_view;
                    in.width = target_width;
                    in.height = target_height;
                    in.space_width = space_width;
                    in.strength_map = picture_options.occlusion_map;
                    in.strength_object = picture_options.occlusion_object;
                    in.radius = picture_options.occlusion_radius * 0.30f * zr_picture::kCharacterHeight;
                    in.dither = target_dither(picture_options, target);
                    in.picture_rate = picture_options.picture_rate;
                    in.later = later ? &occlusion_later : nullptr;
                    occluded = zr_picture::occlusion(gpu, picture_state, in);
                    if (occluded) {
                        ZrGpuTexture *occ_factor = nullptr, *occ_distance = nullptr;
                        float occ_k = 0.0f, occ_c = 0.0f, occ_d = 0.0f;
                        if (zr_picture::occlusion_result(picture_state, &occ_factor, &occ_distance, &occ_k, &occ_c,
                                                         &occ_d)) {
                            zr_gpu_set_occlusion(gpu, occ_factor, occ_distance, occ_k, occ_c, occ_d);
                            occluded_done = true;
                        }
                    }
                }
                if (command == contact_after) {
                    zr_contact::Inputs in;
                    in.target = target;
                    in.depth = depth;
                    in.ids = outputs[ZR_GPU_OUTPUT_ID];
                    in.contact_ids = outputs[ZR_GPU_OUTPUT_CONTACT];
                    in.view = frame->picture_view;
                    in.width = target_width;
                    in.height = target_height;
                    in.base_height = base_height;
                    in.space_width = space_width;
                    in.shadow = frame->shadow;
                    in.dither = target_dither(picture_options, target);
                    if (occluded)
                        zr_picture::occlusion_result(picture_state, &in.occlusion, &in.occlusion_distance);
                    in.later = later ? &contact_later : nullptr;
                    zr_contact::run(gpu, contact_state, in);
                }
                if (command == reflect_after) {
                    zr_reflect::Inputs in;
                    in.target = target;
                    in.depth = depth;
                    in.reflect = outputs[ZR_GPU_OUTPUT_REFLECT];
                    in.normal = outputs[ZR_GPU_OUTPUT_NORMAL];
                    in.view = frame->picture_view;
                    in.width = target_width;
                    in.height = target_height;
                    in.base_height = base_height;
                    in.space_width = space_width;
                    in.shadow = !frame->lighting.empty() && shadow_map ? frame->shadow : nullptr;
                    in.strength = picture_options.reflection_strength;
                    in.dither = target_dither(picture_options, target);
                    in.hdr = hdr_active;
                    if (occluded) {
                        float occ_d = 1.0f;
                        if (zr_picture::occlusion_result(picture_state, &in.occlusion, &in.occlusion_distance, nullptr,
                                                         nullptr, &occ_d))
                            in.occlusion_d = std::max(static_cast<int>(std::lround(occ_d)), 1);
                    }
                    if (!kept) {
                        if (!picture_state)
                            picture_state = zr_picture::create();
                        in.target_swap = &targets[target_index];
                        in.swap_scratch = zr_picture::target_swap_scratch(gpu, picture_state, target_width,
                                                                          target_height);
                    }
                    zr_reflect::reflect(gpu, reflect_state, in);
                    target = targets[target_index];
                    if (target != in.target)
                        zr_gpu_texture_set_space(target, space_width, ZR_GAME_HEIGHT);
                    pass_color = target;
                }
                if (command == antialias_after) {
                    zr_picture::AntialiasInputs in;
                    in.target = target;
                    in.depth = depth;
                    in.motion = outputs[ZR_GPU_OUTPUT_MOTION];
                    in.kind = picture_options.antialiasing;
                    in.level = picture_options.antialiasing_level;
                    in.view = frame->picture_view;
                    in.view_valid = frame->picture_view_valid;
                    in.space_width = space_width;
                    in.frame = frames.load() + 1;
                    in.hdr = hdr_active;
                    if (picture_options.antialiasing == ZR_ANTIALIASING_SMAA && !kept) {
                        in.target_swap = &targets[target_index];
                        /* Reuse dead full-res RG8/RGBA8 extra outputs as SMAA's transient scratch. */
                        if (outputs[ZR_GPU_OUTPUT_REFLECT] && !(external_set & (1 << ZR_GPU_OUTPUT_REFLECT)))
                            in.edges_scratch = outputs[ZR_GPU_OUTPUT_REFLECT];
                        if (last_glow == 0 && !(cinema_on && picture_options.dof != ZR_DOF_OFF) &&
                            !occlusion_later.program && outputs[ZR_GPU_OUTPUT_BASE_COLOR] &&
                            !(external_set & (1 << ZR_GPU_OUTPUT_BASE_COLOR)))
                            in.weights_scratch = outputs[ZR_GPU_OUTPUT_BASE_COLOR];
                    }
                    zr_picture::antialias(gpu, picture_state, in);
                    target = targets[target_index];
                    if (target != in.target)
                        zr_gpu_texture_set_space(target, space_width, ZR_GAME_HEIGHT);
                    pass_color = target;
                    for (const ZrWaitingPass *w : {&occlusion_later, &contact_later}) {
                        if (w->program)
                            zr_gpu_image_pass(gpu, w->program, target, w->inputs, w->params, sizeof(w->params));
                    }
                }
                pass_begin(nullptr, command + 1);
            }
            break;
        }
        case CmdType::Glow: {
            /* The glow of the page of the slot: its bloom and its light on the surfaces. */
            ZrGpuTexture *page = capture_any(cmd.slot);
            if (page && pass_color == target && picture_state) {
                zr_picture::GlowInputs in;
                in.target = target;
                in.page = page;
                in.base = outputs[ZR_GPU_OUTPUT_BASE_COLOR];
                in.light = picture_options.glow_light;
                in.bloom = picture_options.glow_bloom;
                in.dither = target_dither(picture_options, target);
                in.hdr = hdr_active;
                std::memcpy(in.rect, cmd.glow_rect, sizeof(in.rect));
                if (!kept)
                    in.target_swap = &targets[target_index];
                zr_picture::glow(gpu, picture_state, in);
                target = targets[target_index];
                if (target != in.target)
                    zr_gpu_texture_set_space(target, space_width, ZR_GAME_HEIGHT);
                pass_color = target;
                pass_begin(nullptr, command + 1);
                if (kept) {
                    zr_views::Record &r = kept->records.emplace_back();
                    r.op = zr_views::Op::Glow;
                    r.texture = page;
                    r.capture_slot = static_cast<int8_t>(cmd.slot);
                    r.glow_base = in.base;
                    r.glow_light = in.light;
                    r.glow_bloom = in.bloom;
                    r.glow_dither = in.dither;
                    std::memcpy(r.glow_rect, in.rect, sizeof(r.glow_rect));
                }
            }
            break;
        }
        case CmdType::Copies: {
            /* The copies of zr_fx_add_copies into the page open, in one pass. */
            ZrGpuTexture *source = capture_any(cmd.slot);
            if (!picture_state)
                picture_state = zr_picture::create();
            if (page_color && source && cmd.copies < frame->copies.size()) {
                zr_picture::CopiesInputs in;
                in.target = page_color;
                in.source = source;
                std::memcpy(in.params, frame->copies[cmd.copies].data(), sizeof(in.params));
                zr_picture::copies(gpu, picture_state, in);
                pass_begin(nullptr, command + 1);
            }
            break;
        }
        case CmdType::Downsample: {
            if (kept) {
                zr_views::Record &r = kept->records.emplace_back();
                r.op = zr_views::Op::Capture;
                r.page = true;
                r.capture_slot = static_cast<int8_t>(cmd.slot);
            }
            ZrGpuTexture *from = capture_any(cmd.from_slot);
            ZrGpuTexture *to = capture(cmd.slot, true);
            if (!picture_state)
                picture_state = zr_picture::create();
            if (from && to && from != to) {
                zr_picture::downsample(gpu, picture_state, from, to);
                pass_begin(nullptr, command + 1);
            }
            break;
        }
        case CmdType::Capture:
            /* The picture drawn into now: the game target, or a page of an effect. A dead capture
             * copies nothing and does not split the open render pass. A trailing full-target
             * capture at the end of the frame (such as X2/X3 SHOWN) is deferred to the next frame
             * and only copied if the next frame reads it or does not overwrite it. */
            if (!dead_captures[command]) {
                if (!kept && !cmd.page && !cmd.frame_only && !cmd.partial && !page_color && !aux_failed &&
                    command + 1 == frame->commands.size()) {
                    deferred_capture_slot = cmd.slot;
                    deferred_capture_target = target;
                    break;
                }
                if (ZrGpuTexture *slot = capture(cmd.slot, page_color != nullptr && page_is_native))
                    if (slot != page_color) {
                        ZrGpuTexture *from = page_color ? page_color : target;
                        if (cmd.partial) {
                            const float to_x = static_cast<float>(target_width) / static_cast<float>(space_width);
                            const float to_y = static_cast<float>(target_height) / static_cast<float>(ZR_GAME_HEIGHT);
                            /* The pixels that the area's edges touch, and one more for the rounding of the draws. */
                            const int x0 = static_cast<int>(std::floor(cmd.area[0] * to_x)) - 1;
                            const int y0 = static_cast<int>(std::floor(cmd.area[1] * to_y)) - 1;
                            const int x1 = static_cast<int>(std::ceil(cmd.area[2] * to_x)) + 1;
                            const int y1 = static_cast<int>(std::ceil(cmd.area[3] * to_y)) + 1;
                            const int rect[4] = {x0, y0, x1 - x0, y1 - y0};
                            if (!picture_state && zr_gpu_texture_format(from) != zr_gpu_texture_format(slot))
                                picture_state = zr_picture::create();
                            zr_picture::copy_format(gpu, picture_state, from, slot, rect);
                        } else {
                            if (!picture_state && zr_gpu_texture_format(from) != zr_gpu_texture_format(slot))
                                picture_state = zr_picture::create();
                            zr_picture::copy_format(gpu, picture_state, from, slot);
                        }
                    }
                pass_begin(nullptr, command + 1);
            }
            if (kept) {
                zr_views::Record &r = kept->records.emplace_back();
                r.op = zr_views::Op::Capture;
                r.page = cmd.page;
                r.capture_slot = static_cast<int8_t>(cmd.slot);
            }
            break;
        case CmdType::AuxBegin: {
            int index = aux_get(cmd.aux_target_width, cmd.aux_target_height, cmd.aux_width, cmd.aux_height);
            aux_failed = index < 0;
            if (aux_failed)
                break;
            aux_current = index;
            pass_color = aux[static_cast<size_t>(index)].color;
            pass_depth = aux[static_cast<size_t>(index)].depth;
            if (kept)
                kept->records.emplace_back().op = zr_views::Op::AuxBegin;
            /* The target starts empty: color and alpha 0, farthest depth, mask clear. */
            ZrGpuClear c = {};
            c.clear_color = c.clear_depth = c.clear_mask = true;
            pass_begin(&c, command + 1);
            break;
        }
        case CmdType::AuxEnd:
            aux_failed = false;
            pass_color = page_color ? page_color : target;
            pass_depth = depth;
            pass_begin(nullptr, command + 1);
            if (kept)
                kept->records.emplace_back().op = zr_views::Op::AuxEnd;
            break;
        case CmdType::PageBegin:
            /* The page's picture takes the draws, with the game target's depth and mask (or no
             * depth/mask for a 1x-resolution native page). For the views, the slot holds a page:
             * its readers take the frame's own picture of it. */
            if (kept) {
                zr_views::Record &r = kept->records.emplace_back();
                r.op = zr_views::Op::Capture;
                r.page = true;
                r.capture_slot = static_cast<int8_t>(cmd.slot);
            }
            page_color = capture(cmd.slot, cmd.page_native);
            page_is_native = page_color != nullptr && cmd.page_native;
            pass_color = page_color ? page_color : target;
            pass_depth = page_is_native ? nullptr : depth;
            pass_begin(nullptr, command + 1);
            break;
        case CmdType::PageEnd:
            page_color = nullptr;
            page_is_native = false;
            pass_color = target;
            pass_depth = depth;
            pass_begin(nullptr, command + 1);
            break;
        }
    }
    const int clear_end = outputs_clear & needed_outputs(frame->commands.size());
    if (clear_end != 0) {
        /* A clear of the outputs no pass took, when the frame's passes did not open as planned. */
        pass_color = target;
        pass_depth = depth;
        ZrGpuTexture *pass_outs[ZR_GPU_OUTPUT_KINDS] = {};
        for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
            if (clear_end & (1 << k))
                pass_outs[k] = outputs[k];
        ZrGpuClear c = {};
        c.clear_outputs = true;
        zr_gpu_pass_begin_outputs(gpu, target, pass_outs, depth, &c);
    }
    zr_gpu_pass_end(gpu);
    if (post_before == frame->commands.size())
        run_post();
    current_target = target_index;
    if (!held) {
        shown_target = target_index;
        shown_blend_lines = frame->blend_lines;
        shown_blend_weight = frame->blend_weight;
        shown_has_movie = frame->has_movie_draw;
    }
    if (kept)
        zr_views::end_keep(views, frames.load() + 1);
    else if (views_level == zr_views::kViews)
        zr_views::keep_views(views, frame->views, frames.load() + 1);
    else if (!held)
        zr_views::drop(views);
    zr_views::frame_executed(views);

    if (has_window) {
        const uint64_t min_interval = present_min_interval.load(std::memory_order_relaxed);
        const uint64_t draw_end_ns = min_interval != 0 ? zp_time_ns() : 0;
        present_picture(true);
        if (min_interval != 0) {
            /* Measure CPU draw time before present_picture() so pure FIFO VSync wait inside
             * wgpuSurfaceGetCurrentTexture() never inflates ff_last_draw_ns and skips VSyncs on
             * light frames (e.g. 4x FMV). If present_picture() itself takes longer than a single
             * refresh period (min_interval * 4 / 3), feed the excess GPU encode/submit/render
             * time back into ff_last_draw_ns (capped at 60 ms) so GPU-heavy scenes skip enough
             * draws to maintain actual fast-forward speed. */
            const uint64_t present_end_ns = zp_time_ns();
            const uint64_t cpu_draw_ns = draw_end_ns >= exec_start_ns ? draw_end_ns - exec_start_ns : 0;
            const uint64_t present_ns = present_end_ns >= draw_end_ns ? present_end_ns - draw_end_ns : 0;
            const uint64_t display_period_ns = min_interval * 4 / 3;
            const uint64_t gpu_excess_ns =
                present_ns > display_period_ns ? present_ns - display_period_ns : 0;
            ff_last_draw_ns = std::min<uint64_t>(cpu_draw_ns + gpu_excess_ns, 60000000ull);
        } else {
            ff_last_draw_ns = 0;
        }
    } else {
        zr_gpu_flush(gpu);
    }
    zr_gpu_set_occlusion(gpu, nullptr, nullptr, 0.0f, 0.0f, 0.0f);
    zr_gpu_set_soft_depth(gpu, nullptr, 0.0f, 0.0f, 0.0f);
    /* The comparison reads the card's results back once the frame's work was submitted. */
    zr_vstage::execute_after(vstage, frame->vstage);
    finish_frame(frame, to_destroy);
}

bool ZrContext::apply_shadow_uploads(ZrFrame *frame) {
    zr_shadow::Frame *s = frame->shadow;
    if (!s || (s->vertex_offsets.empty() && s->index_offsets.empty() && s->generation == shadow_generation))
        return false;
    bool wrote = false;
    if (s->generation != shadow_generation || !shadow_vertices || !shadow_indices) {
        zr_gpu_buffer_destroy(gpu, shadow_vertices);
        zr_gpu_buffer_destroy(gpu, shadow_indices);
        shadow_vertices = zr_gpu_buffer_create_for(
            gpu, std::max<uint64_t>(s->vertex_capacity, 1) * sizeof(ZrGpuShadowVertex), ZR_GPU_BUFFER_VERTEX);
        shadow_indices = zr_gpu_buffer_create_for(gpu, std::max<uint64_t>(s->index_capacity, 1) * sizeof(uint32_t),
                                                  ZR_GPU_BUFFER_INDEX);
        shadow_generation = s->generation;
        wrote = true;
    }
    if (!shadow_vertices || !shadow_indices)
        return wrote;
    size_t at = 0;
    for (size_t k = 0; k < s->vertex_offsets.size(); k++) {
        zr_gpu_buffer_write(gpu, shadow_vertices, s->vertex_offsets[k] * sizeof(ZrGpuShadowVertex),
                            s->vertices.data() + at, s->vertex_counts[k] * sizeof(ZrGpuShadowVertex));
        at += s->vertex_counts[k];
        wrote = true;
    }
    at = 0;
    for (size_t k = 0; k < s->index_offsets.size(); k++) {
        zr_gpu_buffer_write(gpu, shadow_indices, s->index_offsets[k] * sizeof(uint32_t), s->indices.data() + at,
                            s->index_counts[k] * sizeof(uint32_t));
        at += s->index_counts[k];
        wrote = true;
    }
    return wrote;
}

void ZrContext::shadow_passes(ZrFrame *frame) {
    zr_shadow::Frame *s = frame->shadow;
    if (!s || s->cascades <= 0) {
        zr_gpu_shadow_receive(gpu, nullptr, nullptr);
        return;
    }
    apply_shadow_uploads(frame);
    const bool need_wide = s->max_owner > 255;
    if (s->windowed && shadow_map_size != s->size) {
        std::swap(shadow_map, shadow_map_other);
        std::swap(shadow_map_size, shadow_map_other_size);
        std::swap(shadow_map_wide, shadow_map_other_wide);
    }
    if (shadow_map_size != s->size || (need_wide && !shadow_map_wide)) {
        zr_gpu_shadow_map_destroy(gpu, shadow_map);
        shadow_map = zr_gpu_shadow_map_create_for(gpu, s->size, zr_shadow::kCascades, need_wide);
        shadow_map_size = s->size;
        shadow_map_wide = need_wide;
        if (!shadow_map)
            zlog_write(log_channel(), ZLOG_WARN, "a shadow map of %d texels could not be made", s->size);
    }
    if (!shadow_vertices || !shadow_indices || !shadow_map) {
        zr_gpu_shadow_receive(gpu, nullptr, nullptr);
        return;
    }
    for (const zr_shadow::Draw &draw : s->draws) {
        if (draw.alpha_image && draw.alpha_image->texture && zr_gpu_texture_alpha_norm(draw.alpha_image->texture))
            s->records[draw.record].alpha_test |= 256u;
    }
    uint32_t has_receiver_mask = 0;
    for (const zr_shadow::Draw &draw : s->receiver_draws) {
        if (draw.alpha_image && !draw.alpha_image->texture)
            continue;
        if (draw.layer < static_cast<uint32_t>(s->cascades))
            has_receiver_mask |= (1u << draw.layer);
        if (draw.alpha_image && draw.alpha_image->texture && zr_gpu_texture_alpha_norm(draw.alpha_image->texture))
            s->records[draw.record].alpha_test |= 256u;
    }
    s->receive.direction[3] = static_cast<float>(has_receiver_mask);
    zr_gpu_shadow_casters(gpu, s->receive.matrix[0], static_cast<uint32_t>(s->cascades), s->items.data(),
                          static_cast<uint32_t>(s->items.size()), s->bones.data(),
                          static_cast<uint32_t>(s->bones.size() / 16), s->records.data(),
                          static_cast<uint32_t>(s->records.size()));
    uint32_t cast = 0;
    for (const zr_shadow::Draw &draw : s->draws)
        cast |= 1u << draw.layer;
    /* The solid casters first, then those cut by the same image together: they go to the card with one call. */
    static const bool in_order = zr_phone_way("ZOHAR_SHADOW_ORDER");
    if (in_order)
        std::stable_sort(s->draws.begin(), s->draws.end(), [](const zr_shadow::Draw &a, const zr_shadow::Draw &b) {
            if (a.layer != b.layer)
                return a.layer < b.layer;
            if (a.alpha_image != b.alpha_image)
                return std::less<ZrImage *>()(a.alpha_image, b.alpha_image);
            return a.sampler < b.sampler;
        });
    for (int layer = 0; layer < s->cascades; layer++) {
        if (s->windowed && (cast & (1u << layer)) == 0)
            continue;
        zr_gpu_shadow_pass_begin(gpu, shadow_map, layer);
        for (const zr_shadow::Draw &draw : s->draws) {
            if (static_cast<int>(draw.layer) != layer)
                continue;
            ZrGpuTexture *texture = draw.alpha_image ? draw.alpha_image->texture : nullptr;
            if (draw.alpha_image && !texture)
                continue; /* an image that never received pixels cuts everything */
            zr_gpu_shadow_draw(gpu, shadow_vertices, shadow_indices, draw.first_index, draw.count, draw.base_vertex,
                               draw.record, texture, draw.sampler);
        }
        zr_gpu_pass_end(gpu);
    }
    if (cast != 0 || !s->windowed)
        zr_gpu_shadow_tiles(gpu, shadow_map, s->cascades);
    for (int layer = 0; layer < s->cascades; layer++) {
        if ((has_receiver_mask & (1u << layer)) == 0)
            continue;
        zr_gpu_shadow_receiver_pass_begin(gpu, shadow_map, layer);
        /* The floor's blocks cover much more than the casters behind which anything is looked up. */
        static const bool cuts = zr_phone_way("ZOHAR_SHADOW_SCISSOR");
        if (cuts && s->windowed && (cast & (1u << layer)))
            zr_gpu_shadow_receiver_scissor(gpu, s->rect[layer]);
        for (const zr_shadow::Draw &draw : s->receiver_draws) {
            if (static_cast<int>(draw.layer) != layer)
                continue;
            ZrGpuTexture *texture = draw.alpha_image ? draw.alpha_image->texture : nullptr;
            if (draw.alpha_image && !texture)
                continue;
            zr_gpu_shadow_receiver_draw(gpu, shadow_vertices, shadow_indices, draw.first_index, draw.count,
                                        draw.base_vertex, draw.record, texture, draw.sampler);
        }
        zr_gpu_pass_end(gpu);
    }
    zr_gpu_shadow_receive(gpu, shadow_map, &s->receive);
}

void ZrContext::run() {
    for (;;) {
        ZrFrame *frame;
        {
            std::unique_lock<std::mutex> lock(queue_mutex);
            queue_changed.wait(lock, [&] { return stopping || !queue.empty(); });
            if (queue.empty())
                return;
            frame = queue.front();
            queue.pop_front();
            busy = true;
        }
        queue_changed.notify_all();
        std::fenv_t own;
        std::fegetenv(&own);
        std::fesetenv(&frame->float_env);
        zp_perf_hint_begin(ZP_PERF_RENDER);
        execute(frame);
        zp_perf_hint_end(ZP_PERF_RENDER);
        std::fesetenv(&own);
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            busy = false;
        }
        queue_changed.notify_all();
    }
}

void zr_state_default(ZrState *state) {
    std::memset(state, 0, sizeof(*state));
    state->blend = ZR_BLEND_NONE;
    state->fixed_alpha = 128;
    state->depth_test = ZR_DEPTH_ALWAYS;
    state->alpha_test = ZR_ATEST_ALWAYS;
    state->color_mask = ZR_WRITE_ALL;
    state->texture_function = ZR_TFX_MODULATE;
    state->texture_alpha = 1;
    state->clamp_u = state->clamp_v = 1;
}

ZrContext *zr_context_create(const ZrContextDesc *desc) {
    ZrGpuDevice *gpu = (desc->menus_only ? zr_gpu_create_for_menus : zr_gpu_create)(desc->window, desc->window_width,
                                                                                  desc->window_height, desc->backend);
    if (!gpu)
        return nullptr;
    ZrContext *c = new ZrContext();
    c->gpu = gpu;
    c->has_window = desc->window != nullptr && desc->window->kind != ZP_NATIVE_NONE;
    c->window_width = desc->window_width;
    c->window_height = desc->window_height;
    c->vstage = zr_vstage::context_create(gpu);
    c->views = zr_views::create(gpu);
    ZrGpuInfo info = {};
    zr_gpu_get_info(gpu, &info);
    c->max_side = static_cast<int>(std::min<uint32_t>(info.max_texture_size ? info.max_texture_size : 8192, 8192));
    /* The programs of the reflections are built ahead of the first reflective surface (at start-up
     * by zr_context_warm_draw_programs and in execute when enabled later). ZOHAR_GPU_WARM controls
     * both the draw and reflection warm-ups by default; ZOHAR_REFLECT_WARM=1 builds the reflection
     * programs ahead on every backend and =0 on none, overriding ZOHAR_GPU_WARM when set. */
    c->reflect_ahead = zr_gpu_warm_up_pays(gpu);
    if (const char *warm = std::getenv("ZOHAR_REFLECT_WARM")) {
        if (std::strcmp(warm, "0") == 0 || std::strcmp(warm, "1") == 0)
            c->reflect_ahead = warm[0] == '1';
    }
    c->device_max_side =
        static_cast<int>(info.max_texture_size ? std::min<uint32_t>(info.max_texture_size, 65536) : 8192);
    c->set_target_size(ZR_GAME_WIDTH, ZR_GAME_HEIGHT, ZR_GAME_WIDTH);
    /* Whether a second strip can be the second layer of its run's draw on this device, decided once,
     * before the render thread uses the device. */
    c->second_layers = !desc->menus_only && zr_gpu_second_layers_supported(gpu);
    c->has_bc = zr_gpu_has_bc7(gpu);
    c->threaded = desc->threaded;
    if (c->threaded)
        c->thread = std::thread([c] {
            zp_thread_set_name("render");
            zp_perf_hint_thread(ZP_PERF_RENDER);
            c->run();
        });
    /* The stage a context starts with, for tests and tools that do not choose one:
     * ZOHAR_VERTEX_STAGE=precise, fast, very_fast or compare. A program's own choice replaces it. */
    if (const char *stage = std::getenv("ZOHAR_VERTEX_STAGE")) {
        static const char *const kNames[ZR_VERTEX_STAGE_COUNT] = {"precise", "fast", "very_fast", "compare"};
        for (int i = 0; i < ZR_VERTEX_STAGE_COUNT; i++)
            if (std::strcmp(stage, kNames[i]) == 0)
                zr_scene_set_vertex_stage(c, i, 0);
    }
    return c;
}

void zr_context_destroy(ZrContext *c) {
    if (!c)
        return;
    if (c->threaded) {
        zr_context_finish(c);
        {
            std::lock_guard<std::mutex> lock(c->queue_mutex);
            c->stopping = true;
        }
        c->queue_changed.notify_all();
        c->thread.join();
    }
    for (ImageOp &op : c->pending_ops) {
        if (op.kind == ImageOp::Destroy) {
            if (op.image->texture)
                zr_gpu_texture_destroy(c->gpu, op.image->texture);
            if (op.image->normal_tex)
                zr_gpu_texture_destroy(c->gpu, op.image->normal_tex);
            if (op.image->pbr_rmh_tex)
                zr_gpu_texture_destroy(c->gpu, op.image->pbr_rmh_tex);
            delete op.image;
        }
    }
    zr_picture::destroy(c->gpu, c->picture_state);
    c->picture_state = nullptr;
    zr_replace::destroy(c->replace);
    c->replace = nullptr;
    zr_reflect::destroy(c->gpu, c->reflect_state);
    c->reflect_state = nullptr;
    zr_contact::destroy(c->gpu, c->contact_state);
    c->contact_state = nullptr;
    zr_bounce::destroy(c->gpu, c->bounce_state);
    c->bounce_state = nullptr;
    zr_cinema::destroy(c->gpu, c->cinema_state);
    c->cinema_state = nullptr;
    for (ZrGpuTexture *t : c->targets)
        zr_gpu_texture_destroy(c->gpu, t);
    for (ZrGpuTexture *t : c->captures)
        zr_gpu_texture_destroy(c->gpu, t);
    for (const AuxTarget &t : c->aux) {
        zr_gpu_texture_destroy(c->gpu, t.color);
        zr_gpu_texture_destroy(c->gpu, t.depth);
    }
    zr_gpu_texture_destroy(c->gpu, c->depth);
    for (ZrGpuTexture *t : c->outputs)
        zr_gpu_texture_destroy(c->gpu, t);
    for (zr_vstage::Frame *spare : c->vstage_spare)
        delete spare;
    delete c->shadow_spare;
    zr_gpu_shadow_map_destroy(c->gpu, c->shadow_map);
    zr_gpu_shadow_map_destroy(c->gpu, c->shadow_map_other);
    zr_gpu_buffer_destroy(c->gpu, c->shadow_vertices);
    zr_gpu_buffer_destroy(c->gpu, c->shadow_indices);
    zr_vstage::context_destroy(c->vstage);
    zr_views::destroy(c->views);
    zr_gpu_destroy(c->gpu);
    delete c;
}

ZrGpuDevice *zr_context_gpu(ZrContext *c) {
    return c->gpu;
}

namespace {

/* Presents the picture on screen again with the current overlay, on the calling thread. No frame
 * may be in flight (zr_context_finish first), so that this thread may use the device. */
void present_shown_again(ZrContext *c) {
    if (c->has_window && c->shown_once) {
        c->present_picture(false);
    }
}

} // namespace

void ZrContext::present_picture(bool pace) {
    /* Frames that come sooner after the last present than zr_context_set_present_min_interval
     * allows are drawn into the game target, which a later present shows, but not shown. */
    if (!window_shown.load()) {
        zr_gpu_flush(gpu);
        return;
    }
    const bool focused = window_focused.load();
    const uint64_t min_interval = present_min_interval.load();
    if (focused || min_interval != 0) {
        unfocused_present_interval = 0;
        unfocused_fast_presents = 0;
    }
    if (pace) {
        const uint64_t active_interval = min_interval != 0 ? min_interval : unfocused_present_interval;
        if (active_interval != 0) {
            const uint64_t now = zp_time_ns();
            std::lock_guard<std::mutex> lock(present_mutex);
            if (last_present_ns != 0 && now >= last_present_ns && now - last_present_ns < active_interval) {
                zr_gpu_flush(gpu);
                return;
            }
        }
    }
    ZrPresentOptions options;
    ZrGpuUiList overlay = {};
    ZrGpuStyledList styled = {};
    bool use_overlay, use_styled;
    {
        std::lock_guard<std::mutex> lock(options_mutex);
        options = present;
        /* The present mode follows the options at any present, paced or not: a change made in
         * the settings page while the game holds shows at once. */
        if (present_dirty) {
            zr_gpu_set_vsync_mode(gpu, options.vsync);
            zr_gpu_set_hdr(gpu, hdr_mode, hdr_display, hdr_paper_white);
            present_dirty = false;
        }
        use_overlay = overlay_set;
        use_styled = styled_set;
        styled = styled_list();
        overlay.vertices = overlay_vertices.data();
        overlay.vertex_count = static_cast<uint32_t>(overlay_vertices.size());
        overlay.indices = overlay_indices.data();
        overlay.index_count = static_cast<uint32_t>(overlay_indices.size());
        overlay.commands = overlay_commands.data();
        overlay.command_count = static_cast<uint32_t>(overlay_commands.size());
    }
    ZrGpuPresentDesc desc;
    present_desc(this, options, &desc);
    desc.ui = use_overlay ? &overlay : nullptr;
    desc.styled = use_styled ? &styled : nullptr;
    if (pace) {
        /* The frame limiter: at most one present per period of its schedule. Skipped while
         * fast-forward is active (present_min_interval != 0) or while unfocused presentation is
         * being OS/driver-throttled so the limiter does not compound the stall or throttle the
         * game thread behind audio; clearing limiter_num/den re-initializes the pacer cleanly on
         * resume. */
        if (options.limit_period_den != 0 && min_interval == 0 && unfocused_present_interval == 0) {
            if (options.limit_period_num != limiter_num || options.limit_period_den != limiter_den) {
                if (limiter_den == 0)
                    zp_pacer_init(&limiter, options.limit_period_num, options.limit_period_den);
                else
                    zp_pacer_set_period(&limiter, options.limit_period_num, options.limit_period_den);
                limiter_num = options.limit_period_num;
                limiter_den = options.limit_period_den;
            }
            /* The frame's work goes to the device before the wait, not after it. */
            static const bool early = zr_phone_way("ZOHAR_EARLY_SUBMIT");
            if (early)
                zr_gpu_submit_scene(gpu);
            ZpPerfWait wait;
            zp_pacer_wait(&limiter);
        } else {
            limiter_num = limiter_den = 0;
        }
    }
    /* A held frame presents the picture shown before it again. The debug views may show another
     * picture in its place, with their geometry over it. */
    ZrGpuTexture *picture = targets[shown_target];
    if (zr_views::level(views) != zr_views::kNone)
        picture = zr_views::picture(views, picture, depth);
    const uint64_t present_start = (pace && !focused && min_interval == 0) ? zp_time_ns() : 0;
    zr_gpu_present(gpu, picture, &desc);
    shown_once = true;
    if (pace) {
        const uint64_t now = zp_time_ns();
        uint64_t prev_present_ns = 0;
        {
            std::lock_guard<std::mutex> lock(present_mutex);
            prev_present_ns = last_present_ns;
            if (last_present_ns != 0 && present_us.size() < kPresentHistory)
                present_us.push_back(static_cast<uint32_t>(std::min<uint64_t>((now - last_present_ns) / 1000, UINT32_MAX)));
            last_present_ns = now;
        }
        if (!focused && min_interval == 0) {
            /* Detect OS/driver background presentation throttling (e.g. NVIDIA Background
             * Application Max Frame Rate at 20-30 FPS or DWM Composed Flip stalls) and skip
             * intermediate presents adaptively so the game and FMV loop run at full speed while
             * the unfocused window still updates at the rate the driver allows. */
            const uint64_t present_dur = now >= present_start ? now - present_start : 0;
            constexpr uint64_t kDetectSlowNs = 20000000ull;  /* >20 ms triggers unfocused skip */
            constexpr uint64_t kSustainSlowNs = 12000000ull; /* >12 ms while active refreshes interval */
            constexpr uint64_t kMaxIntervalNs = 66666667ull; /* keep >= 15 FPS visible updates */
            constexpr uint64_t kDecayStepNs = 4000000ull;
            constexpr uint32_t kFastPresentsBeforeDecay = 8;
            const uint64_t slow_threshold = unfocused_present_interval != 0 ? kSustainSlowNs : kDetectSlowNs;
            if (present_dur > slow_threshold) {
                const uint64_t period =
                    (prev_present_ns != 0 && now > prev_present_ns) ? (now - prev_present_ns) : present_dur;
                const uint64_t target = std::max(present_dur, period);
                unfocused_present_interval = std::clamp<uint64_t>(target, kDetectSlowNs, kMaxIntervalNs);
                unfocused_fast_presents = 0;
            } else if (unfocused_present_interval != 0) {
                if (++unfocused_fast_presents >= kFastPresentsBeforeDecay) {
                    unfocused_fast_presents = 0;
                    if (unfocused_present_interval > kDetectSlowNs + kDecayStepNs)
                        unfocused_present_interval -= kDecayStepNs;
                    else
                        unfocused_present_interval = 0;
                }
            }
        }
    }
}

zr_views::State *zr_frame_views(ZrContext *c) {
    return c ? c->views : nullptr;
}

void zr_frame_scene_item(ZrFrame *f, int32_t record, int family) {
    f->scene_item = record;
    f->scene_family = static_cast<int8_t>(family);
}

void zr_frame_space_size(const ZrFrame *f, int *space_width, int *space_height, bool *aux_open) {
    int tw = 0, th = 0;
    pass_sizes(f, &tw, &th, space_width, space_height);
    if (aux_open)
        *aux_open = f->aux_open;
}

void zr_frame_scene_lighting_number(ZrFrame *f, uint32_t number) {
    f->scene_lighting = number <= f->lighting.size() ? number : 0;
}

void zr_frame_scene_texture_levels(ZrFrame *f, const ZrGpuTextureLevels *levels) {
    f->scene_levels = levels ? *levels : ZrGpuTextureLevels{};
}

uint32_t zr_frame_scene_lighting(ZrFrame *f, const ZrGpuLighting *record) {
    if (!record) {
        f->scene_lighting = 0;
        return 0;
    }
    /* The runs of an item mostly take the record of the run before. */
    if (f->scene_lighting_last < f->lighting.size() &&
        std::memcmp(&f->lighting[f->scene_lighting_last], record, sizeof(*record)) == 0) {
        f->scene_lighting = f->scene_lighting_last + 1;
        return f->scene_lighting;
    }
    static_assert(sizeof(ZrGpuLighting) % 16 == 0, "the record hashes as pairs of 64-bit words");
    uint64_t words[sizeof(ZrGpuLighting) / 8];
    std::memcpy(words, record, sizeof(words));
    /* Two lanes, so that their multiplications overlap. */
    uint64_t a = 0, b = 0x84222325cbf29ce4ull;
    for (size_t i = 0; i < sizeof(words) / 8; i += 2) {
        a = (a ^ words[i]) * 0x9E3779B97F4A7C15ull;
        b = (b ^ words[i + 1]) * 0x9E3779B97F4A7C15ull;
        a ^= a >> 29;
        b ^= b >> 29;
    }
    const uint64_t h = a ^ (b * 0x9E3779B97F4A7C15ull);
    auto it = f->lighting_index.find(h);
    if (it != f->lighting_index.end() && std::memcmp(&f->lighting[it->second], record, sizeof(*record)) == 0) {
        f->scene_lighting_last = it->second;
        f->scene_lighting = it->second + 1;
        return f->scene_lighting;
    }
    const uint32_t index = static_cast<uint32_t>(f->lighting.size());
    f->lighting.push_back(*record);
    if (it == f->lighting_index.end())
        f->lighting_index.emplace(h, index);
    f->scene_lighting_last = index;
    f->scene_lighting = index + 1;
    return f->scene_lighting;
}

void zr_frame_scene_surface_outputs(ZrFrame *f, bool writes) {
    f->surface_outputs = writes;
}

void zr_frame_scene_reflect(ZrFrame *f, int share) {
    f->scene_reflect = static_cast<uint8_t>(std::clamp(share, 0, 255));
}

void zr_frame_scene_contact(ZrFrame *f, uint16_t contact) {
    f->scene_contact = contact;
}

void zr_frame_set_tag(ZrFrame *f, uint32_t tag) {
    if (f)
        f->tag = tag;
}

void zr_frame_layer_begin(ZrFrame *f, int layer) {
    if (!f)
        return;
    if (f->layer_depth < static_cast<int>(sizeof(f->layer_stack))) {
        f->layer_stack[f->layer_depth] = f->layer;
        if (layer >= 0 && layer < ZR_LAYER_COUNT)
            f->layer = static_cast<uint8_t>(layer);
    }
    f->layer_depth++;
}

void zr_frame_layer_end(ZrFrame *f) {
    if (!f || f->layer_depth == 0)
        return;
    f->layer_depth--;
    if (f->layer_depth < static_cast<int>(sizeof(f->layer_stack)))
        f->layer = f->layer_stack[f->layer_depth];
}

int zr_frame_layer(const ZrFrame *f) {
    return f ? f->layer : ZR_LAYER_SCENE;
}

void zr_frame_set_cinema(ZrFrame *f, int enabled) {
    if (f)
        f->cinema_enabled = enabled != 0;
}

void zr_frame_note_view(ZrFrame *f, const ZrViewParams *view) {
    if (f->views_level != zr_views::kNone)
        f->views.push_back(*view);
    /* The main view of the frame (used by soft particles, occlusion, bounce, reflections, contact
     * shadows and TAA): the view with a valid camera whose visible window on the target is
     * largest. Clip to the target and any view scissor (matching view_depth_of) so off-center
     * subwindow cameras (e.g. U.M.N. Mail portraits) cannot tie with and steal picture_view from
     * the full-screen background camera by 1-2 ULPs. */
    if ((view->camera.flags & ZR_VIEW_CAMERA_VALID) && view->camera.guard > 0.0f) {
        const float picture_width = static_cast<float>(f->space_width);
        const float picture_height = static_cast<float>(ZR_GAME_HEIGHT);
        float box[4] = {0.0f, 0.0f, picture_width, picture_height};
        for (int axis = 0; axis < 2; axis++) {
            const float half = std::fabs(view->screen_scale[axis]) / zr_view_guard(&view->camera, axis);
            const float centre = view->screen_offset[axis] - view->draw_origin[axis];
            box[axis] = std::max(box[axis], centre - half);
            box[axis + 2] = std::min(box[axis + 2], centre + half);
        }
        if (view->scissor[2] > 0 && view->scissor[3] > 0) {
            box[0] = std::max(box[0], static_cast<float>(view->scissor[0]));
            box[1] = std::max(box[1], static_cast<float>(view->scissor[1]));
            box[2] = std::min(box[2], static_cast<float>(view->scissor[0] + view->scissor[2]));
            box[3] = std::min(box[3], static_cast<float>(view->scissor[1] + view->scissor[3]));
        }
        const float area = std::max(0.0f, box[2] - box[0]) * std::max(0.0f, box[3] - box[1]);
        if (!f->picture_view_valid || area > f->picture_view_area + 1.0f) {
            f->picture_view = *view;
            f->picture_view_area = area;
            f->picture_view_valid = true;
        }
    }
    zr_effects_note_view(f, view);
}

void zr_context_resize_quietly(ZrContext *c, int window_width, int window_height) {
    zr_context_finish(c);
    c->window_width = window_width;
    c->window_height = window_height;
    zr_gpu_resize(c->gpu, window_width, window_height);
}

bool zr_context_set_window(ZrContext *c, const ZpNativeHandle *window, int window_width, int window_height) {
    zr_context_finish(c);
    if (window) {
        c->window_width = window_width;
        c->window_height = window_height;
    }
    return zr_gpu_set_window(c->gpu, window, window_width, window_height);
}

void zr_context_resize(ZrContext *c, int window_width, int window_height) {
    zr_context_resize_quietly(c, window_width, window_height);
    /* The picture on screen is shown again at the new size at once. The game presents 30
     * pictures a second, and a window dragged by its edge changes size more often than that:
     * without this the window would show its old picture stretched until the next frame. */
    present_shown_again(c);
}

void zr_context_present_overlay(ZrContext *c) {
    if (!c || !c->has_window || !c->window_shown.load())
        return;
    zr_context_finish(c);
    ZrPresentOptions options;
    ZrGpuUiList overlay = {};
    bool use_overlay = false;
    {
        std::lock_guard<std::mutex> lock(c->options_mutex);
        options = c->present;
        if (c->present_dirty) {
            zr_gpu_set_vsync_mode(c->gpu, options.vsync);
            zr_gpu_set_hdr(c->gpu, c->hdr_mode, c->hdr_display, c->hdr_paper_white);
            c->present_dirty = false;
        }
        use_overlay = c->overlay_set;
        overlay.vertices = c->overlay_vertices.data();
        overlay.vertex_count = static_cast<uint32_t>(c->overlay_vertices.size());
        overlay.indices = c->overlay_indices.data();
        overlay.index_count = static_cast<uint32_t>(c->overlay_indices.size());
        overlay.commands = c->overlay_commands.data();
        overlay.command_count = static_cast<uint32_t>(c->overlay_commands.size());
    }
    ZrGpuPresentDesc desc = {};
    desc.ui = use_overlay ? &overlay : nullptr;
    zr_gpu_present(c->gpu, nullptr, &desc);
}

void zr_context_present_last(ZrContext *c) {
    zr_context_finish(c);
    present_shown_again(c);
}

void zr_context_set_present(ZrContext *c, const ZrPresentOptions *options) {
    std::lock_guard<std::mutex> lock(c->options_mutex);
    c->present = *options;
    c->present_dirty = true;
}

void zr_context_set_hdr(ZrContext *c, int mode, bool display_hdr, float paper_white) {
    if (!c)
        return;
    paper_white = std::isfinite(paper_white) ? std::clamp(paper_white, 80.0f, 480.0f) : 200.0f;
    std::lock_guard<std::mutex> lock(c->options_mutex);
    c->hdr_mode = mode;
    c->hdr_display = display_hdr;
    c->hdr_paper_white = paper_white;
    c->present_dirty = true;
}

void zr_context_set_hdr_peak(ZrContext *c, float max_nits) {
    if (!c)
        return;
    const float peak = (std::isfinite(max_nits) && max_nits > 0.0f) ? max_nits : 0.0f;
    c->hdr_max_nits.store(peak, std::memory_order_relaxed);
}

bool zr_context_hdr_active(const ZrContext *c) {
    return c && c->gpu && zr_gpu_hdr_active(c->gpu);
}

void zr_context_picture_rect(ZrContext *c, int *x, int *y, int *width, int *height) {
    ZrPresentOptions options;
    {
        std::lock_guard<std::mutex> lock(c->options_mutex);
        options = c->present;
    }
    int px, py, pw, ph;
    picture_rect(c, options, &px, &py, &pw, &ph);
    if (x)
        *x = px;
    if (y)
        *y = py;
    if (width)
        *width = pw;
    if (height)
        *height = ph;
}

void zr_context_set_overlay(ZrContext *c, const ZrGpuUiList *list) {
    const bool want_set = list != nullptr && list->command_count > 0;
    {
        std::lock_guard<std::mutex> lock(c->options_mutex);
        if (!want_set) {
            c->overlay_set = false;
            return;
        }
        if (c->overlay_set && c->overlay_vertices.size() == list->vertex_count &&
            c->overlay_indices.size() == list->index_count && c->overlay_commands.size() == list->command_count) {
            bool same = true;
            for (uint32_t i = 0; same && i < list->vertex_count; i++) {
                const ZrGpuUiVertex &a = c->overlay_vertices[i];
                const ZrGpuUiVertex &b = list->vertices[i];
                same = a.x == b.x && a.y == b.y && a.u == b.u && a.v == b.v && a.color == b.color;
            }
            if (same && list->index_count > 0 &&
                std::memcmp(c->overlay_indices.data(), list->indices,
                            static_cast<size_t>(list->index_count) * sizeof(uint32_t)) != 0)
                same = false;
            for (uint32_t i = 0; same && i < list->command_count; i++) {
                const ZrGpuUiCommand &a = c->overlay_commands[i];
                const ZrGpuUiCommand &b = list->commands[i];
                same = a.texture == b.texture && a.first_index == b.first_index && a.index_count == b.index_count &&
                       a.base_vertex == b.base_vertex && a.clip_x == b.clip_x && a.clip_y == b.clip_y &&
                       a.clip_w == b.clip_w && a.clip_h == b.clip_h;
            }
            if (same)
                return;
        }
    }
    /* The render thread reads the copied lists while it presents, outside the lock. */
    zr_context_finish(c);
    std::lock_guard<std::mutex> lock(c->options_mutex);
    c->overlay_set = true;
    c->overlay_vertices.assign(list->vertices, list->vertices + list->vertex_count);
    c->overlay_indices.assign(list->indices, list->indices + list->index_count);
    c->overlay_commands.assign(list->commands, list->commands + list->command_count);
}

void zr_context_set_interface(ZrContext *c, const ZrGpuStyledList *list) {
    /* The render thread reads the copied lists while it presents, outside the lock. */
    if (list != nullptr)
        zr_context_finish(c);
    std::lock_guard<std::mutex> lock(c->options_mutex);
    c->styled_set = list != nullptr && list->op_count > 0;
    if (!c->styled_set)
        return;
    c->styled_vertices.assign(list->vertices, list->vertices + list->vertex_count);
    c->styled_indices.assign(list->indices, list->indices + list->index_count);
    c->styled_ops.assign(list->ops, list->ops + list->op_count);
    c->styled_transforms.assign(list->transforms, list->transforms + static_cast<size_t>(list->transform_count) * 16);
    c->styled_filters.assign(list->filters, list->filters + list->filter_count);
    c->styled_gradients.assign(list->gradients, list->gradients + list->gradient_count);
    /* What is drawn once into textures is drawn now: this list may be presented for many frames, or another may
     * take its place before one. */
    const ZrGpuStyledList kept = c->styled_list();
    c->styled_ops.resize(zr_gpu_styled_make_textures(c->gpu, &kept, c->styled_ops.data()));
}

int zr_context_read_window(ZrContext *c, int *width, int *height, void *rgba_out) {
    zr_context_finish(c);
    ZrPresentOptions options;
    ZrGpuUiList overlay = {};
    ZrGpuStyledList styled = {};
    bool use_overlay, use_styled;
    {
        std::lock_guard<std::mutex> lock(c->options_mutex);
        options = c->present;
        if (c->present_dirty) {
            zr_gpu_set_vsync_mode(c->gpu, options.vsync);
            zr_gpu_set_hdr(c->gpu, c->hdr_mode, c->hdr_display, c->hdr_paper_white);
            c->present_dirty = false;
        }
        use_overlay = c->overlay_set;
        use_styled = c->styled_set;
        styled = c->styled_list();
        overlay.vertices = c->overlay_vertices.data();
        overlay.vertex_count = static_cast<uint32_t>(c->overlay_vertices.size());
        overlay.indices = c->overlay_indices.data();
        overlay.index_count = static_cast<uint32_t>(c->overlay_indices.size());
        overlay.commands = c->overlay_commands.data();
        overlay.command_count = static_cast<uint32_t>(c->overlay_commands.size());
    }
    ZrGpuPresentDesc desc;
    present_desc(c, options, &desc);
    desc.ui = use_overlay ? &overlay : nullptr;
    desc.styled = use_styled ? &styled : nullptr;
    ZrGpuTexture *picture = c->targets[c->shown_target];
    if (zr_views::level(c->views) != zr_views::kNone)
        picture = zr_views::picture(c->views, picture, c->depth);
    return zr_gpu_present_read(c->gpu, picture, &desc, width, height, rgba_out);
}

uint64_t zr_context_frames(ZrContext *c) {
    return c->frames.load();
}

uint64_t zr_context_submitted(ZrContext *c) {
    return c->submitted.load();
}

int zr_context_threaded(ZrContext *c) {
    return c->threaded ? 1 : 0;
}

int zr_context_take_present_intervals(ZrContext *c, uint32_t *out_us, int max) {
    std::lock_guard<std::mutex> lock(c->present_mutex);
    const int n = std::min(max, static_cast<int>(c->present_us.size()));
    if (n <= 0)
        return 0;
    std::copy(c->present_us.begin(), c->present_us.begin() + n, out_us);
    c->present_us.erase(c->present_us.begin(), c->present_us.begin() + n);
    return n;
}

namespace {

/* The game target's size for a frame begun now. */
int options_picture_width(const ZrPresentOptions &options) {
    int w = options.picture_width;
    if (w <= ZR_GAME_WIDTH)
        return ZR_GAME_WIDTH;
    return std::min(w & ~1, 4096);
}

/* The game target's size for a frame begun now without supersampling, the width of its drawing
 * space and how far the edge anchors go from the original picture's sides. Under options_mutex. */
void chosen_size(ZrContext *c, int *width, int *height, int *space, int *edge) {
    *space = options_picture_width(c->present);
    *edge = (*space - ZR_GAME_WIDTH) / 2;
    if (c->present.interface_width >= ZR_GAME_WIDTH)
        *edge = std::min(*edge, (c->present.interface_width - ZR_GAME_WIDTH) / 2);
    *width = *space;
    *height = ZR_GAME_HEIGHT;
    if (c->resolution_width == ZR_RESOLUTION_ORIGINAL && c->resolution_height == ZR_RESOLUTION_ORIGINAL)
        return;
    int x, y, w, h;
    picture_rect(c, c->present, &x, &y, &w, &h);
    int out[2];
    /* A size given by its lines was made for the original picture's proportions: the wider
     * picture takes the same lines and its own width. */
    int chosen_width = c->resolution_width;
    if (chosen_width > 0 && *space != ZR_GAME_WIDTH)
        zr_resolution_for_picture(c->resolution_height, *space, &chosen_width, &h);
    const bool reduced = zr_resolution_choose(chosen_width, c->resolution_height, w, h, c->max_side, out) != 0;
    if (out[0] == c->failed_width && out[1] == c->failed_height)
        return;
    if (reduced && (out[0] != c->limited_width || out[1] != c->limited_height)) {
        c->limited_width = out[0];
        c->limited_height = out[1];
        zlog_write(log_channel(), ZLOG_WARN,
                   "the internal resolution is above the limit of %d pixels a side and %d "
                   "pixels in all, %d x %d is used",
                   c->max_side, ZR_RESOLUTION_MAX_PIXELS, out[0], out[1]);
    }
    *width = out[0];
    *height = out[1];
}

/* The game target's size for a frame begun now: the chosen size times supersampling's factor
 * (base_width and base_height get the chosen size), the width of its drawing space and how far the
 * edge anchors go from the original picture's sides. */
void frame_size(ZrContext *c, int *width, int *height, int *space, int *edge, int *base_width, int *base_height) {
    float factor = 1.0f;
    {
        std::lock_guard<std::mutex> lock(c->picture_mutex);
        if (c->picture.antialiasing == ZR_ANTIALIASING_SSAA) {
            ZrAntialiasingLevel level;
            zr_antialiasing_level(c->picture.antialiasing_level, &level);
            factor = level.supersample;
        }
    }
    std::lock_guard<std::mutex> lock(c->options_mutex);
    chosen_size(c, width, height, space, edge);
    *base_width = *width;
    *base_height = *height;
    if (!(factor > 1.0f))
        return;
    int out[2];
    const bool reduced = zr_supersample_size(*width, *height, factor, c->device_max_side, out) != 0;
    /* A size the card could not make keeps the size without the factor. */
    if (out[0] == c->failed_width && out[1] == c->failed_height)
        return;
    if (reduced && (out[0] != c->supersample_limited_width || out[1] != c->supersample_limited_height)) {
        c->supersample_limited_width = out[0];
        c->supersample_limited_height = out[1];
        zlog_write(log_channel(), ZLOG_WARN,
                   "supersampling %g times %d x %d is above the limit of %d pixels a side and %d pixels in all, "
                   "%d x %d is used (%.2f times)",
                   static_cast<double>(factor), *width, *height, c->device_max_side, ZR_SUPERSAMPLE_MAX_PIXELS, out[0],
                   out[1], static_cast<double>(out[1]) / *height);
    }
    *width = out[0];
    *height = out[1];
}

} // namespace

void zr_antialiasing_level(int level, ZrAntialiasingLevel *out) {
    static const float kSupersample[ZR_ANTIALIASING_LEVELS] = {1.5f, 2.0f, 3.0f};
    static const int kPositions[ZR_ANTIALIASING_LEVELS] = {2, 4, 8};
    level = std::clamp(level, 0, ZR_ANTIALIASING_LEVELS - 1);
    out->supersample = kSupersample[level];
    out->smaa_quality = 1 + level;
    out->taa_positions = kPositions[level];
}

int zr_supersample_size(int width, int height, float factor, int max_side, int out[2]) {
    width = std::max(width, 1);
    height = std::max(height, 1);
    const double k = std::max(1.0, static_cast<double>(factor));
    double w = width * k, h = height * k;
    double limit = 1.0;
    if (max_side > 0 && std::max(w, h) > max_side)
        limit = max_side / std::max(w, h);
    if (w * h * limit * limit > static_cast<double>(ZR_SUPERSAMPLE_MAX_PIXELS))
        limit = std::sqrt(static_cast<double>(ZR_SUPERSAMPLE_MAX_PIXELS) / (w * h));
    const bool reduced = limit < 1.0;
    if (reduced) {
        w = std::floor(w * limit);
        h = std::floor(h * limit);
    } else {
        w = std::floor(w + 0.5);
        h = std::floor(h + 0.5);
    }
    out[0] = std::max(width, static_cast<int>(w));
    out[1] = std::max(height, static_cast<int>(h));
    return reduced ? 1 : 0;
}

void zr_resolution_for_lines(int lines, int *width, int *height) {
    lines = std::max(lines, 1);
    *width = std::max(1, (lines * ZR_PICTURE_ASPECT_X + ZR_PICTURE_ASPECT_Y / 2) / ZR_PICTURE_ASPECT_Y);
    *height = lines;
}

void zr_resolution_for_picture(int lines, int picture_width, int *width, int *height) {
    lines = std::max(lines, 1);
    picture_width = std::max(picture_width, ZR_GAME_WIDTH);
    const int64_t den = static_cast<int64_t>(ZR_PICTURE_ASPECT_Y) * ZR_GAME_WIDTH;
    *width = static_cast<int>(
        std::max<int64_t>(1, (static_cast<int64_t>(lines) * ZR_PICTURE_ASPECT_X * picture_width + den / 2) / den));
    *height = lines;
}

int zr_picture_width_for(int aspect_x, int aspect_y) {
    if (aspect_x <= 0 || aspect_y <= 0)
        return ZR_GAME_WIDTH;
    /* width = ZR_GAME_WIDTH * (x / y) / (4 / 3), to the nearest even value. */
    const int64_t num = static_cast<int64_t>(ZR_GAME_WIDTH) * aspect_x * ZR_PICTURE_ASPECT_Y;
    const int64_t den = static_cast<int64_t>(aspect_y) * ZR_PICTURE_ASPECT_X;
    const int width = static_cast<int>((num + den) / (2 * den)) * 2;
    return std::clamp(width, ZR_GAME_WIDTH, 4096);
}

int zr_context_picture_width(ZrContext *c) {
    std::lock_guard<std::mutex> lock(c->options_mutex);
    return options_picture_width(c->present);
}

int zr_frame_picture_width(const ZrFrame *f) {
    return f ? f->space_width : ZR_GAME_WIDTH;
}

bool zr_frame_is_scaled(const ZrFrame *f) {
    return f != nullptr && (f->width != f->space_width || f->height != ZR_GAME_HEIGHT);
}

int zr_frame_picture_extend(const ZrFrame *f) {
    return f ? f->extend : 0;
}

int zr_frame_picture_edge(const ZrFrame *f) {
    return f ? f->edge : 0;
}

int zr_frame_soft_copies(const ZrFrame *f) {
    const int height = f ? f->base_height : ZR_GAME_HEIGHT;
    return std::clamp((height + ZR_GAME_HEIGHT / 2) / ZR_GAME_HEIGHT, 1, ZR_SOFT_COPIES_MAX);
}

int zr_soft_copy_alpha(int alpha, int copies, int piece) {
    alpha = std::clamp(alpha, 0, 0x80);
    copies = std::max(copies, 1);
    piece = std::clamp(piece, 1, copies);
    /* Piece k of n mixed in with the alpha a = s / (1 - (n - k) s), where s = alpha / n is its share:
     * the pieces drawn after it leave the product of their 1 - a of it, which is 1 - (n - k) s, so
     * it keeps s. In levels of 0x80 that is 0x80 alpha / (0x80 n - (n - k) alpha), rounded. The
     * divisor is at least 0x80. */
    const int rest = 0x80 * copies - (copies - piece) * alpha;
    return (2 * 0x80 * alpha + rest) / (2 * rest);
}

int zr_soft_copy_step(int step, int unit, int copies, int piece) {
    copies = std::max(copies, 1);
    piece = std::clamp(piece, 1, copies);
    const int length = std::abs(step);
    const int spread = std::min(length, std::max(unit, 0));
    const int back = (spread * (copies - piece) + copies / 2) / copies;
    return step < 0 ? back - length : length - back;
}

int zr_resolution_choose(int width, int height, int rect_width, int rect_height, int max_side, int out[2]) {
    int w = ZR_GAME_WIDTH, h = ZR_GAME_HEIGHT;
    if (width == ZR_RESOLUTION_WINDOW) {
        w = rect_width;
        h = rect_height;
    } else if (width > 0 && height > 0) {
        w = width;
        h = height;
    }
    w = std::max(w, 1);
    h = std::max(h, 1);
    bool reduced = false;
    double k = 1.0;
    if (max_side > 0 && std::max(w, h) > max_side)
        k = static_cast<double>(max_side) / std::max(w, h);
    if (static_cast<double>(w) * h * k * k > ZR_RESOLUTION_MAX_PIXELS)
        k = std::sqrt(static_cast<double>(ZR_RESOLUTION_MAX_PIXELS) / (static_cast<double>(w) * h));
    if (k < 1.0) {
        reduced = true;
        w = std::max(1, static_cast<int>(std::floor(w * k)));
        h = std::max(1, static_cast<int>(std::floor(h * k)));
    }
    out[0] = w;
    out[1] = h;
    return reduced ? 1 : 0;
}

void zr_context_set_resolution(ZrContext *c, int width, int height) {
    std::lock_guard<std::mutex> lock(c->options_mutex);
    if (width == ZR_RESOLUTION_WINDOW)
        height = ZR_RESOLUTION_WINDOW;
    else if (width <= 0 || height <= 0)
        width = height = ZR_RESOLUTION_ORIGINAL;
    if (width == c->resolution_width && height == c->resolution_height)
        return;
    c->resolution_width = width;
    c->resolution_height = height;
    c->failed_width = c->failed_height = 0;
}

void zr_context_resolution(ZrContext *c, int *width, int *height) {
    zr_context_finish(c);
    if (width)
        *width = c->target_width;
    if (height)
        *height = c->target_height;
}

ZrFrame *zr_frame_begin(ZrContext *c) {
    ZrFrame *f = new ZrFrame();
    f->context = c;
    frame_size(c, &f->width, &f->height, &f->space_width, &f->edge, &f->base_width, &f->base_height);
    f->extend = (f->space_width - ZR_GAME_WIDTH) / 2;
    {
        std::lock_guard<std::mutex> lock(c->spare_mutex);
        if (!c->spare.empty()) {
            FrameArrays &arrays = c->spare.back();
            f->vertices.swap(arrays.vertices);
            f->seconds.swap(arrays.seconds);
            f->surface.swap(arrays.surface);
            f->indices.swap(arrays.indices);
            f->commands.swap(arrays.commands);
            f->placed_scratch.swap(arrays.placed_scratch);
            c->spare.pop_back();
        }
    }
    zr_state_default(&f->state);
    f->views_level = zr_views::level(c->views);
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++) {
        const uint32_t total = c->output_requests[k].load(std::memory_order_relaxed);
        const uint32_t internal = c->internal_output_requests[k].load(std::memory_order_relaxed);
        if (total > 0)
            f->outputs_wanted |= 1 << k;
        if (total > internal)
            f->external_outputs |= 1 << k;
    }
    {
        std::lock_guard<std::mutex> lock(c->picture_mutex);
        f->picture = c->picture;
    }
    /* TAA moves the scene of each picture to the next of its positions within a pixel. */
    float taa_offset[2] = {0.0f, 0.0f};
    if (f->picture.antialiasing == ZR_ANTIALIASING_TAA) {
        ZrAntialiasingLevel level;
        zr_antialiasing_level(f->picture.antialiasing_level, &level);
        zr_picture::taa_jitter(c->taa_pictures++, level.taa_positions, taa_offset);
    }
    for (int k = 0; k < 2; k++) {
        f->jitter[k] = taa_offset[k] != 0.0f ? c->jitter[k] + taa_offset[k] : c->jitter[k];
        f->jitter_space[k] = f->jitter[k] * static_cast<float>(k == 0 ? f->space_width : ZR_GAME_HEIGHT) /
                             static_cast<float>(k == 0 ? f->width : f->height);
    }
    return f;
}

ZrContext *zr_frame_context(ZrFrame *f) {
    return f->context;
}

void zr_frame_keep_begin(ZrFrame *f) {
    if (!f)
        return;
    f->keep_command = static_cast<int64_t>(f->commands.size());
    f->keep_vertex = f->vertices.size();
    f->keep_index = f->indices.size();
}

void zr_frame_keep_end(ZrFrame *f, int slot) {
    if (!f || f->keep_command < 0)
        return;
    const size_t first_command = static_cast<size_t>(f->keep_command);
    f->keep_command = -1;
    if (slot < 0 || slot >= ZR_KEEP_SLOTS)
        return;
    KeptDraws &kept = f->context->kept[slot];
    kept.commands.clear();
    kept.vertices.assign(f->vertices.begin() + static_cast<std::ptrdiff_t>(f->keep_vertex), f->vertices.end());
    kept.indices.assign(f->indices.begin() + static_cast<std::ptrdiff_t>(f->keep_index), f->indices.end());
    for (uint32_t &index : kept.indices)
        index -= static_cast<uint32_t>(f->keep_vertex);
    bool aux_open = false;
    for (size_t i = first_command; i < f->commands.size(); i++) {
        Cmd cmd = f->commands[i];
        if (cmd.type == CmdType::AuxBegin) {
            if (aux_open)
                continue;
            aux_open = true;
            kept.commands.push_back(cmd);
            continue;
        }
        if (cmd.type == CmdType::AuxEnd) {
            if (!aux_open)
                continue;
            aux_open = false;
            kept.commands.push_back(cmd);
            continue;
        }
        if (cmd.type == CmdType::Clear && aux_open) {
            kept.commands.push_back(cmd);
            continue;
        }
        /* Plain 2D draws of the kept stretch (and their auxiliary-target passes) only: a scene
         * draw, a draw of the card's vertex stage, a capture or a main-target clear belongs to its
         * own frame. */
        if (cmd.type != CmdType::Draw || cmd.card || cmd.scene || cmd.surface)
            continue;
        const size_t base = cmd.indexed ? f->keep_index : f->keep_vertex;
        if (cmd.first < base)
            continue;
        cmd.first -= static_cast<uint32_t>(base);
        kept.commands.push_back(cmd);
    }
    if (aux_open) {
        Cmd end;
        end.type = CmdType::AuxEnd;
        kept.commands.push_back(end);
    }
}

void zr_frame_keep_replay(ZrFrame *f, int slot) {
    if (!f || slot < 0 || slot >= ZR_KEEP_SLOTS)
        return;
    const KeptDraws &kept = f->context->kept[slot];
    if (kept.commands.empty())
        return;
    const uint32_t vertex_base = static_cast<uint32_t>(f->vertices.size());
    const uint32_t index_base = static_cast<uint32_t>(f->indices.size());
    f->vertices.insert(f->vertices.end(), kept.vertices.begin(), kept.vertices.end());
    for (uint32_t index : kept.indices)
        f->indices.push_back(index + vertex_base);
    bool skip_aux = false;
    for (Cmd cmd : kept.commands) {
        if (cmd.type == CmdType::AuxBegin) {
            if (f->aux_open) {
                skip_aux = true;
                continue;
            }
            f->commands.push_back(cmd);
            continue;
        }
        if (cmd.type == CmdType::AuxEnd) {
            if (skip_aux) {
                skip_aux = false;
                continue;
            }
            f->commands.push_back(cmd);
            continue;
        }
        if (skip_aux)
            continue;
        if (cmd.type == CmdType::Draw)
            cmd.first += cmd.indexed ? index_base : vertex_base;
        f->commands.push_back(cmd);
    }
}

void zr_context_keep_clear(ZrContext *c, int slot) {
    if (!c)
        return;
    for (int i = 0; i < ZR_KEEP_SLOTS; i++) {
        if (slot < 0 || slot == i) {
            c->kept[i].commands.clear();
            c->kept[i].vertices.clear();
            c->kept[i].indices.clear();
        }
    }
}

void *zr_frame_scene_slot(ZrFrame *f) {
    return f->scene;
}

void zr_frame_set_scene_slot(ZrFrame *f, void *data, void (*destroy)(void *)) {
    if (f->scene && f->scene_destroy && f->scene != data)
        f->scene_destroy(f->scene);
    f->scene = data;
    f->scene_destroy = destroy;
}

void zr_frame_submit(ZrFrame *frame) {
    ZrContext *c = frame->context;
    zr_target_aux_end(frame);
    frame->hold = c->hold.load();
    int blend = c->line_blend.load();
    frame->blend_lines = blend >> 8;
    frame->blend_weight = blend & 0xff;
    {
        std::lock_guard<std::mutex> lock(c->ops_mutex);
        frame->image_ops = std::move(c->pending_ops);
        c->pending_ops.clear();
    }
    c->submitted.fetch_add(1);
    if (!c->threaded) {
        c->execute(frame);
        return;
    }
    std::fegetenv(&frame->float_env);
    std::unique_lock<std::mutex> lock(c->queue_mutex);
    /* One frame in flight: the frame before has been executed and presented before this one
     * is handed over. The game builds frame N+1 while the render thread executes frame N and
     * never runs further ahead, so a picture is shown no later than without the thread. */
    {
        ZpPerfWait wait;
        c->queue_changed.wait(lock, [&] { return c->queue.empty() && !c->busy; });
    }
    c->queue.push_back(frame);
    lock.unlock();
    c->queue_changed.notify_all();
}

void zr_context_finish(ZrContext *c) {
    if (!c->threaded)
        return;
    ZpPerfWait wait;
    std::unique_lock<std::mutex> lock(c->queue_mutex);
    c->queue_changed.wait(lock, [&] { return c->queue.empty() && !c->busy; });
}

void zr_context_set_window_shown(ZrContext *c, bool shown) {
    c->window_shown.store(shown);
}

void zr_context_set_window_focused(ZrContext *c, bool focused) {
    c->window_focused.store(focused);
}

void zr_context_set_skip_draw_until(ZrContext *c, uint64_t frame) {
    c->skip_draw_until.store(frame, std::memory_order_relaxed);
}

void zr_context_set_present_min_interval(ZrContext *c, uint64_t interval_ns) {
    c->present_min_interval.store(interval_ns);
}

void zr_frame_hold(ZrContext *c, int enabled) {
    c->hold.store(enabled != 0);
}

void zr_frame_line_blend(ZrContext *c, int lines, int weight) {
    lines = std::clamp(lines, 0, ZR_GAME_HEIGHT - 1);
    weight = std::clamp(weight, 0, 255);
    c->line_blend.store(lines << 8 | weight);
}

void zr_frame_line_blend_get(const ZrContext *c, int *lines, int *weight) {
    const int blend = c->line_blend.load();
    if (lines)
        *lines = blend >> 8;
    if (weight)
        *weight = blend & 0xff;
}

void zr_present_rect(int window_width, int window_height, int scale_mode, int integer_aspect, int out[4]) {
    zr_present_rect_wide(window_width, window_height, scale_mode, integer_aspect, ZR_GAME_WIDTH, out);
}

void zr_present_rect_wide(int window_width, int window_height, int scale_mode, int integer_aspect, int picture_width,
                          int out[4]) {
    const int ww = std::max(window_width, 1), wh = std::max(window_height, 1);
    /* The picture's width, and the width of its 640 x 448 reading and of its display proportions:
     * all grow by the same factor as the picture. */
    const int gw = picture_width > ZR_GAME_WIDTH ? picture_width : ZR_GAME_WIDTH;
    const int w640 = static_cast<int>((static_cast<int64_t>(640) * gw + ZR_GAME_WIDTH / 2) / ZR_GAME_WIDTH);
    const int64_t ax = static_cast<int64_t>(ZR_PICTURE_ASPECT_X) * gw,
                  ay = static_cast<int64_t>(ZR_PICTURE_ASPECT_Y) * ZR_GAME_WIDTH;
    if (scale_mode == ZR_SCALE_SQUARE_PIXELS) {
        scale_mode = ZR_SCALE_INTEGER;
        integer_aspect = ZR_ASPECT_SQUARE;
    }
    int pw = 0, ph = 0;
    if (scale_mode == ZR_SCALE_STRETCH) {
        pw = ww;
        ph = wh;
    } else if (scale_mode == ZR_SCALE_INTEGER) {
        int kx = 0, ky = 0;
        switch (integer_aspect) {
        case ZR_ASPECT_SQUARE:
            kx = ky = std::min(ww / gw, wh / ZR_GAME_HEIGHT);
            pw = gw * kx;
            ph = ZR_GAME_HEIGHT * ky;
            break;
        case ZR_ASPECT_640_448:
            kx = ky = std::min(ww / w640, wh / ZR_GAME_HEIGHT);
            pw = w640 * kx;
            ph = ZR_GAME_HEIGHT * ky;
            break;
        case ZR_ASPECT_WHOLE_PAIR:
            if (whole_pair(ww, wh, gw, &kx, &ky)) {
                pw = gw * kx;
                ph = ZR_GAME_HEIGHT * ky;
            }
            break;
        default:
            /* The largest whole vertical factor whose 4:3 picture, rounded to whole pixels, fits. */
            for (ky = wh / ZR_GAME_HEIGHT; ky >= 1; ky--) {
                ph = ZR_GAME_HEIGHT * ky;
                pw = static_cast<int>((ph * ax + ay / 2) / ay);
                if (pw <= ww)
                    break;
            }
            kx = ky;
            break;
        }
        if (kx < 1 || ky < 1)
            scale_mode = ZR_SCALE_FIT; /* too small for one whole factor */
    }
    if (scale_mode != ZR_SCALE_STRETCH && scale_mode != ZR_SCALE_INTEGER) {
        pw = ww;
        ph = static_cast<int>(ww * ay / ax);
        if (ph > wh) {
            ph = wh;
            pw = static_cast<int>(wh * ax / ay);
        }
    }
    out[0] = (ww - pw) / 2;
    out[1] = (wh - ph) / 2;
    out[2] = pw;
    out[3] = ph;
}

void zr_clear(ZrFrame *f, int color, int depth, uint32_t rgba) {
    if (!color && !depth)
        return;
    Cmd cmd;
    cmd.type = CmdType::Clear;
    cmd.clear_color = color != 0;
    cmd.clear_depth = depth != 0;
    cmd.rgba = rgba;
    cmd.page = f->page_open;
    f->commands.push_back(cmd);
}

namespace {

/* A 2D draw whose state a scene draw set is counted (zr_scene_inherited_state_draws). */
inline void note_state(ZrFrame *f) {
    if (f->scene_state)
        zr_vstage::inherited_state_draws.fetch_add(1, std::memory_order_relaxed);
}

void indexed_draw(ZrFrame *f, const Zr2dVertex *vertices, int vertex_count, const uint32_t *indices, int index_count,
                  const float *xyz = nullptr, const ZrGpuSurface *surface = nullptr,
                  const Zr2dVertex *second = nullptr);

} // namespace

void zr_2d_set_state(ZrFrame *f, const ZrState *state) {
    const bool was_scene = f->scene_state;
    f->scene_state = false;
    /* The draws of an unchanged state are known already. */
    if (!was_scene && f->given_valid && same_bytes(f->given_state, *state))
        return;
    f->given_state = *state;
    f->given_valid = true;
    ZrState placed_state = *state;
    if (places(f) && placed_state.scissor_enable) {
        /* The scissor lies where the draws of its state lie. */
        const int anchor = state_anchor(f);
        int x0 = placed_x(f, anchor == ZR_ANCHOR_SPAN ? ZR_ANCHOR_LEFT : anchor, state->scissor[0] * 16);
        int x1 = placed_x(f, anchor == ZR_ANCHOR_SPAN ? ZR_ANCHOR_RIGHT : anchor,
                          (state->scissor[0] + state->scissor[2]) * 16);
        if (anchor == ZR_ANCHOR_COVER) {
            /* A rectangle that reaches a side of the original picture reaches that side here. */
            x0 = state->scissor[0] <= 0 ? 0 : state->scissor[0] * 16 + f->extend * 16;
            x1 = state->scissor[0] + state->scissor[2] >= ZR_GAME_WIDTH
                     ? (state->scissor[0] + state->scissor[2]) * 16 + f->extend * 32
                     : (state->scissor[0] + state->scissor[2]) * 16 + f->extend * 16;
        }
        /* Within the picture: a rectangle that an anchor carries beyond a side ends there. */
        const int left = std::clamp(x0 / 16, 0, f->space_width), right = std::clamp(x1 / 16, left, f->space_width);
        placed_state.scissor[0] = static_cast<int16_t>(left);
        placed_state.scissor[2] = static_cast<int16_t>(right - left);
    }
    if (places(f) && f->edge < f->extend) {
        /* The interface is kept within a width less than the picture's. What an edge anchor
         * places beyond that width (a window that waits off the side of its screen) is not
         * drawn, as it is not on the original picture. */
        const int anchor = state_anchor(f);
        if (anchor == ZR_ANCHOR_LEFT || anchor == ZR_ANCHOR_RIGHT || anchor == ZR_ANCHOR_SPAN) {
            const int left = f->extend - f->edge, right = f->space_width - left;
            int x0 = left, x1 = right, y0 = 0, y1 = ZR_GAME_HEIGHT;
            if (placed_state.scissor_enable) {
                x0 = std::max<int>(x0, placed_state.scissor[0]);
                x1 = std::min<int>(x1, placed_state.scissor[0] + placed_state.scissor[2]);
                y0 = placed_state.scissor[1];
                y1 = placed_state.scissor[1] + placed_state.scissor[3];
            }
            placed_state.scissor_enable = 1;
            placed_state.scissor[0] = static_cast<int16_t>(x0);
            placed_state.scissor[1] = static_cast<int16_t>(y0);
            placed_state.scissor[2] = static_cast<int16_t>(std::max(0, x1 - x0));
            placed_state.scissor[3] = static_cast<int16_t>(std::max(0, y1 - y0));
        }
    }
    /* The anchor is not a state of the device. */
    placed_state.anchor = 0;
    if (same_bytes(f->state, placed_state))
        return;
    f->state = placed_state;
    f->variants_topology = -1;
}

void zr_frame_set_anchor(ZrFrame *f, int anchor) {
    if (!f || f->anchor == anchor)
        return;
    f->anchor = anchor;
    /* The scissor of the state set last was placed for the anchor before. */
    f->given_valid = false;
}

void zr_2d_sprite(ZrFrame *f, const Zr2dVertex corners[2]) {
    note_state(f);
    /* The second corner gives color, depth and fog to the whole rectangle. */
    Zr2dVertex a = corners[0], d = corners[1];
    if (places(f)) {
        const int anchor = state_anchor(f);
        const bool area_scaled = f->state.area_scaled != 0;
        a.x = placed_x(f, anchor, a.x, area_scaled);
        d.x = placed_x(f, anchor, d.x, area_scaled);
    }
    a.rgba = d.rgba;
    a.z = d.z;
    a.fog = d.fog;
    a.q = d.q = 1.0f;
    Zr2dVertex b = d, c = d;
    b.y = a.y;
    b.t = a.t;
    c.x = a.x;
    c.s = a.s;
    const Zr2dVertex quad[6] = {a, b, c, c, b, d};
    const uint32_t first = add_vertices(f, quad, 6);
    int tw, th, sw, sh;
    pass_sizes(f, &tw, &th, &sw, &sh);
    /* A textured sprite added to the picture, or mixed with it through a linear filter, takes the
     * same rule: the interface builds its glowing
     * frames of pieces that meet at half pixels (a cap, a column half a pixel wide, a stretched
     * middle), and placed by their own edges on a larger target the pieces leave the pixels of the
     * original divided otherwise, thin lighter lines along the joins. */
    const bool added = (f->state.blend == ZR_BLEND_ADD || f->state.blend == ZR_BLEND_FIXED_ADD ||
                        (f->state.blend == ZR_BLEND_NORMAL && f->state.filter_linear)) &&
                       f->state.texture.kind == ZR_TEXTURE_IMAGE;
    if ((tw != sw || th != sh) && (f->state.area_scaled || added)) {
        /* The original's rasteriser covers the pixels whose middles lie within the edges: the
         * rectangle covers those pixels' areas, and its texture coordinates follow the original's
         * line through the corners. */
        float x[2], y[2], s[2], t[2];
        area_edges(a.x, d.x, a.s, d.s, tw, sw, x, s);
        area_edges(a.y, d.y, a.t, d.t, th, sh, y, t);
        /* Past the middle of its first and last pixel an added sprite samples a texel the original
         * never showed there: with a linear filter the next picture of an atlas, and with point
         * sampling, where the coordinate reaches the end of the image, the texel at its other end
         * by the repeat. The coordinate holds there, as unit_texels has it. */
        if (added) {
            float held_x[2], held_y[2];
            area_middles(a.x, d.x, tw, sw, x, held_x);
            area_middles(a.y, d.y, th, sh, y, held_y);
            float xs[4], us[4], ys[4], vs[4];
            const int nx = held_runs(x, s, held_x, xs, us), ny = held_runs(y, t, held_y, ys, vs);
            const ZrGpuVertex base = f->vertices[first];
            f->vertices.resize(first);
            for (int j = 0; j + 1 < ny; j++)
                for (int i = 0; i + 1 < nx; i++) {
                    const int ci[6] = {i, i + 1, i, i, i + 1, i + 1}, cj[6] = {j, j, j + 1, j + 1, j, j + 1};
                    for (int k = 0; k < 6; k++) {
                        ZrGpuVertex v = base;
                        v.x = xs[ci[k]];
                        v.y = ys[cj[k]];
                        v.u = us[ci[k]];
                        v.v = vs[cj[k]];
                        f->vertices.push_back(v);
                    }
                }
            const uint32_t count = static_cast<uint32_t>(f->vertices.size()) - first;
            emit(f, ZR_TOPOLOGY_TRIANGLES, first, count, false, first, count);
            return;
        }
        ZrGpuVertex *v = f->vertices.data() + first;
        const int xi[6] = {0, 1, 0, 0, 1, 1}, yi[6] = {0, 0, 1, 1, 0, 1};
        for (int i = 0; i < 6; i++) {
            v[i].x = x[xi[i]];
            v[i].y = y[yi[i]];
            v[i].u = s[xi[i]];
            v[i].v = t[yi[i]];
        }
        emit(f, ZR_TOPOLOGY_TRIANGLES, first, 6, false, first, 6);
        return;
    }
    if (tw != sw || th != sh) {
        /* A target of another size than its drawing space: the rectangle's edges are put on the
         * pixel borders that the rasteriser would choose for them anyway, and the texture
         * coordinates stretch with them. So the samples of a sprite drawn one texel per unit lie
         * half a pixel inside its first and last texel instead of on a border, adjacent pieces
         * of a picture meet without a gap or an overlap, and no sample of a piece reaches a
         * texel of its neighbour in an atlas, at any scale. */
        /* The original's full-picture shades, fades and copies put their right and bottom edges
         * half a pixel inside the picture (on a wider picture stretched further in), which its
         * rasteriser still took as the whole picture: the pixels of a larger target past such an
         * edge stayed uncovered, a line along the bottom and the right. Such an edge goes to the
         * end of the picture, the texture keeping the original's line through the corners. The
         * given edges stay for the texels of a picture drawn one per unit. */
        const Zr2dVertex given_a = a, given_d = d;
        cover_picture_end(a.x, d.x, a.s, d.s, sw);
        cover_picture_end(a.y, d.y, a.t, d.t, sh);
        float x[2] = {border_position(pixel_border(a.x, tw, sw), tw, sw),
                      border_position(pixel_border(d.x, tw, sw), tw, sw)};
        float y[2] = {border_position(pixel_border(a.y, th, sh), th, sh),
                      border_position(pixel_border(d.y, th, sh), th, sh)};
        /* A sprite of an image that the original drew one texel per pixel keeps one texel per
         * unit of the drawing space, each texel on the pixels of its own picture pixel. */
        float s[2] = {a.s, d.s}, t[2] = {a.t, d.t};
        float held_x[2] = {NAN, NAN}, held_y[2] = {NAN, NAN};
        if (const ZrImage *image = f->state.texture.kind == ZR_TEXTURE_IMAGE ? f->state.texture.image : nullptr) {
            const bool linear = f->state.filter_linear != 0;
            unit_texels(given_a.x, given_d.x, given_a.s, given_d.s, image->width, linear, zr_gpu_tie_bias(tw, sw), tw, sw,
                        x, s, held_x);
            unit_texels(given_a.y, given_d.y, given_a.t, given_d.t, image->height, linear, zr_gpu_tie_bias(th, sh), th,
                        sh, y, t, held_y);
        }
        if (!std::isnan(held_x[0]) || !std::isnan(held_y[0])) {
            /* The sprite in up to three columns and three rows: the part between the middles of its
             * first and last pixel, and the parts outside them with the coordinate held. */
            float xs[4], us[4], ys[4], vs[4];
            const int nx = held_runs(x, s, held_x, xs, us), ny = held_runs(y, t, held_y, ys, vs);
            const ZrGpuVertex base = f->vertices[first];
            f->vertices.resize(first);
            for (int j = 0; j + 1 < ny; j++)
                for (int i = 0; i + 1 < nx; i++) {
                    const int ci[6] = {i, i + 1, i, i, i + 1, i + 1}, cj[6] = {j, j, j + 1, j + 1, j, j + 1};
                    for (int k = 0; k < 6; k++) {
                        ZrGpuVertex v = base;
                        v.x = xs[ci[k]];
                        v.y = ys[cj[k]];
                        v.u = us[ci[k]];
                        v.v = vs[cj[k]];
                        f->vertices.push_back(v);
                    }
                }
            const uint32_t count = static_cast<uint32_t>(f->vertices.size()) - first;
            emit(f, ZR_TOPOLOGY_TRIANGLES, first, count);
            return;
        }
        ZrGpuVertex *v = f->vertices.data() + first;
        const int xi[6] = {0, 1, 0, 0, 1, 1}, yi[6] = {0, 0, 1, 1, 0, 1};
        for (int i = 0; i < 6; i++) {
            v[i].x = x[xi[i]];
            v[i].y = y[yi[i]];
            v[i].u = s[xi[i]];
            v[i].v = t[yi[i]];
        }
    } else if (const ZrImage *image = f->state.texture.kind == ZR_TEXTURE_IMAGE && !f->state.filter_linear
                                          ? f->state.texture.image
                                          : nullptr) {
        /* At the size of the drawing space a point sampled sprite that gives its pixels one texel
         * each also takes exactly one texel per unit, so that its samples lie on the borders that
         * the device's bias settles: a texture span one texel longer than the sprite otherwise
         * brings its last samples within the bias of the texel after them, a line of the next
         * picture of an atlas along the bottom or the right edge. */
        float x[2] = {a.x / 16.0f, d.x / 16.0f}, y[2] = {a.y / 16.0f, d.y / 16.0f};
        float s[2] = {a.s, d.s}, t[2] = {a.t, d.t};
        float held[2] = {NAN, NAN};
        unit_texels(a.x, d.x, a.s, d.s, image->width, false, zr_gpu_tie_bias(tw, sw), tw, sw, x, s, held);
        unit_texels(a.y, d.y, a.t, d.t, image->height, false, zr_gpu_tie_bias(th, sh), th, sh, y, t, held);
        ZrGpuVertex *v = f->vertices.data() + first;
        const int xi[6] = {0, 1, 0, 0, 1, 1}, yi[6] = {0, 0, 1, 1, 0, 1};
        for (int i = 0; i < 6; i++) {
            v[i].x = x[xi[i]];
            v[i].y = y[yi[i]];
            v[i].u = s[xi[i]];
            v[i].v = t[yi[i]];
        }
    }
    emit(f, ZR_TOPOLOGY_TRIANGLES, first, 6);
}

void zr_2d_triangles(ZrFrame *f, const Zr2dVertex *vertices, int count) {
    note_state(f);
    count -= count % 3;
    if (count <= 0)
        return;
    vertices = placed(f, vertices, count, f->placed_scratch);
    emit(f, ZR_TOPOLOGY_TRIANGLES, add_vertices(f, vertices, static_cast<size_t>(count)), static_cast<uint32_t>(count));
}

void zr_2d_indexed(ZrFrame *f, const Zr2dVertex *vertices, int vertex_count, const uint32_t *indices, int index_count) {
    note_state(f);
    vertices = placed(f, vertices, vertex_count, f->placed_scratch);
    indexed_draw(f, vertices, vertex_count, indices, index_count);
}

namespace {

void indexed_draw(ZrFrame *f, const Zr2dVertex *vertices, int vertex_count, const uint32_t *indices, int index_count,
                  const float *xyz, const ZrGpuSurface *surface, const Zr2dVertex *second) {
    index_count -= index_count % 3;
    if (index_count <= 0 || vertex_count <= 0)
        return;
    /* Only the vertices from the lowest index to the highest are taken. */
    uint32_t low = indices[0], high = indices[0];
    for (int i = 1; i < index_count; i++) {
        low = std::min(low, indices[i]);
        high = std::max(high, indices[i]);
    }
    if (high >= static_cast<uint32_t>(vertex_count))
        return;
    const uint32_t first_vertex = add_vertices(f, vertices + low, high - low + 1);
    area_scale(f, first_vertex, high - low + 1);
    if (xyz) {
        ZrGpuVertex *v = f->vertices.data() + first_vertex;
        for (uint32_t i = 0; i <= high - low; i++) {
            v[i].x = xyz[(low + i) * 3];
            v[i].y = xyz[(low + i) * 3 + 1];
            v[i].z = xyz[(low + i) * 3 + 2];
        }
    }
    if (f->emit_scene) {
        /* A scene draw keeps what the extra outputs know of its vertices, and sends it to the
         * device. A draw without writes zeros to the outputs. */
        const uint32_t count = high - low + 1;
        ZrGpuSurface *m = nullptr;
        if (surface) {
            f->surface.resize(f->vertices.size());
            m = f->surface.data() + first_vertex;
            std::memcpy(m, surface + low, sizeof(ZrGpuSurface) * count);
            std::pair<uint32_t, uint32_t> *last = f->surface_ranges.empty() ? nullptr : &f->surface_ranges.back();
            if (last && last->first + last->second == first_vertex)
                last->second += count;
            else
                f->surface_ranges.emplace_back(first_vertex, count);
        }
        f->emit_surface = surface != nullptr;
        /* The second-layer vertices of a draw with a second layer, at the places of its vertices. */
        if (second && f->second_on) {
            f->seconds.resize(f->vertices.size());
            ZrGpuVertex *s = f->seconds.data() + first_vertex;
            for (uint32_t i = 0; i < count; i++)
                s[i] = convert(second[low + i]);
            std::pair<uint32_t, uint32_t> *last = f->second_ranges.empty() ? nullptr : &f->second_ranges.back();
            if (last && last->first + last->second == first_vertex)
                last->second += count;
            else
                f->second_ranges.emplace_back(first_vertex, count);
        }
        /* The offset of the frame moves the vertices after the cut to sixteenths, and their
         * positions of the frame before with them, so that the motion leaves it out. Only an offset
         * other than 0 is added: adding 0 would turn -0 into 0. The silhouette draws into an
         * auxiliary target and keeps its place. */
        if ((f->jitter_space[0] != 0.0f || f->jitter_space[1] != 0.0f) && f->scene_family != ZR_FAMILY_TEX_ENV) {
            ZrGpuVertex *v = f->vertices.data() + first_vertex;
            for (uint32_t i = 0; i < count; i++) {
                if (v[i].q != 0.0f) {
                    v[i].x += f->jitter_space[0];
                    v[i].y += f->jitter_space[1];
                }
                if (m && m[i].previous.q > 0.0f) {
                    m[i].previous.x += f->jitter_space[0];
                    m[i].previous.y += f->jitter_space[1];
                }
            }
        }
    }
    const size_t first = f->indices.size();
    f->indices.resize(first + static_cast<size_t>(index_count));
    uint32_t *out = f->indices.data() + first;
    for (int i = 0; i < index_count; i++)
        out[i] = indices[i] - low + first_vertex;
    emit(f, ZR_TOPOLOGY_TRIANGLES, static_cast<uint32_t>(first), static_cast<uint32_t>(index_count), true, first_vertex,
         high - low + 1);
    f->emit_surface = false;
}

} // namespace

zr_vstage::Context *zr_frame_vstage_context(ZrContext *c) {
    return c->vstage;
}

std::atomic<int> &zr_context_lighting(ZrContext *c) {
    return c->lighting;
}

zr_shadow::Frame *zr_frame_shadow(ZrFrame *f) {
    if (!f->shadow) {
        ZrContext *c = f->context;
        {
            std::lock_guard<std::mutex> lock(c->spare_mutex);
            f->shadow = c->shadow_spare;
            c->shadow_spare = nullptr;
        }
        if (!f->shadow)
            f->shadow = new zr_shadow::Frame();
    }
    return f->shadow;
}

zr_shadow::Arena &zr_context_shadow_arena(ZrContext *c) {
    return c->shadow_arena;
}

std::atomic<int> &zr_context_shadows(ZrContext *c) {
    return c->shadows;
}

std::atomic<int> &zr_context_shadow_size(ZrContext *c) {
    return c->shadow_size;
}

std::atomic<float> &zr_context_shadow_strength(ZrContext *c) {
    return c->shadow_strength;
}

std::atomic<float> &zr_context_shadow_softness(ZrContext *c) {
    return c->shadow_softness;
}

std::atomic<float> &zr_context_shadow_scale(ZrContext *c) {
    return c->shadow_scale;
}
zr_vstage::Frame *zr_frame_vstage(ZrFrame *f) {
    if (!f->vstage) {
        ZrContext *c = f->context;
        {
            std::lock_guard<std::mutex> lock(c->spare_mutex);
            if (!c->vstage_spare.empty()) {
                f->vstage = c->vstage_spare.back();
                c->vstage_spare.pop_back();
            }
        }
        if (!f->vstage)
            f->vstage = new zr_vstage::Frame();
        f->vstage->no_snap = zr_frame_unsnapped(f);
        f->vstage->jitter[0] = f->jitter_space[0];
        f->vstage->jitter[1] = f->jitter_space[1];
    }
    return f->vstage;
}

void zr_frame_scene_state(ZrFrame *f, const ZrState *state) {
    zr_2d_set_state(f, state);
    f->scene_state = true;
}

namespace {

/* Whether a ZR_BLEND_NORMAL first strip has pixel alpha identically 128 (factor 1.0) on every
 * pixel, so its blend (Cs - Cd) * 1.0 + Cd is identically Cs (opaque). */
bool first_normal_is_opaque(const ZrState &state, int vertex_low, int vertex_high) {
    if (state.blend != ZR_BLEND_NORMAL || vertex_low > vertex_high)
        return false;
    double low = vertex_low, high = vertex_high;
    if (state.texture.kind != ZR_TEXTURE_NONE && state.texture_alpha) {
        if (state.texture.kind != ZR_TEXTURE_IMAGE || !state.texture.image)
            return false;
        const uint32_t range = state.texture.image->alpha_range.load(std::memory_order_relaxed);
        const double texel_low = range & 0xFF, texel_high = (range >> 8) & 0xFF;
        if (texel_low > texel_high)
            return false;
        switch (state.texture_function) {
        case ZR_TFX_MODULATE:
            low = std::min(texel_low * low / 128.0, 255.0);
            high = std::min(texel_high * high / 128.0, 255.0);
            break;
        case ZR_TFX_HIGHLIGHT:
            low = std::min(texel_low + low, 255.0);
            high = std::min(texel_high + high, 255.0);
            break;
        default:
            low = texel_low;
            high = texel_high;
            break;
        }
    }
    return low >= 128.0 && high <= 128.0;
}

/* Whether a second draw of the state second over the triangles of a draw of first, right after it,
 * gives what one draw of first with second as its second layer gives (ZrGpuPipelineDesc.second).
 * Two forms fit:
 *   1. Opaque first (ZR_BLEND_NONE, or ZR_BLEND_NORMAL proven alpha == 128), writing depth
 *      (without alpha test, or alpha test with ZR_AFAIL_KEEP), and a second strip that blends
 *      over it (additive, normal or fixed) with GEQUAL depth and no depth write.
 *   2. Additive first without depth write or alpha test (ZR_BLEND_ADD / ZR_BLEND_FIXED_ADD) and an
 *      additive second strip with the same depth test and no depth write: addition over the target
 *      is associative and commutative, so min(min(Cd + S1, 1) + S2, 1) == min(Cd + min(S1 + S2, 1), 1).
 * In both forms the second tests the mask as the first did on a mask the first left as it was, has
 * a texture of its own that is an image or none, and has one draw that reaches pixels
 * (zr_frame_scene_second), whose mask write the layered draw takes. */
bool second_fits(const ZrState &first, const ZrState &second, int first_low, int first_high) {
    const bool same_mask = second.mask_test == first.mask_test && first.mask_write == ZR_MASK_KEEP;
    const bool same_scissor =
        second.scissor_enable == first.scissor_enable &&
        (!first.scissor_enable || std::memcmp(second.scissor, first.scissor, sizeof(first.scissor)) == 0);
    const bool no_luma = (first.luma_weights[0] | first.luma_weights[1] | first.luma_weights[2] |
                          second.luma_weights[0] | second.luma_weights[1] | second.luma_weights[2]) == 0;
    const bool second_common = !second.depth_write &&
                               (second.alpha_test == ZR_ATEST_ALWAYS || second.alpha_fail == ZR_AFAIL_KEEP) &&
                               second.alpha_test != ZR_ATEST_NEVER && (second.color_mask & ZR_WRITE_RGB) &&
                               (second.texture.kind == ZR_TEXTURE_NONE || second.texture.kind == ZR_TEXTURE_IMAGE);
    if (!same_mask || !same_scissor || !no_luma || !second_common || second.anchor != first.anchor ||
        first.mask_write == ZR_MASK_FROM_ALPHA || !(first.color_mask & ZR_WRITE_RGB))
        return false;
    const bool opaque_blend =
        first.blend == ZR_BLEND_NONE ||
        ((!(second.color_mask & ZR_WRITE_A) || (first.color_mask & ZR_WRITE_A)) &&
         first_normal_is_opaque(first, first_low, first_high));
    const bool first_opaque = opaque_blend && first.depth_write &&
                              (first.depth_test == ZR_DEPTH_GEQUAL || first.depth_test == ZR_DEPTH_GREATER) &&
                              (first.alpha_test == ZR_ATEST_ALWAYS ||
                               (first.alpha_test != ZR_ATEST_NEVER && first.alpha_fail == ZR_AFAIL_KEEP));
    const bool second_blends = (second.blend == ZR_BLEND_FIXED_ADD || second.blend == ZR_BLEND_ADD ||
                                second.blend == ZR_BLEND_NORMAL || second.blend == ZR_BLEND_FIXED) &&
                               second.depth_test == ZR_DEPTH_GEQUAL;
    if (first_opaque && second_blends)
        return true;
    const bool first_add = (first.blend == ZR_BLEND_ADD || first.blend == ZR_BLEND_FIXED_ADD) && !first.depth_write &&
                           first.alpha_test == ZR_ATEST_ALWAYS;
    const bool second_add = (second.blend == ZR_BLEND_FIXED_ADD || second.blend == ZR_BLEND_ADD) &&
                            second.depth_test == first.depth_test &&
                            (!(second.color_mask & ZR_WRITE_A) || (first.color_mask & ZR_WRITE_A));
    return first_add && second_add;
}

} // namespace

bool zr_frame_blend_above_one(const ZrFrame *f, const ZrState *state, int alpha_low, int alpha_high) {
    (void)f;
    (void)alpha_low;
    const BlendMap &blend = kBlend[state->blend < ZR_BLEND_COUNT ? state->blend : 0];
    if (!blend.enable || blend.premultiply != ZR_PREMULTIPLY_NONE || blend.a == blend.b ||
        !(state->color_mask & ZR_WRITE_RGB))
        return false;
    if (blend.c == ZR_SEL_FIX)
        return state->fixed_alpha > 128;
    if (blend.c != ZR_SEL_AS)
        return false;
    /* The highest alpha a pixel can take after the texture function, as the device judges it. */
    double high = alpha_high;
    if (state->texture.kind != ZR_TEXTURE_NONE && state->texture_alpha) {
        double texel = 255;
        if (state->texture.kind == ZR_TEXTURE_IMAGE && state->texture.image) {
            const uint32_t range = state->texture.image->alpha_range.load(std::memory_order_relaxed);
            texel = (range & 0xFF) > ((range >> 8) & 0xFF) ? 0 : (range >> 8) & 0xFF;
        } else if (state->texture.kind != ZR_TEXTURE_IMAGE) {
            texel = 128; /* a target holds alpha up to 128 */
        }
        switch (state->texture_function) {
        case ZR_TFX_MODULATE: high = std::min(texel * high / 128.0, 255.0); break;
        case ZR_TFX_HIGHLIGHT: high = std::min(texel + high, 255.0); break;
        default: high = texel; break;
        }
    }
    return high > 128.25;
}

bool zr_frame_scene_second(ZrFrame *f, const ZrState *second, uint32_t lighting, int alpha_low, int alpha_high,
                           int first_low, int first_high) {
    f->second_on = false;
    if (!second)
        return false;
    /* A second strip that writes no color, no depth, and no mask changes nothing: report it handled
     * without turning on the second-layer shader path so the caller skips the no-op draw and can
     * continue batching the first strip (e.g. depth-only prepasses). */
    if (f->views_level != zr_views::kFrame && f->keep_command < 0 && second->color_mask == 0 && !second->depth_write &&
        second->mask_write == ZR_MASK_KEEP)
        return true;
    /* While the debug views keep the frame, which name every draw, or draws are kept for later
     * frames, the second layer is a draw of its own. The record of a lit second layer needs a lit
     * first layer. */
    if (!f->context->second_layers || f->views_level == zr_views::kFrame || f->keep_command >= 0 || !f->given_valid ||
        !second_fits(f->given_state, *second, first_low, first_high) || (lighting && !f->scene_lighting))
        return false;
    /* If the first strip is alpha-tested and could discard any pixel of this run, leave the
     * second strip as a draw of its own so discarded first-strip pixels do not drop the second. */
    if (f->given_state.alpha_test != ZR_ATEST_ALWAYS) {
        if (f->variants_topology != ZR_TOPOLOGY_TRIANGLES) {
            expand_state(f->state, ZR_TOPOLOGY_TRIANGLES, f->variants);
            f->variants_topology = ZR_TOPOLOGY_TRIANGLES;
        }
        if (f->variants.size() != 1 ||
            alpha_outcome(f->state, f->variants[0], first_low, first_high) != kAlphaAllPass)
            return false;
    }
    /* The second strip's draws that can reach a pixel: one, whose mask write (a mask taken from the
     * alpha, which the alpha range decides for every pixel) the layered draw takes. The draws of the
     * state of the run before are known already. */
    if (!f->second_variants_valid || !same_bytes(f->second_variants_state, *second)) {
        expand_state(*second, ZR_TOPOLOGY_TRIANGLES, f->second_variants);
        f->second_variants_state = *second;
        f->second_variants_valid = true;
    }
    const Variant *drawn = nullptr;
    for (const Variant &v : f->second_variants) {
        if (v.params.alpha_test != ZR_ATEST_ALWAYS && draws_nothing(*second, v, alpha_low, alpha_high))
            continue;
        if (drawn)
            return false;
        drawn = &v;
    }
    if (!drawn)
        return false;
    f->second_on = true;
    f->second_state = *second;
    f->second_variant = *drawn;
    /* A draw for the pixels that fail a test, whose other draw draws nothing, takes every pixel. */
    if (drawn->params.alpha_test_invert)
        f->second_variant.params.alpha_test = ZR_ATEST_ALWAYS;
    f->second_lighting = lighting <= f->lighting.size() ? lighting : 0;
    return true;
}

void zr_context_set_jitter(ZrContext *c, float x, float y) {
    c->jitter[0] = x;
    c->jitter[1] = y;
}

void zr_frame_jitter(const ZrFrame *f, float out[2]) {
    out[0] = f->jitter[0];
    out[1] = f->jitter[1];
}

bool zr_frame_unsnapped(const ZrFrame *f) {
    return f->width != f->space_width || f->height != ZR_GAME_HEIGHT;
}

void zr_frame_scene_indexed(ZrFrame *f, const Zr2dVertex *vertices, int vertex_count, const uint32_t *indices,
                            int index_count, const float *xyz, const ZrGpuSurface *surface, const Zr2dVertex *second) {
    f->emit_scene = true;
    indexed_draw(f, vertices, vertex_count, indices, index_count, xyz, surface, second);
    f->emit_scene = false;
}

int zr_frame_card_draw(ZrFrame *f, uint32_t first_index, uint32_t count, bool second, int64_t delta, int alpha_low,
                       int alpha_high) {
    if (count == 0)
        return 0;
    f->emit_scene = true;
    const int left_out =
        emit(f, ZR_TOPOLOGY_TRIANGLES, first_index, count, true, 0, 0, true, second, delta, alpha_low, alpha_high);
    f->emit_scene = false;
    return left_out;
}

bool zr_frame_card_continue(ZrFrame *f, uint32_t first_index, uint32_t count) {
    if (f->card_tail == 0 || f->card_tail != f->commands.size() ||
        static_cast<int64_t>(f->commands.size()) == f->keep_command)
        return false;
    Cmd &last = f->commands.back();
    if (last.type != CmdType::Draw || !last.card || last.card_second || last.first + last.count != first_index)
        return false;
    last.count += count;
    return true;
}

void zr_frame_convert(const Zr2dVertex *v, ZrGpuVertex *out) {
    *out = convert(*v);
}

void zr_2d_strip(ZrFrame *f, const Zr2dVertex *vertices, int count) {
    note_state(f);
    if (count < 3)
        return;
    vertices = placed(f, vertices, count, f->placed_scratch);
    uint32_t first = static_cast<uint32_t>(f->vertices.size());
    for (int i = 0; i + 2 < count; i++)
        for (int k = 0; k < 3; k++)
            f->vertices.push_back(convert(vertices[i + k]));
    emit(f, ZR_TOPOLOGY_TRIANGLES, first, static_cast<uint32_t>((count - 2) * 3));
}

bool zr_frame_wants_motion(const ZrFrame *f) {
    return f && (f->outputs_wanted & (1 << ZR_GPU_OUTPUT_MOTION)) != 0;
}

void zr_frame_effect_draw(ZrFrame *f, ZrEffectShape shape, const Zr2dVertex *vertices, const ZrGpuMotion *previous,
                          int count) {
    const size_t first = f->vertices.size();
    f->emit_world_effect = true;
    switch (shape) {
    case ZrEffectShape::Triangles: zr_2d_triangles(f, vertices, count); break;
    case ZrEffectShape::Strip: zr_2d_strip(f, vertices, count); break;
    case ZrEffectShape::Lines: zr_2d_lines(f, vertices, count); break;
    }
    f->emit_world_effect = false;
    if (!previous || !zr_frame_wants_motion(f))
        return;
    const size_t added = f->vertices.size() - first;
    if (added == 0)
        return;
    /* The vertex each device vertex came from: a strip gives each triangle's three in turn, lines
     * at another size than the drawing space a band of six per line (zr_2d_lines). */
    f->surface.resize(f->vertices.size());
    ZrGpuSurface *m = f->surface.data() + first;
    const bool band = shape == ZrEffectShape::Lines && added != static_cast<size_t>(count - count % 2);
    static const int kBand[6] = {0, 1, 0, 0, 1, 1};
    for (size_t k = 0; k < added; k++) {
        size_t from = k;
        if (shape == ZrEffectShape::Strip)
            from = k / 3 + k % 3;
        else if (band)
            from = k / 6 * 2 + static_cast<size_t>(kBand[k % 6]);
        m[k] = ZrGpuSurface{};
        m[k].previous = previous[from];
    }
}

const ZrGpuSurface *zr_frame_surface(ZrFrame *f, size_t *count) {
    *count = f->surface.size();
    return f->surface.data();
}

void zr_2d_fan(ZrFrame *f, const Zr2dVertex *vertices, int count) {
    note_state(f);
    if (count < 3)
        return;
    vertices = placed(f, vertices, count, f->placed_scratch);
    uint32_t first = static_cast<uint32_t>(f->vertices.size());
    for (int i = 1; i + 1 < count; i++) {
        f->vertices.push_back(convert(vertices[0]));
        f->vertices.push_back(convert(vertices[i]));
        f->vertices.push_back(convert(vertices[i + 1]));
    }
    emit(f, ZR_TOPOLOGY_TRIANGLES, first, static_cast<uint32_t>((count - 2) * 3));
}

void zr_2d_lines(ZrFrame *f, const Zr2dVertex *vertices, int count) {
    note_state(f);
    count -= count % 2;
    if (count <= 0)
        return;
    vertices = placed(f, vertices, count, f->placed_scratch);
    uint32_t first = static_cast<uint32_t>(f->vertices.size());
    int tw, th, sw, sh;
    pass_sizes(f, &tw, &th, &sw, &sh);
    if (tw == sw && th == sh) {
        for (int i = 0; i < count; i++)
            f->vertices.push_back(convert(vertices[i]));
        emit(f, ZR_TOPOLOGY_LINES, first, static_cast<uint32_t>(count));
        return;
    }
    /* A line of the original is one pixel of the picture wide, a pixel in every step along its
     * longer direction. A target of another size draws it as that band: a quad one unit of the
     * drawing space across the line's longer direction, centred on it, so that it keeps its width
     * on screen at any resolution (the device's own lines would be one target pixel wide). A
     * target smaller than its space gives the band one target pixel, so that no line falls
     * between its samples. */
    const float half_x = std::max(0.5f, 0.5f * static_cast<float>(sw) / static_cast<float>(tw));
    const float half_y = std::max(0.5f, 0.5f * static_cast<float>(sh) / static_cast<float>(th));
    for (int i = 0; i < count; i += 2) {
        const ZrGpuVertex p0 = convert(vertices[i]), p1 = convert(vertices[i + 1]);
        const bool across_y = std::fabs(p1.x - p0.x) >= std::fabs(p1.y - p0.y);
        const float ox = across_y ? 0.0f : half_x, oy = across_y ? half_y : 0.0f;
        ZrGpuVertex q[4] = {p0, p1, p0, p1};
        q[0].x -= ox;
        q[0].y -= oy;
        q[1].x -= ox;
        q[1].y -= oy;
        q[2].x += ox;
        q[2].y += oy;
        q[3].x += ox;
        q[3].y += oy;
        const ZrGpuVertex tri[6] = {q[0], q[1], q[2], q[2], q[1], q[3]};
        f->vertices.insert(f->vertices.end(), tri, tri + 6);
    }
    emit(f, ZR_TOPOLOGY_TRIANGLES, first, static_cast<uint32_t>(count / 2 * 6));
}

namespace {

void target_capture(ZrFrame *f, int slot, bool frame_only, const float *area = nullptr) {
    /* A page's own slot holds what is drawn into it already. */
    if (slot < 0 || slot >= ZR_CAPTURE_SLOTS || (f->page_open && slot == f->page_slot))
        return;
    Cmd cmd;
    cmd.type = CmdType::Capture;
    cmd.slot = slot;
    cmd.layer = f->layer;
    cmd.page = f->page_open;
    cmd.frame_only = frame_only;
    if (area) {
        cmd.partial = true;
        std::copy(area, area + 4, cmd.area);
    }
    f->commands.push_back(cmd);
}

} // namespace

void zr_target_capture_area(ZrFrame *f, int slot, float x0, float y0, float x1, float y1) {
    const float left = static_cast<float>(zr_frame_picture_extend(f));
    const float area[4] = {x0 + left, y0, x1 + left, y1};
    target_capture(f, slot, true, area);
}

void zr_target_capture(ZrFrame *f, int slot) {
    target_capture(f, slot, false);
}

void zr_target_capture_for_frame(ZrFrame *f, int slot) {
    target_capture(f, slot, true);
}

void zr_target_page_begin(ZrFrame *f, int slot) {
    if (!f || slot < 0 || slot >= ZR_CAPTURE_SLOTS || f->aux_open ||
        (f->page_open && slot == f->page_slot && !f->page_native))
        return;
    f->page_open = true;
    f->page_slot = slot;
    f->page_native = false;
    Cmd cmd;
    cmd.type = CmdType::PageBegin;
    cmd.slot = slot;
    cmd.page = true;
    f->commands.push_back(cmd);
}

void zr_target_page_begin_native(ZrFrame *f, int slot) {
    if (!f || slot < 0 || slot >= ZR_CAPTURE_SLOTS || f->aux_open ||
        (f->page_open && slot == f->page_slot && f->page_native))
        return;
    f->page_open = true;
    f->page_slot = slot;
    f->page_native = true;
    Cmd cmd;
    cmd.type = CmdType::PageBegin;
    cmd.slot = slot;
    cmd.page = true;
    cmd.page_native = true;
    f->commands.push_back(cmd);
}

void zr_target_page_end(ZrFrame *f) {
    if (!f || !f->page_open)
        return;
    f->page_open = false;
    f->page_slot = -1;
    f->page_native = false;
    Cmd cmd;
    cmd.type = CmdType::PageEnd;
    f->commands.push_back(cmd);
}

void zr_target_downsample(ZrFrame *f, int from_slot, int to_slot) {
    if (!f || from_slot < 0 || from_slot >= ZR_CAPTURE_SLOTS || to_slot < 0 || to_slot >= ZR_CAPTURE_SLOTS ||
        from_slot == to_slot || f->aux_open || (f->page_open && to_slot == f->page_slot))
        return;
    Cmd cmd;
    cmd.type = CmdType::Downsample;
    cmd.from_slot = from_slot;
    cmd.slot = to_slot;
    cmd.page = f->page_open;
    f->commands.push_back(cmd);
}

int zr_target_pixel(double position, int space_size, int target_size) {
    if (space_size <= 0 || target_size <= 0)
        return 0;
    const double k = std::floor(position * target_size / space_size + 0.5);
    return static_cast<int>(std::clamp(k, 0.0, static_cast<double>(target_size - 1)));
}

int zr_target_read(ZrContext *c, int x, int y, int width, int height, void *rgba_out) {
    zr_context_finish(c);
    ZrGpuTexture *target = c->targets[c->current_target];
    const int tw = c->target_width, th = c->target_height;
    const int space = c->space_width;
    if (tw == space && th == ZR_GAME_HEIGHT) {
        if (!c->picture_state && zr_gpu_texture_format(target) != ZR_GPU_FORMAT_RGBA8)
            c->picture_state = zr_picture::create();
        return zr_picture::read_rgba8(c->gpu, c->picture_state, target, x, y, width, height, rgba_out);
    }
    /* The game reads its picture in its own units: one target pixel per picture pixel, the one
     * that samples the picture pixel's own point. */
    if (width <= 0 || height <= 0 || x < 0 || y < 0 || x + width > space || y + height > ZR_GAME_HEIGHT)
        return Z_ERROR_RANGE;
    std::vector<int> columns(static_cast<size_t>(width)), rows(static_cast<size_t>(height));
    for (int i = 0; i < width; i++)
        columns[static_cast<size_t>(i)] = zr_target_pixel(x + i, space, tw);
    for (int j = 0; j < height; j++)
        rows[static_cast<size_t>(j)] = zr_target_pixel(y + j, ZR_GAME_HEIGHT, th);
    const int x0 = columns.front(), x1 = columns.back() + 1, y0 = rows.front(), y1 = rows.back() + 1;
    std::vector<uint8_t> part(static_cast<size_t>(x1 - x0) * static_cast<size_t>(y1 - y0) * 4);
    if (!c->picture_state && zr_gpu_texture_format(target) != ZR_GPU_FORMAT_RGBA8)
        c->picture_state = zr_picture::create();
    const int result = zr_picture::read_rgba8(c->gpu, c->picture_state, target, x0, y0, x1 - x0, y1 - y0, part.data());
    if (result != Z_OK)
        return result;
    uint8_t *out = static_cast<uint8_t *>(rgba_out);
    for (int j = 0; j < height; j++)
        for (int i = 0; i < width; i++)
            std::memcpy(out + (static_cast<size_t>(j) * width + i) * 4,
                        part.data() + (static_cast<size_t>(rows[static_cast<size_t>(j)] - y0) * (x1 - x0) +
                                       static_cast<size_t>(columns[static_cast<size_t>(i)] - x0)) *
                                          4,
                        4);
    return Z_OK;
}

namespace {

/* The texture behind a read source, or null. Call with the render thread idle. */
ZrGpuTexture *source_texture(ZrContext *c, int source, int index) {
    switch (source) {
    case ZR_SOURCE_FRAME: return c->targets[c->current_target];
    case ZR_SOURCE_SHOWN: return c->targets[c->shown_target];
    case ZR_SOURCE_CAPTURE: return c->capture_any(index);
    case ZR_SOURCE_AUX: return c->aux_current >= 0 ? c->aux[static_cast<size_t>(c->aux_current)].color : nullptr;
    case ZR_SOURCE_VIEW: return zr_views::view_picture(c->views, c->targets[c->shown_target]);
    default: return nullptr;
    }
}

/* A sprite on the frame's stream that takes its color and depth from the arguments. */
void fx_sprite(ZrFrame *f, int32_t x0, int32_t y0, int32_t x1, int32_t y1, float u0, float v0, float u1, float v1,
               uint32_t z, uint32_t rgba) {
    Zr2dVertex corners[2] = {{x0, y0, z, rgba, u0, v0, 1.0f, 255}, {x1, y1, z, rgba, u1, v1, 1.0f, 255}};
    zr_2d_sprite(f, corners);
}

/* Sets the state a capture is drawn with and returns the state to restore afterwards. */
ZrState fx_capture_state(ZrFrame *f, int slot, const ZrState *state, int anchor = -1) {
    /* The state as its caller gave it: setting it again places its scissor again. */
    ZrState saved = f->given_valid ? f->given_state : f->state;
    ZrState s;
    if (state) {
        s = *state;
    } else {
        zr_state_default(&s);
        s.texture_alpha = 0;
    }
    s.texture.kind = ZR_TEXTURE_CAPTURE;
    s.texture.slot = static_cast<uint8_t>(slot);
    s.texture.image = nullptr;
    if (anchor >= 0)
        s.anchor = static_cast<uint8_t>(anchor);
    zr_2d_set_state(f, &s);
    return saved;
}

} // namespace

ZrGpuTexture *ZrContext::resolved(ZrGpuTexture *texture) {
    if (!texture || (base_width == target_width && base_height == target_height))
        return texture;
    int w = 0, h = 0;
    zr_gpu_texture_size(texture, &w, &h);
    if (w != target_width || h != target_height)
        return texture;
    if (!picture_state)
        picture_state = zr_picture::create();
    ZrGpuTexture *down = zr_picture::area_resolve(gpu, picture_state, texture, base_width, base_height);
    return down ? down : texture;
}

int zr_target_size(ZrContext *c, int source, int index, int *width, int *height) {
    zr_context_finish(c);
    ZrGpuTexture *texture = source_texture(c, source, index);
    if (texture && source != ZR_SOURCE_CAPTURE && source != ZR_SOURCE_AUX &&
        (c->base_width != c->target_width || c->base_height != c->target_height)) {
        int w = 0, h = 0;
        zr_gpu_texture_size(texture, &w, &h);
        if (w == c->target_width && h == c->target_height) {
            *width = c->base_width;
            *height = c->base_height;
            return Z_OK;
        }
    }
    if (!texture)
        return Z_ERROR_RANGE;
    zr_gpu_texture_size(texture, width, height);
    return Z_OK;
}

int zr_target_read_from(ZrContext *c, int source, int index, int x, int y, int width, int height, void *rgba_out) {
    zr_context_finish(c);
    ZrGpuTexture *texture = source_texture(c, source, index);
    /* Supersampling's pictures are read brought down to the size without the factor. */
    if (source != ZR_SOURCE_CAPTURE && source != ZR_SOURCE_AUX)
        texture = c->resolved(texture);
    if (!texture)
        return Z_ERROR_RANGE;
    if (!c->picture_state && zr_gpu_texture_format(texture) != ZR_GPU_FORMAT_RGBA8)
        c->picture_state = zr_picture::create();
    return zr_picture::read_rgba8(c->gpu, c->picture_state, texture, x, y, width, height, rgba_out);
}

int zr_target_read_area(ZrContext *c, int source, const float rect[4], int width, int height, void *rgba_out) {
    if (!c || !rect || !rgba_out || (source != ZR_SOURCE_FRAME && source != ZR_SOURCE_SHOWN) || width <= 0 ||
        height <= 0 || width > 4096 || height > 4096)
        return Z_ERROR_RANGE;
    zr_context_finish(c);
    ZrGpuTexture *texture = source_texture(c, source, 0);
    if (!texture)
        return Z_ERROR_RANGE;
    int w = 0, h = 0;
    zr_gpu_texture_size(texture, &w, &h);
    /* The rectangle is in the pixels of the picture without supersampling's factor. */
    double fx = 1.0, fy = 1.0;
    if ((c->base_width != c->target_width || c->base_height != c->target_height) && w == c->target_width &&
        h == c->target_height) {
        fx = static_cast<double>(w) / c->base_width;
        fy = static_cast<double>(h) / c->base_height;
    }
    const float part[4] = {static_cast<float>(rect[0] * fx), static_cast<float>(rect[1] * fy),
                           static_cast<float>(rect[2] * fx), static_cast<float>(rect[3] * fy)};
    if (!(part[0] >= 0.0f && part[1] >= 0.0f && part[2] <= static_cast<float>(w) && part[3] <= static_cast<float>(h) &&
          part[2] - part[0] >= static_cast<float>(width) && part[3] - part[1] >= static_cast<float>(height)))
        return Z_ERROR_RANGE;
    if (!c->picture_state)
        c->picture_state = zr_picture::create();
    ZrGpuTexture *down = zr_picture::area_reduce(c->gpu, c->picture_state, texture, part, width, height);
    if (!down)
        return Z_ERROR_UNSUPPORTED;
    return zr_gpu_read(c->gpu, down, 0, 0, width, height, rgba_out);
}

int zr_context_outputs_ask(ZrContext *c, int kinds) {
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
        if (kinds & (1 << k))
            c->output_requests[k].fetch_add(1, std::memory_order_relaxed);
    return std::max(c->output_supported, 0);
}

void zr_context_outputs_ask_internal(ZrContext *c, int kinds) {
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
        if (kinds & (1 << k)) {
            c->internal_output_requests[k].fetch_add(1, std::memory_order_relaxed);
            c->output_requests[k].fetch_add(1, std::memory_order_relaxed);
        }
}

void zr_context_outputs_release_internal(ZrContext *c, int kinds) {
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++) {
        if (!(kinds & (1 << k)))
            continue;
        uint32_t count = c->output_requests[k].load(std::memory_order_relaxed);
        while (count > 0 && !c->output_requests[k].compare_exchange_weak(count, count - 1, std::memory_order_relaxed)) {
        }
        uint32_t icount = c->internal_output_requests[k].load(std::memory_order_relaxed);
        while (icount > 0 &&
               !c->internal_output_requests[k].compare_exchange_weak(icount, icount - 1, std::memory_order_relaxed)) {
        }
    }
}

void zr_context_set_picture_options(ZrContext *c, const ZrPictureOptions *options) {
    if (!c || !options)
        return;
    /* The outputs the options read: the base color, whose alpha tells the class of a surface (the
     * occlusion and depth of field) and whose color takes the light of the glowing parts. */
    int wanted =
        (options->occlusion || options->glow || options->dof != ZR_DOF_OFF) ? 1 << ZR_GPU_OUTPUT_BASE_COLOR : 0;
    /* TAA follows the surfaces by the motion output. */
    if (options->antialiasing == ZR_ANTIALIASING_TAA)
        wanted |= 1 << ZR_GPU_OUTPUT_MOTION;
    /* The bounce light finds the lit surfaces and their colour by the base color and turns their light
     * by the normal. */
    if (options->bounce)
        wanted |= (1 << ZR_GPU_OUTPUT_BASE_COLOR) | (1 << ZR_GPU_OUTPUT_NORMAL);
    if (options->materials == ZR_MATERIALS_PBR && c->lighting_supported.load(std::memory_order_relaxed) < 0) {
        zr_context_finish(c);
        c->lighting_supported.store(zr_gpu_lighting_supported(c->gpu) ? 1 : 0, std::memory_order_relaxed);
    }
    const bool pbr_lit =
        options->materials == ZR_MATERIALS_PBR && c->lighting_supported.load(std::memory_order_relaxed) == 1;
    if (options->materials == ZR_MATERIALS_PBR && !pbr_lit) {
        static bool pbr_warned = false;
        if (!pbr_warned) {
            pbr_warned = true;
            zlog_write(log_channel(), ZLOG_WARN,
                       "PBR materials require per-pixel lighting, falling back to classic materials");
        }
    }
    int before;
    {
        std::lock_guard<std::mutex> lock(c->picture_mutex);
        c->picture = *options;
        before = c->picture_outputs;
        c->picture_outputs = wanted;
    }
    c->pbr_lighting.store(pbr_lit, std::memory_order_relaxed);
    c->present_dither.store(options->dither != 0, std::memory_order_relaxed);
    c->present_fmv_filter.store(
        std::clamp(options->fmv_filter, static_cast<int>(ZR_FMV_FILTER_ORIGINAL),
                   static_cast<int>(ZR_FMV_FILTER_COUNT - 1)),
        std::memory_order_relaxed);
    if (wanted != before) {
        zr_context_outputs_ask_internal(c, wanted);
        zr_context_outputs_release_internal(c, before);
    }
}

namespace {

/* The callback of zr_context_warm_draw_programs / zr_context_warm_programs and the float
 * environment of its caller, in which the callback runs. */
struct WarmBetween {
    bool (*between)(void *user) = nullptr;
    ZrWarmProgressFn progress = nullptr;
    void *user = nullptr;
    ZrGpuDevice *gpu = nullptr;
    int draw_before = 0;
    int image_before = 0;
    int total = 0;
    std::fenv_t caller = {};
    bool stopped = false;
};

bool warm_between(void *user) {
    WarmBetween *call = static_cast<WarmBetween *>(user);
    if (call->stopped)
        return false;
    std::fenv_t mode;
    std::fegetenv(&mode);
    std::fesetenv(&call->caller);
    bool go_on = true;
    if (call->progress) {
        const int done = (zr_gpu_program_count(call->gpu) - call->draw_before) +
                         (zr_gpu_image_program_count(call->gpu) - call->image_before);
        if (done > call->total)
            call->total = done;
        go_on = call->progress(done, call->total, call->user);
    } else if (call->between) {
        go_on = call->between(call->user);
    }
    std::fesetenv(&mode);
    if (!go_on)
        call->stopped = true;
    return go_on;
}

int warm_context_programs(ZrContext *c, bool reflections, bool glow, bool (*between)(void *user),
                          ZrWarmProgressFn progress, void *user) {
    if (!c || !zr_gpu_warm_up_pays(c->gpu))
        return 0;
    zr_context_finish(c);
    ZrPictureOptions picture;
    {
        std::lock_guard<std::mutex> lock(c->picture_mutex);
        picture = c->picture;
    }
    const int supported = std::max(c->output_supported, 0);
    int wanted = 0;
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++)
        if (c->output_requests[k].load(std::memory_order_relaxed) > 0)
            wanted |= 1 << k;
    /* The glow asks for the base color, and a pass draws it for the glow only in a frame that has
     * a glowing part (zr_frame_glow), which the frames of a game that does not ask for the glow
     * never have: without another reader of that output, theirs is the set without it. */
    const bool external_base_color =
        c->output_requests[ZR_GPU_OUTPUT_BASE_COLOR].load(std::memory_order_relaxed) >
        c->internal_output_requests[ZR_GPU_OUTPUT_BASE_COLOR].load(std::memory_order_relaxed);
    const bool always_base_color =
        picture.occlusion || picture.bounce || picture.dof != ZR_DOF_OFF || external_base_color;
    const bool glow_active = picture.glow && glow;
    const bool base_color_read = always_base_color || glow_active;
    if (!base_color_read)
        wanted &= ~(1 << ZR_GPU_OUTPUT_BASE_COLOR);
    ZrGpuWarmDesc warm = {};
    ZrGpuTexture *target = c->targets[c->current_target] ? c->targets[c->current_target] : c->targets[0];
    const int target_fmt = (!target || zr_gpu_texture_format(target) == ZR_GPU_FORMAT_RGBA16F) ? ZR_GPU_FORMAT_RGBA16F
                                                                                              : ZR_GPU_FORMAT_RGBA8;
    const bool shadows_dynamic = c->shadows.load(std::memory_order_relaxed) == ZR_SHADOWS_DYNAMIC;
    warm.color_format = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    /* Lit draws: those lit per pixel, and with the dynamic shadows the receivers of the shadows,
     * which are shaded per pixel under either lighting. */
    warm.lighting =
        c->lighting.load(std::memory_order_relaxed) == ZR_LIGHTING_PIXEL || shadows_dynamic ? 1 : 0;
    warm.second = c->second_layers ? 1 : 0;
    warm.dither = picture.dither && (scene_dither() || warm.color_format == 0) ? 1 : 0;
    /* The occlusion reads the base color output; the soft particles need no setting. */
    warm.occlude = picture.occlusion && (supported & (1 << ZR_GPU_OUTPUT_BASE_COLOR)) ? 1 : 0;
    warm.soft_particle = 1;
    warm.no_depth_first = depth_first_pays() ? 0 : 1;
    /* The reachable output sets of the scene's passes (execute): full scene outputs, with and
     * without reflections, without contact shadows (for scenes/battles with no shadow cascades),
     * without base color when glow is its only reader, and the post-scene base-color-only pass
     * before the frame's last glow. */
    auto add_output_set = [&](int mask) {
        const uint8_t s = static_cast<uint8_t>(mask & supported);
        if (s == 0)
            return;
        for (int i = 0; i < warm.output_set_count; i++)
            if (warm.output_sets[i] == s)
                return;
        if (warm.output_set_count < ZR_GPU_WARM_OUTPUT_SETS)
            warm.output_sets[warm.output_set_count++] = s;
    };
    const int reflecting = (1 << ZR_GPU_OUTPUT_REFLECT) | (1 << ZR_GPU_OUTPUT_NORMAL);
    const bool reflect_active = picture.reflections && reflections && (supported & reflecting) == reflecting;
    const int base_set = wanted & supported;
    add_output_set(base_set);
    if (reflect_active)
        add_output_set(base_set | reflecting);
    if (base_set & (1 << ZR_GPU_OUTPUT_CONTACT)) {
        const int no_contact = base_set & ~(1 << ZR_GPU_OUTPUT_CONTACT);
        add_output_set(no_contact);
        if (reflect_active)
            add_output_set(no_contact | reflecting);
    }
    if (glow_active) {
        warm.post_output_set = static_cast<uint8_t>((1 << ZR_GPU_OUTPUT_BASE_COLOR) & supported);
        if (!always_base_color) {
            const int no_glow = base_set & ~(1 << ZR_GPU_OUTPUT_BASE_COLOR);
            add_output_set(no_glow);
            if (reflect_active)
                add_output_set(no_glow | reflecting);
            if (no_glow & (1 << ZR_GPU_OUTPUT_CONTACT)) {
                add_output_set(no_glow & ~(1 << ZR_GPU_OUTPUT_CONTACT));
                /* A phone leaves the contact output out of more frames (contact_skips in execute). */
                if (reflect_active && zr_phone_ways())
                    add_output_set((no_glow & ~(1 << ZR_GPU_OUTPUT_CONTACT)) | reflecting);
            }
        }
    }
    /* Estimate total programs ahead of the first build for the progress bar. */
    const bool occ_active = picture.occlusion && (supported & (1 << ZR_GPU_OUTPUT_BASE_COLOR)) != 0;
    const bool area_active = picture.antialiasing == ZR_ANTIALIASING_SSAA || c->target_width > c->space_width ||
                             c->target_height > ZR_GAME_HEIGHT;
    const bool cinema_active =
        target_fmt == ZR_GPU_FORMAT_RGBA16F && (picture.dof != ZR_DOF_OFF || picture.lens_flare != 0);
    const int bounce_kinds = (1 << ZR_GPU_OUTPUT_BASE_COLOR) | (1 << ZR_GPU_OUTPUT_NORMAL);
    const bool bounce_active = picture.bounce && (supported & bounce_kinds) == bounce_kinds;
    const int contact_kinds = (1 << ZR_GPU_OUTPUT_CONTACT) | (1 << ZR_GPU_OUTPUT_ID);
    const bool contact_active = shadows_dynamic && (supported & contact_kinds) != 0;
    const int draw_expected =
        progress ? std::max(0, zr_gpu_warm_draw_program_count(c->gpu, &warm) - zr_gpu_program_count(c->gpu)) : 0;
    int image_expected = 0;
    if (progress) {
        if (occ_active)
            image_expected += zr_picture::occlusion_light() ? 6 : 5;
        if (glow_active)
            image_expected += 8;
        if (picture.antialiasing == ZR_ANTIALIASING_SMAA)
            image_expected += 3;
        else if (picture.antialiasing == ZR_ANTIALIASING_TAA)
            image_expected += 2;
        if (picture.tone_mapping != ZR_TONE_MAPPING_CLASSIC)
            image_expected += 1;
        if (area_active)
            image_expected += 1;
        image_expected += (target_fmt != ZR_GPU_FORMAT_RGBA8 ? 5 : 4); /* helpers */
        if (cinema_active)
            image_expected += (picture.dof != ZR_DOF_OFF ? 3 : 0) + (picture.lens_flare != 0 ? 2 : 0) + 1;
        if (bounce_active)
            image_expected += 5;
        if (contact_active)
            image_expected += 2;
        if (reflect_active)
            image_expected += 4 + (shadows_dynamic ? 1 : 0);
    }
    /* The programs are built in the float mode of game code, as the frames of a game build theirs:
     * a frame is executed in the float environment of the thread that submitted it, a game
     * thread's, and the rounding mode of the thread that asks for a pipeline changes what is
     * compiled for it (in the library or in the driver; on Direct3D 12 and on Vulkan alike). The
     * same program built under the ordinary rounding draws single pixels one level apart. */
    WarmBetween call;
    call.between = between;
    call.progress = progress;
    call.user = user;
    call.gpu = c->gpu;
    call.draw_before = zr_gpu_program_count(c->gpu);
    call.image_before = zr_gpu_image_program_count(c->gpu);
    call.total = std::max(1, draw_expected + image_expected);
    std::fegetenv(&call.caller);
    zrt_float_mode_enter();
    bool (*step_cb)(void *) = (between || progress) ? warm_between : nullptr;
    const int built = zr_gpu_warm_draw_programs(c->gpu, &warm, step_cb, &call);
    if (!call.stopped) {
        const auto post_start = std::chrono::steady_clock::now();
        const int image_before = zr_gpu_image_program_count(c->gpu);
        auto pump_if_built = [&](int before_step) {
            if (zr_gpu_image_program_count(c->gpu) != before_step && step_cb)
                step_cb(&call);
        };
        /* Pre-create lazy post-FX states and cache shadow capability on the main thread before
         * compiling shaders concurrently across worker threads. */
        if (!c->picture_state)
            c->picture_state = zr_picture::create();
        zr_picture::WarmOptions popt;
        popt.target_format = target_fmt;
        popt.occlusion = occ_active;
        popt.glow = glow_active;
        popt.antialiasing = picture.antialiasing;
        popt.tone_mapping = picture.tone_mapping;
        popt.area = area_active;
        popt.helpers = true;
        if (cinema_active && !c->cinema_state)
            c->cinema_state = zr_cinema::create();
        if (bounce_active && !c->bounce_state)
            c->bounce_state = zr_bounce::create();
        if (contact_active && !c->contact_state)
            c->contact_state = zr_contact::create();
        if (reflect_active && !c->reflect_state)
            c->reflect_state = zr_reflect::create();
        if (shadows_dynamic || contact_active || reflect_active)
            (void)zr_gpu_shadows_supported(c->gpu);

        unsigned warm_threads = 0;
        if (const char *env = std::getenv("ZOHAR_GPU_WARM_THREADS")) {
            char *end = nullptr;
            const long val = std::strtol(env, &end, 10);
            if (end != env && *end == '\0' && val >= 0)
                warm_threads = static_cast<unsigned>(std::clamp<long>(val, 1, 16));
        }
        if (warm_threads == 0) {
            const unsigned hw = std::thread::hardware_concurrency();
            warm_threads = hw <= 1 ? 1u : std::clamp(hw, 1u, 6u);
        }

        const bool contact_packed = (supported & (1 << ZR_GPU_OUTPUT_CONTACT)) != 0;
        std::vector<std::function<void()>> post_tasks;
        post_tasks.reserve(5);
        post_tasks.push_back([&, popt]() { zr_picture::prepare(c->gpu, c->picture_state, popt, nullptr, nullptr); });
        if (cinema_active)
            post_tasks.push_back([&]() {
                zr_cinema::prepare(c->gpu, c->cinema_state, picture.dof != ZR_DOF_OFF, picture.lens_flare != 0,
                                   nullptr, nullptr);
            });
        if (bounce_active)
            post_tasks.push_back([&]() { zr_bounce::prepare(c->gpu, c->bounce_state, target_fmt); });
        if (contact_active)
            post_tasks.push_back([&]() { zr_contact::prepare(c->gpu, c->contact_state, target_fmt, contact_packed); });
        if (reflect_active)
            post_tasks.push_back(
                [&]() { zr_reflect::prepare(c->gpu, c->reflect_state, target_fmt, occ_active, shadows_dynamic); });

        bool run_sequential = true;
        if (warm_threads > 1 && post_tasks.size() >= 2) {
            std::fenv_t worker_fenv;
            std::fegetenv(&worker_fenv);
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
            const unsigned int worker_mxcsr = _mm_getcsr();
#endif
            zr_gpu_image_parallel_begin(c->gpu);
            const unsigned n_threads = std::min<unsigned>(warm_threads, static_cast<unsigned>(post_tasks.size()));
            std::atomic<size_t> next_task{0};
            std::vector<std::thread> workers;
            workers.reserve(n_threads);
            for (unsigned t = 0; t < n_threads; t++) {
                workers.emplace_back([&]() {
                    std::fesetenv(&worker_fenv);
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
                    _mm_setcsr(worker_mxcsr);
#endif
                    for (;;) {
                        const size_t idx = next_task.fetch_add(1, std::memory_order_relaxed);
                        if (idx >= post_tasks.size())
                            break;
                        post_tasks[idx]();
                    }
                });
            }
            for (std::thread &w : workers)
                w.join();
            if (zr_gpu_image_parallel_end(c->gpu)) {
                run_sequential = false;
                pump_if_built(image_before);
            } else {
                /* A validation error occurred during parallel compilation (e.g. an optional compute
                 * shader unsupported on this device). Reset states and re-compile sequentially with
                 * per-pipeline validation scopes so unsupported compute shaders fall back cleanly. */
                zr_picture::destroy(c->gpu, c->picture_state);
                c->picture_state = zr_picture::create();
                if (cinema_active) {
                    zr_cinema::destroy(c->gpu, c->cinema_state);
                    c->cinema_state = zr_cinema::create();
                }
                if (bounce_active) {
                    zr_bounce::destroy(c->gpu, c->bounce_state);
                    c->bounce_state = zr_bounce::create();
                }
                if (contact_active) {
                    zr_contact::destroy(c->gpu, c->contact_state);
                    c->contact_state = zr_contact::create();
                }
                if (reflect_active) {
                    zr_reflect::destroy(c->gpu, c->reflect_state);
                    c->reflect_state = zr_reflect::create();
                }
            }
        }
        if (run_sequential) {
            /* Sequential path with per-step UI/progress callbacks. */
            zr_picture::prepare(c->gpu, c->picture_state, popt, step_cb, &call);
            if (!call.stopped && cinema_active)
                zr_cinema::prepare(c->gpu, c->cinema_state, picture.dof != ZR_DOF_OFF, picture.lens_flare != 0,
                                   step_cb, &call);
            if (!call.stopped && bounce_active) {
                const int before_step = zr_gpu_image_program_count(c->gpu);
                zr_bounce::prepare(c->gpu, c->bounce_state, target_fmt);
                pump_if_built(before_step);
            }
            if (!call.stopped && contact_active) {
                const int before_step = zr_gpu_image_program_count(c->gpu);
                zr_contact::prepare(c->gpu, c->contact_state, target_fmt, contact_packed);
                pump_if_built(before_step);
            }
            if (!call.stopped && reflect_active) {
                const int before_step = zr_gpu_image_program_count(c->gpu);
                zr_reflect::prepare(c->gpu, c->reflect_state, target_fmt, occ_active, shadows_dynamic);
                pump_if_built(before_step);
            }
        }

        const int image_built = zr_gpu_image_program_count(c->gpu) - image_before;
        if (image_built > 0) {
            zlog_write(zlog_channel("render.picture"), ZLOG_INFO,
                       "picture programs built ahead of the frames: %d %s, %.0f ms%s", image_built,
                       image_built == 1 ? "program" : "programs",
                       std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - post_start).count(),
                       call.stopped ? ", stopped by the caller" : "");
        }
    }
    std::fesetenv(&call.caller);
    if (!call.stopped && progress) {
        const int final_total = std::max(call.total, (zr_gpu_program_count(c->gpu) - call.draw_before) +
                                                         (zr_gpu_image_program_count(c->gpu) - call.image_before));
        progress(final_total, final_total, user);
    }
    return built;
}

} // namespace

int zr_context_warm_draw_programs(ZrContext *c, bool reflections, bool glow, bool (*between)(void *user), void *user) {
    return warm_context_programs(c, reflections, glow, between, nullptr, user);
}

int zr_context_warm_programs(ZrContext *c, bool reflections, bool glow, ZrWarmProgressFn progress, void *user) {
    return warm_context_programs(c, reflections, glow, nullptr, progress, user);
}

void zr_context_picture_options(ZrContext *c, ZrPictureOptions *out) {
    if (!c || !out)
        return;
    std::lock_guard<std::mutex> lock(c->picture_mutex);
    *out = c->picture;
}

bool zr_frame_reflections(ZrFrame *f) {
    if (!f || !f->picture.reflections)
        return false;
    /* The frame's surfaces write the share of their reflection strip and their normals, which the
     * passes read. */
    f->reflections = true;
    f->outputs_wanted |= (1 << ZR_GPU_OUTPUT_REFLECT) | (1 << ZR_GPU_OUTPUT_NORMAL);
    return true;
}

bool zr_frame_glow(ZrFrame *f, int slot) {
    if (!f || !f->picture.glow || slot < 0 || slot >= ZR_CAPTURE_SLOTS || f->aux_open || f->page_open)
        return false;
    Cmd cmd;
    cmd.type = CmdType::Glow;
    cmd.slot = slot;
    cmd.layer = f->layer;
    if (f->state.scissor_enable) {
        const float sw = static_cast<float>(f->space_width);
        const float sh = static_cast<float>(ZR_GAME_HEIGHT);
        cmd.glow_rect[0] = std::clamp(static_cast<float>(f->state.scissor[0]) / sw, 0.0f, 1.0f);
        cmd.glow_rect[1] = std::clamp(static_cast<float>(f->state.scissor[1]) / sh, 0.0f, 1.0f);
        cmd.glow_rect[2] = std::clamp(static_cast<float>(f->state.scissor[0] + f->state.scissor[2]) / sw, 0.0f, 1.0f);
        cmd.glow_rect[3] = std::clamp(static_cast<float>(f->state.scissor[1] + f->state.scissor[3]) / sh, 0.0f, 1.0f);
    }
    f->commands.push_back(cmd);
    return true;
}

void zr_context_outputs_release(ZrContext *c, int kinds) {
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++) {
        if (!(kinds & (1 << k)))
            continue;
        uint32_t count = c->output_requests[k].load(std::memory_order_relaxed);
        while (count > 0 && !c->output_requests[k].compare_exchange_weak(count, count - 1, std::memory_order_relaxed)) {
        }
    }
}

int zr_target_read_output(ZrContext *c, int kind, int *width, int *height, void *out) {
    zr_context_finish(c);
    if (kind < 0 || kind >= ZR_GPU_OUTPUT_KINDS || !c->outputs[kind])
        return Z_ERROR_UNSUPPORTED;
    int w = 0, h = 0;
    zr_gpu_texture_size(c->outputs[kind], &w, &h);
    if (width)
        *width = w;
    if (height)
        *height = h;
    if (!out)
        return Z_OK;
    return zr_gpu_read_raw(c->gpu, c->outputs[kind], 0, 0, w, h, out);
}

void zr_target_aux_begin(ZrFrame *f, int width, int height) {
    if (f->aux_open) {
        static bool reported = false;
        if (!reported) {
            reported = true;
            zlog_write(log_channel(), ZLOG_WARN, "auxiliary targets do not nest, the inner begin is ignored");
        }
        return;
    }
    Cmd cmd;
    cmd.type = CmdType::AuxBegin;
    cmd.aux_width = std::clamp(width, 1, kAuxMaxSize);
    cmd.aux_height = std::clamp(height, 1, kAuxMaxSize);
    /* The auxiliary target takes the game target's scale: what the game draws into it is
     * geometry in its drawing space, sampled later with coordinates from 0 to 1, so it gains the
     * same pixels as the picture. */
    cmd.aux_target_width = cmd.aux_width;
    cmd.aux_target_height = cmd.aux_height;
    if (f->width != f->space_width || f->height != ZR_GAME_HEIGHT) {
        cmd.aux_target_width = static_cast<int>(std::clamp<int64_t>(
            (static_cast<int64_t>(cmd.aux_width) * f->width + f->space_width / 2) / f->space_width, 1, kAuxMaxScaled));
        cmd.aux_target_height = static_cast<int>(std::clamp<int64_t>(
            (static_cast<int64_t>(cmd.aux_height) * f->height + ZR_GAME_HEIGHT / 2) / ZR_GAME_HEIGHT, 1,
            kAuxMaxScaled));
    }
    f->commands.push_back(cmd);
    f->aux_open = true;
    f->aux_width = cmd.aux_width;
    f->aux_height = cmd.aux_height;
    f->aux_target_width = cmd.aux_target_width;
    f->aux_target_height = cmd.aux_target_height;
}

void zr_target_aux_end(ZrFrame *f) {
    if (!f->aux_open)
        return;
    Cmd cmd;
    cmd.type = CmdType::AuxEnd;
    f->commands.push_back(cmd);
    f->aux_open = false;
}

void zr_fx_draw_capture(ZrFrame *f, int slot, const ZrState *state, const float uv_rect[4], uint32_t rgba) {
    if (slot < 0 || slot >= ZR_CAPTURE_SLOTS)
        return;
    /* The whole drawing space of the current target, whatever its pixel size. */
    const int width = f->aux_open ? f->aux_width : f->space_width;
    const int height = f->aux_open ? f->aux_height : ZR_GAME_HEIGHT;
    const float whole[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    const float *uv = uv_rect ? uv_rect : whole;
    const bool scene_state = f->scene_state;
    /* The sprite is given in the coordinates of the target's own width. */
    ZrState saved = fx_capture_state(f, slot, state, ZR_ANCHOR_PICTURE);
    fx_sprite(f, 0, 0, width * 16, height * 16, uv[0], uv[1], uv[2], uv[3], 0, rgba);
    zr_2d_set_state(f, &saved);
    f->scene_state = scene_state;
}

namespace {

/* Where the device puts a position of the drawing space on a target of size pixels (scale pixels a
 * unit) in one direction, as draw.wgsl and the viewport place a vertex (y down when down), on the
 * rasteriser's grid of 256 steps a pixel. */
float device_position(float position, float scale, int size, bool down) {
    const float p = position * scale + 0.5f;
    const float half = static_cast<float>(size) * 0.5f;
    const float ndc = down ? 1.0f - p / static_cast<float>(size) * 2.0f : p / static_cast<float>(size) * 2.0f - 1.0f;
    const float at = down ? half - ndc * half : ndc * half + half;
    return std::round(at * 256.0f) / 256.0f;
}

} // namespace

bool zr_fx_add_copies(ZrFrame *f, const ZrState *state, const Zr2dVertex corners[2], const int16_t offsets[][2],
                      int count) {
    if (!f || !state || !corners || !offsets || count <= 0 || count > ZR_FX_COPIES_MAX || !f->page_open ||
        f->aux_open || f->keep_command >= 0)
        return false;
    if (state->blend != ZR_BLEND_FIXED_ADD || !state->integer_color || state->texture.kind != ZR_TEXTURE_CAPTURE ||
        state->texture.slot >= ZR_CAPTURE_SLOTS || state->texture.slot == f->page_slot ||
        state->texture_function != ZR_TFX_MODULATE || !state->filter_linear || !state->clamp_u || !state->clamp_v ||
        state->color_mask != ZR_WRITE_RGB || state->depth_test != ZR_DEPTH_ALWAYS || state->depth_write ||
        state->alpha_test != ZR_ATEST_ALWAYS || state->mask_test != ZR_MASKTEST_NONE ||
        state->mask_write != ZR_MASK_KEEP || state->fog || state->scissor_enable || state->luma_weights[0] ||
        state->luma_weights[1] || state->luma_weights[2])
        return false;
    int tw, th, sw, sh;
    pass_sizes(f, &tw, &th, &sw, &sh);
    const bool spaced = tw != sw || th != sh;
    if (spaced && !state->area_scaled)
        return false;
    zr_2d_set_state(f, state);
    const int anchor = state_anchor(f);
    const float scale_x = spaced ? static_cast<float>(static_cast<double>(tw) / sw) : 1.0f;
    const float scale_y = spaced ? static_cast<float>(static_cast<double>(th) / sh) : 1.0f;
    std::array<float, 4 * (3 + ZR_FX_COPIES_MAX)> p = {};
    for (int i = 0; i < count; i++) {
        /* The sprite's corners as zr_2d_sprite takes them. */
        Zr2dVertex a = corners[0], d = corners[1];
        a.x += offsets[i][0] * 16;
        d.x += offsets[i][0] * 16;
        a.y += offsets[i][1] * 16;
        d.y += offsets[i][1] * 16;
        if (places(f)) {
            const bool area_scaled = f->state.area_scaled != 0;
            a.x = placed_x(f, anchor, a.x, area_scaled);
            d.x = placed_x(f, anchor, d.x, area_scaled);
        }
        float x[2] = {static_cast<float>(a.x) / 16.0f, static_cast<float>(d.x) / 16.0f};
        float y[2] = {static_cast<float>(a.y) / 16.0f, static_cast<float>(d.y) / 16.0f};
        float s[2] = {a.s, d.s}, t[2] = {a.t, d.t};
        if (spaced) {
            area_edges(a.x, d.x, a.s, d.s, tw, sw, x, s);
            area_edges(a.y, d.y, a.t, d.t, th, sh, y, t);
        }
        /* The copies differ in their place alone. */
        if (i == 0) {
            p[0] = s[0];
            p[1] = s[1];
            p[2] = t[0];
            p[3] = t[1];
        } else if (p[0] != s[0] || p[1] != s[1] || p[2] != t[0] || p[3] != t[1]) {
            return false;
        }
        float *edges = &p[4 * (3 + i)];
        edges[0] = device_position(x[0], scale_x, tw, false);
        edges[1] = device_position(x[1], scale_x, tw, false);
        edges[2] = device_position(y[0], scale_y, th, true);
        edges[3] = device_position(y[1], scale_y, th, true);
        if (edges[1] < edges[0] || edges[3] < edges[2])
            return false;
    }
    p[4] = static_cast<float>(corners[1].rgba & 0xFF);
    p[5] = static_cast<float>((corners[1].rgba >> 8) & 0xFF);
    p[6] = static_cast<float>((corners[1].rgba >> 16) & 0xFF);
    p[7] = state->fixed_alpha / 128.0f;
    p[8] = static_cast<float>(count);
    Cmd cmd;
    cmd.type = CmdType::Copies;
    cmd.slot = state->texture.slot;
    cmd.copies = static_cast<uint32_t>(f->copies.size());
    cmd.page = true;
    cmd.layer = f->layer;
    f->copies.push_back(p);
    f->commands.push_back(cmd);
    return true;
}

void zr_fx_draw_capture_rects(ZrFrame *f, int slot, const ZrState *state, const ZrFxRect *rects, int count) {
    if (slot < 0 || slot >= ZR_CAPTURE_SLOTS || count <= 0)
        return;
    const bool scene_state = f->scene_state;
    ZrState saved = fx_capture_state(f, slot, state);
    for (int i = 0; i < count; i++) {
        const ZrFxRect &r = rects[i];
        fx_sprite(f, r.x0, r.y0, r.x1, r.y1, r.u0, r.v0, r.u1, r.v1, r.z, r.rgba);
    }
    zr_2d_set_state(f, &saved);
    f->scene_state = scene_state;
}

ZrImage *zr_image_create(ZrContext *c, int width, int height) {
    if (width <= 0 || height <= 0)
        return nullptr;
    ZrImage *image = new ZrImage();
    image->context = c;
    image->width = width;
    image->height = height;
    return image;
}

void zr_image_set_movie(ZrImage *image, bool movie) {
    if (image)
        image->movie = movie;
}

ZrImage *zr_image_create_levels(ZrContext *c, int width, int height, int levels) {
    ZrImage *image = zr_image_create(c, width, height);
    if (image)
        image->levels = std::clamp(levels, 1, 16);
    return image;
}

namespace {

/* Widens an image's alpha range by the alpha bytes of a picture of count pixels. */
void widen_alpha_range_bounds(ZrImage *image, uint32_t alpha_low, uint32_t alpha_high) {
    uint32_t range = image->alpha_range.load(std::memory_order_relaxed), widened;
    do {
        widened = std::min(range & 0xFF, alpha_low) | std::max((range >> 8) & 0xFF, alpha_high) << 8;
    } while (!image->alpha_range.compare_exchange_weak(range, widened, std::memory_order_relaxed));
}

int widen_alpha_range(ZrImage *image, const uint8_t *rgba, size_t count) {
    uint32_t alpha_low = 255, alpha_high = 0;
    for (size_t i = 3; i < count * 4; i += 4) {
        alpha_low = std::min<uint32_t>(alpha_low, rgba[i]);
        alpha_high = std::max<uint32_t>(alpha_high, rgba[i]);
    }
    widen_alpha_range_bounds(image, alpha_low, alpha_high);
    return static_cast<int>(alpha_high);
}

/* An update of an image with its replacement, with levels made from it when levels is set (an image
 * with levels of its own, or given levels by the scene renderer). */
void update_replaced(ZrImage *image, bool levels, int alpha_reference) {
    const zr_replace::Picture &picture = *image->replacement;
    ImageOp op;
    op.kind = ImageOp::Update;
    op.image = image;
    op.width = picture.width;
    op.height = picture.height;
    op.scale = picture.scale;
    op.pbr_normal = picture.normal;
    op.pbr_rmh = picture.pbr_rmh;
    if (picture.gpu_format != ZR_GPU_FORMAT_RGBA8) {
        if (image->context->has_bc && (!levels || picture.mip_levels > 1)) {
            op.gpu_format = picture.gpu_format;
            op.alpha_norm = picture.alpha_norm;
            op.levels = std::max(picture.mip_levels, 1);
            op.source = image->replacement;
            uint32_t a_low = 0;
            const uint32_t a_high = picture.alpha_norm ? 128u : 255u;
            if (picture.gpu_format == ZR_GPU_FORMAT_BC1 && picture.alpha_norm) {
                /* Opaque BC1 blocks (c0 > c1) carry alpha 1.0 everywhere, preserving opaque batching. */
                const size_t nblk = static_cast<size_t>((picture.width + 3) / 4) *
                                    static_cast<size_t>((picture.height + 3) / 4);
                bool all_opaque = nblk > 0 && picture.compressed.size() >= nblk * 8;
                for (size_t i = 0; all_opaque && i < nblk; i++) {
                    const uint8_t *b = picture.compressed.data() + i * 8;
                    const uint16_t c0 = static_cast<uint16_t>(b[0] | (b[1] << 8));
                    const uint16_t c1 = static_cast<uint16_t>(b[2] | (b[3] << 8));
                    if (c0 <= c1)
                        all_opaque = false;
                }
                if (all_opaque)
                    a_low = 128u;
            }
            widen_alpha_range_bounds(image, a_low, a_high);
        } else {
            const size_t pixel_count = static_cast<size_t>(picture.width) * static_cast<size_t>(picture.height);
            std::vector<uint8_t> rgba0(pixel_count * 4);
            if (!zr_dds::decode_bc_to_rgba(picture.gpu_format, picture.width, picture.height,
                                           picture.compressed.data(), false, rgba0.data()))
                return;
            if (picture.alpha_norm) {
                for (size_t i = 3; i < rgba0.size(); i += 4)
                    rgba0[i] = zr_image_alpha_from_png(rgba0[i], false);
            }
            if (levels) {
                const int count = zr_texture_levels_count(picture.width, picture.height);
                op.pixels.resize(zr_texture_levels_bytes(picture.width, picture.height, count));
                op.levels = zr_texture_levels_generate(rgba0.data(), picture.width, picture.height, alpha_reference,
                                                       op.pixels.data());
            } else {
                op.pixels = std::move(rgba0);
            }
            op.alpha_high = widen_alpha_range(image, op.pixels.data(), pixel_count);
        }
    } else {
        if (picture.mip_levels > 1) {
            op.levels = picture.mip_levels;
            op.source = image->replacement;
        } else if (levels) {
            const int count = zr_texture_levels_count(picture.width, picture.height);
            op.pixels.resize(zr_texture_levels_bytes(picture.width, picture.height, count));
            op.levels = zr_texture_levels_generate(picture.rgba.data(), picture.width, picture.height, alpha_reference,
                                                   op.pixels.data());
        } else {
            op.source = image->replacement;
        }
        op.alpha_high =
            widen_alpha_range(image, picture.rgba.data(), static_cast<size_t>(picture.width) * picture.height);
    }
    std::lock_guard<std::mutex> lock(image->context->ops_mutex);
    image->context->pending_ops.push_back(std::move(op));
}

} // namespace

void zr_image_update(ZrImage *image, const void *rgba_pixels) {
    image->replacement.reset();
    image->replaced_complete = false;
    image->scale = 1;
    ImageOp op;
    op.kind = ImageOp::Update;
    op.image = image;
    op.width = image->width;
    op.height = image->height;
    const uint8_t *bytes = static_cast<const uint8_t *>(rgba_pixels);
    op.pixels.assign(bytes, bytes + image_bytes(image));
    op.alpha_high =
        widen_alpha_range(image, bytes, static_cast<size_t>(image->width) * static_cast<size_t>(image->height));
    std::lock_guard<std::mutex> lock(image->context->ops_mutex);
    image->context->pending_ops.push_back(std::move(op));
}

void zr_image_update_levels(ZrImage *image, int levels, const void *rgba_pixels) {
    levels = std::clamp(levels, 1, 16);
    image->replaced_complete = false;
    image->scale = 1;
    ImageOp op;
    op.kind = ImageOp::Update;
    op.image = image;
    op.levels = levels;
    op.width = image->width;
    op.height = image->height;
    if (image->replacement && !image->replacement->has_pixels()) {
        /* Companion-only mod over original pixels: preserve PBR companion maps across mip generation. */
        op.pbr_normal = image->replacement->normal;
        op.pbr_rmh = image->replacement->pbr_rmh;
        if (levels > 1)
            image->replacement.reset();
    } else {
        image->replacement.reset();
    }
    size_t size = 0;
    for (int level = 0; level < levels; level++)
        size += static_cast<size_t>(std::max(image->width >> level, 1)) *
                static_cast<size_t>(std::max(image->height >> level, 1)) * 4;
    const uint8_t *bytes = static_cast<const uint8_t *>(rgba_pixels);
    op.pixels.assign(bytes, bytes + size);
    std::lock_guard<std::mutex> lock(image->context->ops_mutex);
    image->context->pending_ops.push_back(std::move(op));
}

void zr_image_destroy(ZrImage *image) {
    if (!image)
        return;
    ImageOp op;
    op.kind = ImageOp::Destroy;
    op.image = image;
    std::lock_guard<std::mutex> lock(image->context->ops_mutex);
    image->context->pending_ops.push_back(std::move(op));
}

void zr_image_update_twin(ZrImage *image, const void *rgba_pixels, const ZrTwinImage *twin) {
    zr_replace::State *replace = image->context->replace;
    std::shared_ptr<const zr_replace::Picture> picture =
        zr_replace::active(replace)
            ? zr_replace::find(replace, image->width, image->height, static_cast<const uint8_t *>(rgba_pixels), twin)
            : nullptr;
    if (!picture || !picture->has_pixels()) {
        image->replacement = std::move(picture);
        image->replaced_complete = false;
        image->scale = 1;
        ImageOp op;
        op.kind = ImageOp::Update;
        op.image = image;
        op.width = image->width;
        op.height = image->height;
        if (image->replacement) {
            op.pbr_normal = image->replacement->normal;
            op.pbr_rmh = image->replacement->pbr_rmh;
        }
        const uint8_t *bytes = static_cast<const uint8_t *>(rgba_pixels);
        op.pixels.assign(bytes, bytes + image_bytes(image));
        widen_alpha_range(image, bytes, static_cast<size_t>(image->width) * static_cast<size_t>(image->height));
        std::lock_guard<std::mutex> lock(image->context->ops_mutex);
        image->context->pending_ops.push_back(std::move(op));
        return;
    }
    const bool complete =
        image->levels > 1 ||
        (picture->mip_levels > 1 && (picture->gpu_format == ZR_GPU_FORMAT_RGBA8 || image->context->has_bc));
    image->scale = std::max(1, image->width > 0 ? picture->width / image->width : picture->scale);
    image->replacement = std::move(picture);
    image->replaced_complete = false;
    update_replaced(image, image->levels > 1, 0);
    if (complete) {
        /* All mip levels are already queued for GPU upload; drop CPU pixel/block buffers now. */
        image->replacement.reset();
        image->replaced_complete = true;
    }
}

namespace {

void pad_cell_sheet(const uint8_t *src, int src_w, int columns, int rows, int cell_w, int cell_h, int border,
                    uint8_t *dst) {
    const int dst_cell_w = cell_w + 2 * border;
    const int dst_cell_h = cell_h + 2 * border;
    const int dst_w = columns * dst_cell_w;
    for (int row = 0; row < rows; row++) {
        for (int col = 0; col < columns; col++) {
            const int src_x0 = col * cell_w;
            const int src_y0 = row * cell_h;
            const int dst_x0 = col * dst_cell_w;
            const int dst_y0 = row * dst_cell_h;
            for (int y = 0; y < dst_cell_h; y++) {
                const int sy = std::clamp(y - border, 0, cell_h - 1);
                const uint8_t *srow = src + (static_cast<size_t>(src_y0 + sy) * src_w + src_x0) * 4u;
                uint8_t *drow = dst + (static_cast<size_t>(dst_y0 + y) * dst_w + dst_x0) * 4u;
                for (int x = 0; x < border; x++)
                    std::memcpy(drow + static_cast<size_t>(x) * 4u, srow, 4u);
                std::memcpy(drow + static_cast<size_t>(border) * 4u, srow, static_cast<size_t>(cell_w) * 4u);
                const uint8_t *slast = srow + static_cast<size_t>(cell_w - 1) * 4u;
                for (int x = 0; x < border; x++)
                    std::memcpy(drow + static_cast<size_t>(border + cell_w + x) * 4u, slast, 4u);
            }
        }
    }
}

} // namespace

void zr_image_update_twin_padded(ZrImage *image, const void *unpadded_rgba, int columns, int rows, int cell_width,
                                 int cell_height, int border, const ZrTwinImage *twin) {
    if (!image || !unpadded_rgba || columns <= 0 || rows <= 0 || cell_width <= 0 || cell_height <= 0 || border < 0)
        return;
    const int src_w = columns * cell_width;
    const int src_h = rows * cell_height;
    const int dst_w = columns * (cell_width + 2 * border);
    const int dst_h = rows * (cell_height + 2 * border);
    if (dst_w != image->width || dst_h != image->height)
        return;

    const uint8_t *orig_bytes = static_cast<const uint8_t *>(unpadded_rgba);
    zr_replace::State *replace = image->context->replace;
    std::shared_ptr<const zr_replace::Picture> picture =
        zr_replace::active(replace) ? zr_replace::find(replace, src_w, src_h, orig_bytes, twin) : nullptr;

    std::vector<uint8_t> decoded;
    const uint8_t *src_bytes = orig_bytes;
    int scale = 1;
    if (picture && picture->has_pixels()) {
        const int cand_scale = std::max(1, picture->width / src_w);
        const int kMaxPaddedSide = 8192;
        if (dst_w * cand_scale > kMaxPaddedSide || dst_h * cand_scale > kMaxPaddedSide) {
            zlog_write(log_channel(), ZLOG_WARN,
                       "the padded replacement for %s#%d (%d x %d at %dx -> %d x %d) exceeds %d on a side; keeping "
                       "the original sheet",
                       twin && twin->path ? twin->path : "", twin ? twin->index : -1, picture->width, picture->height,
                       cand_scale, dst_w * cand_scale, dst_h * cand_scale, kMaxPaddedSide);
        } else if (picture->gpu_format != ZR_GPU_FORMAT_RGBA8) {
            const size_t pixel_count = static_cast<size_t>(picture->width) * static_cast<size_t>(picture->height);
            decoded.resize(pixel_count * 4u);
            if (zr_dds::decode_bc_to_rgba(picture->gpu_format, picture->width, picture->height,
                                          picture->compressed.data(), false, decoded.data())) {
                if (picture->alpha_norm) {
                    for (size_t i = 3; i < decoded.size(); i += 4)
                        decoded[i] = zr_image_alpha_from_png(decoded[i], false);
                }
                src_bytes = decoded.data();
                scale = cand_scale;
            }
        } else {
            src_bytes = picture->rgba.data();
            scale = cand_scale;
        }
    }

    const int out_w = dst_w * scale;
    const int out_h = dst_h * scale;
    image->replacement.reset();
    image->replaced_complete = scale > 1 || (picture && picture->has_pixels());
    image->scale = scale;

    ImageOp op;
    op.kind = ImageOp::Update;
    op.image = image;
    op.width = out_w;
    op.height = out_h;
    op.scale = scale;
    op.pixels.resize(static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 4u);
    pad_cell_sheet(src_bytes, src_w * scale, columns, rows, cell_width * scale, cell_height * scale, border * scale,
                   op.pixels.data());
    op.alpha_high = widen_alpha_range(image, op.pixels.data(), static_cast<size_t>(out_w) * static_cast<size_t>(out_h));
    std::lock_guard<std::mutex> lock(image->context->ops_mutex);
    image->context->pending_ops.push_back(std::move(op));
}

bool zr_image_replaced_levels(ZrImage *image, int alpha_reference) {
    if (!image)
        return false;
    if (image->replaced_complete)
        return true;
    if (!image->replacement || !image->replacement->has_pixels())
        return false;
    update_replaced(image, true, alpha_reference);
    image->replacement.reset();
    image->replaced_complete = true;
    return true;
}

void zr_context_set_image_files(ZrContext *c, ZfsSystem *files) {
    if (!c->replace)
        c->replace = zr_replace::create();
    zr_replace::set_files(c->replace, files);
}

bool zr_context_images_named(ZrContext *c) {
    return c && zr_replace::active(c->replace);
}

void zr_context_set_image_dump(ZrContext *c, const char *folder) {
    if (!c->replace)
        c->replace = zr_replace::create();
    zr_replace::set_dump(c->replace, folder);
}

void zr_image_size(const ZrImage *image, int *width, int *height) {
    if (width)
        *width = image->width;
    if (height)
        *height = image->height;
}

int zr_image_scale(const ZrImage *image) {
    return image ? image->scale : 1;
}
