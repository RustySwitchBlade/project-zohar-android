/* A game session: one run of a game in this process. */
#include "achievement_options.h"
#include "achievements.h"
#include "app.h"
#include "audio_options.h"
#include "autosave.h"
#include "camera_shots.h"
#include "data_folder.h"
#include "debug_wiring.h"
#include "disc_packs.h"
#include "detector_wiring.h"
#include "display.h"
#include "field_options.h"
#include "float_trap.h"
#include "game_menu.h"
#include "heap_trim.h"
#include "input_options.h"
#include "mods.h"
#include "texture_dump.h"
#include "perf_stats.h"
#include "play_log.h"
#include "problem_report.h"
#include "program_controls.h"
#include "save_files.h"
#include "settings_autosave.h"
#include "speed_control.h"
#include "ui_strings.h"
#include "update_options.h"

#include "zohar/za_dev.h"
#include "zohar/zcfg.h"
#include "zohar/zdbg.h"
#include "zohar/zdbg_content.h"
#include "zohar/zdbg_freecam.h"
#include "zohar/zdbg_world.h"
#include "zohar/zfs.h"
#include "zohar/zi.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zp.h"
#include "zohar/zstr.h"
#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"
#include "zohar/zr_views.h"
#include "zohar/zreport.h"
#include "zohar/zrt.h"
#include "zohar/zsettings.h"
#include "zohar/zstep.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#include <xxhash.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

/* How long a notice over the picture stays. */
const uint64_t kNoticeNs = 3000000000ull;
/* The model a gamepad made up by --debug-action input.event has. */
const char kInjectedModel[] = "pad-045e-028e";
const int kInjectedPad = 900;

/* The date of a deterministic run: 2001-01-01 12:00:00 (a Monday) when it starts, then moved
 * on by what the frames have lasted, as a clock moves in real time. Games count play time and
 * seed things from the date. */
ZpDateTime step_date(uint64_t step_ns) {
    const int64_t kDaysTo2001 = 11323; /* 1970-01-01 to 2001-01-01 */
    int64_t seconds = 12 * 3600 + static_cast<int64_t>(step_ns / 1000000000ull);
    int64_t days = kDaysTo2001 + seconds / 86400;
    int64_t of_day = seconds % 86400;
    /* Civil date from a day count since 1970-01-01, in the proleptic Gregorian calendar. */
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t day_of_era = z - era * 146097;
    int64_t year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    int64_t day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    int64_t month_index = (5 * day_of_year + 2) / 153;
    ZpDateTime date;
    date.day = static_cast<int>(day_of_year - (153 * month_index + 2) / 5 + 1);
    date.month = static_cast<int>(month_index < 10 ? month_index + 3 : month_index - 9);
    date.year = static_cast<int>(year_of_era + era * 400 + (date.month <= 2 ? 1 : 0));
    date.hour = static_cast<int>(of_day / 3600);
    date.minute = static_cast<int>(of_day / 60 % 60);
    date.second = static_cast<int>(of_day % 60);
    date.weekday = static_cast<int>((4 + days) % 7); /* 1970-01-01 was a Thursday */
    return date;
}

struct Session {
    ZpWindow *window = nullptr;
    ZrContext *render = nullptr;
    ZdbgOverlay *overlay = nullptr;
    const ZGameModule *game = nullptr;
    bool bug_note_open = false, bug_note_focus = false, bug_note_paused = false;
    int bug_note_close = 0; /* 1 save, 2 cancel: asked by a button, done at the next turn (outside the drawing) */
    char bug_note_text[4096] = {};
    DebugWiring *debug = nullptr;
    DisplayRuntime *display = nullptr;
    int log = 0;
    bool step = false;
    bool replay = false;   /* a recording plays: like --step, no real-time judgement */
    bool no_input = false; /* the pads stay at rest for the whole run */
    std::string capture_path;
    bool capture_window = false;          /* captures hold the window with the overlay */
    bool capture_outputs = false;         /* captures also write the extra outputs (hidden runs) */
    std::vector<uint64_t> capture_frames; /* the listed frames to capture, in order */
    size_t capture_next = 0;              /* the first of them not written yet */
    uint64_t capture_every = 0;           /* one capture every this many frames, 0 for none */
    uint64_t capture_every_next = 0;      /* the next of those, 0 for none */
    InputRuntime *input = nullptr;
    AudioRuntime *audio = nullptr;        /* the sound options: levels, output device, muting in the background */
    GameMenu *menu = nullptr;             /* the settings over the game, null without a window */
    SettingsAutosave *autosave = nullptr; /* writes the settings file at each change */
    /* video.pause_unfocused, followed in a session with a window that a person uses: never in
     * a hidden or a deterministic run, whose windows have no focus to lose. */
    ZcfgOption *pause_unfocused = nullptr;
    ZcfgOption *background_gamepad_option = nullptr; /* input.background_gamepad */
    bool unfocused = false;            /* the window lost the focus and has not had it back */
    bool background_gamepad = false;   /* gamepad events allowed while the window has lost the focus */
    bool background_execution = false; /* OS background CPU/timer throttling opted out while running unfocused */
    uint64_t shot_frame = 0; /* the logic frame at which a camera shot asked for in a pause is saved, 0 for none */
    bool pause_loop = false; /* a pause loop of the main turn holds the sound outputs paused */
    /* The window is one a person looks at: pictures are presented only while it can be seen. */
    bool follow_window = false;
    FILE *picture_hashes = nullptr;  /* --picture-hashes */
    bool replay_every_frame = false; /* --replay-every-frame */
    PerfStats *stats = nullptr;      /* the statistics line and the Performance panel */
    PlayLog *play_log = nullptr;     /* the play before a problem, in the log (play_log.h) */
    uint64_t session_start_ns = 0;
    DiscPacks *disc_packs = nullptr; /* the packs of the game's discs, looked for again while a disc is waited for */
    int disc_wait = 0;               /* the disc the game waits for (1 for the first), 0 for none */
    ProgramControls *controls =
        nullptr;        /* the program's own controls: the keys and buttons of overlay, settings, ... */
    /* The short lines over the picture (an automatic save, a profile switched, a gamepad came), in
     * the order they came, each until its time. */
    std::vector<std::pair<std::string, uint64_t>> notices;
    std::mutex pending_notices_mutex;
    std::vector<std::string> pending_notices; /* notices queued from game threads for the next main turn */
    std::vector<std::string> notices_shown;   /* what the overlay shows now */
    std::map<int, std::string> pad_names;     /* the connected gamepads by device, for the notice when one goes */
    AutosaveRuntime *game_autosave = nullptr; /* the automatic save of the game */
    AchievementsRun *achievements = nullptr;  /* RetroAchievements, null while they are off */
    const AchievementOptions *achievement_options = nullptr;
    bool overlay_set = false;                 /* the render context currently holds a non-null overlay list */
    bool debug_geometry_set = false;          /* the render context currently holds world debug geometry */
};

/* Whether a button of a gamepad drives a control of the game in the profile in effect for that
 * gamepad: then it belongs to the game and a program control on it (the guide button's opening of
 * the settings page) does not act. */
bool game_binds(void *user, int device, const ZiBinding &source) {
    Session *s = static_cast<Session *>(user);
    if (!s->input)
        return false;
    char model[32] = "";
    std::string id = zp_gamepad_model(device, model, sizeof(model)) == Z_OK && model[0] ? model : ZI_PROFILE_GAMEPAD;
    for (const ZiBinding &b : input_bindings_in_effect(s->input, id)) {
        if (b.source == source.source && b.code == source.code && !b.source2)
            return true;
    }
    return false;
}

/* The overlay's notices, one under the other: the disc the game waits for, the notices that have not
 * run out, and the free camera's speed for a moment after the wheel changed it. */
void refresh_notices(Session *s) {
    if (!s->overlay)
        return;
    const uint64_t now = zp_time_ns();
    std::vector<std::string> queued;
    {
        std::lock_guard<std::mutex> lock(s->pending_notices_mutex);
        queued.swap(s->pending_notices);
    }
    for (const std::string &text : queued) {
        const uint64_t until = now + kNoticeNs;
        auto same = std::find_if(s->notices.begin(), s->notices.end(),
                                 [&text](const std::pair<std::string, uint64_t> &n) { return n.first == text; });
        if (same != s->notices.end())
            same->second = until;
        else
            s->notices.emplace_back(text, until);
    }
    std::vector<std::string> want;
    if (s->disc_wait)
        want.push_back(ui_format("session.disc_wait", {std::to_string(s->disc_wait)}));
    s->notices.erase(std::remove_if(s->notices.begin(), s->notices.end(),
                                    [now](const std::pair<std::string, uint64_t> &n) { return now >= n.second; }),
                     s->notices.end());
    for (const auto &notice : s->notices)
        want.push_back(notice.first);
    char camera[96];
    if (zdbg_freecam_notice(now, camera, sizeof(camera)))
        want.push_back(camera);
    if (want != s->notices_shown) {
        s->notices_shown = want;
        std::vector<const char *> texts;
        for (const std::string &text : want)
            texts.push_back(text.c_str());
        zdbg_overlay_set_notices(s->overlay, texts.data(), static_cast<int>(texts.size()));
    }
}

/* A notice that is shown already keeps its place and starts its time again. */
void show_notice(Session *s, const std::string &text) {
    const uint64_t until = zp_time_ns() + kNoticeNs;
    auto same = std::find_if(s->notices.begin(), s->notices.end(),
                             [&text](const std::pair<std::string, uint64_t> &n) { return n.first == text; });
    if (same != s->notices.end())
        same->second = until;
    else
        s->notices.emplace_back(text, until);
    refresh_notices(s);
}

/* The bug note: the overlay's page shows a text field while the note is open. */
void draw_bug_note_page(void *user);
void close_bug_note(Session *s, bool save) {
    if (!s->bug_note_open)
        return;
    s->bug_note_open = false;
    zdbg_overlay_set_page_open(s->overlay, false);
    if (save) {
        char result[512] = {};
        /* The state only while the game's threads are held: a running game could change its memory under the copy. */
        const bool with_state = zrt_clock_holding();
        int rc = problem_report_save(s->bug_note_text, with_state, result, sizeof(result));
        zlog_write(s->log, ZLOG_INFO, "bug note saved (%s, %s): %s", rc == Z_OK ? "ok" : "partly",
                   with_state ? "with the state" : "without the state, the game was not paused", result);
        show_notice(s, result);
    }
    s->bug_note_text[0] = 0;
    if (s->bug_note_paused && zrt_clock_paused())
        zdbg_action_request("speed.resume");
    s->bug_note_paused = false;
}

void open_bug_note(Session *s) {
    s->bug_note_open = true;
    s->bug_note_focus = true;
    s->bug_note_paused = false;
    if (!zrt_clock_paused() && zdbg_game_changes_allowed() && zrt_clock_mode() != ZRT_CLOCK_STEP) {
        zdbg_action_request("speed.pause");
        s->bug_note_paused = true;
    }
    zdbg_overlay_set_page(s->overlay, "bugnote.title", draw_bug_note_page, s);
    zdbg_overlay_set_page_open(s->overlay, true);
}

void draw_bug_note_page(void *user) {
    Session *s = static_cast<Session *>(user);
    char where[256] = {};
    problem_where_text(s->game, where, sizeof(where));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("%s", ui_text("bugnote.hint"));
    ImGui::TextWrapped("%s", ui_format("bugnote.where", {where}).c_str());
    ImGui::PopStyleColor();
    ImGui::TextUnformatted(ui_text("bugnote.field"));
    if (s->bug_note_focus) {
        ImGui::SetKeyboardFocusHere();
        s->bug_note_focus = false;
    }
    ImGui::InputTextMultiline("##bugnote", s->bug_note_text, sizeof(s->bug_note_text), ImVec2(-1.0f, 160.0f));
    if (ImGui::Button(ui_text("bugnote.save")))
        s->bug_note_close = 1;
    ImGui::SameLine();
    if (ImGui::Button(ui_text("bugnote.cancel")))
        s->bug_note_close = 2;
}

/* Once per turn, also while the game is held: does what the note's buttons asked, and drops a note whose page was
 * closed another way. */
void bug_note_turn(Session *s) {
    if (!s->bug_note_open)
        return;
    int ask = s->bug_note_close;
    s->bug_note_close = 0;
    if (ask == 0 && !zdbg_overlay_page_open(s->overlay))
        ask = 2;
    if (ask)
        close_bug_note(s, ask == 1);
}

/* Whether the settings or the overlay have the keyboard and the gamepads, and the game sees the pads at rest. The
 * debug panels alone leave the input with the game. */
bool input_taken(Session *s) {
    return game_menu_is_open(s->menu) || (s->overlay && zdbg_overlay_takes_input(s->overlay));
}

/* The capture path with the frame number in place of a %d (with an optional zero-padded width). */
std::string capture_name(const std::string &pattern, uint64_t frame) {
    size_t at = pattern.find('%');
    while (at != std::string::npos) {
        size_t end = at + 1;
        while (end < pattern.size() && pattern[end] >= '0' && pattern[end] <= '9')
            end++;
        if (end < pattern.size() && pattern[end] == 'd') {
            char number[32];
            std::snprintf(number, sizeof(number), ("%" + pattern.substr(at + 1, end - at - 1) + "llu").c_str(),
                          static_cast<unsigned long long>(frame));
            return pattern.substr(0, at) + number + pattern.substr(end + 1);
        }
        at = pattern.find('%', at + 1);
    }
    return pattern;
}

bool ends_with(const std::string &text, const char *suffix) {
    size_t n = std::strlen(suffix);
    if (text.size() < n)
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = text[text.size() - n + i];
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
        if (c != suffix[i])
            return false;
    }
    return true;
}

/* A picture read for a capture: RGBA, row by row from the top. */
struct Picture {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
};

/* A whole source of zr_target_read_from at its own size: the game target as rendered, at the
 * internal resolution. */
Picture read_source(ZrContext *render, int source) {
    Picture p;
    if (zr_target_size(render, source, 0, &p.width, &p.height) != Z_OK)
        return p;
    p.rgba.resize(static_cast<size_t>(p.width) * p.height * 4);
    if (zr_target_read_from(render, source, 0, 0, 0, p.width, p.height, p.rgba.data()) != Z_OK)
        p.rgba.clear();
    return p;
}

/* The game target of the last executed frame, as rendered (512 x 448 at the original internal
 * resolution, the chosen size otherwise). Empty when it cannot be read. */
Picture read_game_picture(ZrContext *render) {
    return read_source(render, ZR_SOURCE_FRAME);
}

/* The picture a capture saves: the game target, or the picture of the debug views while one is on
 * (zr_views.h). The hash of a run always reads the game target (read_game_picture). */
Picture read_capture_picture(ZrContext *render) {
    return read_source(render, ZR_SOURCE_VIEW);
}

/* What the window shows, the overlay included. Empty when there is no window. */
Picture read_window_picture(ZrContext *render) {
    Picture p;
    if (zr_context_read_window(render, &p.width, &p.height, nullptr) != Z_OK)
        return p;
    p.rgba.resize(static_cast<size_t>(p.width) * p.height * 4);
    if (zr_context_read_window(render, &p.width, &p.height, p.rgba.data()) != Z_OK)
        p.rgba.clear();
    return p;
}

/* Writes the picture as PNG when the name ends in .png, as PPM otherwise. */
bool write_picture(const std::string &path, const Picture &picture, int log) {
    const std::vector<uint8_t> &rgba = picture.rgba;
    std::vector<uint8_t> rgb(static_cast<size_t>(picture.width) * picture.height * 3);
    for (size_t i = 0, j = 0; i < rgba.size(); i += 4, j += 3)
        std::memcpy(&rgb[j], &rgba[i], 3);
    bool written = false;
    if (ends_with(path, ".png")) {
        written = stbi_write_png(path.c_str(), picture.width, picture.height, 3, rgb.data(), picture.width * 3) != 0;
    } else if (std::FILE *f = std::fopen(path.c_str(), "wb")) {
        std::fprintf(f, "P6\n%d %d\n255\n", picture.width, picture.height);
        written = std::fwrite(rgb.data(), 1, rgb.size(), f) == rgb.size();
        written = std::fclose(f) == 0 && written;
    }
    if (!written)
        zlog_write(log, ZLOG_WARN, "the capture '%s' could not be written", path.c_str());
    return written;
}

/* The name of a picture beside another: the suffix before the extension of the other's name. */
std::string beside_name(const std::string &path, const char *suffix) {
    const size_t slash = path.find_last_of("/\\"), dot = path.find_last_of('.');
    const size_t at = dot != std::string::npos && (slash == std::string::npos || dot > slash) ? dot : path.size();
    return path.substr(0, at) + suffix + path.substr(at);
}

/* The free camera's "Save camera shot". A paused game shows a moved camera only in the frames after it: it
 * runs two logic frames first, so that the picture and the pose belong together (camera_shot_turn). */
int save_camera_shot(void *user, const ZdbgFreecamPose *pose, char *result, size_t size) {
    Session *s = static_cast<Session *>(user);
    if (pose && zrt_clock_holding() && s->shot_frame == 0) {
        s->shot_frame = zrt_clock_frame_count() + 2;
        zrt_clock_step(2);
        std::snprintf(result, size, "the shot is saved after two logic frames");
        return Z_OK;
    }
    s->shot_frame = 0;
    std::string text = ui_text("freecam.shot.no_world");
    int status = Z_ERROR_NOT_FOUND;
    if (pose)
        status = camera_shot_save(
            s->game, *pose,
            [s](const std::string &path) {
                const Picture picture = read_game_picture(s->render);
                if (picture.rgba.empty() || !write_picture(path, picture, s->log))
                    return false;
                /* The world layers are drawn over the window, never into the game picture: with one on, the
                 * window's picture goes beside it, with the layers (and the panels on screen). */
                if (zdbg_world_any_on()) {
                    const Picture window = read_window_picture(s->render);
                    if (!window.rgba.empty())
                        write_picture(beside_name(path, "-window"), window, s->log);
                }
                return true;
            },
            &text);
    std::snprintf(result, size, "%s", text.c_str());
    show_notice(s, text);
    return status;
}

void camera_shot_turn(Session *s) {
    if (s->shot_frame != 0 && zrt_clock_frame_count() >= s->shot_frame)
        zdbg_action_request("freecam.save");
}

/* The picture of an extra output of the game target, for a person. Empty when there is none.
 *   motion      red and green 128 plus 8 per pixel of motion in x and y (clamped), blue 128
 *   normal      x, y and z of the normal from -1 to 1 as 0 to 254 in red, green and blue, black
 *               where no surface wrote one
 *   base color  as written
 *   id          a color of its own for each identity, made from its bits, black for none
 *   reflect     as written: the share of the reflection in red */
Picture read_output_picture(ZrContext *render, int kind) {
    Picture p;
    if (zr_target_read_output(render, kind, &p.width, &p.height, nullptr) != Z_OK)
        return p;
    const size_t pixels = static_cast<size_t>(p.width) * p.height;
    std::vector<uint8_t> raw(pixels * static_cast<size_t>(zr_gpu_format_bytes(zr_gpu_output_format(kind))));
    if (zr_target_read_output(render, kind, nullptr, nullptr, raw.data()) != Z_OK)
        return p;
    p.rgba.assign(pixels * 4, 255);
    if (kind == ZR_GPU_OUTPUT_BASE_COLOR) {
        for (size_t i = 0; i < pixels * 4; i++)
            p.rgba[i] = (i % 4 == 3) ? 255 : raw[i];
        return p;
    }
    if (kind == ZR_GPU_OUTPUT_REFLECT) {
        for (size_t i = 0; i < pixels; i++) {
            p.rgba[i * 4] = raw[i * 2];
            p.rgba[i * 4 + 1] = raw[i * 2 + 1];
            p.rgba[i * 4 + 2] = 0;
        }
        return p;
    }
    if (kind == ZR_GPU_OUTPUT_ID) {
        for (size_t i = 0; i < pixels; i++) {
            uint64_t id = 0;
            std::memcpy(&id, &raw[i * 8], 8);
            /* A mix of the bits, so that neighbouring identities differ in color. */
            uint64_t h = id * 0x9E3779B97F4A7C15ull;
            h ^= h >> 29;
            for (int k = 0; k < 3; k++)
                p.rgba[i * 4 + k] = id ? static_cast<uint8_t>(64 + ((h >> (k * 8)) & 0xBF)) : 0;
        }
        return p;
    }
    std::vector<uint16_t> lanes(raw.size() / 2);
    std::memcpy(lanes.data(), raw.data(), raw.size());
    auto half = [](uint16_t h) {
        const int exponent = (h >> 10) & 31, mantissa = h & 1023;
        if (exponent == 31)
            return 0.0f;
        const float value = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24)
                                          : std::ldexp(static_cast<float>(mantissa | 1024), exponent - 25);
        return (h & 0x8000) ? -value : value;
    };
    if (kind == ZR_GPU_OUTPUT_NORMAL) {
        for (size_t i = 0; i < pixels; i++) {
            uint32_t w = 0;
            std::memcpy(&w, &raw[i * 4], 4);
            const bool written = ((w >> 30) & 3u) != 0;
            for (int k = 0; k < 3; k++) {
                const float n = static_cast<float>((w >> (k * 10)) & 1023u) / 1023.0f * 2.0f - 1.0f;
                p.rgba[i * 4 + k] = written ? static_cast<uint8_t>(std::clamp(n, -1.0f, 1.0f) * 127.0f + 127.5f) : 0;
            }
        }
        return p;
    }
    auto level = [](float v) { return static_cast<uint8_t>(std::clamp(128.0f + 8.0f * v, 0.0f, 255.0f) + 0.5f); };
    for (size_t i = 0; i < pixels; i++) {
        p.rgba[i * 4] = level(half(lanes[i * 2]));
        p.rgba[i * 4 + 1] = level(half(lanes[i * 2 + 1]));
        p.rgba[i * 4 + 2] = 128;
    }
    return p;
}

/* The name of an output's picture beside a capture: NAME.motion.png for NAME.png. */
std::string output_name(const std::string &capture, const char *kind) {
    const size_t slash = capture.find_last_of('/'), dot = capture.find_last_of('.');
    const size_t at = dot != std::string::npos && (slash == std::string::npos || dot > slash) ? dot : capture.size();
    return capture.substr(0, at) + "." + kind + capture.substr(at);
}

/* Writes the captures that are due once the given number of frames has been submitted. A
 * capture whose frame went by between two turns gets the picture of the frame submitted last.
 * The read waits for the render thread to draw it, so the picture of frame N is the same with
 * and without the thread. */
void take_captures(Session *s, uint64_t frames) {
    Picture picture;
    bool read = false;
    for (;;) {
        uint64_t due = UINT64_MAX;
        if (s->capture_next < s->capture_frames.size())
            due = s->capture_frames[s->capture_next];
        if (s->capture_every_next > 0 && s->capture_every_next < due)
            due = s->capture_every_next;
        if (due > frames)
            return;
        if (!read) {
            picture = s->capture_window ? read_window_picture(s->render) : read_capture_picture(s->render);
            read = true;
        }
        if (!picture.rgba.empty()) {
            write_picture(capture_name(s->capture_path, due), picture, s->log);
            if (s->capture_outputs) {
                static const char *const kNames[ZR_GPU_OUTPUT_KINDS] = {"motion", "normal", "base", "id", "reflect"};
                for (int kind = 0; kind < ZR_GPU_OUTPUT_KINDS; kind++) {
                    const Picture output = read_output_picture(s->render, kind);
                    if (!output.rgba.empty())
                        write_picture(output_name(capture_name(s->capture_path, due), kNames[kind]), output, s->log);
                }
            }
        } else
            zlog_write(s->log, ZLOG_WARN, "the picture for the capture at frame %llu cannot be read",
                       static_cast<unsigned long long>(due));
        while (s->capture_next < s->capture_frames.size() && s->capture_frames[s->capture_next] <= due)
            s->capture_next++;
        if (s->capture_every_next == due)
            s->capture_every_next += s->capture_every;
    }
}

/* Under the address sanitizer the free memory of the range and the guards behind its blocks are
 * poisoned. The hash reads every committed byte, so its copy is not checked there. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define APP_RANGE_COPY_UNCHECKED 1
#endif
#endif
#ifdef APP_RANGE_COPY_UNCHECKED
__attribute__((no_sanitize("address"))) void copy_range(void *dst, const uint8_t *src, size_t n) {
    volatile uint8_t *d = static_cast<volatile uint8_t *>(dst);
    const volatile uint8_t *s = src;
    for (size_t i = 0; i < n; i++)
        d[i] = s[i];
}
#else
void copy_range(void *dst, const uint8_t *src, size_t n) {
    std::memcpy(dst, src, n);
}
#endif

/* A hash of the game memory in use that does not depend on where the process's memory lies.
 * Runtime structures in the range hold host pointers, and their values change from run to run
 * with address space randomisation. Every aligned 64-bit word that has the form of a user space
 * pointer is therefore hashed as a marker, with its offset when it points into the range. The
 * range itself and the game's strings lie at the same addresses in every run (zmem_reserve and
 * the game's text tables), because records that reuse memory without clearing it keep parts of
 * such addresses in bytes they do not write, and no marker can find those parts. */
uint64_t hash_game_memory(size_t bytes) {
    const uint8_t *base = static_cast<const uint8_t *>(zmem_range_base());
    uintptr_t first = reinterpret_cast<uintptr_t>(base);
    uintptr_t last = first + zmem_range_size();
#ifdef _WIN32
    /* On Windows x64, heap allocations (such as ZrImage * stored in frame records) commonly land
     * between 4 GiB and 16 TiB (below 0x100000000000). Check mapped regions via VirtualQuery with
     * a single-region cache so heap pointers are masked without false positives on plain integers. */
    uintptr_t cached_base = 0;
    uintptr_t cached_end = 0;
    bool cached_committed = false;
    auto is_low_host_pointer = [&](uint64_t w) -> bool {
        if (w < 0x100000000ull || w >= 0x100000000000ull)
            return false;
        uintptr_t addr = static_cast<uintptr_t>(w);
        if (addr >= cached_base && addr < cached_end)
            return cached_committed;
        MEMORY_BASIC_INFORMATION mbi = {};
        if (VirtualQuery(reinterpret_cast<const void *>(addr), &mbi, sizeof(mbi)) == 0)
            return false;
        cached_base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        cached_end = cached_base + mbi.RegionSize;
        cached_committed = mbi.State == MEM_COMMIT;
        return cached_committed;
    };
#endif
    XXH3_state_t *state = XXH3_createState();
    XXH3_64bits_reset(state);
    std::vector<uint64_t> words(8192);
    for (size_t at = 0; at < bytes; at += words.size() * 8) {
        size_t n = std::min(words.size() * 8, bytes - at);
        copy_range(words.data(), base + at, n);
        for (size_t i = 0; i < n / 8; i++) {
            uint64_t w = words[i];
            if (w >= first && w < last)
                words[i] = 0x5a4d454d00000000ull | (w - first); /* a pointer into the range */
            else if (w >= 0x100000000000ull && w < 0x800000000000ull)
                words[i] = 0x5a484f5354000000ull; /* a pointer elsewhere */
#ifdef _WIN32
            else if (is_low_host_pointer(w))
                words[i] = 0x5a484f5354000000ull; /* a Windows heap/image pointer below 16 TiB */
#endif
        }
        XXH3_64bits_update(state, words.data(), n);
    }
    uint64_t hash = XXH3_64bits_digest(state);
    XXH3_freeState(state);
    return hash;
}

/* Hide the mouse cursor over the game window during gameplay (in windowed, borderless, and
 * exclusive fullscreen modes) whenever the window has focus and neither the settings menu nor the
 * debug overlay is open. Restore it immediately on focus loss or when opening UI. */
void update_cursor(Session *s) {
    if (!s->window || !s->follow_window)
        return;
    if (zp_window_relative_mouse(s->window))
        return;
    const bool ui_open = game_menu_is_open(s->menu) || (s->overlay && zdbg_overlay_active(s->overlay));
    const bool focused = !s->unfocused && zp_window_focused(s->window);
    zp_set_cursor_visible(ui_open || !focused);
}

/* One event of the platform layer. Returns false for the request to quit. */
bool handle_event(Session *s, ZpEvent &event) {
    if (event.type == ZP_EVENT_FOCUS_LOST) {
        s->unfocused = true;
        update_cursor(s);
    }
    if (event.type == ZP_EVENT_FOCUS_GAINED) {
        s->unfocused = false;
        update_cursor(s);
    }
    if (s->unfocused && !s->background_gamepad && event.type == ZP_EVENT_GAMEPAD_BUTTON && event.c)
        return true;
    const bool press = event.type == ZP_EVENT_KEY_DOWN || event.type == ZP_EVENT_TEXT ||
                       event.type == ZP_EVENT_MOUSE_WHEEL || (event.type == ZP_EVENT_MOUSE_BUTTON && event.b) ||
                       (event.type == ZP_EVENT_GAMEPAD_BUTTON && event.c);
    const bool release = event.type == ZP_EVENT_KEY_UP || (event.type == ZP_EVENT_MOUSE_BUTTON && !event.b) ||
                         (event.type == ZP_EVENT_GAMEPAD_BUTTON && !event.c);
    /* A row of the settings that waits for a new binding takes the presses first. */
    if (game_menu_capturing(s->menu) &&
        (press || event.type == ZP_EVENT_KEY_UP || event.type == ZP_EVENT_MOUSE_BUTTON ||
         event.type == ZP_EVENT_MOUSE_MOVE || event.type == ZP_EVENT_GAMEPAD_BUTTON ||
         event.type == ZP_EVENT_GAMEPAD_AXIS)) {
        if (event.type != ZP_EVENT_MOUSE_MOVE)
            zi_handle_event(&event);
        if (s->overlay && (event.type == ZP_EVENT_KEY_UP || (event.type == ZP_EVENT_MOUSE_BUTTON && !event.b)))
            zdbg_overlay_event(s->overlay, &event);
        if (s->controls && release)
            program_controls_event(s->controls, &event, true);
        return true;
    }
    /* The free camera's mouse look and orbit keep the mouse until the button is let go. */
    if (zdbg_freecam_event(&event, ZDBG_FREECAM_BEFORE_OVERLAY)) {
        /* The overlay and program controls saw the button go down before the camera took the drag:
         * let them see the release too, or ImGui keeps that button held as an external click and
         * program_controls keeps it stuck held. */
        if (event.type == ZP_EVENT_MOUSE_BUTTON && !event.b) {
            if (s->overlay)
                zdbg_overlay_event(s->overlay, &event);
            if (s->controls)
                program_controls_event(s->controls, &event, true);
        }
        return true;
    }
    bool used = false;
    if (s->overlay) {
        if (!game_menu_is_open(s->menu) || zdbg_overlay_page_open(s->overlay))
            used = zdbg_overlay_event(s->overlay, &event);
        else if (release)
            zdbg_overlay_event(s->overlay, &event);
    }
    /* Then the settings over the game. The game gets no press while they are open, also none that they have no use
     * for; what is let go and the sticks' travel go on, so that nothing stays held. */
    if (game_menu_is_open(s->menu)) {
        if (!used) {
            if (game_menu_event(s->menu, &event) && press)
                return true;
            used = press || event.type == ZP_EVENT_GAMEPAD_AXIS;
        } else if (release) {
            /* Releases still reach the settings overlay even if a debug panel captured the pointer or
             * keyboard, so a held value arrow or RmlUi button cannot stay stuck repeating. */
            game_menu_event(s->menu, &event);
        }
    }
    if (event.type == ZP_EVENT_RESIZED)
        zr_context_resize(s->render, event.a, event.b);
    if (event.type == ZP_EVENT_DISPLAY_CHANGED) {
        if (s->display)
            display_on_display_changed(s->display);
        speed_on_display_changed();
    }
    /* The program's own controls (program_controls.h): the overlay, the settings page, the window mode,
     * the tester tools' speed keys and the free camera, and whatever else is registered there. A press
     * that one of them uses goes no further. */
    if (s->controls && program_controls_event(s->controls, &event, used))
        return true;
    /* While the free camera flies, the keys, buttons and sticks it uses do not reach the game. */
    if (!used && zdbg_freecam_event(&event, ZDBG_FREECAM_AFTER_OVERLAY))
        return true;
    std::string gone; /* the name of the gamepad that was removed */
    if (event.type == ZP_EVENT_GAMEPAD_ADDED) {
        char name[128] = "";
        zp_gamepad_name(event.a, name, sizeof(name));
        s->pad_names[event.a] = name;
    }
    if (event.type == ZP_EVENT_GAMEPAD_REMOVED) {
        zlog_write(s->log, ZLOG_INFO, "gamepad disconnected (device %d)", event.a);
        gone = s->pad_names.count(event.a) ? s->pad_names[event.a] : "";
        s->pad_names.erase(event.a);
    }
    /* Device changes, releases, stick travel and focus loss always reach the input module so no
     * key, button or axis can stay stuck held when the overlay or settings close. */
    if (!used || release || event.type == ZP_EVENT_GAMEPAD_ADDED || event.type == ZP_EVENT_GAMEPAD_REMOVED ||
        event.type == ZP_EVENT_GAMEPAD_AXIS || event.type == ZP_EVENT_FOCUS_LOST)
        zi_handle_event(&event);
    /* A line over the picture says which gamepad came or went, and for a new one which pad it drives. */
    if (event.type == ZP_EVENT_GAMEPAD_ADDED) {
        const int port = zi_gamepad_port(event.a);
        const int player = zp_gamepad_player_index(event.a);
        const std::string &name = s->pad_names[event.a];
        zlog_write(s->log, ZLOG_INFO, "gamepad connected: %s (device %d, model %s, player %d, pad %d)", name.c_str(),
                   event.a, event.text[0] ? event.text : "unknown", player, port >= 0 ? port + 1 : 0);
        show_notice(s, port >= 0 ? ui_format("session.gamepad.connected", {name, std::to_string(port + 1)})
                                 : ui_format("session.gamepad.connected_free", {name}));
    } else if (event.type == ZP_EVENT_GAMEPAD_REMOVED) {
        show_notice(s, gone.empty() ? std::string(ui_text("session.gamepad.disconnected_unknown"))
                                    : ui_format("session.gamepad.disconnected", {gone}));
    }
    return event.type != ZP_EVENT_QUIT;
}

/* While the game keeps running in the background (video.pause_unfocused is off), opt out of OS
 * background CPU/timer throttling (e.g. Windows 11 EcoQoS) and, when the player has opted in
 * (input.background_gamepad), keep delivering controller inputs for multi-monitor setups. Keyboard
 * and mouse still follow window focus. */
void update_background_gamepad(Session *s) {
    const bool run_unfocused = s->pause_unfocused && !zcfg_get_bool(s->pause_unfocused);
    if (run_unfocused != s->background_execution) {
        s->background_execution = run_unfocused;
        zp_set_background_execution(run_unfocused);
    }
    const bool allow = run_unfocused && s->background_gamepad_option && !s->no_input && !s->replay &&
                       zcfg_get_bool(s->background_gamepad_option);
    if (allow == s->background_gamepad)
        return;
    s->background_gamepad = allow;
    zp_gamepad_set_background_events(allow);
}

/* While the window has lost the focus and video.pause_unfocused is on, the game stops here, on
 * the thread that runs it: no logic frame, no new picture, and the sound outputs paused. Events
 * are still taken, a few times a second, so that the focus coming back, a quit or a change of
 * the window reach the program. The frame clock then forgets the pause, as after a long load.
 * Returns false when the program is asked to quit. */
bool pause_while_unfocused(Session *s) {
    if (!s->pause_unfocused || !s->unfocused || !zcfg_get_bool(s->pause_unfocused))
        return true;
    update_background_gamepad(s);
    update_cursor(s);
    zlog_write(s->log, ZLOG_INFO, "the window lost the focus: the game pauses until it has it back");
    za_dev_pause_outputs(true);
    detectors_pause(true, "paused while the window has lost the focus");
    s->pause_loop = true;
    bool keep_running = true;
    while (keep_running && s->unfocused && zcfg_get_bool(s->pause_unfocused)) {
        zp_sleep_until_ns(zp_time_ns() + 50000000ull);
        ZpEvent event;
        while (zp_poll_event(&event))
            keep_running = handle_event(s, event) && keep_running;
        settings_autosave_flush(s->autosave);
    }
    s->pause_loop = false;
    if (!zrt_clock_paused())
        za_dev_pause_outputs(false);
    detectors_pause(false, nullptr);
    zrt_clock_restart();
    zlog_write(s->log, ZLOG_INFO, "the game goes on");
    return keep_running;
}

/* zp_set_window_hold_callback: while Windows holds the thread of the window in its own loop (the
 * user moves or resizes the window by its frame, or has its system menu open), the game cannot run,
 * and the sound, which runs on threads of its own, would go on without it: a scene's voices and
 * music would end ahead of its pictures by the time of every hold. So the game pauses as when the
 * window loses the focus: the sound outputs stop at once from inside that loop, and when the
 * program's code runs again they play on and the frame clock forgets the hold. A pause loop that
 * already holds the outputs keeps them as they are. */
void window_held(void *user, bool held) {
    Session *s = static_cast<Session *>(user);
    if (held) {
        zlog_write(s->log, ZLOG_INFO, "the window is moved or resized: the game pauses until it is let go");
        if (!s->pause_loop)
            za_dev_pause_outputs(true);
        detectors_pause(true, "paused while the window is moved or resized");
        return;
    }
    if (!s->pause_loop && !zrt_clock_paused())
        za_dev_pause_outputs(false);
    detectors_pause(false, nullptr);
    zrt_clock_restart();
    zlog_write(s->log, ZLOG_INFO, "the game goes on");
}

/* zp_set_surface_callback: Android takes the window's surface away while the program is not in front,
 * and holds this thread until it is back. The renderer lets go of the surface before it goes and takes
 * the window's new one afterwards. In between the game stands still as during a hold of the window:
 * the sound outputs stop and, afterwards, the frame clock forgets the time. */
void surface_changed(void *user, bool present) {
    Session *s = static_cast<Session *>(user);
    if (!s->render)
        return;
    if (!present) {
        play_log_pause(s->play_log, "the program left the front");
        zlog_write(s->log, ZLOG_INFO, "the program leaves the front: the game pauses and lets go of the window's surface");
        if (!s->pause_loop)
            za_dev_pause_outputs(true);
        detectors_pause(true, "paused while the program is not in front");
        zr_context_set_window(s->render, nullptr, 0, 0);
        return;
    }
    ZpNativeHandle native = {};
    int width = 0, height = 0;
    zp_window_get_drawable(s->window, &width, &height, nullptr);
    if (zp_window_native_handle(s->window, &native) != Z_OK ||
        !zr_context_set_window(s->render, &native, width, height))
        zlog_write(s->log, ZLOG_ERROR, "the window's surface did not come back: the game goes on without a picture");
    if (!s->pause_loop)
        za_dev_pause_outputs(false);
    detectors_pause(false, nullptr);
    zrt_clock_restart();
    play_log_resume(s->play_log);
    zlog_write(s->log, ZLOG_INFO, "the program is in front again: the game goes on");
}

/* Tells the overlay where the game picture is in the window, for the world layers. */
void set_picture_rect(Session *s) {
    int x = 0, y = 0, width = 0, height = 0;
    zr_context_picture_rect(s->render, &x, &y, &width, &height);
    zdbg_overlay_set_picture_rect(s->overlay, x, y, width, height);
    zdbg_overlay_set_picture_width(s->overlay, zr_context_picture_width(s->render));
}

/* Builds the overlay and gives it to the renderer, with the world drawing's geometry that the
 * scene in front hides. Both go with the next frame the game draws, from the camera this turn sees.
 * When only passive status/notice text is shown and unchanged, keep the cached overlay list on the
 * renderer without calling zr_context_finish() or rebuilding ImGui every turn. */
void set_overlay(Session *s) {
    const bool drawn = zdbg_overlay_drawn(s->overlay);
    if (!drawn) {
        if (s->overlay_set) {
            zr_context_set_overlay(s->render, nullptr);
            s->overlay_set = false;
        }
    } else {
        const bool needs_build = zdbg_overlay_needs_build(s->overlay);
        if (needs_build || !s->overlay_set) {
            if (needs_build)
                zr_context_finish(s->render);
            zr_context_set_overlay(s->render, zdbg_overlay_build(s->overlay));
            s->overlay_set = true;
        }
    }
    const bool world_on = zdbg_world_any_on();
    if (world_on || s->debug_geometry_set) {
        zr_context_set_debug_geometry(s->render, world_on ? zdbg_world_geometry() : nullptr);
        s->debug_geometry_set = world_on;
    }
}

/* While the game is paused (the Speed panel, its keys or a speed action), the game's threads wait
 * here between two logic frames. The window keeps showing the last picture with the overlay, which
 * stays usable. Events, the requests that resume or step the game and the settings are taken
 * about sixty times a second. The sound outputs are paused with the game and stay paused while it
 * runs the frames of a step. The frame clock then forgets the pause. Returns false when the
 * program is asked to quit. */
bool hold_while_paused(Session *s) {
    if (!debug_holding(s->debug))
        return true;
    zlog_write(s->log, ZLOG_INFO, "the game holds at logic frame %llu",
               static_cast<unsigned long long>(zrt_clock_frame_count()));
    za_dev_pause_outputs(true);
    s->pause_loop = true;
    bool keep_running = true;
    while (keep_running) {
        const uint64_t start = zp_time_ns();
        update_background_gamepad(s);
        ZpEvent event;
        while (zp_poll_event(&event))
            keep_running = handle_event(s, event) && keep_running;
        detectors_held_turn();
        bug_note_turn(s);
        zdbg_freecam_turn(zp_time_ns(), input_taken(s));
        if (s->overlay) {
            zi_set_blocked(s->no_input || input_taken(s));
            set_picture_rect(s);
            game_menu_turn(s->menu);
            keep_running = keep_running && !game_menu_quits(s->menu);
            set_overlay(s);
            zr_context_present_last(s->render);
        }
        /* After the overlay: a camera shot saved after the frames of a step reads the window of the frame
         * the game holds at, with the world layers of that frame. */
        camera_shot_turn(s);
        debug_hold_turn(s->debug);
        if (!debug_holding(s->debug))
            break;
        update_cursor(s);
        /* A capture asked for at the frame the game holds at shows the window while paused. */
        if (!s->capture_path.empty())
            take_captures(s, zr_context_submitted(s->render));
        settings_autosave_flush(s->autosave);
        zp_sleep_until_ns(start + 16000000ull);
    }
    s->pause_loop = false;
    if (!zrt_clock_paused())
        za_dev_pause_outputs(false);
    zrt_clock_restart();
    zlog_write(s->log, ZLOG_INFO, "the game goes on from logic frame %llu%s",
               static_cast<unsigned long long>(zrt_clock_frame_count()), zrt_clock_paused() ? " for a step" : "");
    return keep_running;
}

/* ZGameRunArgs.look_for_discs: the packs of the discs are looked for about once a second. A
 * deterministic run counts the second in logic frames, so that the look does not depend on the
 * wall clock. */
unsigned look_for_discs(void *user) {
    Session *s = static_cast<Session *>(user);
    const uint64_t kSecondNs = 1000000000ull;
    const uint64_t now_ns = s->step || s->replay ? zrt_clock_frame_count() * (kSecondNs / 60) : zp_time_ns();
    return disc_packs_look(s->disc_packs, now_ns, kSecondNs);
}

/* ZGameRunArgs.wait_for_disc: a line over the game's screen that says how the disc is made ready. */
void wait_for_disc(void *user, int disc) {
    Session *s = static_cast<Session *>(user);
    if (disc != s->disc_wait)
        zlog_write(s->log, ZLOG_INFO, disc ? "the game waits for disc %d" : "the game does not wait for a disc now",
                   disc);
    s->disc_wait = disc;
    refresh_notices(s);
}

/* ZGameRunArgs.save_anywhere_on. */
ZcfgOption *g_save_anywhere = nullptr;
bool save_anywhere_on(void *user) {
    (void)user;
    return g_save_anywhere && zcfg_get_bool(g_save_anywhere);
}

/* ZGameRunArgs.quick_heal_on, quick_heal_priority, quick_heal_confirm_on, fast_text_on. */
ZcfgOption *g_quick_heal = nullptr;
ZcfgOption *g_quick_heal_priority = nullptr;
ZcfgOption *g_quick_heal_notice = nullptr;
ZcfgOption *g_quick_heal_confirm = nullptr;
ZcfgOption *g_fast_text = nullptr;

/* The cheats of the settings (Gameplay -> Cheats). Each is the game's own tester action, asked for again
 * about once a second while its setting is on: the party restored as a save point restores it, the money
 * set to the game's cap. A game without the action answers that it has none, which is ignored. */
ZcfgOption *g_cheat_health = nullptr;
ZcfgOption *g_cheat_money = nullptr;
ZcfgOption *g_cheat_points = nullptr;
ZcfgOption *g_cheat_level = nullptr;
ZcfgOption *g_cheat_items = nullptr;
const char *g_cheat_game = "";

void cheats_turn(int log) {
    static uint64_t last_ns = 0;
    static int next_item = 0; /* the next item to give, 0 while the items' cheat rests */
    static bool items_were_on = false;
    const auto on = [](ZcfgOption *o) { return o && zcfg_get_bool(o); };
    const bool health = on(g_cheat_health), money = on(g_cheat_money), points = on(g_cheat_points),
               level = on(g_cheat_level), items = on(g_cheat_items);
    /* The requests themselves are not logged: which cheats are on is, when that changes. */
    static int were_on = 0;
    const int are_on = health | money << 1 | points << 2 | level << 3 | items << 4;
    if (are_on != were_on)
        zlog_write(log, ZLOG_INFO, "cheats on:%s%s%s%s%s%s", health ? " health" : "", money ? " money" : "",
                   points ? " points" : "", level ? " level" : "", items ? " items" : "", are_on ? "" : " none");
    were_on = are_on;
    if (items && !items_were_on)
        next_item = 1;
    if (!items)
        next_item = 0;
    items_were_on = items;
    if (!health && !money && !points && !level && next_item == 0)
        return;
    /* What was asked for waits while a script has the player: nothing is added to it. */
    const uint64_t now = zp_time_ns();
    if (now - last_ns < 1000000000ull || zdbg_actions_pending_count() > 0)
        return;
    last_ns = now;
    const std::string game = g_cheat_game;
    char error[256];
    const auto ask = [&](const std::string &line) {
        zdbg_action_submit((game + line).c_str(), ZDBG_FROM_SETTINGS, error, sizeof(error));
    };
    if (health)
        ask(".recover");
    if (money)
        ask(".money amount=999999999");
    /* The characters by their numbers, the first seven: the party's own. One that is not there yet is refused. */
    for (int character = 1; character <= 7; character++) {
        if (points)
            ask(".points character=" + std::to_string(character) + " tech=9999 ether=9999 skill=9999");
        if (level)
            ask(".level character=" + std::to_string(character) + " level=99");
    }
    /* The items a few at a time, so that no turn waits on them: every number of the list is tried, and
     * the game refuses the numbers that name nothing. */
    for (int n = 0; next_item != 0 && n < 24; n++) {
        ask(".give_item category=item id=" + std::to_string(next_item) + " count=99");
        next_item = next_item < 255 ? next_item + 1 : 0;
    }
}
bool quick_heal_on(void *user) {
    (void)user;
    return g_quick_heal && zcfg_get_bool(g_quick_heal);
}
int quick_heal_priority(void *user) {
    (void)user;
    return g_quick_heal_priority && zcfg_get_int(g_quick_heal_priority) == ZGAME_QUICK_HEAL_SKILLS_FIRST
               ? ZGAME_QUICK_HEAL_SKILLS_FIRST
               : ZGAME_QUICK_HEAL_ITEMS_FIRST;
}
bool quick_heal_confirm_on(void *user) {
    (void)user;
    return g_quick_heal_confirm && zcfg_get_bool(g_quick_heal_confirm);
}
bool fast_text_on(void *user) {
    (void)user;
    return g_fast_text && zcfg_get_bool(g_fast_text);
}

/* ZGameRunArgs.quick_heal_notice: formats the outcome in the interface language and queues it for
 * the overlay on the next main turn, when field.quick_heal_notice is on. */
void quick_heal_notice(void *user, int outcome, int items_used, int ep_spent) {
    Session *s = static_cast<Session *>(user);
    if (!s || !s->overlay || (g_quick_heal_notice && !zcfg_get_bool(g_quick_heal_notice)))
        return;
    std::string text;
    switch (outcome) {
    case ZGAME_QUICK_HEAL_ALREADY_FULL: text = ui_text("quick_heal.notice.full_already"); break;
    case ZGAME_QUICK_HEAL_UNAVAILABLE: text = ui_text("quick_heal.notice.unavailable"); break;
    case ZGAME_QUICK_HEAL_FULL:
        if (items_used > 0 && ep_spent > 0) {
            text = items_used == 1 ? ui_format("quick_heal.notice.healed_item_one_ep", {std::to_string(ep_spent)})
                                   : ui_format("quick_heal.notice.healed_items_ep",
                                               {std::to_string(items_used), std::to_string(ep_spent)});
        } else if (items_used > 0) {
            text = items_used == 1 ? std::string(ui_text("quick_heal.notice.healed_item_one"))
                                   : ui_format("quick_heal.notice.healed_items", {std::to_string(items_used)});
        } else if (ep_spent > 0) {
            text = ui_format("quick_heal.notice.healed_ep", {std::to_string(ep_spent)});
        } else {
            text = ui_text("quick_heal.notice.healed");
        }
        break;
    case ZGAME_QUICK_HEAL_PARTIAL:
        if (items_used > 0 && ep_spent > 0) {
            text = items_used == 1 ? ui_format("quick_heal.notice.partial_item_one_ep", {std::to_string(ep_spent)})
                                   : ui_format("quick_heal.notice.partial_items_ep",
                                               {std::to_string(items_used), std::to_string(ep_spent)});
        } else if (items_used > 0) {
            text = items_used == 1 ? std::string(ui_text("quick_heal.notice.partial_item_one"))
                                   : ui_format("quick_heal.notice.partial_items", {std::to_string(items_used)});
        } else if (ep_spent > 0) {
            text = ui_format("quick_heal.notice.partial_ep", {std::to_string(ep_spent)});
        } else {
            text = ui_text("quick_heal.notice.partial");
        }
        break;
    default: return;
    }
    std::lock_guard<std::mutex> lock(s->pending_notices_mutex);
    s->pending_notices.push_back(std::move(text));
}

/* ZGameRunArgs.quick_heal_notice_detail: richer post-heal notice naming actual items and skills used. */
void quick_heal_notice_detail(void *user, const ZGameQuickHealPreview *preview) {
    Session *s = static_cast<Session *>(user);
    if (!s || !s->overlay || !preview || (g_quick_heal_notice && !zcfg_get_bool(g_quick_heal_notice)))
        return;
    if (preview->outcome != ZGAME_QUICK_HEAL_FULL && preview->outcome != ZGAME_QUICK_HEAL_PARTIAL) {
        quick_heal_notice(user, preview->outcome, preview->items_used, preview->ep_spent);
        return;
    }
    std::vector<std::string> parts;
    for (int i = 0; i < preview->item_count; i++) {
        const ZGameQuickHealItemPreview &it = preview->items[i];
        if (!it.name[0])
            continue;
        std::string entry = it.name;
        if (it.used > 1)
            entry += " \xC3\x97" + std::to_string(it.used);
        parts.push_back(std::move(entry));
    }
    for (int i = 0; i < preview->skill_count; i++) {
        const ZGameQuickHealSkillPreview &sk = preview->skills[i];
        if (!sk.name[0])
            continue;
        std::string entry = sk.caster[0] ? (std::string(sk.caster) + " \xC2\xB7 " + sk.name) : std::string(sk.name);
        if (sk.casts > 1)
            entry += " \xC3\x97" + std::to_string(sk.casts);
        if (sk.ep_cost > 0)
            entry += " (-" + std::to_string(sk.ep_cost) + " EP)";
        parts.push_back(std::move(entry));
    }
    if (parts.empty()) {
        quick_heal_notice(user, preview->outcome, preview->items_used, preview->ep_spent);
        return;
    }
    std::string detail;
    const size_t shown = std::min<size_t>(parts.size(), 3);
    for (size_t i = 0; i < shown; i++) {
        if (i > 0)
            detail += ", ";
        detail += parts[i];
    }
    if (parts.size() > shown)
        detail += ", " + ui_format("quick_heal.notice.more", {std::to_string(parts.size() - shown)});
    std::string text = ui_format(
        preview->outcome == ZGAME_QUICK_HEAL_FULL ? "quick_heal.notice.healed_detail"
                                                  : "quick_heal.notice.partial_detail",
        {detail});
    std::lock_guard<std::mutex> lock(s->pending_notices_mutex);
    s->pending_notices.push_back(std::move(text));
}

/* The automatic save's notice goes through the session's own, with the profile switches and the gamepads. */
void autosave_notify(void *user, const char *text) {
    show_notice(static_cast<Session *>(user), text);
}

/* ZGameRunArgs.autosave_on. */
bool autosave_on(void *user) {
    Session *s = static_cast<Session *>(user);
    return s->game_autosave && autosave_enabled(s->game_autosave);
}

/* The achievements' popups and indicators of this turn. */
void achievement_popup_turn_session(Session *s) {
    const uint64_t now = zp_time_ns();
    if (!s->achievement_options)
        return;
    AchievementIndicators indicators = achievements_indicators(s->achievements);
    indicators.indicator_place = zcfg_get_int(s->achievement_options->indicator_position);
    indicators.progress_place = zcfg_get_int(s->achievement_options->progress_position);
    achievement_popup_turn(s->overlay, now, zcfg_get_int(s->achievement_options->position), indicators);
}
/* The main thread's turn, once per round of the game's threads. */
bool service(void *user) {
    Session *s = static_cast<Session *>(user);
    bool keep_running = true;
    ZpEvent event;
    zreport_frame();
    update_background_gamepad(s);
    while (zp_poll_event(&event))
        keep_running = handle_event(s, event) && keep_running;
    refresh_notices(s);
    /* A minimised or covered window is given no pictures: the game goes on and draws, and the
     * picture comes back with the window. */
    if (s->follow_window && s->window && s->render) {
        zr_context_set_window_shown(s->render, zp_window_shown(s->window));
        zr_context_set_window_focused(s->render, !s->unfocused && zp_window_focused(s->window));
    }
    if (keep_running)
        keep_running = pause_while_unfocused(s);
    if (keep_running)
        keep_running = hold_while_paused(s);
    camera_shot_turn(s);
    /* The free camera moves by the wall time since the last turn, whatever the game's speed. */
    bug_note_turn(s);
    zdbg_freecam_turn(zp_time_ns(), input_taken(s));
    if (s->display && s->game && s->game->in_cutscene_view)
        display_set_cutscene_active(s->display, s->game->in_cutscene_view());
    if (s->overlay) {
        zi_set_blocked(s->no_input || input_taken(s));
        /* Building the overlay creates, writes and frees its textures on the device, and its
         * panels read the device's counters: the render thread is idle for it. No frame can be
         * submitted meanwhile, since the game's threads wait for this turn to end. The overlay
         * set here goes with every frame after the one just shown, never with half of one. */
        achievement_popup_turn_session(s);
        set_picture_rect(s);
        game_menu_turn(s->menu);
        keep_running = keep_running && !game_menu_quits(s->menu);
        set_overlay(s);
    }
    update_cursor(s);
    perf_stats_turn(s->stats);
#if defined(__ANDROID__)
    /* The settings over the game, a pause, another speed and loading say nothing about the play. */
    if (static uint64_t seen = 0; perf_stats_figures(s->stats).number != seen) {
        const PerfFigures &figures = perf_stats_figures(s->stats);
        seen = figures.number;
        ZrtClockCounters clock = {};
        zrt_clock_counters(&clock);
        if (!s->unfocused && !game_menu_is_open(s->menu) && !clock.paused && clock.speed_percent == ZRT_SPEED_NORMAL &&
            figures.longest_ms < 250.0)
            display_steady_turn(s->display, figures.seconds, figures.pictures, figures.graphics_ms);
    }
#endif
    play_log_turn(s->play_log);
    cheats_turn(s->log);
    {
        /* The gamepad on the screen makes way for the settings while they are open. */
        static bool menu_shown = false;
        const bool menu_open = game_menu_is_open(s->menu);
        if (menu_open != menu_shown) {
            menu_shown = menu_open;
            zp_touch_controls_menu(menu_open);
        }
    }
    debug_turn(s->debug, s->step || s->replay, s->unfocused, game_menu_is_open(s->menu));
    if (s->game_autosave)
        autosave_turn(s->game_autosave);
    if (s->achievements) {
        achievements_turn(s->achievements, zrt_clock_frame_count());
        for (const AchievementPopup &popup : achievements_take_popups(s->achievements))
            achievement_popup_add(popup, zcfg_get_bool(s->achievement_options->sound));
    }
    detectors_turn();
    audio_turn(s->audio, s->unfocused);
    /* In a deterministic run the sound follows the frames: what they have lasted is mixed now. */
    if (s->step) {
        za_dev_step_to(zrt_clock_step_ns());
        /* The date moves with the frames too. */
        ZpDateTime date = step_date(zrt_clock_step_ns());
        zp_wall_clock_fix(&date);
    }
    /* Captures of the game target, for checking a run by its pictures. */
    if (!s->capture_path.empty())
        take_captures(s, zr_context_submitted(s->render));
    if (s->picture_hashes) {
        std::vector<uint8_t> rgba = read_game_picture(s->render).rgba;
        /* The mean of the colour bytes follows fades and flashes through a run. */
        uint64_t sum = 0;
        for (size_t i = 0; i + 3 < rgba.size(); i += 4)
            sum += rgba[i] + rgba[i + 1] + rgba[i + 2];
        std::fprintf(s->picture_hashes, "%llu %llu %016llx %.3f\n",
                     static_cast<unsigned long long>(zr_context_submitted(s->render)),
                     static_cast<unsigned long long>(zrt_clock_frame_count()),
                     static_cast<unsigned long long>(XXH3_64bits(rgba.data(), rgba.size())),
                     rgba.empty() ? 0.0 : static_cast<double>(sum) / (static_cast<double>(rgba.size() / 4) * 3.0));
    }
    /* A change of a setting, from the settings or a key, reaches the file at once. */
    settings_autosave_flush(s->autosave);
    /* The game's logic reads the pads once per logic frame: they are latched for the frames
     * that begin one. */
    if (zstep_frame_span().ticks || (s->replay_every_frame && zi_replay_active()))
        zi_frame_advance();
    else
        zi_frame_refresh();
    return keep_running;
}

/* A failure that ends the session before it starts: always a line on the error stream (in
 * English, for the logs), and a dialog for a person in the interface language. A hidden run is
 * an automated one, nobody is there to close a dialog and it would appear on the desktop of
 * whoever is at the machine, so it gets the line only. The language is loaded from the settings
 * here when the failure comes before the session read them. */
void report_start_failure(const AppArgs &args, const char *key, bool language_loaded, int log) {
    std::fprintf(stderr, "[error] session: %s\n", zstr_english(key));
    if (args.hidden)
        return;
    if (!language_loaded)
        ui_apply_language_from_settings(log);
    zp_message_box(kProgramName, ui_text(key), true);
}

/* ---- The program's own controls: what each does in a session ---- */

bool control_overlay(void *user, bool down) {
    Session *s = static_cast<Session *>(user);
    if (!down || !s->overlay)
        return false;
    zdbg_overlay_set_visible(s->overlay, !zdbg_overlay_visible(s->overlay));
    return true;
}

bool control_settings(void *user, bool down) {
    Session *s = static_cast<Session *>(user);
    if (!down || !s->menu)
        return false;
    /* A text field of the panels being typed in, or the bug note, keeps its key: the settings open once it lets
     * go. The key closes the note. */
    if (s->bug_note_open)
        zdbg_overlay_set_page_open(s->overlay, false);
    else if (!game_menu_is_open(s->menu) && s->overlay &&
             (zdbg_overlay_page_open(s->overlay) || zdbg_overlay_wants_text_input(s->overlay)))
        return false;
    else {
        if (!game_menu_is_open(s->menu) && s->overlay)
            zdbg_overlay_set_nav_focus(s->overlay, false);
        game_menu_press(s->menu);
    }
    return true;
}

/* The bug note, like the speed keys only while the tester tools are on. */
bool control_bug_note(void *user, bool down) {
    Session *s = static_cast<Session *>(user);
    if (!down || !s->overlay || s->bug_note_open || game_menu_is_open(s->menu) || !zdbg_game_changes_allowed())
        return false;
    open_bug_note(s);
    return true;
}

bool control_window_mode(void *user, bool down) {
    Session *s = static_cast<Session *>(user);
    if (!down || !s->display)
        return false;
    display_cycle_window_mode(s->display);
    return true;
}

/* The game speed's keys, while the tester tools are on. */
bool speed_control(Session *s, bool down, DebugSpeedKey key) {
    return down && s->debug && debug_speed_key(s->debug, key);
}
bool control_pause(void *user, bool down) {
    return speed_control(static_cast<Session *>(user), down, DEBUG_KEY_PAUSE);
}
bool control_step(void *user, bool down) {
    return speed_control(static_cast<Session *>(user), down, DEBUG_KEY_STEP);
}
bool control_slower(void *user, bool down) {
    return speed_control(static_cast<Session *>(user), down, DEBUG_KEY_SLOWER);
}
bool control_faster(void *user, bool down) {
    return speed_control(static_cast<Session *>(user), down, DEBUG_KEY_FASTER);
}

/* The free camera, on and off. */
bool control_freecam(void *user, bool down) {
    Session *s = static_cast<Session *>(user);
    if (!down || !s->window)
        return false;
    zdbg_action_request(zdbg_freecam_active() ? "freecam.off" : "freecam.on");
    return true;
}

/* The next control profile, for this game, with a notice that names it. */
bool switch_profile(Session *s) {
    std::string next = input_scheme_next(s->input);
    show_notice(s, next.empty() ? std::string(ui_text("session.profile.only_one"))
                                : ui_format("session.profile.changed", {input_scheme_label(s->input, next)}));
    zlog_write(s->log, ZLOG_INFO, "control profile: %s", next.empty() ? "no other profile" : next.c_str());
    return true;
}

/* The player's fast forward: held or toggled, as the speed settings say (speed_control.h). */
bool control_fast_forward(void *, bool down) {
    speed_fast_forward_control(down);
    return down;
}

bool control_next_profile(void *user, bool down) {
    return down && switch_profile(static_cast<Session *>(user));
}

/* Gives each control of the table its handler. A control added to the table in program_controls.cpp
 * gets one more line here. */
void install_program_controls(Session *s, const std::vector<ZcfgOption *> &options) {
    s->controls = program_controls_create(options);
    program_controls_set_yield(s->controls, game_binds, s);
    struct Binding {
        const char *name;
        ProgramControlHandler handler;
    };
    static const Binding kHandlers[] = {
        {"overlay", control_overlay},
        {"settings", control_settings},
        {"window_mode", control_window_mode},
        {"pause", control_pause},
        {"step", control_step},
        {"slower", control_slower},
        {"faster", control_faster},
        {"freecam", control_freecam},
        {"bug_note", control_bug_note},
        {"next_profile", control_next_profile},
        {"fast_forward", control_fast_forward},
    };
    for (const Binding &b : kHandlers)
        program_controls_on(s->controls, b.name, b.handler, s);
}

/* ---- Debug actions that drive the input of a run nobody plays ---- */

/* input.event: a press or release of a source, as if a device made it. */
int run_input_event(void *user, const int *values, const char *const *texts, char *result, size_t size) {
    Session *s = static_cast<Session *>(user);
    ZiBinding b = {};
    if (zi_source_parse(texts[0], &b) != Z_OK || b.source2 || b.mode) {
        std::snprintf(result, size, "'%s' is not a source (key:Z, mouse:left, pad:south, axis:lefty-)", texts[0]);
        return Z_ERROR_FORMAT;
    }
    const bool down = values[1] != 0; /* values are by parameter: source is the first */
    ZpEvent e = {};
    switch (b.source) {
    case ZI_SOURCE_KEY:
        e.type = down ? ZP_EVENT_KEY_DOWN : ZP_EVENT_KEY_UP;
        e.a = b.code;
        break;
    case ZI_SOURCE_MOUSE_BUTTON:
        e.type = ZP_EVENT_MOUSE_BUTTON;
        e.a = b.code;
        e.b = down ? 1 : 0;
        break;
    case ZI_SOURCE_MOUSE_WHEEL:
        e.type = ZP_EVENT_MOUSE_WHEEL;
        e.x = b.code == ZI_WHEEL_LEFT ? -1.0f : b.code == ZI_WHEEL_RIGHT ? 1.0f : 0.0f;
        e.y = b.code == ZI_WHEEL_UP ? 1.0f : b.code == ZI_WHEEL_DOWN ? -1.0f : 0.0f;
        break;
    default: {
        /* A gamepad that the run made up comes first, once. */
        ZiDeviceInfo pads[16];
        int count = std::min(zi_gamepad_list(pads, 16), 16);
        bool known = false;
        for (int i = 0; i < count; i++)
            known |= pads[i].device == kInjectedPad;
        if (!known) {
            ZpEvent added = {};
            added.type = ZP_EVENT_GAMEPAD_ADDED;
            added.a = kInjectedPad;
            std::snprintf(added.text, sizeof(added.text), "%s", kInjectedModel);
            handle_event(s, added);
        }
        e.a = kInjectedPad;
        if (b.source == ZI_SOURCE_PAD_BUTTON) {
            e.type = ZP_EVENT_GAMEPAD_BUTTON;
            e.b = b.code;
            e.c = down ? 1 : 0;
        } else {
            e.type = ZP_EVENT_GAMEPAD_AXIS;
            e.b = b.code;
            e.c = !down ? 0 : b.source == ZI_SOURCE_PAD_AXIS_PLUS ? 32767 : -32767;
        }
    }
    }
    handle_event(s, e);
    std::snprintf(result, size, "%s %s", texts[0], down ? "pressed" : "released");
    return Z_OK;
}

/* input.control: a program control is pressed and let go, as if its key was. */
int run_input_control(void *user, const int *, const char *const *texts, char *result, size_t size) {
    Session *s = static_cast<Session *>(user);
    if (!s->controls || program_control_index(texts[0]) < 0) {
        std::snprintf(result, size, "no program control '%s'", texts[0]);
        return Z_ERROR_NOT_FOUND;
    }
    bool used = program_controls_trigger(s->controls, texts[0], true);
    program_controls_trigger(s->controls, texts[0], false);
    std::snprintf(result, size, "%s %s", texts[0], used ? "acted" : "had nothing to do");
    return Z_OK;
}

int run_input_profile_next(void *user, const int *, const char *const *, char *result, size_t size) {
    Session *s = static_cast<Session *>(user);
    switch_profile(s);
    std::snprintf(result, size, "control profile in effect: %s", input_scheme_active(s->input).c_str());
    return Z_OK;
}

void register_input_actions(Session *s) {
    static const ZdbgParam kEventParams[] = {{"source", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr},
                                             {"down", ZDBG_PARAM_BOOL, 0, 0, 1, nullptr}};
    ZdbgActionDesc action = {};
    action.id = "input.event";
    action.label_key = "Press or release a source of input";
    action.help_key =
        "Makes a key, mouse button, wheel turn, gamepad button or stick direction be pressed (down=1, the "
        "default) or released (down=0), as if a device did it: input.event source=key:Z. A gamepad source "
        "makes up a gamepad (device 900, model pad-045e-028e) the first time. For runs that nobody plays.";
    action.audience = ZDBG_FOR_DEVELOPER;
    action.params = kEventParams;
    action.param_count = 2;
    action.run = run_input_event;
    action.user = s;
    zdbg_add_action(&action);
    static const ZdbgParam kControlParams[] = {{"name", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr}};
    action = {};
    action.id = "input.control";
    action.label_key = "Press a program control";
    action.help_key =
        "Presses and lets go a control of the program by its name (overlay, settings, next_profile, ...), "
        "as if its keys were pressed: input.control name=next_profile.";
    action.audience = ZDBG_FOR_DEVELOPER;
    action.params = kControlParams;
    action.param_count = 1;
    action.run = run_input_control;
    action.user = s;
    zdbg_add_action(&action);
    action = {};
    action.id = "input.profile.next";
    action.label_key = "Next control profile";
    action.help_key =
        "Switches this game to the control profile after the one in effect, as the next_profile control does.";
    action.audience = ZDBG_FOR_DEVELOPER;
    action.run = run_input_profile_next;
    action.user = s;
    zdbg_add_action(&action);
}

} // namespace

int app_run_session(const AppArgs &args) {
    /* The game's address range comes first, before anything else takes address space. */
    if (zmem_reserve(ZMEM_DEFAULT_RANGE) != Z_OK) {
        if (!args.hidden)
            zp_init("zohar");
        report_start_failure(args, "session.start.no_memory", false, zlog_channel("session"));
        return Z_EXIT_ERROR;
    }
    Session s;
    s.session_start_ns = zp_time_ns();
    s.step = args.step;
    s.replay = !args.replay.empty();
    s.no_input = args.no_input;
    s.capture_path = args.capture_path;
    s.capture_window = args.capture_window;
    /* The extra outputs are a picture for tests, not for a session a person watches. */
    s.capture_outputs = args.capture_outputs && args.hidden;
    s.follow_window = !args.hidden && !args.no_present;
    s.replay_every_frame = args.replay_every_frame;
    if (!args.picture_hashes.empty())
        s.picture_hashes = std::fopen(args.picture_hashes.c_str(), "w");
    for (int frame : args.capture_frames)
        if (frame >= 0)
            s.capture_frames.push_back(static_cast<uint64_t>(frame));
    if (args.capture_frame >= 0)
        s.capture_frames.push_back(static_cast<uint64_t>(args.capture_frame));
    if (args.capture_every > 0)
        s.capture_every = s.capture_every_next = static_cast<uint64_t>(args.capture_every);
    else if (s.capture_frames.empty())
        s.capture_frames.push_back(0); /* a single capture of the first frame */
    std::sort(s.capture_frames.begin(), s.capture_frames.end());
    s.log = zlog_channel("session");
    const ZGameModule *game = app_find_game(args.game);
    if (!game) {
        zlog_write(s.log, ZLOG_ERROR, "no game '%s' in this program", args.game.c_str());
        return Z_EXIT_ERROR;
    }
    if (zp_init("zohar") != Z_OK)
        return Z_EXIT_ERROR;
    /* A run in folders of its own keeps the driver's shaders, which other runs have compiled. */
    if (args.data_dir.empty())
        display_own_shader_cache();
    log_file_start("zohar", s.log);

    char folder[1024];
    std::string settings_path;
    if (zp_path(ZP_PATH_CONFIG, folder, sizeof(folder)) == Z_OK)
        settings_path = std::string(folder) + "settings.toml";
    ui_strings_register();
    ZcfgRegistry *settings = zcfg_registry_create();
    DisplayOptions display_options;
    display_register_options(settings, &display_options);
    AudioOptions audio_options;
    audio_register_options(settings, &audio_options);
    UiOptions ui_options;
    ui_register_options(settings, &ui_options);
    /* The game's controls name the bindings in the file. */
    zi_set_actions(game->input_actions, game->input_action_count);
    InputOptions input_options;
    input_register_options(settings, settings_path.c_str(), &input_options, app_input_games());
    SpeedOptions speed_options;
    speed_register_options(settings, &speed_options);
    if (game->register_options)
        game->register_options(settings);
    DebugOptions debug_options;
    debug_register_options(settings, &debug_options);
    AutosaveOptions autosave_options;
    autosave_register_options(settings, &autosave_options);
    FieldOptions field_options;
    field_register_options(settings, &field_options);
    AchievementOptions achievement_options;
    achievement_register_options(settings, &achievement_options);
    /* The launcher's update check: registered here too, so that a save of the settings in a game keeps it. */
    UpdateOptions update_options;
    update_register_options(settings, &update_options);
    std::vector<std::string> game_ids;
    for (const ZGameModule *known : app_games()) {
        game_ids.push_back(known->id);
        /* The other games register their options where they run: their values stay in the file
         * (settings_save) and are not reported as unknown here. */
        if (std::strcmp(known->id, game->id) != 0)
            zcfg_owned_elsewhere(settings, (std::string("game.") + known->id + ".").c_str());
    }
    mods_register_options(settings, game_ids);
    data_folder_register_options(settings, game_ids);
    ZcfgOption *texture_dump_setting = texture_dump_register_option(settings);
    if (!settings_path.empty())
        zcfg_load(settings, settings_path.c_str());
    /* Settings from the command line hold for this run and do not reach the file.
     * In --step mode (deterministic runs / --audio-out), hold 100% volumes and unmuted state
     * unless explicitly overridden on the command line so user settings.toml never alters output. */
    std::vector<std::string> overrides;
    if (args.step) {
        overrides = {
            "audio.volume.master=100", "audio.volume.music=100",  "audio.volume.effects=100",
            "audio.volume.voices=100", "audio.volume.movies=100", "audio.mute_unfocused=false",
        };
    }
    overrides.insert(overrides.end(), args.settings.begin(), args.settings.end());
    if (!args.backend.empty())
        overrides.push_back("video.backend=" + args.backend);
    DisplayOverrides overridden;
    display_apply_overrides(settings, overrides, &overridden, s.log);
    /* The interface language now, so that every failure below has its text in it (ui_start
     * follows its changes later). */
    ui_apply_language(zcfg_get_string(ui_options.language), s.log);

    /* The game's data. */
    const uint64_t packs_start = zp_time_ns();
    const uint64_t resident_before_packs = perf_resident_kib();
    ZfsSystem *files = zfs_create(2);
    zfs_set_reads_complete_at_poll(files, args.step);
    std::string pack = args.pack.empty() ? app_pack_path(game, settings) : args.pack;
    int mounted = zfs_mount_pack(files, pack.c_str(), 0, nullptr);
    if (mounted != Z_OK) {
        zlog_write(s.log, ZLOG_ERROR, "the game data is missing or damaged: %s (%d)", pack.c_str(), mounted);
        report_start_failure(args, "session.start.no_data", true, s.log);
        return Z_EXIT_ERROR;
    }
    zlog_write(s.log, ZLOG_INFO, "game %s, data %s", game->id, pack.c_str());
    /* The program the data were converted from keys the saves. Data of a program the game's code
     * does not follow are not started unless the user forces it. */
    ZGameDataIdentity data_identity = {};
    const size_t name_at = pack.find_last_of("/\\") + 1;
    const std::string data_folder = name_at ? pack.substr(0, name_at) : std::string("./");
    if (pack.compare(name_at, std::string::npos, game->main_pack) == 0 && game->converter &&
        game->converter->data_identity && game->converter->data_identity(data_folder.c_str(), &data_identity) == Z_OK &&
        data_identity.program[0]) {
        zlog_write(s.log, ZLOG_INFO, "data of the program %s%s%s", data_identity.program,
                   data_identity.variant[0] ? ", variant " : ", a variant the program was not tested with",
                   data_identity.variant);
        if (!data_identity.supported) {
            if (!args.start_unsupported) {
                zlog_write(s.log, ZLOG_ERROR,
                           "the game's code does not follow the program %s of these data "
                           "(--start-unsupported starts them anyway)",
                           data_identity.program);
                report_start_failure(args, "session.start.unsupported_program", true, s.log);
                return Z_EXIT_ERROR;
            }
            zlog_write(s.log, ZLOG_WARN,
                       "started with --start-unsupported: the game's code does not follow the "
                       "program %s of these data",
                       data_identity.program);
        }
    } else {
        data_identity = ZGameDataIdentity{};
    }
    /* The packs of the game's discs, for a game that keeps one per disc. A disc that was not
     * converted is not an error here: the game asks for it when the play reaches it. */
    s.disc_packs =
        disc_packs_create(files, pack.substr(0, pack.find_last_of("/\\") + 1), game->discs, game->disc_count, s.log);
    disc_packs_mount_present(s.disc_packs);
    /* The render pack holds what the converter decoded for drawing. It sits beside the main pack. */
    std::string render_pack = pack.substr(0, pack.find_last_of("/\\") + 1) + "render.zpk";
    if (zfs_mount_pack(files, render_pack.c_str(), 0, nullptr) != Z_OK)
        zlog_write(s.log, ZLOG_WARN, "no render pack at %s: text and textures will be missing", render_pack.c_str());
    /* The project data pack beside the program holds the game text tables. It is
     * mounted below the game's packs, so that a file of the same path in a pack or folder above it
     * overrides the entries of a table it holds (x1_text.c). It is part of the program: without it
     * the game would run with its text missing, so the session does not start. */
    char program_folder[1024] = "";
    zp_path(ZP_PATH_EXECUTABLE, program_folder, sizeof(program_folder));
    const std::string project_pack = std::string(program_folder) + game->id + ".project.zpk";
    if (zfs_mount_pack(files, project_pack.c_str(), -1, nullptr) != Z_OK) {
        zlog_write(s.log, ZLOG_ERROR,
                   "the project data pack beside the program is missing or damaged: %s (the program's files are "
                   "incomplete: install the program again, or copy the pack with the program)",
                   project_pack.c_str());
        report_start_failure(args, "session.start.no_program_files", true, s.log);
        return Z_EXIT_ERROR;
    }

    /* The player's mods go above every pack, and the layer generated from them above the mods
     * (mods.cpp). */
    const ZcfgOption *active_mods = mods_active_option(settings, game->id);
    bool mod_font_shadow = true;
    int mod_font_margin = 0;
    int mod_caption_background = 0;
    mods_mount_session(files, game, active_mods ? zcfg_get_string(active_mods) : "", args.mods, pack, s.log,
                       &mod_font_shadow, &mod_font_margin, &mod_caption_background);
    if (args.stats_every > 0)
        zlog_write(s.log, ZLOG_INFO,
                   "stats: the packs opened in %.1f ms, %.1f ms after the session started, resident "
                   "memory %.1f MiB before and %.1f MiB after",
                   static_cast<double>(zp_time_ns() - packs_start) / 1e6,
                   static_cast<double>(zp_time_ns() - s.session_start_ns) / 1e6,
                   static_cast<double>(resident_before_packs) / 1024.0,
                   static_cast<double>(perf_resident_kib()) / 1024.0);

    ZpWindowDesc desc = {};
    desc.title = kProgramName;
    display_window_desc(display_options, &desc);
    desc.hidden = args.hidden;
    s.window = zp_window_create(&desc);
    if (!s.window) {
        report_start_failure(args, "session.start.no_window", true, s.log);
        return Z_EXIT_ERROR;
    }
    int drawable_w = 0, drawable_h = 0;
    zp_window_get_drawable(s.window, &drawable_w, &drawable_h, nullptr);
    ZpNativeHandle native = {};
    bool has_surface = zp_window_native_handle(s.window, &native) == Z_OK;
    ZrContextDesc render_desc = {};
    render_desc.window = has_surface ? &native : nullptr;
    render_desc.window_width = drawable_w;
    render_desc.window_height = drawable_h;
    render_desc.backend = zcfg_get_int(display_options.backend);
    /* Frames are drawn and shown by the render thread (the hand-over rule is in zr.h). */
    render_desc.threaded = true;
    s.render = zr_context_create(&render_desc);
    if (!s.render && render_desc.backend != ZR_GPU_BACKEND_DEFAULT) {
        zlog_write(s.log, ZLOG_WARN, "backend '%s' is not available, using the default",
                   kDisplayBackends[render_desc.backend]);
        render_desc.backend = ZR_GPU_BACKEND_DEFAULT;
        s.render = zr_context_create(&render_desc);
    }
    if (!s.render) {
        const std::string english = ui_gpu_failure_text(true);
        zlog_write(s.log, ZLOG_ERROR, "%s", english.c_str());
        if (!args.hidden)
            zp_message_box(kProgramName, ui_gpu_failure_text(false).c_str(), true);
        return Z_EXIT_ERROR;
    }
    /* The images made from the twins' pixels look their replacements up in the mounts above, and may be
     * dumped (docs/base/texture-replacement.md). */
    zr_context_set_image_files(s.render, files);
    zr_context_set_image_dump(s.render, zcfg_get_string(texture_dump_setting));
    if (args.hidden && args.skip_render_until > 0)
        zr_context_set_skip_draw_until(s.render, static_cast<uint64_t>(args.skip_render_until));
    /* Captures of the extra outputs read them: they are drawn for this run. */
    if (s.capture_outputs)
        zr_context_outputs_ask(s.render, (1 << ZR_GPU_OUTPUT_KINDS) - 1);
    /* Without presents every frame is drawn and handed to the card as for a covered window. A
     * hidden window shows nothing, so a hidden run presents nothing either: its pictures then owe
     * nothing to the window system. Taking the hidden window's pictures and presenting them, while
     * another program kept the graphics card busy, changed single pixels of the game's pictures by
     * one step in a step run (docs/guide/automated-runs.md). */
    if (args.no_present || args.hidden)
        zr_context_set_window_shown(s.render, false);
    s.stats = perf_stats_create(s.render, game, s.log, s.session_start_ns);
    perf_stats_set_period(s.stats, args.stats_every);
    s.play_log = play_log_create(s.render, game, debug_options.play_log);
    /* The debug overlay with its panels, and the game's debug content. */
    DebugStart debug_start_args;
    debug_start_args.window = s.window;
    debug_start_args.render = s.render;
    debug_start_args.has_surface = has_surface;
    debug_start_args.shown = args.overlay;
    debug_start_args.panels = args.overlay_panels;
    debug_start_args.keep_layout = !args.hidden;
    debug_start_args.layout_file = args.debug_layout;
    debug_start_args.game = game;
    debug_start_args.stats = s.stats;
    debug_start_args.settings = settings;
    /* A run that nobody watches gets no notice over its pictures, unless they are pictures of
     * the window. */
    debug_start_args.marks = !args.hidden || args.capture_window;
    debug_start_args.options = debug_options;
    debug_start_args.log = s.log;
    /* The speed of the clock: the debug panel's, and the player's fast forward and battle speed,
     * which a deterministic run and a recording do not have. */
    SpeedStart speed_start_args;
    speed_start_args.options = speed_options;
    speed_start_args.game = game;
    speed_start_args.render = s.render;
    speed_start_args.window = s.window;
    speed_start_args.log = s.log;
    speed_start_args.player_layers = !args.step && args.replay.empty();
    speed_start(speed_start_args);
    s.game = game;
    s.debug = debug_start(debug_start_args);
    s.overlay = debug_overlay(s.debug);
    /* The actions that drive input in a run nobody plays; the input module itself starts below. */
    register_input_actions(&s);
    /* The detectors and the hang watchdog, from the first turn on; their actions can be asked
     * for on the command line. */
    DetectorStart detector_start;
    detector_start.game = game;
    detector_start.deterministic = args.step || !args.replay.empty();
    detector_start.has_window = s.window != nullptr;
    detectors_start(detector_start);
    /* The automatic save, with its debug action, before the actions of the command line are queued. */
    s.game_autosave = autosave_start(game, autosave_options, detector_start.deterministic, autosave_notify, &s, s.log);
    /* RetroAchievements, never in a run that replays, steps, is hidden, takes no input, limits
     * frames, skips presentation, breaks on a script or starts with debug actions: what it would
     * send is no play. */
    if (!detector_start.deterministic && !args.hidden && !args.no_input && args.debug_actions.empty() &&
        args.frame_limit <= 0 && !args.no_present && args.script_break.empty()) {
        AchievementsStart achievements;
        achievements.options = &achievement_options;
        achievements.game = game;
        achievements.variant = data_identity.variant;
        achievements.program = data_identity.program;
        achievements.dump_path = args.achievements_dump;
        achievements.log = zlog_channel("achievements");
        s.achievements = achievements_start(achievements);
    }
    /* Early exit after background threads (watchdog, render) have started: stop and join them
     * before returning and tearing down stack state they reference. */
    auto abort_start = [&]() {
        achievements_stop(s.achievements); /* its worker thread ends with it */
        s.achievements = nullptr;
        detectors_end();
        speed_stop();
        if (s.input)
            input_stop(s.input);
        zp_gamepad_set_background_events(false);
        zp_set_background_execution(false);
        zp_set_cursor_visible(true);
        zdbg_freecam_set_platform(nullptr, nullptr);
        zdbg_freecam_set_save(nullptr, nullptr);
        if (s.render)
            zr_context_finish(s.render);
        if (s.menu) {
            game_menu_destroy(s.menu);
            s.menu = nullptr;
        }
        if (s.overlay) {
            zdbg_overlay_destroy(s.overlay);
            s.overlay = nullptr;
        }
        if (s.render) {
            zr_context_destroy(s.render);
            s.render = nullptr;
        }
        if (s.window) {
            zp_window_destroy(s.window);
            s.window = nullptr;
        }
        if (s.disc_packs) {
            disc_packs_destroy(s.disc_packs);
            s.disc_packs = nullptr;
        }
        if (s.picture_hashes) {
            std::fclose(s.picture_hashes);
            s.picture_hashes = nullptr;
        }
        display_restore_overrides(&overridden);
    };
    if (!debug_submit_command_line(s.debug, args.debug_actions)) {
        abort_start();
        return Z_EXIT_ERROR;
    }
    /* The interface language and the overlay's font, followed from now on. */
    ui_start(ui_options, s.overlay, s.log);
    zi_init();
    zi_set_blocked(args.no_input);
    /* The button symbols of a run whose pads stay at rest do not follow what is plugged in. */
    zi_set_symbols_follow_devices(!args.no_input);
    /* The free camera's relative mouse, and the game's input for the sticks it gives back. */
    zdbg_freecam_set_platform(s.window, zi_handle_event);
    zdbg_freecam_set_save(save_camera_shot, &s);
    /* The profiles and pad assignments, followed from now on. A replay replaces the devices
     * whatever they are. */
    InputRuntime *input = input_start(&input_options, s.log, game->id);
    s.input = input;
    install_program_controls(&s, input_options.program);
    if (!args.replay.empty()) {
        int result = zi_replay_start(args.replay.c_str());
        ZiReplayInfo recorded = {};
        if (result == Z_OK)
            zi_replay_info(&recorded);
        const char *why = result == Z_ERROR_NOT_FOUND     ? "the file cannot be opened"
                          : result == Z_ERROR_FORMAT      ? "it is not an input recording"
                          : result == Z_ERROR_UNSUPPORTED ? "it has a format version this program does not read"
                          : result == Z_ERROR_CORRUPT     ? "it is cut or damaged: its last frame record is not whole"
                          : result != Z_OK                ? "it cannot be read"
                          : std::strcmp(recorded.game_id, game->id) != 0 ? "it was made with another game"
                          : recorded.rate_millihertz != static_cast<uint32_t>(game->discs[0].field_rate_millihertz)
                              ? "it was made at another field rate"
                              : nullptr;
        if (why) {
            zlog_write(s.log, ZLOG_ERROR, "the input recording '%s' cannot be played: %s (game '%s' at %u mHz)",
                       args.replay.c_str(), why, recorded.game_id, recorded.rate_millihertz);
            abort_start();
            return Z_EXIT_ERROR;
        }
        zlog_write(s.log, ZLOG_INFO, "playing the input recording '%s', %llu frames", args.replay.c_str(),
                   static_cast<unsigned long long>(recorded.frames));
    }
    zrt_clock_set_field_period_ns(1000000000000ull / static_cast<uint64_t>(game->discs[0].field_rate_millihertz));
    if (args.step) {
        /* Nothing in the run may depend on the wall clock: the frames step, the sound is mixed
         * as they go by, and the date moves with them (step_date). */
        zrt_clock_set_mode(ZRT_CLOCK_STEP);
        if (za_dev_set_stepped(true, args.audio_out.empty() ? nullptr : args.audio_out.c_str()) != Z_OK)
            zlog_write(s.log, ZLOG_WARN, "the sound file '%s' cannot be written", args.audio_out.c_str());
        ZpDateTime date = step_date(0);
        zp_wall_clock_fix(&date);
        zlog_write(s.log, ZLOG_INFO, "deterministic run: the frame clock steps");
    } else {
        if (!args.audio_out.empty())
            zlog_write(s.log, ZLOG_WARN, "--audio-out needs --step, no sound file is written");
        /* A hidden run is automated: its sound is mixed at the real rate and played nowhere. */
        if (args.hidden)
            za_dev_set_silent(true);
    }
    /* The display options, followed from now on. A deterministic run does not wait for the
     * display and keeps the clock and the sound of the step mode. */
    s.display = display_start(display_options, s.window, s.render, game->discs[0].field_rate_millihertz,
                              game->fields_per_frame, args.step, s.log);
    /* The draw programs those settings can need, compiled now, beside the vertex stage's, instead of
     * in the frame that first draws with one. Automated hidden or stepped runs skip the warm-up so
     * short tests do not pay seconds of compilation up front, unless ZOHAR_GPU_WARM=1 asks for it.
     * Between two of them the window takes its events, so that it answers the system during the
     * seconds this can take, and its close button ends the warm-up (the session's first turn then
     * sees the request to quit). */
    const char *warm_env = std::getenv("ZOHAR_GPU_WARM");
    const bool warm_forced = warm_env && std::strcmp(warm_env, "1") == 0;
    if ((!args.hidden && !args.step) || warm_forced) {
        const bool show_progress = s.follow_window && s.window && s.overlay && !args.hidden && !args.no_present;
        if (show_progress) {
            char base[1024];
            if (zp_path(ZP_PATH_EXECUTABLE, base, sizeof(base)) == Z_OK) {
                zdbg_overlay_set_popup_fonts(s.overlay, (std::string(base) + "ui/fonts/Orbitron-Bold.ttf").c_str(),
                                             (std::string(base) + "ui/fonts/SairaSemiCondensed-SemiBold.ttf").c_str());
            }
        }
        struct WarmUi {
            Session *session = nullptr;
            bool show = false;
            std::string title;
            uint64_t last_present_ns = 0;
            int width = 0, height = 0;
            bool shown_any = false;
        } ui;
        ui.session = &s;
        ui.show = show_progress;
        ui.title = show_progress ? zstr_get("session.compiling_shaders") : "";
        if (show_progress)
            zp_window_get_drawable(s.window, &ui.width, &ui.height, nullptr);
        zr_context_warm_programs(
            s.render, (game->picture_additions & ZGAME_PICTURE_REFLECTIONS) != 0,
            (game->picture_additions & ZGAME_PICTURE_GLOW) != 0,
            [](int done, int total, void *user) -> bool {
                WarmUi *u = static_cast<WarmUi *>(user);
                if (zp_quit_waiting())
                    return false;
                if (!u->show || total <= 0)
                    return true;
                const uint64_t now = zp_time_ns();
                const bool edge = done == 0 || done >= total;
                if (!edge && u->last_present_ns != 0 && now - u->last_present_ns < 50000000ull)
                    return true;
                int w = 0, h = 0;
                zp_window_get_drawable(u->session->window, &w, &h, nullptr);
                if (w > 0 && h > 0 && (w != u->width || h != u->height)) {
                    u->width = w;
                    u->height = h;
                    zr_context_resize_quietly(u->session->render, w, h);
                }
                char detail[48];
                std::snprintf(detail, sizeof(detail), "%d / %d", std::min(done, total), total);
                const float frac = static_cast<float>(std::clamp(done, 0, total)) / static_cast<float>(total);
                zdbg_overlay_set_loading(u->session->overlay, u->title.c_str(), detail, frac);
                zr_context_set_overlay(u->session->render, zdbg_overlay_build(u->session->overlay));
                zr_context_present_overlay(u->session->render);
                u->last_present_ns = zp_time_ns();
                u->shown_any = true;
                return true;
            },
            &ui);
        if (ui.shown_any) {
            zdbg_overlay_set_loading(s.overlay, nullptr, nullptr, -1.0f);
            zr_context_set_overlay(s.render, nullptr);
        }
    }
    if (!args.hidden && !args.step)
        s.pause_unfocused = display_options.pause_unfocused;
    s.background_gamepad_option = input_options.background_gamepad;
    update_background_gamepad(&s);
    /* The sound options, after the choice of a silent or a stepped output above. */
    s.audio = audio_start(audio_options, s.log);
    /* A deterministic run follows no wall time, so a hold of the window changes nothing in it. */
    if (s.follow_window && !s.step && !s.replay)
        zp_set_window_hold_callback(window_held, &s);
    if (s.window)
        zp_set_surface_callback(surface_changed, &s);
    /* From here on every change of a setting is written at once, so that a crash loses none. The
     * command line's settings are held for the run and do not reach the file (display.h). */
    s.autosave = settings_autosave_start(settings, settings_path);
    /* The lists leave out the options of the picture additions the game does not call for. */
    zsettings_set_picture_additions(game->picture_additions);
    detectors_set_settings(s.autosave);
    /* The settings over the game. */
    if (s.overlay) {
        SettingsRows rows;
        rows.registry = settings;
        rows.input = input;
        rows.running_game = game->id;
        for (const ZGameModule *each : app_games()) {
            rows.games.push_back({each->id, each->label});
            if (each->achievements)
                rows.achievement_games.push_back(each->id);
        }
        const std::string program = data_identity.program[0] ? data_identity.program : "";
        if (game->save_transfer) {
            rows.saves = [game, program]() {
                SettingsSaves saves;
                saves.id = game->id;
                saves.label = game->label;
                saves.ready = true;
                saves.readable = save_files_list(game->save_transfer, program, &saves.slots);
                return std::vector<SettingsSaves>{std::move(saves)};
            };
        }
        GameMenuSaves menu_saves;
        menu_saves.game = game;
        menu_saves.program = program;
        menu_saves.main_pack = pack;
        s.menu = game_menu_create(s.window, s.render, rows, menu_saves, s.log);
        zdbg_overlay_set_settings(s.overlay, [](void *menu) { game_menu_open(static_cast<GameMenu *>(menu), ""); }, s.menu);
        if (args.settings_page)
            game_menu_open(s.menu, args.settings_category);
    }
    if (args.from_launcher)
        zp_parent_watch();

    ZGameRunArgs run = {};
    run.files = files;
    run.config = settings;
    run.render = s.render;
    run.overlay = s.overlay;
    run.debug_break = args.script_break.empty() ? nullptr : args.script_break.c_str();
    run.service = service;
    run.service_user = &s;
    run.frame_limit = args.frame_limit;
    run.look_for_discs = look_for_discs;
    run.wait_for_disc = wait_for_disc;
    run.autosave_on = autosave_on;
    g_save_anywhere = autosave_options.save_anywhere;
    run.save_anywhere_on = save_anywhere_on;
    g_quick_heal = field_options.quick_heal;
    g_quick_heal_priority = field_options.quick_heal_priority;
    g_quick_heal_notice = field_options.quick_heal_notice;
    g_quick_heal_confirm = field_options.quick_heal_confirm;
    g_fast_text = field_options.fast_text;
    g_cheat_health = field_options.cheat_health;
    g_cheat_money = field_options.cheat_money;
    g_cheat_points = field_options.cheat_points;
    g_cheat_level = field_options.cheat_level;
    g_cheat_items = field_options.cheat_items;
    g_cheat_game = game->id;
    run.quick_heal_on = quick_heal_on;
    run.quick_heal_priority = quick_heal_priority;
    run.quick_heal_notice = quick_heal_notice;
    run.quick_heal_confirm_on = quick_heal_confirm_on;
    run.quick_heal_notice_detail = quick_heal_notice_detail;
    run.fast_text_on = fast_text_on;
    run.disable_font_shadow = !mod_font_shadow;
    run.font_margin = mod_font_margin;
    run.caption_background = mod_caption_background;
    run.program = data_identity.program[0] ? data_identity.program : nullptr;
    /* The game's own arguments, after its id in the place of a program name. */
    std::vector<const char *> game_argv;
    game_argv.push_back(game->id);
    for (const std::string &arg : args.game_args)
        game_argv.push_back(arg.c_str());
    run.argc = static_cast<int>(game_argv.size());
    run.argv = game_argv.data();
    run.report_path = args.report.empty() ? nullptr : args.report.c_str();
    /* The run report collects from here on and is written when the game's run returns, before
     * the renderer finishes, so that its draw counters are those of the last executed frame. */
    if (run.report_path) {
        zr_scene_set_debug_stats(1);
        zreport_start(run.report_path, s.render);
    }
    if (args.float_trap && float_trap_start())
        float_trap_report();
    HeapTrim *heap_trim = heap_trim_start(s.log);
    s.achievement_options = &achievement_options;
    int reason = game->run(&run);
    achievements_stop(s.achievements);
    achievement_popup_clear();
    s.achievements = nullptr;
    g_quick_heal = nullptr;
    g_quick_heal_priority = nullptr;
    g_quick_heal_notice = nullptr;
    g_quick_heal_confirm = nullptr;
    g_fast_text = nullptr;
    heap_trim_stop(heap_trim);
    zdbg_freecam_set_save(nullptr, nullptr);
    detectors_end();
    if (run.report_path) {
        zreport_write(reason);
        zr_scene_set_debug_stats(-1);
    }
    /* The game's threads are parked now. The render thread draws and shows the last frame
     * and then waits for the end of the process, holding nothing a frame still needs. */
    zr_context_finish(s.render);
    perf_stats_end(s.stats);
    play_log_destroy(s.play_log);
    s.play_log = nullptr;
    /* The run may end right after the frame that a capture asks for. */
    if (!s.capture_path.empty())
        take_captures(&s, zr_context_submitted(s.render));
    if (args.state_hash) {
        /* What two runs of one recording in the step mode must agree on: the frames drawn, the
         * last picture and the game's memory. */
        std::vector<uint8_t> rgba = read_game_picture(s.render).rgba;
        ZmemInfo memory = {};
        zmem_info(&memory);
        uint64_t memory_hash = hash_game_memory(memory.committed_bytes);
        std::printf("state-hash frames=%llu logic-frames=%llu picture=%016llx memory=%016llx memory-bytes=%llu\n",
                    static_cast<unsigned long long>(zr_context_frames(s.render)),
                    static_cast<unsigned long long>(zrt_clock_frame_count()),
                    static_cast<unsigned long long>(XXH3_64bits(rgba.data(), rgba.size())),
                    static_cast<unsigned long long>(memory_hash),
                    static_cast<unsigned long long>(memory.committed_bytes));
        std::fflush(stdout);
    }

    /* The game's threads stay parked, so nothing they could touch is torn down except what
     * must reach the disk. The process ends right after. */
    int status = reason;
    if (game_menu_quits(s.menu) && status == Z_EXIT_QUIT)
        status = !game_menu_quits_to_desktop(s.menu) ? Z_EXIT_TO_LAUNCHER
                 : zp_parent_running()               ? Z_EXIT_TO_DESKTOP /* the launcher closes too */
                                                     : Z_EXIT_QUIT;
    if (args.frame_limit > 0) {
        uint64_t errors = zr_gpu_error_count(zr_context_gpu(s.render));
        uint64_t frames = zr_context_frames(s.render);
        zlog_write(s.log, ZLOG_INFO, "limited run: %llu frames, %llu graphics errors",
                   static_cast<unsigned long long>(frames), static_cast<unsigned long long>(errors));
        if (errors != 0 || frames < static_cast<uint64_t>(args.frame_limit))
            status = Z_EXIT_ERROR;
    }
    zr_gpu_keep_programs();
    debug_end(s.debug);
    speed_stop();
    disc_packs_destroy(s.disc_packs);
    s.disc_packs = nullptr;
    display_stop(s.display);
    zp_gamepad_set_background_events(false);
    zp_set_background_execution(false);
    zp_set_cursor_visible(true);
    zp_set_window_hold_callback(nullptr, nullptr);
    zp_set_surface_callback(nullptr, nullptr);
    audio_stop(s.audio);
    input_stop(input);
    display_restore_overrides(&overridden);
    if (!settings_path.empty())
        settings_save(settings, settings_path);
    /* The launcher that started the game comes to the front when it sees this status. Without one (the game was
     * started by itself, or the launcher was closed meanwhile) a new one opens, never in an automated run. */
    if (status == Z_EXIT_TO_LAUNCHER && !args.hidden && args.frame_limit == 0 && !zp_parent_running()) {
        std::vector<const char *> launcher;
        if (!args.data_dir.empty())
            launcher = {"--data-dir", args.data_dir.c_str()};
        launcher.push_back(nullptr);
        if (ZpProcess *process = zp_spawn_self_start(launcher.data()))
            zp_process_free(process);
    }
    return status;
}
