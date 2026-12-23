/* The debug content registry: panels, actions with their queue and records, watch values and
 * detectors (zohar/zdbg_content.h). */
#include "zdbg_registry.h"

#include "zohar/zlog.h"
#include "zohar/zrt.h"
#include "zohar/zstr.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>

namespace {

using zdbg_registry::Action;
using zdbg_registry::Panel;
using zdbg_registry::Param;

const size_t kRecordsKept = 256;

std::string copy(const char *text) {
    return text ? text : "";
}

/* A request waiting for its safe point. */
struct Request {
    std::string line;
    std::string id;
    ZdbgSource source = ZDBG_FROM_OVERLAY;
    uint64_t not_before = 0; /* @N */
    bool when_ready = false; /* @ready */
    /* Per parameter of the action: the text given, and whether it was given. */
    std::vector<std::string> texts;
    std::vector<bool> given;
};

struct Watch {
    std::string id, label_key, group;
    ZdbgWatchDesc desc = {};
    double highest = 0;
    bool read_once = false;
};

/* What other threads may read and count of a detector: kept apart from the list, which only the
 * main thread changes, so that a lookup by id needs only the detectors' mutex. */
struct DetectorShared {
    std::string id;
    std::atomic<bool> enabled{true};
    std::atomic<uint64_t> fired{0};
};

struct Detector {
    std::string id, label_key;
    ZdbgDetectorDesc desc = {};
    std::shared_ptr<DetectorShared> shared;
    uint64_t turns = 0;
};

struct Registry {
    std::vector<Panel> panels;
    std::vector<zdbg_registry::Layout> layouts;
    std::vector<Watch> watches;
    std::vector<Detector> detectors;
    /* The detectors' shared parts by id, for any thread. */
    std::mutex detectors_mutex;
    std::vector<std::shared_ptr<DetectorShared>> detectors_shared;
    /* Actions, the queue and the records may be reached from any thread. */
    std::mutex mutex;
    std::vector<Action> actions;
    std::vector<Request> queue;
    std::deque<ZdbgActionRecord> records;
    int records_dropped = 0;
    int changes = 0;
    bool changes_allowed = false;
};

Registry &registry() {
    static Registry r;
    return r;
}

int channel() {
    static int c = zlog_channel("debug.action");
    return c;
}

template <typename T> void put(std::vector<T> &list, T &&entry) {
    for (T &e : list) {
        if (e.id == entry.id) {
            e = std::move(entry);
            return;
        }
    }
    list.push_back(std::move(entry));
}

std::string lower(std::string text) {
    for (char &c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

/* Splits a request into words: spaces separate them, double quotes hold spaces in one (the
 * quotes are removed, a backslash keeps the next character). Returns false for an open quote. */
bool split_words(const char *line, std::vector<std::string> *words) {
    std::string word;
    bool in_word = false, quoted = false;
    for (const char *c = line;; c++) {
        if (*c == 0) {
            if (quoted)
                return false;
            if (in_word)
                words->push_back(word);
            return true;
        }
        if (quoted) {
            if (*c == '\\' && c[1])
                word += *++c;
            else if (*c == '"')
                quoted = false;
            else
                word += *c;
        } else if (*c == '"') {
            quoted = in_word = true;
        } else if (std::isspace(static_cast<unsigned char>(*c))) {
            if (in_word)
                words->push_back(word);
            word.clear();
            in_word = false;
        } else {
            word += *c;
            in_word = true;
        }
    }
}

bool parse_int(const std::string &text, long long *out) {
    if (text.empty())
        return false;
    errno = 0;
    char *end = nullptr;
    long long v = std::strtoll(text.c_str(), &end, 0);
    if (errno != 0 || *end != 0)
        return false;
    *out = v;
    return true;
}

bool parse_bool(const std::string &text, int *out) {
    std::string t = lower(text);
    if (t == "1" || t == "true" || t == "on" || t == "yes") {
        *out = 1;
        return true;
    }
    if (t == "0" || t == "false" || t == "off" || t == "no") {
        *out = 0;
        return true;
    }
    return false;
}

void write(char *out, size_t size, const char *format, ...) ZOHAR_PRINTF(3, 4);
void write(char *out, size_t size, const char *format, ...) {
    if (!out || size == 0)
        return;
    va_list list;
    va_start(list, format);
    std::vsnprintf(out, size, format, list);
    va_end(list);
}

/* Checks a parameter's text at request time: numbers and switches now, choice names when the
 * request runs (the list may depend on the game's state then). */
bool check_param(const Param &p, const std::string &text, char *error, size_t size) {
    long long v = 0;
    int b = 0;
    switch (p.kind) {
    case ZDBG_PARAM_INT:
        if (!parse_int(text, &v)) {
            write(error, size, "the parameter %s takes a whole number, not '%s'", p.name.c_str(), text.c_str());
            return false;
        }
        if (p.min < p.max && (v < p.min || v > p.max)) {
            write(error, size, "the parameter %s goes from %d to %d, not %lld", p.name.c_str(), p.min, p.max, v);
            return false;
        }
        return true;
    case ZDBG_PARAM_BOOL:
        if (!parse_bool(text, &b)) {
            write(error, size, "the parameter %s takes 1 or 0 (true, false, on, off), not '%s'", p.name.c_str(),
                  text.c_str());
            return false;
        }
        return true;
    default: return true;
    }
}

/* The value of a parameter when its request runs. */
bool resolve_param(const Action &a, const Param &p, const std::string &text, bool given, int *value, char *error,
                   size_t size) {
    long long v = 0;
    *value = p.default_value;
    if (!given)
        return true;
    switch (p.kind) {
    case ZDBG_PARAM_INT:
        parse_int(text, &v);
        *value = static_cast<int>(v);
        return true;
    case ZDBG_PARAM_BOOL: parse_bool(text, value); return true;
    case ZDBG_PARAM_TEXT: *value = 0; return true;
    case ZDBG_PARAM_CHOICE: {
        std::vector<ZdbgChoice> list = zdbg_registry::choices_of(a, p);
        std::string wanted = lower(text);
        for (const ZdbgChoice &c : list) {
            if (c.name && lower(c.name) == wanted) {
                *value = c.value;
                return true;
            }
        }
        if (parse_int(text, &v)) {
            for (const ZdbgChoice &c : list) {
                if (c.value == v) {
                    *value = c.value;
                    return true;
                }
            }
        }
        write(error, size, "'%s' is not one of the %d choices of the parameter %s", text.c_str(),
              static_cast<int>(list.size()), p.name.c_str());
        return false;
    }
    }
    return true;
}

void add_record(Registry &r, const Request &q, int status, const char *result, unsigned flags) {
    ZdbgActionRecord record = {};
    std::snprintf(record.line, sizeof(record.line), "%s", q.line.c_str());
    std::snprintf(record.result, sizeof(record.result), "%s", result);
    record.status = status;
    record.frame = zrt_clock_frame_count();
    record.flags = flags;
    std::lock_guard<std::mutex> lock(r.mutex);
    r.records.push_back(record);
    if (r.records.size() > kRecordsKept) {
        r.records.pop_front();
        r.records_dropped++;
    }
    if (status == Z_OK && (flags & ZDBG_CHANGES_GAME))
        r.changes++;
}

} // namespace

/* ---- The registry seen from the debug infrastructure ---- */

namespace zdbg_registry {

const std::vector<Panel> &panels() {
    return registry().panels;
}

std::vector<Action> actions() {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    return r.actions;
}

bool find_action(const std::string &id, Action *out) {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    for (const Action &a : r.actions) {
        if (a.id == id) {
            if (out)
                *out = a;
            return true;
        }
    }
    return false;
}

void remove_action(const std::string &id) {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.actions.erase(std::remove_if(r.actions.begin(), r.actions.end(), [&id](const Action &a) { return a.id == id; }),
                    r.actions.end());
}

const std::vector<Layout> &layouts() {
    return registry().layouts;
}

std::vector<std::string> pending_lines() {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    std::vector<std::string> lines;
    for (const Request &q : r.queue)
        lines.push_back(q.line);
    return lines;
}

std::vector<ZdbgChoice> choices_of(const Action &action, const Param &param) {
    std::vector<ZdbgChoice> list;
    if (param.kind != ZDBG_PARAM_CHOICE || !param.choices)
        return list;
    int count = param.choices(action.user, nullptr, 0);
    if (count <= 0)
        return list;
    list.resize(static_cast<size_t>(count));
    count = param.choices(action.user, list.data(), count);
    list.resize(static_cast<size_t>(std::max(0, std::min(count, static_cast<int>(list.size())))));
    return list;
}

const char *text_of(const char *key_or_text) {
    return key_or_text && key_or_text[0] ? zstr_get(key_or_text) : "";
}

int group_rank(const std::string &group) {
    static const char *const kOrder[] = {ZDBG_GROUP_CHEATS,   ZDBG_GROUP_TEST,     ZDBG_GROUP_PROBLEMS,
                                         ZDBG_GROUP_STATE,    ZDBG_GROUP_SOUND,    ZDBG_GROUP_GRAPHICS,
                                         ZDBG_GROUP_SCRIPTS,  ZDBG_GROUP_PROGRAM};
    const int count = static_cast<int>(sizeof(kOrder) / sizeof(kOrder[0]));
    for (int i = 0; i < count; i++) {
        if (group == kOrder[i])
            return i;
    }
    return count;
}

} // namespace zdbg_registry

/* ---- Panels ---- */

void zdbg_add_panel(const ZdbgPanelDesc *desc) {
    if (!desc || !desc->id || !desc->draw)
        return;
    Panel p;
    p.id = desc->id;
    p.title_key = desc->title_key ? desc->title_key : desc->id;
    p.group = desc->group && desc->group[0] ? desc->group : "other";
    p.help_key = copy(desc->help_key);
    p.audience = desc->audience;
    p.draw = desc->draw;
    p.user = desc->user;
    p.unavailable = desc->unavailable;
    p.flags = desc->flags;
    put(registry().panels, std::move(p));
}

void zdbg_remove_panel(const char *id) {
    std::vector<Panel> &list = registry().panels;
    list.erase(std::remove_if(list.begin(), list.end(), [id](const Panel &p) { return id && p.id == id; }),
               list.end());
}

void zdbg_add_layout(const char *id, const char *title_key, const char *panel_ids) {
    if (!id)
        return;
    std::vector<zdbg_registry::Layout> &list = registry().layouts;
    zdbg_registry::Layout *layout = nullptr;
    for (zdbg_registry::Layout &l : list) {
        if (l.id == id)
            layout = &l;
    }
    if (!layout) {
        list.push_back({id, title_key ? title_key : id, {}});
        layout = &list.back();
    }
    std::string word;
    for (const char *c = panel_ids ? panel_ids : "";; c++) {
        if (*c == ',' || *c == 0) {
            if (!word.empty())
                layout->panels.push_back(word);
            word.clear();
            if (*c == 0)
                break;
        } else if (!std::isspace(static_cast<unsigned char>(*c))) {
            word += *c;
        }
    }
}

void zdbg_register_panel(ZdbgOverlay *, const char *name, void (*draw)(void *user), void *user) {
    ZdbgPanelDesc desc = {};
    desc.id = name;
    desc.title_key = name;
    desc.group = "other";
    desc.audience = ZDBG_FOR_DEVELOPER;
    desc.draw = draw;
    desc.user = user;
    zdbg_add_panel(&desc);
}

/* ---- Actions ---- */

void zdbg_add_action(const ZdbgActionDesc *desc) {
    if (!desc || !desc->id || !desc->run)
        return;
    Action a;
    a.id = desc->id;
    a.label_key = desc->label_key ? desc->label_key : desc->id;
    a.help_key = copy(desc->help_key);
    a.audience = desc->audience;
    for (int i = 0; i < desc->param_count && desc->params; i++) {
        Param p;
        p.name = copy(desc->params[i].name);
        p.kind = desc->params[i].kind;
        p.min = desc->params[i].min;
        p.max = desc->params[i].max;
        p.default_value = desc->params[i].default_value;
        p.choices = desc->params[i].choices;
        a.params.push_back(std::move(p));
    }
    a.safe_point = desc->safe_point;
    a.unavailable = desc->unavailable;
    a.run = desc->run;
    a.user = desc->user;
    a.flags = desc->flags;
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    put(r.actions, std::move(a));
}

int zdbg_action_submit(const char *line, ZdbgSource source, char *error, size_t size) {
    write(error, size, "%s", "");
    std::vector<std::string> words;
    if (!line || !split_words(line, &words)) {
        write(error, size, "%s", "a double quote is not closed");
        return Z_ERROR_INVALID_ARGUMENT;
    }
    Request q;
    q.line = line;
    q.source = source;
    size_t next = 0;
    if (next < words.size() && words[next][0] == '@') {
        long long frame = 0;
        if (words[next] == "@ready")
            q.when_ready = true;
        else if (parse_int(words[next].substr(1), &frame) && frame >= 0)
            q.not_before = static_cast<uint64_t>(frame);
        else {
            write(error, size, "'%s' is neither @ready nor @ and a frame number", words[next].c_str());
            return Z_ERROR_INVALID_ARGUMENT;
        }
        next++;
    }
    if (next >= words.size()) {
        write(error, size, "%s", "no action is named");
        return Z_ERROR_INVALID_ARGUMENT;
    }
    q.id = words[next++];
    Action a;
    if (!zdbg_registry::find_action(q.id, &a)) {
        write(error, size, "there is no action '%s' (the console's list shows them)", q.id.c_str());
        return Z_ERROR_NOT_FOUND;
    }
    if ((a.flags & ZDBG_CHANGES_GAME) && source == ZDBG_FROM_OVERLAY && !zdbg_game_changes_allowed()) {
        write(error, size, "the action %s changes the game, which the setting debug.tester_tools allows",
              q.id.c_str());
        return Z_ERROR_UNSUPPORTED;
    }
    q.texts.assign(a.params.size(), std::string());
    q.given.assign(a.params.size(), false);
    size_t position = 0;
    for (; next < words.size(); next++) {
        const std::string &w = words[next];
        size_t equals = w.find('=');
        size_t index = a.params.size();
        std::string value;
        if (equals != std::string::npos) {
            std::string name = w.substr(0, equals);
            value = w.substr(equals + 1);
            for (size_t i = 0; i < a.params.size(); i++) {
                if (a.params[i].name == name)
                    index = i;
            }
            if (index == a.params.size()) {
                write(error, size, "the action %s has no parameter '%s'", q.id.c_str(), name.c_str());
                return Z_ERROR_INVALID_ARGUMENT;
            }
        } else {
            while (position < a.params.size() && q.given[position])
                position++;
            index = position;
            value = w;
            if (index == a.params.size()) {
                write(error, size, "the action %s takes %d parameters, '%s' is one too many", q.id.c_str(),
                      static_cast<int>(a.params.size()), w.c_str());
                return Z_ERROR_INVALID_ARGUMENT;
            }
        }
        if (q.given[index]) {
            write(error, size, "the parameter %s is given twice", a.params[index].name.c_str());
            return Z_ERROR_INVALID_ARGUMENT;
        }
        if (!check_param(a.params[index], value, error, size))
            return Z_ERROR_INVALID_ARGUMENT;
        q.texts[index] = value;
        q.given[index] = true;
    }
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.queue.push_back(std::move(q));
    return Z_OK;
}

int zdbg_action_request(const char *line) {
    char error[256];
    int result = zdbg_action_submit(line, ZDBG_FROM_OVERLAY, error, sizeof(error));
    if (result != Z_OK)
        zlog_write(channel(), ZLOG_WARN, "the request '%s' is refused: %s", line ? line : "", error);
    return result;
}

void zdbg_actions_run_pending(ZdbgSafePoint point) {
    Registry &r = registry();
    const uint64_t frame = zrt_clock_frame_count();
    for (;;) {
        /* The first request of this point that may run now, taken out of the queue. The lock is
         * not held while it runs: an action may queue another. */
        Request q;
        Action a;
        bool found = false;
        {
            std::lock_guard<std::mutex> lock(r.mutex);
            if (r.queue.empty())
                return;
            for (size_t i = 0; i < r.queue.size() && !found; i++) {
                const Request &c = r.queue[i];
                if (c.not_before > frame)
                    continue;
                const Action *action = nullptr;
                for (const Action &e : r.actions) {
                    if (e.id == c.id)
                        action = &e;
                }
                if (action && action->safe_point != point)
                    continue;
                if (action && c.when_ready && action->unavailable && action->unavailable(action->user))
                    continue;
                if (action)
                    a = *action;
                q = c;
                r.queue.erase(r.queue.begin() + static_cast<long>(i));
                found = true;
            }
            if (!found)
                return;
        }
        char result[256] = "";
        if (a.id.empty()) {
            add_record(r, q, Z_ERROR_NOT_FOUND, "the action is no longer registered", 0);
            zlog_write(channel(), ZLOG_WARN, "%s: the action is no longer registered", q.line.c_str());
            continue;
        }
        if (const char *why = a.unavailable ? a.unavailable(a.user) : nullptr) {
            if (q.source == ZDBG_FROM_SETTINGS)
                continue;
            std::snprintf(result, sizeof(result), "not available now: %s", zstr_english(why) ? zstr_english(why) : why);
            add_record(r, q, Z_ERROR_BUSY, result, a.flags);
            zlog_write(channel(), ZLOG_WARN, "%s at frame %llu: %s", q.line.c_str(),
                       static_cast<unsigned long long>(frame), result);
            continue;
        }
        std::vector<int> values(a.params.size(), 0);
        std::vector<const char *> texts(a.params.size(), "");
        bool ok = true;
        for (size_t i = 0; i < a.params.size() && ok; i++) {
            ok = resolve_param(a, a.params[i], q.texts[i], q.given[i], &values[i], result, sizeof(result));
            texts[i] = q.texts[i].c_str();
        }
        int status = Z_ERROR_INVALID_ARGUMENT;
        if (ok) {
            status = a.run(a.user, values.data(), texts.data(), result, sizeof(result));
            if (!result[0])
                std::snprintf(result, sizeof(result), "%s", status == Z_OK ? "done" : "failed");
        }
        if (q.source == ZDBG_FROM_SETTINGS)
            continue;
        add_record(r, q, status, result, a.flags);
        zlog_write(channel(), status == Z_OK ? ZLOG_INFO : ZLOG_WARN, "%s at frame %llu%s: %s", q.line.c_str(),
                   static_cast<unsigned long long>(frame),
                   status == Z_OK && (a.flags & ZDBG_CHANGES_GAME) ? " (changes the game)" : "", result);
    }
}

int zdbg_actions_pending_count(void) {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    return static_cast<int>(r.queue.size());
}

void zdbg_actions_cancel_pending(void) {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.queue.clear();
}

int zdbg_action_record_count(void) {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    return r.records_dropped + static_cast<int>(r.records.size());
}

bool zdbg_action_record(int number, ZdbgActionRecord *out) {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    int index = number - r.records_dropped;
    if (index < 0 || index >= static_cast<int>(r.records.size()) || !out)
        return false;
    *out = r.records[static_cast<size_t>(index)];
    return true;
}

int zdbg_session_changes(void) {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    return r.changes;
}

void zdbg_note_session_change(void) {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.changes++;
}

void zdbg_set_game_changes_allowed(bool allowed) {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.changes_allowed = allowed;
}

bool zdbg_game_changes_allowed(void) {
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    return r.changes_allowed;
}

/* ---- Watch values ---- */

void zdbg_add_watch(const ZdbgWatchDesc *desc) {
    if (!desc || !desc->id || (!desc->get && !desc->text))
        return;
    Watch w;
    w.id = desc->id;
    w.label_key = desc->label_key ? desc->label_key : desc->id;
    w.group = desc->group && desc->group[0] ? desc->group : "other";
    w.desc = *desc;
    w.desc.id = nullptr;
    w.desc.label_key = nullptr;
    w.desc.group = nullptr;
    put(registry().watches, std::move(w));
}

int zdbg_watch_count(void) {
    return static_cast<int>(registry().watches.size());
}

int zdbg_watch_find(const char *id) {
    const std::vector<Watch> &list = registry().watches;
    for (size_t i = 0; i < list.size(); i++) {
        if (id && list[i].id == id)
            return static_cast<int>(i);
    }
    return -1;
}

bool zdbg_watch_read(int index, ZdbgWatchValue *out) {
    std::vector<Watch> &list = registry().watches;
    if (index < 0 || index >= static_cast<int>(list.size()) || !out)
        return false;
    Watch &w = list[static_cast<size_t>(index)];
    const ZdbgWatchDesc &d = w.desc;
    *out = ZdbgWatchValue();
    out->id = w.id.c_str();
    out->label_key = w.label_key.c_str();
    out->group = w.group.c_str();
    out->unit = d.unit;
    out->value = d.get ? d.get(d.user) : 0.0;
    if (!w.read_once || out->value > w.highest)
        w.highest = out->value;
    w.read_once = true;
    out->highest = w.highest;
    out->limit = d.limit;
    out->state = ZDBG_STATE_PLAIN;
    if (d.error_at > 0 && out->value >= d.error_at)
        out->state = ZDBG_STATE_ERROR;
    else if (d.warn_at > 0 && out->value >= d.warn_at)
        out->state = ZDBG_STATE_WARNING;
    else if (d.warn_at > 0 || d.error_at > 0)
        out->state = ZDBG_STATE_GOOD;
    if (d.text)
        d.text(d.user, out->text, sizeof(out->text));
    else
        zdbg_format_value(out->value, d.unit, out->text, sizeof(out->text));
    return true;
}

/* ---- Detectors ---- */

namespace {

/* The shared part of the detector of this id, or null. */
std::shared_ptr<DetectorShared> shared_of(const char *id) {
    if (!id)
        return nullptr;
    Registry &r = registry();
    std::lock_guard<std::mutex> lock(r.detectors_mutex);
    for (const auto &s : r.detectors_shared)
        if (s->id == id)
            return s;
    return nullptr;
}

} // namespace

void zdbg_add_detector(const ZdbgDetectorDesc *desc) {
    if (!desc || !desc->id || !desc->check)
        return;
    Detector d;
    d.id = desc->id;
    d.label_key = desc->label_key ? desc->label_key : desc->id;
    d.desc = *desc;
    d.desc.id = nullptr;
    d.desc.label_key = nullptr;
    /* A detector added again keeps its switch and its count. */
    d.shared = shared_of(desc->id);
    if (!d.shared) {
        d.shared = std::make_shared<DetectorShared>();
        d.shared->id = desc->id;
        Registry &r = registry();
        std::lock_guard<std::mutex> lock(r.detectors_mutex);
        r.detectors_shared.push_back(d.shared);
    }
    put(registry().detectors, std::move(d));
}

int zdbg_detector_set_enabled(const char *id, bool enabled) {
    for (Detector &d : registry().detectors) {
        if (id && d.id == id) {
            /* Switched on again: what it saw before it was off is stale. */
            if (!d.shared->enabled.exchange(enabled) && enabled && d.desc.reset)
                d.desc.reset(d.desc.user);
            return Z_OK;
        }
    }
    return Z_ERROR_NOT_FOUND;
}

int zdbg_detector_count(void) {
    return static_cast<int>(registry().detectors.size());
}

bool zdbg_detector_info(int index, ZdbgDetectorInfo *out) {
    const auto &list = registry().detectors;
    if (!out || index < 0 || index >= static_cast<int>(list.size()))
        return false;
    const Detector &d = list[static_cast<size_t>(index)];
    out->id = d.id.c_str();
    out->label_key = d.label_key.c_str();
    out->audience = d.desc.audience;
    out->flags = d.desc.flags;
    out->enabled = d.shared->enabled.load();
    out->fired = d.shared->fired.load();
    return true;
}

bool zdbg_detector_enabled(const char *id) {
    std::shared_ptr<DetectorShared> s = shared_of(id);
    return !s || s->enabled.load(std::memory_order_relaxed);
}

void zdbg_detector_fired(const char *id) {
    std::shared_ptr<DetectorShared> s = shared_of(id);
    if (s)
        s->fired.fetch_add(1, std::memory_order_relaxed);
}

void zdbg_detectors_run(const ZdbgDetectorContext *context) {
    for (Detector &d : registry().detectors) {
        if (!d.shared->enabled.load(std::memory_order_relaxed) ||
            (context->deterministic && (d.desc.flags & ZDBG_DETECTOR_REAL_TIME_ONLY)))
            continue;
        uint64_t period = d.desc.period_turns > 1 ? static_cast<uint64_t>(d.desc.period_turns) : 1;
        if (d.turns++ % period == 0)
            d.desc.check(d.desc.user, context);
    }
}

void zdbg_detectors_reset(void) {
    for (Detector &d : registry().detectors) {
        d.turns = 0;
        if (d.desc.reset)
            d.desc.reset(d.desc.user);
    }
}

void zdbg_content_clear(void) {
    Registry &r = registry();
    r.panels.clear();
    r.layouts.clear();
    r.watches.clear();
    r.detectors.clear();
    {
        std::lock_guard<std::mutex> lock(r.detectors_mutex);
        r.detectors_shared.clear();
    }
    std::lock_guard<std::mutex> lock(r.mutex);
    r.actions.clear();
    r.queue.clear();
    r.records.clear();
    r.records_dropped = 0;
    r.changes = 0;
    r.changes_allowed = false;
}
