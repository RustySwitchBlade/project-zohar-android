/* The input options and the remapping operations. */
#include "input_options.h"

#include "program_controls.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zstr.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <set>

namespace {

/* A text of the interface strings (zstr.h) with its values filled in. */
std::string text(const char *key, std::initializer_list<std::string> args = {}) {
    std::vector<const char *> pointers;
    for (const std::string &a : args)
        pointers.push_back(a.c_str());
    char out[512];
    zstr_format(out, sizeof(out), key, pointers.data(), static_cast<int>(pointers.size()));
    return out;
}

const char *const kKeyboardPads[] = {"pad1", "pad2", "none"};
const char *const kButtonSymbols[INPUT_SYMBOLS_COUNT] = {"auto", "original", "xbox"};
const uint8_t kControlCircle = 13;
const uint8_t kControlCross = 14;
static_assert((1u << kControlCircle) == ZI_CIRCLE && (1u << kControlCross) == ZI_CROSS,
              "kControlCircle and kControlCross must match ZI_CIRCLE and ZI_CROSS");
const char kSchemePrefix[] = "input.profiles.";
const char kLegacyPrefix[] = "input.profile.";
const size_t kMaxNameBytes = 48;
/* The defaults of the fast forward's older settings: only a value that differs from them was a choice. */
const char kLegacyFastForwardKey[] = "key:Tab";
const char kLegacyFastForwardPad[] = "pad:misc1 pad:touchpad";
/* The start of the interface strings that describe the default profile's options in the settings file. */
const char kDescribedProfile[] = "settings.input.profiles.";

/* The tuning options of a gamepad profile: their names in the settings file, default, and range. */
struct TuningSpec {
    const char *name;
    int def, min, max;
};
const TuningSpec kTuning[INPUT_TUNING_COUNT] = {
    {"dead_zone", 0, 0, 90},       {"threshold", 50, 1, 100},     {"sensitivity", 100, 10, 400},
    {"invert_left_x", 0, 0, 1},    {"invert_left_y", 0, 0, 1},    {"invert_right_x", 0, 0, 1},
    {"invert_right_y", 0, 0, 1},   {"swap_sticks", 0, 0, 1},      {"round_left", 0, 0, 1},
    {"round_right", 0, 0, 1},
};
/* What the older single set of device profiles had. */
const int kLegacyTuning = 3;

bool is_keyboard_source(int source) {
    return source == ZI_SOURCE_KEY || source == ZI_SOURCE_MOUSE_BUTTON || source == ZI_SOURCE_MOUSE_WHEEL;
}

bool is_model(const std::string &id) {
    return id != ZI_PROFILE_KEYBOARD && id != ZI_PROFILE_GAMEPAD;
}

/* An id becomes one bare segment of a settings key. */
bool valid_id(const std::string &id) {
    if (id.empty() || id.size() > 31)
        return false;
    for (char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    }
    return true;
}

std::string default_text(bool keyboard) {
    ZiBinding b[ZI_MAX_BINDINGS];
    int count = zi_profile_defaults(keyboard, b, ZI_MAX_BINDINGS, nullptr);
    std::string text(zi_bindings_format(b, count, nullptr, 0) + 1, '\0');
    zi_bindings_format(b, count, text.data(), text.size());
    text.pop_back();
    return text;
}

std::string format(const std::vector<ZiBinding> &b) {
    std::string text(zi_bindings_format(b.data(), static_cast<int>(b.size()), nullptr, 0) + 1, '\0');
    zi_bindings_format(b.data(), static_cast<int>(b.size()), text.data(), text.size());
    text.pop_back();
    return text;
}

bool same_source(const ZiBinding &a, const ZiBinding &b) {
    return a.source == b.source && a.code == b.code && a.source2 == b.source2 && a.code2 == b.code2;
}

/* The options of a device profile. base is the settings key up to the field, fields how many tuning options. */
InputProfileOptions *make_profile(InputOptions *o, const std::string &id, const std::string &base, int fields,
                                  const char *description_prefix) {
    ZcfgRegistry *r = o->registry;
    auto p = std::make_unique<InputProfileOptions>();
    p->id = id;
    ZcfgMeta now = {nullptr, ZCFG_APPLY_NOW};
    /* Without a prefix the options have no description: the saved file then lists them only while they differ
     * from their defaults, so that a profile the player made takes the lines it needs and no more. */
    auto describe = [&](const char *field) -> const char * {
        static thread_local std::string key;
        if (!description_prefix)
            return nullptr;
        key = std::string(description_prefix) + field;
        return key.c_str();
    };
    if (id == ZI_PROFILE_KEYBOARD) {
        now.description_key = describe("keyboard.bindings");
        p->bindings = zcfg_register_string(r, (base + "bindings").c_str(), default_text(true).c_str(), &now);
    } else if (id == ZI_PROFILE_GAMEPAD) {
        now.description_key = describe("gamepad.bindings");
        p->bindings = zcfg_register_string(r, (base + "bindings").c_str(), default_text(false).c_str(), &now);
        for (int i = 0; i < fields; i++) {
            now.description_key = describe((std::string("gamepad.") + kTuning[i].name).c_str());
            p->tuning[i] = zcfg_register_int(r, (base + kTuning[i].name).c_str(), kTuning[i].def, kTuning[i].min,
                                             kTuning[i].max, &now);
        }
    } else {
        now.description_key = describe("model.name");
        p->name = zcfg_register_string(r, (base + "name").c_str(), "", &now);
        now.description_key = describe("model.bindings");
        p->bindings = zcfg_register_string(r, (base + "bindings").c_str(), "", &now);
        for (int i = 0; i < fields; i++) {
            now.description_key = describe((std::string("model.") + kTuning[i].name).c_str());
            p->tuning[i] =
                zcfg_register_int(r, (base + kTuning[i].name).c_str(), -1, -1, kTuning[i].max, &now);
        }
    }
    return p.release();
}

InputScheme *find_scheme_in(InputOptions *o, const std::string &id) {
    for (auto &s : o->schemes) {
        if (s->id == id)
            return s.get();
    }
    return nullptr;
}

InputProfileOptions *find_profile_in(InputScheme *s, const std::string &id) {
    for (auto &p : s->profiles) {
        if (p->id == id)
            return p.get();
    }
    return nullptr;
}

InputProfileOptions *register_profile(InputOptions *o, InputScheme *s, const std::string &id) {
    if (InputProfileOptions *p = find_profile_in(s, id))
        return p;
    if (!valid_id(id))
        return nullptr;
    std::string base = kSchemePrefix + s->id + "." + (is_model(id) ? "model." + id : id) + ".";
    /* The default profile carries the descriptions the file shows; the player's own profiles are written plainly. */
    const char *described = s->id == INPUT_SCHEME_DEFAULT ? kDescribedProfile : nullptr;
    s->profiles.emplace_back(make_profile(o, id, base, INPUT_TUNING_COUNT, described));
    return s->profiles.back().get();
}

InputScheme *register_scheme(InputOptions *o, const std::string &id) {
    if (InputScheme *s = find_scheme_in(o, id))
        return s;
    if (!valid_id(id))
        return nullptr;
    auto s = std::make_unique<InputScheme>();
    s->id = id;
    const bool plain = id != INPUT_SCHEME_DEFAULT;
    ZcfgMeta now = {plain ? nullptr : "settings.input.profiles.name", ZCFG_APPLY_NOW};
    std::string base = kSchemePrefix + id + ".";
    s->name = zcfg_register_string(o->registry, (base + "name").c_str(), "", &now);
    now.description_key = plain ? nullptr : "settings.input.profiles.turbo_frames";
    s->turbo_frames = zcfg_register_int(o->registry, (base + "turbo_frames").c_str(), 2, 1, 60, &now);
    o->schemes.push_back(std::move(s));
    InputScheme *added = o->schemes.back().get();
    register_profile(o, added, ZI_PROFILE_KEYBOARD);
    register_profile(o, added, ZI_PROFILE_GAMEPAD);
    return added;
}

/* The older single set: input.profile.ID.FIELD. */
InputProfileOptions *register_legacy(InputOptions *o, const std::string &id) {
    for (auto &p : o->legacy) {
        if (p->id == id)
            return p.get();
    }
    if (!valid_id(id))
        return nullptr;
    std::string base = kLegacyPrefix + id + ".";
    o->legacy.emplace_back(make_profile(o, id, base, kLegacyTuning, nullptr));
    return o->legacy.back().get();
}

/* Keys of a settings file under input.: the schemes with their models, and the older single set. */
void file_key(void *user, const char *key) {
    InputOptions *o = static_cast<InputOptions *>(user);
    if (!std::strncmp(key, kSchemePrefix, std::strlen(kSchemePrefix))) {
        std::string rest = key + std::strlen(kSchemePrefix);
        size_t dot = rest.find('.');
        if (dot == std::string::npos)
            return;
        InputScheme *s = register_scheme(o, rest.substr(0, dot));
        rest.erase(0, dot + 1);
        if (s && rest.compare(0, 6, "model.") == 0) {
            size_t end = rest.find('.', 6);
            if (end != std::string::npos)
                register_profile(o, s, rest.substr(6, end - 6));
        }
    } else if (!std::strncmp(key, kLegacyPrefix, std::strlen(kLegacyPrefix))) {
        std::string rest = key + std::strlen(kLegacyPrefix);
        size_t dot = rest.find('.');
        if (dot != std::string::npos)
            register_legacy(o, rest.substr(0, dot));
    }
}

} // namespace

void input_register_options(ZcfgRegistry *r, const char *settings_path, InputOptions *o,
                            const std::vector<InputGame> &games) {
    o->registry = r;
    ZcfgMeta now = {nullptr, ZCFG_APPLY_NOW};
    now.description_key = "settings.input.keyboard.pad";
    o->keyboard_pad = zcfg_register_enum(r, "input.keyboard.pad", 0, kKeyboardPads, 3, &now);
    now.description_key = "settings.input.pad1.gamepad";
    o->pad_gamepad[0] = zcfg_register_string(r, "input.pad1.gamepad", "auto", &now);
    now.description_key = "settings.input.pad2.gamepad";
    o->pad_gamepad[1] = zcfg_register_string(r, "input.pad2.gamepad", "auto", &now);
    now.description_key = "settings.input.button_symbols";
    o->button_symbols =
        zcfg_register_enum(r, "input.button_symbols", INPUT_SYMBOLS_AUTO, kButtonSymbols, INPUT_SYMBOLS_COUNT, &now);
    now.description_key = "settings.input.swap_confirm";
    o->swap_confirm = zcfg_register_bool(r, "input.swap_confirm", false, &now);
    now.description_key = "settings.input.launcher_swap_confirm";
    o->launcher_swap_confirm = zcfg_register_bool(r, "input.launcher_swap_confirm", false, &now);
    now.description_key = "settings.input.background_gamepad";
    o->background_gamepad = zcfg_register_bool(r, "input.background_gamepad", false, &now);
    now.description_key = "settings.input.active_profile";
    o->active = zcfg_register_string(r, "input.active_profile", INPUT_SCHEME_DEFAULT, &now);
    o->games = games;
    for (const InputGame &game : games) {
        now.description_key = "settings.input.game.profile";
        o->game_scheme.push_back(zcfg_register_string(r, ("input.game." + game.id + ".profile").c_str(), "", &now));
    }
    int count = 0;
    const ProgramControlDef *defs = program_control_defs(&count);
    for (int i = 0; i < count; i++) {
        std::string description = std::string("settings.input.program.") + defs[i].name;
        now.description_key = description.c_str();
        o->program.push_back(
            zcfg_register_string(r, (std::string("input.program.") + defs[i].name).c_str(), defs[i].defaults, &now));
    }
    /* The fast forward's own key and button settings of an earlier version: moved into its program control. */
    o->legacy_fast_forward[0] = zcfg_register_string(r, "input.fast_forward.key", kLegacyFastForwardKey, nullptr);
    o->legacy_fast_forward[1] = zcfg_register_string(r, "input.fast_forward.pad", kLegacyFastForwardPad, nullptr);
    register_scheme(o, INPUT_SCHEME_DEFAULT);
    if (settings_path && settings_path[0])
        zcfg_file_keys(settings_path, "input.", file_key, o);
}

InputProfileOptions *input_profile_options(InputOptions *o, const std::string &id) {
    return register_profile(o, o->schemes.front().get(), id);
}

InputProfileOptions *input_scheme_profile_options(InputOptions *o, const std::string &scheme, const std::string &id) {
    InputScheme *s = register_scheme(o, scheme);
    return s ? register_profile(o, s, id) : nullptr;
}

struct InputRuntime {
    InputOptions *options = nullptr;
    int log = 0;
    bool stopped = false;
    std::string save_path;
    int last_save = Z_ERROR_NOT_FOUND;
    bool migrated = false;
    std::string game; /* the game that runs, "" in the launcher */
    std::string edit; /* the scheme the screen edits, "" for the one in effect */
    struct Hook {
        InputRuntime *rt;
        std::string scheme;
        std::string id; /* "" for the scheme's own options */
    };
    std::vector<std::unique_ptr<Hook>> hooks;
    std::set<std::string> hooked;
    std::set<std::string> applied_models; /* the models the input module holds a profile of */
    bool capturing = false;
    bool capture_program = false;
    std::string capture_id; /* a device profile, or a program control's name */
    int capture_control = 0;
    bool capture_replace = false;
    bool capture_either = false; /* a source of any device, in place of those of its kind of device */
    uint64_t capture_deadline = 0;
    bool pending_valid = false;
    InputPending pending;
};

namespace {

InputScheme *find_scheme(InputRuntime *rt, const std::string &id) {
    return find_scheme_in(rt->options, id);
}

/* Whether a scheme exists: the default always does, another while it has a name. */
bool scheme_exists(InputRuntime *rt, const std::string &id) {
    if (id == INPUT_SCHEME_DEFAULT)
        return true;
    InputScheme *s = find_scheme(rt, id);
    return s && zcfg_get_string(s->name)[0];
}

/* The scheme in effect: the game's choice, else the one for all games, else the default. */
std::string active_id(InputRuntime *rt) {
    InputOptions *o = rt->options;
    for (size_t i = 0; i < o->games.size(); i++) {
        if (o->games[i].id == rt->game) {
            std::string choice = zcfg_get_string(o->game_scheme[i]);
            if (!choice.empty() && scheme_exists(rt, choice))
                return choice;
        }
    }
    std::string global = zcfg_get_string(o->active);
    return scheme_exists(rt, global) ? global : INPUT_SCHEME_DEFAULT;
}

std::string edit_id(InputRuntime *rt) {
    return !rt->edit.empty() && scheme_exists(rt, rt->edit) ? rt->edit : active_id(rt);
}

InputScheme *edited(InputRuntime *rt) {
    return find_scheme(rt, edit_id(rt));
}

/* The bindings of a text, with those of the wrong kind of device for the profile left out. */
std::vector<ZiBinding> parse(InputRuntime *rt, const std::string &id, const char *text) {
    std::vector<ZiBinding> b(ZI_MAX_BINDINGS);
    int skipped = 0;
    b.resize(static_cast<size_t>(zi_bindings_parse(text, b.data(), ZI_MAX_BINDINGS, &skipped)));
    bool keyboard = id == ZI_PROFILE_KEYBOARD;
    size_t before = b.size();
    b.erase(std::remove_if(b.begin(), b.end(),
                           [&](const ZiBinding &x) { return is_keyboard_source(x.source) != keyboard; }),
            b.end());
    skipped += static_cast<int>(before - b.size());
    if (skipped)
        zlog_write(rt->log, ZLOG_WARN, "the bindings of the %s profile have %d entries that are not understood",
                   id.c_str(), skipped);
    return b;
}

std::vector<ZiBinding> effective_bindings(InputRuntime *rt, InputScheme *s, const std::string &id) {
    InputProfileOptions *p = find_profile_in(s, id);
    if (!p)
        p = find_profile_in(s, ZI_PROFILE_GAMEPAD);
    const char *bindings = zcfg_get_string(p->bindings);
    if (is_model(p->id)) {
        if (!std::strcmp(bindings, INPUT_NO_BINDINGS))
            return {};
        if (!bindings[0])
            return effective_bindings(rt, s, ZI_PROFILE_GAMEPAD);
    }
    return parse(rt, p->id, bindings);
}

std::vector<ZiBinding> effective_bindings(InputRuntime *rt, const std::string &id) {
    return effective_bindings(rt, edited(rt), id);
}

/* A tuning value in effect for a profile of a scheme. */
int tuning_value(InputScheme *s, const std::string &id, int field) {
    InputProfileOptions *gamepad = find_profile_in(s, ZI_PROFILE_GAMEPAD);
    int value = zcfg_get_int(gamepad->tuning[field]);
    InputProfileOptions *p = is_model(id) ? find_profile_in(s, id) : nullptr;
    if (p && zcfg_get_int(p->tuning[field]) >= kTuning[field].min)
        value = zcfg_get_int(p->tuning[field]);
    return value;
}

ZiTuning effective_tuning(InputScheme *s, const std::string &id) {
    ZiTuning t = {};
    zi_profile_defaults(id == ZI_PROFILE_KEYBOARD, nullptr, 0, &t);
    t.turbo_frames = static_cast<uint8_t>(zcfg_get_int(s->turbo_frames));
    if (id == ZI_PROFILE_KEYBOARD)
        return t;
    auto value = [&](int field) { return tuning_value(s, id, field); };
    t.dead_zone = static_cast<uint8_t>(value(INPUT_DEAD_ZONE));
    t.threshold = static_cast<uint8_t>(value(INPUT_THRESHOLD));
    t.stick_sensitivity = static_cast<uint16_t>(value(INPUT_SENSITIVITY));
    t.invert = static_cast<uint8_t>((value(INPUT_INVERT_RIGHT_X) ? ZI_INVERT_RIGHT_X : 0) |
                                    (value(INPUT_INVERT_RIGHT_Y) ? ZI_INVERT_RIGHT_Y : 0) |
                                    (value(INPUT_INVERT_LEFT_X) ? ZI_INVERT_LEFT_X : 0) |
                                    (value(INPUT_INVERT_LEFT_Y) ? ZI_INVERT_LEFT_Y : 0));
    t.swap_sticks = static_cast<uint8_t>(value(INPUT_SWAP_STICKS));
    t.round_sticks = static_cast<uint8_t>((value(INPUT_ROUND_LEFT) ? ZI_ROUND_LEFT : 0) |
                                          (value(INPUT_ROUND_RIGHT) ? ZI_ROUND_RIGHT : 0));
    return t;
}

bool own(const InputProfileOptions *p) {
    if (!is_model(p->id))
        return true;
    if (!zcfg_is_default(p->bindings))
        return true;
    for (ZcfgOption *t : p->tuning) {
        if (t && !zcfg_is_default(t))
            return true;
    }
    return false;
}

void apply_profile(InputRuntime *rt, InputScheme *s, InputProfileOptions *p) {
    if (is_model(p->id) && !own(p)) {
        zi_profile_remove(p->id.c_str());
        rt->applied_models.erase(p->id);
        return;
    }
    std::vector<ZiBinding> b = effective_bindings(rt, s, p->id);
    if (rt->options->swap_confirm && zcfg_get_bool(rt->options->swap_confirm)) {
        for (ZiBinding &x : b) {
            if (x.control == kControlCross)
                x.control = kControlCircle;
            else if (x.control == kControlCircle)
                x.control = kControlCross;
        }
    }
    ZiTuning t = effective_tuning(s, p->id);
    int result = zi_profile_set(p->id.c_str(), b.data(), static_cast<int>(b.size()), &t);
    if (result != Z_OK)
        zlog_write(rt->log, ZLOG_WARN, "the %s profile cannot be applied (%d)", p->id.c_str(), result);
    else if (is_model(p->id))
        rt->applied_models.insert(p->id);
}

void profile_changed(void *user);

void follow(InputRuntime *rt, InputScheme *s, InputProfileOptions *p) {
    std::string key = s->id + "/" + (p ? p->id : "");
    if (rt->hooked.count(key))
        return;
    rt->hooked.insert(key);
    rt->hooks.push_back(std::make_unique<InputRuntime::Hook>(InputRuntime::Hook{rt, s->id, p ? p->id : ""}));
    InputRuntime::Hook *hook = rt->hooks.back().get();
    if (!p) {
        zcfg_on_change(s->turbo_frames, profile_changed, hook);
        return;
    }
    zcfg_on_change(p->bindings, profile_changed, hook);
    for (ZcfgOption *o : p->tuning) {
        if (o)
            zcfg_on_change(o, profile_changed, hook);
    }
}

/* Gives the input module the device profiles of the scheme in effect, and takes away the models'
 * profiles of the one before. */
void apply_scheme(InputRuntime *rt) {
    zi_set_swap_confirm(rt->options->swap_confirm && zcfg_get_bool(rt->options->swap_confirm));
    InputScheme *s = find_scheme(rt, active_id(rt));
    follow(rt, s, nullptr);
    std::set<std::string> before = rt->applied_models;
    rt->applied_models.clear();
    for (size_t i = 0; i < s->profiles.size(); i++) {
        follow(rt, s, s->profiles[i].get());
        apply_profile(rt, s, s->profiles[i].get());
    }
    for (const std::string &model : before) {
        if (!rt->applied_models.count(model))
            zi_profile_remove(model.c_str());
    }
}

void profile_changed(void *user) {
    InputRuntime::Hook *hook = static_cast<InputRuntime::Hook *>(user);
    InputRuntime *rt = hook->rt;
    if (rt->stopped || hook->scheme != active_id(rt))
        return;
    InputScheme *s = find_scheme(rt, hook->scheme);
    if (hook->id.empty()) {
        apply_scheme(rt);
        return;
    }
    InputProfileOptions *p = find_profile_in(s, hook->id);
    if (!p)
        return;
    apply_profile(rt, s, p);
    /* The models take what they do not set from the gamepad profile. */
    if (p->id == ZI_PROFILE_GAMEPAD) {
        for (auto &other : s->profiles) {
            if (is_model(other->id))
                apply_profile(rt, s, other.get());
        }
    }
}

void scheme_changed(void *user) {
    InputRuntime *rt = static_cast<InputRuntime *>(user);
    if (!rt->stopped)
        apply_scheme(rt);
}

void ports_changed(void *user) {
    InputRuntime *rt = static_cast<InputRuntime *>(user);
    if (rt->stopped)
        return;
    int keyboard = zcfg_get_int(rt->options->keyboard_pad);
    zi_keyboard_set_port(keyboard < ZI_PORTS ? keyboard : -1);
    for (int i = 0; i < ZI_PORTS; i++) {
        const char *rule = zcfg_get_string(rt->options->pad_gamepad[i]);
        zi_port_set_gamepad(i, rule[0] ? rule : "auto");
    }
}

void symbols_changed(void *user) {
    InputRuntime *rt = static_cast<InputRuntime *>(user);
    if (rt->stopped)
        return;
    static const int kSets[INPUT_SYMBOLS_COUNT] = {ZI_SYMBOLS_AUTO, ZI_SYMBOLS_ORIGINAL, ZI_SYMBOLS_XBOX};
    int choice = zcfg_get_int(rt->options->button_symbols);
    zi_set_button_symbols(kSets[choice >= 0 && choice < INPUT_SYMBOLS_COUNT ? choice : INPUT_SYMBOLS_AUTO]);
}

void save(InputRuntime *rt) {
    if (!rt->save_path.empty())
        rt->last_save = zcfg_save(rt->options->registry, rt->save_path.c_str());
}

/* The options of a profile of the scheme being edited, a model's registered and given its name first.
 * Every change of a profile is a setter call of the main thread, so a model registered here during
 * play is registered on the main thread, as zcfg.h asks: the game threads only read options
 * through pointers they already hold. */
InputProfileOptions *editable(InputRuntime *rt, const std::string &id) {
    InputScheme *s = edited(rt);
    InputProfileOptions *p = register_profile(rt->options, s, id);
    if (!p)
        return nullptr;
    follow(rt, s, nullptr);
    follow(rt, s, p);
    if (p->name && !zcfg_get_string(p->name)[0]) {
        ZiDeviceInfo pads[16];
        int count = std::min(zi_gamepad_list(pads, 16), 16);
        for (int i = 0; i < count; i++) {
            char name[128];
            if (id == pads[i].model && zp_gamepad_name(pads[i].device, name, sizeof(name)) == Z_OK) {
                zcfg_set_string(p->name, name);
                break;
            }
        }
    }
    return p;
}

int write_bindings(InputRuntime *rt, const std::string &id, const std::vector<ZiBinding> &b) {
    InputProfileOptions *p = editable(rt, id);
    if (!p)
        return Z_ERROR_INVALID_ARGUMENT;
    std::string text = format(b);
    if (text.empty() && is_model(id))
        text = INPUT_NO_BINDINGS;
    int result = zcfg_set_string(p->bindings, text.c_str());
    save(rt);
    return result;
}

/* Every option of a scheme that holds a player's choice, but not the name. */
std::vector<ZcfgOption *> scheme_options(InputScheme *s, bool with_names) {
    std::vector<ZcfgOption *> out = {s->turbo_frames};
    for (auto &p : s->profiles) {
        out.push_back(p->bindings);
        for (ZcfgOption *t : p->tuning) {
            if (t)
                out.push_back(t);
        }
        if (with_names && p->name)
            out.push_back(p->name);
    }
    return out;
}

void copy_value(ZcfgOption *to, ZcfgOption *from) {
    if (zcfg_type(from) == ZCFG_STRING)
        zcfg_set_string(to, zcfg_get_string(from));
    else
        zcfg_set_int(to, zcfg_get_int(from));
}

/* One model's options are written to the settings file only when they differ from the defaults. */
void copy_profile(InputOptions *o, InputScheme *to, InputProfileOptions *from) {
    InputProfileOptions *p = register_profile(o, to, from->id);
    if (!p)
        return;
    copy_value(p->bindings, from->bindings);
    for (int i = 0; i < INPUT_TUNING_COUNT; i++) {
        if (p->tuning[i])
            copy_value(p->tuning[i], from->tuning[i]);
    }
    if (p->name)
        copy_value(p->name, from->name);
}

bool scheme_is_default(InputScheme *s) {
    for (ZcfgOption *o : scheme_options(s, false)) {
        if (!zcfg_is_default(o))
            return false;
    }
    return true;
}

/* The older single set of device profiles is the default scheme's: moved once. */
void migrate_legacy(InputRuntime *rt) {
    InputOptions *o = rt->options;
    bool any = false;
    for (auto &p : o->legacy) {
        any |= !zcfg_is_default(p->bindings);
        for (ZcfgOption *t : p->tuning)
            any |= t && !zcfg_is_default(t);
    }
    if (!any)
        return;
    InputScheme *def = find_scheme_in(o, INPUT_SCHEME_DEFAULT);
    bool move = scheme_is_default(def);
    for (auto &p : o->legacy) {
        if (move) {
            InputProfileOptions *to = register_profile(o, def, p->id);
            if (to) {
                copy_value(to->bindings, p->bindings);
                for (int i = 0; i < kLegacyTuning; i++) {
                    if (to->tuning[i] && p->tuning[i])
                        copy_value(to->tuning[i], p->tuning[i]);
                }
                if (to->name && p->name)
                    copy_value(to->name, p->name);
            }
        }
        zcfg_reset(p->bindings);
        for (ZcfgOption *t : p->tuning) {
            if (t)
                zcfg_reset(t);
        }
        if (p->name)
            zcfg_reset(p->name);
    }
    rt->migrated = move;
    zlog_write(rt->log, ZLOG_INFO, move ? "the older input settings moved into the default control profile"
                                         : "the older input settings were dropped: the default control profile has its own");
}

/* The fast forward's older key and pad settings join its program control, once, when the control still has its
 * default sources; the older settings are cleared so that the file keeps one format. */
void migrate_fast_forward(InputRuntime *rt) {
    InputOptions *o = rt->options;
    ZcfgOption *key = o->legacy_fast_forward[0], *pad = o->legacy_fast_forward[1];
    int index = program_control_index("fast_forward");
    if (!key || !pad || index < 0 || index >= static_cast<int>(o->program.size()))
        return;
    if (zcfg_is_default(key) && zcfg_is_default(pad))
        return;
    ZcfgOption *target = o->program[static_cast<size_t>(index)];
    if (zcfg_is_default(target)) {
        std::string text = zcfg_get_string(key);
        const std::string more = zcfg_get_string(pad);
        text += (text.empty() || more.empty() ? "" : " ") + more;
        zcfg_set_string(target, program_sources_format(program_sources_parse(text)).c_str());
        zlog_write(rt->log, ZLOG_INFO, "the older fast forward settings moved into the program control fast_forward");
    }
    zcfg_reset(key);
    zcfg_reset(pad);
}

} // namespace

InputRuntime *input_start(InputOptions *o, int log, const std::string &game) {
    InputRuntime *rt = new InputRuntime();
    rt->options = o;
    rt->log = log;
    rt->game = game;
    for (ZcfgOption *option : {o->keyboard_pad, o->pad_gamepad[0], o->pad_gamepad[1]})
        zcfg_on_change(option, ports_changed, rt);
    zcfg_on_change(o->active, scheme_changed, rt);
    zcfg_on_change(o->swap_confirm, scheme_changed, rt);
    zcfg_on_change(o->button_symbols, symbols_changed, rt);
    for (ZcfgOption *option : o->game_scheme)
        zcfg_on_change(option, scheme_changed, rt);
    migrate_legacy(rt);
    migrate_fast_forward(rt);
    ports_changed(rt);
    symbols_changed(rt);
    apply_scheme(rt);
    return rt;
}

void input_stop(InputRuntime *rt) {
    if (rt)
        rt->stopped = true;
}

void input_set_save_path(InputRuntime *rt, const std::string &path) {
    rt->save_path = path;
}

int input_last_save(const InputRuntime *rt) {
    return rt->last_save;
}

bool input_migrated(const InputRuntime *rt) {
    return rt->migrated;
}

std::string input_game(const InputRuntime *rt) {
    return rt->game;
}

const std::vector<InputGame> &input_games(const InputRuntime *rt) {
    return rt->options->games;
}

/* ---- Profiles (schemes) ---- */

namespace {

std::string trimmed(const std::string &s) {
    size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string folded(const std::string &s) {
    std::string out;
    for (char c : s)
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

/* A name that no other profile has (the default's name, as shown and in English, counts). */
bool name_taken(InputRuntime *rt, const std::string &name, const std::string &except) {
    std::string wanted = folded(name);
    if (except != INPUT_SCHEME_DEFAULT && (wanted == folded(text("input.scheme.default")) || wanted == "default"))
        return true;
    for (auto &s : rt->options->schemes) {
        if (s->id != except && s->id != INPUT_SCHEME_DEFAULT && folded(zcfg_get_string(s->name)) == wanted)
            return true;
    }
    return false;
}

bool valid_name(const std::string &name) {
    return !name.empty() && name.size() <= kMaxNameBytes;
}

/* A settings key segment for a name: its letters and digits, lower case. */
std::string slug(const std::string &name) {
    std::string out;
    for (char c : name) {
        unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) && u < 128)
            out += static_cast<char>(std::tolower(u));
        else if (!out.empty() && out.back() != '-')
            out += '-';
    }
    while (!out.empty() && out.back() == '-')
        out.pop_back();
    if (out.size() > 20)
        out.resize(20);
    return out.empty() ? "profile" : out;
}

} // namespace

std::vector<std::string> input_scheme_ids(InputRuntime *rt) {
    std::vector<std::string> ids = {INPUT_SCHEME_DEFAULT};
    for (auto &s : rt->options->schemes) {
        if (s->id != INPUT_SCHEME_DEFAULT && zcfg_get_string(s->name)[0])
            ids.push_back(s->id);
    }
    return ids;
}

std::string input_scheme_label(InputRuntime *rt, const std::string &scheme) {
    if (scheme == INPUT_SCHEME_DEFAULT)
        return text("input.scheme.default");
    InputScheme *s = find_scheme(rt, scheme);
    return s && zcfg_get_string(s->name)[0] ? zcfg_get_string(s->name) : scheme;
}

std::string input_scheme_active(InputRuntime *rt) {
    return active_id(rt);
}

std::string input_scheme_edited(InputRuntime *rt) {
    return edit_id(rt);
}

int input_scheme_edit(InputRuntime *rt, const std::string &scheme) {
    if (!scheme.empty() && !scheme_exists(rt, scheme))
        return Z_ERROR_NOT_FOUND;
    rt->edit = scheme;
    return Z_OK;
}

int input_scheme_create(InputRuntime *rt, const std::string &name_in, const std::string &copy_from, std::string *new_id) {
    std::string name = trimmed(name_in);
    if (!valid_name(name) || (!copy_from.empty() && !scheme_exists(rt, copy_from)))
        return Z_ERROR_INVALID_ARGUMENT;
    if (name_taken(rt, name, ""))
        return Z_ERROR_BUSY;
    /* An id no live profile has: a deleted profile's id is free again. */
    std::string id = slug(name);
    for (int n = 2; id == INPUT_SCHEME_DEFAULT || scheme_exists(rt, id); n++)
        id = slug(name).substr(0, 18) + "-" + std::to_string(n);
    InputScheme *s = register_scheme(rt->options, id);
    if (!s)
        return Z_ERROR_INVALID_ARGUMENT;
    if (!copy_from.empty()) {
        InputScheme *from = find_scheme(rt, copy_from);
        copy_value(s->turbo_frames, from->turbo_frames);
        for (auto &p : from->profiles)
            copy_profile(rt->options, s, p.get());
    }
    zcfg_set_string(s->name, name.c_str());
    if (new_id)
        *new_id = id;
    save(rt);
    return Z_OK;
}

int input_scheme_rename(InputRuntime *rt, const std::string &scheme, const std::string &name_in) {
    std::string name = trimmed(name_in);
    if (scheme == INPUT_SCHEME_DEFAULT || !scheme_exists(rt, scheme) || !valid_name(name))
        return Z_ERROR_INVALID_ARGUMENT;
    if (name_taken(rt, name, scheme))
        return Z_ERROR_BUSY;
    zcfg_set_string(find_scheme(rt, scheme)->name, name.c_str());
    save(rt);
    return Z_OK;
}

int input_scheme_delete(InputRuntime *rt, const std::string &scheme) {
    if (scheme == INPUT_SCHEME_DEFAULT)
        return Z_ERROR_INVALID_ARGUMENT;
    if (!scheme_exists(rt, scheme))
        return Z_ERROR_NOT_FOUND;
    InputOptions *o = rt->options;
    InputScheme *s = find_scheme(rt, scheme);
    /* Whoever chose it goes back one step first, so that its options are not in use when they go. */
    for (ZcfgOption *option : o->game_scheme) {
        if (scheme == zcfg_get_string(option))
            zcfg_reset(option);
    }
    if (scheme == zcfg_get_string(o->active))
        zcfg_reset(o->active);
    if (rt->edit == scheme)
        rt->edit.clear();
    for (ZcfgOption *option : scheme_options(s, true))
        zcfg_reset(option);
    zcfg_reset(s->name); /* a profile without a name is gone */
    apply_scheme(rt);
    save(rt);
    return Z_OK;
}

int input_scheme_restore_default(InputRuntime *rt) {
    InputScheme *s = find_scheme(rt, INPUT_SCHEME_DEFAULT);
    /* The models' names stay: they say whose profile it was. */
    for (ZcfgOption *option : scheme_options(s, false))
        zcfg_reset(option);
    apply_scheme(rt);
    save(rt);
    return Z_OK;
}

std::string input_scheme_global(InputRuntime *rt) {
    std::string choice = zcfg_get_string(rt->options->active);
    return scheme_exists(rt, choice) ? choice : INPUT_SCHEME_DEFAULT;
}

int input_scheme_set_global(InputRuntime *rt, const std::string &scheme) {
    if (!scheme_exists(rt, scheme))
        return Z_ERROR_NOT_FOUND;
    int result = zcfg_set_string(rt->options->active, scheme.c_str());
    save(rt);
    return result;
}

std::string input_scheme_of_game(InputRuntime *rt, const std::string &game) {
    InputOptions *o = rt->options;
    for (size_t i = 0; i < o->games.size(); i++) {
        if (o->games[i].id == game) {
            std::string choice = zcfg_get_string(o->game_scheme[i]);
            return scheme_exists(rt, choice) ? choice : "";
        }
    }
    return "";
}

int input_scheme_set_game(InputRuntime *rt, const std::string &game, const std::string &scheme) {
    InputOptions *o = rt->options;
    if (!scheme.empty() && !scheme_exists(rt, scheme))
        return Z_ERROR_NOT_FOUND;
    for (size_t i = 0; i < o->games.size(); i++) {
        if (o->games[i].id == game) {
            int result = zcfg_set_string(o->game_scheme[i], scheme.c_str());
            save(rt);
            return result;
        }
    }
    return Z_ERROR_NOT_FOUND;
}

std::string input_scheme_next(InputRuntime *rt) {
    std::vector<std::string> ids = input_scheme_ids(rt);
    if (ids.size() < 2)
        return "";
    std::string now = active_id(rt);
    size_t at = static_cast<size_t>(std::find(ids.begin(), ids.end(), now) - ids.begin());
    std::string next = ids[(at + 1) % ids.size()];
    int result = rt->game.empty() ? input_scheme_set_global(rt, next) : input_scheme_set_game(rt, rt->game, next);
    return result == Z_OK ? next : "";
}

/* ---- What the screen shows ---- */

std::vector<std::string> input_profile_ids(InputRuntime *rt) {
    std::vector<std::string> ids;
    for (auto &p : edited(rt)->profiles)
        ids.push_back(p->id);
    ZiDeviceInfo pads[16];
    int count = std::min(zi_gamepad_list(pads, 16), 16);
    for (int i = 0; i < count; i++) {
        std::string model = pads[i].model;
        if (valid_id(model) && is_model(model) && std::find(ids.begin(), ids.end(), model) == ids.end())
            ids.push_back(model);
    }
    return ids;
}

std::string input_profile_label(InputRuntime *rt, const std::string &id) {
    if (id == ZI_PROFILE_KEYBOARD)
        return text("input.profile.keyboard");
    if (id == ZI_PROFILE_GAMEPAD)
        return text("input.profile.gamepad");
    InputProfileOptions *p = find_profile_in(edited(rt), id);
    std::string name = p && p->name ? zcfg_get_string(p->name) : "";
    if (name.empty()) {
        ZiDeviceInfo pads[16];
        int count = std::min(zi_gamepad_list(pads, 16), 16);
        for (int i = 0; i < count && name.empty(); i++) {
            char pad_name[128];
            if (id == pads[i].model && zp_gamepad_name(pads[i].device, pad_name, sizeof(pad_name)) == Z_OK)
                name = pad_name;
        }
    }
    return name.empty() ? id : text("input.profile.model", {name, id});
}

bool input_profile_is_own(InputRuntime *rt, const std::string &id) {
    InputProfileOptions *p = find_profile_in(edited(rt), id);
    return p ? own(p) : !is_model(id);
}

int input_profile_family(InputRuntime *rt, const std::string &id) {
    (void)rt;
    if (id == ZI_PROFILE_KEYBOARD)
        return ZI_FAMILY_GENERIC;
    ZiDeviceInfo pads[16];
    int count = std::min(zi_gamepad_list(pads, 16), 16);
    if (id == ZI_PROFILE_GAMEPAD)
        return count > 0 ? pads[0].family : ZI_FAMILY_GENERIC;
    int family = zi_model_family(id.c_str());
    for (int i = 0; i < count && family == ZI_FAMILY_GENERIC; i++) {
        if (id == pads[i].model)
            family = pads[i].family;
    }
    return family;
}

std::vector<ZiBinding> input_bindings(InputRuntime *rt, const std::string &id) {
    return effective_bindings(rt, id);
}

std::vector<ZiBinding> input_bindings_in_effect(InputRuntime *rt, const std::string &id) {
    return effective_bindings(rt, find_scheme(rt, active_id(rt)), id);
}

ZiTuning input_tuning(InputRuntime *rt, const std::string &id) {
    return effective_tuning(edited(rt), id);
}

int input_tuning_value(InputRuntime *rt, const std::string &id, int field) {
    if (field < 0 || field >= INPUT_TUNING_COUNT)
        return 0;
    return tuning_value(edited(rt), id, field);
}

bool input_tuning_is_own(InputRuntime *rt, const std::string &id, int field) {
    if (field < 0 || field >= INPUT_TUNING_COUNT)
        return false;
    InputProfileOptions *p = find_profile_in(edited(rt), id);
    if (!p || !p->tuning[field])
        return false;
    return !is_model(id) || zcfg_get_int(p->tuning[field]) >= kTuning[field].min;
}

namespace {

/* The names of the settings file (zi_source_format) make the keys. */
const char *const kPadButtons[] = {"south",     "east",       "west",         "north",         "back",         "guide",
                                   "start",     "leftstick",  "rightstick",   "leftshoulder",  "rightshoulder", "dpup",
                                   "dpdown",    "dpleft",     "dpright",      "misc1",         "rightpaddle1", "leftpaddle1",
                                   "rightpaddle2", "leftpaddle2", "touchpad"};
const char *const kAxes[] = {"leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger"};
const char *const kFamilies[] = {"", "xbox", "shapes", "nintendo"};

/* One source alone, without its combination or mode. */
std::string single_label(const ZiBinding &b, int family) {
    static const char *const kMouse[] = {"", "left", "middle", "right", "x1", "x2"};
    static const char *const kWheel[] = {"up", "down", "left", "right"};
    char name[64];
    std::string label;
    switch (b.source) {
    case ZI_SOURCE_KEY: {
        ZiBinding plain = b; /* the key alone: its combination and mode are the label's business */
        plain.mode = 0;
        plain.source2 = 0;
        plain.code2 = 0;
        zi_source_format(&plain, name, sizeof(name));
        return text("input.source.key", {name + 4});
    }
    case ZI_SOURCE_MOUSE_BUTTON:
        if (b.code >= 1 && b.code <= 5)
            return text(("input.source.mouse." + std::string(kMouse[b.code])).c_str());
        return text("input.source.mouse_button", {std::to_string(b.code)});
    case ZI_SOURCE_MOUSE_WHEEL:
        if (b.code < 4)
            return text(("input.source.wheel." + std::string(kWheel[b.code])).c_str());
        return text("input.source.wheel");
    case ZI_SOURCE_PAD_BUTTON:
        if (b.code < sizeof(kPadButtons) / sizeof(kPadButtons[0])) {
            /* A make of gamepad that has its own names for the button uses them. */
            std::string own_key = std::string("input.source.pad.") + kFamilies[family] + "." + kPadButtons[b.code];
            if (family != ZI_FAMILY_GENERIC && zstr_known(own_key.c_str()))
                return text(own_key.c_str());
            return text(("input.source.pad." + std::string(kPadButtons[b.code])).c_str());
        }
        return text("input.source.pad_button", {std::to_string(b.code)});
    case ZI_SOURCE_PAD_AXIS_PLUS:
    case ZI_SOURCE_PAD_AXIS_MINUS: {
        const std::string tail = b.source == ZI_SOURCE_PAD_AXIS_PLUS ? ".plus" : ".minus";
        std::string own_key = b.code < 6 ? std::string("input.source.axis.") + kFamilies[family] + "." + kAxes[b.code] + tail : "";
        if (b.code < 6 && family != ZI_FAMILY_GENERIC && zstr_known(own_key.c_str()))
            label = text(own_key.c_str());
        else
            label = b.code < 6 ? text(("input.source.axis." + std::string(kAxes[b.code]) + tail).c_str())
                               : text("input.source.axis", {std::to_string(b.code)});
        if (b.threshold)
            label = text("input.source.threshold", {label, std::to_string(b.threshold)});
        if (b.dead_zone)
            label = text("input.source.dead_zone", {label, std::to_string(b.dead_zone)});
        return label;
    }
    default: return "?";
    }
}

} // namespace

std::string input_source_label(const ZiBinding &b, int family) {
    std::string label = single_label(b, family);
    if (b.source2) {
        ZiBinding held = {};
        held.source = b.source2;
        held.code = b.code2;
        label = text("input.source.combination", {single_label(held, family), label});
    }
    if (b.mode == ZI_MODE_TOGGLE)
        label = text("input.source.mode.toggle", {label});
    else if (b.mode == ZI_MODE_TURBO)
        label = text("input.source.mode.turbo", {label});
    return label;
}

std::vector<InputConflict> input_conflicts(InputRuntime *rt, const std::string &id) {
    std::vector<ZiBinding> b = effective_bindings(rt, id);
    std::vector<InputConflict> out;
    for (size_t i = 0; i < b.size(); i++) {
        bool seen = false;
        for (const InputConflict &c : out)
            seen |= same_source(c.source, b[i]);
        if (seen)
            continue;
        InputConflict c;
        c.source = b[i];
        for (size_t j = i; j < b.size(); j++) {
            if (same_source(b[i], b[j]) &&
                std::find(c.controls.begin(), c.controls.end(), b[j].control) == c.controls.end())
                c.controls.push_back(b[j].control);
        }
        if (c.controls.size() > 1)
            out.push_back(c);
    }
    return out;
}

std::vector<int> input_conflicts_of(InputRuntime *rt, const std::string &id, const ZiBinding &b) {
    std::vector<int> out;
    for (const InputConflict &c : input_conflicts(rt, id)) {
        if (!same_source(c.source, b))
            continue;
        for (int control : c.controls) {
            if (control != b.control)
                out.push_back(control);
        }
    }
    return out;
}

/* ---- Operations ---- */

namespace {

/* The default bindings of a control for a kind of profile. */
std::vector<ZiBinding> default_bindings(bool keyboard) {
    std::vector<ZiBinding> b(ZI_MAX_BINDINGS);
    b.resize(static_cast<size_t>(zi_profile_defaults(keyboard, b.data(), ZI_MAX_BINDINGS, nullptr)));
    return b;
}

} // namespace

int input_bind(InputRuntime *rt, const std::string &id, int control, const ZiBinding &source, bool replace) {
    if (control < 0 || control >= ZI_CONTROL_COUNT || is_keyboard_source(source.source) != (id == ZI_PROFILE_KEYBOARD))
        return Z_ERROR_INVALID_ARGUMENT;
    std::vector<ZiBinding> b = effective_bindings(rt, id);
    if (replace)
        b.erase(std::remove_if(b.begin(), b.end(), [&](const ZiBinding &x) { return x.control == control; }), b.end());
    for (const ZiBinding &x : b) {
        if (x.control == control && same_source(x, source))
            return Z_OK;
    }
    ZiBinding n = source;
    n.control = static_cast<uint8_t>(control);
    /* Placed after the control's other sources, so the text keeps them together in their order. */
    auto last = std::find_if(b.rbegin(), b.rend(), [&](const ZiBinding &x) { return x.control == control; });
    b.insert(last == b.rend() ? b.end() : last.base(), n);
    return write_bindings(rt, id, b);
}

int input_unbind(InputRuntime *rt, const std::string &id, int control, int which) {
    std::vector<ZiBinding> b = effective_bindings(rt, id);
    int seen = 0;
    for (size_t i = 0; i < b.size(); i++) {
        if (b[i].control != control)
            continue;
        if (seen++ == which) {
            b.erase(b.begin() + static_cast<std::ptrdiff_t>(i));
            return write_bindings(rt, id, b);
        }
    }
    return Z_ERROR_NOT_FOUND;
}

int input_clear(InputRuntime *rt, const std::string &id, int control) {
    std::vector<ZiBinding> b = effective_bindings(rt, id);
    b.erase(std::remove_if(b.begin(), b.end(), [&](const ZiBinding &x) { return x.control == control; }), b.end());
    return write_bindings(rt, id, b);
}

int input_set_mode(InputRuntime *rt, const std::string &id, int control, int mode_value, int mode) {
    if (mode < 0 || mode >= ZI_MODE_COUNT)
        return Z_ERROR_INVALID_ARGUMENT;
    std::vector<ZiBinding> b = effective_bindings(rt, id);
    int seen = 0;
    for (ZiBinding &x : b) {
        if (x.control != control)
            continue;
        if (seen++ == mode_value) {
            x.mode = static_cast<uint8_t>(mode);
            return write_bindings(rt, id, b);
        }
    }
    return Z_ERROR_NOT_FOUND;
}

int input_reset_control(InputRuntime *rt, const std::string &id, int control) {
    std::vector<ZiBinding> b = effective_bindings(rt, id);
    b.erase(std::remove_if(b.begin(), b.end(), [&](const ZiBinding &x) { return x.control == control; }), b.end());
    for (const ZiBinding &d : default_bindings(id == ZI_PROFILE_KEYBOARD)) {
        if (d.control == control)
            b.push_back(d);
    }
    return write_bindings(rt, id, b);
}

int input_reset_profile(InputRuntime *rt, const std::string &id) {
    InputProfileOptions *p = find_profile_in(edited(rt), id);
    if (!p)
        return is_model(id) ? Z_OK : Z_ERROR_NOT_FOUND;
    /* The bindings last, so that a model is applied once it has nothing of its own. */
    for (ZcfgOption *o : p->tuning) {
        if (o)
            zcfg_reset(o);
    }
    zcfg_reset(p->bindings);
    save(rt);
    return Z_OK;
}

int input_set_tuning(InputRuntime *rt, const std::string &id, int field, int value) {
    if (id == ZI_PROFILE_KEYBOARD || field < 0 || field >= INPUT_TUNING_COUNT)
        return Z_ERROR_INVALID_ARGUMENT;
    InputProfileOptions *p = editable(rt, id);
    if (!p)
        return Z_ERROR_INVALID_ARGUMENT;
    int result = zcfg_set_int(p->tuning[field], value);
    save(rt);
    return result;
}

int input_set_dead_zone(InputRuntime *rt, const std::string &id, int percent) {
    return input_set_tuning(rt, id, INPUT_DEAD_ZONE, percent);
}

int input_set_threshold(InputRuntime *rt, const std::string &id, int percent) {
    return input_set_tuning(rt, id, INPUT_THRESHOLD, percent);
}

int input_set_sensitivity(InputRuntime *rt, const std::string &id, int percent) {
    return input_set_tuning(rt, id, INPUT_SENSITIVITY, percent);
}

int input_turbo_frames(InputRuntime *rt) {
    return zcfg_get_int(edited(rt)->turbo_frames);
}

int input_set_turbo_frames(InputRuntime *rt, int frames) {
    InputScheme *s = edited(rt);
    follow(rt, s, nullptr);
    int result = zcfg_set_int(s->turbo_frames, frames);
    save(rt);
    return result;
}

int input_set_keyboard_pad(InputRuntime *rt, int port) {
    int result = zcfg_set_int(rt->options->keyboard_pad, port >= 0 && port < ZI_PORTS ? port : 2);
    save(rt);
    return result;
}

int input_keyboard_pad(InputRuntime *rt) {
    int value = zcfg_get_int(rt->options->keyboard_pad);
    return value < ZI_PORTS ? value : -1;
}

std::string input_pad_gamepad(InputRuntime *rt, int port) {
    if (port < 0 || port >= ZI_PORTS)
        return "none";
    std::string rule = zcfg_get_string(rt->options->pad_gamepad[port]);
    return rule.empty() ? "auto" : rule;
}

int input_set_pad_gamepad(InputRuntime *rt, int port, const std::string &rule) {
    if (port < 0 || port >= ZI_PORTS || (rule != "auto" && rule != "none" && !valid_id(rule)))
        return Z_ERROR_INVALID_ARGUMENT;
    int result = zcfg_set_string(rt->options->pad_gamepad[port], rule.c_str());
    save(rt);
    return result;
}

int input_set_button_symbols(InputRuntime *rt, int choice) {
    if (choice < 0 || choice >= INPUT_SYMBOLS_COUNT)
        return Z_ERROR_INVALID_ARGUMENT;
    int result = zcfg_set_int(rt->options->button_symbols, choice);
    save(rt);
    return result;
}

int input_button_symbols(InputRuntime *rt) {
    return zcfg_get_int(rt->options->button_symbols);
}

int input_set_swap_confirm(InputRuntime *rt, bool swap) {
    int result = zcfg_set_bool(rt->options->swap_confirm, swap);
    save(rt);
    return result;
}

bool input_swap_confirm(InputRuntime *rt) {
    return zcfg_get_bool(rt->options->swap_confirm);
}

int input_set_launcher_swap_confirm(InputRuntime *rt, bool swap) {
    int result = zcfg_set_bool(rt->options->launcher_swap_confirm, swap);
    save(rt);
    return result;
}

bool input_launcher_swap_confirm(InputRuntime *rt) {
    return zcfg_get_bool(rt->options->launcher_swap_confirm);
}

int input_set_background_gamepad(InputRuntime *rt, bool allow) {
    int result = zcfg_set_bool(rt->options->background_gamepad, allow);
    save(rt);
    return result;
}

bool input_background_gamepad(InputRuntime *rt) {
    return zcfg_get_bool(rt->options->background_gamepad);
}

ZcfgRegistry *input_registry(const InputRuntime *rt) {
    return rt->options->registry;
}

/* ---- The program's controls ---- */

namespace {

ZcfgOption *program_option(InputRuntime *rt, const std::string &name) {
    int index = program_control_index(name);
    return index < 0 || index >= static_cast<int>(rt->options->program.size()) ? nullptr
                                                                             : rt->options->program[static_cast<size_t>(index)];
}

int write_program(InputRuntime *rt, const std::string &name, const std::vector<ZiBinding> &sources) {
    ZcfgOption *o = program_option(rt, name);
    if (!o)
        return Z_ERROR_NOT_FOUND;
    int result = zcfg_set_string(o, program_sources_format(sources).c_str());
    save(rt);
    return result;
}

} // namespace

std::vector<ZiBinding> input_program_sources(InputRuntime *rt, const std::string &name) {
    ZcfgOption *o = program_option(rt, name);
    return o ? program_sources_parse(zcfg_get_string(o)) : std::vector<ZiBinding>();
}

int input_program_bind(InputRuntime *rt, const std::string &name, const ZiBinding &source, bool replace) {
    if (!program_option(rt, name))
        return Z_ERROR_NOT_FOUND;
    ZiBinding n = source;
    n.control = 0;
    n.mode = ZI_MODE_HELD; /* a program control is pressed or not: it has no modes */
    std::vector<ZiBinding> sources = replace ? std::vector<ZiBinding>() : input_program_sources(rt, name);
    for (const ZiBinding &x : sources) {
        if (same_source(x, n))
            return Z_OK;
    }
    sources.push_back(n);
    return write_program(rt, name, sources);
}

/* The program control's sources of one kind of device, or those of the other kind. */
static std::vector<ZiBinding> program_sources_of(InputRuntime *rt, const std::string &name, bool keyboard) {
    std::vector<ZiBinding> sources = input_program_sources(rt, name);
    sources.erase(std::remove_if(sources.begin(), sources.end(),
                                 [&](const ZiBinding &x) { return is_keyboard_source(x.source) != keyboard; }),
                  sources.end());
    return sources;
}

int input_program_unbind(InputRuntime *rt, const std::string &name, int which) {
    std::vector<ZiBinding> sources = input_program_sources(rt, name);
    if (which < 0 || which >= static_cast<int>(sources.size()))
        return Z_ERROR_NOT_FOUND;
    sources.erase(sources.begin() + which);
    return write_program(rt, name, sources);
}

int input_program_clear(InputRuntime *rt, const std::string &name) {
#if defined(__ANDROID__)
    /* The keys stay, which the pages do not show there: the Back gesture and the button for the settings on the
     * screen arrive as the Escape key. */
    return input_program_clear_device(rt, name, false);
#else
    return write_program(rt, name, {});
#endif
}

int input_program_clear_device(InputRuntime *rt, const std::string &name, bool keyboard) {
    if (!program_option(rt, name))
        return Z_ERROR_NOT_FOUND;
    return write_program(rt, name, program_sources_of(rt, name, !keyboard));
}

int input_program_reset(InputRuntime *rt, const std::string &name) {
    ZcfgOption *o = program_option(rt, name);
    if (!o)
        return Z_ERROR_NOT_FOUND;
    zcfg_reset(o);
    save(rt);
    return Z_OK;
}

int input_program_reset_all(InputRuntime *rt) {
    for (ZcfgOption *o : rt->options->program)
        zcfg_reset(o);
    save(rt);
    return Z_OK;
}

/* ---- Capture and conflicts ---- */

namespace {

bool is_pad_source(int source) {
    return !is_keyboard_source(source);
}

/* The device profiles of the scheme being edited that a source of this kind of device can be in: the keyboard's, or the gamepad
 * profile and the models that have their own. */
std::vector<std::string> profiles_for(InputRuntime *rt, bool keyboard) {
    std::vector<std::string> ids;
    for (auto &p : edited(rt)->profiles) {
        if ((p->id == ZI_PROFILE_KEYBOARD) == keyboard && own(p.get()))
            ids.push_back(p->id);
    }
    return ids;
}

/* The other controls, of the game and of the program, that have a source already. */
std::vector<InputOwner> find_owners(InputRuntime *rt, bool program, const std::string &id, int control, const ZiBinding &src) {
    std::vector<InputOwner> owners;
    auto add = [&](const InputOwner &w) {
        for (const InputOwner &x : owners) {
            if (x.program == w.program && x.id == w.id && x.control == w.control)
                return;
        }
        owners.push_back(w);
    };
    if (program) {
        /* A program control looks at the controls of the game on the same kind of device. */
        for (const std::string &profile : profiles_for(rt, !is_pad_source(src.source))) {
            for (const ZiBinding &b : effective_bindings(rt, profile)) {
                if (same_source(b, src))
                    add({false, profile, b.control});
            }
        }
    } else {
        for (const ZiBinding &b : effective_bindings(rt, id)) {
            if (b.control != control && same_source(b, src))
                add({false, id, b.control});
        }
    }
    int count = 0;
    const ProgramControlDef *defs = program_control_defs(&count);
    for (int i = 0; i < count; i++) {
        if (program && id == defs[i].name)
            continue;
        for (const ZiBinding &b : input_program_sources(rt, defs[i].name)) {
            if (same_source(b, src))
                add({true, defs[i].name, -1});
        }
    }
    return owners;
}

void forget_pending(InputRuntime *rt) {
    rt->pending_valid = false;
    rt->pending = InputPending();
}

int bind_target(InputRuntime *rt, bool program, const std::string &id, int control, const ZiBinding &b, bool replace,
                bool either) {
    if (program && replace && either) {
        /* Only the sources of the same kind of device make room. */
        const std::vector<ZiBinding> kept = program_sources_of(rt, id, !is_keyboard_source(b.source));
        int result = input_program_bind(rt, id, b, true);
        for (const ZiBinding &x : kept)
            input_program_bind(rt, id, x, false);
        return result;
    }
    return program ? input_program_bind(rt, id, b, replace) : input_bind(rt, id, control, b, replace);
}

} // namespace

int input_capture_begin(InputRuntime *rt, const std::string &id, int control, bool replace, uint64_t now_ns,
                        bool combination) {
    if (control < 0 || control >= ZI_CONTROL_COUNT || !valid_id(id))
        return Z_ERROR_INVALID_ARGUMENT;
    forget_pending(rt);
    int result = zi_capture_begin_ex(id.c_str(), now_ns + kInputCaptureNs, combination ? ZI_CAPTURE_COMBINATION : 0);
    if (result != Z_OK)
        return result;
    rt->capturing = true;
    rt->capture_program = false;
    rt->capture_id = id;
    rt->capture_control = control;
    rt->capture_replace = replace;
    rt->capture_either = false;
    rt->capture_deadline = now_ns + kInputCaptureNs;
    return Z_OK;
}

int input_capture_begin_program(InputRuntime *rt, const std::string &name, bool replace, uint64_t now_ns,
                                bool combination) {
    if (program_control_index(name) < 0)
        return Z_ERROR_INVALID_ARGUMENT;
    forget_pending(rt);
    int result = zi_capture_begin_ex(ZI_PROFILE_ANY, now_ns + kInputCaptureNs, combination ? ZI_CAPTURE_COMBINATION : 0);
    if (result != Z_OK)
        return result;
    rt->capturing = true;
    rt->capture_program = true;
    rt->capture_id = name;
    rt->capture_control = -1;
    rt->capture_replace = replace;
    rt->capture_either = false;
    rt->capture_deadline = now_ns + kInputCaptureNs;
    return Z_OK;
}

int input_capture_begin_either(InputRuntime *rt, int control, const std::string &program, uint64_t now_ns) {
    if (program.empty() && (control < 0 || control >= ZI_CONTROL_COUNT))
        return Z_ERROR_INVALID_ARGUMENT;
    if (!program.empty() && program_control_index(program) < 0)
        return Z_ERROR_INVALID_ARGUMENT;
    forget_pending(rt);
    int result = zi_capture_begin_ex(ZI_PROFILE_ANY, now_ns + kInputCaptureNs, 0);
    if (result != Z_OK)
        return result;
    rt->capturing = true;
    rt->capture_program = !program.empty();
    rt->capture_id = program.empty() ? ZI_PROFILE_GAMEPAD : program; /* the profile follows from the press */
    rt->capture_control = program.empty() ? control : -1;
    rt->capture_replace = true;
    rt->capture_either = true;
    rt->capture_deadline = now_ns + kInputCaptureNs;
    return Z_OK;
}

int input_capture_update(InputRuntime *rt, uint64_t now_ns) {
    if (!rt->capturing)
        return ZI_CAPTURE_IDLE;
    ZiBinding b = {};
    int state = zi_capture_poll(now_ns, &b);
    if (state == ZI_CAPTURE_WAITING)
        return state;
    rt->capturing = false;
    if (state != ZI_CAPTURE_DONE)
        return state;
    if (rt->capture_either && !rt->capture_program)
        rt->capture_id = is_keyboard_source(b.source) ? ZI_PROFILE_KEYBOARD : ZI_PROFILE_GAMEPAD;
    std::vector<InputOwner> others = find_owners(rt, rt->capture_program, rt->capture_id, rt->capture_control, b);
    if (!others.empty()) {
        rt->pending_valid = true;
        rt->pending.program = rt->capture_program;
        rt->pending.id = rt->capture_id;
        rt->pending.control = rt->capture_control;
        rt->pending.source = b;
        rt->pending.replace = rt->capture_replace;
        rt->pending.either = rt->capture_either;
        rt->pending.others = others;
        return state;
    }
    int result = bind_target(rt, rt->capture_program, rt->capture_id, rt->capture_control, b, rt->capture_replace,
                             rt->capture_either);
    if (result != Z_OK)
        zlog_write(rt->log, ZLOG_WARN, "the captured source cannot be bound (%d)", result);
    return state;
}

void input_capture_cancel(InputRuntime *rt) {
    if (rt->capturing)
        zi_capture_cancel();
}

bool input_capturing(const InputRuntime *rt, std::string *id, int *control, uint64_t now_ns, uint64_t *left_ns,
                     std::string *program_name) {
    if (!rt->capturing)
        return false;
    if (id)
        *id = rt->capture_program ? "program" : rt->capture_id;
    if (control)
        *control = rt->capture_control;
    if (program_name)
        *program_name = rt->capture_program ? rt->capture_id : "";
    if (left_ns)
        *left_ns = now_ns < rt->capture_deadline ? rt->capture_deadline - now_ns : 0;
    return true;
}

bool input_pending(const InputRuntime *rt, InputPending *out) {
    if (!rt->pending_valid)
        return false;
    if (out)
        *out = rt->pending;
    return true;
}

namespace {

/* Takes a source off another control of the game or of the program. */
void remove_from(InputRuntime *rt, const InputOwner &w, const ZiBinding &src) {
    if (w.program) {
        std::vector<ZiBinding> sources = input_program_sources(rt, w.id);
        sources.erase(std::remove_if(sources.begin(), sources.end(), [&](const ZiBinding &x) { return same_source(x, src); }),
                      sources.end());
        write_program(rt, w.id, sources);
        return;
    }
    std::vector<ZiBinding> b = effective_bindings(rt, w.id);
    b.erase(std::remove_if(b.begin(), b.end(),
                           [&](const ZiBinding &x) { return x.control == w.control && same_source(x, src); }),
            b.end());
    write_bindings(rt, w.id, b);
}

} // namespace

int input_resolve(InputRuntime *rt, int choice) {
    if (!rt->pending_valid)
        return Z_ERROR_NOT_FOUND;
    InputPending p = rt->pending;
    forget_pending(rt);
    if (choice == INPUT_CANCEL)
        return Z_OK;
    /* What the target had, which the first of the others takes in a swap. */
    std::vector<ZiBinding> before;
    if (choice == INPUT_SWAP && p.replace) {
        if (p.program)
            before = p.either ? program_sources_of(rt, p.id, is_keyboard_source(p.source.source))
                              : input_program_sources(rt, p.id);
        else {
            for (const ZiBinding &b : effective_bindings(rt, p.id)) {
                if (b.control == p.control)
                    before.push_back(b);
            }
        }
    }
    if (choice == INPUT_SWAP) {
        for (const InputOwner &w : p.others)
            remove_from(rt, w, p.source);
    }
    int result = bind_target(rt, p.program, p.id, p.control, p.source, p.replace, p.either);
    if (choice == INPUT_SWAP && !p.others.empty()) {
        const InputOwner &w = p.others.front();
        for (const ZiBinding &b : before) {
            if (w.program)
                input_program_bind(rt, w.id, b, false);
            else if (is_keyboard_source(b.source) == (w.id == ZI_PROFILE_KEYBOARD))
                input_bind(rt, w.id, w.control, b, false);
        }
    }
    return result;
}
