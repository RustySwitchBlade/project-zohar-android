#include "zr_wgsl_handles.h"

#include <cctype>
#include <cstring>
#include <map>
#include <set>
#include <vector>

namespace {

bool ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        b--;
    return s.substr(a, b - a);
}

/* Comments become spaces, line ends stay. */
std::string without_comments(const char *source) {
    std::string s = source;
    for (size_t i = 0; i + 1 < s.size();) {
        if (s[i] == '/' && s[i + 1] == '/') {
            while (i < s.size() && s[i] != '\n')
                s[i++] = ' ';
        } else if (s[i] == '/' && s[i + 1] == '*') {
            int depth = 0;
            while (i < s.size()) {
                if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '*') {
                    depth++;
                    s[i] = s[i + 1] = ' ';
                    i += 2;
                } else if (i + 1 < s.size() && s[i] == '*' && s[i + 1] == '/') {
                    depth--;
                    s[i] = s[i + 1] = ' ';
                    i += 2;
                    if (depth == 0)
                        break;
                } else {
                    if (s[i] != '\n')
                        s[i] = ' ';
                    i++;
                }
            }
        } else {
            i++;
        }
    }
    return s;
}

/* The place of the bracket that closes the one at open, or npos. */
size_t matching(const std::string &s, size_t open, char opener, char closer) {
    int depth = 0;
    for (size_t i = open; i < s.size(); i++) {
        if (s[i] == opener)
            depth++;
        else if (s[i] == closer && --depth == 0)
            return i;
    }
    return std::string::npos;
}

/* The word that ends just before position end (spaces skipped), or empty. */
std::string word_before(const std::string &s, size_t end) {
    while (end > 0 && std::isspace(static_cast<unsigned char>(s[end - 1])))
        end--;
    size_t begin = end;
    while (begin > 0 && ident_char(s[begin - 1]))
        begin--;
    return s.substr(begin, end - begin);
}

bool template_word(const std::string &w) {
    static const std::set<std::string> kWords = {"array", "vec2", "vec3", "vec4", "mat2x2", "mat2x3", "mat2x4", "mat3x2",
                                                 "mat3x3", "mat3x4", "mat4x2", "mat4x3", "mat4x4", "bitcast", "ptr", "atomic"};
    return kWords.count(w) != 0 || w.rfind("texture_", 0) == 0;
}

/* The parts of a list between commas that lie in no bracket. In a list of parameters every '<' opens a
 * type's arguments; in a list of arguments only one after a type's name does, any other compares. */
std::vector<std::string> split_list(const std::string &s, bool parameters) {
    std::vector<std::string> parts;
    int round = 0, angle = 0;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); i++) {
        const char c = s[i];
        if (c == '(' || c == '[')
            round++;
        else if (c == ')' || c == ']')
            round--;
        else if (c == '<' && (parameters || template_word(word_before(s, i))))
            angle++;
        else if (c == '>' && angle > 0 && (i == 0 || s[i - 1] != '-'))
            angle--;
        else if (c == ',' && round == 0 && angle == 0) {
            parts.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    if (!trim(s.substr(start)).empty())
        parts.push_back(s.substr(start));
    return parts;
}

struct Function {
    std::string name;
    size_t begin = 0, end = 0; /* from "fn" to past the closing brace */
    std::vector<std::string> params; /* each parameter's text */
    std::vector<std::string> names;  /* each parameter's name */
    std::vector<bool> handle;        /* the parameter is a texture or a sampler */
    std::string between;             /* from past the parameters' ')' to the body's '{' */
    std::string body;                /* with its braces */
    bool any_handle = false;
};

/* Every name of the text that is the word from, and no member of a structure, replaced by to. */
std::string replace_word(const std::string &text, const std::string &from, const std::string &to) {
    std::string out;
    for (size_t i = 0; i < text.size();) {
        if (ident_char(text[i]) && (i == 0 || !ident_char(text[i - 1]))) {
            size_t j = i;
            while (j < text.size() && ident_char(text[j]))
                j++;
            size_t before = i;
            while (before > 0 && std::isspace(static_cast<unsigned char>(text[before - 1])))
                before--;
            const bool member = before > 0 && text[before - 1] == '.';
            if (!member && text.compare(i, j - i, from) == 0)
                out += to;
            else
                out.append(text, i, j - i);
            i = j;
        } else {
            out += text[i++];
        }
    }
    return out;
}

struct Rewriter {
    std::map<std::string, Function> generic;
    std::map<std::string, std::string> made; /* a copy's name and its text */
    std::vector<std::string> order;
    std::string *problem;

    /* The text with every call of a function that takes textures replaced by a call of its copy. */
    std::string rewrite(std::string text) {
        for (size_t i = 0; i < text.size();) {
            if (!ident_char(text[i]) || (i > 0 && ident_char(text[i - 1]))) {
                i++;
                continue;
            }
            size_t j = i;
            while (j < text.size() && ident_char(text[j]))
                j++;
            const auto found = generic.find(text.substr(i, j - i));
            size_t open = j;
            while (open < text.size() && std::isspace(static_cast<unsigned char>(text[open])))
                open++;
            if (found == generic.end() || open >= text.size() || text[open] != '(') {
                i = j;
                continue;
            }
            const size_t close = matching(text, open, '(', ')');
            if (close == std::string::npos) {
                i = j;
                continue;
            }
            const Function &f = found->second;
            const std::vector<std::string> args = split_list(text.substr(open + 1, close - open - 1), false);
            bool plain = args.size() == f.params.size();
            std::string key = f.name, kept;
            for (size_t a = 0; plain && a < args.size(); a++) {
                const std::string arg = trim(args[a]);
                if (!f.handle[a]) {
                    kept += (kept.empty() ? "" : ", ") + arg;
                    continue;
                }
                for (char c : arg)
                    plain = plain && ident_char(c);
                plain = plain && !arg.empty();
                key += "__" + arg;
            }
            if (!plain) {
                if (problem)
                    *problem += (problem->empty() ? "" : "; ") + ("a call of " + f.name + " could not be rewritten");
                i = j;
                continue;
            }
            if (!made.count(key)) {
                made[key] = ""; /* held while the copy is made */
                std::string body = f.body, params;
                for (size_t a = 0; a < args.size(); a++) {
                    if (f.handle[a])
                        body = replace_word(body, f.names[a], trim(args[a]));
                    else
                        params += (params.empty() ? "" : ", ") + trim(f.params[a]);
                }
                const std::string text_of_copy = "fn " + key + "(" + params + ")" + f.between + rewrite(body) + "\n";
                made[key] = text_of_copy;
                order.push_back(key);
            }
            /* The arguments that stay are looked through next: they may hold such calls themselves. */
            text.replace(i, close + 1 - i, key + "(" + kept + ")");
            i += key.size();
        }
        return text;
    }
};

} // namespace

std::string zr_wgsl_without_handle_params(const char *source, std::string *problem) {
    if (problem)
        problem->clear();
    if (!std::strstr(source, "texture_") && !std::strstr(source, "sampler"))
        return source;
    const std::string s = without_comments(source);
    std::vector<Function> functions;
    int depth = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '{')
            depth++;
        else if (s[i] == '}')
            depth--;
        if (depth != 0 || s.compare(i, 2, "fn") != 0 || (i > 0 && ident_char(s[i - 1])) ||
            (i + 2 < s.size() && ident_char(s[i + 2])))
            continue;
        Function f;
        f.begin = i;
        size_t p = i + 2;
        while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p])))
            p++;
        size_t q = p;
        while (q < s.size() && ident_char(s[q]))
            q++;
        f.name = s.substr(p, q - p);
        const size_t open = s.find('(', q);
        const size_t close = open == std::string::npos ? open : matching(s, open, '(', ')');
        const size_t body = close == std::string::npos ? close : s.find('{', close);
        const size_t end = body == std::string::npos ? body : matching(s, body, '{', '}');
        if (f.name.empty() || end == std::string::npos)
            break;
        f.end = end + 1;
        f.between = s.substr(close + 1, body - close - 1);
        f.body = s.substr(body, end + 1 - body);
        f.params = split_list(s.substr(open + 1, close - open - 1), true);
        for (const std::string &param : f.params) {
            const size_t colon = param.find(':');
            const std::string type = colon == std::string::npos ? "" : trim(param.substr(colon + 1));
            f.names.push_back(colon == std::string::npos ? "" : word_before(param, colon));
            f.handle.push_back(type.rfind("texture_", 0) == 0 || type.rfind("sampler", 0) == 0);
            f.any_handle = f.any_handle || f.handle.back();
        }
        functions.push_back(f);
        i = end; /* the closing brace: the depth is as before the function */
    }
    Rewriter r;
    r.problem = problem;
    for (const Function &f : functions) {
        if (f.any_handle)
            r.generic[f.name] = f;
    }
    if (r.generic.empty())
        return source;
    /* The source without those functions, their calls rewritten, and the copies after it. */
    std::string rest;
    size_t at = 0;
    for (const Function &f : functions) {
        if (!f.any_handle)
            continue;
        rest.append(s, at, f.begin - at);
        at = f.end;
    }
    rest.append(s, at, std::string::npos);
    std::string out = r.rewrite(rest);
    out += "\n";
    for (const std::string &key : r.order)
        out += r.made[key];
    return out;
}
