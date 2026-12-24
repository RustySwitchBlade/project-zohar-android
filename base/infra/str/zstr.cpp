#include "zohar/zstr.h"

#include <tomlc17.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

struct StringHash {
    using is_transparent = void;
    size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
    size_t operator()(const std::string &s) const noexcept { return std::hash<std::string_view>{}(s); }
    size_t operator()(const char *s) const noexcept { return std::hash<std::string_view>{}(s); }
};

struct StringEqual {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
};

/* A translated text, checked against the English placeholders on first use (the English text of
 * an option's description may come after the language). */
struct Translation {
    const char *text;
    int line;
    enum { UNCHECKED, GOOD, BAD } state;
};

struct Language {
    std::string code;
    std::deque<std::string> texts; /* owns the texts of the map */
    std::unordered_map<std::string, Translation, StringHash, StringEqual> map;
};

struct Store {
    std::mutex mutex;
    std::unordered_map<std::string, const char *, StringHash, StringEqual> english;
    std::unordered_map<std::string, bool, StringHash, StringEqual> copied; /* keys whose English text came from zstr_add */
    std::deque<std::string> owned;      /* texts of zstr_add, kept for the life of the process */
    /* Languages are never freed, so that a text returned before a change stays valid. */
    std::vector<std::unique_ptr<Language>> languages;
    Language *current = nullptr;
    std::vector<const char *> sorted; /* keys of english, rebuilt when null */
    bool sorted_valid = false;
};

Store &store() {
    static Store *s = new Store(); /* outlives every static that might still look a text up */
    return *s;
}

/* The set of placeholders {1}..{9} of a text as bits. A doubled brace is skipped, and any other
 * brace is ordinary text, which zstr_format copies as it is. */
int placeholders(const char *text) {
    int bits = 0;
    for (const char *c = text; *c; c++) {
        if (*c != '{')
            continue;
        if (c[1] == '{') {
            c++;
            continue;
        }
        if (c[1] >= '1' && c[1] <= '9' && c[2] == '}') {
            bits |= 1 << (c[1] - '0');
            c += 2;
        }
    }
    return bits;
}

/* The translation of key if it may be shown. The store is locked. */
const char *usable(Store &s, std::string_view key) {
    if (!s.current)
        return nullptr;
    auto t = s.current->map.find(key);
    if (t == s.current->map.end())
        return nullptr;
    if (t->second.state == Translation::UNCHECKED) {
        auto e = s.english.find(key);
        if (e == s.english.end())
            return t->second.text; /* nothing to compare with */
        t->second.state =
            placeholders(e->second) == placeholders(t->second.text) ? Translation::GOOD : Translation::BAD;
    }
    return t->second.state == Translation::GOOD ? t->second.text : nullptr;
}

struct Parsed {
    std::vector<std::pair<std::string, std::pair<std::string, int>>> strings; /* key, text, line */
    std::vector<std::string> dropped;                                         /* keys reported and left out */
};

void report(ZstrProblemFunction problem, void *user, int kind, const std::string &key, int line,
            const std::string &message) {
    if (problem)
        problem(user, kind, key.c_str(), line, message.c_str());
}

/* Whether text is well-formed UTF-8: no stray continuation byte, no overlong form, no surrogate
 * and nothing above U+10FFFF. */
bool valid_utf8(const char *text) {
    const unsigned char *c = reinterpret_cast<const unsigned char *>(text);
    while (*c) {
        int extra = *c < 0x80 ? 0 : (*c & 0xE0) == 0xC0 ? 1 : (*c & 0xF0) == 0xE0 ? 2 : (*c & 0xF8) == 0xF0 ? 3 : -1;
        if (extra < 0)
            return false;
        uint32_t code = extra == 0 ? *c : extra == 1 ? (*c & 0x1Fu) : extra == 2 ? (*c & 0x0Fu) : (*c & 0x07u);
        for (int i = 1; i <= extra; i++) {
            if ((c[i] & 0xC0) != 0x80)
                return false;
            code = (code << 6) | (c[i] & 0x3Fu);
        }
        static const uint32_t kLeast[] = {0, 0x80, 0x800, 0x10000};
        if (code < kLeast[extra] || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
            return false;
        c += extra + 1;
    }
    return true;
}

void flatten(const toml_datum_t &table, const std::string &prefix, Parsed *out, ZstrProblemFunction problem,
             void *user) {
    for (int i = 0; i < table.u.tab.size; i++) {
        std::string key = prefix.empty() ? table.u.tab.key[i] : prefix + "." + table.u.tab.key[i];
        const toml_datum_t &value = table.u.tab.value[i];
        if (value.type == TOML_TABLE)
            flatten(value, key, out, problem, user);
        else if (value.type != TOML_STRING) {
            report(problem, user, ZSTR_PROBLEM_NOT_TEXT, key, value.lineno, "the value is not a text in quotes");
            out->dropped.push_back(key);
        } else if (value.u.s[0] == '\0') {
            report(problem, user, ZSTR_PROBLEM_EMPTY, key, value.lineno, "the text is empty");
            out->dropped.push_back(key);
        } else if (!valid_utf8(value.u.s)) {
            report(problem, user, ZSTR_PROBLEM_ENCODING, key, value.lineno, "the text is not UTF-8");
            out->dropped.push_back(key);
        } else {
            out->strings.push_back({key, {value.u.s, value.lineno}});
        }
    }
}

/* Parses a language file. Returns false on a syntax error, reported. */
bool parse(const char *text, size_t size, Parsed *out, ZstrProblemFunction problem, void *user) {
    /* A byte order mark, as some editors write one. */
    if (size >= 3 && !std::memcmp(text, "\xEF\xBB\xBF", 3)) {
        text += 3;
        size -= 3;
    }
    if (size > static_cast<size_t>(INT_MAX)) {
        report(problem, user, ZSTR_PROBLEM_SYNTAX, "", 0, "the file is too large");
        return false;
    }
    toml_result_t result = toml_parse(text, static_cast<int>(size));
    if (!result.ok) {
        int line = 0;
        if (const char *at = std::strstr(result.errmsg, "line "))
            line = std::atoi(at + 5);
        report(problem, user, ZSTR_PROBLEM_SYNTAX, "", line, result.errmsg);
        toml_free(result);
        return false;
    }
    flatten(result.toptab, "", out, problem, user);
    toml_free(result);
    return true;
}

bool read_file(const char *path, std::string *out) {
    FILE *f = std::fopen(path, "rb");
    if (!f)
        return false;
    char buffer[16384];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
        out->append(buffer, n);
    bool ok = !std::ferror(f);
    std::fclose(f);
    return ok;
}

/* Reports the strings whose placeholders differ from the English text's, and keeps the rest. */
void check_placeholders(Store &s, Parsed *parsed, ZstrProblemFunction problem, void *user) {
    std::vector<std::pair<std::string, std::pair<std::string, int>>> kept;
    for (auto &entry : parsed->strings) {
        auto e = s.english.find(entry.first);
        if (e != s.english.end() && placeholders(e->second) != placeholders(entry.second.first.c_str())) {
            report(problem, user, ZSTR_PROBLEM_PLACEHOLDERS, entry.first, entry.second.second,
                   "the placeholders differ from the English text \"" + std::string(e->second) + "\"");
            parsed->dropped.push_back(entry.first);
            continue;
        }
        kept.push_back(std::move(entry));
    }
    parsed->strings = std::move(kept);
}

} // namespace

void zstr_add_table(const ZstrEntry *entries, int count) {
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    for (int i = 0; i < count; i++) {
        if (s.english.emplace(entries[i].key, entries[i].text).second)
            s.sorted_valid = false;
    }
}

int zstr_add_text(const char *text, size_t size, ZstrProblemFunction problem, void *user) {
    Parsed parsed;
    if (!text || !parse(text, size, &parsed, problem, user))
        return Z_ERROR_FORMAT;
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    int added = 0;
    for (auto &entry : parsed.strings) {
        if (s.english.count(entry.first))
            continue;
        s.owned.emplace_back(std::move(entry.second.first));
        s.english[entry.first] = s.owned.back().c_str();
        added++;
    }
    if (added)
        s.sorted_valid = false;
    return added;
}

void zstr_add(const char *key, const char *text) {
    if (!key || !text)
        return;
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const std::string_view sv(key);
    auto e = s.english.find(sv);
    if (e != s.english.end()) {
        if (s.copied.find(sv) == s.copied.end() || !std::strcmp(e->second, text))
            return;
    }
    s.owned.emplace_back(text);
    std::string key_str(sv);
    s.english[key_str] = s.owned.back().c_str();
    s.copied[key_str] = true;
    s.sorted_valid = false;
    for (auto &language : s.languages) {
        auto t = language->map.find(sv);
        if (t != language->map.end())
            t->second.state = Translation::UNCHECKED;
    }
}

bool zstr_known(const char *key) {
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.english.find(std::string_view(key)) != s.english.end();
}

const char *zstr_get(const char *key) {
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    std::string_view k(key);
#ifdef __ANDROID__
    /* A phone has no keyboard: a text that names keys has another one for it, under its key and ".touch". */
    char touch[160];
    const int length = std::snprintf(touch, sizeof(touch), "%s.touch", key);
    if (length > 0 && static_cast<size_t>(length) < sizeof(touch) && s.english.find(std::string_view(touch)) != s.english.end())
        k = touch;
#endif
    if (const char *t = usable(s, k))
        return t;
    auto e = s.english.find(k);
    return e != s.english.end() ? e->second : key;
}

const char *zstr_english(const char *key) {
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    auto e = s.english.find(std::string_view(key));
    return e != s.english.end() ? e->second : nullptr;
}

size_t zstr_format(char *out, size_t size, const char *key, const char *const *args, int count) {
    const char *text = zstr_get(key);
    std::string result;
    for (const char *c = text; *c; c++) {
        if ((c[0] == '{' && c[1] == '{') || (c[0] == '}' && c[1] == '}')) {
            result += c[0];
            c++;
        } else if (c[0] == '{' && c[1] >= '1' && c[1] <= '9' && c[2] == '}' && c[1] - '0' <= count) {
            const char *arg = args[c[1] - '1'];
            result += arg ? arg : "";
            c += 2;
        } else {
            result += *c;
        }
    }
    if (size > 0) {
        size_t n = std::min(size - 1, result.size());
        std::memcpy(out, result.data(), n);
        out[n] = '\0';
    }
    return result.size();
}

int zstr_count(void) {
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    return static_cast<int>(s.english.size());
}

const char *zstr_key_at(int index) {
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.sorted_valid) {
        s.sorted.clear();
        s.sorted.reserve(s.english.size());
        for (const auto &e : s.english)
            s.sorted.push_back(e.first.c_str()); /* unordered_map node keys do not move on rehash */
        std::sort(s.sorted.begin(), s.sorted.end(),
                  [](const char *a, const char *b) { return std::strcmp(a, b) < 0; });
        s.sorted_valid = true;
    }
    if (index < 0 || index >= static_cast<int>(s.sorted.size()))
        return nullptr;
    return s.sorted[static_cast<size_t>(index)];
}

int zstr_load_text(const char *code, const char *text, size_t size, ZstrProblemFunction problem, void *user) {
    Parsed parsed;
    if (!parse(text, size, &parsed, problem, user))
        return Z_ERROR_FORMAT;
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    check_placeholders(s, &parsed, problem, user);
    auto language = std::make_unique<Language>();
    language->code = code ? code : "";
    for (auto &entry : parsed.strings) {
        language->texts.push_back(std::move(entry.second.first));
        language->map[entry.first] = {language->texts.back().c_str(), entry.second.second, Translation::UNCHECKED};
    }
    s.languages.push_back(std::move(language));
    s.current = s.languages.back().get();
    return Z_OK;
}

int zstr_load_file(const char *code, const char *path, ZstrProblemFunction problem, void *user) {
    std::string text;
    if (!read_file(path, &text))
        return Z_ERROR_NOT_FOUND;
    return zstr_load_text(code, text.data(), text.size(), problem, user);
}

void zstr_use_english(void) {
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.current = nullptr;
}

const char *zstr_language(void) {
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.current ? s.current->code.c_str() : "en";
}

int zstr_check_file(const char *path, ZstrProblemFunction problem, void *user) {
    std::string text;
    if (!read_file(path, &text))
        return Z_ERROR_NOT_FOUND;
    struct Counter {
        ZstrProblemFunction problem;
        void *user;
        int count;
    } counter = {problem, user, 0};
    ZstrProblemFunction count = [](void *u, int kind, const char *key, int line, const char *message) {
        Counter *c = static_cast<Counter *>(u);
        c->count++;
        if (c->problem)
            c->problem(c->user, kind, key, line, message);
    };
    Parsed parsed;
    if (!parse(text.data(), text.size(), &parsed, count, &counter))
        return counter.count;
    Store &s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    check_placeholders(s, &parsed, count, &counter);
    std::map<std::string, int> in_file;
    for (const auto &entry : parsed.strings)
        in_file[entry.first] = entry.second.second;
    for (const auto &entry : in_file) {
        if (!s.english.count(entry.first))
            report(count, &counter, ZSTR_PROBLEM_UNKNOWN, entry.first, entry.second, "the program has no such key");
    }
    /* Keys the parse left out (not a text, empty, other placeholders) were reported already. */
    for (const std::string &key : parsed.dropped)
        in_file.emplace(key, 0);
    if (!s.sorted_valid) {
        s.sorted.clear();
        s.sorted.reserve(s.english.size());
        for (const auto &e : s.english)
            s.sorted.push_back(e.first.c_str());
        std::sort(s.sorted.begin(), s.sorted.end(),
                  [](const char *a, const char *b) { return std::strcmp(a, b) < 0; });
        s.sorted_valid = true;
    }
    for (const char *key : s.sorted) {
        if (!in_file.count(key))
            report(count, &counter, ZSTR_PROBLEM_MISSING, key, 0, "the file has no text for this key");
    }
    return counter.count;
}

int zstr_file_language_name(const char *path, char *out, size_t size) {
    if (size > 0)
        out[0] = '\0';
    std::string text;
    if (!read_file(path, &text))
        return Z_ERROR_NOT_FOUND;
    Parsed parsed;
    if (!parse(text.data(), text.size(), &parsed, nullptr, nullptr))
        return Z_ERROR_FORMAT;
    for (const auto &entry : parsed.strings) {
        if (entry.first == "language.name") {
            std::snprintf(out, size, "%s", entry.second.first.c_str());
            return Z_OK;
        }
    }
    return Z_ERROR_NOT_FOUND;
}
