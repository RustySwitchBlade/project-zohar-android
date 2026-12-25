/* The program's interface strings and the choice of the language. */
#include "strings/english.h"
#include "ui_strings.h"

#include "input_options.h"

#include "zohar/zi.h"
#include "zohar/zlog.h"
#include "zohar/zr_gpu.h"
#include "zohar/zp.h"
#include "zohar/zstr.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <system_error>

namespace {

const char kLanguageFolder[] = "lang";

/* The folders that may hold language files, the user's first. */
std::vector<std::string> language_folders() {
    std::vector<std::string> folders;
    char folder[1024];
    if (zp_path(ZP_PATH_CONFIG, folder, sizeof(folder)) == Z_OK)
        folders.push_back(std::string(folder) + kLanguageFolder + "/");
    if (zp_path(ZP_PATH_EXECUTABLE, folder, sizeof(folder)) == Z_OK)
        folders.push_back(std::string(folder) + kLanguageFolder + "/");
    return folders;
}

/* A language code is letters, digits, '-' and '_': it names a file. */
bool valid_code(const std::string &code) {
    if (code.empty() || code.size() > 32)
        return false;
    for (char c : code) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_')
            return false;
    }
    return true;
}

void log_problem(void *user, int problem, const char *key, int line, const char *message) {
    int log = *static_cast<int *>(user);
    if (key[0])
        zlog_write(log, ZLOG_WARN, "language file, line %d, '%s': %s", line, key, message);
    else
        zlog_write(log, ZLOG_WARN, "language file, line %d: %s", line, message);
    (void)problem;
}

void print_problem(void *, int problem, const char *key, int line, const char *message) {
    static const char *const kKinds[] = {"syntax",      "not text",    "empty",    "placeholders",
                                         "unknown key", "missing key", "not UTF-8"};
    const char *kind = problem >= 0 && problem < 7 ? kKinds[problem] : "problem";
    if (line > 0)
        std::printf("%s: line %d: %s: %s\n", kind, line, key, message);
    else
        std::printf("%s: %s: %s\n", kind, key, message);
}

/* Writes a TOML basic string. */
std::string quoted(const char *text) {
    std::string out = "\"";
    for (const char *c = text; *c; c++) {
        switch (*c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\t': out += "\\t"; break;
        default: out += *c;
        }
    }
    return out + "\"";
}

} // namespace

void ui_strings_register() {
    static std::once_flag once;
    std::call_once(once, [] { lang_english_register(); });
}

const char *ui_text(const char *key) {
    return zstr_get(key);
}

std::string ui_format(const char *key, const std::vector<std::string> &args) {
    std::vector<const char *> pointers;
    pointers.reserve(args.size());
    for (const std::string &a : args)
        pointers.push_back(a.c_str());
    std::string out(256, '\0');
    size_t n = zstr_format(out.data(), out.size(), key, pointers.data(), static_cast<int>(pointers.size()));
    if (n >= out.size()) {
        out.resize(n + 1);
        zstr_format(out.data(), out.size(), key, pointers.data(), static_cast<int>(pointers.size()));
    }
    out.resize(n);
    return out;
}

std::string ui_format(const char *key, std::initializer_list<std::string> args) {
    return ui_format(key, std::vector<std::string>(args));
}

namespace {

/* The English text of a key with {1}, {2} and on replaced by the arguments. */
std::string english_format(const char *key, const std::vector<std::string> &args) {
    std::string out;
    const char *text = zstr_english(key);
    for (const char *p = text ? text : key; *p; p++) {
        if (p[0] == '{' && p[1] >= '1' && p[1] <= '9' && p[2] == '}') {
            const size_t i = static_cast<size_t>(p[1] - '1');
            if (i < args.size())
                out += args[i];
            p += 2;
        } else {
            out += *p;
        }
    }
    return out;
}

} // namespace

std::string ui_gpu_failure_text(bool english) {
    ZrGpuFailure f;
    zr_gpu_last_failure(&f);
    const char *reason_key = f.reason == ZR_GPU_FAIL_LIBRARY   ? "gpu.reason.library"
                             : f.reason == ZR_GPU_FAIL_SURFACE ? "gpu.reason.surface"
                             : f.reason == ZR_GPU_FAIL_FEATURE ? "gpu.reason.feature"
                             : f.reason == ZR_GPU_FAIL_DEVICE  ? "gpu.reason.device"
                             : f.reason == ZR_GPU_FAIL_SHADER_COMPILER ? "gpu.reason.shader_compiler"
                                                               : "gpu.reason.no_adapter";
    const std::vector<std::string> reason_args = {f.adapter, f.backend, f.feature};
#ifdef __ANDROID__
    const char *const english_key = "gpu.cannot_run.touch"; /* what ui_format finds by itself */
#else
    const char *const english_key = "gpu.cannot_run";
#endif
    if (english)
        return english_format(english_key, {english_format(reason_key, reason_args)});
    return ui_format("gpu.cannot_run", {ui_format(reason_key, {f.adapter, f.backend, f.feature})});
}

std::string ui_label(const char *key, const char *id) {
    return std::string(zstr_get(key)) + "###" + id;
}

std::string ui_option_text_key(const ZcfgOption *o) {
    const char *key = zcfg_description_key(o);
    return key ? std::string(key) : std::string("settings.") + zcfg_key(o);
}

/* The key of the words for a phone, which has no keyboard to name keys of, where the texts have some. */
static std::string for_this_device(std::string key) {
#if defined(__ANDROID__)
    if (const std::string touch = key + ".touch"; zstr_known(touch.c_str()))
        return touch;
#endif
    return key;
}

std::string ui_option_label(const ZcfgOption *o) {
    std::string key = for_this_device(ui_option_text_key(o) + ".label");
    return zstr_known(key.c_str()) ? zstr_get(key.c_str()) : zcfg_key(o);
}

std::string ui_option_description(const ZcfgOption *o) {
    std::string key = for_this_device(ui_option_text_key(o));
    return zstr_known(key.c_str()) ? zstr_get(key.c_str()) : "";
}

std::string ui_option_choice(const ZcfgOption *o, int value) {
    const char *name = zcfg_enum_name(o, value);
    if (!name)
        return "?";
    std::string key = ui_option_text_key(o) + ".choice." + name;
    return zstr_known(key.c_str()) ? zstr_get(key.c_str()) : name;
}

void ui_register_option_strings(ZcfgRegistry *r) {
    /* A choice without a text of its own in the English file is shown by its name. */
    for (int i = 0; i < zcfg_count(r); i++) {
        ZcfgOption *o = zcfg_at(r, i);
        std::string key = ui_option_text_key(o);
        for (int v = 0; zcfg_enum_name(o, v); v++) {
            std::string choice = key + ".choice." + zcfg_enum_name(o, v);
            if (!zstr_known(choice.c_str()))
                zstr_add(choice.c_str(), zcfg_enum_name(o, v));
        }
    }
}

void ui_register_options(ZcfgRegistry *r, UiOptions *o) {
    ZcfgMeta now = {"settings.ui.language", ZCFG_APPLY_NOW};
    o->language = zcfg_register_string(r, "ui.language", "auto", &now);
    now.description_key = "settings.ui.font";
    o->font = zcfg_register_string(r, "ui.font", "", &now);
    now.description_key = "settings.ui.font_size";
    o->font_size = zcfg_register_int(r, "ui.font_size", 0, 0, 12, &now);
    static const char *const kLauncherWindows[] = {"windowed", "fullscreen"};
    now.description_key = "settings.ui.launcher_window";
    o->launcher_window = zcfg_register_enum(r, "ui.launcher_window", UI_LAUNCHER_WINDOWED, kLauncherWindows, 2, &now);
}

std::vector<UiLanguage> ui_languages() {
    std::vector<UiLanguage> languages = {
        {"en", zstr_english("language.name") ? zstr_english("language.name") : "English", ""}};
    for (const std::string &folder : language_folders()) {
        std::error_code ec;
        for (const auto &entry : std::filesystem::directory_iterator(folder, ec)) {
            if (entry.path().extension() != ".toml")
                continue;
            std::string code = entry.path().stem().string();
            if (!valid_code(code))
                continue;
            if (code == "en") {
                /* An English file beside the program or in the settings folder replaces the
                 * built-in texts, the user's file first. */
                if (languages.front().path.empty())
                    languages.front().path = entry.path().string();
                continue;
            }
            bool known = false;
            for (const UiLanguage &l : languages)
                known = known || l.code == code;
            if (known)
                continue; /* the user's file of a code wins */
            char name[128];
            std::string path = entry.path().string();
            if (zstr_file_language_name(path.c_str(), name, sizeof(name)) != Z_OK)
                std::snprintf(name, sizeof(name), "%s", code.c_str());
            languages.push_back({code, name, path});
        }
    }
    std::sort(languages.begin() + 1, languages.end(),
              [](const UiLanguage &a, const UiLanguage &b) { return a.code < b.code; });
    return languages;
}

UiLanguage ui_resolve_language(const char *setting, const char *system_languages) {
    std::vector<UiLanguage> languages = ui_languages();
    auto normalize = [](std::string code) {
        for (char &c : code) {
            if (c == '-')
                c = '_';
            else if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        }
        return code;
    };
    auto find = [&](const std::string &code) -> const UiLanguage * {
        const std::string want = normalize(code);
        for (const UiLanguage &l : languages) {
            if (normalize(l.code) == want)
                return &l;
        }
        return nullptr;
    };
    std::string wanted = setting ? setting : "auto";
    if (wanted != "auto") {
        const UiLanguage *l = find(wanted);
        return l ? *l : languages.front();
    }
    /* Each of the system's languages with its region, then without it: es_MX, then es. */
    std::string list = system_languages ? system_languages : "";
    size_t at = 0;
    while (at < list.size()) {
        size_t end = list.find(',', at);
        if (end == std::string::npos)
            end = list.size();
        std::string code = list.substr(at, end - at);
        at = end + 1;
        if (const UiLanguage *l = find(code))
            return *l;
        size_t region = code.find_first_of("_-");
        if (region != std::string::npos) {
            if (const UiLanguage *l = find(code.substr(0, region)))
                return *l;
        }
    }
    return languages.front();
}

std::string ui_apply_language(const char *setting, int log) {
    char system[256] = "";
    zp_preferred_languages(system, sizeof(system));
    UiLanguage language = ui_resolve_language(setting, system);
    if (setting && std::strcmp(setting, "auto") != 0 && language.code != setting)
        zlog_write(log, ZLOG_WARN, "no language file for '%s': the interface is in English", setting);
    if (language.path.empty()) {
        /* The program's own English. The shipped language files lie in the folder lang beside the
         * program: when that folder is missing, the program's files are incomplete. */
        char folder[1024];
        std::error_code ec;
        if (zp_path(ZP_PATH_EXECUTABLE, folder, sizeof(folder)) == Z_OK &&
            !std::filesystem::is_directory(std::string(folder) + kLanguageFolder, ec))
            zlog_write(log, ZLOG_WARN, "no folder %s beside the program (%s): the interface is in the built-in English",
                       kLanguageFolder, folder);
        zlog_write(log, ZLOG_INFO, "interface language en (built in)");
        zstr_use_english();
        return "en";
    }
    if (zstr_load_file(language.code.c_str(), language.path.c_str(), log_problem, &log) != Z_OK) {
        zlog_write(log, ZLOG_WARN, "the language file '%s' cannot be used: the interface is in English",
                   language.path.c_str());
        zstr_use_english();
        return "en";
    }
    zlog_write(log, ZLOG_INFO, "interface language %s (%s)", language.code.c_str(), language.path.c_str());
    return language.code;
}

std::string ui_apply_language_from_settings(int log) {
    ui_strings_register();
    ZcfgRegistry *registry = zcfg_registry_create();
    UiOptions options;
    ui_register_options(registry, &options);
    char folder[1024];
    if (zp_path(ZP_PATH_CONFIG, folder, sizeof(folder)) == Z_OK)
        zcfg_load(registry, (std::string(folder) + "settings.toml").c_str());
    std::string code = ui_apply_language(zcfg_get_string(options.language), log);
    zcfg_registry_destroy(registry);
    return code;
}

struct UiRuntime {
    UiOptions options;
    ZdbgOverlay *overlay = nullptr;
    int log = 0;
};

namespace {

void language_changed(void *user) {
    UiRuntime *rt = static_cast<UiRuntime *>(user);
    ui_apply_language(zcfg_get_string(rt->options.language), rt->log);
}

void font_changed(void *user) {
    UiRuntime *rt = static_cast<UiRuntime *>(user);
    if (!rt->overlay)
        return;
    const char *path = zcfg_get_string(rt->options.font);
    /* The setting counts pixels above the built-in size of 13. */
    const int extra = zcfg_get_int(rt->options.font_size);
    if (zdbg_overlay_set_font(rt->overlay, path, extra > 0 ? 13.0f + static_cast<float>(extra) : 0.0f) != Z_OK)
        zlog_write(rt->log, ZLOG_WARN, "the font file '%s' cannot be read: the built-in font stays", path);
}

} // namespace

UiRuntime *ui_start(const UiOptions &o, ZdbgOverlay *overlay, int log) {
    UiRuntime *rt = new UiRuntime();
    rt->options = o;
    rt->overlay = overlay;
    rt->log = log;
    language_changed(rt);
    if (zcfg_get_string(o.font)[0] || zcfg_get_int(o.font_size) > 0)
        font_changed(rt);
    zcfg_on_change(o.language, language_changed, rt);
    zcfg_on_change(o.font, font_changed, rt);
    zcfg_on_change(o.font_size, font_changed, rt);
    return rt;
}

void ui_print_template() {
    std::printf("# Interface strings of the launcher and the overlay, with their English texts: the keys of\n"
                "# lang/en.toml in their sorted order.\n"
                "# Save a translation as lang/CODE.toml in the settings folder or beside the program, and choose\n"
                "# it with the setting ui.language. Keep each {1}, {2} and so on: the program fills them in.\n");
    for (int i = 0; i < zstr_count(); i++) {
        const char *key = zstr_key_at(i);
        std::printf("%s = %s\n", quoted(key).c_str(), quoted(zstr_english(key)).c_str());
    }
}

int ui_check_language_file(const char *path) {
    int problems = zstr_check_file(path, print_problem, nullptr);
    if (problems == Z_ERROR_NOT_FOUND) {
        std::printf("the file '%s' cannot be read\n", path);
        return 1;
    }
    std::printf("%d problems in %s, %d keys in the program\n", problems, path, zstr_count());
    return problems;
}
