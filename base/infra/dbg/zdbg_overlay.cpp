/* The debug overlay: the panels of the debug content registry, their menu bar by group, the
 * settings page, and the layout file that keeps where the panels are. */
#include "zohar/zdbg.h"
#include "zohar/zdbg_detectors.h"

#include "zdbg_problems_internal.h"
#include "zdbg_registry.h"
#include "zdbg_world_internal.h"
#include "zohar/zdbg_content.h"
#include "zohar/zdbg_pick.h"
#include "zohar/zdbg_world.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zstr.h"

#include <SDL3/SDL.h>

#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include <stb_image.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

const float kBuiltInFontSize = 13.0f;

/* A single panel and the page. */
struct Panel {
    std::string name;
    void (*draw)(void *);
    void *user;
    bool open;
};

/* What the overlay keeps of a registered panel, by its id: whether it is open and its place in
 * the arrangement made by zdbg_overlay_open_panels. */
struct PanelState {
    bool open = false;
    int tile = -1;
    int tile_count = 0;
};

/* The panel open until a layout file says otherwise. */
const char *const kFirstPanelId = "base.performance";
const char *const kOverlayActions[] = {"base.panel", "base.overlay", "base.layout"};

} // namespace

struct ZdbgOverlay {
    ZpWindow *window = nullptr;
    ZrGpuDevice *gpu = nullptr;
    ImGuiContext *context = nullptr;
    bool visible = false;
    bool nav_focus = false;          /* F1 overlay captures gamepad/keyboard navigation (toggleable to Game) */
    bool want_initial_focus = false; /* set when F1 opens to focus menu bar / activate gamepad cursor */
    bool wait_back_release = false;  /* wait for Select/Back release after LB+Select opens F1 */
    bool wait_cancel_release = false;
    std::string focus_panel_id; /* panel just opened from menu bar that should take focus */
    std::map<std::string, PanelState> states; /* by panel id, also for panels not registered yet */
    bool single = false;
    Panel single_panel = {};
    std::string open_words;    /* the request of zdbg_overlay_open_panels, applied to later panels too */
    size_t panels_matched = 0; /* the registered panels when open_words was last applied */
    void (*open_settings)(void *user) = nullptr; /* zdbg_overlay_set_settings */
    void *open_settings_user = nullptr;
    Panel page = {};
    bool has_page = false;
    bool page_open = false;
    bool page_focus = false; /* the page was just opened and takes the focus */
    bool font_pending = false;
    bool style_dirty = true;
    std::string font_path;
    float font_size = 0;
    float user_scale = 1.0f;    /* user scale multiplier in [0.75, 2.0], saved in layout ini */
    float applied_scale = 0.0f; /* last auto_scale * user_scale applied to ImGui style */
    std::string layout_path;    /* the layout file, empty for none */
    std::string layout_written; /* what the file holds, as last read or written */
    std::string open_signature; /* the ids of the open panels at the last frame */
    bool reset_places = false;  /* the next frame puts the open panels back in their first places */
    bool marks = true;          /* the problems' notice and mark may be drawn (zdbg_overlay_set_marks) */

    int picture[4] = {0, 0, 0, 0};     /* the game picture's rectangle in the window, width 0 for the whole */
    int picture_units = ZR_GAME_WIDTH; /* the picture's width in drawing units */
    bool pick_press = false;           /* the left button went down for the pick tool: its release is taken too */

    std::vector<std::string> notices; /* zdbg_overlay_set_notices */
    struct Popup {
        std::string title, text;
        float alpha;
        std::string icon; /* a PNG file at the left, "" for none */
    };
    std::vector<Popup> popups; /* zdbg_overlay_set_popups */
    int popup_place = 0;
    std::string popup_title_path, popup_text_path; /* zdbg_overlay_set_popup_fonts */
    ImFont *popup_title_font = nullptr, *popup_text_font = nullptr;
    bool popup_fonts_pending = false;
    std::vector<std::string> challenge_icons; /* zdbg_overlay_set_indicators */
    int indicator_place = 5, progress_place = 5; /* ZDBG_PLACE_* of each */
    Popup progress;
    std::string progress_icon;
    bool progress_shown = false;
    std::map<std::string, ZrGpuTexture *> icons; /* by file, loaded as they are first shown */
    std::map<std::string, Uint64> icon_retry; /* a file that did not load: not read again before this tick */
    std::string status; /* zdbg_overlay_set_status, shown even with the panels hidden */
    ZdbgState status_state = ZDBG_STATE_PLAIN;
    bool loading_shown = false; /* zdbg_overlay_set_loading */
    std::string loading_title, loading_detail;
    float loading_progress = 0.0f;

    std::vector<ZrGpuUiVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<ZrGpuUiCommand> commands;
    ZrGpuUiList list = {};

    bool passive_cached = false;
    std::string cached_status;
    ZdbgState cached_status_state = ZDBG_STATE_PLAIN;
    std::vector<std::string> cached_notices;
    bool cached_popups_wanted = false;
    std::vector<Popup> cached_popups;
    int cached_popup_place = 0;
    std::vector<std::string> cached_challenge_icons;
    int cached_indicator_place = 5, cached_progress_place = 5;
    Popup cached_progress;
    std::string cached_progress_icon;
    bool cached_progress_shown = false;
    int cached_win_w = 0, cached_win_h = 0;
    int cached_px_w = 0, cached_px_h = 0;
};

namespace {

void update_texture(ZdbgOverlay *o, ImTextureData *tex) {
    if (tex->Status == ImTextureStatus_WantCreate) {
        ZrGpuTexture *t = zr_gpu_texture_create(o->gpu, tex->Width, tex->Height, ZR_GPU_FORMAT_RGBA8,
                                                ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        zr_gpu_texture_write(o->gpu, t, 0, 0, tex->Width, tex->Height, tex->GetPixels());
        tex->SetTexID(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(t)));
        tex->SetStatus(ImTextureStatus_OK);
    } else if (tex->Status == ImTextureStatus_WantUpdates) {
        ZrGpuTexture *t = reinterpret_cast<ZrGpuTexture *>(static_cast<uintptr_t>(tex->GetTexID()));
        std::vector<uint8_t> rows;
        for (const ImTextureRect &r : tex->Updates) {
            /* The rectangle's rows are not contiguous in the atlas, so they are gathered first. */
            rows.resize(static_cast<size_t>(r.w) * r.h * 4);
            for (int y = 0; y < r.h; y++)
                std::memcpy(&rows[static_cast<size_t>(y) * r.w * 4], tex->GetPixelsAt(r.x, r.y + y),
                            static_cast<size_t>(r.w) * 4);
            zr_gpu_texture_write(o->gpu, t, r.x, r.y, r.w, r.h, rows.data());
        }
        tex->SetStatus(ImTextureStatus_OK);
    } else if (tex->Status == ImTextureStatus_WantDestroy && tex->UnusedFrames > 0) {
        ZrGpuTexture *t = reinterpret_cast<ZrGpuTexture *>(static_cast<uintptr_t>(tex->GetTexID()));
        zr_gpu_texture_destroy(o->gpu, t);
        tex->SetTexID(ImTextureID_Invalid);
        tex->SetStatus(ImTextureStatus_Destroyed);
    }
}

/* The kinds of zmem scopes in words: how long what they hold lives. */
const char *scope_kind_text(int kind) {
    static const char *const kKinds[] = {"whole run", "game session", "scene", "screen", "overlay", "frame"};
    return kind >= 0 && kind < 6 ? kKinds[kind] : "?";
}

const char *const kScopeKindHelp =
    "How long the scope's memory lives: the whole run of the program, one game session, one scene (freed at each "
    "change of place), one screen of a menu, the time an overlay of the game is loaded, or one frame.";

/* The game memory: the range of addresses the game's records live in, the scopes that hold them
 * and the limits of the original game that the game reports as watch values. */
void draw_memory(void *) {
    static const double kMiB = 1048576.0;
    ZmemInfo info;
    zmem_info(&info);
    if (info.range_bytes == 0) {
        ImGui::TextUnformatted("The game's memory range is not reserved: no game runs in this process.");
        return;
    }
    ImGui::Text("Game memory in use: %.1f MiB in %u blocks, of %.0f MiB reserved",
                static_cast<double>(info.live_bytes) / kMiB, info.live_blocks,
                static_cast<double>(info.range_bytes) / kMiB);
    zdbg_tooltip("What the game's records take now. The reserved range is a span of addresses kept for them: only "
                 "the part in use takes memory of the machine.");
    ImGui::Text("Most in use so far: %.1f MiB. Taken from the system: %.1f MiB",
                static_cast<double>(info.high_water_bytes) / kMiB, static_cast<double>(info.committed_bytes) / kMiB);
    zdbg_tooltip("The highest use since the start (the high water mark), and the part of the range that the system "
                 "has given memory to (committed), which does not shrink when blocks are freed.");
    ZmemScopeInfo scopes[64];
    int count = std::min(zmem_scope_list(scopes, 64), 64);
    ImGui::Separator();
    ImGui::Text("%d scopes: each holds the blocks of one part of the game and is freed whole", count);
    float name_width = ImGui::CalcTextSize("scope").x;
    for (int i = 0; i < count; i++)
        name_width = std::max(name_width, ImGui::CalcTextSize(scopes[i].name ? scopes[i].name : "?").x);
    if (ImGui::BeginTable("scopes", 5,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("scope", ImGuiTableColumnFlags_WidthFixed, name_width);
        ImGui::TableSetupColumn("lives for");
        ImGui::TableSetupColumn("blocks");
        ImGui::TableSetupColumn("in use");
        ImGui::TableSetupColumn("most so far", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (int i = 0; i < count; i++) {
            const ZmemScopeInfo &scope = scopes[i];
            char value[64];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(scope.name ? scope.name : "?");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(scope_kind_text(scope.kind));
            zdbg_tooltip(kScopeKindHelp);
            ImGui::TableNextColumn();
            ImGui::Text("%u", scope.live_blocks);
            ImGui::TableNextColumn();
            zdbg_format_value(static_cast<double>(scope.live_bytes), ZDBG_UNIT_BYTES, value, sizeof(value));
            ImGui::TextUnformatted(value);
            ImGui::TableNextColumn();
            ImGui::PushID(i);
            if (scope.limit_bytes) {
                double fill = static_cast<double>(scope.high_water_bytes) / static_cast<double>(scope.limit_bytes);
                zdbg_meter(nullptr, static_cast<double>(scope.high_water_bytes), static_cast<double>(scope.limit_bytes),
                           ZDBG_UNIT_BYTES,
                           fill >= 1.0   ? ZDBG_STATE_ERROR
                           : fill >= 0.9 ? ZDBG_STATE_WARNING
                                         : ZDBG_STATE_GOOD);
                zdbg_tooltip("The most this scope held so far against the limit it was given: past the limit the "
                             "original game would have run out of room.");
            } else {
                zdbg_format_value(static_cast<double>(scope.high_water_bytes), ZDBG_UNIT_BYTES, value, sizeof(value));
                ImGui::Text("%s, no limit", value);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    /* The original's limits that the game watches: the watch values with a limit, as meters. */
    int shown = 0;
    for (int i = 0; i < zdbg_watch_count(); i++) {
        ZdbgWatchValue watch;
        if (!zdbg_watch_read(i, &watch) || watch.limit <= 0)
            continue;
        if (shown++ == 0) {
            ImGui::Separator();
            ImGui::TextUnformatted("Limits of the original game");
            zdbg_tooltip("Tables and areas of a fixed size in the original game. A red bar means the original would "
                         "have run out of room here.");
        }
        ImGui::PushID(1000 + i);
        zdbg_meter(zdbg_registry::text_of(watch.label_key), watch.value, watch.limit, watch.unit, watch.state);
        ImGui::PopID();
    }
}

} // namespace

namespace {

/* The English title of a panel, which --overlay-panels matches beside its id. */
std::string english_title(const zdbg_registry::Panel &p) {
    const char *english = zstr_english(p.title_key.c_str());
    return english ? english : p.title_key;
}

/* Whether the panel may be shown now: a panel that changes the game only while that is allowed. */
bool panel_allowed(const zdbg_registry::Panel &p) {
    return !(p.flags & ZDBG_CHANGES_GAME) || zdbg_game_changes_allowed();
}

/* Opens the panels that the words of zdbg_overlay_open_panels match, side by side. */
int apply_open_words(ZdbgOverlay *o) {
    std::vector<std::string> list;
    std::string word;
    for (const char *c = o->open_words.c_str();; c++) {
        if (*c == ',' || *c == 0) {
            if (!word.empty())
                list.push_back(word);
            word.clear();
            if (*c == 0)
                break;
        } else {
            word += static_cast<char>(std::tolower(static_cast<unsigned char>(*c)));
        }
    }
    const std::vector<zdbg_registry::Panel> &panels = zdbg_registry::panels();
    o->panels_matched = panels.size();
    std::vector<std::string> chosen;
    for (const zdbg_registry::Panel &panel : panels) {
        std::string names = panel.id + "\n" + english_title(panel);
        for (char &c : names)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (const std::string &w : list) {
            if (names.find(w) != std::string::npos) {
                chosen.push_back(panel.id);
                break;
            }
        }
    }
    for (auto &entry : o->states)
        entry.second.open = false;
    for (size_t i = 0; i < chosen.size(); i++) {
        PanelState &state = o->states[chosen[i]];
        state.open = true;
        state.tile = static_cast<int>(i);
        state.tile_count = static_cast<int>(chosen.size());
    }
    return static_cast<int>(chosen.size());
}

/* The ids of the open panels and user scale, one per line: what the layout file lists. */
std::string open_signature(const ZdbgOverlay *o) {
    char scale_buf[32];
    std::snprintf(scale_buf, sizeof(scale_buf), "scale=%.2f\n", o->user_scale);
    std::string text(scale_buf);
    for (const auto &entry : o->states) {
        if (entry.second.open)
            text += entry.first + "\n";
    }
    return text;
}

/* The list of open panels in the layout file, as an entry of the interface library's own file:
 * "[ZoharPanels][Open]" then optional "scale=F" and one "open=ID" line per panel. */
void *layout_read_open(ImGuiContext *, ImGuiSettingsHandler *handler, const char *name) {
    ZdbgOverlay *o = static_cast<ZdbgOverlay *>(handler->UserData);
    if (std::strcmp(name, "Open") != 0)
        return nullptr;
    for (auto &entry : o->states)
        entry.second.open = false;
    return o;
}

void layout_read_line(ImGuiContext *, ImGuiSettingsHandler *, void *entry, const char *line) {
    ZdbgOverlay *o = static_cast<ZdbgOverlay *>(entry);
    if (std::strncmp(line, "open=", 5) == 0 && line[5]) {
        o->states[line + 5].open = true;
    } else if (std::strncmp(line, "scale=", 6) == 0) {
        float parsed = 0.0f;
        if (std::sscanf(line + 6, "%f", &parsed) == 1) {
            o->user_scale = std::clamp(parsed, 0.75f, 2.0f);
            o->style_dirty = true;
        }
    }
}

void layout_write_all(ImGuiContext *, ImGuiSettingsHandler *handler, ImGuiTextBuffer *out) {
    ZdbgOverlay *o = static_cast<ZdbgOverlay *>(handler->UserData);
    out->appendf("[%s][Open]\n", handler->TypeName);
    if (std::fabs(o->user_scale - 1.0f) >= 0.01f)
        out->appendf("scale=%.2f\n", o->user_scale);
    for (const auto &entry : o->states) {
        if (entry.second.open)
            out->appendf("open=%s\n", entry.first.c_str());
    }
    out->append("\n");
}

/* Opens the panels of a named layout and closes the others. */
bool open_layout(ZdbgOverlay *o, const std::string &id) {
    for (const zdbg_registry::Layout &layout : zdbg_registry::layouts()) {
        if (layout.id != id)
            continue;
        for (auto &entry : o->states)
            entry.second.open = false;
        for (const std::string &panel : layout.panels)
            o->states[panel].open = true;
        return true;
    }
    return false;
}

/* ---- The overlay's actions ---- */

ZdbgOverlay *g_action_overlay = nullptr; /* the overlay the actions below work on */

int panel_choices(void *, ZdbgChoice *out, int max) {
    const std::vector<zdbg_registry::Panel> &panels = zdbg_registry::panels();
    for (int i = 0; i < max && i < static_cast<int>(panels.size()); i++)
        out[i] = {i, panels[static_cast<size_t>(i)].id.c_str(),
                  zdbg_registry::text_of(panels[static_cast<size_t>(i)].title_key.c_str())};
    return static_cast<int>(panels.size());
}

int run_panel(void *, const int *values, const char *const *, char *result, size_t size) {
    const std::vector<zdbg_registry::Panel> &panels = zdbg_registry::panels();
    if (!g_action_overlay || values[0] < 0 || values[0] >= static_cast<int>(panels.size())) {
        std::snprintf(result, size, "no such panel");
        return Z_ERROR_NOT_FOUND;
    }
    const zdbg_registry::Panel &p = panels[static_cast<size_t>(values[0])];
    g_action_overlay->states[p.id].open = values[1] != 0;
    std::snprintf(result, size, "the panel %s is %s", p.id.c_str(), values[1] ? "open" : "closed");
    return Z_OK;
}

int run_overlay(void *, const int *values, const char *const *, char *result, size_t size) {
    if (!g_action_overlay)
        return Z_ERROR_NOT_FOUND;
    zdbg_overlay_set_visible(g_action_overlay, values[0] != 0);
    std::snprintf(result, size, "the debug panels are %s", values[0] ? "shown" : "hidden");
    return Z_OK;
}

int layout_choices(void *, ZdbgChoice *out, int max) {
    const std::vector<zdbg_registry::Layout> &layouts = zdbg_registry::layouts();
    for (int i = 0; i < max && i < static_cast<int>(layouts.size()); i++)
        out[i] = {i, layouts[static_cast<size_t>(i)].id.c_str(),
                  zdbg_registry::text_of(layouts[static_cast<size_t>(i)].title_key.c_str())};
    return static_cast<int>(layouts.size());
}

int run_layout(void *, const int *values, const char *const *, char *result, size_t size) {
    const std::vector<zdbg_registry::Layout> &layouts = zdbg_registry::layouts();
    if (!g_action_overlay || values[0] < 0 || values[0] >= static_cast<int>(layouts.size()))
        return Z_ERROR_NOT_FOUND;
    open_layout(g_action_overlay, layouts[static_cast<size_t>(values[0])].id);
    std::snprintf(result, size, "the layout %s is open", layouts[static_cast<size_t>(values[0])].id.c_str());
    return Z_OK;
}

void register_overlay_content(ZdbgOverlay *o) {
    g_action_overlay = o;
    ZdbgPanelDesc panel = {};
    o->states[kFirstPanelId].open = true; /* open until a layout file says otherwise */
    panel.id = "base.memory";
    panel.title_key = "Memory";
    panel.group = ZDBG_GROUP_PROGRAM;
    panel.audience = ZDBG_FOR_DEVELOPER;
    panel.help_key = "The game's memory by scope, and the limits of the original game that the game watches.";
    panel.draw = draw_memory;
    zdbg_add_panel(&panel);
    zdbg_console_register();
    zdbg_problems_register_panels();
    zdbg_world_register();
    /* The named layouts in their order; the program's and the game's parts add their panels. */
    zdbg_add_layout("tester", "overlay.layout.tester", "");
    zdbg_add_layout("performance", "overlay.layout.performance", "base.performance,base.watch");

    static const ZdbgParam kPanelParams[] = {
        {"panel", ZDBG_PARAM_CHOICE, 0, 0, -1, panel_choices},
        {"open", ZDBG_PARAM_BOOL, 0, 0, 1, nullptr},
    };
    ZdbgActionDesc action = {};
    action.id = kOverlayActions[0];
    action.label_key = "Open or close a debug panel";
    action.help_key = "Opens (open=1) or closes (open=0) the debug panel of this id. The debug panels show while "
                      "the overlay is shown (F1, or base.overlay).";
    action.audience = ZDBG_FOR_DEVELOPER;
    action.params = kPanelParams;
    action.param_count = 2;
    action.run = run_panel;
    zdbg_add_action(&action);
    static const ZdbgParam kOverlayParams[] = {{"visible", ZDBG_PARAM_BOOL, 0, 0, 1, nullptr}};
    action.id = kOverlayActions[1];
    action.label_key = "Show or hide the debug panels";
    action.help_key = "Shows (visible=1) or hides (visible=0) the debug panels and their menu bar, as F1 does.";
    action.params = kOverlayParams;
    action.param_count = 1;
    action.run = run_overlay;
    zdbg_add_action(&action);
    static const ZdbgParam kLayoutParams[] = {{"name", ZDBG_PARAM_CHOICE, 0, 0, -1, layout_choices}};
    action.id = kOverlayActions[2];
    action.label_key = "Open a named layout of panels";
    action.help_key = "Opens the panels of a layout of the Layout menu (tester, performance, scripts) and closes "
                      "the others.";
    action.params = kLayoutParams;
    action.run = run_layout;
    zdbg_add_action(&action);
}

} // namespace

ZdbgOverlay *zdbg_overlay_create(ZpWindow *window, ZrGpuDevice *gpu) {
    ZdbgOverlay *o = new ZdbgOverlay();
    o->window = window;
    o->gpu = gpu;
    IMGUI_CHECKVERSION();
    o->context = ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr; /* the layout file is read and written here (zdbg_overlay_set_layout_file) */
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    io.BackendRendererName = "zr_gpu";
    /* Use the built-in scalable vector font so DPI / handheld scaling stays sharp. */
    io.Fonts->AddFontDefaultVector();
    ImGui::StyleColorsDark();
    ImGui_ImplSDL3_InitForOther(static_cast<SDL_Window *>(zp_window_library_handle(window)));
    /* Merge all connected gamepads so virtual/secondary controllers on handhelds work too. */
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    ImGuiSettingsHandler handler;
    handler.TypeName = "ZoharPanels";
    handler.TypeHash = ImHashStr("ZoharPanels");
    handler.ReadOpenFn = layout_read_open;
    handler.ReadLineFn = layout_read_line;
    handler.WriteAllFn = layout_write_all;
    handler.UserData = o;
    ImGui::AddSettingsHandler(&handler);
    register_overlay_content(o);
    return o;
}

void zdbg_overlay_destroy(ZdbgOverlay *o) {
    if (!o)
        return;
    zdbg_overlay_save_layout(o);
    if (g_action_overlay == o) {
        g_action_overlay = nullptr;
        for (const char *id : kOverlayActions)
            zdbg_registry::remove_action(id);
    }
    ImGui::SetCurrentContext(o->context);
    for (ImTextureData *tex : ImGui::GetPlatformIO().Textures) {
        if (tex->RefCount == 1 && tex->GetTexID() != ImTextureID_Invalid) {
            zr_gpu_texture_destroy(o->gpu, reinterpret_cast<ZrGpuTexture *>(static_cast<uintptr_t>(tex->GetTexID())));
            tex->SetTexID(ImTextureID_Invalid);
            tex->SetStatus(ImTextureStatus_Destroyed);
        }
    }
    for (const auto &icon : o->icons)
        zr_gpu_texture_destroy(o->gpu, icon.second);
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext(o->context);
    delete o;
}

int zdbg_overlay_open_panels(ZdbgOverlay *o, const char *words) {
    o->open_words = words ? words : "";
    return apply_open_words(o);
}

int zdbg_overlay_set_layout_file(ZdbgOverlay *o, const char *path) {
    o->layout_path = path ? path : "";
    o->layout_written.clear();
    if (o->layout_path.empty())
        return Z_OK;
    std::FILE *f = std::fopen(o->layout_path.c_str(), "rb");
    if (!f)
        return Z_OK; /* no file yet: the default layout, written when it changes */
    std::string text;
    char buffer[4096];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
        text.append(buffer, n);
    bool failed = std::ferror(f) != 0;
    std::fclose(f);
    if (failed)
        return Z_ERROR_IO;
    ImGui::SetCurrentContext(o->context);
    ImGui::LoadIniSettingsFromMemory(text.data(), text.size());
    o->layout_written = text;
    o->open_signature = open_signature(o);
    return Z_OK;
}

void zdbg_overlay_save_layout(ZdbgOverlay *o) {
    if (o->layout_path.empty())
        return;
    ImGui::SetCurrentContext(o->context);
    size_t size = 0;
    const char *data = ImGui::SaveIniSettingsToMemory(&size);
    ImGui::GetIO().WantSaveIniSettings = false;
    std::string text(data, size);
    if (text == o->layout_written)
        return;
    /* A new file beside the old one, then put in its place, so that a crash leaves one whole. */
    std::string temporary = o->layout_path + ".new";
    std::FILE *f = std::fopen(temporary.c_str(), "wb");
    bool written = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (f)
        written = std::fclose(f) == 0 && written;
    if (written)
        std::remove(o->layout_path.c_str());
    if (!written || std::rename(temporary.c_str(), o->layout_path.c_str()) != 0) {
        zlog_write(zlog_channel("dbg"), ZLOG_WARN, "the layout of the debug panels cannot be written to '%s'",
                   o->layout_path.c_str());
        std::remove(temporary.c_str());
    }
    o->layout_written = text; /* not tried again until it changes */
}

void zdbg_overlay_set_single_panel(ZdbgOverlay *o, const char *title, void (*draw)(void *user), void *user) {
    o->single = true;
    o->single_panel = {title, draw, user, true};
    o->passive_cached = false;
}

namespace {

/* Clears held ImGui input and OS mouse capture once the overlay has no interactive window open, so
 * nothing stays stuck held or captured while NewFrame() is no longer running. */
void clear_hidden_input(ZdbgOverlay *o) {
    if (o->visible || o->page_open || o->single)
        return;
    o->pick_press = false;
    ImGui::SetCurrentContext(o->context);
    ImGuiIO &io = ImGui::GetIO();
    io.ClearEventsQueue();
    io.ClearInputKeys();
    io.ClearInputMouse();
    SDL_CaptureMouse(false);
}

template <typename Popup> bool same_popup(const Popup &a, const Popup &b) {
    return a.title == b.title && a.text == b.text && a.alpha == b.alpha && a.icon == b.icon;
}

} // namespace

void zdbg_overlay_set_visible(ZdbgOverlay *o, bool visible) {
    if (o->visible != visible)
        o->passive_cached = false;
    const bool opening = visible && !o->visible;
    o->visible = visible;
    if (opening) {
        o->nav_focus = true;
        o->want_initial_focus = true;
        o->wait_back_release = true;
        o->wait_cancel_release = true;
    } else if (!visible) {
        o->nav_focus = false;
        o->want_initial_focus = false;
        o->focus_panel_id.clear();
        o->pick_press = false;
    }
    clear_hidden_input(o);
}

void zdbg_overlay_set_nav_focus(ZdbgOverlay *o, bool focus) {
    if (!o)
        return;
    o->nav_focus = focus && o->visible;
}

bool zdbg_overlay_nav_focus(const ZdbgOverlay *o) {
    return o && o->visible && o->nav_focus;
}

bool zdbg_overlay_visible(const ZdbgOverlay *o) {
    return o->visible;
}

void zdbg_overlay_set_settings(ZdbgOverlay *o, void (*open)(void *user), void *user) {
    o->open_settings = open;
    o->open_settings_user = user;
}

void zdbg_overlay_set_page(ZdbgOverlay *o, const char *title, void (*draw)(void *user), void *user) {
    o->page = {title ? title : "", draw, user, false};
    o->has_page = draw != nullptr;
}

void zdbg_overlay_set_page_open(ZdbgOverlay *o, bool open) {
    open = open && o->has_page;
    if (o->page_open != open)
        o->passive_cached = false;
    o->page_focus = open && !o->page_open;
    o->page_open = open;
    clear_hidden_input(o);
}

bool zdbg_overlay_page_open(const ZdbgOverlay *o) {
    return o->page_open;
}

bool zdbg_overlay_active(const ZdbgOverlay *o) {
    return o->visible || o->page_open;
}

void zdbg_overlay_set_status(ZdbgOverlay *o, const char *text, ZdbgState state) {
    std::string next = text ? text : "";
    if (next != o->status || state != o->status_state) {
        o->status = std::move(next);
        o->status_state = state;
        o->passive_cached = false;
    }
}

void zdbg_overlay_set_notices(ZdbgOverlay *o, const char *const *texts, int count) {
    std::vector<std::string> next;
    next.reserve(count > 0 ? static_cast<size_t>(count) : 0);
    for (int i = 0; i < count; i++) {
        if (texts[i] && texts[i][0])
            next.emplace_back(texts[i]);
    }
    if (next != o->notices) {
        o->notices = std::move(next);
        o->passive_cached = false;
    }
}

void zdbg_overlay_set_popups(ZdbgOverlay *o, const ZdbgPopup *popups, int count, int place) {
    decltype(o->popups) next;
    for (int i = 0; popups && i < count; i++)
        next.push_back({popups[i].title ? popups[i].title : "", popups[i].text ? popups[i].text : "",
                        std::clamp(popups[i].alpha, 0.0f, 1.0f), popups[i].icon ? popups[i].icon : ""});
    place = std::clamp(place, 0, ZDBG_PLACES - 1);
    bool same = place == o->popup_place && next.size() == o->popups.size();
    for (size_t i = 0; same && i < next.size(); i++)
        same = same_popup(next[i], o->popups[i]);
    if (same)
        return;
    o->popups = std::move(next);
    o->popup_place = place;
    o->passive_cached = false;
}

void zdbg_overlay_set_indicators(ZdbgOverlay *o, const char *const *icons, int count, const ZdbgPopup *progress,
                                 const char *progress_icon, int indicator_place, int progress_place) {
    decltype(o->challenge_icons) next;
    for (int i = 0; icons && i < count; i++)
        if (icons[i] && icons[i][0])
            next.emplace_back(icons[i]);
    indicator_place = std::clamp(indicator_place, 0, ZDBG_PLACES - 1);
    progress_place = std::clamp(progress_place, 0, ZDBG_PLACES - 1);
    decltype(o->progress) card{};
    if (progress)
        card = {progress->title ? progress->title : "", progress->text ? progress->text : "",
                std::clamp(progress->alpha, 0.0f, 1.0f), ""};
    const std::string icon = progress_icon ? progress_icon : "";
    if (next == o->challenge_icons && indicator_place == o->indicator_place && progress_place == o->progress_place &&
        (progress != nullptr) == o->progress_shown &&
        (!progress || (same_popup(card, o->progress) && icon == o->progress_icon)))
        return;
    o->challenge_icons = std::move(next);
    o->indicator_place = indicator_place;
    o->progress_place = progress_place;
    o->progress_shown = progress != nullptr;
    if (progress)
        o->progress = std::move(card);
    o->progress_icon = icon;
    o->passive_cached = false;
}

void zdbg_overlay_set_popup_fonts(ZdbgOverlay *o, const char *title_path, const char *text_path) {
    const std::string title = title_path ? title_path : "", text = text_path ? text_path : "";
    if (title == o->popup_title_path && text == o->popup_text_path)
        return;
    o->popup_title_path = title;
    o->popup_text_path = text;
    o->popup_fonts_pending = true;
    o->passive_cached = false;
}

void zdbg_overlay_set_loading(ZdbgOverlay *o, const char *title, const char *detail, float progress) {
    if (!o)
        return;
    if (!title || !title[0] || progress < 0.0f) {
        o->loading_shown = false;
        o->loading_title.clear();
        o->loading_detail.clear();
        o->loading_progress = 0.0f;
    } else {
        o->loading_shown = true;
        o->loading_title = title;
        o->loading_detail = detail ? detail : "";
        o->loading_progress = std::clamp(progress, 0.0f, 1.0f);
    }
    o->passive_cached = false;
}

void zdbg_overlay_set_marks(ZdbgOverlay *o, bool allowed) {
    if (o->marks != allowed) {
        o->marks = allowed;
        o->passive_cached = false;
    }
}

namespace {

/* The mark of problems not seen yet shows only while the tester tools are on. */
bool marks_wanted(const ZdbgOverlay *o) {
    return o->marks && !o->single && zdbg_problems_marks_wanted(zdbg_game_changes_allowed());
}

bool popups_wanted(const ZdbgOverlay *o) {
    return o->marks && !o->single && (!o->popups.empty() || !o->challenge_icons.empty() || o->progress_shown);
}

bool notices_wanted(const ZdbgOverlay *o) {
    return o->marks && !o->single && !o->notices.empty();
}

void overlay_window_sizes(const ZdbgOverlay *o, int *win_w, int *win_h, int *px_w, int *px_h) {
    *win_w = *win_h = *px_w = *px_h = 0;
    if (!o->window)
        return;
    SDL_Window *sdl_win = static_cast<SDL_Window *>(zp_window_library_handle(o->window));
    if (!sdl_win)
        return;
    SDL_GetWindowSize(sdl_win, win_w, win_h);
    SDL_GetWindowSizeInPixels(sdl_win, px_w, px_h);
}

bool icon_ready_to_try(const ZdbgOverlay *o, const std::string &path) {
    if (path.empty() || o->icons.find(path) != o->icons.end())
        return false;
    const auto retry = o->icon_retry.find(path);
    return retry == o->icon_retry.end() || SDL_GetTicks() >= retry->second;
}

/* Whether what achievements show still changes: a fading popup or progress card moves, and an
 * icon not yet loaded is retried once its cooldown ends. Static popups at full alpha and loaded
 * indicators stand still and use the passive cache. */
bool popups_moving(const ZdbgOverlay *o) {
    if (!popups_wanted(o))
        return false;
    if (o->popup_fonts_pending)
        return true;
    for (const ZdbgOverlay::Popup &p : o->popups)
        if (p.alpha < 1.0f || icon_ready_to_try(o, p.icon))
            return true;
    if (o->progress_shown && (o->progress.alpha < 1.0f || icon_ready_to_try(o, o->progress_icon)))
        return true;
    for (const std::string &path : o->challenge_icons)
        if (icon_ready_to_try(o, path))
            return true;
    return false;
}

bool overlay_is_passive(const ZdbgOverlay *o) {
    return !o->visible && !o->page_open && !o->single && !o->font_pending && !o->popup_fonts_pending &&
           !o->loading_shown && !marks_wanted(o) && !popups_moving(o) && !zdbg_world_any_on();
}

bool overlay_has_pending_textures(const ZdbgOverlay *o) {
    ImGui::SetCurrentContext(o->context);
    for (const ImTextureData *tex : ImGui::GetPlatformIO().Textures) {
        if (tex->Status != ImTextureStatus_OK && tex->Status != ImTextureStatus_Destroyed)
            return true;
    }
    return false;
}

bool passive_cache_matches(const ZdbgOverlay *o, int win_w, int win_h, int px_w, int px_h) {
    if (!o->passive_cached || o->font_pending || o->popup_fonts_pending || overlay_has_pending_textures(o))
        return false;
    if (o->cached_status != o->status || o->cached_status_state != o->status_state)
        return false;
    if (o->cached_win_w != win_w || o->cached_win_h != win_h || o->cached_px_w != px_w || o->cached_px_h != px_h)
        return false;
    if (notices_wanted(o)) {
        if (o->cached_notices != o->notices)
            return false;
    } else if (!o->cached_notices.empty()) {
        return false;
    }
    const bool want_popups = popups_wanted(o);
    if (want_popups != o->cached_popups_wanted)
        return false;
    if (want_popups) {
        if (o->cached_popup_place != o->popup_place || o->cached_popups.size() != o->popups.size())
            return false;
        for (size_t i = 0; i < o->popups.size(); i++)
            if (!same_popup(o->cached_popups[i], o->popups[i]))
                return false;
        if (o->cached_indicator_place != o->indicator_place || o->cached_challenge_icons != o->challenge_icons)
            return false;
        if (o->cached_progress_shown != o->progress_shown)
            return false;
        if (o->progress_shown &&
            (o->cached_progress_place != o->progress_place || !same_popup(o->cached_progress, o->progress) ||
             o->cached_progress_icon != o->progress_icon))
            return false;
    }
    return true;
}

} // namespace

bool zdbg_overlay_drawn(const ZdbgOverlay *o) {
    return zdbg_overlay_active(o) || o->loading_shown || !o->status.empty() || notices_wanted(o) || popups_wanted(o) ||
           marks_wanted(o) || (!o->single && zdbg_world_any_on());
}

bool zdbg_overlay_needs_build(const ZdbgOverlay *o) {
    if (!zdbg_overlay_drawn(o))
        return false;
    if (!overlay_is_passive(o))
        return true;
    int win_w = 0, win_h = 0, px_w = 0, px_h = 0;
    overlay_window_sizes(o, &win_w, &win_h, &px_w, &px_h);
    return !passive_cache_matches(o, win_w, win_h, px_w, px_h);
}

void zdbg_overlay_set_picture_rect(ZdbgOverlay *o, int x, int y, int width, int height) {
    o->picture[0] = x;
    o->picture[1] = y;
    o->picture[2] = width;
    o->picture[3] = height;
}

void zdbg_overlay_set_picture_width(ZdbgOverlay *o, int units) {
    o->picture_units = units > ZR_GAME_WIDTH ? units : ZR_GAME_WIDTH;
}

bool zdbg_overlay_takes_input(const ZdbgOverlay *o) {
    if (!o)
        return false;
    if (o->page_open || o->single)
        return true;
    if (!o->visible)
        return false;
    if (o->nav_focus)
        return true;
    ImGui::SetCurrentContext(o->context);
    return ImGui::GetIO().WantTextInput;
}

bool zdbg_overlay_wants_text_input(const ZdbgOverlay *o) {
    if (!o || !o->visible)
        return false;
    ImGui::SetCurrentContext(o->context);
    return ImGui::GetIO().WantTextInput;
}

int zdbg_overlay_set_font(ZdbgOverlay *o, const char *path, float size) {
    std::string file = path ? path : "";
    if (!file.empty()) {
        std::FILE *f = std::fopen(file.c_str(), "rb");
        if (!f)
            return Z_ERROR_NOT_FOUND;
        std::fclose(f);
    }
    o->font_path = file;
    o->font_size = size;
    o->font_pending = true;
    o->passive_cached = false;
    return Z_OK;
}

namespace {

/* The pixel of the game picture under the mouse (the overlay's context current), false when the
 * mouse is off the picture. */
bool mouse_on_picture(const ZdbgOverlay *o, float *x, float *y) {
    const ImGuiIO &io = ImGui::GetIO();
    const float sx = io.DisplayFramebufferScale.x > 0 ? io.DisplayFramebufferScale.x : 1.0f;
    const float sy = io.DisplayFramebufferScale.y > 0 ? io.DisplayFramebufferScale.y : 1.0f;
    const float mx = io.MousePos.x * sx, my = io.MousePos.y * sy;
    float px = static_cast<float>(o->picture[0]), py = static_cast<float>(o->picture[1]);
    float pw = static_cast<float>(o->picture[2]), ph = static_cast<float>(o->picture[3]);
    if (pw <= 0 || ph <= 0) {
        px = py = 0;
        pw = io.DisplaySize.x * sx;
        ph = io.DisplaySize.y * sy;
    }
    if (!(pw > 0 && ph > 0) || mx < px || my < py || mx >= px + pw || my >= py + ph)
        return false;
    *x = (mx - px) * static_cast<float>(o->picture_units) / pw;
    *y = (my - py) * ZR_GAME_HEIGHT / ph;
    return true;
}

/* The pick tool's share of the mouse (zdbg_pick.h): with the panels shown, a click on the picture
 * where no panel is picks when Ctrl is held or the tool is armed, and the overlay takes it (with
 * its release) so that the game does not see it. Pointer moves feed the preview and are not taken. */
bool pick_event(ZdbgOverlay *o, const ZpEvent *event) {
    if (o->single || o->page_open || !o->visible)
        return false;
    if (event->type == ZP_EVENT_FOCUS_LOST) {
        o->pick_press = false;
        return false;
    }
    const ImGuiIO &io = ImGui::GetIO();
    float x = 0, y = 0;
    if (event->type == ZP_EVENT_MOUSE_BUTTON && event->a == 1) {
        if (!event->b) {
            const bool taken = o->pick_press;
            o->pick_press = false;
            return taken;
        }
        if (io.WantCaptureMouse || !(io.KeyCtrl || zdbg_pick_armed()) || !mouse_on_picture(o, &x, &y))
            return false;
        o->pick_press = true;
        zdbg_pick_request(x, y);
        o->states["base.pick"].open = true;
        return true;
    }
    if (event->type == ZP_EVENT_MOUSE_MOVE && zdbg_pick_hover_wanted()) {
        if (!io.WantCaptureMouse && mouse_on_picture(o, &x, &y))
            zdbg_pick_hover(x, y);
        else
            zdbg_pick_hover(-1, -1);
    }
    return false;
}

} // namespace

bool zdbg_overlay_event(ZdbgOverlay *o, const ZpEvent *event) {
    /* The status line alone takes no input. */
    if (!event->native)
        return false;
    if (!(o->visible || o->page_open || o->single)) {
        /* Keep SDL backend state (MouseButtonsDown, gamepad list) and releases/focus in sync while
         * hidden. When nothing of the overlay is drawn, NewFrame() does not drain ImGui's input
         * event queue, so clear the queue afterwards to avoid a multi-frame trickle backlog on
         * reopen (held state was already cleared on hide). */
        if (event->type == ZP_EVENT_KEY_UP || (event->type == ZP_EVENT_MOUSE_BUTTON && !event->b) ||
            event->type == ZP_EVENT_FOCUS_LOST || event->type == ZP_EVENT_FOCUS_GAINED ||
            event->type == ZP_EVENT_GAMEPAD_ADDED || event->type == ZP_EVENT_GAMEPAD_REMOVED) {
            ImGui::SetCurrentContext(o->context);
            ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event *>(event->native));
            ImGui::GetIO().ClearEventsQueue();
        }
        if (event->type == ZP_EVENT_FOCUS_LOST || (event->type == ZP_EVENT_MOUSE_BUTTON && event->a == 1 && !event->b))
            o->pick_press = false;
        return false;
    }
    ImGui::SetCurrentContext(o->context);
    ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event *>(event->native));
    const ImGuiIO &io = ImGui::GetIO();
    if (pick_event(o, event))
        return true;
    /* Clicking outside any overlay window returns keyboard/gamepad navigation to the game while
     * leaving the F1 panels visible on screen. */
    if (o->visible && o->nav_focus && !o->page_open && !o->single && event->type == ZP_EVENT_MOUSE_BUTTON &&
        event->b && !io.WantCaptureMouse) {
        o->nav_focus = false;
    }
    const bool take_nav = o->page_open || o->single || (o->visible && o->nav_focus);
    switch (event->type) {
    case ZP_EVENT_KEY_DOWN:
    case ZP_EVENT_KEY_UP:
    case ZP_EVENT_TEXT: return take_nav ? io.WantCaptureKeyboard : io.WantTextInput;
    case ZP_EVENT_MOUSE_MOVE:
    case ZP_EVENT_MOUSE_BUTTON:
    case ZP_EVENT_MOUSE_WHEEL: return io.WantCaptureMouse;
    case ZP_EVENT_GAMEPAD_BUTTON:
    case ZP_EVENT_GAMEPAD_AXIS: return take_nav;
    default: return false;
    }
}

namespace {

/* Automatic UI scale for F1 panels: respects OS DPI scale not already applied via FramebufferScale,
 * plus gentle window-height scaling (720p -> 1.0x, 1080p -> ~1.38x, 1440p -> ~1.85x, 4K -> 2.0x)
 * so handheld 1080p screens and high-res displays stay legible out of the box. */
float overlay_auto_scale(const ZdbgOverlay *o) {
    if (!o->window)
        return 1.0f;
    SDL_Window *sdl_win = static_cast<SDL_Window *>(zp_window_library_handle(o->window));
    if (!sdl_win)
        return 1.0f;
    int win_w = 0, win_h = 0, px_w = 0, px_h = 0;
    SDL_GetWindowSize(sdl_win, &win_w, &win_h);
    SDL_GetWindowSizeInPixels(sdl_win, &px_w, &px_h);
    const float fb_scale = (win_h > 0 && px_h > 0) ? static_cast<float>(px_h) / static_cast<float>(win_h) : 1.0f;
    const float disp_scale = SDL_GetWindowDisplayScale(sdl_win);
    const float dpi_extra = (disp_scale > 0.0f && fb_scale > 0.0f) ? (disp_scale / fb_scale) : 1.0f;
    const float height_scale = win_h > 0 ? static_cast<float>(win_h) / 780.0f : 1.0f;
    return std::clamp(std::max(dpi_extra, height_scale), 1.0f, 2.0f);
}

void apply_style_scale(ZdbgOverlay *o, float total_scale) {
    if (std::fabs(total_scale - o->applied_scale) < 0.01f && !o->style_dirty)
        return;
    o->applied_scale = total_scale;
    o->style_dirty = false;
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    style.FontSizeBase = o->font_size > 0 ? o->font_size : kBuiltInFontSize;
    style.FontScaleMain = total_scale;
    style.ScaleAllSizes(total_scale);
    ImGui::GetStyle() = style;
}

void focus_main_menu_bar() {
    ImGuiWindow *bar = ImGui::FindWindowByName("##MainMenuBar");
    if (!bar)
        return;
    ImGui::ClosePopupsOverWindow(nullptr, false);
    ImGui::ClearActiveID();
    ImGui::FocusWindow(bar);
    ImGuiContext &g = *GImGui;
    g.NavLayer = ImGuiNavLayer_Menu;
    bar->NavLastIds[ImGuiNavLayer_Menu] = 0;
    ImGui::NavInitWindow(bar, true);
    ImGui::SetNavCursorVisibleAfterMove();
}

/* A font asked for by zdbg_overlay_set_font, loaded between frames. */
void apply_font(ZdbgOverlay *o) {
    o->font_pending = false;
    o->style_dirty = true;
    ImGuiIO &io = ImGui::GetIO();
    float size = o->font_size > 0 ? o->font_size : kBuiltInFontSize;
    /* The size of the text of either font. */
    ImGui::GetStyle().FontSizeBase = size;
    if (o->font_path.empty()) {
        io.FontDefault = nullptr; /* the first font of the atlas, the built-in vector one */
        return;
    }
    if (io.Fonts->Fonts.empty())
        io.Fonts->AddFontDefaultVector(); /* first, so that going back to it finds it */
    ImFont *font = io.Fonts->AddFontFromFileTTF(o->font_path.c_str(), size);
    if (font)
        io.FontDefault = font;
    else
        zlog_write(zlog_channel("dbg"), ZLOG_WARN, "the font file '%s' cannot be read", o->font_path.c_str());
}

/* A popup font, null when the file cannot be read. Added between frames. */
ImFont *load_popup_font(const std::string &path) {
    std::FILE *f = path.empty() ? nullptr : std::fopen(path.c_str(), "rb");
    if (!f)
        return nullptr;
    std::fclose(f);
    ImGuiIO &io = ImGui::GetIO();
    if (io.Fonts->Fonts.empty())
        io.Fonts->AddFontDefault(); /* first: it stays the overlay's own */
    ImFont *font = io.Fonts->AddFontFromFileTTF(path.c_str(), 20.0f);
    if (font) {
        char fallback[1024];
        if (zp_system_fallback_font(fallback, sizeof(fallback)) == Z_OK) {
            ImFontConfig cfg;
            cfg.MergeMode = true;
            io.Fonts->AddFontFromFileTTF(fallback, 20.0f, &cfg);
        }
    }
    return font;
}

void apply_popup_fonts(ZdbgOverlay *o) {
    o->popup_fonts_pending = false;
    o->popup_title_font = load_popup_font(o->popup_title_path);
    o->popup_text_font = load_popup_font(o->popup_text_path);
}
/* The page: a window at the centre that takes most of the picture. */
void draw_page(ZdbgOverlay *o) {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImVec2 size(std::min(viewport->WorkSize.x, std::max(640.0f, viewport->WorkSize.x * 0.8f)),
                std::min(viewport->WorkSize.y, std::max(480.0f, viewport->WorkSize.y * 0.85f)));
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
        ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size, ImGuiCond_Appearing);
    if (o->page_focus)
        ImGui::SetNextWindowFocus();
    o->page_focus = false;
    std::string title = std::string(zstr_get(o->page.name.c_str())) + "###zdbg_page";
    bool open = true;
    if (ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
        o->page.draw(o->page.user);
    ImGui::End();
    if (!open)
        o->page_open = false;
}

} // namespace

namespace {

/* The menu bar of the debug panels: one menu per group in the order of the groups, the layouts,
 * and the settings page. A developer panel carries a "dev" tag. */
void draw_menu_bar(ZdbgOverlay *o) {
    const std::vector<zdbg_registry::Panel> &panels = zdbg_registry::panels();
    std::vector<std::string> groups;
    for (const zdbg_registry::Panel &p : panels) {
        if (panel_allowed(p) && std::find(groups.begin(), groups.end(), p.group) == groups.end())
            groups.push_back(p.group);
    }
    std::stable_sort(groups.begin(), groups.end(), [](const std::string &a, const std::string &b) {
        return zdbg_registry::group_rank(a) < zdbg_registry::group_rank(b);
    });
    for (const std::string &group : groups) {
        std::string key = "overlay.group." + group;
        const char *title = zstr_known(key.c_str()) ? zstr_get(key.c_str()) : group.c_str();
        if (!ImGui::BeginMenu((std::string(title) + "###group." + group).c_str()))
            continue;
        for (const zdbg_registry::Panel &p : panels) {
            if (p.group != group || !panel_allowed(p))
                continue;
            PanelState &state = o->states[p.id];
            const bool was_open = state.open;
            std::string label = std::string(zdbg_registry::text_of(p.title_key.c_str())) + "##" + p.id;
            if (ImGui::MenuItem(label.c_str(), p.audience == ZDBG_FOR_DEVELOPER ? zstr_get("overlay.menu.dev") : nullptr,
                                &state.open) &&
                state.open && !was_open) {
                o->focus_panel_id = p.id;
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu((std::string(zstr_get("overlay.menu.layout")) + "###layout").c_str())) {
        for (const zdbg_registry::Layout &layout : zdbg_registry::layouts()) {
            bool any = false;
            for (const zdbg_registry::Panel &p : panels)
                any = any || std::find(layout.panels.begin(), layout.panels.end(), p.id) != layout.panels.end();
            if (any && ImGui::MenuItem(
                           (std::string(zdbg_registry::text_of(layout.title_key.c_str())) + "##" + layout.id).c_str()))
                open_layout(o, layout.id);
        }
        ImGui::Separator();
        char scale_label[64];
        std::snprintf(scale_label, sizeof(scale_label), "%s: %d%%", zstr_get("overlay.menu.scale"),
                      static_cast<int>(std::lround(o->user_scale * 100.0f)));
        ImGui::TextDisabled("%s", scale_label);
        if (ImGui::Button(" - ##overlay_scale_down")) {
            o->user_scale = std::clamp(std::round((o->user_scale - 0.15f) * 20.0f) / 20.0f, 0.75f, 2.0f);
            o->style_dirty = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("100%##overlay_scale_reset")) {
            o->user_scale = 1.0f;
            o->style_dirty = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(" + ##overlay_scale_up")) {
            o->user_scale = std::clamp(std::round((o->user_scale + 0.15f) * 20.0f) / 20.0f, 0.75f, 2.0f);
            o->style_dirty = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem(zstr_get("overlay.menu.close_all"))) {
            for (auto &entry : o->states)
                entry.second.open = false;
        }
        if (ImGui::MenuItem(zstr_get("overlay.menu.forget_places")))
            o->reset_places = true;
        ImGui::EndMenu();
    }
    if (o->open_settings && ImGui::BeginMenu((std::string(zstr_get("overlay.menu.settings")) + "###settings").c_str())) {
        if (ImGui::MenuItem(zstr_get("overlay.menu.settings_open")))
            o->open_settings(o->open_settings_user);
        ImGui::EndMenu();
    }
    /* Gamepad/keyboard focus toggle + compact controller hint on the right side of the bar. */
    ImGui::Separator();
    const char *nav_label = o->nav_focus ? zstr_get("overlay.nav.menu") : zstr_get("overlay.nav.game");
    if (ImGui::MenuItem((std::string(nav_label) + "###overlay.nav_toggle").c_str()))
        o->nav_focus = !o->nav_focus;
    zdbg_tooltip(zstr_get(o->nav_focus ? "overlay.nav.menu.tip" : "overlay.nav.game.tip"));
    if (o->nav_focus && (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad)) {
        const char *hint = zstr_get("overlay.nav.hint");
        const float hint_w = ImGui::CalcTextSize(hint).x;
        const float avail = ImGui::GetContentRegionAvail().x;
        if (avail > hint_w + ImGui::GetStyle().ItemSpacing.x * 2.0f) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - hint_w);
            ImGui::TextDisabled("%s", hint);
        }
    }
}

/* The status line at the top right, below the menu bar when it is shown, over every panel: a
 * dark box with a border and the text in the colour of its state. Returns the y of its lower edge. */
float draw_status(ZdbgOverlay *o) {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImU32 colour;
    switch (o->status_state) {
    case ZDBG_STATE_GOOD: colour = IM_COL32(107, 204, 107, 255); break;
    case ZDBG_STATE_WARNING: colour = IM_COL32(235, 199, 77, 255); break;
    case ZDBG_STATE_ERROR: colour = IM_COL32(235, 97, 92, 255); break;
    default: colour = ImGui::GetColorU32(ImGuiCol_Text); break;
    }
    const ImVec2 padding(8.0f, 4.0f);
    const ImVec2 size = ImGui::CalcTextSize(o->status.c_str());
    const ImVec2 high(viewport->WorkPos.x + viewport->WorkSize.x - 8.0f,
                      viewport->WorkPos.y + 8.0f + size.y + 2 * padding.y);
    const ImVec2 low(high.x - size.x - 2 * padding.x, viewport->WorkPos.y + 8.0f);
    ImDrawList *draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(low, high, IM_COL32(20, 20, 24, 210), 4.0f);
    draw->AddRect(low, high, colour, 4.0f);
    draw->AddText(ImVec2(low.x + padding.x, low.y + padding.y), colour, o->status.c_str());
    return high.y;
}

/* The notices: boxes like the status line's, at the top right from top down, one under the other,
 * each wrapped to two fifths of the window's width. */
float draw_notices(ZdbgOverlay *o, float top) {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const ImVec2 padding(8.0f, 4.0f);
    const float gap = 6.0f;
    const float wrap = viewport->WorkSize.x * 0.4f;
    const float right = viewport->WorkPos.x + viewport->WorkSize.x - 8.0f;
    const ImU32 colour = ImGui::GetColorU32(ImGuiCol_Text);
    ImDrawList *draw = ImGui::GetForegroundDrawList();
    for (const std::string &text : o->notices) {
        const ImVec2 size = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap);
        const ImVec2 low(right - size.x - 2 * padding.x, top);
        const ImVec2 high(right, top + size.y + 2 * padding.y);
        draw->AddRectFilled(low, high, IM_COL32(20, 20, 24, 210), 4.0f);
        draw->AddRect(low, high, colour, 4.0f);
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(low.x + padding.x, low.y + padding.y), colour,
                      text.c_str(), nullptr, wrap);
        top = high.y + gap;
    }
    return top;
}

/* The box of a popup or an indicator, in the look of the launcher (ui/launcher.rcss): the navy panel
 * with the bright violet frame and its glow. */
void draw_box(ImDrawList *draw, ImVec2 low, ImVec2 high, float scale, float alpha, bool glow = true) {
    const float round = 10.0f * scale, line = std::max(1.0f, 2.0f * scale);
    const auto colour = [alpha](int r, int g, int b, int a) {
        return IM_COL32(r, g, b, static_cast<int>(a * alpha));
    };
    /* The glow around the frame, fading outwards. */
    for (int ring = glow ? 6 : 0; ring >= 1; ring--) {
        const float d = ring * 1.6f * scale;
        draw->AddRect(ImVec2(low.x - d, low.y - d), ImVec2(high.x + d, high.y + d), colour(80, 95, 255, 70 - ring * 10),
                      round + d, 0, 2.0f * scale);
    }
    const int first = draw->VtxBuffer.Size;
    draw->AddRectFilled(low, high, colour(42, 49, 104, 244), round);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(draw, first, draw->VtxBuffer.Size, low, ImVec2(low.x, high.y),
                                                  IM_COL32(42, 49, 104, 255), IM_COL32(14, 20, 50, 255));
    draw->AddRect(low, high, colour(82, 87, 255, 255), round, 0, line);
    draw->AddRect(ImVec2(low.x + line, low.y + line), ImVec2(high.x - line, high.y - line), colour(5, 8, 26, 255),
                  round - line, 0, line);
}

/* The texture of an icon's file, null while the file cannot be read. */
ZrGpuTexture *icon_texture(ZdbgOverlay *o, const std::string &path) {
    if (path.empty())
        return nullptr;
    const auto found = o->icons.find(path);
    if (found != o->icons.end())
        return found->second;
    const Uint64 now = SDL_GetTicks();
    const auto retry = o->icon_retry.find(path);
    if (retry != o->icon_retry.end() && now < retry->second)
        return nullptr;
    size_t size = 0;
    void *file = SDL_LoadFile(path.c_str(), &size);
    if (!file) {
        o->icon_retry[path] = now + 2000;
        return nullptr;
    }
    int width = 0, height = 0, channels = 0;
    stbi_uc *pixels = stbi_load_from_memory(static_cast<const stbi_uc *>(file), static_cast<int>(size), &width,
                                            &height, &channels, 4);
    SDL_free(file);
    if (!pixels) {
        o->icon_retry[path] = now + 2000;
        return nullptr;
    }
    ZrGpuTexture *t = zr_gpu_texture_create(o->gpu, width, height, ZR_GPU_FORMAT_RGBA8,
                                            ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
    if (!t) {
        stbi_image_free(pixels);
        o->icon_retry[path] = now + 2000;
        return nullptr;
    }
    zr_gpu_texture_write(o->gpu, t, 0, 0, width, height, pixels);
    stbi_image_free(pixels);
    o->icon_retry.erase(path);
    o->icons[path] = t;
    return t;
}

void draw_icon(ImDrawList *draw, ZrGpuTexture *t, ImVec2 at, float side, float alpha) {
    if (t)
        draw->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(t)), at, ImVec2(at.x + side, at.y + side),
                       ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, static_cast<int>(255 * alpha)));
}

/* The places of the popups, the challenge icons and the progress card: where the free edge of a place
 * starts, and the left edge of a block of the given width in its column. */
float place_edge(const ImGuiViewport *v, const float *edges, int place, float margin) {
    if (!std::isnan(edges[place]))
        return edges[place];
    return place >= 3 ? v->WorkPos.y + v->WorkSize.y - margin : v->WorkPos.y + margin;
}

float column_left(const ImGuiViewport *v, int place, float width, float margin) {
    const int column = place % 3;
    return v->WorkPos.x + (column == 0   ? margin
                           : column == 1 ? (v->WorkSize.x - width) / 2
                                         : v->WorkSize.x - width - margin);
}

/* The progress card, then the challenge icons in a row, each at its place of the settings. They
 * stack after what is already at that place. */
void draw_indicators(ZdbgOverlay *o, float *edges) {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const float scale = viewport->WorkSize.y / 720.0f;
    if (scale <= 0.0f)
        return; /* minimized */
    /* Close to the corner, but clear of the border. */
    const float margin = 12.0f * scale, gap = 8.0f * scale, pad = 5.0f * scale;
    const float side = 40.0f * scale;
    const float small = 24.0f * scale, small_box = small + 2 * pad;
    ImDrawList *draw = ImGui::GetForegroundDrawList();
    if (o->progress_shown) {
        const ZdbgOverlay::Popup &p = o->progress;
        const int place = o->progress_place;
        const bool bottom = place >= 3;
        const float title_size = 16.0f * scale, text_size = 16.0f * scale, between = 2.0f * scale;
        const float wrap = 320.0f * scale;
        ImFont *title_font = o->popup_title_font ? o->popup_title_font : ImGui::GetFont();
        ImFont *text_font = o->popup_text_font ? o->popup_text_font : ImGui::GetFont();
        const ImVec2 title = title_font->CalcTextSizeA(title_size, FLT_MAX, wrap, p.title.c_str());
        const ImVec2 text = text_font->CalcTextSizeA(text_size, FLT_MAX, wrap, p.text.c_str());
        const float words = title.y + between + text.y;
        const float height = std::max(side, words) + 2 * pad;
        const float width = 3 * pad + side + std::ceil(std::max(title.x, text.x)) + 2 * pad;
        const float edge = place_edge(viewport, edges, place, margin);
        const float left = column_left(viewport, place, width, margin);
        const float top = bottom ? edge - height : edge;
        const ImVec2 low(left, top), high(left + width, top + height);
        draw_box(draw, low, high, scale, p.alpha);
        draw_icon(draw, icon_texture(o, o->progress_icon), ImVec2(low.x + pad, low.y + (height - side) / 2), side,
                  p.alpha);
        const ImVec2 at(low.x + 3 * pad + side, low.y + (height - words) / 2);
        const auto colour = [&p](int r, int g, int b) { return IM_COL32(r, g, b, static_cast<int>(255 * p.alpha)); };
        draw->AddText(title_font, title_size, at, colour(255, 255, 255), p.title.c_str(), nullptr, wrap);
        draw->AddText(text_font, text_size, ImVec2(at.x, at.y + title.y + between), colour(150, 166, 236),
                      p.text.c_str(), nullptr, wrap);
        edges[place] = bottom ? top - gap : top + height + gap;
    }
    if (!o->challenge_icons.empty()) {
        const int place = o->indicator_place;
        const bool bottom = place >= 3;
        const float count = static_cast<float>(o->challenge_icons.size());
        const float width = count * small_box + (count - 1) * gap;
        const float edge = place_edge(viewport, edges, place, margin);
        const float left = column_left(viewport, place, width, margin);
        const float top = bottom ? edge - small_box : edge;
        float x = left;
        for (const std::string &path : o->challenge_icons) {
            const ImVec2 low(x, top), high(x + small_box, top + small_box);
            draw_box(draw, low, high, scale, 1.0f, false);
            draw_icon(draw, icon_texture(o, path), ImVec2(low.x + pad, low.y + pad), small, 1.0f);
            x += small_box + gap;
        }
        edges[place] = bottom ? top - gap : top + small_box + gap;
    }
}

/* The popups, stacked from their place's edge, Orbitron over Saira. Sizes follow the picture's
 * height. */
void draw_popups(ZdbgOverlay *o, float *edges) {
    if (o->popups.empty())
        return;
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const float scale = viewport->WorkSize.y / 720.0f;
    if (scale <= 0.0f)
        return; /* minimized */
    const float margin = 24.0f * scale, pad_x = 18.0f * scale, pad_y = 13.0f * scale, gap = 14.0f * scale;
    const float widest = 420.0f * scale;
    const float title_size = 18.0f * scale, text_size = 18.0f * scale, between = 6.0f * scale;
    const float wrap = widest - 2 * pad_x;
    const int place = o->popup_place;
    const bool bottom = place >= 3;
    float edge = place_edge(viewport, edges, place, margin);
    ImDrawList *draw = ImGui::GetForegroundDrawList();
    ImFont *title_font = o->popup_title_font ? o->popup_title_font : ImGui::GetFont();
    ImFont *text_font = o->popup_text_font ? o->popup_text_font : ImGui::GetFont();
    for (const ZdbgOverlay::Popup &p : o->popups) {
        const ImVec2 title = title_font->CalcTextSizeA(title_size, FLT_MAX, wrap, p.title.c_str());
        const ImVec2 text = text_font->CalcTextSizeA(text_size, FLT_MAX, wrap, p.text.c_str());
        const float height = 2 * pad_y + title.y + (p.text.empty() ? 0.0f : between + text.y);
        /* The icon, when there is one, is as tall as the card inside its padding, with a gap beside it. */
        const float side = p.icon.empty() ? 0.0f : height - 2 * pad_y;
        const float beside = p.icon.empty() ? 0.0f : side + pad_x * 0.6f;
        /* As wide as what it says, up to the widest a line wraps at. */
        const float width = std::ceil(std::max(title.x, p.text.empty() ? 0.0f : text.x)) + 2 * pad_x + beside;
        const float x = column_left(viewport, place, width, margin);
        const float top = bottom ? edge - height : edge;
        const auto colour = [&p](int r, int g, int b, int a) {
            return IM_COL32(r, g, b, static_cast<int>(a * p.alpha));
        };
        const ImVec2 low(x, top), high(x + width, top + height);
        draw_box(draw, low, high, scale, p.alpha);
        if (!p.icon.empty())
            draw_icon(draw, icon_texture(o, p.icon), ImVec2(low.x + pad_x, low.y + pad_y), side, p.alpha);
        const ImVec2 at(low.x + pad_x + beside, low.y + pad_y);
        draw->AddText(title_font, title_size, ImVec2(at.x, at.y + 2.0f * scale), colour(5, 8, 20, 255),
                      p.title.c_str(), nullptr, wrap);
        draw->AddText(title_font, title_size, at, colour(255, 255, 255, 255), p.title.c_str(), nullptr, wrap);
        if (!p.text.empty())
            draw->AddText(text_font, text_size, ImVec2(at.x, at.y + title.y + between), colour(150, 166, 236, 255),
                          p.text.c_str(), nullptr, wrap);
        edge = bottom ? top - gap : top + height + gap;
    }
    edges[place] = edge;
}

/* Centered shader/startup loading card with a glowing violet-to-cyan progress bar matching the
 * launcher's conversion bar (ui/launcher.rcss). */
void draw_loading(ZdbgOverlay *o) {
    if (!o->loading_shown)
        return;
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const float scale = viewport->WorkSize.y / 720.0f;
    if (scale <= 0.0f)
        return; /* minimized */
    ImDrawList *draw = ImGui::GetForegroundDrawList();
    /* Subtle dark navy backdrop over the window. */
    const ImVec2 v0 = viewport->WorkPos;
    const ImVec2 v1(v0.x + viewport->WorkSize.x, v0.y + viewport->WorkSize.y);
    draw->AddRectFilledMultiColor(v0, v1, IM_COL32(6, 9, 24, 255), IM_COL32(6, 9, 24, 255),
                                  IM_COL32(2, 4, 12, 255), IM_COL32(2, 4, 12, 255));

    ImFont *title_font = o->popup_title_font ? o->popup_title_font : ImGui::GetFont();
    ImFont *text_font = o->popup_text_font ? o->popup_text_font : ImGui::GetFont();
    const float title_size = 20.0f * scale;
    const float text_size = 15.0f * scale;
    const float pad_x = 28.0f * scale, pad_y = 22.0f * scale;
    const float bar_h = std::max(4.0f, 10.0f * scale);
    const float gap_bar = 16.0f * scale, gap_footer = 10.0f * scale;
    const float card_w = std::min(460.0f * scale, viewport->WorkSize.x - 48.0f * scale);
    if (card_w <= 2 * pad_x + 40.0f * scale)
        return;
    const float inner_w = card_w - 2 * pad_x;
    const ImVec2 title_sz = title_font->CalcTextSizeA(title_size, FLT_MAX, inner_w, o->loading_title.c_str());
    char pct_text[16];
    const int pct = static_cast<int>(std::lround(o->loading_progress * 100.0f));
    std::snprintf(pct_text, sizeof(pct_text), "%d%%", pct);
    const ImVec2 pct_sz = text_font->CalcTextSizeA(text_size, FLT_MAX, inner_w, pct_text);
    const float footer_h = pct_sz.y;
    const float card_h = 2 * pad_y + title_sz.y + gap_bar + bar_h + gap_footer + footer_h;

    const float left = v0.x + (viewport->WorkSize.x - card_w) * 0.5f;
    const float top = v0.y + (viewport->WorkSize.y - card_h) * 0.5f;
    const ImVec2 low(left, top), high(left + card_w, top + card_h);
    draw_box(draw, low, high, scale, 1.0f, true);

    /* Title (Orbitron white with crisp dark shadow). */
    const ImVec2 title_at(left + pad_x, top + pad_y);
    draw->AddText(title_font, title_size, ImVec2(title_at.x, title_at.y + 2.0f * scale), IM_COL32(5, 8, 20, 255),
                  o->loading_title.c_str(), nullptr, inner_w);
    draw->AddText(title_font, title_size, title_at, IM_COL32(255, 255, 255, 255), o->loading_title.c_str(), nullptr,
                  inner_w);

    /* Progress bar track and glowing gradient fill. */
    const float bar_top = title_at.y + title_sz.y + gap_bar;
    const float bar_round = bar_h * 0.5f;
    const ImVec2 t0(left + pad_x, bar_top), t1(left + pad_x + inner_w, bar_top + bar_h);
    draw->AddRectFilled(t0, t1, IM_COL32(23, 32, 132, 165), bar_round);
    draw->AddRect(t0, t1, IM_COL32(82, 87, 255, 115), bar_round, 0, std::max(1.0f, 1.0f * scale));
    const float fill_w = inner_w * o->loading_progress;
    if (fill_w > 0.5f) {
        const ImVec2 f1(t0.x + std::max(fill_w, bar_h * 0.6f), t1.y);
        const ImVec2 f1_clamped(std::min(f1.x, t1.x), f1.y);
        for (int ring = 2; ring >= 1; ring--) {
            const float d = ring * 1.5f * scale;
            draw->AddRectFilled(ImVec2(t0.x - d * 0.5f, t0.y - d), ImVec2(f1_clamped.x + d * 0.5f, f1_clamped.y + d),
                                IM_COL32(82, 110, 255, 65 - ring * 20), bar_round + d);
        }
        const int first_vtx = draw->VtxBuffer.Size;
        draw->AddRectFilled(t0, f1_clamped, IM_COL32(111, 230, 240, 255), bar_round);
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(draw, first_vtx, draw->VtxBuffer.Size, t0,
                                                      ImVec2(t1.x, t0.y), IM_COL32(82, 87, 255, 255),
                                                      IM_COL32(111, 230, 240, 255));
    }

    /* Footer row: counter on left, cyan percentage on right. */
    const float footer_y = bar_top + bar_h + gap_footer;
    if (!o->loading_detail.empty())
        draw->AddText(text_font, text_size, ImVec2(left + pad_x, footer_y), IM_COL32(150, 166, 236, 255),
                      o->loading_detail.c_str(), nullptr, inner_w - pct_sz.x - 12.0f * scale);
    draw->AddText(text_font, text_size, ImVec2(left + pad_x + inner_w - pct_sz.x, footer_y),
                  IM_COL32(111, 230, 240, 255), pct_text);
}

/* The open panels, each in its window. A panel that cannot be used now says why instead. */
void draw_panels(ZdbgOverlay *o) {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const float s = o->applied_scale > 0.0f ? o->applied_scale : 1.0f;
    const ImVec2 default_size(std::min(560.0f * s, viewport->WorkSize.x * 0.90f),
                              std::min(420.0f * s, viewport->WorkSize.y * 0.85f));
    int placed = 0, index = -1;
    for (const zdbg_registry::Panel &panel : zdbg_registry::panels()) {
        index++;
        PanelState &state = o->states[panel.id];
        if (!state.open || !panel_allowed(panel))
            continue;
        if (o->reset_places) {
            float step = 24.0f * s * static_cast<float>(placed++);
            ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + 24.0f * s + step,
                                           viewport->WorkPos.y + 24.0f * s + step));
            ImGui::SetNextWindowSize(default_size);
        } else if (state.tile >= 0) {
            int columns = state.tile_count <= 1 ? 1 : state.tile_count <= 4 ? 2 : 3;
            int rows = (state.tile_count + columns - 1) / columns;
            float width = viewport->WorkSize.x / static_cast<float>(columns);
            float height = viewport->WorkSize.y / static_cast<float>(rows);
            ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + width * static_cast<float>(state.tile % columns),
                                           viewport->WorkPos.y + height * static_cast<float>(state.tile / columns)),
                                    ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
        } else {
            /* A panel's first place, a step down and right of the one before it in the list, so
             * that panels opened together do not hide each other. */
            float step = 24.0f * s * static_cast<float>(index % 12);
            const float x = std::min(viewport->WorkPos.x + 24.0f * s + step,
                                     std::max(viewport->WorkPos.x, viewport->WorkPos.x + viewport->WorkSize.x - default_size.x));
            const float y = std::min(viewport->WorkPos.y + 24.0f * s + step,
                                     std::max(viewport->WorkPos.y, viewport->WorkPos.y + viewport->WorkSize.y - default_size.y));
            ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(default_size, ImGuiCond_FirstUseEver);
        }
        if (!o->focus_panel_id.empty() && o->focus_panel_id == panel.id) {
            ImGui::SetNextWindowFocus();
            ImGui::SetNavCursorVisibleAfterMove();
            o->focus_panel_id.clear();
        }
        /* The window is known by the panel's id, so that its place stays when the title is
         * translated. */
        std::string title = std::string(zdbg_registry::text_of(panel.title_key.c_str())) + "###" + panel.id;
        if (ImGui::Begin(title.c_str(), &state.open)) {
            if (!panel.help_key.empty()) {
                zdbg_help_mark(zdbg_registry::text_of(panel.help_key.c_str()));
                ImGui::Separator();
            }
            const char *why = panel.unavailable ? panel.unavailable(panel.user) : nullptr;
            if (why) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
                ImGui::TextWrapped("%s", zdbg_registry::text_of(why));
                ImGui::PopStyleColor();
            } else {
                panel.draw(panel.user);
            }
        }
        ImGui::End();
    }
    o->reset_places = false;
}

} // namespace

const ZrGpuUiList *zdbg_overlay_build(ZdbgOverlay *o) {
    if (!zdbg_overlay_drawn(o)) {
        o->passive_cached = false;
        return nullptr;
    }
    const bool passive = overlay_is_passive(o);
    int win_w = 0, win_h = 0, px_w = 0, px_h = 0;
    if (passive) {
        overlay_window_sizes(o, &win_w, &win_h, &px_w, &px_h);
        if (passive_cache_matches(o, win_w, win_h, px_w, px_h))
            return &o->list;
    } else {
        o->passive_cached = false;
    }
    ImGui::SetCurrentContext(o->context);
    if (o->font_pending)
        apply_font(o);
    if (o->popup_fonts_pending)
        apply_popup_fonts(o);
    apply_style_scale(o, std::clamp(overlay_auto_scale(o) * o->user_scale, 0.75f, 2.5f));
    /* Panels registered since zdbg_overlay_open_panels are matched against its words too. */
    if (!o->open_words.empty() && zdbg_registry::panels().size() != o->panels_matched)
        apply_open_words(o);
    /* Enable keyboard and gamepad navigation while the page, single panel, or F1 overlay with
     * navigation focus is open; when the user toggles F1 to "Gamepad: Game", input passes through
     * to the game while panels remain visible. */
    const ImGuiConfigFlags nav = ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    if (o->page_open || o->single || (o->visible && o->nav_focus))
        ImGui::GetIO().ConfigFlags |= nav;
    else
        ImGui::GetIO().ConfigFlags &= ~nav;
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    bool had_popup_or_active = false;
    if (o->visible && !o->single && !o->page_open) {
        if (o->wait_back_release && !ImGui::IsKeyDown(ImGuiKey_GamepadBack))
            o->wait_back_release = false;
        if (o->wait_cancel_release && !ImGui::IsKeyDown(ImGuiKey_GamepadFaceRight))
            o->wait_cancel_release = false;
        if (o->nav_focus && !o->wait_back_release && !ImGui::IsKeyDown(ImGuiKey_GamepadL1) &&
            ImGui::IsKeyPressed(ImGuiKey_GamepadBack, false)) {
            o->nav_focus = false;
        }
        ImGuiContext &g = *GImGui;
        const bool in_menu_bar = g.NavWindow && (g.NavWindow->Flags & ImGuiWindowFlags_MenuBar) != 0 &&
                                 g.NavLayer == ImGuiNavLayer_Menu;
        had_popup_or_active =
            ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) || ImGui::IsAnyItemActive() || in_menu_bar;
    }

    /* The world layers, under every panel and over the game picture. */
    if (!o->single && zdbg_world_any_on()) {
        const ImGuiIO &io = ImGui::GetIO();
        const ImVec2 scale = io.DisplayFramebufferScale;
        float sx = scale.x > 0 ? scale.x : 1.0f, sy = scale.y > 0 ? scale.y : 1.0f;
        if (o->picture[2] > 0 && o->picture[3] > 0)
            zdbg_world_draw_overlay(ImGui::GetBackgroundDrawList(), o->picture[0] / sx, o->picture[1] / sy,
                                    o->picture[2] / sx, o->picture[3] / sy);
        else
            zdbg_world_draw_overlay(ImGui::GetBackgroundDrawList(), 0, 0, io.DisplaySize.x, io.DisplaySize.y);
    }

    if (o->single) {
        const ImGuiViewport *viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        if (ImGui::Begin(o->single_panel.name.c_str(), nullptr,
                         ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings))
            o->single_panel.draw(o->single_panel.user);
        ImGui::End();
    } else if (o->visible && ImGui::BeginMainMenuBar()) {
        draw_menu_bar(o);
        ImGui::EndMainMenuBar();
    }
    float menu_height = o->visible && !o->single ? ImGui::GetFrameHeight() : 0.0f;
    if (!o->single && o->page_open)
        draw_page(o);
    if (!o->single && o->visible) {
        draw_panels(o);
        if (o->nav_focus && !o->page_open) {
            bool any_open = false;
            for (const zdbg_registry::Panel &panel : zdbg_registry::panels()) {
                if (panel_allowed(panel) && o->states[panel.id].open) {
                    any_open = true;
                    break;
                }
            }
            if (o->want_initial_focus) {
                o->want_initial_focus = false;
                if (!any_open)
                    focus_main_menu_bar();
                else if (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad)
                    ImGui::SetNavCursorVisibleAfterMove();
            }
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false) && !ImGui::IsAnyItemActive() &&
                !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
                focus_main_menu_bar();
            } else if (!had_popup_or_active && !o->wait_cancel_release && !ImGui::IsAnyItemActive() &&
                       !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
                       ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
                zdbg_overlay_set_visible(o, false);
            }
        }
    }
    /* The problems' notice and mark, over the panels and also while they are hidden. */
    if (o->marks && !o->single)
        zdbg_problems_draw_marks(zdbg_game_changes_allowed(), menu_height);
    /* The notices stand under the status line, or in its place when there is none. */
    const float corner_top = ImGui::GetMainViewport()->WorkPos.y + 8.0f;
    float notices_top = corner_top;
    if (!o->single && !o->status.empty())
        notices_top = draw_status(o) + 6.0f;
    if (notices_wanted(o))
        notices_top = draw_notices(o, notices_top);
    if (popups_wanted(o)) {
        float edges[ZDBG_PLACES];
        std::fill(edges, edges + ZDBG_PLACES, std::nanf(""));
        if (notices_top > corner_top) {
            const float scale = std::max(0.0f, ImGui::GetMainViewport()->WorkSize.y / 720.0f);
            /* The top right starts under the status line and the notices, clear of the box's glow. */
            edges[2] = notices_top + 12.0f * scale;
        }
        draw_popups(o, edges);
        draw_indicators(o, edges);
    }
    if (o->loading_shown)
        draw_loading(o);
    /* What the armed pick tool sees under the pointer, beside it. */
    if (!o->single && o->visible && zdbg_pick_hover_text()[0] && !ImGui::GetIO().WantCaptureMouse)
        ImGui::SetTooltip("%s", zdbg_pick_hover_text());
    /* A panel opened or closed changes the layout file as a moved window does: it is written a
     * few seconds later. */
    if (!o->layout_path.empty()) {
        std::string signature = open_signature(o);
        if (signature != o->open_signature) {
            o->open_signature = signature;
            ImGui::MarkIniSettingsDirty();
        }
        if (ImGui::GetIO().WantSaveIniSettings)
            zdbg_overlay_save_layout(o);
    }
    ImGui::Render();

    ImDrawData *data = ImGui::GetDrawData();
    if (data->Textures) {
        for (ImTextureData *tex : *data->Textures) {
            if (tex->Status != ImTextureStatus_OK)
                update_texture(o, tex);
        }
    }
    o->vertices.clear();
    o->indices.clear();
    o->commands.clear();
    const ImVec2 scale = data->FramebufferScale;
    const ImVec2 origin = data->DisplayPos;
    for (const ImDrawList *draw_list : data->CmdLists) {
        const uint32_t vertex_base = static_cast<uint32_t>(o->vertices.size());
        const uint32_t index_base = static_cast<uint32_t>(o->indices.size());
        for (const ImDrawVert &v : draw_list->VtxBuffer)
            o->vertices.push_back(
                {(v.pos.x - origin.x) * scale.x, (v.pos.y - origin.y) * scale.y, v.uv.x, v.uv.y, v.col});
        for (ImDrawIdx index : draw_list->IdxBuffer)
            o->indices.push_back(index);
        for (const ImDrawCmd &cmd : draw_list->CmdBuffer) {
            if (cmd.UserCallback)
                continue;
            ZrGpuUiCommand c = {};
            c.texture = reinterpret_cast<ZrGpuTexture *>(static_cast<uintptr_t>(cmd.GetTexID()));
            c.first_index = index_base + cmd.IdxOffset;
            c.index_count = cmd.ElemCount;
            c.base_vertex = static_cast<int32_t>(vertex_base + cmd.VtxOffset);
            c.clip_x = static_cast<int>((cmd.ClipRect.x - origin.x) * scale.x);
            c.clip_y = static_cast<int>((cmd.ClipRect.y - origin.y) * scale.y);
            c.clip_w = static_cast<int>((cmd.ClipRect.z - cmd.ClipRect.x) * scale.x);
            c.clip_h = static_cast<int>((cmd.ClipRect.w - cmd.ClipRect.y) * scale.y);
            o->commands.push_back(c);
        }
    }
    o->list.vertices = o->vertices.data();
    o->list.vertex_count = static_cast<uint32_t>(o->vertices.size());
    o->list.indices = o->indices.data();
    o->list.index_count = static_cast<uint32_t>(o->indices.size());
    o->list.commands = o->commands.data();
    o->list.command_count = static_cast<uint32_t>(o->commands.size());
    if (passive && !overlay_has_pending_textures(o)) {
        o->passive_cached = true;
        o->cached_status = o->status;
        o->cached_status_state = o->status_state;
        o->cached_notices = notices_wanted(o) ? o->notices : std::vector<std::string>{};
        o->cached_popups_wanted = popups_wanted(o);
        if (o->cached_popups_wanted) {
            o->cached_popups = o->popups;
            o->cached_popup_place = o->popup_place;
            o->cached_challenge_icons = o->challenge_icons;
            o->cached_indicator_place = o->indicator_place;
            o->cached_progress_place = o->progress_place;
            o->cached_progress_shown = o->progress_shown;
            if (o->progress_shown) {
                o->cached_progress = o->progress;
                o->cached_progress_icon = o->progress_icon;
            } else {
                o->cached_progress = {};
                o->cached_progress_icon.clear();
            }
        } else {
            o->cached_popups.clear();
            o->cached_challenge_icons.clear();
            o->cached_progress_shown = false;
            o->cached_progress = {};
            o->cached_progress_icon.clear();
        }
        o->cached_win_w = win_w;
        o->cached_win_h = win_h;
        o->cached_px_w = px_w;
        o->cached_px_h = px_h;
    } else {
        o->passive_cached = false;
    }
    return &o->list;
}
