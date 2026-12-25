/* The log file of each start and the problem report (problem_report.h). */
#include "problem_report.h"
#include "ui_strings.h"

#include "zohar/zdbg_content.h"
#include "zohar/zdbg_problems.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zp.h"
#include "zohar/zr_gpu.h"
#include "zohar/zrt.h"
#include "zohar/zstr.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/utsname.h>
#endif
#if defined(__ANDROID__)
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#ifndef ZOHAR_VERSION
#define ZOHAR_VERSION "unknown"
#endif

namespace {

std::string g_log_path;
ProblemReportSources g_sources;

/* The logs and reports kept of earlier runs: the log of this run and three before it. */
const int kOlderLogs = 3;

std::string read_file(const std::string &path, bool *ok) {
    std::string text;
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (ok)
        *ok = f != nullptr;
    if (!f)
        return text;
    char buffer[65536];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
        text.append(buffer, n);
    std::fclose(f);
    return text;
}

bool write_file(const std::string &path, const std::string &content) {
    std::FILE *f = std::fopen(path.c_str(), "wb");
    if (!f)
        return false;
    bool written = std::fwrite(content.data(), 1, content.size(), f) == content.size();
    return std::fclose(f) == 0 && written;
}

void replace_all(std::string &text, const std::string &from, const std::string &to) {
    if (from.empty())
        return;
    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
        text.replace(at, from.size(), to);
}

bool is_separator(char c) {
    return c == '/' || c == '\\';
}

/* Replaces name where it is a whole folder of a path: after a separator, and before a separator
 * or the end of the path. */
void replace_folder_name(std::string &text, const std::string &name, const std::string &to) {
    if (name.size() < 2)
        return;
    for (size_t at = text.find(name); at != std::string::npos; at = text.find(name, at + 1)) {
        size_t end = at + name.size();
        bool before = at > 0 && is_separator(text[at - 1]);
        bool after = end == text.size() || is_separator(text[end]) || std::strchr(" \t\r\n'\":;,)", text[end]);
        if (before && after) {
            text.replace(at, name.size(), to);
            at += to.size() - 1;
        }
    }
}

/* The facts about the computer and the build that a developer needs to read a report: no name of
 * the person or of the computer. */
std::string machine_facts() {
    std::string text;
    char line[512];
    std::snprintf(line, sizeof(line), "program: %s %s, %s build, %d-bit, compiled by %s\n", kProgramName, ZOHAR_VERSION,
#ifdef NDEBUG
                  "optimised",
#else
                  "development",
#endif
                  static_cast<int>(sizeof(void *) * 8),
#if defined(__clang__)
                  "Clang " __clang_version__
#elif defined(__GNUC__)
                  "GCC " __VERSION__
#elif defined(_MSC_VER)
                  "Microsoft C++"
#else
                  "an unknown compiler"
#endif
    );
    text += line;
    std::snprintf(line, sizeof(line), "system: %s", SDL_GetPlatform());
    text += line;
#if defined(__unix__) || defined(__APPLE__)
    struct utsname names = {};
    if (uname(&names) == 0) {
        std::snprintf(line, sizeof(line), ", %s %s on %s", names.sysname, names.release, names.machine);
        text += line;
    }
#endif
    text += "\n";
    std::string cpu;
#if defined(__linux__)
    bool ok = false;
    std::string info = read_file("/proc/cpuinfo", &ok);
    size_t at = info.find("model name");
    if (at != std::string::npos) {
        size_t colon = info.find(':', at), end = info.find('\n', at);
        if (colon != std::string::npos && colon < end)
            cpu = info.substr(colon + 2, end - colon - 2);
    }
#endif
    std::snprintf(line, sizeof(line), "processor: %s, %d logical cores\nmemory: %d MiB\n",
                  cpu.empty() ? "unknown" : cpu.c_str(), SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM());
    text += line;
    if (g_sources.render) {
        ZrGpuInfo gpu = {};
        zr_gpu_get_info(zr_context_gpu(g_sources.render), &gpu);
        std::snprintf(line, sizeof(line), "graphics: %s (%s), graphics errors so far: %llu\n", gpu.adapter, gpu.backend,
                      static_cast<unsigned long long>(zr_gpu_error_count(zr_context_gpu(g_sources.render))));
        text += line;
    }
    ZpDisplayInfo displays[8];
    int count = zp_display_list(displays, 8);
    for (int i = 0; i < count && i < 8; i++) {
        std::snprintf(line, sizeof(line), "display %d: %dx%d at %.2f Hz\n", i, displays[i].width, displays[i].height,
                      static_cast<double>(displays[i].refresh_millihertz) / 1000.0);
        text += line;
    }
    std::snprintf(line, sizeof(line), "interface language: %s\n", zstr_language());
    text += line;
    return text;
}

/* Where the play is and what the session went through. */
std::string game_facts() {
    std::string text;
    char line[512];
    if (g_sources.game) {
        std::snprintf(line, sizeof(line), "game: %s\n", g_sources.game->id);
        text += line;
    }
    char where[256] = "";
    problem_where_text(g_sources.game, where, sizeof(where));
    text += std::string("where: ") + (where[0] ? where : "the game does not say") + "\n";
    if (g_sources.game && g_sources.game->state_text) {
        char state[256] = "";
        g_sources.game->state_text(state, sizeof(state), 1);
        text += std::string("state: ") + state + "\n";
    }
    if (g_sources.game && g_sources.game->stats_text) {
        char counters[256] = "";
        g_sources.game->stats_text(counters, sizeof(counters));
        text += std::string("counters: ") + counters + "\n";
    }
    std::snprintf(line, sizeof(line), "logic frames: %llu\n", static_cast<unsigned long long>(zrt_clock_frame_count()));
    text += line;
    int changes = zdbg_session_changes();
    std::snprintf(line, sizeof(line), "changes made by debug actions: %d%s\n", changes,
                  changes ? " (a problem may come from them)" : "");
    text += line;
    int records = zdbg_action_record_count();
    if (records > 0)
        text += "\ndebug actions, oldest first:\n";
    for (int i = 0; i < records; i++) {
        ZdbgActionRecord r;
        if (zdbg_action_record(i, &r)) {
            std::snprintf(line, sizeof(line), "  frame %llu: %s -> %s\n", static_cast<unsigned long long>(r.frame),
                          r.line, r.result);
            text += line;
        }
    }
    return text;
}

/* A new folder for the report in the data folder, named by the date and time. */
std::string report_folder() {
    char data[1024];
    if (zp_path(ZP_PATH_USER_DATA, data, sizeof(data)) != Z_OK)
        return "";
    std::string parent = std::string(data) + "problem_reports/";
    if (!SDL_CreateDirectory(parent.c_str()))
        return "";
    ZpDateTime t = {};
    zp_wall_clock(&t);
    char name[64];
    std::snprintf(name, sizeof(name), "report-%04d-%02d-%02d-%02d%02d%02d", t.year, t.month, t.day, t.hour, t.minute,
                  t.second);
    for (int n = 1; n < 1000; n++) {
        std::string folder = parent + name + (n > 1 ? "-" + std::to_string(n) : "") + "/";
        SDL_PathInfo info;
        if (SDL_GetPathInfo(folder.c_str(), &info))
            continue;
        return SDL_CreateDirectory(folder.c_str()) ? folder : "";
    }
    return "";
}

bool write_window_picture(const std::string &path) {
    if (!g_sources.render)
        return false;
    int width = 0, height = 0;
    if (zr_context_read_window(g_sources.render, &width, &height, nullptr) != Z_OK || width <= 0 || height <= 0)
        return false;
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4);
    if (zr_context_read_window(g_sources.render, &width, &height, rgba.data()) != Z_OK)
        return false;
    std::vector<uint8_t> rgb(static_cast<size_t>(width) * height * 3);
    for (size_t i = 0, j = 0; i < rgba.size(); i += 4, j += 3)
        std::memcpy(&rgb[j], &rgba[i], 3);
    return stbi_write_png(path.c_str(), width, height, 3, rgb.data(), width * 3) != 0;
}

/* After the line that names the program. */
const char kReadme[] =
    "\n"
    "It was written on this computer and nothing was sent anywhere. To report the problem, send this folder\n"
    "by hand (as a zip file, for example) to the people you test for, with a few words on what you did just\n"
    "before.\n"
    "\n"
    "What is in it:\n"
    "  problems.txt   the problems of the session, newest first, with when and where they happened\n"
    "  game.txt       where the play was, and the debug actions of the session\n"
    "  machine.txt    the program's version and build, the system, the processor, the memory, the graphics\n"
    "                 card and the displays\n"
    "  settings.toml  the settings of the session\n"
    "  log.txt        the program's log of this run until now\n"
    "  window.png     a picture of the window when the report was written\n"
    "\n"
    "Your home folder is written as ~ and your user name as USER. The report holds nothing of the game's\n"
    "data beyond the picture of the window.\n";

/* base.problem_report: writes the folder. */
/* The game's memory as a tester's state: the committed bytes of the game range, as pages of 4096 bytes with the
 * all-zero ones left out. Only while the game's threads are held (zrt_clock_holding), so no page is half written. File:
 * "ZSTATE01", base address, committed bytes, logic frame (each u64), then per page its index (u64) and its bytes. Raw:
 * the host pointers inside are those of the run that wrote it. */
bool write_state_file(const std::string &path) {
    ZmemInfo info = {};
    zmem_info(&info);
    const uint8_t *base = static_cast<const uint8_t *>(zmem_range_base());
    std::FILE *f = std::fopen(path.c_str(), "wb");
    if (!f)
        return false;
    const uint64_t head[3] = {reinterpret_cast<uint64_t>(base), info.committed_bytes, zrt_clock_frame_count()};
    bool ok = std::fwrite("ZSTATE01", 1, 8, f) == 8 && std::fwrite(head, 8, 3, f) == 3;
    const size_t page = 4096;
    for (size_t at = 0; ok && at < info.committed_bytes; at += page) {
        size_t n = std::min(page, static_cast<size_t>(info.committed_bytes) - at);
        const uint8_t *p = base + at;
        bool zero = true;
        for (size_t i = 0; i < n && zero; i++)
            zero = p[i] == 0;
        if (zero)
            continue;
        uint64_t index = at / page;
        ok = std::fwrite(&index, 8, 1, f) == 1 && std::fwrite(p, 1, n, f) == n;
    }
    return std::fclose(f) == 0 && ok;
}

/* The settings file without the name of the player's RetroAchievements account, which is nobody else's business. */
std::string without_account(const std::string &settings) {
    static const char kName[] = "achievements.user";
    std::string kept;
    for (size_t at = 0; at < settings.size();) {
        const size_t newline = settings.find('\n', at);
        const size_t end = newline == std::string::npos ? settings.size() : newline + 1;
        if (settings.compare(at, sizeof(kName) - 1, kName) != 0)
            kept.append(settings, at, end - at);
        at = end;
    }
    return kept;
}

int save_report(const char *note, bool with_state, char *result, size_t size) {
    std::string folder = report_folder();
    if (folder.empty()) {
        const char *args[] = {"problem_reports"};
        zstr_format(result, size, "problems.report.failed", args, 1);
        return Z_ERROR_IO;
    }
    zlog_write(g_sources.log, ZLOG_INFO, "a problem report is written in %s", folder.c_str());
    zlog_flush();
    bool ok = true;
    ZpDateTime t = {};
    zp_wall_clock(&t);
    char head[256];
    std::snprintf(head, sizeof(head), "Written on %04d-%02d-%02d at %02d:%02d:%02d, at logic frame %llu.\n", t.year,
                  t.month, t.day, t.hour, t.minute, t.second, static_cast<unsigned long long>(zrt_clock_frame_count()));
    std::string readme = std::string("A problem report of ") + kProgramName + ".\n" + kReadme + "\n" + head;
    if (note && note[0])
        readme += std::string("\nThe tester's note: ") + note + "\n";
    if (with_state)
        readme +=
            "\nstate.zstate holds the game's memory at the logic frame above, taken while the game's threads were "
            "held (format in app/problem_report.cpp, write_state_file). It is raw: the host pointers inside are "
            "those of this run, and nothing loads it yet.\n";
    ok = write_file(folder + "README.txt", problem_report_scrub(readme)) && ok;
    size_t length = zdbg_problems_text(nullptr, 0);
    std::string problems(length + 1, '\0');
    zdbg_problems_text(problems.data(), problems.size());
    problems.resize(length);
    ok = write_file(folder + "problems.txt", problem_report_scrub(problems)) && ok;
    ok = write_file(folder + "game.txt", problem_report_scrub(game_facts())) && ok;
    ok = write_file(folder + "machine.txt", problem_report_scrub(machine_facts())) && ok;
    if (g_sources.settings) {
        std::string path = folder + "settings.toml";
        if (zcfg_save(g_sources.settings, path.c_str()) == Z_OK)
            ok = write_file(path, problem_report_scrub(without_account(read_file(path, nullptr)))) && ok;
        else
            ok = false;
    }
    if (!g_log_path.empty()) {
        bool read = false;
        std::string log = read_file(g_log_path, &read);
        ok = read && write_file(folder + "log.txt", problem_report_scrub(log)) && ok;
    }
    ok = write_window_picture(folder + "window.png") && ok;
    if (with_state)
        ok = zrt_clock_holding() && write_state_file(folder + "state.zstate") && ok;
    const char *args[] = {folder.c_str()};
    zstr_format(result, size, ok ? "problems.report.saved" : "problems.report.partly", args, 1);
    return ok ? Z_OK : Z_ERROR_IO;
}

int run_report(void *, const int *, const char *const *texts, char *result, size_t size) {
    return save_report(texts && texts[0] ? texts[0] : "", false, result, size);
}

/* base.problem: a problem made up for a test of the panel, the mark and the notice. */
int run_test_problem(void *, const int *values, const char *const *texts, char *result, size_t size) {
    const char *detail = texts[2][0] ? texts[2] : "made by base.problem";
    if (values[0] == 1) {
        zdbg_report_save_failed("%s", detail);
    } else if (values[0] == 2) {
        zdbg_report_script_stopped("%s", detail);
    } else {
        static const char *const kIds[] = {"test.note", "test.warning", "test.error"};
        ZdbgProblem p = {kIds[values[1]], static_cast<ZdbgSeverity>(values[1]), "problem.test", nullptr, 0};
        zdbg_problem(&p, "%s", detail);
    }
    std::snprintf(result, size, "a test problem was reported");
    return Z_OK;
}

int kind_choices(void *, ZdbgChoice *out, int max) {
    static const ZdbgChoice kKinds[] = {{0, "test", nullptr}, {1, "save", nullptr}, {2, "script", nullptr}};
    for (int i = 0; i < max && i < 3; i++)
        out[i] = kKinds[i];
    return 3;
}

int severity_choices(void *, ZdbgChoice *out, int max) {
    static const ZdbgChoice kSeverities[] = {{0, "note", nullptr}, {1, "warning", nullptr}, {2, "error", nullptr}};
    for (int i = 0; i < max && i < 3; i++)
        out[i] = kSeverities[i];
    return 3;
}

#if defined(__ANDROID__)
/* The error stream goes to a file beside the log: a library that gives up says why there (the graphics library before
 * it ends the program), and Android throws the stream away. Written without a buffer, so that the last words are in the
 * file when the process ends. The runs follow one another in it, each after a line with its time: the launcher looks
 * for the reason of a crash after its own next start (android/: CrashWatch). */
void keep_error_stream(const std::string &path) {
    struct stat before = {};
    const bool large = stat(path.c_str(), &before) == 0 && before.st_size > 64 * 1024;
    const int file = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | (large ? O_TRUNC : 0), 0600);
    if (file < 0)
        return;
    if (dup2(file, STDERR_FILENO) >= 0)
        dprintf(STDERR_FILENO, "--- run %lld\n", static_cast<long long>(std::time(nullptr)));
    close(file);
}
#endif

} // namespace

void log_file_start(const char *name, int log) {
    if (!g_log_path.empty())
        return;
    zdbg_log_ring_start();
    zlog_set_frame_source(zrt_clock_frame_count);
    char data[1024];
    if (zp_path(ZP_PATH_USER_DATA, data, sizeof(data)) != Z_OK)
        return;
    std::string folder = std::string(data) + "logs/";
    char path[1100] = "";
    if (!SDL_CreateDirectory(folder.c_str()) ||
        zlog_open_run_file(folder.c_str(), name, kOlderLogs, path, sizeof(path)) < 0) {
        zlog_write(log, ZLOG_WARN, "the log file cannot be written in %s", folder.c_str());
        return;
    }
    g_log_path = path;
#if defined(__ANDROID__)
    keep_error_stream(folder + name + ".errors.txt");
#endif
    zlog_write(log, ZLOG_INFO, "the log of this run is written to %s", path);
    char device[160];
    if (zp_device_state(device, sizeof(device)))
        zlog_write(log, ZLOG_INFO, "the device: %s", device);
}

const std::string &log_file_path() {
    return g_log_path;
}

std::string problem_report_scrub(const std::string &text) {
    std::string out = text;
    for (const char *variable : {"HOME", "USERPROFILE"}) {
        const char *home = std::getenv(variable);
        if (!home || std::strlen(home) < 2)
            continue;
        std::string prefix = home;
        while (prefix.size() > 1 && is_separator(prefix.back()))
            prefix.pop_back();
        replace_all(out, prefix, "~");
    }
    for (const char *variable : {"USER", "USERNAME", "LOGNAME"}) {
        const char *name = std::getenv(variable);
        if (name)
            replace_folder_name(out, name, "USER");
    }
    return out;
}

void problem_where_text(const ZGameModule *game, char *out, size_t size) {
    if (!out || !size)
        return;
    out[0] = 0;
    if (!game)
        return;
    if (game->where_text) {
        game->where_text(out, static_cast<int>(size));
    } else if (game->state_text) {
        game->state_text(out, static_cast<int>(size), 1);
    } else if (game->stats_text) {
        /* The part of the statistics line that names the game's state. */
        char counters[256] = "";
        game->stats_text(counters, sizeof(counters));
        std::string state = counters;
        state = state.substr(0, state.find('|'));
        while (!state.empty() && state.back() == ' ')
            state.pop_back();
        std::snprintf(out, size, "game state %s", state.c_str());
    }
}

int problem_report_save(const char *note, bool with_state, char *result, size_t size) {
    return save_report(note, with_state, result, size);
}

void problem_report_register(const ProblemReportSources &sources) {
    g_sources = sources;
    static const ZdbgParam kReportParams[] = {{"note", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr}};
    ZdbgActionDesc action = {};
    action.id = "base.problem_report";
    action.label_key = "problems.save_report";
    action.help_key = "problems.save_report.help";
    action.audience = ZDBG_FOR_TESTER;
    action.params = kReportParams;
    action.param_count = 1;
    action.run = run_report;
    zdbg_add_action(&action);
    static const ZdbgParam kTestParams[] = {
        {"kind", ZDBG_PARAM_CHOICE, 0, 0, 0, kind_choices},
        {"severity", ZDBG_PARAM_CHOICE, 0, 0, 1, severity_choices},
        {"text", ZDBG_PARAM_TEXT, 0, 0, 0, nullptr},
    };
    action = {};
    action.id = "base.problem";
    action.label_key = "Report a test problem";
    action.help_key = "Reports a problem made up for a test of the Problems panel, the mark and the notice: "
                      "kind=test with severity=note, warning or error, kind=save for a save that failed, "
                      "kind=script for a script that stopped (both show the notice). text= gives its details.";
    action.audience = ZDBG_FOR_DEVELOPER;
    action.params = kTestParams;
    action.param_count = 3;
    action.run = run_test_problem;
    zdbg_add_action(&action);
}
