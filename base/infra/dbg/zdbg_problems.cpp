/* The problems hub (zdbg_problems.h), the Problems panel, the on-screen mark and the notice. */
#include "zdbg_problems_internal.h"

#include "zdbg_registry.h"
#include "zohar/zdbg.h"
#include "zohar/zdbg_content.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zrt.h"
#include "zohar/zstr.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace {

/* How long the notice stays at the top of the window, and the mark at full size after a new
 * problem before it shrinks to a dot. */
const uint64_t kNoticeNs = 6000000000ull;
const uint64_t kMarkNs = 8000000000ull;
/* Apart from its first distinct details, a problem that keeps coming writes a line in the log at
 * most this often: the log shows that it still comes without filling up. */
const uint64_t kLogGapNs = 60000000000ull;
const char *const kReportAction = "base.problem_report";

struct Detail {
    std::string text;
    int count = 0;           /* its occurrences since it last joined the list */
    int last = 0;            /* the number of its last occurrence among those of its id */
    uint64_t last_frame = 0; /* the logic frame of its last occurrence */
};

struct Entry {
    std::string id;
    ZdbgSeverity severity = ZDBG_NOTE;
    unsigned flags = 0;
    const char *title_key = nullptr;
    const char *advice_key = nullptr;
    int count = 0;
    std::vector<Detail> details; /* the first occurrence's, which always stays, then newest first */
    int details_dropped = 0;     /* occurrences that were counted by details that gave way */
    uint64_t first_frame = 0, last_frame = 0, first_ns = 0, last_ns = 0;
    std::string first_clock, last_clock;
    std::string where;
    bool where_due = false; /* the last occurrence's place is asked for at the next turn */
    uint64_t order = 0;
    uint64_t logged_ns = 0; /* when its last line in the log was written */
};

struct Notice {
    const char *title_key = nullptr;
    uint64_t start_ns = 0;
    bool shown = false; /* started: start_ns is the time it first appeared */
};

struct Hub {
    std::mutex mutex;
    std::vector<Entry> entries;
    std::set<std::string> keys; /* the copied title and advice keys, which live as long as the process */
    uint64_t start_ns = 0;
    uint64_t (*test_clock)(void) = nullptr; /* read instead of zp_time_ns when a test sets one */
    uint64_t order = 0;
    bool where_due = false;
    void (*where)(void *, char *, size_t) = nullptr;
    void *where_user = nullptr;
    /* The mark: occurrences of warnings and errors a person has not seen yet. */
    int unseen = 0;
    ZdbgSeverity unseen_worst = ZDBG_NOTE;
    uint64_t unseen_ns = 0; /* when the last of them came */
    Notice notice;
    int notices_waiting = 0; /* notices that came while one was shown */
    int log_sink = 0;
};

Hub &hub() {
    static Hub h;
    return h;
}

uint64_t now_ns(Hub &h) {
    uint64_t now = h.test_clock ? h.test_clock() : zp_time_ns();
    if (h.start_ns == 0)
        h.start_ns = now;
    return now - h.start_ns;
}

std::string clock_text() {
    ZpDateTime t = {};
    zp_wall_clock(&t);
    char text[16];
    std::snprintf(text, sizeof(text), "%02d:%02d:%02d", t.hour, t.minute, t.second);
    return text;
}

const char *keep_key(Hub &h, const char *key) {
    if (!key)
        return nullptr;
    return h.keys.insert(key).first->c_str();
}

const char *severity_name(ZdbgSeverity s) {
    return s == ZDBG_ERROR ? "error" : s == ZDBG_WARNING ? "warning" : "note";
}

/* Records one occurrence. Returns true when it is worth a line in the log: its detail is new and
 * among the first ZDBG_PROBLEM_DETAILS_KEPT of its id, or the id has had no line for kLogGapNs. */
bool record(const ZdbgProblem *problem, const char *detail) {
    if (!problem || !problem->id)
        return false;
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    uint64_t ns = now_ns(h);
    uint64_t frame = zrt_clock_frame_count();
    Entry *e = nullptr;
    for (Entry &entry : h.entries) {
        if (entry.id == problem->id) {
            e = &entry;
            break;
        }
    }
    if (!e) {
        h.entries.emplace_back();
        e = &h.entries.back();
        e->id = problem->id;
        e->severity = problem->severity;
        e->flags = problem->flags;
        e->title_key = keep_key(h, problem->title_key ? problem->title_key : problem->id);
        e->advice_key = keep_key(h, problem->advice_key);
        e->first_frame = frame;
        e->first_ns = ns;
        e->first_clock = clock_text();
    }
    e->count++;
    e->last_frame = frame;
    e->last_ns = ns;
    e->last_clock = e->count == 1 ? e->first_clock : clock_text();
    e->order = ++h.order;
    e->where_due = true;
    h.where_due = true;
    bool fresh = false;
    std::string text = detail ? detail : "";
    auto found = std::find_if(e->details.begin(), e->details.end(), [&](const Detail &d) { return d.text == text; });
    if (found == e->details.end()) {
        if (e->details.size() < ZDBG_PROBLEM_DETAILS_KEPT) {
            fresh = true;
        } else {
            /* The list is full: the detail seen longest ago, the last one, gives way to the new
             * one. The first stays, so that the list holds how the problem began and what it has
             * been lately. */
            static_assert(ZDBG_PROBLEM_DETAILS_KEPT >= 2, "the first detail stays and another gives way");
            e->details_dropped += e->details.back().count;
            e->details.pop_back();
        }
        e->details.push_back({text, 0, 0, 0});
        found = e->details.end() - 1;
    }
    /* The first occurrence's detail keeps its place; this occurrence's moves up to number 1, ahead
     * of the others. */
    if (found != e->details.begin()) {
        std::rotate(e->details.begin() + 1, found, found + 1);
        found = e->details.begin() + 1;
    }
    found->count++;
    found->last = e->count;
    found->last_frame = frame;
    const bool line = fresh || ns - e->logged_ns >= kLogGapNs;
    if (line)
        e->logged_ns = ns;
    if (!(e->flags & ZDBG_PROBLEM_DEVELOPER) && e->severity >= ZDBG_WARNING) {
        h.unseen++;
        h.unseen_worst = std::max(h.unseen_worst, e->severity);
        h.unseen_ns = zp_time_ns();
    }
    if (e->flags & ZDBG_PROBLEM_NOTICE) {
        if (h.notice.title_key && h.notice.title_key != e->title_key && h.notice.shown)
            h.notices_waiting++;
        h.notice.title_key = e->title_key;
        h.notice.shown = false; /* starts again at its next drawing */
    }
    return line;
}

void report(const ZdbgProblem *problem, bool log, const char *format, va_list args) {
    char detail[1024] = "";
    if (format)
        std::vsnprintf(detail, sizeof(detail), format, args);
    if (record(problem, detail) && log) {
        static const int channel = zlog_channel("problem");
        zlog_write(channel, problem->severity == ZDBG_NOTE ? ZLOG_INFO : ZLOG_WARN, "%s (%s): %s", problem->id,
                   severity_name(problem->severity), detail);
    }
}

/* The log's WARN and ERROR lines, as developer problems. The lines of the problems and of the
 * assertions are reported by their own bridges. */
void log_sink(void *, int channel, int level, const char *text) {
    if (level < ZLOG_WARN || level >= ZLOG_OFF)
        return;
    const char *name = zlog_channel_name(channel);
    if (!std::strcmp(name, "problem") || !std::strcmp(name, "assert"))
        return;
    std::string id = std::string("log.") + name;
    ZdbgProblem p = {id.c_str(), level >= ZLOG_ERROR ? ZDBG_WARNING : ZDBG_NOTE, "problem.log", nullptr,
                     ZDBG_PROBLEM_DEVELOPER};
    record(&p, text);
}

void info_of(const Entry &e, ZdbgProblemInfo *out) {
    std::memset(out, 0, sizeof(*out));
    std::snprintf(out->id, sizeof(out->id), "%s", e.id.c_str());
    out->severity = e.severity;
    out->flags = e.flags;
    out->title_key = e.title_key;
    out->advice_key = e.advice_key;
    out->count = e.count;
    out->detail_count = static_cast<int>(e.details.size());
    out->first_frame = e.first_frame;
    out->last_frame = e.last_frame;
    out->first_ns = e.first_ns;
    out->last_ns = e.last_ns;
    std::snprintf(out->first_clock, sizeof(out->first_clock), "%s", e.first_clock.c_str());
    std::snprintf(out->last_clock, sizeof(out->last_clock), "%s", e.last_clock.c_str());
    std::snprintf(out->where, sizeof(out->where), "%s", e.where.c_str());
    out->order = e.order;
}

/* A copy of the entries, newest first, each with its details newest first: the detail of the last
 * occurrence comes first, beside where that occurrence happened. */
std::vector<Entry> newest_first() {
    Hub &h = hub();
    std::vector<Entry> list;
    {
        std::lock_guard<std::mutex> lock(h.mutex);
        list = h.entries;
    }
    std::stable_sort(list.begin(), list.end(), [](const Entry &a, const Entry &b) { return a.order > b.order; });
    for (Entry &e : list)
        std::sort(e.details.begin(), e.details.end(), [](const Detail &a, const Detail &b) { return a.last > b.last; });
    return list;
}

std::string format_key(const char *key, std::initializer_list<std::string> values) {
    std::vector<const char *> args;
    for (const std::string &v : values)
        args.push_back(v.c_str());
    char text[512];
    zstr_format(text, sizeof(text), key, args.data(), static_cast<int>(args.size()));
    return text;
}

std::string when_text(const Entry &e) {
    if (e.count == 1 || e.first_frame == e.last_frame)
        return format_key("problems.when", {std::to_string(e.last_frame), e.last_clock});
    return format_key("problems.when_range",
                      {std::to_string(e.first_frame), e.first_clock, std::to_string(e.last_frame), e.last_clock});
}

} // namespace

/* ---- The hub ---- */

void zdbg_problem(const ZdbgProblem *problem, const char *detail_format, ...) {
    va_list args;
    va_start(args, detail_format);
    report(problem, true, detail_format, args);
    va_end(args);
}

void zdbg_problem_v(const ZdbgProblem *problem, const char *detail_format, va_list args) {
    report(problem, true, detail_format, args);
}

void zdbg_report_save_failed(const char *detail_format, ...) {
    static const ZdbgProblem kSaveFailed = {"save.failed", ZDBG_ERROR, "problem.save_failed",
                                            "problem.save_failed.advice", ZDBG_PROBLEM_NOTICE};
    va_list args;
    va_start(args, detail_format);
    report(&kSaveFailed, true, detail_format, args);
    va_end(args);
}

void zdbg_report_script_stopped(const char *detail_format, ...) {
    static const ZdbgProblem kScriptStopped = {"script.stopped", ZDBG_ERROR, "problem.script_stopped",
                                               "problem.script_stopped.advice", ZDBG_PROBLEM_NOTICE};
    va_list args;
    va_start(args, detail_format);
    report(&kScriptStopped, true, detail_format, args);
    va_end(args);
}

void zdbg_problem_from_assert(int kind, const char *file, int line, const char *text) {
    static const ZdbgProblem kKinds[] = {
        {"invariant", ZDBG_ERROR, "problem.invariant", nullptr, 0},
        {"limit", ZDBG_WARNING, "problem.limit", "problem.limit.advice", 0},
        {"original.defect", ZDBG_NOTE, "problem.original", "problem.original.advice", 0},
    };
    if (kind < 0 || kind > 2)
        return;
    /* The file without its folders: a report holds no path of the machine that built the program. */
    const char *name = file ? file : "?";
    for (const char *c = name; *c; c++) {
        if (*c == '/' || *c == '\\')
            name = c + 1;
    }
    char detail[1024];
    std::snprintf(detail, sizeof(detail), "%s (%s:%d)", text ? text : "", name, line);
    /* A limit or a defect of the original whose text starts with its entry in the game's register
     * of the original's defects ("B5: ...", one capital and one to three digits) is a problem of
     * its own, "original.B5" or "limit.B3", so that each entry is counted apart. */
    if (kind != ZDBG_KIND_INVARIANT && text && text[0] >= 'A' && text[0] <= 'Z') {
        size_t digits = 0;
        while (digits < 3 && text[1 + digits] >= '0' && text[1 + digits] <= '9')
            digits++;
        if (digits > 0 && text[1 + digits] == ':' && text[2 + digits] == ' ') {
            std::string id =
                std::string(kKinds[kind].id, kind == ZDBG_KIND_LIMIT ? 5 : 8) + "." + std::string(text, 1 + digits);
            ZdbgProblem entry = kKinds[kind];
            entry.id = id.c_str();
            record(&entry, detail);
            return;
        }
    }
    record(&kKinds[kind], detail); /* the assertion wrote its own line in the log */
}

int zdbg_problem_counts(int counts_by_severity[3]) {
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    if (counts_by_severity) {
        counts_by_severity[0] = counts_by_severity[1] = counts_by_severity[2] = 0;
        for (const Entry &e : h.entries)
            counts_by_severity[e.severity] += e.count;
    }
    return static_cast<int>(h.entries.size());
}

int zdbg_problem_id_count(void) {
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    return static_cast<int>(h.entries.size());
}

bool zdbg_problem_info(int index, ZdbgProblemInfo *out) {
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    if (index < 0 || index >= static_cast<int>(h.entries.size()))
        return false;
    info_of(h.entries[static_cast<size_t>(index)], out);
    return true;
}

bool zdbg_problem_detail(int index, int detail, char *out, size_t size, int *count) {
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    if (index < 0 || index >= static_cast<int>(h.entries.size()))
        return false;
    const Entry &e = h.entries[static_cast<size_t>(index)];
    if (detail < 0 || detail >= static_cast<int>(e.details.size()))
        return false;
    if (out && size)
        std::snprintf(out, size, "%s", e.details[static_cast<size_t>(detail)].text.c_str());
    if (count)
        *count = e.details[static_cast<size_t>(detail)].count;
    return true;
}

int zdbg_problem_snapshot(int index, ZdbgProblemInfo *info, ZdbgProblemDetail *details, int max) {
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    if (index < 0 || index >= static_cast<int>(h.entries.size()))
        return -1;
    const Entry &e = h.entries[static_cast<size_t>(index)];
    if (info)
        info_of(e, info);
    int taken = 0;
    for (; taken < max && taken < static_cast<int>(e.details.size()); taken++) {
        const Detail &d = e.details[static_cast<size_t>(taken)];
        std::snprintf(details[taken].text, sizeof(details[taken].text), "%s", d.text.c_str());
        details[taken].count = d.count;
    }
    return taken;
}

size_t zdbg_problems_text(char *out, size_t size) {
    std::string text;
    int counts[3];
    zdbg_problem_counts(counts);
    text += "Problems: " + std::to_string(counts[2]) + " errors, " + std::to_string(counts[1]) + " warnings, " +
            std::to_string(counts[0]) + " notes";
    if (int changes = zdbg_session_changes())
        text += "; the session was changed by debug actions " + std::to_string(changes) + " times";
    text += ".\n";
    for (const Entry &e : newest_first()) {
        const char *title = zstr_english(e.title_key);
        text +=
            "\n[" + std::string(severity_name(e.severity)) + "] " + e.id + ": " + (title ? title : e.title_key) + "\n";
        if (e.count == 1)
            text += "  once, at frame " + std::to_string(e.first_frame) + " (" + e.first_clock + ")\n";
        else
            text += "  " + std::to_string(e.count) + " times, first at frame " + std::to_string(e.first_frame) + " (" +
                    e.first_clock + "), last at frame " + std::to_string(e.last_frame) + " (" + e.last_clock + ")\n";
        if (!e.where.empty())
            text += "  where: " + e.where + "\n";
        for (const Detail &d : e.details) {
            if (d.text.empty())
                continue;
            text += "  - " + d.text + " (";
            if (d.count > 1)
                text += std::to_string(d.count) + " times, last ";
            text += "at frame " + std::to_string(d.last_frame) + ")\n";
        }
        if (e.details_dropped)
            text += "  - and " + std::to_string(e.details_dropped) + " more not counted above\n";
    }
    if (out && size)
        std::snprintf(out, size, "%s", text.c_str());
    return text.size();
}

void zdbg_problems_set_where(void (*where)(void *, char *, size_t), void *user) {
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    h.where = where;
    h.where_user = user;
}

void zdbg_problems_turn(void) {
    Hub &h = hub();
    void (*where)(void *, char *, size_t);
    void *user;
    {
        std::lock_guard<std::mutex> lock(h.mutex);
        if (!h.where_due)
            return;
        h.where_due = false;
        where = h.where;
        user = h.where_user;
    }
    /* The game is asked outside the lock: it may report a problem while it answers. */
    char text[160] = "";
    if (where)
        where(user, text, sizeof(text));
    std::lock_guard<std::mutex> lock(h.mutex);
    for (Entry &e : h.entries) {
        if (e.where_due) {
            e.where = text;
            e.where_due = false;
        }
    }
}

void zdbg_problems_mark_seen(void) {
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    h.unseen = 0;
    h.unseen_worst = ZDBG_NOTE;
}

void zdbg_problems_bridge_log(bool on) {
    Hub &h = hub();
    int handle;
    {
        std::lock_guard<std::mutex> lock(h.mutex);
        handle = h.log_sink;
        h.log_sink = 0;
    }
    if (handle)
        zlog_remove_sink(handle);
    if (on) {
        handle = zlog_add_sink(log_sink, nullptr);
        std::lock_guard<std::mutex> lock(h.mutex);
        h.log_sink = handle;
    }
}

void zdbg_problems_clear(void) {
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    h.entries.clear();
    h.start_ns = 0; /* the next occurrence starts the hub's time again, from the clock in use then */
    h.order = 0;
    h.where_due = false;
    h.unseen = 0;
    h.unseen_worst = ZDBG_NOTE;
    h.unseen_ns = 0;
    h.notice = Notice();
    h.notices_waiting = 0;
}

void zdbg_problems_set_clock(uint64_t (*clock_ns)(void)) {
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    h.test_clock = clock_ns;
}

/* ---- The mark and the notice ---- */

bool zdbg_problems_marks_wanted(bool indicator) {
    Hub &h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    if (h.notice.title_key && (!h.notice.shown || zp_time_ns() - h.notice.start_ns < kNoticeNs))
        return true;
    return indicator && h.unseen > 0;
}

void zdbg_problems_draw_marks(bool indicator, float top) {
    Hub &h = hub();
    const char *notice = nullptr;
    int waiting = 0, unseen = 0;
    ZdbgSeverity worst = ZDBG_NOTE;
    bool fresh = false;
    {
        std::lock_guard<std::mutex> lock(h.mutex);
        uint64_t now = zp_time_ns();
        if (h.notice.title_key && !h.notice.shown) {
            h.notice.shown = true;
            h.notice.start_ns = now;
        }
        if (h.notice.title_key && now - h.notice.start_ns < kNoticeNs) {
            notice = h.notice.title_key;
            waiting = h.notices_waiting;
        } else if (h.notice.title_key) {
            h.notice.title_key = nullptr;
            h.notices_waiting = 0;
        }
        unseen = h.unseen;
        worst = h.unseen_worst;
        fresh = now - h.unseen_ns < kMarkNs;
    }
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const ImVec4 red(0.92f, 0.38f, 0.36f, 1.0f), yellow(0.92f, 0.78f, 0.30f, 1.0f);
    const ImGuiWindowFlags passive = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                                     ImGuiWindowFlags_NoMove;
    /* Large enough to be read over the game at any window size: a 24-pixel line at 1440 lines. */
    const float size = std::max(ImGui::GetFontSize(), viewport->Size.y / 60.0f);
    if (notice) {
        /* One line at the top centre, like a game's own message, over everything. */
        ImGui::SetNextWindowPos(
            ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->Pos.y + top + 12.0f), ImGuiCond_Always,
            ImVec2(0.5f, 0.0f));
        ImGui::SetNextWindowBgAlpha(0.88f);
        ImGui::PushStyleColor(ImGuiCol_Border, red);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 8.0f));
        ImGui::PushFont(nullptr, size);
        if (ImGui::Begin("##zdbg_notice", nullptr, passive)) {
            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            ImGui::PushStyleColor(ImGuiCol_Text, red);
            ImGui::TextUnformatted(zstr_get(notice));
            ImGui::PopStyleColor();
            if (waiting > 0) {
                ImGui::SameLine();
                ImGui::TextDisabled("(+%d)", waiting);
            }
#if defined(__ANDROID__)
            ImGui::TextDisabled("%s", zstr_get("problems.notice.hint.touch"));
#else
            ImGui::TextDisabled("%s", zstr_get("problems.notice.hint"));
#endif
        }
        ImGui::End();
        ImGui::PopFont();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }
    if (indicator && unseen > 0) {
        /* A triangle with the count in the top right corner while the problems are new, then a
         * dot until the Problems panel is opened. */
        ImDrawList *draw = ImGui::GetForegroundDrawList();
        ImU32 colour = ImGui::GetColorU32(worst >= ZDBG_ERROR ? red : yellow);
        float right = viewport->Pos.x + viewport->Size.x - 12.0f;
        float y = viewport->Pos.y + top + 10.0f;
        if (fresh) {
            char count[16];
            std::snprintf(count, sizeof(count), "%d", unseen);
            ImFont *font = ImGui::GetFont();
            ImVec2 text = font->CalcTextSizeA(size, 1e9f, 0.0f, count);
            ImVec2 mark = font->CalcTextSizeA(size * 0.8f, 1e9f, 0.0f, "!");
            float side = size * 1.3f;
            float x = right - text.x - side - 10.0f;
            draw->AddRectFilled(ImVec2(x - 8.0f, y - 6.0f), ImVec2(right + 4.0f, y + side + 6.0f),
                                ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.70f)), 5.0f);
            draw->AddTriangleFilled(ImVec2(x + side * 0.5f, y), ImVec2(x + side, y + side), ImVec2(x, y + side),
                                    colour);
            draw->AddText(font, size * 0.8f, ImVec2(x + (side - mark.x) * 0.5f, y + side - mark.y - 1.0f),
                          ImGui::GetColorU32(ImVec4(0, 0, 0, 1)), "!");
            draw->AddText(font, size, ImVec2(x + side + 6.0f, y + (side - text.y) * 0.5f), colour, count);
        } else {
            float r = size * 0.3f;
            draw->AddCircleFilled(ImVec2(right - r, y + r), r, colour);
        }
    }
}

/* ---- The Problems panel ---- */

namespace {

struct PanelState {
    bool show_developer = false;
    uint64_t copied_ns = 0;
    int report_records = -1; /* the action records when the report was asked for, -1 for none */
};

PanelState &panel_state() {
    static PanelState s;
    return s;
}

ZdbgState state_of(ZdbgSeverity s) {
    return s == ZDBG_ERROR ? ZDBG_STATE_ERROR : s == ZDBG_WARNING ? ZDBG_STATE_WARNING : ZDBG_STATE_INACTIVE;
}

/* The result of the last report the panel asked for, once it ran. */
void draw_report_result(PanelState &ps) {
    if (ps.report_records < 0)
        return;
    int count = zdbg_action_record_count();
    for (int i = count - 1; i >= ps.report_records; i--) {
        ZdbgActionRecord r;
        if (zdbg_action_record(i, &r) && std::strncmp(r.line, kReportAction, std::strlen(kReportAction)) == 0) {
            ImGui::PushStyleColor(ImGuiCol_Text, r.status == Z_OK ? ImVec4(0.42f, 0.80f, 0.42f, 1.0f)
                                                                  : ImVec4(0.92f, 0.38f, 0.36f, 1.0f));
            ImGui::TextWrapped("%s", r.result);
            ImGui::PopStyleColor();
            return;
        }
    }
    ImGui::TextDisabled("%s", zstr_get("problems.save_report.waiting"));
}

void draw_problems(void *) {
    PanelState &ps = panel_state();
    zdbg_problems_mark_seen();
    int counts[3];
    zdbg_problem_counts(counts);
    ImGui::TextUnformatted(
        format_key("problems.counts", {std::to_string(counts[2]), std::to_string(counts[1]), std::to_string(counts[0])})
            .c_str());
    if (int changes = zdbg_session_changes()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.92f, 0.78f, 0.30f, 1.0f));
        ImGui::TextWrapped("%s", format_key("problems.modified", {std::to_string(changes)}).c_str());
        ImGui::PopStyleColor();
    }
    if (ImGui::Button(zstr_get("problems.save_report"))) {
        ps.report_records = zdbg_action_record_count();
        zdbg_action_request(kReportAction);
    }
    zdbg_tooltip(zstr_get("problems.save_report.help"));
    ImGui::SameLine();
    if (ImGui::Button(zstr_get("problems.copy"))) {
        size_t length = zdbg_problems_text(nullptr, 0);
        std::string text(length + 1, '\0');
        zdbg_problems_text(text.data(), text.size());
        ImGui::SetClipboardText(text.c_str());
        ps.copied_ns = zp_time_ns();
    }
    if (ps.copied_ns && zp_time_ns() - ps.copied_ns < 2000000000ull) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", zstr_get("problems.copied"));
    }
    ImGui::SameLine();
    ImGui::Checkbox(zstr_get("problems.show_developer"), &ps.show_developer);
    draw_report_result(ps);
    ImGui::Separator();

    std::vector<Entry> list = newest_first();
    bool any = false;
    if (ImGui::BeginChild("list")) {
        for (const Entry &e : list) {
            if ((e.flags & ZDBG_PROBLEM_DEVELOPER) && !ps.show_developer)
                continue;
            any = true;
            ImGui::PushID(e.id.c_str());
            zdbg_badge(zstr_get(e.severity == ZDBG_ERROR     ? "problems.severity.error"
                                : e.severity == ZDBG_WARNING ? "problems.severity.warning"
                                                             : "problems.severity.note"),
                       state_of(e.severity));
            ImGui::SameLine();
            ImGui::TextWrapped("%s", zstr_get(e.title_key));
            if (e.count > 1) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", format_key("problems.times", {std::to_string(e.count)}).c_str());
            }
            ImGui::Indent();
            ImGui::TextDisabled("%s", when_text(e).c_str());
            if (!e.where.empty())
                ImGui::TextWrapped("%s", format_key("problems.where", {e.where}).c_str());
            if (e.advice_key)
                ImGui::TextWrapped("%s", zstr_get(e.advice_key));
            bool has_details = false;
            for (const Detail &d : e.details)
                has_details = has_details || !d.text.empty();
            if (has_details && ImGui::TreeNode("details", "%s (%s)", zstr_get("problems.details"), e.id.c_str())) {
                ImGui::PushTextWrapPos(0.0f);
                for (const Detail &d : e.details) {
                    if (d.text.empty())
                        continue;
                    if (d.count > 1)
                        ImGui::TextDisabled("%s (x%d)", d.text.c_str(), d.count);
                    else
                        ImGui::TextDisabled("%s", d.text.c_str());
                }
                if (e.details_dropped)
                    ImGui::TextDisabled(
                        "%s", format_key("problems.more_details", {std::to_string(e.details_dropped)}).c_str());
                ImGui::PopTextWrapPos();
                ImGui::TreePop();
            }
            ImGui::Unindent();
            ImGui::Spacing();
            ImGui::PopID();
        }
        if (!any)
            ImGui::TextDisabled("%s", zstr_get("problems.none"));
    }
    ImGui::EndChild();
}

} // namespace

void zdbg_problems_register_panels(void) {
    ZdbgPanelDesc panel = {};
    panel.id = "base.problems";
    panel.title_key = "problems.title";
    panel.group = ZDBG_GROUP_PROBLEMS;
    panel.audience = ZDBG_FOR_TESTER;
    panel.help_key = "problems.help";
    panel.draw = draw_problems;
    zdbg_add_panel(&panel);
    zdbg_add_layout("tester", "overlay.layout.tester", "base.problems");
    zdbg_log_panel_register();
}
