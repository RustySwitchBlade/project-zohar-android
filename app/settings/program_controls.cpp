/* The program's own controls. */
#include "program_controls.h"

#include "zohar/zlog.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <set>

namespace {

/* The sources are the platform's: F1, Escape, F5 to F9, F11 by scancode name. See the header for how to add one. */
const ProgramControlDef kProgramControls[] = {
    /* The combination beside F1, mirroring settings' rightshoulder&start for handhelds and controllers. */
    {"overlay", "key:F1 pad:leftshoulder&pad:back", PROGRAM_CONTROL_ALWAYS | PROGRAM_CONTROL_YIELDS},
    /* The combination beside the guide button, which the system or Steam may keep for itself. */
    {"settings", "key:Escape pad:guide pad:rightshoulder&pad:start", PROGRAM_CONTROL_ALWAYS | PROGRAM_CONTROL_YIELDS},
    {"window_mode", "key:F11", PROGRAM_CONTROL_ALWAYS},
    /* The speed keys of the tester tools: they act only while those are on. */
    {"pause", "key:F5", PROGRAM_CONTROL_ALWAYS},
    {"step", "key:F6", PROGRAM_CONTROL_ALWAYS},
    {"slower", "key:F7", PROGRAM_CONTROL_ALWAYS},
    {"faster", "key:F8", PROGRAM_CONTROL_ALWAYS},
    {"freecam", "key:F9", PROGRAM_CONTROL_ALWAYS},
    /* Not bound until the tester binds it: a bug note with the game's state, while the tester tools are on. It waits
     * while a text is typed. */
    {"bug_note", "", 0},
    /* Not bound until the player binds it: the next control profile. It waits while a text is typed. */
    {"next_profile", "", 0},
    /* The player's fast forward. The gamepad's defaults are the buttons that no control of the pad profile and no game
     * uses: the share button of the pads that have one and the touchpad click of the pads that have a touchpad. */
    {"fast_forward", "key:Tab pad:misc1 pad:touchpad", 0},
};
const int kProgramControlCount = static_cast<int>(sizeof(kProgramControls) / sizeof(kProgramControls[0]));

const int kAxisFull = 32767;
const int kPressTravel = 50; /* percent of an axis's travel that presses a source of a program control */

struct Entry {
    const ProgramControlDef *def = nullptr;
    ZcfgOption *option = nullptr;
    bool dirty = true;
    std::vector<ZiBinding> sources;
    std::vector<bool> down; /* by source: all its parts were held at the last event */
    bool active = false;    /* a handler took the press and has not been told of the release */
    ProgramControlHandler handler = nullptr;
    void *user = nullptr;
};

struct Pad {
    std::set<int> buttons;
    int axes[6] = {};
};

}  // namespace

struct ProgramControls {
    std::vector<std::unique_ptr<Entry>> entries;
    std::set<int> keys, mouse;
    std::map<int, Pad> pads;
    ProgramControlYield yield = nullptr;
    void *yield_user = nullptr;
};

namespace {

void changed(void *user) {
    static_cast<Entry *>(user)->dirty = true;
}

void refresh(Entry &e) {
    if (!e.dirty)
        return;
    e.dirty = false;
    e.sources = program_sources_parse(zcfg_get_string(e.option));
    e.down.assign(e.sources.size(), false);
}

/* Whether one source is held, on a gamepad when pad is given. */
bool held(const ProgramControls &pc, int source, int code, const Pad *pad) {
    switch (source) {
    case ZI_SOURCE_KEY: return !pad && pc.keys.count(code);
    case ZI_SOURCE_MOUSE_BUTTON: return !pad && pc.mouse.count(code);
    case ZI_SOURCE_PAD_BUTTON: return pad && pad->buttons.count(code);
    case ZI_SOURCE_PAD_AXIS_PLUS: return pad && code >= 0 && code < 6 && pad->axes[code] * 100 >= kPressTravel * kAxisFull;
    case ZI_SOURCE_PAD_AXIS_MINUS: return pad && code >= 0 && code < 6 && -pad->axes[code] * 100 >= kPressTravel * kAxisFull;
    default: return false; /* a wheel is a moment, not a state */
    }
}

bool pad_source(int source) {
    return source == ZI_SOURCE_PAD_BUTTON || source == ZI_SOURCE_PAD_AXIS_PLUS || source == ZI_SOURCE_PAD_AXIS_MINUS;
}

/* Whether a press completes a combination of two gamepad buttons and nothing else on that gamepad is held: the
 * button held first was down before, so the game has not been given the other one, and a longer combination of
 * the game's own (its soft reset) stays the game's. */
bool completes_alone(const ProgramControls &pc, const ZiBinding &b, const ZpEvent &event) {
    const auto pad = pc.pads.find(event.a);
    return event.type == ZP_EVENT_GAMEPAD_BUTTON && b.source == ZI_SOURCE_PAD_BUTTON && event.b == b.code &&
           pad != pc.pads.end() && pad->second.buttons.size() == 2 &&
           !held(pc, ZI_SOURCE_PAD_AXIS_PLUS, 4, &pad->second) && !held(pc, ZI_SOURCE_PAD_AXIS_PLUS, 5, &pad->second);
}

/* The gamepad that holds the whole source (both parts on the same one), or -2 when none does, -1 for the keyboard
 * and mouse. */
int holder(const ProgramControls &pc, const ZiBinding &b) {
    if (!pad_source(b.source))
        return held(pc, b.source, b.code, nullptr) && (!b.source2 || held(pc, b.source2, b.code2, nullptr)) ? -1 : -2;
    for (const auto &p : pc.pads) {
        if (held(pc, b.source, b.code, &p.second) && (!b.source2 || held(pc, b.source2, b.code2, &p.second)))
            return p.first;
    }
    return -2;
}

}  // namespace

const ProgramControlDef *program_control_defs(int *count) {
    if (count)
        *count = kProgramControlCount;
    return kProgramControls;
}

int program_control_index(const std::string &name) {
    for (int i = 0; i < kProgramControlCount; i++) {
        if (name == kProgramControls[i].name)
            return i;
    }
    return -1;
}

std::string program_sources_format(const std::vector<ZiBinding> &sources) {
    std::string text;
    for (const ZiBinding &b : sources) {
        char buffer[96];
        zi_source_format(&b, buffer, sizeof(buffer));
        text += (text.empty() ? "" : " ") + std::string(buffer);
    }
    return text;
}

std::vector<ZiBinding> program_sources_parse(const std::string &text) {
    std::vector<ZiBinding> out;
    size_t at = 0;
    while (at < text.size()) {
        size_t space = text.find_first_of(" \t", at);
        std::string token = text.substr(at, space == std::string::npos ? std::string::npos : space - at);
        at = space == std::string::npos ? text.size() : space + 1;
        if (token.empty())
            continue;
        ZiBinding b = {};
        if (zi_source_parse(token.c_str(), &b) == Z_OK && b.mode == ZI_MODE_HELD)
            out.push_back(b);
    }
    return out;
}

ProgramControls *program_controls_create(const std::vector<ZcfgOption *> &options) {
    ProgramControls *pc = new ProgramControls();
    for (int i = 0; i < kProgramControlCount && i < static_cast<int>(options.size()); i++) {
        auto e = std::make_unique<Entry>();
        e->def = &kProgramControls[i];
        e->option = options[static_cast<size_t>(i)];
        zcfg_on_change(e->option, changed, e.get());
        pc->entries.push_back(std::move(e));
    }
    return pc;
}

void program_controls_destroy(ProgramControls *pc) {
    /* The options keep the entries' addresses in their change callbacks: the runtime lives as long as the registry. */
    (void)pc;
}

void program_controls_on(ProgramControls *pc, const char *name, ProgramControlHandler handler, void *user) {
    for (auto &e : pc->entries) {
        if (!std::strcmp(e->def->name, name)) {
            e->handler = handler;
            e->user = user;
            return;
        }
    }
}

bool program_controls_trigger(ProgramControls *pc, const char *name, bool down) {
    for (auto &e : pc->entries) {
        if (!std::strcmp(e->def->name, name))
            return e->handler && e->handler(e->user, down);
    }
    return false;
}

void program_controls_set_yield(ProgramControls *pc, ProgramControlYield yield, void *user) {
    pc->yield = yield;
    pc->yield_user = user;
}

bool program_controls_event(ProgramControls *pc, const ZpEvent *event, bool overlay_used) {
    int wheel = -1; /* the direction of a wheel turn, a press that is over as soon as it is made */
    bool press_event = false;
    switch (event->type) {
    case ZP_EVENT_KEY_DOWN:
        pc->keys.insert(event->a);
        press_event = !event->b;
        break;
    case ZP_EVENT_KEY_UP: pc->keys.erase(event->a); break;
    case ZP_EVENT_MOUSE_BUTTON:
        if (event->b) {
            pc->mouse.insert(event->a);
            press_event = true;
        } else {
            pc->mouse.erase(event->a);
        }
        break;
    case ZP_EVENT_MOUSE_WHEEL:
        if (event->y != 0.0f && std::abs(event->y) >= std::abs(event->x))
            wheel = event->y > 0.0f ? ZI_WHEEL_UP : ZI_WHEEL_DOWN;
        else if (event->x != 0.0f)
            wheel = event->x > 0.0f ? ZI_WHEEL_RIGHT : ZI_WHEEL_LEFT;
        press_event = wheel >= 0;
        break;
    case ZP_EVENT_GAMEPAD_ADDED: pc->pads[event->a] = Pad(); break;
    case ZP_EVENT_GAMEPAD_REMOVED: pc->pads.erase(event->a); break;
    case ZP_EVENT_GAMEPAD_BUTTON: {
        Pad &pad = pc->pads[event->a];
        if (event->c) {
            pad.buttons.insert(event->b);
            press_event = true;
        } else {
            pad.buttons.erase(event->b);
        }
        break;
    }
    case ZP_EVENT_GAMEPAD_AXIS: {
        Pad &pad = pc->pads[event->a];
        if (event->b >= 0 && event->b < 6) {
            pad.axes[event->b] = event->c;
            press_event = true; /* it is one only if it crosses the travel: the sources' states decide */
        }
        break;
    }
    case ZP_EVENT_FOCUS_LOST:
        /* What was released while another window had the focus never says so, except gamepad
         * controls when background gamepad events are enabled. */
        pc->keys.clear();
        pc->mouse.clear();
        if (!zp_gamepad_background_events()) {
            for (auto &p : pc->pads) {
                p.second.buttons.clear();
                std::memset(p.second.axes, 0, sizeof(p.second.axes));
            }
        }
        break;
    default: return false;
    }
    /* The sources that have just become held. */
    struct Candidate {
        Entry *entry;
        int specificity;
        int device;
    };
    std::vector<Candidate> found;
    for (auto &e : pc->entries) {
        refresh(*e);
        for (size_t i = 0; i < e->sources.size(); i++) {
            const ZiBinding &b = e->sources[i];
            bool now;
            int device = -1;
            if (wheel >= 0 && b.source == ZI_SOURCE_MOUSE_WHEEL) {
                now = b.code == wheel && (!b.source2 || held(*pc, b.source2, b.code2, nullptr));
            } else {
                device = holder(*pc, b);
                now = device != -2;
            }
            const bool suppressed = overlay_used && !(e->def->flags & PROGRAM_CONTROL_ALWAYS);
            bool was = e->down[i];
            if (b.source != ZI_SOURCE_MOUSE_WHEEL && (!suppressed || !now))
                e->down[i] = now;
            if (suppressed)
                continue;
            if (now && !was && press_event && (e->def->flags & PROGRAM_CONTROL_YIELDS) && device >= 0 && b.source2 &&
                b.source2 == ZI_SOURCE_PAD_BUTTON && !completes_alone(*pc, b, *event))
                continue;
            if (now && !was && press_event)
                found.push_back({e.get(), 1 + (b.source2 ? 1 : 0), device});
        }
    }
    bool used = false;
    int best = 0;
    for (const Candidate &c : found)
        best = std::max(best, c.specificity);
    for (const Candidate &c : found) {
        Entry &e = *c.entry;
        if (c.specificity < best || !e.handler)
            continue;
        if (overlay_used && !(e.def->flags & PROGRAM_CONTROL_ALWAYS))
            continue;
        if ((e.def->flags & PROGRAM_CONTROL_YIELDS) && c.specificity == 1 && pc->yield && c.device >= 0 && event->type == ZP_EVENT_GAMEPAD_BUTTON) {
            ZiBinding pressed = {};
            pressed.source = ZI_SOURCE_PAD_BUTTON;
            pressed.code = static_cast<uint16_t>(event->b);
            if (pc->yield(pc->yield_user, event->a, pressed))
                continue;
        }
        if (e.handler(e.user, true)) {
            used = true;
            e.active = true;
        }
    }
    /* A control that was taken is let go when none of its sources is held any more. */
    for (auto &e : pc->entries) {
        if (!e->active)
            continue;
        bool any = false;
        for (bool d : e->down)
            any |= d;
        if (!any) {
            e->active = false;
            if (e->handler)
                e->handler(e->user, false);
        }
    }
    return used && press_event;
}
