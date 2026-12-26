/* The display options and their application in a session. */
#include "display.h"

#include "zohar/za_dev.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zr_scene.h"
#include "zohar/zrt.h"
#include "zohar/zstep.h"
#include "zohar/zv.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

const char *const kDisplayBackends[4] = {"default", "vulkan", "metal", "dx12"};

namespace {

const char *const kWindowModes[] = {"windowed", "borderless", "exclusive"};
const char *const kVsyncModes[] = {"off", "on", "adaptive"};
const char *const kFieldRates[] = {"console", "60"};
const char *const kFrameRates[] = {"30",  "60",  "75",  "90",  "120",     "144",
                                   "165", "180", "200", "240", "display", "unlimited"};
/* Frames per second of the numbered values of video.frame_rate. */
const int kFrameRateValues[] = {30, 60, 75, 90, 120, 144, 165, 180, 200, 240};
static_assert(sizeof(kFrameRates) / sizeof(kFrameRates[0]) == DISPLAY_FRAME_RATE_COUNT, "one name per value");
const char *const kScaleModes[] = {"fit", "integer", "square-pixels", "stretch"};
const char *const kIntegerAspects[] = {"4:3", "square", "640x448", "whole-pair"};
/* The shapes of video.aspect and their proportions. 21:9 is the 64:27 of the displays sold under
 * that name. */
const char *const kPictureAspects[] = {"4:3", "16:10", "16:9", "21:9", "32:9"};
const int kPictureAspectX[] = {4, 16, 16, 64, 32};
const int kPictureAspectY[] = {3, 10, 9, 27, 9};
const char *const kCutsceneAspects[] = {"match", "4:3", "16:10", "16:9", "21:9", "32:9"};
const char *const kInterfaceWidths[] = {"16:9", "picture"};
const char *const kFilters[] = {"nearest", "linear", "sharp"};
const char *const kLineBlends[] = {"game", "off", "on"};
const char *const kHdrModes[] = {"off", "auto", "on"};
static_assert(sizeof(kHdrModes) / sizeof(kHdrModes[0]) == ZR_HDR_COUNT, "one name per mode");
const char *const kToneMappingModes[] = {"classic", "agx", "aces"};
static_assert(sizeof(kToneMappingModes) / sizeof(kToneMappingModes[0]) == ZR_TONE_MAPPING_COUNT, "one name per mode");
const char *const kMaterialModes[] = {"classic", "pbr"};
static_assert(sizeof(kMaterialModes) / sizeof(kMaterialModes[0]) == ZR_MATERIALS_COUNT, "one name per mode");
const char *const kDofModes[] = {"off", "cutscenes", "on"};
static_assert(sizeof(kDofModes) / sizeof(kDofModes[0]) == ZR_DOF_COUNT, "one name per mode");
const char *const kFmvDeblockingModes[] = {"off", "light", "strong"};
static_assert(sizeof(kFmvDeblockingModes) / sizeof(kFmvDeblockingModes[0]) == ZV_DEBLOCK_COUNT, "one name per mode");
const char *const kFmvFilterModes[] = {"original", "bilinear", "bicubic", "lanczos"};
static_assert(sizeof(kFmvFilterModes) / sizeof(kFmvFilterModes[0]) == ZR_FMV_FILTER_COUNT, "one name per mode");
const char *const kVertexStages[] = {"precise", "fast", "very_fast", "compare"};
const char *const kLightingModes[] = {"vertex", "pixel"};
const char *const kAntialiasing[] = {"off", "ssaa", "smaa", "taa"};
const char *const kAntialiasingLevels[] = {"2x", "4x", "8x"};
static_assert(sizeof(kAntialiasing) / sizeof(kAntialiasing[0]) == ZR_ANTIALIASING_KINDS, "one name per kind");
static_assert(sizeof(kAntialiasingLevels) / sizeof(kAntialiasingLevels[0]) == ZR_ANTIALIASING_LEVELS,
              "one name per level");

const char *const kShadowModes[] = {"original", "dynamic"};
const char *const kMipmapModes[] = {"original", "scenery"};
static_assert(sizeof(kMipmapModes) / sizeof(kMipmapModes[0]) == ZR_MIPMAPS_COUNT, "one name per mode");
/* The values of video.anisotropy and the samples of each. */
const char *const kAnisotropies[] = {"off", "2x", "4x", "8x", "16x"};
const int kAnisotropySamples[] = {1, 2, 4, 8, 16};
const char *const kShadowQualities[] = {"low", "medium", "high"};
/* The shadow map's texels along a side for each value of video.shadow_quality. */
const int kShadowSizes[] = {1024, 2048, 4096};
static_assert(sizeof(kShadowModes) / sizeof(kShadowModes[0]) == ZR_SHADOWS_COUNT, "one name per mode");
static_assert(sizeof(kShadowQualities) / sizeof(kShadowQualities[0]) == sizeof(kShadowSizes) / sizeof(kShadowSizes[0]),
              "one size per value");
const char *const kResolutions[] = {"240p", "original", "480p", "720p", "1080p", "1440p", "4k", "window"};
static_assert(sizeof(kResolutions) / sizeof(kResolutions[0]) == DISPLAY_RESOLUTION_COUNT, "one name per value");
/* The lines of each value of video.resolution: 0 for the original, -1 for the window. */
const int kResolutionLines[DISPLAY_RESOLUTION_COUNT] = {240, 0, 480, 720, 1080, 1440, 2160, -1};
static_assert(sizeof(kVertexStages) / sizeof(kVertexStages[0]) == ZR_VERTEX_STAGE_COUNT, "one name per stage");
static_assert(sizeof(kLightingModes) / sizeof(kLightingModes[0]) == ZR_LIGHTING_COUNT, "one name per mode");

/* The session's stage differs from the chosen one (display_vertex_stage_replaced). */
bool vertex_stage_replaced = false;

/* The rate of NTSC fields: 60000/1001 per second, a period of 1001/60 milliseconds. */
const int kNtscMillihertz = 59940;

} // namespace

void display_register_options(ZcfgRegistry *r, DisplayOptions *o) {
    ZcfgMeta now = {nullptr, ZCFG_APPLY_NOW};
    ZcfgMeta restart = {nullptr, ZCFG_APPLY_RESTART};
    now.description_key = "settings.video.window_mode";
    o->window_mode = zcfg_register_enum(r, "video.window_mode", ZP_WINDOWED, kWindowModes, 3, &now);
    now.description_key = "settings.video.window_width";
    o->window_width = zcfg_register_int(r, "video.window_width", 1280, 320, 16384, &now);
    now.description_key = "settings.video.window_height";
    o->window_height = zcfg_register_int(r, "video.window_height", 960, 240, 16384, &now);
    now.description_key = "settings.video.window_x";
    o->window_x = zcfg_register_int(r, "video.window_x", DISPLAY_CENTERED, -32768, 32767, &now);
    now.description_key = "settings.video.window_y";
    o->window_y = zcfg_register_int(r, "video.window_y", DISPLAY_CENTERED, -32768, 32767, &now);
    now.description_key = "settings.video.display";
    o->display = zcfg_register_int(r, "video.display", -1, -1, 63, &now);
    now.description_key = "settings.video.display_name";
    o->display_name = zcfg_register_string(r, "video.display_name", "", &now);
    now.description_key = "settings.video.exclusive_resolution";
    o->exclusive_resolution = zcfg_register_string(r, "video.exclusive_resolution", "desktop", &now);
    restart.description_key = "settings.video.backend";
    o->backend = zcfg_register_enum(r, "video.backend", 0, kDisplayBackends, 4, &restart);
    now.description_key = "settings.video.vsync";
    o->vsync = zcfg_register_enum(r, "video.vsync", ZR_VSYNC_ON, kVsyncModes, 3, &now);
    now.description_key = "settings.video.frame_rate";
    o->frame_rate = zcfg_register_enum(r, "video.frame_rate", DISPLAY_FRAME_RATE_ORIGINAL, kFrameRates,
                                       DISPLAY_FRAME_RATE_COUNT, &now);
    now.description_key = "settings.video.field_rate";
    o->field_rate = zcfg_register_enum(r, "video.field_rate", DISPLAY_RATE_CONSOLE, kFieldRates, 2, &now);
    now.description_key = "settings.video.scale";
    o->scale = zcfg_register_enum(r, "video.scale", ZR_SCALE_FIT, kScaleModes, 4, &now);
    now.description_key = "settings.video.integer_aspect";
    o->integer_aspect = zcfg_register_enum(r, "video.integer_aspect", ZR_ASPECT_4_3, kIntegerAspects, 4, &now);
    now.description_key = "settings.video.aspect";
    o->aspect = zcfg_register_enum(r, "video.aspect", 0, kPictureAspects, 5, &now);
    now.description_key = "settings.video.cutscene_aspect";
    o->cutscene_aspect = zcfg_register_enum(r, "video.cutscene_aspect", 0, kCutsceneAspects, 6, &now);
    now.description_key = "settings.video.interface_width";
    o->interface_width = zcfg_register_enum(r, "video.interface_width", 1, kInterfaceWidths, 2, &now);
    now.description_key = "settings.video.filter";
    o->filter = zcfg_register_enum(r, "video.filter", ZR_PRESENT_NEAREST, kFilters, 3, &now);
    now.description_key = "settings.video.line_blend";
    o->line_blend = zcfg_register_enum(r, "video.line_blend", ZR_LINE_BLEND_OFF, kLineBlends, 3, &now);
    now.description_key = "settings.video.hdr";
    o->hdr = zcfg_register_enum(r, "video.hdr", ZR_HDR_OFF, kHdrModes, ZR_HDR_COUNT, &now);
    now.description_key = "settings.video.hdr_paper_white";
    o->hdr_paper_white = zcfg_register_float(r, "video.hdr_paper_white", 200.0f, 80.0f, 480.0f, &now);
    now.description_key = "settings.video.pause_unfocused";
    o->pause_unfocused = zcfg_register_bool(r, "video.pause_unfocused", true, &now);
    now.description_key = "settings.video.vertex_stage";
    o->vertex_stage =
        zcfg_register_enum(r, "video.vertex_stage", ZR_VERTEX_STAGE_FAST, kVertexStages, ZR_VERTEX_STAGE_COUNT, &now);
    now.description_key = "settings.video.lighting";
    o->lighting = zcfg_register_enum(r, "video.lighting", ZR_LIGHTING_VERTEX, kLightingModes, ZR_LIGHTING_COUNT, &now);
    now.description_key = "settings.video.mipmaps";
    o->mipmaps = zcfg_register_enum(r, "video.mipmaps", ZR_MIPMAPS_ORIGINAL, kMipmapModes, ZR_MIPMAPS_COUNT, &now);
    now.description_key = "settings.video.anisotropy";
    o->anisotropy = zcfg_register_enum(r, "video.anisotropy", 0, kAnisotropies, 5, &now);
    now.description_key = "settings.video.shadows";
    o->shadows = zcfg_register_enum(r, "video.shadows", ZR_SHADOWS_ORIGINAL, kShadowModes, ZR_SHADOWS_COUNT, &now);
    now.description_key = "settings.video.shadow_quality";
    o->shadow_quality =
        zcfg_register_enum(r, "video.shadow_quality", 1, kShadowQualities,
                           static_cast<int>(sizeof(kShadowQualities) / sizeof(kShadowQualities[0])), &now);
    now.description_key = "settings.video.shadow_strength";
    o->shadow_strength = zcfg_register_float(r, "video.shadow_strength", 1.0f, 0.0f, 2.0f, &now);
    now.description_key = "settings.video.shadow_softness";
    o->shadow_softness = zcfg_register_float(r, "video.shadow_softness", 1.0f, 0.0f, 2.0f, &now);
    now.description_key = "settings.video.dither";
    o->dither = zcfg_register_bool(r, "video.dither", false, &now);
    now.description_key = "settings.video.occlusion";
    o->occlusion = zcfg_register_bool(r, "video.occlusion", false, &now);
    now.description_key = "settings.video.occlusion_places";
    o->occlusion_places = zcfg_register_float(r, "video.occlusion_places", 0.8f, 0.0f, 1.0f, &now);
    now.description_key = "settings.video.occlusion_characters";
    o->occlusion_characters = zcfg_register_float(r, "video.occlusion_characters", 0.8f, 0.0f, 1.0f, &now);
    now.description_key = "settings.video.occlusion_radius";
    o->occlusion_radius = zcfg_register_float(r, "video.occlusion_radius", 0.5f, 0.1f, 1.0f, &now);
    now.description_key = "settings.video.glow";
    o->glow = zcfg_register_bool(r, "video.glow", false, &now);
    now.description_key = "settings.video.glow_light";
    o->glow_light = zcfg_register_float(r, "video.glow_light", 1.0f, 0.0f, 2.0f, &now);
    now.description_key = "settings.video.glow_bloom";
    o->glow_bloom = zcfg_register_float(r, "video.glow_bloom", 1.0f, 0.0f, 2.0f, &now);
    now.description_key = "settings.video.bounce_light";
    o->bounce_light = zcfg_register_bool(r, "video.bounce_light", false, &now);
    now.description_key = "settings.video.bounce_light_strength";
    o->bounce_light_strength = zcfg_register_float(r, "video.bounce_light_strength", 1.0f, 0.0f, 2.0f, &now);
    now.description_key = "settings.video.bounce_light_radius";
    o->bounce_light_radius = zcfg_register_float(r, "video.bounce_light_radius", 3.0f, 1.0f, 6.0f, &now);
    now.description_key = "settings.video.bounce_light_scenery";
    o->bounce_light_scenery = zcfg_register_bool(r, "video.bounce_light_scenery", false, &now);
    now.description_key = "settings.video.antialiasing";
    o->antialiasing =
        zcfg_register_enum(r, "video.antialiasing", ZR_ANTIALIASING_OFF, kAntialiasing, ZR_ANTIALIASING_KINDS, &now);
    now.description_key = "settings.video.antialiasing_level";
    o->antialiasing_level = zcfg_register_enum(r, "video.antialiasing_level", ZR_ANTIALIASING_4X, kAntialiasingLevels,
                                               ZR_ANTIALIASING_LEVELS, &now);
    now.description_key = "settings.video.reflections";
    o->reflections = zcfg_register_bool(r, "video.reflections", false, &now);
    now.description_key = "settings.video.reflection_strength";
    o->reflection_strength = zcfg_register_float(r, "video.reflection_strength", 0.3f, 0.0f, 2.0f, &now);
    now.description_key = "settings.video.tone_mapping";
    o->tone_mapping = zcfg_register_enum(r, "video.tone_mapping", ZR_TONE_MAPPING_CLASSIC, kToneMappingModes,
                                         ZR_TONE_MAPPING_COUNT, &now);
    now.description_key = "settings.video.materials";
    o->materials =
        zcfg_register_enum(r, "video.materials", ZR_MATERIALS_CLASSIC, kMaterialModes, ZR_MATERIALS_COUNT, &now);
    now.description_key = "settings.video.dof";
    o->dof = zcfg_register_enum(r, "video.dof", ZR_DOF_OFF, kDofModes, ZR_DOF_COUNT, &now);
    now.description_key = "settings.video.lens_flare";
    o->lens_flare = zcfg_register_bool(r, "video.lens_flare", false, &now);
    now.description_key = "settings.video.fmv_chroma_smoothing";
    o->fmv_chroma_smoothing = zcfg_register_bool(r, "video.fmv_chroma_smoothing", false, &now);
    now.description_key = "settings.video.fmv_deblocking";
    o->fmv_deblocking = zcfg_register_enum(r, "video.fmv_deblocking", ZV_DEBLOCK_OFF, kFmvDeblockingModes,
                                           ZV_DEBLOCK_COUNT, &now);
    now.description_key = "settings.video.fmv_filter";
    o->fmv_filter = zcfg_register_enum(r, "video.fmv_filter", ZR_FMV_FILTER_ORIGINAL, kFmvFilterModes,
                                       ZR_FMV_FILTER_COUNT, &now);
    now.description_key = "settings.video.resolution";
    o->resolution = zcfg_register_enum(r, "video.resolution", DISPLAY_RESOLUTION_ORIGINAL, kResolutions,
                                       DISPLAY_RESOLUTION_COUNT, &now);
#if defined(__ANDROID__)
    now.description_key = "settings.video.steady_60";
    o->steady_60 = zcfg_register_bool(r, "video.steady_60", false, &now);
#endif
}

void display_resolution_size(int value, int *width, int *height) {
    *width = *height = ZR_RESOLUTION_ORIGINAL;
    if (value < 0 || value >= DISPLAY_RESOLUTION_COUNT)
        return;
    const int lines = kResolutionLines[value];
    if (lines < 0)
        *width = *height = ZR_RESOLUTION_WINDOW;
    else if (lines > 0)
        zr_resolution_for_lines(lines, width, height);
}

bool display_parse_resolution(const char *text, int *width, int *height, int *refresh_millihertz) {
    *width = *height = *refresh_millihertz = 0;
    if (!text || !std::strcmp(text, "desktop") || !text[0])
        return text != nullptr;
    char *end = nullptr;
    long w = std::strtol(text, &end, 10);
    if (end == text || (*end != 'x' && *end != 'X'))
        return false;
    const char *rest = end + 1;
    long h = std::strtol(rest, &end, 10);
    if (end == rest || w < 1 || h < 1 || w > 16384 || h > 16384)
        return false;
    double hz = 0.0;
    if (*end == '@') {
        rest = end + 1;
        hz = std::strtod(rest, &end);
        if (end == rest || hz <= 0.0 || hz > 1000.0)
            return false;
    }
    if (*end != '\0')
        return false;
    *width = static_cast<int>(w);
    *height = static_cast<int>(h);
    *refresh_millihertz = static_cast<int>(std::lround(hz * 1000.0));
    return true;
}

void display_field_period(int field_rate_millihertz, int rate, uint64_t *num, uint64_t *den) {
    if (field_rate_millihertz <= 0)
        field_rate_millihertz = kNtscMillihertz;
    if (rate == DISPLAY_RATE_WHOLE) {
        uint64_t whole = static_cast<uint64_t>((field_rate_millihertz + 500) / 1000);
        *num = 1000000000ull;
        *den = whole > 0 ? whole : 1;
    } else if (field_rate_millihertz == kNtscMillihertz) {
        *num = 1001000000ull; /* 1001/60000 s = 1001000000/60 ns */
        *den = 60;
    } else {
        *num = 1000000000000ull;
        *den = static_cast<uint64_t>(field_rate_millihertz);
    }
}

int display_chosen(const DisplayOptions &o) {
    const int display = zp_display_find(zcfg_get_string(o.display_name));
    return display >= 0 ? display : zcfg_get_int(o.display);
}

void display_window_desc(const DisplayOptions &o, ZpWindowDesc *desc) {
    desc->width = zcfg_get_int(o.window_width);
    desc->height = zcfg_get_int(o.window_height);
    desc->mode = zcfg_get_int(o.window_mode);
    desc->display = display_chosen(o);
    int x = zcfg_get_int(o.window_x), y = zcfg_get_int(o.window_y);
    desc->positioned = x != DISPLAY_CENTERED && y != DISPLAY_CENTERED;
    desc->x = desc->positioned ? x : 0;
    desc->y = desc->positioned ? y : 0;
}

ZrPresentOptions display_present_options(const DisplayOptions &o, int field_rate_millihertz, bool step, bool cutscene) {
    ZrPresentOptions p = {};
    p.scale_mode = zcfg_get_int(o.scale);
    p.filter = zcfg_get_int(o.filter);
    p.vsync = step ? ZR_VSYNC_OFF : zcfg_get_int(o.vsync);
    p.integer_aspect = zcfg_get_int(o.integer_aspect);
    p.line_blend = zcfg_get_int(o.line_blend);
    int shape = o.aspect ? zcfg_get_int(o.aspect) : 0;
    if (cutscene && o.cutscene_aspect) {
        const int cutscene_choice = zcfg_get_int(o.cutscene_aspect);
        if (cutscene_choice > 0 && cutscene_choice <= 5)
            shape = cutscene_choice - 1;
    }
    if (shape > 0 && shape < 5)
        p.picture_width = zr_picture_width_for(kPictureAspectX[shape], kPictureAspectY[shape]);
    if (o.interface_width && zcfg_get_int(o.interface_width) == 0)
        p.interface_width = zr_picture_width_for(16, 9);
    /* At most one picture per field (or per frame of a higher rate), evenly spaced, so that the
     * pictures keep their rhythm when the display does not wait. */
    if (!step)
        display_field_period(field_rate_millihertz, zcfg_get_int(o.field_rate), &p.limit_period_num,
                             &p.limit_period_den);
    return p;
}

int display_apply_overrides(ZcfgRegistry *r, const std::vector<std::string> &pairs, DisplayOverrides *out, int log) {
    int failed = 0;
    for (const std::string &pair : pairs) {
        size_t eq = pair.find('=');
        ZcfgOption *option = eq == std::string::npos ? nullptr : zcfg_find(r, pair.substr(0, eq).c_str());
        if (!option) {
            zlog_write(log, ZLOG_WARN, "no setting '%s'", pair.substr(0, eq).c_str());
            failed++;
            continue;
        }
        /* The value before, as text that zcfg_set_from_text takes back. */
        std::string before;
        switch (zcfg_type(option)) {
        case ZCFG_BOOL: before = zcfg_get_bool(option) ? "true" : "false"; break;
        case ZCFG_ENUM: before = zcfg_enum_name(option, zcfg_get_int(option)); break;
        case ZCFG_STRING: before = zcfg_get_string(option); break;
        case ZCFG_FLOAT: {
            char text[64];
            std::snprintf(text, sizeof(text), "%.9g", static_cast<double>(zcfg_get_float(option)));
            before = text;
            break;
        }
        default: before = std::to_string(zcfg_get_int(option)); break;
        }
        if (zcfg_set_from_text(option, pair.c_str() + eq + 1) != Z_OK) {
            zlog_write(log, ZLOG_WARN, "the setting %s cannot take the value '%s'", zcfg_key(option),
                       pair.c_str() + eq + 1);
            failed++;
            continue;
        }
        out->entries.push_back({option, before});
    }
    /* A file written during the run keeps the values from before, those of an option's first
     * entry when it was given twice (zcfg_hold_for_run). */
    for (size_t i = 0; i < out->entries.size(); i++) {
        bool first = true;
        for (size_t j = 0; j < i; j++)
            first = first && out->entries[j].option != out->entries[i].option;
        if (first)
            zcfg_hold_for_run(out->entries[i].option, out->entries[i].before.c_str());
    }
    return failed;
}

void display_restore_overrides(DisplayOverrides *o) {
    /* An option still held gets its value from before, that of its first entry. One that was
     * changed during the run (in the settings page) keeps the change. */
    for (size_t i = 0; i < o->entries.size(); i++) {
        bool first = true;
        for (size_t j = 0; j < i; j++)
            first = first && o->entries[j].option != o->entries[i].option;
        if (first && zcfg_held_for_run(o->entries[i].option)) {
            zcfg_set_from_text(o->entries[i].option, o->entries[i].before.c_str());
            /* The value from before can be the run's own value, which changes nothing. */
            zcfg_release_hold(o->entries[i].option);
        }
    }
    o->entries.clear();
}

/* video.steady_60 (display_steady_turn): the seconds a step has held before one above it that fits is taken, and those
 * for which a heavy moment is remembered; the part of a picture's time with which the chip is as good as late, and the
 * part that the heaviest moment remembered may take at a new step. */
const double kSteadyFitWait = 8, kSteadyMemory = 120, kSteadyFull = 0.94, kSteadyRoom = 0.9;
/* The seconds without a late one after which the step above is tried although the present time says it does not fit: the
 * chip's clock follows its load, so that a cool phone may look as busy as a hot one. */
const double kSteadyTrial = 300;
/* The heaviest moment assumed before there was one, in milliseconds with 1080 lines: the big attacks of Episode I's
 * battles take a Pixel 8 Pro 16 to 22 with every effect, most of a battle 12. */
const double kSteadyFirstPeak = 17, kSteadyFirstPeakHot = 22; /* hot: the phone holds its chip's clock down already */

struct DisplayRuntime {
    DisplayOptions options;
    ZpWindow *window = nullptr;
    ZrContext *render = nullptr;
    int field_rate_millihertz = 0;
    int fields_per_frame = 2;
    bool step = false;
    int log = 0;
    bool applying_window = false; /* the window mode is being set: its own change is not applied again */
    bool cutscene_active = false; /* an in-engine cutscene is on screen */
    bool stopped = false;
    /* video.steady_60 (display_steady_turn): the step below the chosen resolution, the seconds of late and of timely
     * pictures in a row, the seconds after a change that count for nothing, and the heaviest second of the last while:
     * what its pictures would take on the chip at the chosen resolution, and how long ago it was. */
    int steady_step = 0;
    double steady_late = 0, steady_good = 0, steady_settle = 0, steady_peak = 0, steady_peak_age = 0;
};

namespace {

void apply_present(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped)
        return;
    ZrPresentOptions p = display_present_options(d->options, d->field_rate_millihertz, d->step, d->cutscene_active);
    /* The limiter spaces the pictures of a higher frame rate by that rate's period, and leaves a
     * rate without limit alone. */
    if (p.limit_period_den != 0 && zstep_active()) {
        p.limit_period_num *= static_cast<uint64_t>(d->fields_per_frame) * zstep_logic_millihertz();
        p.limit_period_den *= zstep_picture_millihertz();
    }
    if (zstep_measured())
        p.limit_period_num = p.limit_period_den = 0;
    zr_context_set_present(d->render, &p);
}

int current_display_refresh_millihertz(const DisplayRuntime *d) {
    ZpDisplayInfo displays[16];
    const int count = zp_display_list(displays, 16);
    const int shown = count < 16 ? count : 16;
    const int index = d->window ? zp_window_display(d->window) : 0;
    return index >= 0 && index < shown ? displays[index].refresh_millihertz : 0;
}

/* video.steady_60 holds the other settings within what a phone's graphics chip draws in a sixtieth of a second: the
 * rate, the resolution, the bounce light, the reflections, supersampling and the models' vertices. The other effects stay as chosen, in the forms made for
 * phones (zr_phone_way). It leaves the values alone, which come back when it is turned off. */
bool steady_60(const DisplayOptions &o) {
    return o.steady_60 && zcfg_get_bool(o.steady_60);
}

int frame_rate_in_effect(const DisplayOptions &o) {
    if (!o.frame_rate)
        return DISPLAY_FRAME_RATE_ORIGINAL;
    if (steady_60(o))
        for (int i = DISPLAY_FRAME_RATE_ORIGINAL + 1; i < DISPLAY_FRAME_RATE_DISPLAY; i++)
            if (kFrameRateValues[i] == 60)
                return i;
    return zcfg_get_int(o.frame_rate);
}

/* video.frame_rate: the rates of the step service. The game's logic rate is its field rate over
 * its fields per frame, the same whichever field rate runs, so a numbered value keeps its
 * proportion to it: 60 is twice the logic rate. */
void apply_frame_rate(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped)
        return;
    const int choice = frame_rate_in_effect(d->options);
    const int field_rate = d->field_rate_millihertz > 0 ? d->field_rate_millihertz : kNtscMillihertz;
    const uint32_t nominal = static_cast<uint32_t>((field_rate + 500) / 1000 * 1000 / d->fields_per_frame);
    uint32_t logic = nominal, picture = nominal;
    bool measured = false;
    if (choice == DISPLAY_FRAME_RATE_UNLIMITED && !d->step) {
        measured = true;
    } else if (choice == DISPLAY_FRAME_RATE_DISPLAY && !d->step) {
        const int refresh = current_display_refresh_millihertz(d);
        /* The logic rate that runs: the field rate chosen, over the fields per frame. */
        uint64_t num = 0, den = 0;
        display_field_period(d->field_rate_millihertz, zcfg_get_int(d->options.field_rate), &num, &den);
        logic = static_cast<uint32_t>(1000000000000ull * den / num / static_cast<uint64_t>(d->fields_per_frame));
        picture = refresh > 0 ? static_cast<uint32_t>(refresh) : logic;
        /* A refresh rate within half a percent of a whole multiple of the logic rate is that
         * multiple: the pictures then fall on the logic frames exactly. */
        const uint32_t multiple = (picture + logic / 2) / logic;
        const uint32_t exact = multiple * logic;
        const uint32_t off = picture > exact ? picture - exact : exact - picture;
        if (multiple >= 1 && static_cast<uint64_t>(off) * 200 <= exact)
            picture = exact;
    } else if (choice > DISPLAY_FRAME_RATE_ORIGINAL && choice < DISPLAY_FRAME_RATE_DISPLAY) {
        picture = static_cast<uint32_t>(kFrameRateValues[choice]) * 1000;
    }
    zstep_change_rates(logic, picture);
    zstep_set_measured(measured);
    zlog_write(d->log, ZLOG_INFO, "frame rate %s: %s", zcfg_enum_name(d->options.frame_rate, choice),
               measured         ? "no limit"
               : zstep_active() ? "frames shorter than the game's logic frames"
                                : "the game's own");
    apply_present(user);
}

void apply_rate(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped)
        return;
    if (!d->step) {
        /* The clock and the sound move together: the sound plays faster by the ratio of the
         * console's period to the chosen one. */
        uint64_t num = 0, den = 0, console_num = 0, console_den = 0;
        int rate = zcfg_get_int(d->options.field_rate);
        display_field_period(d->field_rate_millihertz, rate, &num, &den);
        display_field_period(d->field_rate_millihertz, DISPLAY_RATE_CONSOLE, &console_num, &console_den);
        zrt_clock_set_field_period_ns((num + den / 2) / den);
        double ratio = (static_cast<double>(console_num) / static_cast<double>(console_den)) /
                       (static_cast<double>(num) / static_cast<double>(den));
        za_dev_set_rate(ratio);
        zlog_write(d->log, ZLOG_INFO, "field rate %s: %.5f fields per second, sound at %.5f times",
                   zcfg_enum_name(d->options.field_rate, rate),
                   1e9 * static_cast<double>(den) / static_cast<double>(num), ratio);
    }
    apply_present(user); /* the limiter follows the field period */
}

void apply_vertex_stage(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped || !d->options.vertex_stage)
        return;
    int asked = zcfg_get_int(d->options.vertex_stage);
    /* The very fast stage takes a phone's chip less than half the time (0.8 instead of 1.9 million cycles a picture in a
     * battle on a Pixel 8 Pro) and differs in a few pixels. */
    if (steady_60(d->options) && asked == ZR_VERTEX_STAGE_FAST)
        asked = ZR_VERTEX_STAGE_VERY_FAST;
    /* The comparison of the native variant is a developer's switch of the environment. */
    const char *native = std::getenv("ZOHAR_VERTEX_STAGE_COMPARE_NATIVE");
    const int use = zr_scene_set_vertex_stage(d->render, asked, native && native[0] == '1');
    vertex_stage_replaced = use != asked && use != zcfg_get_int(d->options.vertex_stage);
    zlog_write(d->log, ZLOG_INFO, "vertex stage %s%s%s", zcfg_enum_name(d->options.vertex_stage, use),
               use != asked ? ", in place of " : "",
               use != asked ? zcfg_enum_name(d->options.vertex_stage, asked) : "");
}

/* video.mipmaps and video.anisotropy, at the next frame. */
void apply_texture_levels(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped || !d->options.mipmaps || !d->options.anisotropy)
        return;
    zr_scene_set_mipmaps(d->render, zcfg_get_int(d->options.mipmaps));
    zr_scene_set_anisotropy(d->render, kAnisotropySamples[std::min(std::max(zcfg_get_int(d->options.anisotropy), 0), 4)]);
}

void apply_lighting(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped || !d->options.lighting)
        return;
    const int asked = zcfg_get_int(d->options.lighting);
    const int use = zr_scene_set_lighting(d->render, asked);
    zlog_write(d->log, ZLOG_INFO, "lighting %s%s%s", zcfg_enum_name(d->options.lighting, use),
               use != asked ? ", in place of " : "", use != asked ? zcfg_enum_name(d->options.lighting, asked) : "");
}

void apply_shadows(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped || !d->options.shadows)
        return;
    if (d->options.shadow_quality) {
        zr_scene_set_shadow_size(d->render, kShadowSizes[zcfg_get_int(d->options.shadow_quality)]);
    }
    if (d->options.shadow_strength)
        zr_scene_set_shadow_strength(d->render, zcfg_get_float(d->options.shadow_strength));
    if (d->options.shadow_softness)
        zr_scene_set_shadow_softness(d->render, zcfg_get_float(d->options.shadow_softness));
    const int asked = zcfg_get_int(d->options.shadows);
    const int use = zr_scene_set_shadows(d->render, asked);
    zlog_write(d->log, ZLOG_INFO, "shadows %s%s%s", zcfg_enum_name(d->options.shadows, use),
               use != asked ? ", in place of " : "", use != asked ? zcfg_enum_name(d->options.shadows, asked) : "");
}

void apply_picture(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    const DisplayOptions &o = d->options;
    if (d->stopped || !o.dither || !o.occlusion || !o.glow)
        return;
    ZrPictureOptions p = {};
    p.dither = zcfg_get_bool(o.dither) ? 1 : 0;
    p.occlusion = zcfg_get_bool(o.occlusion) ? 1 : 0;
    p.occlusion_map = o.occlusion_places ? zcfg_get_float(o.occlusion_places) : 0.8f;
    p.occlusion_object = o.occlusion_characters ? zcfg_get_float(o.occlusion_characters) : 0.8f;
    p.occlusion_radius = o.occlusion_radius ? zcfg_get_float(o.occlusion_radius) : 0.5f;
    p.glow = zcfg_get_bool(o.glow) ? 1 : 0;
    p.glow_light = o.glow_light ? zcfg_get_float(o.glow_light) : 1.0f;
    p.glow_bloom = o.glow_bloom ? zcfg_get_float(o.glow_bloom) : 1.0f;
    p.antialiasing = o.antialiasing ? zcfg_get_int(o.antialiasing) : ZR_ANTIALIASING_OFF;
    p.antialiasing_level = o.antialiasing_level ? zcfg_get_int(o.antialiasing_level) : ZR_ANTIALIASING_4X;
    p.reflections = o.reflections && zcfg_get_bool(o.reflections) ? 1 : 0;
    p.reflection_strength = o.reflection_strength ? zcfg_get_float(o.reflection_strength) : 0.3f;
    p.bounce = o.bounce_light && zcfg_get_bool(o.bounce_light) ? 1 : 0;
    p.bounce_strength = o.bounce_light_strength ? zcfg_get_float(o.bounce_light_strength) : 1.0f;
    p.bounce_radius = o.bounce_light_radius ? zcfg_get_float(o.bounce_light_radius) : 3.0f;
    p.bounce_scenery = o.bounce_light_scenery && zcfg_get_bool(o.bounce_light_scenery) ? 1 : 0;
    p.tone_mapping = o.tone_mapping ? zcfg_get_int(o.tone_mapping) : ZR_TONE_MAPPING_CLASSIC;
    p.materials = o.materials ? zcfg_get_int(o.materials) : ZR_MATERIALS_CLASSIC;
    p.dof = o.dof ? zcfg_get_int(o.dof) : ZR_DOF_OFF;
    p.lens_flare = o.lens_flare && zcfg_get_bool(o.lens_flare) ? 1 : 0;
    p.fmv_filter = (!d->step && o.fmv_filter) ? zcfg_get_int(o.fmv_filter) : ZR_FMV_FILTER_ORIGINAL;
    /* The pictures per second: the numbered frame rates, or the display's refresh rate. */
    if (steady_60(o)) {
        p.bounce = p.reflections = 0;
        if (p.antialiasing == ZR_ANTIALIASING_SSAA)
            p.antialiasing = ZR_ANTIALIASING_SMAA; /* the scene at 1.5 to 3 times the lines */
    }
    const int rate = frame_rate_in_effect(o);
    if (rate >= 0 && rate < static_cast<int>(sizeof(kFrameRateValues) / sizeof(kFrameRateValues[0]))) {
        p.picture_rate = kFrameRateValues[rate];
    } else if (rate == DISPLAY_FRAME_RATE_DISPLAY) {
        const int refresh = current_display_refresh_millihertz(d);
        p.picture_rate = refresh > 0 ? std::clamp((refresh + 500) / 1000, 30, 480) : 144;
    } else {
        p.picture_rate = 144;
    }
    zr_context_set_picture_options(d->render, &p);
    zlog_write(d->log, ZLOG_INFO, "picture: dither %s, occlusion %s, glow %s, anti-aliasing %s %s, bounce light %s",
               p.dither ? "on" : "off", p.occlusion ? "on" : "off", p.glow ? "on" : "off",
               kAntialiasing[p.antialiasing], kAntialiasingLevels[p.antialiasing_level], p.bounce ? "on" : "off");
    if (p.reflections)
        zlog_write(d->log, ZLOG_INFO, "picture: reflections on, strength %.2f", p.reflection_strength);
    if (p.tone_mapping != ZR_TONE_MAPPING_CLASSIC)
        zlog_write(d->log, ZLOG_INFO, "picture: tone mapping %s",
                   kToneMappingModes[std::clamp(p.tone_mapping, 0, ZR_TONE_MAPPING_COUNT - 1)]);
    if (p.materials != ZR_MATERIALS_CLASSIC)
        zlog_write(d->log, ZLOG_INFO, "picture: materials %s",
                   kMaterialModes[std::clamp(p.materials, 0, ZR_MATERIALS_COUNT - 1)]);
    if (p.dof != ZR_DOF_OFF || p.lens_flare != 0)
        zlog_write(d->log, ZLOG_INFO, "picture: dof %s, lens flare %s",
                   kDofModes[std::clamp(p.dof, 0, ZR_DOF_COUNT - 1)], p.lens_flare ? "on" : "off");
    if (p.fmv_filter != ZR_FMV_FILTER_ORIGINAL)
        zlog_write(d->log, ZLOG_INFO, "picture: fmv filter %s",
                   kFmvFilterModes[std::clamp(p.fmv_filter, 0, ZR_FMV_FILTER_COUNT - 1)]);
}

void apply_fmv_video(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped)
        return;
    ZvFilterOptions f = {};
    if (!d->step) {
        f.chroma_smoothing = d->options.fmv_chroma_smoothing && zcfg_get_bool(d->options.fmv_chroma_smoothing) ? 1 : 0;
        f.deblocking = d->options.fmv_deblocking ? zcfg_get_int(d->options.fmv_deblocking) : ZV_DEBLOCK_OFF;
    }
    zv_set_filter_options(&f);
    if (f.chroma_smoothing || f.deblocking != ZV_DEBLOCK_OFF)
        zlog_write(d->log, ZLOG_INFO, "fmv: chroma smoothing %s, deblocking %s", f.chroma_smoothing ? "on" : "off",
                   kFmvDeblockingModes[std::clamp(f.deblocking, 0, ZV_DEBLOCK_COUNT - 1)]);
}

void apply_hdr(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped || !d->options.hdr)
        return;
    const int mode = d->step ? ZR_HDR_OFF : zcfg_get_int(d->options.hdr);
    if (mode == ZR_HDR_ON && d->options.tone_mapping &&
        zcfg_get_int(d->options.tone_mapping) == ZR_TONE_MAPPING_CLASSIC)
        zcfg_set_int(d->options.tone_mapping, ZR_TONE_MAPPING_ACES);
    const float paper_white = d->options.hdr_paper_white ? zcfg_get_float(d->options.hdr_paper_white) : 200.0f;
    float sdr_white_nits = 0.0f, max_nits = 0.0f;
    const bool display_hdr = d->window ? zp_window_hdr_enabled(d->window, &sdr_white_nits, &max_nits) : false;
    zr_context_set_hdr(d->render, mode, display_hdr, paper_white);
    zr_context_set_hdr_peak(d->render, max_nits);
    if (display_hdr && max_nits > 0.0f)
        zlog_write(d->log, ZLOG_INFO,
                   "hdr %s (display hdr on, sdr white %.0f nits, max %.0f nits, paper white %.0f nits)",
                   kHdrModes[std::clamp(mode, 0, ZR_HDR_COUNT - 1)], static_cast<double>(sdr_white_nits),
                   static_cast<double>(max_nits), static_cast<double>(paper_white));
    else if (display_hdr)
        zlog_write(d->log, ZLOG_INFO, "hdr %s (display hdr on, peak nits unknown, paper white %.0f nits)",
                   kHdrModes[std::clamp(mode, 0, ZR_HDR_COUNT - 1)], static_cast<double>(paper_white));
    else
        zlog_write(d->log, ZLOG_INFO, "hdr %s (display hdr off, paper white %.0f nits)",
                   kHdrModes[std::clamp(mode, 0, ZR_HDR_COUNT - 1)], static_cast<double>(paper_white));
}

/* The resolution's steps under video.steady_60, in parts of the chosen one: 1080, 990, 900, 810, 720 and 600 lines. */
const double kSteadySteps[] = {1.0, 11.0 / 12.0, 5.0 / 6.0, 3.0 / 4.0, 2.0 / 3.0, 5.0 / 9.0};
const int kSteadyLastStep = static_cast<int>(sizeof(kSteadySteps) / sizeof(kSteadySteps[0])) - 1;
/* Never below the lines of the console's own picture. */
const int kSteadyLeastLines = 448;

/* The lines of the first step: the chosen ones, 1080 at most. */
int steady_base_lines(const DisplayRuntime *d) {
    const int value = zcfg_get_int(d->options.resolution);
    if (value == DISPLAY_RESOLUTION_WINDOW) {
        int height = 0;
        zr_context_picture_rect(d->render, nullptr, nullptr, nullptr, &height);
        if (height > 1)
            return std::min(height, 1080);
    }
    return kResolutionLines[std::min<int>(value, DISPLAY_RESOLUTION_1080P)];
}

/* The lines of a step, 0 where there is none: the original resolution stays as it is. */
int steady_lines(const DisplayRuntime *d, int step) {
    const int lines = steady_base_lines(d);
    const int scaled = static_cast<int>(static_cast<double>(lines) * kSteadySteps[step] + 0.5);
    return lines > kSteadyLeastLines && scaled >= kSteadyLeastLines ? scaled : 0;
}

/* The part of a picture's time on the chip that is left at a step: the shadow maps and the vertices do not grow with the
 * pixels. Measured on a Pixel 8 Pro in a battle with every effect: 15.4 ms with 1080 lines and 12.8 with 900 at the same
 * clock; in the heavy moments, for which this is asked, more of the work is pixels. */
double steady_part(double lines, double all) {
    return all > 0 && lines > 0 ? 0.35 + 0.65 * (lines * lines) / (all * all) : 1.0;
}
/* Whether the system says that the device is hot enough to be slowed down (zp_device_state). */
bool device_hot() {
    char state[160];
    if (!zp_device_state(state, sizeof(state)))
        return false;
    const char *heat = std::strstr(state, "heat ");
    return heat && !std::strstr(heat, "none") && !std::strstr(heat, "light");
}
double steady_share(const DisplayRuntime *d, int step) {
    return steady_part(steady_lines(d, step), steady_lines(d, 0));
}

/* Has the chosen resolution drawn, within the limit of video.steady_60 and at its step in force. */
void set_chosen_resolution(DisplayRuntime *d) {
    int value = zcfg_get_int(d->options.resolution);
    if (steady_60(d->options) && value > DISPLAY_RESOLUTION_1080P &&
        (value != DISPLAY_RESOLUTION_WINDOW || steady_base_lines(d) >= 1080))
        value = DISPLAY_RESOLUTION_1080P;
    int width = 0, height = 0;
    display_resolution_size(value, &width, &height);
    while (d->steady_step > 0 && steady_lines(d, d->steady_step) == 0)
        d->steady_step--; /* a picture of few lines has fewer steps */
    if (d->steady_step > 0)
        zr_resolution_for_lines(steady_lines(d, d->steady_step), &width, &height);
    zr_context_set_resolution(d->render, width, height);
    if (width > 0)
        zlog_write(d->log, ZLOG_INFO, "internal resolution %s: %d x %d", zcfg_enum_name(d->options.resolution, value),
                   width, height);
    else
        zlog_write(d->log, ZLOG_INFO, "internal resolution %s", zcfg_enum_name(d->options.resolution, value));
}

void apply_resolution(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped || !d->options.resolution)
        return;
    d->steady_step = 0;
    d->steady_late = d->steady_good = d->steady_peak = d->steady_peak_age = 0;
    d->steady_settle = 1.5; /* the pictures of the second in which it changes are of both kinds */
    set_chosen_resolution(d);
}

/* The picture's shape and place change its lines when they follow the window. */
void apply_shape(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (!d->stopped && d->options.resolution && steady_60(d->options) &&
        zcfg_get_int(d->options.resolution) == DISPLAY_RESOLUTION_WINDOW)
        apply_resolution(user);
}

void apply_window(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (d->stopped || d->applying_window)
        return;
    d->applying_window = true;
    int width = 0, height = 0, refresh = 0;
    const char *resolution = zcfg_get_string(d->options.exclusive_resolution);
    if (!display_parse_resolution(resolution, &width, &height, &refresh))
        zlog_write(d->log, ZLOG_WARN, "the exclusive resolution '%s' is not WIDTHxHEIGHT[@HZ], the desktop's is used",
                   resolution);
    int asked = zcfg_get_int(d->options.window_mode);
    int display = display_chosen(d->options);
    int set = zp_window_set_mode(d->window, asked, display, width, height, refresh);
    if (set != asked)
        zlog_write(d->log, ZLOG_INFO, "window mode asked %s, set %s", kWindowModes[asked], kWindowModes[set]);
    else
        zlog_write(d->log, ZLOG_INFO, "window mode %s", kWindowModes[set]);
    /* The mode the system gave is what the file keeps: a refused exclusive mode stays borderless. */
    zcfg_set_int(d->options.window_mode, set);
    d->applying_window = false;
}

void apply_display_change(void *user) {
    DisplayRuntime *d = static_cast<DisplayRuntime *>(user);
    if (!d || d->stopped || d->applying_window)
        return;
    if (d->options.frame_rate && zcfg_get_int(d->options.frame_rate) == DISPLAY_FRAME_RATE_DISPLAY) {
        apply_frame_rate(d);
        apply_picture(d);
    }
    if (d->options.hdr && zcfg_get_int(d->options.hdr) != ZR_HDR_OFF)
        apply_hdr(d);
}

} // namespace

DisplayRuntime *display_start(const DisplayOptions &o, ZpWindow *window, ZrContext *render, int field_rate_millihertz,
                              int fields_per_frame, bool step, int log) {
    DisplayRuntime *d = new DisplayRuntime();
    d->options = o;
    d->window = window;
    d->render = render;
    d->field_rate_millihertz = field_rate_millihertz;
    d->fields_per_frame = fields_per_frame > 0 ? fields_per_frame : 2;
    d->step = step;
    d->log = log;
    for (ZcfgOption *option :
         {o.vsync, o.scale, o.integer_aspect, o.filter, o.line_blend, o.aspect, o.cutscene_aspect, o.interface_width})
        zcfg_on_change(option, apply_present, d);
    zcfg_on_change(o.field_rate, apply_rate, d);
    if (o.frame_rate) {
        zcfg_on_change(o.frame_rate, apply_frame_rate, d);
        zcfg_on_change(o.field_rate, apply_frame_rate, d);
        apply_frame_rate(d);
    }
    if (o.vertex_stage) {
        zcfg_on_change(o.vertex_stage, apply_vertex_stage, d);
        apply_vertex_stage(d);
    }
    if (o.resolution) {
        zcfg_on_change(o.resolution, apply_resolution, d);
        apply_resolution(d);
    }
    if (o.lighting) {
        zcfg_on_change(o.lighting, apply_lighting, d);
        apply_lighting(d);
    }
    if (o.mipmaps && o.anisotropy) {
        zcfg_on_change(o.mipmaps, apply_texture_levels, d);
        zcfg_on_change(o.anisotropy, apply_texture_levels, d);
        apply_texture_levels(d);
    }

    if (o.shadows) {
        for (ZcfgOption *option : {o.shadows, o.shadow_quality, o.shadow_strength, o.shadow_softness})
            if (option)
                zcfg_on_change(option, apply_shadows, d);
        apply_shadows(d);
    }
    if (o.dither && o.occlusion && o.glow) {
        for (ZcfgOption *option :
             {o.dither, o.occlusion, o.occlusion_places, o.occlusion_characters, o.occlusion_radius, o.glow,
              o.glow_light, o.glow_bloom, o.frame_rate, o.antialiasing, o.antialiasing_level, o.bounce_light,
              o.bounce_light_strength, o.bounce_light_radius, o.bounce_light_scenery})
            if (option)
                zcfg_on_change(option, apply_picture, d);
        for (ZcfgOption *option :
             {o.reflections, o.reflection_strength, o.tone_mapping, o.materials, o.dof, o.lens_flare, o.fmv_filter})
            if (option)
                zcfg_on_change(option, apply_picture, d);
        apply_picture(d);
    }
    if (o.steady_60)
        for (ZcfgOption *option : {o.scale, o.integer_aspect, o.aspect, o.cutscene_aspect})
            if (option)
                zcfg_on_change(option, apply_shape, d);
    if (o.steady_60)
        for (void (*apply)(void *) : {apply_frame_rate, apply_vertex_stage, apply_picture, apply_resolution})
            zcfg_on_change(o.steady_60, apply, d);
    if (o.fmv_chroma_smoothing || o.fmv_deblocking) {
        if (o.fmv_chroma_smoothing)
            zcfg_on_change(o.fmv_chroma_smoothing, apply_fmv_video, d);
        if (o.fmv_deblocking)
            zcfg_on_change(o.fmv_deblocking, apply_fmv_video, d);
        apply_fmv_video(d);
    }
    if (o.hdr) {
        zcfg_on_change(o.hdr, apply_hdr, d);
        if (o.hdr_paper_white)
            zcfg_on_change(o.hdr_paper_white, apply_hdr, d);
        apply_hdr(d);
    }
    for (ZcfgOption *option : {o.window_mode, o.display, o.display_name, o.exclusive_resolution}) {
        if (option)
            zcfg_on_change(option, apply_window, d);
    }
    if (o.frame_rate || o.hdr) {
        for (ZcfgOption *option : {o.window_mode, o.display, o.display_name, o.exclusive_resolution}) {
            if (option)
                zcfg_on_change(option, apply_display_change, d);
        }
    }
    apply_rate(d); /* and the present options */
    return d;
}

void display_own_shader_cache() {
#if defined(__linux__)
    /* The variable of NVIDIA's driver. The other Linux drivers do not read it. */
    static const char kFolder[] = "__GL_SHADER_DISK_CACHE_PATH";
    if (std::getenv(kFolder))
        return;
    char path[1024];
    if (zp_path(ZP_PATH_CACHE, path, sizeof(path)) != Z_OK)
        return;
    const std::string folder = std::string(path) + "shaders";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (!error)
        setenv(kFolder, folder.c_str(), 0);
#endif
}

void display_steady_turn(DisplayRuntime *d, double seconds, double pictures, double graphics_ms) {
    if (!d || d->stopped || d->step || !d->options.resolution || !steady_60(d->options) || pictures <= 0 ||
        graphics_ms <= 0)
        return;
    if (d->steady_settle > 0) {
        d->steady_settle -= seconds;
        return;
    }
    /* Only when the chip is busy most of a picture's time: fewer lines do not help a processor that is late. The
     * chip's clock follows its load, so the time alone would not tell. Measured on a Pixel 8 Pro: 0.79 and more of
     * the time in the second of an explosion, whose worst pictures the average hides, and while heat slows the chip,
     * 0.75 at 57 to 59 pictures when the processor is late. */
    const bool chip = graphics_ms > 0.78 * 1000.0 / pictures;
    const double picture_ms = 1000.0 / 60.0;
    /* Late, or so near to it that the next bit of heat makes it late. */
    const bool late = chip && (pictures < 57.0 || graphics_ms > kSteadyFull * picture_ms);
    d->steady_late = late ? d->steady_late + seconds : 0;
    d->steady_good = late ? 0 : d->steady_good + seconds;
    /* A fight is mostly light, with a heavy second whenever something blows up near the camera. The resolution has to fit
     * the next of these as well, or each would come late: the heaviest second is remembered. Only one in which the chip
     * was nearly full counts, for in the others its clock may have been lowered. The memory fades by itself, and the
     * steps above are taken again one by one: the phone may have cooled. */
    const double whole = graphics_ms / steady_share(d, d->steady_step);
    const bool first = d->steady_peak <= 0;
    if (first)
        d->steady_peak = (device_hot() ? kSteadyFirstPeakHot : kSteadyFirstPeak) * steady_part(steady_lines(d, 0), 1080);
    d->steady_peak_age += seconds;
    if (whole >= d->steady_peak && (late || graphics_ms > 0.85 * picture_ms)) {
        d->steady_peak = whole;
        d->steady_peak_age = 0;
    } else if (d->steady_peak_age > kSteadyMemory) {
        d->steady_peak -= d->steady_peak * std::min(seconds / 90.0, 1.0);
        d->steady_peak = std::max(d->steady_peak, 1.0);
    }
    int fits = 0;
    while (fits < kSteadyLastStep && steady_lines(d, fits + 1) > 0 &&
           d->steady_peak * steady_share(d, fits) > kSteadyRoom * picture_ms)
        fits++;
    int step = d->steady_step;
    if (first)
        step = std::max(step, fits);
    else if ((d->steady_late >= 1.0 || (late && graphics_ms > picture_ms)) && step < kSteadyLastStep &&
             steady_lines(d, step + 1) > 0)
        step = std::max(fits, step + 1); /* at once: each step too few would be late again */
    else if (fits < step && ((d->steady_good >= kSteadyFitWait &&
                              whole * steady_share(d, step - 1) < kSteadyRoom * picture_ms) ||
                             d->steady_good >= kSteadyTrial))
        step--; /* it fits by the present time as well, or after a long while in any case */
    if (step == d->steady_step)
        return;
    if (step > 0 && steady_lines(d, step) == 0)
        step = 0; /* the window has become small meanwhile */
    d->steady_step = step;
    d->steady_late = d->steady_good = 0;
    d->steady_settle = 1.5;
    if (step == 0) {
        zlog_write(d->log, ZLOG_INFO, "steady 60: the chosen resolution again (%.1f pictures a second, %.1f ms of graphics each)",
                   pictures, graphics_ms);
        set_chosen_resolution(d);
        return;
    }
    int width = 0, height = 0;
    zr_resolution_for_lines(steady_lines(d, step), &width, &height);
    zr_context_set_resolution(d->render, width, height);
    zlog_write(d->log, ZLOG_INFO, "steady 60: %d lines now (%.1f pictures a second, %.1f ms of graphics each)",
               steady_lines(d, step), pictures, graphics_ms);
}

void display_stop(DisplayRuntime *d) {
    if (!d)
        return;
    int x = 0, y = 0, width = 0, height = 0;
    zp_window_windowed_rect(d->window, &x, &y, &width, &height);
    d->stopped = true;
    zv_set_filter_options(nullptr);
    if (width > 0 && height > 0) {
        zcfg_set_int(d->options.window_width, width);
        zcfg_set_int(d->options.window_height, height);
    }
    /* A place that the system did not report (Wayland gives none) stays as it was. */
    if (x != 0 || y != 0) {
        zcfg_set_int(d->options.window_x, x);
        zcfg_set_int(d->options.window_y, y);
    }
    /* The registry keeps the callbacks, which see the stopped flag; the runtime stays allocated
     * for them until the registry goes. */
}

void display_set_window_mode(DisplayRuntime *d, int mode) {
    zcfg_set_int(d->options.window_mode, mode);
}

void display_set_display(DisplayRuntime *d, int index) {
    ZpDisplayInfo displays[16];
    int count = zp_display_list(displays, 16);
    /* The name first, then the number: one change of the window for both. */
    zcfg_set_string(d->options.display_name, index >= 0 && index < count && index < 16 ? displays[index].name : "");
    zcfg_set_int(d->options.display, index);
}

void display_set_vsync(DisplayRuntime *d, int vsync) {
    zcfg_set_int(d->options.vsync, vsync);
}

void display_set_field_rate(DisplayRuntime *d, int rate) {
    zcfg_set_int(d->options.field_rate, rate);
}

void display_set_scale(DisplayRuntime *d, int scale) {
    zcfg_set_int(d->options.scale, scale);
}

void display_set_integer_aspect(DisplayRuntime *d, int aspect) {
    zcfg_set_int(d->options.integer_aspect, aspect);
}

void display_set_filter(DisplayRuntime *d, int filter) {
    zcfg_set_int(d->options.filter, filter);
}

void display_set_line_blend(DisplayRuntime *d, int mode) {
    zcfg_set_int(d->options.line_blend, mode);
}

void display_set_resolution(DisplayRuntime *d, int value) {
    zcfg_set_int(d->options.resolution, value);
}

bool display_vertex_stage_replaced() {
    return vertex_stage_replaced;
}

void display_cycle_window_mode(DisplayRuntime *d) {
    display_set_window_mode(d, (zp_window_get_mode(d->window) + 1) % 3);
}

void display_on_display_changed(DisplayRuntime *d) {
    apply_display_change(d);
}

void display_set_cutscene_active(DisplayRuntime *d, bool active) {
    if (!d || d->stopped || d->cutscene_active == active)
        return;
    d->cutscene_active = active;
    if (!d->options.cutscene_aspect || zcfg_get_int(d->options.cutscene_aspect) == 0)
        return;
    apply_present(d);
    if (!d->options.resolution || !steady_60(d->options))
        return;
    d->steady_settle = 1.5; /* the pictures of the second in which it changes are of both kinds */
    /* Lines that follow the window: the other shape can be higher or lower in it. */
    if (zcfg_get_int(d->options.resolution) == DISPLAY_RESOLUTION_WINDOW)
        set_chosen_resolution(d);
}
