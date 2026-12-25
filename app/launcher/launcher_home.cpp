#include "launcher_home.h"

#include "achievement_account.h"
#include "launcher_list.h"
#include "launcher_mods.h"
#include "launcher_settings.h"
#include "ui_glow.h"
#include "ui_art.h"
#include "ui_plate.h"
#include "ui_strings.h"
#include "zohar/zcfg.h"
#include "zohar/zi.h"
#include "zohar/zlog.h"
#include "zohar/zui.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <random>

namespace {

using Move = HomeMove;

/* RmlUi keeps the letters of every text size it has drawn, and each size of the window has its own. They
 * are freed when the window has kept its size for this long, not while its size is dragged, which freeing
 * them would hold up; only after this many sizes in one go, which no drag reaches, are they freed at once. */
const int kMostSizes = 2000;
const uint64_t kSizeKeptNs = 300000000ull;
/* A held direction repeats like a held key: first after 0.4 s, then every 0.12 s. Along a long scale of the
 * settings it goes on every 0.05 s, by 5 after a second and a half and by 10 after three. */
const uint64_t kRepeatFirstNs = 400000000ull, kRepeatNextNs = 120000000ull, kRepeatLongNs = 50000000ull;
const uint64_t kRepeatBy5Ns = 1500000000ull, kRepeatBy10Ns = 3000000000ull;
/* A chosen menu entry dips for a moment (.is-pressed). */
const uint64_t kPressNs = 120000000ull;
/* The left stick counts as a direction past half its travel. */
const int kStickPress = 16384;

int source_code(const char *text) {
    ZiBinding b = {};
    return zi_source_parse(text, &b) == Z_OK ? b.code : -1;
}

struct Codes {
    int up, down, left, right, enter, keypad_enter, space, escape, backspace, data, reset, prev, next;
    int page_up, page_down;
    int pad_up, pad_down, pad_left, pad_right, pad_south, pad_east, pad_west, pad_north, pad_prev, pad_next;
    int axis_x, axis_y, raxis_x, raxis_y;
    int remove, home, end, paste;
    int pad_start, pad_select;
};

Codes read_codes() {
    Codes c = {};
    c.up = source_code("key:Up");
    c.down = source_code("key:Down");
    c.remove = source_code("key:Delete");
    c.home = source_code("key:Home");
    c.end = source_code("key:End");
    c.paste = source_code("key:V");
    c.page_up = source_code("key:PageUp");
    c.page_down = source_code("key:PageDown");
    c.left = source_code("key:Left");
    c.right = source_code("key:Right");
    c.enter = source_code("key:Return");
    c.keypad_enter = source_code("key:KeypadEnter");
    c.space = source_code("key:Space");
    c.escape = source_code("key:Escape");
    c.backspace = source_code("key:Backspace");
    c.data = source_code("key:Tab");
    c.reset = source_code("key:X");
    c.prev = source_code("key:Q");
    c.next = source_code("key:E");
    c.pad_up = source_code("pad:dpup");
    c.pad_down = source_code("pad:dpdown");
    c.pad_left = source_code("pad:dpleft");
    c.pad_right = source_code("pad:dpright");
    c.pad_south = source_code("pad:south");
    c.pad_east = source_code("pad:east");
    c.pad_west = source_code("pad:west");
    c.pad_north = source_code("pad:north");
    c.pad_prev = source_code("pad:leftshoulder");
    c.pad_next = source_code("pad:rightshoulder");
    c.pad_start = source_code("pad:start");
    c.pad_select = source_code("pad:back");
    c.axis_x = source_code("axis:leftx+");
    c.axis_y = source_code("axis:lefty+");
    c.raxis_x = source_code("axis:rightx+");
    c.raxis_y = source_code("axis:righty+");
    return c;
}

/* The fonts of ui/launcher.rcss: file, family, weight. Questrial also gives the symbols. */
struct FontFile {
    const char *file, *family;
    int weight;
    bool fallback;
};
const FontFile kFonts[] = {
    {"Orbitron-Bold.ttf", "Orbitron", 700, false},
    {"Orbitron-Black.ttf", "Orbitron", 900, false},
    {"Questrial-Regular.ttf", "Questrial", 400, true},
    {"SairaSemiCondensed-Medium.ttf", "Saira", 500, false},
    {"SairaSemiCondensed-SemiBold.ttf", "Saira", 600, false},
    {"SairaSemiCondensed-Bold.ttf", "Saira", 700, false},
};

/* "report" shows on Android only: the screen that reports a problem (zp_report_problem). */
const char *const kMenuIds[] = {"play", "settings", "mods", "achievements", "report", "quit"};
#if defined(__ANDROID__)
const bool kReports = true;
const int kNoPad = HOME_FAMILY_TOUCH;
#else
const bool kReports = false;
const int kNoPad = HOME_FAMILY_KEYBOARD;
#endif
/* The buttons under the list of the window over a game, from the left. BAR_REPORT is the "report" of the menu. */
enum BarButton { BAR_ACHIEVEMENTS = 0, BAR_REPORT, BAR_QUIT };
const char *const kBarIds[] = {"achievements-row", "report-row", "quit-row"};

} // namespace

static void home_show_achievements(LauncherHome *h);

struct LauncherHome;

namespace {

enum Screen { SCREEN_MAIN = 0, SCREEN_SETTINGS, SCREEN_MODS };

/* The pointer: pointing at a menu entry focuses it, a click chooses it; pointing at an episode moves
 * the violet plate to it, a click selects it. */
class PointerListener : public Rml::EventListener {
  public:
    explicit PointerListener(LauncherHome *home) : home_(home) {}
    void ProcessEvent(Rml::Event &event) override;

  private:
    LauncherHome *home_;
};

} // namespace

struct LauncherHome {
    Zui *ui = nullptr;
    Rml::Context *context = nullptr;
    Rml::ElementDocument *document = nullptr;
    PointerListener *listener = nullptr;
    int log = 0;
    Codes codes = {};
    LauncherSettings *settings = nullptr; /* its settings screen, or null */
    bool account_check = false;           /* the sign-in check of the launcher's start, until it is over */
    LauncherMods *mods = nullptr;         /* its Mods screen, or null */
    Screen screen = SCREEN_MAIN;          /* the one that shows */
    bool in_game = false;                 /* a window over a running game */
    bool on_quit = false;                 /* a button under its list has the focus */
    int on_button = BAR_QUIT;             /* and which one */
    bool field_tapped = false;            /* home_take_field_tap */

    std::vector<HomeEpisode> episodes;
    int selected = 0;
    int pointed = -1; /* the episode under the pointer, which has the plate, or -1 */
    std::string art_path;   /* the picture the art layer holds, "" for none */
    uint64_t art_stamp = 0; /* and its stamp */
    bool art_instant = false; /* the layer shows without its fade for this frame */
    int art_frames = 0;       /* the frames built: the picture of the first ones shows at once */
    bool art_reading = false; /* the picture is read again at the window's settled size */
    int art_trim = 0;         /* the steps after it: the old sizes' textures are freed, then its pixels */
    /* The selected episode's pictures change in turn: the layer "art" and above it "art-next", one of them
     * holding the picture shown. A new picture comes on the other one, which fades in over it or, below it,
     * shows while the one above fades out; then the old one lets its picture go. */
    int art_layer = 0;            /* 0: "art" holds the picture shown, 1: "art-next" */
    int art_slot[2] = {-1, -1};   /* zohar-art slot (0..3) held by each layer, -1 for none */
    bool art_paused = false;      /* nothing of the window shows */
    uint64_t art_next_ns = 0;     /* when the next picture comes, 0 when not counted */
    uint64_t art_fade_end_ns = 0; /* the fade between two pictures ends, 0 when none runs */
    bool art_loading = false;     /* the next picture is read ahead */
    HomeArt art_coming;           /* and it */
    std::string art_order_id;     /* the episode whose order of pictures this is */
    std::vector<std::string> art_order; /* the pictures still to come, shuffled; each comes once a round */
    std::string status, texts_language;
    HomeAction action = HOME_NONE;
    bool has_data = false; /* the prompt for the data shows */

    bool dialog_open = false;
    HomeDialog dialog;       /* what the document shows of it */
    std::string dialog_rows; /* and its rows, as the document's text */
    int dialog_choice = HOME_DIALOG_NONE;
    int dialog_focused = 0; /* the index of the button that had the focus last */
    std::string menu_focus = "play"; /* the menu entry that gets the focus back */

    Move held = MOVE_NONE; /* a held key or button, repeated */
    uint64_t repeat_ns = 0, held_ns = 0; /* when it goes on, and since when it is held */
    bool held_pointer = false;           /* it is an arrow under the mouse */
    bool held_pending = false;           /* and has not acted yet: the finger on it may be about to draw the list along */
    int held_row = -1;                   /* the row of the settings whose value it changes */
    Move stick = MOVE_NONE;
    int stick_x = 0, stick_y = 0;
    bool stick_waits = false;      /* the stick was bound: it does nothing until it is let go */
    bool stick_waits_seen = false; /* saw the stick still deflected right after capture ended */
    uint64_t stick_waits_until_ns = 0;
    Move rstick = MOVE_NONE; /* right stick horizontal: Page Up / Page Down in settings */
    int rstick_x = 0, rstick_y = 0;
    bool rstick_waits = false;
    bool rstick_waits_seen = false;
    uint64_t rstick_waits_until_ns = 0;
    Rml::Element *pressed = nullptr;
    uint64_t pressed_until = 0;
    int pad_family = kNoPad; /* the last gamepad used, or HOME_FAMILY_* */
    /* A finger that draws a list along: the list, where the finger and the list were when it came down, and whether
     * it has moved far enough to be no tap. */
    Rml::Element *drag = nullptr;
    float drag_y = 0.0f, drag_top = 0.0f;
    bool dragging = false;
    ZcfgOption *launcher_swap_confirm = nullptr; /* input.launcher_swap_confirm: swap south/east in launcher & settings */

    int sizes = 0; /* of the window since the letters of other sizes were freed */
    uint64_t resized_ns = 0;
};

namespace {

struct KeyLabel {
    const char *text;
    const char *shape = nullptr; /* RCSS class for a PlayStation shape drawn by ui_plate.cpp */
};

void set_text(Rml::ElementDocument *d, const char *id, const std::string &text) {
    if (Rml::Element *e = d->GetElementById(id)) {
        const Rml::String escaped = Rml::StringUtilities::EncodeRml(text);
        if (e->GetInnerRML() != escaped)
            e->SetInnerRML(escaped);
    }
}

void set_key(Rml::ElementDocument *d, const char *id, KeyLabel key) {
    Rml::Element *e = d->GetElementById(id);
    if (!e)
        return;
    static const char *const kShapes[] = {"key-cross", "key-circle", "key-square", "key-triangle"};
    for (const char *name : kShapes) {
        const bool on = key.shape && std::strcmp(key.shape, name) == 0;
        if (e->IsClassSet(name) != on)
            e->SetClass(name, on);
    }
    const Rml::String escaped = Rml::StringUtilities::EncodeRml(key.text);
    if (e->GetInnerRML() != escaped)
        e->SetInnerRML(escaped);
}

/* 1rem is 1% of the width at 16:9, less when the window is taller. Font effects and letter
 * spacing take whole pixels only, so their sizes are worked out here as variables: --fx-0-6 is
 * 0.6rem in pixels, and --ls-title the spacing of the episodes' titles. */
void apply_scale(LauncherHome *h, int width, int height) {
    const float unit = std::min(static_cast<float>(width) / 100.0f, static_cast<float>(height) * 1.778f / 100.0f);
    h->document->SetProperty("font-size", Rml::CreateString("%.3fpx", static_cast<double>(unit)));
    const struct {
        const char *name;
        float rem;
    } kEffects[] = {{"--fx-0-15", 0.15f},  {"--fx-0-2", 0.2f},     {"--fx-0-3", 0.3f},    {"--fx-0-6", 0.6f},
                    {"--fx-0-9", 0.9f},    {"--fx-1-3", 1.3f},     {"--fx-1-9", 1.9f},    {"--ls-title", 0.18f},
                    {"--ls-menu", 0.128f}, {"--ls-brand", 0.31f},  {"--ls-button", 0.096f}, {"--ls-head", 0.14f},
                    {"--ls-tab", 0.046f},  {"--ls-row", 0.034f},   {"--ls-row-small", 0.03f}};
    for (const auto &e : kEffects) {
        const int least = e.rem < 0.05f ? 0 : 1; /* a spacing this small is none in a small window */
        h->document->SetProperty(
            e.name, Rml::CreateString("%dpx", std::max(least, static_cast<int>(std::lround(e.rem * unit)))));
    }
}

/* The selected episode glows. The plate is under the one pointed at, else under the selected one. */
void mark_episodes(LauncherHome *h) {
    Rml::Element *list = h->document->GetElementById("episodes");
    for (int i = 0; i < list->GetNumChildren(); i++) {
        list->GetChild(i)->SetClass("is-selected", i == h->selected);
        list->GetChild(i)->SetClass("has-plate", i == (h->pointed >= 0 ? h->pointed : h->selected));
    }
}

/* How long a picture shows before the next one comes, and the fade between them. */
constexpr uint64_t kArtHoldNs = 8000000000ull;
constexpr uint64_t kArtFadeNs = 1000000000ull; /* the transition of #art-next in launcher.rcss */
constexpr uint64_t kArtReadAheadNs = 1000000000ull;

Rml::Element *art_layer(LauncherHome *h, int layer) {
    return h->document->GetElementById(layer == 0 ? "art" : "art-next");
}

/* Ends a fade between two pictures, or one cut short: the layer not shown lets its picture go. */
void end_art_fade(LauncherHome *h) {
    if (Rml::Element *active = art_layer(h, h->art_layer))
        active->SetClass("is-cycling", false);
    const int other_layer = 1 - h->art_layer;
    Rml::Element *other = art_layer(h, other_layer);
    if (other) {
        other->SetClass("is-instant", true);
        other->SetClass("is-shown", false);
        other->SetClass("is-cycling", false);
        other->RemoveProperty("decorator");
        h->art_instant = true;
    }
    h->art_slot[other_layer] = -1;
    ui_art_keep(h->art_slot[h->art_layer], -1);
    h->art_fade_end_ns = 0;
}

/* The selected episode's picture behind the screen. The layer keeps the last picture while it fades
 * out, so a picture is read only when another episode's or a new one is shown. */
void show_art(LauncherHome *h) {
    Rml::Element *art = art_layer(h, h->art_layer);
    if (!art)
        return;
    if (h->art_fade_end_ns || h->art_loading) {
        end_art_fade(h);
        h->art_loading = false;
    }
    h->art_next_ns = 0;
    const bool listed = h->selected >= 0 && h->selected < static_cast<int>(h->episodes.size());
    const HomeEpisode *episode = listed ? &h->episodes[static_cast<size_t>(h->selected)] : nullptr;
    const bool shown = episode && !episode->art.empty() ;
    if (shown && (episode->art != h->art_path || episode->art_stamp != h->art_stamp)) {
        h->art_path = episode->art;
        h->art_stamp = episode->art_stamp;
        const int number = ui_art_set(episode->art, episode->art_shift, episode->art_keep);
        h->art_slot[h->art_layer] = number;
        art->SetProperty("decorator", Rml::CreateString("zohar-art(%d)", number));
        ui_art_keep(number, -1);
    }
    /* At the start the picture is simply there: it fades only when it changes later. */
    if (shown && !art->IsClassSet("is-shown") && h->art_frames < 2) {
        art->SetClass("is-instant", true);
        h->art_instant = true;
    }
    art->SetClass("is-shown", shown);
}

void mark_selected(LauncherHome *h) {
    h->pointed = -1;
    mark_episodes(h);
    show_art(h);
}

/* The pointer moved: puts the plate under its episode. Between two episodes the plate stays where it was. */
void follow_pointer(LauncherHome *h, float mx, float my) {
    /* Not from the mouseover events: those come for every element under the pointer, in no fixed order. */
    Rml::Element *target = h->document->GetContext()->GetHoverElement();
    Rml::Element *list = h->document->GetElementById("episodes");
    if (target == list)
        return;
    int pointed = -1;
    Rml::Element *episode = launcher_with_class(target, "episode");
    for (int i = 0; episode && !h->dialog_open && i < list->GetNumChildren(); i++)
        if (list->GetChild(i) == episode && h->episodes[static_cast<size_t>(i)].selectable)
            pointed = i;
    /* In the vertical gap between episodes (including their negative left margin) keep the plate steady. */
    if (!episode && h->pointed >= 0 && !h->dialog_open && h->screen == SCREEN_MAIN && list->GetNumChildren() > 0) {
        float left = 0.0f, top = 0.0f, right = 0.0f, bottom = 0.0f;
        for (int i = 0; i < list->GetNumChildren(); i++) {
            Rml::Element *child = list->GetChild(i);
            const Rml::Vector2f pos = child->GetAbsoluteOffset(Rml::BoxArea::Border);
            const Rml::Vector2f size = child->GetBox().GetSize(Rml::BoxArea::Border);
            if (i == 0) {
                left = pos.x;
                top = pos.y;
                right = pos.x + size.x;
                bottom = pos.y + size.y;
            } else {
                left = std::min(left, pos.x);
                top = std::min(top, pos.y);
                right = std::max(right, pos.x + size.x);
                bottom = std::max(bottom, pos.y + size.y);
            }
        }
        if (mx >= left && mx <= right && my >= top && my <= bottom)
            return;
    }
    if (pointed != h->pointed) {
        h->pointed = pointed;
        mark_episodes(h);
    }
}

void select_step(LauncherHome *h, int step) {
    const int count = static_cast<int>(h->episodes.size());
    for (int next = h->selected + step; next >= 0 && next < count; next += step) {
        if (h->episodes[static_cast<size_t>(next)].selectable) {
            h->selected = next;
            mark_selected(h);
            return;
        }
    }
}

void choose(LauncherHome *h, Rml::Element *item) {
    for (const char *menu_id : kMenuIds) {
        if (item && item->GetId() == menu_id) {
            if (h->pressed)
                h->pressed->SetClass("is-pressed", false);
            item->SetClass("is-pressed", true);
            h->pressed = item;
            h->pressed_until = zp_time_ns() + kPressNs;
            const std::string &id = item->GetId();
            if (id == "settings")
                home_show_settings(h, launcher_settings_last_category(h->settings));
            else if (id == "mods")
                home_show_mods(h, std::max(0, h->selected));
            else if (id == "achievements")
                home_show_achievements(h);
            else if (id == "report")
                zp_report_problem();
            else
                h->action = id == "play" ? HOME_PLAY : HOME_QUIT;
        }
    }
}

void press_key(Rml::Context *c, Rml::Input::KeyIdentifier key) {
    c->ProcessKeyDown(key, 0);
    c->ProcessKeyUp(key, 0);
}

/* The dialog's line to type in, null when the dialog has none. */
Rml::ElementFormControlInput *dialog_field(const LauncherHome *h) {
    return h->dialog_open && h->dialog.has_field
               ? rmlui_dynamic_cast<Rml::ElementFormControlInput *>(
                     h->document->GetElementById(h->dialog.secret ? "dialog-secret" : "dialog-field"))
               : nullptr;
}

bool field_focused(const LauncherHome *h) {
    return dialog_field(h) && h->context->GetFocusElement() == dialog_field(h);
}

/* A password shown in the clear is not left in the lines to type in, nor in the kept dialog. */
void forget_typed(LauncherHome *h) {
    for (const char *id : {"dialog-field", "dialog-secret"})
        if (auto *field = rmlui_dynamic_cast<Rml::ElementFormControlInput *>(h->document->GetElementById(id)))
            field->SetValue("");
    wipe_secret(h->dialog.field);
}

Rml::Element *dialog_buttons(LauncherHome *h) {
    return h->document->GetElementById("dialog-actions");
}

/* The index of the focused button of the dialog, -1 for none. */
int dialog_focus(LauncherHome *h) {
    Rml::Element *row = dialog_buttons(h), *focused = h->context->GetFocusElement();
    for (int i = 0; i < row->GetNumChildren(); i++)
        if (row->GetChild(i) == focused)
            return i;
    return -1;
}

void dialog_choose(LauncherHome *h, int index) {
    if (index >= 0 && index < static_cast<int>(h->dialog.buttons.size()))
        h->dialog_choice = h->dialog.buttons[static_cast<size_t>(index)].id;
}

/* The dialog's own moves: nothing behind it is reached. */
void dialog_move(LauncherHome *h, Move move) {
    Rml::Element *row = dialog_buttons(h);
    const int focus = dialog_focus(h), count = row->GetNumChildren();
    if (move == MOVE_BACK)
        h->dialog_choice = HOME_DIALOG_BACK;
    else if (move == MOVE_SELECT)
        dialog_choose(h, field_focused(h) ? 0 : focus);
    else if (dialog_field(h) && move == MOVE_UP)
        dialog_field(h)->Focus();
    else if (field_focused(h) && count > 0 && (move == MOVE_DOWN || move == MOVE_DATA))
        row->GetChild(0)->Focus();
    else if (field_focused(h))
        return;
    else if ((move == MOVE_LEFT || move == MOVE_RIGHT) && count > 0)
        row->GetChild(std::clamp(focus + (move == MOVE_LEFT ? -1 : 1), 0, count - 1))->Focus();
}

/* The focus of the Settings and Mods screens goes back to its row. */
void keep_screen_focus(LauncherHome *h) {
    if (h->on_quit)
        h->document->GetElementById(kBarIds[h->on_button])->Focus();
    else if (h->screen == SCREEN_SETTINGS)
        launcher_settings_keep_focus(h->settings);
    else if (h->screen == SCREEN_MODS)
        launcher_mods_keep_focus(h->mods);
}

/* A click beside the entries takes the focus from them: it goes back to the entry that had it, so that
 * the keys and the gamepad always have one to act on. */
void keep_focus(LauncherHome *h) {
    if (field_focused(h))
        return;
    if (h->dialog_open) {
        Rml::Element *row = dialog_buttons(h);
        const int focus = dialog_focus(h), count = row->GetNumChildren();
        if (focus >= 0)
            h->dialog_focused = focus;
        else if (count > 0)
            row->GetChild(std::clamp(h->dialog_focused, 0, count - 1))->Focus();
        return;
    }
    if (h->screen != SCREEN_MAIN) {
        keep_screen_focus(h);
        return;
    }
    Rml::Element *focused = h->context->GetFocusElement();
    if (focused && focused->IsClassSet("menu-item"))
        h->menu_focus = focused->GetId();
    else if (Rml::Element *item = h->document->GetElementById(h->menu_focus))
        item->Focus();
}

/* Over a game: the focus goes to the button under the list, or back to the list. */
void set_on_quit(LauncherHome *h, bool on) {
    if (h->on_quit == on)
        return;
    h->on_quit = on;
    launcher_settings_leave(h->settings, on);
    keep_screen_focus(h);
}

/* What the chosen button under the list does. */
void press_bar_button(LauncherHome *h) {
    if (h->on_button == BAR_QUIT) {
        h->action = HOME_QUIT;
        return;
    }
    set_on_quit(h, false);
    if (h->on_button == BAR_REPORT)
        zp_report_problem();
    else
        home_show_achievements(h);
}

void move_in_settings(LauncherHome *h, Move move, int size = 1) {
    LauncherSettings *s = h->settings;
    if (launcher_settings_live(s, nullptr, nullptr)) {
        if (move == MOVE_LEFT || move == MOVE_RIGHT || move == MOVE_RESET)
            launcher_settings_move(s, move, size);
        else if (move == MOVE_SELECT || move == MOVE_BACK || move == MOVE_MENU)
            launcher_settings_end_live(s);
        return;
    }
    if (move == MOVE_MENU) {
        h->action = HOME_RESUME;
        return;
    }
    if (h->on_quit) {
        if (move == MOVE_SELECT) {
            press_bar_button(h);
            return;
        }
        if (move == MOVE_LEFT || move == MOVE_RIGHT) {
            const int step = move == MOVE_LEFT ? -1 : 1;
            int next = h->on_button + step;
            if (next == BAR_REPORT && !kReports)
                next += step;
            h->on_button = std::clamp(next, static_cast<int>(BAR_ACHIEVEMENTS), static_cast<int>(BAR_QUIT));
            keep_screen_focus(h);
        }
        if (move == MOVE_UP || move == MOVE_PAGE_UP) {
            set_on_quit(h, false); /* also when the list is empty and takes no focus */
            launcher_settings_to_end(s);
            if (move == MOVE_PAGE_UP)
                launcher_settings_move(s, move, size);
        }
        if (move != MOVE_PREV && move != MOVE_NEXT && move != MOVE_BACK)
            return;
        set_on_quit(h, false);
    } else if (h->in_game && move == MOVE_DOWN && launcher_settings_at_end(s)) {
        h->on_button = BAR_QUIT;
        set_on_quit(h, true);
        return;
    }
    if (move != MOVE_BACK) {
        launcher_settings_move(s, move, size);
    } else if (!launcher_settings_back(s)) {
        if (h->in_game && launcher_settings_category(s) >= settings_rows_achievements())
            home_show_settings(h, launcher_settings_last_category(s));
        else if (h->in_game)
            h->action = HOME_RESUME;
        else
            home_show_settings(h, -1);
    }
}

void do_move(LauncherHome *h, Move move, int size = 1) {
    keep_focus(h);
    if (h->dialog_open) {
        dialog_move(h, move);
        return;
    }
    if (h->screen == SCREEN_SETTINGS) {
        move_in_settings(h, move, size);
        return;
    }
    if (h->screen == SCREEN_MODS) {
        if (!launcher_mods_move(h->mods, move))
            home_show_mods(h, -1);
        return;
    }
    switch (move) {
    case MOVE_UP: select_step(h, -1); break;
    case MOVE_DOWN: select_step(h, 1); break;
    /* Left and right move the focus along the menu (nav: horizontal in the style sheet). */
    case MOVE_LEFT: press_key(h->context, Rml::Input::KI_LEFT); break;
    case MOVE_RIGHT: press_key(h->context, Rml::Input::KI_RIGHT); break;
    case MOVE_SELECT: choose(h, h->context->GetFocusElement()); break;
    case MOVE_DATA:
        if (h->has_data)
            h->action = HOME_DATA;
        break;
    default: break;
    }
}

/* A held direction goes on. The others act once, however long they are held: a held Enter must not run
 * through the steps of the dialog. */
bool repeats(Move move) {
    return move == MOVE_UP || move == MOVE_DOWN || move == MOVE_LEFT || move == MOVE_RIGHT || move == MOVE_PAGE_UP ||
           move == MOVE_PAGE_DOWN;
}

void start_held(LauncherHome *h, Move move) {
    do_move(h, move);
    if (!repeats(move))
        return;
    h->held = move;
    h->held_row = h->screen == SCREEN_SETTINGS ? launcher_settings_row(h->settings) : -1;
    h->held_pointer = false;
    h->held_ns = zp_time_ns();
    h->repeat_ns = h->held_ns + kRepeatFirstNs;
}

/* An arrow of a value is pressed with the mouse. */
void hold_arrow(LauncherHome *h, Move move) {
    if (kNoPad == HOME_FAMILY_TOUCH) {
        /* A finger: the step comes when it is lifted, or when it stays (repeat_held). */
        h->held = move;
        h->held_row = h->screen == SCREEN_SETTINGS ? launcher_settings_row(h->settings) : -1;
        h->held_ns = zp_time_ns();
        h->repeat_ns = h->held_ns + kRepeatFirstNs;
        h->held_pending = true;
    } else {
        start_held(h, move);
    }
    h->held_pointer = true;
}

void let_go_arrow(LauncherHome *h) {
    if (h->held_pointer)
        h->held = MOVE_NONE;
    h->held_pointer = h->held_pending = false;
}

/* The held direction goes on. */
void repeat_held(LauncherHome *h, uint64_t now) {
    const bool sideways = h->held == MOVE_LEFT || h->held == MOVE_RIGHT;
    /* Another row got the focus meanwhile: its value is not the one that was being changed. */
    if (sideways && h->screen == SCREEN_SETTINGS && launcher_settings_row(h->settings) != h->held_row) {
        h->held = MOVE_NONE;
        return;
    }
    if (h->held_pending) {
        h->held_pending = false;
        h->drag = nullptr; /* the finger holds the arrow and draws nothing along any more */
    }
    const bool fast = sideways && h->screen == SCREEN_SETTINGS && !h->dialog_open && launcher_settings_long(h->settings);
    const uint64_t held = now - h->held_ns;
    h->repeat_ns = now + (fast ? kRepeatLongNs : kRepeatNextNs);
    do_move(h, h->held, !fast || held < kRepeatBy5Ns ? 1 : held < kRepeatBy10Ns ? 5 : 10);
}

void stop_held(LauncherHome *h, Move move) {
    if (h->held == move)
        h->held = MOVE_NONE;
}

/* Whether a key press is the system's paste shortcut: Command+V on macOS, Control+V elsewhere. AltGr holds Control
 * and Alt at once and types a character (@ on several layouts), so a press with Alt is not a paste. */
bool paste_press(const Codes &c, const ZpEvent &event) {
    if (event.a != c.paste || event.b)
        return false;
#ifdef __APPLE__
    return (event.c & (ZP_KEY_MOD_GUI | ZP_KEY_MOD_CTRL | ZP_KEY_MOD_ALT)) == ZP_KEY_MOD_GUI;
#else
    return (event.c & (ZP_KEY_MOD_CTRL | ZP_KEY_MOD_ALT | ZP_KEY_MOD_GUI)) == ZP_KEY_MOD_CTRL;
#endif
}

/* A key of the field that is typed in. Returns false for one that moves on: Enter, Escape, Up, Down, Tab. */
bool field_key(LauncherHome *h, const ZpEvent &event) {
    const int code = event.a;
    const Codes &c = h->codes;
    if (code == c.enter || code == c.keypad_enter || code == c.escape || code == c.up || code == c.down ||
        code == c.data)
        return false;
    const struct {
        int code;
        Rml::Input::KeyIdentifier key;
    } kKeys[] = {{c.left, Rml::Input::KI_LEFT}, {c.right, Rml::Input::KI_RIGHT}, {c.backspace, Rml::Input::KI_BACK},
                 {c.remove, Rml::Input::KI_DELETE}, {c.home, Rml::Input::KI_HOME}, {c.end, Rml::Input::KI_END}};
    for (const auto &k : kKeys)
        if (code == k.code)
            press_key(h->context, k.key);
    /* Pasting, a password from a password manager for one: RmlUi reads the clipboard on Control+V. A held
     * shortcut pastes once, not once for each repeat of the key. */
    if (paste_press(c, event)) {
        h->context->ProcessKeyDown(Rml::Input::KI_V, Rml::Input::KM_CTRL);
        h->context->ProcessKeyUp(Rml::Input::KI_V, Rml::Input::KM_CTRL);
    }
    return true;
}

Move key_move(const Codes &c, int code) {
    if (code == c.up)
        return MOVE_UP;
    if (code == c.down)
        return MOVE_DOWN;
    if (code == c.left)
        return MOVE_LEFT;
    if (code == c.right)
        return MOVE_RIGHT;
    if (code == c.enter || code == c.keypad_enter || code == c.space)
        return MOVE_SELECT;
    if (code == c.escape || code == c.backspace)
        return MOVE_BACK;
    if (code == c.data)
        return MOVE_DATA;
    if (code == c.reset)
        return MOVE_RESET;
    if (code == c.remove)
        return MOVE_CLEAR;
    if (code == c.page_up)
        return MOVE_PAGE_UP;
    if (code == c.page_down)
        return MOVE_PAGE_DOWN;
    if (code == c.prev)
        return MOVE_PREV;
    if (code == c.next)
        return MOVE_NEXT;
    return MOVE_NONE;
}

/* The left face button is the game data on the main screen, the default in the settings and Remove among
 * the mods. The top face button clears a binding row in settings. */
Move pad_move(const Codes &c, int code, Screen screen, bool swap_confirm) {
    if (code == c.pad_up)
        return MOVE_UP;
    if (code == c.pad_down)
        return MOVE_DOWN;
    if (code == c.pad_left)
        return MOVE_LEFT;
    if (code == c.pad_right)
        return MOVE_RIGHT;
    if (code == c.pad_south)
        return swap_confirm ? MOVE_BACK : MOVE_SELECT;
    if (code == c.pad_east)
        return swap_confirm ? MOVE_SELECT : MOVE_BACK;
    if (code == c.pad_west)
        return screen == SCREEN_MAIN ? MOVE_DATA : MOVE_RESET;
    if (code == c.pad_north && screen == SCREEN_SETTINGS)
        return MOVE_CLEAR;
    if (code == c.pad_prev)
        return MOVE_PREV;
    if (code == c.pad_next)
        return MOVE_NEXT;
    if (screen == SCREEN_SETTINGS && (code == c.pad_start || code == c.pad_select))
        return MOVE_MENU;
    return MOVE_NONE;
}

/* Whose button names the prompts show when this gamepad is used. */
int family_of(int device) {
    return launcher_touch_pad(device) ? HOME_FAMILY_TOUCH : zp_gamepad_family(device);
}

bool launcher_swap_confirm(const LauncherHome *h) {
    return h->launcher_swap_confirm && zcfg_get_bool(h->launcher_swap_confirm);
}

/* Face buttons by position: south (bottom) and east (right). PlayStation face buttons use a
 * non-breaking space as a line-height placeholder and draw their shapes via ui_plate.cpp decorators. */
KeyLabel south_key(int family) {
    switch (family) {
    case ZP_GAMEPAD_SHAPES: return {"\xC2\xA0", "key-cross"};
    case ZP_GAMEPAD_NINTENDO: return {"B"};
    default: return {"A"};
    }
}

KeyLabel east_key(int family) {
    switch (family) {
    case ZP_GAMEPAD_SHAPES: return {"\xC2\xA0", "key-circle"};
    case ZP_GAMEPAD_NINTENDO: return {"A"};
    default: return {"B"};
    }
}

/* The name of the choosing button in the bar, for the device used last. */
KeyLabel select_key(int family, bool swap_confirm) {
    if (family == -1)
        return {"Enter"};
    return swap_confirm ? east_key(family) : south_key(family);
}

/* And of the others of the settings screen. */
KeyLabel back_key(int family, bool swap_confirm) {
    if (family == -1)
        return {"Esc"};
    return swap_confirm ? south_key(family) : east_key(family);
}

KeyLabel reset_key(int family) {
    switch (family) {
    case -1: return {"X"};
    case ZP_GAMEPAD_SHAPES: return {"\xC2\xA0", "key-square"};
    case ZP_GAMEPAD_NINTENDO: return {"Y"};
    default: return {"X"};
    }
}

KeyLabel clear_key(int family) {
    switch (family) {
    case -1: return {"Del"};
    case ZP_GAMEPAD_SHAPES: return {"\xC2\xA0", "key-triangle"};
    case ZP_GAMEPAD_NINTENDO: return {"X"};
    default: return {"Y"};
    }
}

const char *category_key(int family, bool next) {
    switch (family) {
    case -1: return next ? "E" : "Q";
    case ZP_GAMEPAD_XBOX: return next ? "RB" : "LB";
    case ZP_GAMEPAD_NINTENDO: return next ? "R" : "L";
    default: return next ? "R1" : "L1";
    }
}

/* And of the button for the game data. */
KeyLabel data_key(int family) {
    switch (family) {
    case -1: return {"Tab"};
    case ZP_GAMEPAD_SHAPES: return {"\xC2\xA0", "key-square"};
    case ZP_GAMEPAD_NINTENDO: return {"Y"};
    default: return {"X"};
    }
}

/* The pointer over a game, for what the launcher's settings screen does not have: the button under the list, and
 * the strip of the one setting that is adjusted. Returns true when the event was for them. */
bool pointer_in_game(LauncherHome *h, Rml::Event &event) {
    Rml::Element *target = event.GetTargetElement();
    const bool click = event.GetId() == Rml::EventId::Click;
    if (launcher_settings_live(h->settings, nullptr, nullptr)) {
        Rml::Element *arrow = launcher_with_class(target, "arrow");
        Rml::Element *prompt = launcher_with_class(target, "prompt-action");
        if (event.GetId() == Rml::EventId::Mousedown && arrow && event.GetParameter("button", 0) == 0)
            hold_arrow(h, arrow->IsClassSet("arrow-left") ? MOVE_LEFT : MOVE_RIGHT);
        else if (click && ((prompt && prompt->GetId() == "prompt-live-done-box") ||
                           !launcher_with_class(target, "live-strip")))
            launcher_settings_end_live(h->settings); /* clicking Done or beside the strip */
        return true;
    }
    if (Rml::Element *button = launcher_with_class(target, "bar-button")) {
        int which = BAR_QUIT;
        for (int i = BAR_ACHIEVEMENTS; i <= BAR_QUIT; i++)
            if (button->GetId() == kBarIds[i])
                which = i;
        if (event.GetId() == Rml::EventId::Mousemove || click) {
            const bool other = h->on_quit && h->on_button != which;
            h->on_button = which;
            if (other)
                keep_screen_focus(h);
            set_on_quit(h, true);
        }
        if (click)
            press_bar_button(h);
        return true;
    }
    Rml::Element *row = launcher_with_class(target, "row");
    if (h->on_quit && ((row && !row->IsClassSet("disabled")) || (click && launcher_with_class(target, "category"))))
        set_on_quit(h, false);
    return false;
}

void PointerListener::ProcessEvent(Rml::Event &event) {
    if (home_->screen != SCREEN_MAIN && !home_->dialog_open) {
        if (home_->in_game && pointer_in_game(home_, event))
            return;
        if (event.GetId() == Rml::EventId::Click) {
            if (Rml::Element *prompt = launcher_with_class(event.GetTargetElement(), "prompt-action")) {
                const std::string &id = prompt->GetId();
                if (id == "prompt-back-box" || id == "prompt-back-box-2") {
                    do_move(home_, MOVE_BACK);
                    return;
                }
                if (id == "prev-key" || id == "mods-prev-key") {
                    do_move(home_, MOVE_PREV);
                    return;
                }
                if (id == "next-key" || id == "mods-next-key") {
                    do_move(home_, MOVE_NEXT);
                    return;
                }
                if (id == "prompt-select-box-2") {
                    do_move(home_, MOVE_SELECT);
                    return;
                }
                if (id == "mods-up" || id == "mods-down") {
                    /* One place a tap: the focused mod is taken in hand, moved and put down. */
                    launcher_mods_move(home_->mods, MOVE_BACK);
                    launcher_mods_move(home_->mods, MOVE_SELECT);
                    launcher_mods_move(home_->mods, id == "mods-up" ? MOVE_UP : MOVE_DOWN);
                    launcher_mods_move(home_->mods, MOVE_BACK);
                    return;
                }
            }
        }
        if (home_->screen == SCREEN_MODS) {
            launcher_mods_pointer(home_->mods, event);
            return;
        }
        const Move arrow = launcher_settings_pointer(home_->settings, event);
        if (arrow != MOVE_NONE)
            hold_arrow(home_, arrow);
        return;
    }
    Rml::Element *target = event.GetTargetElement();
    while (target && !target->IsClassSet("menu-item") && !target->IsClassSet("episode") &&
           !target->IsClassSet("dialog-button") && target->GetId() != "prompt-data-box")
        target = target->GetParentNode();
    if (!target)
        return;
    if (target->IsClassSet("dialog-button")) {
        if (event.GetId() == Rml::EventId::Mouseover && !field_focused(home_))
            target->Focus();
        else if (event.GetId() == Rml::EventId::Click)
            for (int i = 0; i < target->GetParentNode()->GetNumChildren(); i++)
                if (target->GetParentNode()->GetChild(i) == target)
                    dialog_choose(home_, i);
        return;
    }
    /* The dialog's backdrop covers the rest; a click that still gets here is not for it. */
    if (home_->dialog_open)
        return;
    if (target->GetId() == "prompt-data-box") {
        if (event.GetId() == Rml::EventId::Click)
            do_move(home_, MOVE_DATA);
        return;
    }
    if (target->IsClassSet("menu-item")) {
        if (event.GetId() == Rml::EventId::Mouseover)
            target->Focus();
        else if (event.GetId() == Rml::EventId::Click)
            choose(home_, target);
        return;
    }
    if (event.GetId() != Rml::EventId::Click)
        return;
    Rml::Element *list = target->GetParentNode();
    for (int i = 0; list && i < list->GetNumChildren(); i++) {
        if (list->GetChild(i) == target && home_->episodes[static_cast<size_t>(i)].selectable) {
            home_->selected = i;
            mark_selected(home_);
            home_->action = HOME_EPISODE;
            home_->menu_focus = "play";
            if (Rml::Element *play = home_->document->GetElementById("play"))
                play->Focus();
        }
    }
}

void rebuild_list(LauncherHome *h) {
    Rml::Element *list = h->document->GetElementById("episodes");
    while (list->GetNumChildren() > 0)
        list->RemoveChild(list->GetChild(0));
    for (const HomeEpisode &e : h->episodes) {
        Rml::ElementPtr item = h->document->CreateElement("div");
        item->SetClass("episode", true);
        item->SetClass("disabled", !e.selectable);
        item->SetClass("greyed", e.greyed);
        item->SetInnerRML("<div class=\"rim\"/><div class=\"plate\"/><span class=\"episode-title\">" +
                          Rml::StringUtilities::EncodeRml(e.title) + "</span><span class=\"episode-sub\">" +
                          Rml::StringUtilities::EncodeRml(e.subtitle) + "</span>");
        list->AppendChild(std::move(item));
    }
}

} // namespace

LauncherHome *home_create(ZrGpuDevice *gpu, int width, int height, int log, bool in_game) {
    char folder[1024];
    if (zp_path(ZP_PATH_EXECUTABLE, folder, sizeof(folder)) != Z_OK)
        return nullptr;
    const std::string base = folder;
    Zui *ui = zui_create(gpu, width, height);
    if (!ui)
        return nullptr;
    ui_glow_register();
    ui_plate_register();
    ui_art_register();
    for (const FontFile &f : kFonts) {
        const std::string path = base + "ui/fonts/" + f.file;
        if (zui_load_font(path.c_str(), f.family, f.weight, f.fallback) != Z_OK)
            zlog_write(log, ZLOG_WARN, "the font %s could not be loaded", path.c_str());
    }
    char fallback_font[1024];
    if (zp_system_fallback_font(fallback_font, sizeof(fallback_font)) == Z_OK) {
        if (zui_load_font(fallback_font, nullptr, 400, true) != Z_OK)
            zlog_write(log, ZLOG_WARN, "the fallback font %s could not be loaded", fallback_font);
    }
    Rml::Context *context = static_cast<Rml::Context *>(zui_rml_context(ui));
    Rml::ElementDocument *document = context->LoadDocument(base + "ui/launcher.rml");
    if (!document) {
        zlog_write(log, ZLOG_WARN, "ui/launcher.rml could not be loaded: the launcher shows its pages only");
        zui_destroy(ui);
        return nullptr;
    }
    LauncherHome *h = new LauncherHome;
    h->ui = ui;
    h->context = context;
    h->document = document;
    h->log = log;
    h->codes = read_codes();
    h->in_game = in_game;
    document->GetElementById("body")->SetClass("in-game", in_game);
    document->GetElementById("body")->SetClass("phone", kNoPad == HOME_FAMILY_TOUCH);
    h->listener = new PointerListener(h);
    document->AddEventListener(Rml::EventId::Mouseover, h->listener);
    document->AddEventListener(Rml::EventId::Click, h->listener);
    document->AddEventListener(Rml::EventId::Mousemove, h->listener);
    document->AddEventListener(Rml::EventId::Mousedown, h->listener);
    set_text(document, "brand", kProgramName);
    set_text(document, "version", ZOHAR_VERSION);
    apply_scale(h, width, height);
    document->Show();
    home_reset_focus(h);
    return h;
}

void home_destroy(LauncherHome *h) {
    if (!h)
        return;
    forget_typed(h);
    h->document->RemoveEventListener(Rml::EventId::Mouseover, h->listener);
    h->document->RemoveEventListener(Rml::EventId::Click, h->listener);
    h->document->RemoveEventListener(Rml::EventId::Mousemove, h->listener);
    h->document->RemoveEventListener(Rml::EventId::Mousedown, h->listener);
    launcher_settings_destroy(h->settings);
    launcher_mods_destroy(h->mods);
    h->document->Close();
    zui_destroy(h->ui);
    delete h->listener;
    delete h;
}

void home_set_settings(LauncherHome *h, const SettingsRows &rows) {
    h->launcher_swap_confirm = rows.registry ? zcfg_find(rows.registry, "input.launcher_swap_confirm") : nullptr;
    if (!h->settings)
        h->settings = launcher_settings_create(h->document, rows);
}

void home_set_mods(LauncherHome *h, const ModsSource &source) {
    if (!h->mods)
        h->mods = launcher_mods_create(h->document, source);
}

/* Shows one of the screens. Its content fades in; the bar under it stays. Back on the main screen the focus
 * is on the menu entry that had it. */
static void show_screen(LauncherHome *h, Screen screen) {
    h->held = MOVE_NONE;
    h->drag = nullptr;
    h->dragging = false;
    h->on_quit = false;
    if (h->in_game) {
        /* A closed window sees no events: it opens with the sticks at rest. */
        h->stick_x = h->stick_y = 0;
        h->stick = MOVE_NONE;
        h->rstick_x = h->rstick_y = 0;
        h->rstick = MOVE_NONE;
    } else if (screen == h->screen) {
        return;
    }
    h->screen = screen;
    Rml::Element *body = h->document->GetElementById("body");
    Rml::Element *shown = h->document->GetElementById(screen == SCREEN_SETTINGS ? "settings-screen"
                                                      : screen == SCREEN_MODS   ? "mods-screen"
                                                                                : "launcher-screen");
    body->SetClass("in-settings", screen == SCREEN_SETTINGS);
    body->SetClass("in-mods", screen == SCREEN_MODS);
    if (h->in_game)
        shown = body; /* the window over a game fades in whole, with its bar */
    shown->SetClass("is-entering", true);
    h->document->UpdateDocument();
    shown->SetClass("is-entering", false);
    Rml::Element *item = h->document->GetElementById(h->menu_focus);
    if (screen == SCREEN_MAIN && item)
        item->Focus();
}

void home_show_settings(LauncherHome *h, int category) {
    if (!h->settings)
        return;
    if (category < 0)
        launcher_settings_hide(h->settings);
    show_screen(h, category >= 0 ? SCREEN_SETTINGS : SCREEN_MAIN);
    if (category >= 0)
        launcher_settings_show(h->settings, category);
}

void home_settings_memory(const LauncherHome *h, SettingsMemory *out) {
    if (h && h->settings && out)
        *out = launcher_settings_memory(h->settings);
}

void home_set_settings_memory(LauncherHome *h, const SettingsMemory *memory) {
    if (h && h->settings && memory)
        launcher_settings_set_memory(h->settings, *memory);
}

void home_show_mods(LauncherHome *h, int game) {
    if (!h->mods)
        return;
    show_screen(h, game >= 0 ? SCREEN_MODS : SCREEN_MAIN);
    if (game >= 0)
        launcher_mods_show(h->mods, game);
}

void home_open_page(LauncherHome *h, const SettingsPage &page) {
    if (h->screen == SCREEN_SETTINGS)
        launcher_settings_open(h->settings, page);
}

void home_reload_settings(LauncherHome *h) {
    if (h->screen != SCREEN_SETTINGS)
        return;
    Rml::Element *had = h->dialog_open ? h->context->GetFocusElement() : nullptr;
    launcher_settings_reload(h->settings);
    if (had)
        had->Focus();
}

/* The Achievements screen: a tab for each game's list, then its settings. */
static void home_show_achievements(LauncherHome *h) {
    home_show_settings(h, settings_rows_achievements());
}

bool home_settings_shown(const LauncherHome *h) {
    return h->screen == SCREEN_SETTINGS;
}

LauncherMods *home_mods(const LauncherHome *h) {
    return h->screen == SCREEN_MODS ? h->mods : nullptr;
}

bool home_capturing(const LauncherHome *h) {
    return h->screen == SCREEN_SETTINGS && launcher_settings_capturing(h->settings);
}

/* The sign-in dialog of the launcher's start, or of a sign-in asked on the settings screen, is up. */
bool home_account_asks(LauncherHome *h) {
    if (h->account_check && !launcher_settings_account_asks(h->settings))
        h->account_check = false;
    /* The check alone runs behind everything; only a dialog of it holds the screen. */
    return h->account_check && launcher_settings_account_dialog(h->settings);
}

/* The kept sign-in is checked once, at the launcher's start. */
void home_check_account(LauncherHome *h) {
    if (h->settings) {
        launcher_settings_check_account(h->settings);
        h->account_check = true;
    }
}

bool home_settings_question(LauncherHome *h, HomeDialog *dialog) {
    const bool asks = home_account_asks(h);
    return (h->screen == SCREEN_SETTINGS || asks) && launcher_settings_question(h->settings, dialog);
}

void home_settings_answer(LauncherHome *h, int choice, const std::string &text) {
    if ((h->screen == SCREEN_SETTINGS || home_account_asks(h)) && choice != HOME_DIALOG_NONE)
        launcher_settings_answer(h->settings, choice, text);
}

int home_take_link(LauncherHome *h, SettingsRow *row) {
    return h->settings ? launcher_settings_take_link(h->settings, row) : 0;
}

/* Frees the letters of every text size; those of the size in use are made again. */
static void free_letters(LauncherHome *h) {
    Rml::ReleaseFontResources();
    h->sizes = 0;
}

void home_set_gpu(LauncherHome *h, ZrGpuDevice *gpu) {
    zui_set_gpu(h->ui, gpu);
}

void home_resize(LauncherHome *h, int width, int height) {
    zui_resize(h->ui, width, height);
    apply_scale(h, width, height);
    ui_art_hold(true);
    h->resized_ns = zp_time_ns();
    if (++h->sizes >= kMostSizes) {
        free_letters(h);
        /* Keep sizes nonzero so home_build still releases ui_art_hold(false) once resizing settles. */
        h->sizes = 1;
    }
    if (h->screen == SCREEN_SETTINGS)
        launcher_settings_refresh(h->settings);
    else if (h->screen == SCREEN_MODS)
        launcher_mods_resize(h->mods);
}

void home_menu(LauncherHome *h) {
    if (h->screen == SCREEN_SETTINGS && !h->dialog_open)
        move_in_settings(h, MOVE_MENU);
}

namespace {

/* The list or the text under the finger that it can draw along. None on a scroll bar, which moves by itself. */
Rml::Element *list_under_pointer(LauncherHome *h) {
    for (Rml::Element *e = h->context->GetHoverElement(); e; e = e->GetParentNode()) {
        if (e->GetTagName() == "scrollbarvertical")
            return nullptr;
        if (e->IsClassSet("rows") || e->IsClassSet("pane"))
            return e->GetScrollHeight() > e->GetClientHeight() + 1.0f ? e : nullptr;
    }
    return nullptr;
}

/* Moves the list with the finger. True once the finger has gone far enough to be no tap. */
bool drag_list(LauncherHome *h, float y) {
    if (!h->drag)
        return false;
    const float moved = h->drag_y - y;
    if (!h->dragging && std::abs(moved) < launcher_rem(h->document))
        return false;
    if (!h->dragging)
        let_go_arrow(h);
    h->dragging = true;
    h->drag->SetScrollTop(std::clamp(h->drag_top + moved, 0.0f, h->drag->GetScrollHeight() - h->drag->GetClientHeight()));
    return true;
}

} // namespace

bool home_event(LauncherHome *h, const ZpEvent *event) {
    const Codes &c = h->codes;
    switch (event->type) {
    case ZP_EVENT_TEXT:
        if (field_focused(h))
            zui_event(h->ui, event);
        return true;
    case ZP_EVENT_KEY_DOWN: {
        if (field_focused(h) && field_key(h, *event))
            return true;
        const Move move = key_move(c, event->a);
        if (move == MOVE_NONE)
            return false;
        h->pad_family = kNoPad;
        /* A value of the settings goes on at its own pace, until the key is let go. */
        if (h->screen == SCREEN_SETTINGS && !h->dialog_open && (move == MOVE_LEFT || move == MOVE_RIGHT)) {
            if (!event->b)
                start_held(h, move);
            return true;
        }
        /* The system repeats a held key itself. */
        if (event->b && !repeats(move))
            return true;
        do_move(h, move);
        return true;
    }
    case ZP_EVENT_KEY_UP: {
        const Move move = key_move(c, event->a);
        if (move == MOVE_LEFT || move == MOVE_RIGHT)
            stop_held(h, move);
        return false;
    }
    case ZP_EVENT_GAMEPAD_BUTTON: {
        const Move move = pad_move(c, event->b, h->screen, launcher_swap_confirm(h));
        if (move == MOVE_NONE || (move == MOVE_MENU && !h->in_game))
            return false;
        h->pad_family = family_of(event->a);
        if (event->c)
            start_held(h, move);
        else
            stop_held(h, move);
        return true;
    }
    case ZP_EVENT_GAMEPAD_AXIS: {
        if (event->b == c.raxis_x || event->b == c.raxis_y) {
            /* Right Stick Left = Page Up, Right Stick Right = Page Down in settings (mirroring Episode III). */
            (event->b == c.raxis_x ? h->rstick_x : h->rstick_y) = event->c;
            const int rx = h->rstick_x, ry = h->rstick_y;
            Move now = MOVE_NONE;
            if (h->screen == SCREEN_SETTINGS && !h->dialog_open && std::abs(rx) > kStickPress &&
                std::abs(rx) > std::abs(ry))
                now = rx < 0 ? MOVE_PAGE_UP : MOVE_PAGE_DOWN;
            if (h->rstick_waits) {
                if (!h->rstick_waits_seen && zp_time_ns() >= h->rstick_waits_until_ns) {
                    h->rstick_waits = false;
                } else {
                    if (now != MOVE_NONE)
                        h->rstick_waits_seen = true;
                    h->rstick_waits = now != MOVE_NONE;
                    return !h->rstick_waits;
                }
            }
            if (now == h->rstick)
                return false;
            stop_held(h, h->rstick);
            h->rstick = now;
            if (now != MOVE_NONE) {
                h->pad_family = family_of(event->a);
                start_held(h, now);
            }
            return true;
        }
        if (event->b != c.axis_x && event->b != c.axis_y)
            return false;
        /* The stick's direction is the axis pushed furthest; only a change of direction acts. */
        (event->b == c.axis_x ? h->stick_x : h->stick_y) = event->c;
        const int x = h->stick_x, y = h->stick_y;
        Move now = MOVE_NONE;
        if (std::abs(x) > kStickPress || std::abs(y) > kStickPress)
            now = std::abs(x) > std::abs(y) ? (x < 0 ? MOVE_LEFT : MOVE_RIGHT) : (y < 0 ? MOVE_UP : MOVE_DOWN);
        /* True only for a change of direction: a stick at rest reports its travel all the time. */
        if (h->stick_waits) {
            if (!h->stick_waits_seen && zp_time_ns() >= h->stick_waits_until_ns) {
                h->stick_waits = false;
            } else {
                if (now != MOVE_NONE)
                    h->stick_waits_seen = true;
                h->stick_waits = now != MOVE_NONE;
                return !h->stick_waits;
            }
        }
        if (now == h->stick)
            return false;
        stop_held(h, h->stick);
        h->stick = now;
        if (now != MOVE_NONE) {
            h->pad_family = family_of(event->a);
            start_held(h, now);
        }
        return true;
    }
    case ZP_EVENT_MOUSE_MOVE:
        if (drag_list(h, event->y))
            return true;
        zui_event(h->ui, event);
        follow_pointer(h, event->x, event->y);
        if (!launcher_with_class(h->context->GetHoverElement(), "arrow"))
            let_go_arrow(h);
        return true;
    case ZP_EVENT_MOUSE_BUTTON:
        if (!event->b) {
            /* Of the row that was pressed: the finger may have slipped to the arrow of another. */
            const bool same_row = h->screen != SCREEN_SETTINGS || launcher_settings_row(h->settings) == h->held_row;
            const Move step = h->held_pointer && h->held_pending && !h->dragging && same_row ? h->held : MOVE_NONE;
            let_go_arrow(h);
            if (step != MOVE_NONE)
                do_move(h, step);
        }
        if (!event->b && h->dragging) {
            /* The list was drawn along: what is under the finger is not chosen. Without a place the release finds
             * nothing under it. */
            ZpEvent release = *event;
            release.native = nullptr;
            release.x = release.y = 0.0f;
            h->context->ProcessMouseLeave();
            zui_event(h->ui, &release);
        } else {
            zui_event(h->ui, event);
        }
        if (!event->b && launcher_with_class(h->context->GetHoverElement(), "dialog-input"))
            h->field_tapped = true;
        if (event->b && (event->native || event->x != 0.0f || event->y != 0.0f))
            follow_pointer(h, event->x, event->y);
        if (kNoPad == HOME_FAMILY_TOUCH) {
            h->dragging = false;
            h->drag = event->b ? list_under_pointer(h) : nullptr;
            h->drag_y = event->y;
            h->drag_top = h->drag ? h->drag->GetScrollTop() : 0.0f;
            /* At the release, not the press: another layout between the two could lose the tap. */
            if (!event->b)
                h->pad_family = kNoPad;
        }
        return true;
    case ZP_EVENT_MOUSE_WHEEL: zui_event(h->ui, event); return true;
    case ZP_EVENT_FOCUS_LOST:
    case ZP_EVENT_GAMEPAD_REMOVED:
        /* What was held may never say that it was let go. */
        h->held = h->stick = h->rstick = MOVE_NONE;
        h->stick_x = h->stick_y = h->rstick_x = h->rstick_y = 0;
        h->drag = nullptr;
        h->dragging = false;
        if (event->type == ZP_EVENT_GAMEPAD_REMOVED && kNoPad == HOME_FAMILY_TOUCH)
            h->pad_family = kNoPad;
        return false;
    case ZP_EVENT_FOCUS_GAINED:
        /* Back from the folder: a mod may have been put into it. */
        if (h->screen == SCREEN_MODS && !h->dialog_open)
            launcher_mods_reload(h->mods, "");
        /* Or from a game that saved. */
        if (h->screen == SCREEN_SETTINGS && !h->dialog_open)
            launcher_settings_returned(h->settings);
        return false;
    default: return false;
    }
}

void home_update(LauncherHome *h, const std::vector<HomeEpisode> &episodes, const std::string &status,
                 bool has_data) {
    bool layout = episodes.size() != h->episodes.size();
    for (size_t i = 0; !layout && i < episodes.size(); i++)
        layout = episodes[i].title != h->episodes[i].title || episodes[i].subtitle != h->episodes[i].subtitle ||
                 episodes[i].selectable != h->episodes[i].selectable || episodes[i].greyed != h->episodes[i].greyed ||
                 episodes[i].id != h->episodes[i].id;
    if (layout) {
        h->episodes = episodes;
        rebuild_list(h);
        if (h->selected >= static_cast<int>(episodes.size()) ||
            (h->selected >= 0 && !episodes[static_cast<size_t>(h->selected)].selectable)) {
            h->selected = -1;
            select_step(h, 1);
        }
        mark_selected(h);
    }
    bool art_changed = false;
    for (size_t i = 0; i < episodes.size() && i < h->episodes.size(); i++) {
        HomeEpisode &e = h->episodes[i];
        /* While the same pictures are drawn, the one the turn brought stays. */
        bool same = e.arts.size() == episodes[i].arts.size() && !e.art.empty();
        for (size_t k = 0; same && k < e.arts.size(); k++)
            same = e.arts[k].path == episodes[i].arts[k].path;
        if (same && e.art_stamp == episodes[i].art_stamp)
            continue;
        art_changed |= e.art != episodes[i].art || e.art_stamp != episodes[i].art_stamp;
        e.art = episodes[i].art;
        e.art_stamp = episodes[i].art_stamp;
        e.art_shift = episodes[i].art_shift;
        e.art_keep = episodes[i].art_keep;
        e.arts = episodes[i].arts;
    }
    if (art_changed)
        show_art(h);
    const bool touch = h->pad_family == HOME_FAMILY_TOUCH;
    h->document->GetElementById("body")->SetClass("touch", touch);
    set_text(h->document, "play-text", ui_text("launcher.play"));
    set_text(h->document, "settings-text", ui_text("launcher.settings"));
    set_text(h->document, "mods-text", ui_text("launcher.mods"));
    set_text(h->document, "achievements-text", ui_text("settings.group.achievements"));
    if (kReports)
        set_text(h->document, "report-text", ui_text("launcher.report.menu"));
    set_text(h->document, "quit-text", ui_text("launcher.quit"));
    const bool swap_confirm = launcher_swap_confirm(h);
    set_text(h->document, "prompt-episode", ui_text("launcher.home.change_episode"));
    set_text(h->document, "prompt-select", ui_text("launcher.home.select"));
    set_key(h->document, "select-key", select_key(h->pad_family, swap_confirm));
    set_text(h->document, "prompt-data", ui_text("launcher.home.data"));
    set_key(h->document, "data-key", data_key(h->pad_family));
    h->has_data = has_data;
    h->document->GetElementById("prompt-data-box")->SetClass("is-shown", has_data);
    set_text(h->document, "status", status);
    if (h->screen == SCREEN_SETTINGS) {
        set_key(h->document, "select-key-2", select_key(h->pad_family, swap_confirm));
        set_key(h->document, "clear-key", clear_key(h->pad_family));
        set_key(h->document, "reset-key", reset_key(h->pad_family));
        set_key(h->document, "back-key", back_key(h->pad_family, swap_confirm));
        set_text(h->document, "prev-key", category_key(h->pad_family, false));
        set_text(h->document, "next-key", category_key(h->pad_family, true));
        const std::string clear = launcher_settings_clear_text(h->settings);
        const std::string reset = launcher_settings_reset_text(h->settings);
        const std::string select = launcher_settings_select_text(h->settings);
        set_text(h->document, "prompt-select-2", select);
        /* Nothing to choose, as on an achievement: no key stands alone. */
        h->document->GetElementById("prompt-select-2")->GetParentNode()->SetClass("is-hidden", select.empty());
        /* A tap on a row chooses it: only what a tap there does not do is a button. */
        h->document->GetElementById("prompt-select-box-2")
            ->SetClass("prompt-action", touch && !select.empty() && select != ui_text("launcher.home.select"));
        if (!clear.empty())
            set_text(h->document, "prompt-clear", clear);
        h->document->GetElementById("prompt-clear-box")->SetClass("is-hidden", clear.empty());
        if (!reset.empty())
            set_text(h->document, "prompt-reset", reset);
        h->document->GetElementById("prompt-reset-box")->SetClass("is-hidden", reset.empty());
        /* From the Achievements tabs, Back goes to the settings first. */
        const bool resumes = h->in_game && !launcher_settings_on_page(h->settings) &&
                             launcher_settings_category(h->settings) < settings_rows_achievements();
        set_text(h->document, "prompt-back", ui_text(resumes ? "launcher.game.resume" : "launcher.options.back"));
        if (h->in_game) {
            std::string name, value;
            const bool live = launcher_settings_live(h->settings, &name, &value);
            h->document->GetElementById("body")->SetClass("is-live", live);
            if (live) {
                set_text(h->document, "live-name", name);
                set_text(h->document, "live-value", value);
                launcher_mark_arrows(h->document->GetElementById("live-value")->GetParentNode(),
                                     launcher_settings_can_step(h->settings, -1),
                                     launcher_settings_can_step(h->settings, 1));
                set_key(h->document, "live-key", back_key(h->pad_family, swap_confirm));
                set_text(h->document, "live-done", ui_text("launcher.game.done"));
            }
            set_text(h->document, "quit-row-text", ui_text("launcher.quit"));
            set_text(h->document, "achievements-row-text", ui_text("settings.group.achievements"));
            if (kReports)
                set_text(h->document, "report-row-text", ui_text("launcher.report.menu"));
        }
    } else if (h->screen == SCREEN_MODS) {
        set_key(h->document, "move-key", select_key(h->pad_family, swap_confirm));
        set_key(h->document, "remove-key", reset_key(h->pad_family));
        set_key(h->document, "back-key-2", back_key(h->pad_family, swap_confirm));
        set_text(h->document, "mods-prev-key", category_key(h->pad_family, false));
        set_text(h->document, "mods-next-key", category_key(h->pad_family, true));
        set_text(h->document, "prompt-move", ui_text("launcher.mods.move"));
        set_text(h->document, "prompt-remove", ui_text("launcher.mods.remove"));
        set_text(h->document, "prompt-back-2", ui_text("launcher.options.back"));
        set_text(h->document, "mods-folder-text", ui_text("launcher.mods.open"));
        set_text(h->document, "mods-note", ui_text("launcher.mods.restart_note"));
    }
}

bool home_resizing(const LauncherHome *h) {
    return h->resized_ns != 0 && zp_time_ns() - h->resized_ns < kSizeKeptNs;
}

int home_selected(const LauncherHome *h) {
    return h->selected;
}

void home_set_pad_family(LauncherHome *h, int family) {
    if (h)
        h->pad_family = family;
}

void home_select(LauncherHome *h, int index) {
    if (index < 0 || index >= static_cast<int>(h->episodes.size()) || index == h->selected)
        return;
    h->selected = index;
    mark_selected(h);
}

void home_set_dialog(LauncherHome *h, const HomeDialog *dialog) {
    Rml::ElementDocument *d = h->document;
    if (!dialog) {
        if (!h->dialog_open)
            return;
        h->dialog_open = false;
        forget_typed(h);
        h->dialog = HomeDialog();
        h->dialog_choice = HOME_DIALOG_NONE;
        h->dialog_focused = 0;
        h->held = MOVE_NONE;
        d->GetElementById("dialog")->SetClass("is-open", false);
        if (h->screen != SCREEN_MAIN)
            keep_screen_focus(h);
        else if (Rml::Element *item = d->GetElementById(h->menu_focus))
            item->Focus();
        return;
    }
    const bool opened = !h->dialog_open;
    if (opened) {
        keep_focus(h);
        h->dialog_open = true;
        h->held = MOVE_NONE;
        h->dialog_choice = HOME_DIALOG_NONE;
        d->GetElementById("dialog")->SetClass("is-open", true);
    }
    const auto show = [d](const char *id, bool shown) { d->GetElementById(id)->SetClass("is-shown", shown); };
    set_text(d, "dialog-title", dialog->title);
    set_text(d, "dialog-text", dialog->text);
    set_text(d, "dialog-message", dialog->message);
    set_text(d, "dialog-step", dialog->step);
    d->GetElementById("dialog-message")->SetClass("is-good", dialog->message_good);
    d->GetElementById("dialog")->SetClass("is-small", dialog->small);
    d->GetElementById("dialog")->SetClass("is-typing", dialog->has_field);
    show("dialog-text", !dialog->text.empty());
    show("dialog-message", !dialog->message.empty());
    show("dialog-progress", dialog->progress >= 0.0f);
    if (dialog->progress >= 0.0f)
        d->GetElementById("dialog-fill")
            ->SetProperty("width", Rml::CreateString("%.1f%%", static_cast<double>(dialog->progress) * 100.0));

    std::string rows;
    for (const HomeDialogRow &row : dialog->rows)
        rows += "<div class=\"dialog-row\"><span class=\"dialog-name\">" + Rml::StringUtilities::EncodeRml(row.name) +
                "</span><span class=\"dialog-value" + (row.good ? " is-good" : "") + "\">" +
                Rml::StringUtilities::EncodeRml(row.value) + "</span></div>";
    show("dialog-rows", !rows.empty());
    if (rows != h->dialog_rows) {
        h->dialog_rows = rows;
        d->GetElementById("dialog-rows")->SetInnerRML(rows);
    }

    /* The field keeps what is typed while the dialog asks for the same. */
    const bool secret_changed = !opened && h->dialog.has_field && dialog->has_field && dialog->secret != h->dialog.secret;
    const bool field_shown = dialog->has_field && (opened || !h->dialog.has_field || dialog->field != h->dialog.field || dialog->secret != h->dialog.secret);
    show("dialog-field-box", dialog->has_field);
    /* A password has a field of its own: changing the type of a shown field leaves it blank. */
    show("dialog-field", !dialog->secret);
    show("dialog-secret", dialog->secret);
    if (dialog->secret != h->dialog.secret)
        if (auto *other = rmlui_dynamic_cast<Rml::ElementFormControlInput *>(
                d->GetElementById(dialog->secret ? "dialog-field" : "dialog-secret")))
            other->SetValue("");
    bool same = !opened && dialog->buttons.size() == h->dialog.buttons.size();
    for (size_t i = 0; same && i < dialog->buttons.size(); i++)
        same =
            dialog->buttons[i].id == h->dialog.buttons[i].id && dialog->buttons[i].label == h->dialog.buttons[i].label;
    if (!same) {
        const bool new_dialog = opened || dialog->title != h->dialog.title;
        const int focus = new_dialog ? -1 : dialog_focus(h);
        const int focused_id = focus >= 0 ? h->dialog.buttons[static_cast<size_t>(focus)].id : HOME_DIALOG_NONE;
        Rml::Element *actions = dialog_buttons(h), *next = nullptr;
        int next_index = 0;
        while (actions->GetNumChildren() > 0)
            actions->RemoveChild(actions->GetChild(0));
        for (const HomeDialogButton &button : dialog->buttons) {
            Rml::ElementPtr item = d->CreateElement("div");
            item->SetClass("dialog-button", true);
            item->SetInnerRML("<div class=\"halo\"/><div class=\"fill\"/><span>" + Rml::StringUtilities::EncodeRml(button.label) +
                              "</span>");
            Rml::Element *added = actions->AppendChild(std::move(item));
            const int idx = actions->GetNumChildren() - 1;
            if (!next || (!new_dialog && button.id == focused_id) ||
                (new_dialog && idx == dialog->focus)) {
                next = added;
                next_index = idx;
            }
        }
        h->dialog_focused = next_index;
        if (next)
            next->Focus();
    }
    if (!dialog->has_field)
        forget_typed(h);
    else
        wipe_secret(h->dialog.field);
    h->dialog = *dialog;
    if (field_shown) {
        d->UpdateDocument();
        Rml::ElementFormControlInput *field = dialog_field(h);
        field->SetValue(dialog->field);
        field->Focus();
        /* The text can be selected only once it is laid out. Toggling show/hide keeps the caret at the end. */
        d->UpdateDocument();
        if (secret_changed) {
            const int end = std::numeric_limits<int>::max();
            field->SetSelectionRange(end, end);
        } else {
            field->Select();
        }
    }
}

std::string home_dialog_text(const LauncherHome *h) {
    const Rml::ElementFormControlInput *field = dialog_field(h);
    return field ? field->GetValue() : "";
}

int home_typing(const LauncherHome *h) {
    return dialog_field(h) ? h->dialog.typing : ZP_TYPING_NONE;
}

bool home_take_field_tap(LauncherHome *h) {
    const bool tapped = h->field_tapped;
    h->field_tapped = false;
    return tapped;
}

int home_take_dialog(LauncherHome *h) {
    const int choice = h->dialog_choice;
    h->dialog_choice = HOME_DIALOG_NONE;
    return choice;
}

HomeAction home_take_action(LauncherHome *h) {
    const HomeAction action = h->action;
    h->action = HOME_NONE;
    return action;
}

void home_reset_focus(LauncherHome *h) {
    h->held = MOVE_NONE;
    h->stick = MOVE_NONE;
    h->rstick = MOVE_NONE;
    if (h->dialog_open)
        return;
    if (h->screen == SCREEN_SETTINGS) {
        launcher_settings_refresh(h->settings);
        launcher_settings_keep_focus(h->settings);
        return;
    }
    if (h->screen == SCREEN_MODS) {
        launcher_mods_reload(h->mods, "");
        return;
    }
    h->menu_focus = "play";
    if (Rml::Element *play = h->document->GetElementById("play"))
        play->Focus();
}

/* The selected episode's next picture, in a shuffled order that brings each once a round. */
void cycle_art(LauncherHome *h, uint64_t now) {
    if (h->art_fade_end_ns) {
        if (now >= h->art_fade_end_ns)
            end_art_fade(h);
        return;
    }
    const bool listed = h->selected >= 0 && h->selected < static_cast<int>(h->episodes.size());
    HomeEpisode *episode = listed ? &h->episodes[static_cast<size_t>(h->selected)] : nullptr;
    if (!episode || episode->arts.size() < 2 || episode->art.empty() || episode->art != h->art_path ||
        h->art_paused || h->sizes > 0 || h->art_reading) {
        h->art_next_ns = 0;
        h->art_loading = false;
        return;
    }
    if (h->art_next_ns == 0) {
        h->art_next_ns = now + kArtHoldNs;
        return;
    }
    if (!h->art_loading && now + kArtReadAheadNs >= h->art_next_ns) {
        if (h->art_order_id != episode->id)
            h->art_order.clear();
        h->art_order_id = episode->id;
        std::erase_if(h->art_order, [episode](const std::string &p) {
            return p == episode->art ||
                   std::none_of(episode->arts.begin(), episode->arts.end(), [&p](const HomeArt &a) { return a.path == p; });
        });
        if (h->art_order.empty()) {
            for (const HomeArt &a : episode->arts)
                if (a.path != episode->art)
                    h->art_order.push_back(a.path);
            std::shuffle(h->art_order.begin(), h->art_order.end(), std::mt19937(static_cast<unsigned>(now)));
        }
        const std::string next = h->art_order.back();
        h->art_order.pop_back();
        for (const HomeArt &a : episode->arts)
            if (a.path == next)
                h->art_coming = a;
        ui_art_preload(next);
        h->art_loading = true;
    }
    if (!h->art_loading || now < h->art_next_ns || !ui_art_ready())
        return;
    h->art_loading = false;
    Rml::Element *shown = art_layer(h, h->art_layer), *other = art_layer(h, 1 - h->art_layer);
    if (!shown || !other)
        return;
    const HomeArt next = h->art_coming;
    const int other_layer = 1 - h->art_layer;
    const int number = ui_art_set(next.path, next.shift, next.keep);
    h->art_slot[other_layer] = number;
    other->SetProperty("decorator", Rml::CreateString("zohar-art(%d)", number));
    ui_art_keep(h->art_slot[0], h->art_slot[1]);
    /* Both layers crossfade together so the outgoing picture fades smoothly to 0 even in feathered edges. */
    shown->SetClass("is-instant", false);
    shown->SetClass("is-cycling", true);
    shown->SetClass("is-shown", false);
    other->SetClass("is-instant", false);
    other->SetClass("is-cycling", true);
    other->SetClass("is-shown", true);
    h->art_layer = 1 - h->art_layer;
    h->art_fade_end_ns = now + kArtFadeNs + 50000000ull;
    h->art_next_ns = h->art_fade_end_ns + kArtHoldNs;
    episode->art = next.path;
    episode->art_shift = next.shift;
    episode->art_keep = next.keep;
    h->art_path = next.path;
}

void home_pause_art(LauncherHome *h, bool paused) {
    h->art_paused = paused;
}

bool home_moving(const LauncherHome *h) {
    return h->held != MOVE_NONE || h->pressed || h->sizes > 0 || h->art_reading || h->art_trim > 0 ||
           h->art_fade_end_ns != 0 || h->art_instant ||
           (h->settings && launcher_settings_moving(h->settings)) ||
           (h->screen == SCREEN_MODS && launcher_mods_moving(h->mods)) || h->context->GetNextUpdateDelay() <= 0.0;
}

const ZrGpuStyledList *home_build(LauncherHome *h) {
    keep_focus(h);
    if (h->art_frames < 2)
        h->art_frames++;
    else if (h->art_instant) {
        h->art_instant = false;
        for (int layer = 0; layer < 2; layer++)
            if (Rml::Element *art = art_layer(h, layer))
                art->SetClass("is-instant", false);
    }
    const uint64_t now = zp_time_ns();
    /* Once the size settles the letters and textures of the other sizes are freed. The picture of the
     * main screen is first read again at the new size, on a thread of its own: the old size's texture
     * stays in use meanwhile, and the new one is made from the pixels read, so no frame waits for it. */
    if (h->sizes > 0 && now - h->resized_ns >= kSizeKeptNs) {
        h->sizes = 0;
        if (!h->art_path.empty()) {
            ui_art_preload(h->art_path);
            h->art_reading = true;
        } else {
            zui_trim(h->ui);
            ui_art_hold(false);
        }
    }
    if (h->art_trim > 0 && --h->art_trim == 1)
        zui_trim(h->ui);
    else if (h->art_trim == 0 && !h->art_reading)
        ui_art_drop();
    if (h->art_reading && ui_art_ready() && !home_resizing(h)) {
        h->art_reading = false;
        h->art_trim = 3;
        ui_art_hold(false);
        const HomeEpisode *episode = h->selected >= 0 && h->selected < static_cast<int>(h->episodes.size())
                                         ? &h->episodes[static_cast<size_t>(h->selected)]
                                         : nullptr;
        if (Rml::Element *art = art_layer(h, h->art_layer); art && episode && episode->art == h->art_path) {
            const int number = ui_art_set(episode->art, episode->art_shift, episode->art_keep);
            h->art_slot[h->art_layer] = number;
            art->SetProperty("decorator", Rml::CreateString("zohar-art(%d)", number));
            ui_art_keep(number, -1);
        }
    }
    cycle_art(h, now);
    if (h->held != MOVE_NONE && now >= h->repeat_ns)
        repeat_held(h, now);
    if (h->pressed && now >= h->pressed_until) {
        h->pressed->SetClass("is-pressed", false);
        h->pressed = nullptr;
    }
    if (h->screen == SCREEN_SETTINGS) {
        const bool captured = launcher_settings_capturing(h->settings);
        launcher_settings_update(h->settings, now);
        if (captured && !launcher_settings_capturing(h->settings)) {
            /* If a stick was bound and is still deflected right after capture, wait for release. */
            h->stick_waits = true;
            h->stick_waits_seen = false;
            h->stick_waits_until_ns = now + 200000000ull;
            h->rstick_waits = true;
            h->rstick_waits_seen = false;
            h->rstick_waits_until_ns = now + 200000000ull;
            h->stick = h->rstick = h->held = MOVE_NONE;
            h->drag = nullptr;
            h->dragging = false;
        }
    } else if (h->screen == SCREEN_MODS) {
        launcher_mods_update(h->mods, now);
    }
    return zui_build(h->ui);
}
