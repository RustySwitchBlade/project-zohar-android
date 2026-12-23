/* Episode III's text for mods: see x3_text_forms.h. */
#include "x3_text_forms.h"

#include "engine/zgc_game_text.h"
#include "engine/zgc_text_table.h"
#include "zohar/zfs.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace x3 {

namespace {

/* ---- The font ---- */

/* The operand bytes of the font's control codes (spcode_0 of xgl_font.c), 255 for the position code,
 * sized by its mask, and the configuration code, sized by its first operand. */
const uint8_t kControlSizes[32] = {0, 1, 1, 1, 1, 1,   3, 0, 255, 0, 0, 0, 3, 1, 5, 3,
                                   5, 6, 2, 2, 0, 255, 4, 7, 1,   1, 0, 1, 0, 0, 0, 0};
const uint8_t kPositionSizes[8] = {2, 2, 3, 2, 2, 0, 0, 0};

const zgc::GameTextFont &jis_font() {
    static const zgc::GameTextFont font = {kControlSizes, kPositionSizes, nullptr, nullptr, nullptr};
    return font;
}

/* The size of the control code at p with its operands, at most left (x3_xglFontGetSPcodeSize). */
size_t control_size(const uint8_t *p, size_t left) {
    size_t operands = kControlSizes[p[0] & 31];
    if (operands == 255) {
        operands = 0;
        if (p[0] == 8 && left > 1) {
            operands = 1;
            for (int bit = 0; bit < 8; bit++)
                if (p[1] >> bit & 1)
                    operands += kPositionSizes[bit];
        } else if (p[0] == 21 && left > 1) {
            operands = static_cast<size_t>(p[1]) + 1;
        }
    }
    return operands + 1 < left ? operands + 1 : left;
}

/* Whether the font reads the bytes high, low as one two-byte character (x3_xglFontIsTextureGlyphCode):
 * every pair of the rows 0xa4 and 0xa6 and a few symbols. Any other byte from 0x80 is a character
 * of its own, the glyph of code page 1252 at that byte. */
bool font_pair(uint8_t high, uint8_t low) {
    if (low == 0)
        return false;
    if (high == 0xA4 || high == 0xA6)
        return true;
    if (high == 0xA1)
        return low == 0xBD || low == 0xDA || low == 0xDB || low == 0xDF || low == 0xEE || (low >= 0xF9 && low <= 0xFC);
    if (high == 0xA2)
        return (low >= 0xA2 && low <= 0xA6) || (low >= 0xAA && low <= 0xAD) || low == 0xF6;
    if (high == 0xA3)
        return low >= 0xB0 && low <= 0xB9;
    if (high == 0xAD)
        return low >= 0xB5 && low <= 0xB7;
    return false;
}

/* The characters of the pairs the font draws as the characters of JIS X 0208 at those codes. The
 * first pairs of the hiragana row hold the Latin letters that single bytes give as well, and the
 * rest of that row is empty, so those pairs stay tags. */
struct Pair {
    uint16_t code;
    uint32_t c;
};

const Pair kPairs[] = {
    {0xA1BD, 0x2015}, {0xA1DA, 0x3010}, {0xA1DB, 0x3011}, {0xA1DF, 0x00D7}, {0xA1EE, 0x2103}, {0xA1F9, 0x2606},
    {0xA1FA, 0x2605}, {0xA1FB, 0x25CB}, {0xA1FC, 0x25CF}, {0xA2A2, 0x25A1}, {0xA2A3, 0x25A0}, {0xA2A4, 0x25B3},
    {0xA2A5, 0x25B2}, {0xA2A6, 0x25BD}, {0xA2AA, 0x2192}, {0xA2AB, 0x2190}, {0xA2AC, 0x2191}, {0xA2AD, 0x2193},
    {0xA2F6, 0x266A}, {0xADB5, 0x2160}, {0xADB6, 0x2161}, {0xADB7, 0x2162},
};

/* The characters of code page 1252 from 0x80 to 0x9f, 0 where it has none. */
const uint32_t kCp1252[32] = {0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                              0x2039, 0x0152, 0,      0x017D, 0,      0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                              0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,      0x017E, 0x0178};

struct Charset {
    std::map<uint16_t, uint32_t> pair_char;
    std::map<uint32_t, uint16_t> char_pair;
    std::map<uint32_t, uint8_t> char_byte;
    Charset() {
        for (const Pair &p : kPairs)
            add_pair(p.code, p.c);
        for (int k = 0; k < 10; k++)
            add_pair(static_cast<uint16_t>(0xA3B0 + k), 0xFF10u + k);
        /* The Greek letters in the order of JIS X 0208, which has no final sigma. */
        for (int k = 0; k < 24; k++) {
            const uint32_t skip = k >= 17 ? 1 : 0;
            add_pair(static_cast<uint16_t>(0xA6A1 + k), 0x0391u + k + skip);
            add_pair(static_cast<uint16_t>(0xA6C1 + k), 0x03B1u + k + skip);
        }
        for (int b = 0x80; b < 0x100; b++) {
            const uint32_t c = single(static_cast<uint8_t>(b));
            if (c)
                char_byte[c] = static_cast<uint8_t>(b);
        }
    }
    void add_pair(uint16_t code, uint32_t c) {
        pair_char[code] = c;
        char_pair[c] = code;
    }
    /* The character a single byte from 0x80 draws, 0 for one written as a tag: the bytes code page 1252
     * leaves free, the no-break space and the soft hyphen, which show nothing to tell them apart, and
     * the multiplication sign, which the font's pair 0xa1df gives (the cross button of the tags). */
    static uint32_t single(uint8_t b) {
        if (b < 0xA0)
            return kCp1252[b - 0x80];
        if (b == 0xA0 || b == 0xAD || b == 0xD7)
            return 0;
        return b;
    }
};

const Charset &charset() {
    static const Charset made;
    return made;
}

void put_utf8(std::string &out, uint32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

/* The code point at text[at] and its length in n, false for bytes that are not UTF-8. */
bool get_utf8(const std::string &text, size_t at, uint32_t &c, size_t &n) {
    const uint8_t b = static_cast<uint8_t>(text[at]);
    if (b < 0x80) {
        c = b;
        n = 1;
        return true;
    }
    n = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 0;
    if (n == 0 || at + n > text.size())
        return false;
    c = b & (n == 2 ? 0x1F : n == 3 ? 0x0F : 0x07);
    for (size_t i = 1; i < n; i++) {
        const uint8_t next = static_cast<uint8_t>(text[at + i]);
        if ((next & 0xC0) != 0x80)
            return false;
        c = c << 6 | (next & 0x3F);
    }
    return true;
}

const char kHex[] = "0123456789abcdef";

int hex_value(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

void put_tag(std::string &out, const uint8_t *p, size_t n) {
    out += '{';
    for (size_t k = 0; k < n; k++) {
        if (k)
            out += ' ';
        out += kHex[p[k] >> 4];
        out += kHex[p[k] & 15];
    }
    out += '}';
}

/* ---- Small helpers ---- */

std::string lower_text(std::string text) {
    for (char &c : text)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return text;
}

bool ends_with(const std::string &text, const std::string &suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool starts_with(const std::string &text, const std::string &prefix) {
    return text.compare(0, prefix.size(), prefix) == 0;
}

bool read_file(ZfsSystem *files, const std::string &path, std::vector<uint8_t> &out) {
    ZfsFile *f = zfs_open(files, path.c_str());
    if (!f)
        return false;
    out.resize(static_cast<size_t>(zfs_size(f)));
    const bool ok = out.empty() || zfs_read(f, 0, out.data(), static_cast<int64_t>(out.size())) == Z_OK;
    zfs_close(f);
    return ok;
}

uint16_t le16(const uint8_t *p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(p[1]) << 8);
}

uint32_t le32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

void set16(std::vector<uint8_t> &out, size_t at, uint16_t v) {
    out[at] = static_cast<uint8_t>(v & 0xFF);
    out[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

void put32(std::vector<uint8_t> &out, uint32_t v) {
    for (int k = 0; k < 4; k++)
        out.push_back(static_cast<uint8_t>(v >> (8 * k)));
}

void set32(std::vector<uint8_t> &out, size_t at, uint32_t v) {
    for (int k = 0; k < 4; k++)
        out[at + k] = static_cast<uint8_t>(v >> (8 * k));
}

/* The zero-terminated string at data + at, false when it has no zero inside the data. */
bool c_string(const uint8_t *data, size_t size, size_t at, std::string &out) {
    if (at >= size)
        return false;
    const void *end = std::memchr(data + at, 0, size - at);
    if (!end)
        return false;
    out.assign(reinterpret_cast<const char *>(data) + at, static_cast<const uint8_t *>(end) - (data + at));
    return true;
}

/* Whether a text shows something: what is left without the font's commands $...; holds a character
 * other than a space. */
bool shows_something(const std::string &text) {
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == '$') {
            const size_t end = text.find(';', i);
            if (end == std::string::npos)
                return true;
            i = end;
            continue;
        }
        if (static_cast<unsigned char>(text[i]) > ' ')
            return true;
    }
    return false;
}

/* The speaker a text names at its start, "[Name]text". */
std::string speaker_of(const std::string &text) {
    if (text.size() < 3 || text[0] != '[')
        return std::string();
    const size_t end = text.find(']');
    return end == std::string::npos || end < 2 ? std::string() : text.substr(1, end - 1);
}

/* The name of a path without its folders and extension. */
std::string file_stem(const std::string &path) {
    const size_t slash = path.find_last_of("\\/");
    const size_t start = slash == std::string::npos ? 0 : slash + 1;
    const size_t dot = path.rfind('.');
    return path.substr(start, dot == std::string::npos || dot < start ? std::string::npos : dot - start);
}

/* The number after the last ':' of an id whose part before it is name, -1 for another id. */
long id_number(const std::string &id, const std::string &name) {
    const size_t colon = id.rfind(':');
    if (colon == std::string::npos || id.compare(0, colon, name) != 0 || colon + 1 >= id.size())
        return -1;
    char *end = nullptr;
    const long n = std::strtol(id.c_str() + colon + 1, &end, 10);
    return *end == 0 && n >= 0 ? n : -1;
}

void emit(void (*row)(void *, const ZGameTextRow *), void *user, const std::string &table, const std::string &id,
          const std::string &context, const std::string &text, const std::string &source) {
    ZGameTextRow r = {table.c_str(), id.c_str(), context.c_str(), text.c_str(), source.c_str()};
    row(user, &r);
}

/* The language folder of the release's files (mnu\xx\..., the code that xglGetLanguageCode gives). */
const char *const kLanguages[] = {"us", "jp", "en", "de", "fr", "it", "es", "zh", "ko"};
thread_local std::string current_language = "us";

std::string detect_language(ZfsSystem *files) {
    if (files) {
        for (const char *code : kLanguages) {
            const std::string probe = std::string("mnu\\") + code + "\\menutext.txd";
            if (ZfsFile *f = zfs_open(files, probe.c_str())) {
                zfs_close(f);
                return code;
            }
        }
    }
    return "us";
}

std::string language_path(const char *folder, const std::string &name) {
    return std::string(folder) + "\\" + (current_language.empty() ? std::string("us") : current_language) + "\\" + name;
}

/* ---- Scripts ----
 *
 * cf\us\NNNN.sb and bat\us\*.sb: the header of 16 words (the offsets of the code table, the globals,
 * the strings, the names, the imports and the keyed records), then those sections in that order. The
 * strings: the word 8, their count, the offset of each from the end of the offsets, the texts each
 * with its zero, padded to a multiple of 4 bytes. Nothing in the other sections counts from the
 * start of the file, so a string table of another size moves only the three header words after it
 * (sb_vm.c reads the sections through the header). */
struct Script {
    std::vector<uint8_t> data;
    uint32_t strings_at = 0, names_at = 0;
    size_t code_start = 0, code_end = 0;
    std::vector<std::string> strings;
    std::vector<std::string> imports; /* owner.method */
    std::vector<uint32_t> globals;
};

std::vector<uint8_t> build_script(const Script &s, const std::vector<std::string> &strings) {
    std::vector<uint8_t> out(s.data.begin(), s.data.begin() + s.strings_at);
    put32(out, 8);
    put32(out, static_cast<uint32_t>(strings.size()));
    uint32_t at = 0;
    for (const std::string &t : strings) {
        put32(out, at);
        at += static_cast<uint32_t>(t.size() + 1);
    }
    for (const std::string &t : strings) {
        out.insert(out.end(), t.begin(), t.end());
        out.push_back(0);
    }
    while (out.size() % 4)
        out.push_back(0);
    const uint32_t moved_to = static_cast<uint32_t>(out.size());
    out.insert(out.end(), s.data.begin() + s.names_at, s.data.end());
    for (size_t word = 0x14; word <= 0x1C; word += 4)
        set32(out, word, le32(s.data.data() + word) - s.names_at + moved_to);
    return out;
}

bool read_script(const std::vector<uint8_t> &d, Script &s, std::string &error) {
    s = Script();
    s.data = d;
    if (d.size() < 0x40 || std::memcmp(d.data(), "SB  ", 4) != 0) {
        error = "not a script image";
        return false;
    }
    uint32_t at[6];
    for (int k = 0; k < 6; k++)
        at[k] = le32(d.data() + 8 + 4 * k);
    for (int k = 0; k < 6; k++)
        if (at[k] < 0x40 || at[k] + 8 > d.size() || (k && at[k] < at[k - 1])) {
            error = "the script's header does not fit its file";
            return false;
        }
    const uint32_t code_table = at[0], globals_at = at[1], imports_at = at[4];
    s.strings_at = at[2];
    s.names_at = at[3];
    s.code_start = code_table + static_cast<size_t>(le32(d.data() + code_table));
    s.code_end = s.code_start + static_cast<size_t>(le32(d.data() + code_table + 8));
    if (s.code_end > globals_at || s.code_start > s.code_end) {
        error = "the script's code does not fit its file";
        return false;
    }
    const uint32_t global_count = le32(d.data() + globals_at + 4);
    const size_t global_values = globals_at + static_cast<size_t>(le32(d.data() + globals_at));
    if (global_values + 4 * static_cast<uint64_t>(global_count) > s.strings_at) {
        error = "the script's globals do not fit its file";
        return false;
    }
    for (uint32_t g = 0; g < global_count; g++)
        s.globals.push_back(le32(d.data() + global_values + 4 * g));
    const uint32_t count = le32(d.data() + s.strings_at + 4);
    const size_t index = s.strings_at + static_cast<size_t>(le32(d.data() + s.strings_at));
    const size_t texts = index + 4 * static_cast<uint64_t>(count);
    if (texts > s.names_at) {
        error = "the script's strings do not fit its file";
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        std::string text;
        if (!c_string(d.data(), s.names_at, texts + le32(d.data() + index + 4 * i), text)) {
            error = "a string lies outside the script's string table";
            return false;
        }
        s.strings.push_back(text);
    }
    const uint32_t import_count = le32(d.data() + imports_at + 4);
    const size_t words = imports_at + static_cast<size_t>(le32(d.data() + imports_at));
    const size_t names = words + 4 * static_cast<uint64_t>(import_count);
    if (names > d.size()) {
        error = "the script's imports do not fit its file";
        return false;
    }
    for (uint32_t i = 0; i < import_count; i++) {
        const uint32_t word = le32(d.data() + words + 4 * i);
        std::string owner, method;
        c_string(d.data(), d.size(), names + (word >> 16), owner);
        c_string(d.data(), d.size(), names + (word & 0xFFFF), method);
        s.imports.push_back(owner + "." + method);
    }
    if (build_script(s, s.strings) != d) {
        error = "the script does not have the layout of the game's scripts";
        return false;
    }
    return true;
}

/* The length of each instruction of the script machine in bytes, the opcode and its big-endian
 * operand (sb_vm.c, x3_sbOpLength). The switch (0x62) is 6 bytes and 8 per case, its count in the
 * byte after the opcode. */
const uint8_t kOpLength[99] = {
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 5, 2, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3,
    2, 3, 2, 1, 3, 2, 3, 2, 3, 3, 3, 3, 3, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 2, 2, 2, 2, 2, 1, 1, 1, 1, 3,
    3, 3, 1, 3, 2, 1, 1, 3, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0,
};

enum : uint8_t {
    OP_NEG = 0x01,
    OP_ADD = 0x02,
    OP_LAND = 0x12,
    OP_PUSH_I32 = 0x13,
    OP_PUSH_I8 = 0x14,
    OP_PUSH_I16 = 0x15,
    OP_PUSH_M1 = 0x16,
    OP_PUSH_0 = 0x17,
    OP_PUSH_8 = 0x1F,
    OP_PUSH_U16 = 0x20,
    OP_PUSH_U8 = 0x21,
    OP_PUSH_STR16 = 0x25,
    OP_PUSH_STR8 = 0x26,
    OP_LOAD_G_T2_16 = 0x2A,
    OP_LOAD_G_T2_8 = 0x2F,
    OP_LOAD_LAST = 0x3C,
    OP_STORE_G = 0x3D,
    OP_STORE_L = 0x3E,
    OP_FRAME = 0x44,
    OP_CALL16 = 0x45,
    OP_CALL8 = 0x46,
    OP_NATIVE16 = 0x49,
    OP_NATIVE8 = 0x4A,
    OP_PUSH_RESULT = 0x4B,
    OP_LOAD_GI_T1 = 0x4F,
    OP_LOAD_GI_T2 = 0x50,
    OP_LOAD_LI_LAST = 0x58,
    OP_SWITCH = 0x62
};

/* The natives that show a string argument, and which argument (messageRuntime.c, batNativesMsgOpen.c,
 * robo_script.c). extalk.KeyWait takes a keyword that a balloon of the place names in a <k...> tag. */
struct TextArgument {
    const char *native;
    int argument;
    const char *what;
};

const TextArgument kTextArguments[] = {
    {"talk.Msg", 1, "talk window"},
    {"talk.Think", 1, "thought window"},
    {"talk.Sys", 1, "system window"},
    {"talk.Sel", 1, "choices"},
    {"talk.EvtMsg", 4, "event message"},
    {"extalk.Msg", 2, "balloon"},
    {"extalk.KeyWait", 1, "keyword of a <k...> tag"},
    {"bat.msgOn", 1, "battle message"},
    {"bat.msgOpen", 3, "battle message"},
    {"robo.msgOpen", 3, "battle message"},
    {"robo.dispSkillName", 2, "skill name"},
};

const TextArgument *text_argument(const std::string &native, int argument) {
    for (const TextArgument &t : kTextArguments)
        if (native == t.native && argument == t.argument)
            return &t;
    return nullptr;
}

/* What the code of a script shows: for each string, the first text argument it is passed as
 * (null for a string that is no text). The code is followed as a stack of values from one statement
 * to the next: a string pushed and passed to a native, or stored in a global and read back with the
 * string tag, or read from a table of globals whose initial values are string numbers (a global's
 * number plus an index, read with load.gi.t2, as the battle scripts pick a message by a unit). */
std::vector<const TextArgument *> script_texts(const Script &s) {
    std::vector<const TextArgument *> uses(s.strings.size(), nullptr);
    enum Kind { OTHER, CONSTANT, STRING, GLOBAL, TABLE, BASE };
    struct Value {
        Kind kind;
        int32_t n;
    };
    struct Reference {
        Kind kind; /* GLOBAL: one global, TABLE: the run of globals from n */
        int32_t n;
        const TextArgument *use;
    };
    std::vector<Value> stack;
    std::vector<Reference> references;
    std::map<int32_t, int32_t> stored; /* global, string */
    auto pop = [&]() {
        if (stack.empty())
            return Value{OTHER, 0};
        const Value v = stack.back();
        stack.pop_back();
        return v;
    };
    const uint8_t *code = s.data.data();
    for (size_t pc = s.code_start; pc < s.code_end;) {
        const uint8_t op = code[pc];
        if (op >= sizeof(kOpLength))
            break;
        size_t length = kOpLength[op];
        if (op == OP_SWITCH)
            length = pc + 1 < s.code_end ? 6 + 8 * static_cast<size_t>(code[pc + 1]) : 6;
        if (pc + length > s.code_end)
            break;
        uint32_t operand = 0;
        if (op != OP_SWITCH)
            for (size_t k = 1; k < length; k++)
                operand = operand << 8 | code[pc + k];
        if (op == OP_PUSH_STR16 || op == OP_PUSH_STR8) {
            stack.push_back({STRING, static_cast<int32_t>(operand)});
        } else if (op == OP_PUSH_I8) {
            stack.push_back({CONSTANT, static_cast<int8_t>(operand)});
        } else if (op == OP_PUSH_I16) {
            stack.push_back({CONSTANT, static_cast<int16_t>(operand)});
        } else if (op == OP_PUSH_I32 || op == OP_PUSH_U16 || op == OP_PUSH_U8) {
            stack.push_back({CONSTANT, static_cast<int32_t>(operand)});
        } else if (op == OP_PUSH_M1) {
            stack.push_back({CONSTANT, -1});
        } else if (op >= OP_PUSH_0 && op <= OP_PUSH_8) {
            stack.push_back({CONSTANT, op - OP_PUSH_0});
        } else if (op == OP_LOAD_G_T2_16 || op == OP_LOAD_G_T2_8) {
            auto known = stored.find(static_cast<int32_t>(operand));
            stack.push_back(known != stored.end() ? Value{STRING, known->second}
                                                  : Value{GLOBAL, static_cast<int32_t>(operand)});
        } else if (op >= 0x22 && op <= OP_LOAD_LAST) {
            stack.push_back({OTHER, 0});
        } else if (op == OP_NEG) {
            pop();
            stack.push_back({OTHER, 0});
        } else if (op == OP_ADD) {
            const Value b = pop(), a = pop();
            if (a.kind == CONSTANT)
                stack.push_back({BASE, a.n});
            else if (b.kind == CONSTANT)
                stack.push_back({BASE, b.n});
            else
                stack.push_back({OTHER, 0});
        } else if (op > OP_ADD && op <= OP_LAND) {
            pop();
            pop();
            stack.push_back({OTHER, 0});
        } else if (op == OP_STORE_G || op == OP_STORE_L) {
            const Value index = pop(), value = pop();
            if (op == OP_STORE_G && value.kind == STRING && index.kind == CONSTANT)
                stored[index.n] = value.n;
        } else if (op == OP_NATIVE16 || op == OP_NATIVE8) {
            const Value count = pop();
            const int n = count.kind == CONSTANT && count.n > 0 && count.n < 64 ? count.n : 0;
            std::vector<Value> args(static_cast<size_t>(n) + 1, Value{OTHER, 0});
            for (int a = n; a >= 1; a--)
                args[static_cast<size_t>(a)] = pop();
            const std::string native = operand < s.imports.size() ? s.imports[operand] : std::string();
            for (int a = 1; a <= n; a++) {
                const TextArgument *use = text_argument(native, a);
                const Value &v = args[static_cast<size_t>(a)];
                if (!use)
                    continue;
                if (v.kind == STRING && v.n >= 0 && static_cast<size_t>(v.n) < uses.size() &&
                    !uses[static_cast<size_t>(v.n)])
                    uses[static_cast<size_t>(v.n)] = use;
                else if (v.kind == GLOBAL || v.kind == TABLE)
                    references.push_back({v.kind, v.n, use});
            }
            stack.clear();
        } else if (op == OP_PUSH_RESULT) {
            stack.push_back({OTHER, 0});
        } else if (op == OP_LOAD_GI_T2) {
            const Value index = pop();
            if (index.kind == CONSTANT)
                stack.push_back({GLOBAL, index.n});
            else if (index.kind == BASE)
                stack.push_back({TABLE, index.n});
            else
                stack.push_back({OTHER, 0});
        } else if (op >= OP_LOAD_GI_T1 && op <= OP_LOAD_LI_LAST) {
            pop();
            stack.push_back({OTHER, 0});
        } else {
            /* A jump, a call, a frame and the others end a statement. */
            stack.clear();
        }
        pc += length;
    }
    const size_t count = s.strings.size();
    for (const Reference &r : references) {
        for (int32_t g = r.n; g >= 0 && static_cast<size_t>(g) < s.globals.size(); g++) {
            const uint32_t value = s.globals[static_cast<size_t>(g)];
            if (value >= count || (r.kind == TABLE && value == 0))
                break;
            if (!uses[value])
                uses[value] = r.use;
            if (r.kind == GLOBAL)
                break;
        }
    }
    return uses;
}

struct ScriptRow {
    size_t string;
    std::string context;
};

/* The rows of a script: the strings its code shows that show something. */
std::vector<ScriptRow> script_rows(const Script &s) {
    const std::vector<const TextArgument *> uses = script_texts(s);
    std::vector<ScriptRow> rows;
    for (size_t i = 0; i < s.strings.size(); i++) {
        if (!uses[i] || !shows_something(s.strings[i]))
            continue;
        std::string context = decode_text(speaker_of(s.strings[i]), false);
        if (context.empty())
            context = std::string(uses[i]->native) + ", " + uses[i]->what;
        rows.push_back({i, context});
    }
    return rows;
}

/* The scripts the game reads, the place scripts (gSbPlaceScriptBuffer) and the battle scripts
 * (gSbBattleScriptArea) with the room of the buffer each is read into. */
struct ScriptKind {
    const char *folder;
    const char *table;
    size_t room;
};

const ScriptKind kScriptKinds[] = {
    {"cf", "scenes/", 0x14000},
    {"bat", "battles/", 0x10000},
};

const ScriptKind *script_kind_of_path(const std::string &path, std::string &name) {
    const std::string lower = lower_text(path);
    for (const ScriptKind &k : kScriptKinds) {
        const std::string folder = lower_text(language_path(k.folder, ""));
        if (starts_with(lower, folder) && ends_with(lower, ".sb") &&
            lower.find('\\', folder.size()) == std::string::npos) {
            name = path.substr(folder.size(), path.size() - folder.size() - 3);
            return &k;
        }
    }
    return nullptr;
}

const ScriptKind *script_kind_of_table(const std::string &table, std::string &name) {
    for (const ScriptKind &k : kScriptKinds)
        if (starts_with(table, k.table) && ends_with(table, ".csv") && table.size() > std::strlen(k.table) + 4) {
            name = table.substr(std::strlen(k.table), table.size() - std::strlen(k.table) - 4);
            if (name.find('/') == std::string::npos)
                return &k;
        }
    return nullptr;
}

/* ---- Text tables of the menus (.txd) ----
 *
 * mnu\us\menutext.txd: the count of its texts, the offset of each from the start of the file, the texts
 * each with its zero (messageTextGet). synopsis.txd, devchk.txd and discchg.txd: the offsets alone,
 * the first of which is the size of their table (captionTableRelocate, logo.c), then the texts. The
 * escapes \n, \b and \NNN of the last three are expanded when the game reads them, so the rows keep
 * them as written. */
struct TxdFile {
    const char *name;
    const char *table;
    bool counted;
    bool crlf;
    size_t room; /* the game's buffer for the file, 0 for one the game sizes by the file */
    const char *what;
};

const TxdFile kTxdFiles[] = {
    {"menutext.txd", "menus/menutext.csv", true, true, 16384, "system message"},
    {"synopsis.txd", "menus/synopsis.csv", false, false, 0x1FE00, "story so far"},
    {"devchk.txd", "menus/devchk.csv", false, false, 0, "start-up check"},
    {"discchg.txd", "menus/discchg.csv", false, false, 0, "disc change"},
};

/* The system messages the program shows its own text for (systemMessageTable.c, sComputerMessages):
 * the messages about the memory card, which the table of the program holds as entries of menus.csv. */
const int kReplacedMessages[] = {
#define X3_COMPUTER_MESSAGE(index, text_id) index,
#include "../include/x3_computer_messages.inc"
#undef X3_COMPUTER_MESSAGE
};

bool replaced_message(size_t n) {
    for (int k : kReplacedMessages)
        if (static_cast<size_t>(k) == n)
            return true;
    return false;
}

std::vector<uint8_t> build_txd(const TxdFile &t, const std::vector<std::string> &texts) {
    std::vector<uint8_t> out;
    size_t at = 4 * texts.size() + (t.counted ? 4 : 0);
    if (t.counted)
        put32(out, static_cast<uint32_t>(texts.size()));
    for (const std::string &text : texts) {
        put32(out, static_cast<uint32_t>(at));
        at += text.size() + 1;
    }
    for (const std::string &text : texts) {
        out.insert(out.end(), text.begin(), text.end());
        out.push_back(0);
    }
    return out;
}

bool read_txd(const TxdFile &t, const std::vector<uint8_t> &d, std::vector<std::string> &texts) {
    texts.clear();
    if (d.size() < 8)
        return false;
    const uint32_t count = t.counted ? le32(d.data()) : le32(d.data()) / 4;
    const size_t first = t.counted ? 4 : 0;
    if (count == 0 || first + 4 * static_cast<uint64_t>(count) > d.size())
        return false;
    for (uint32_t i = 0; i < count; i++) {
        std::string text;
        if (!c_string(d.data(), d.size(), le32(d.data() + first + 4 * i), text))
            return false;
        texts.push_back(text);
    }
    return build_txd(t, texts) == d;
}

/* ---- The menus' containers ----
 *
 * mnu\us\njBtlText.bin, njDBcommon.bin, DBC.bin, DBC2.bin, SegmentFileData.bin, njDataText.bin and
 * MVtext.bin: the count of their blocks and an offset and a size for each, the header filled with
 * 0x90 to 16 bytes, each block at a multiple of 16 bytes with 0x90 before it (tableResolveEntry of
 * databaseData.c reads a block's offset). A block is a text table, the offsets of its texts from the
 * start of the block, the first of which is the size of the offsets, or a run of records whose tag
 * names their kind, some of whose words are offsets of texts. The texts follow the table or the last
 * record, each with its zero, in the order of their offsets. A text may be named by several offsets
 * (the Database's bank titles): it is one row. */
struct RecordKind {
    char tag[4];
    uint32_t stride, words;
    int text_words[8];
    const char *word_names[8];
};

const RecordKind kRecordKinds[] = {
    {"DBF",
     0xD0,
     50,
     {3, 5, 9, 10, 11, 12, 13, 14},
     {"bank title", "entry name", "tier 1 short text", "tier 1 text", "tier 2 short text", "tier 2 text",
      "tier 3 short text", "tier 3 text"}},
    {"SEG", 0x30, 9, {1, 2, 5, 6, 7}, {"door number", "place", "short text", "detail text", "prize text"}},
    {"TOP", 0x20, 5, {1, 2, 3}, {"entry name", "help", "text while locked"}},
    {"CHA", 0x10, 4, {1, 3}, {"chapter name", "help"}},
    {"EVE", 0x20, 8, {1, 2}, {"event name", "scene name"}},
    {"MVD", 0x30, 9, {3, 4}, {"model name", "version name"}},
};

struct ContainerFile {
    const char *name;
    const char *table;
    size_t room; /* the game's buffer for the file */
};

const ContainerFile kContainerFiles[] = {
    {"DBC.bin", "database/DBC.csv", 0x80000},
    {"DBC2.bin", "database/DBC2.csv", 0x80000},
    {"njDBcommon.bin", "database/njDBcommon.csv", 0x800},
    {"njBtlText.bin", "menus/njBtlText.csv", 2048},
    {"SegmentFileData.bin", "menus/SegmentFileData.csv", 10240},
    {"njDataText.bin", "menus/njDataText.csv", 0x8000},
    {"MVtext.bin", "menus/MVtext.csv", 0xC800},
};

struct Slot {
    size_t at;        /* the place of the word in the block */
    std::string name; /* "<n>" or "<record>.<word>" */
    std::string what;
};

struct Block {
    std::vector<uint8_t> bytes;
    size_t prefix = 0; /* the table or the records, before the texts */
    bool records = false;
    std::vector<Slot> slots;
    std::map<uint32_t, std::string> texts; /* offset, text */
};

bool read_block(const uint8_t *p, size_t size, Block &b) {
    b = Block();
    b.bytes.assign(p, p + size);
    const RecordKind *kind = nullptr;
    for (const RecordKind &k : kRecordKinds)
        if (size >= 4 && std::memcmp(p, k.tag, 4) == 0)
            kind = &k;
    if (kind) {
        size_t n = 0;
        while (n * kind->stride + 4 <= size && std::memcmp(p + n * kind->stride, kind->tag, 4) == 0)
            n++;
        b.records = true;
        b.prefix = (n - 1) * kind->stride + 4 * static_cast<size_t>(kind->words);
        for (size_t r = 0; r < n; r++)
            for (int w = 0; w < 8 && kind->text_words[w]; w++)
                b.slots.push_back(
                    {r * kind->stride + 4 * static_cast<size_t>(kind->text_words[w]),
                     std::to_string(r) + "." + std::to_string(kind->text_words[w]),
                     std::string(kind->tag) + " record " + std::to_string(r) + ", " + kind->word_names[w]});
    } else {
        if (size < 4)
            return false;
        b.prefix = le32(p);
        if (b.prefix == 0 || b.prefix % 4)
            return false;
        for (size_t i = 0; i < b.prefix / 4; i++)
            b.slots.push_back({4 * i, std::to_string(i), "text " + std::to_string(i)});
    }
    if (b.prefix > size)
        return false;
    for (const Slot &s : b.slots) {
        const uint32_t at = le32(p + s.at);
        if (b.records && at == 0)
            continue;
        std::string text;
        if (at < b.prefix || !c_string(p, size, at, text))
            return false;
        b.texts[at] = text;
    }
    return true;
}

/* The block with the texts given (offset of the game's file, text) in place of its own: the texts
 * in the order of their offsets after the table or the records, and the words that name them
 * changed to their new places. */
std::vector<uint8_t> build_block(const Block &b, const std::map<uint32_t, std::string> &texts) {
    std::vector<uint8_t> out(b.bytes.begin(), b.bytes.begin() + b.prefix);
    std::map<uint32_t, uint32_t> moved;
    for (const auto &t : texts) {
        moved[t.first] = static_cast<uint32_t>(out.size());
        out.insert(out.end(), t.second.begin(), t.second.end());
        out.push_back(0);
    }
    for (const Slot &s : b.slots) {
        auto at = moved.find(le32(b.bytes.data() + s.at));
        if (at != moved.end())
            set32(out, s.at, at->second);
    }
    return out;
}

std::vector<uint8_t> build_container(const std::vector<std::vector<uint8_t>> &blocks) {
    std::vector<uint8_t> out;
    put32(out, static_cast<uint32_t>(blocks.size()));
    out.resize(4 + 8 * blocks.size(), 0);
    while (out.size() % 16)
        out.push_back(0x90);
    for (size_t i = 0; i < blocks.size(); i++) {
        while (out.size() % 16)
            out.push_back(0x90);
        set32(out, 4 + 8 * i, static_cast<uint32_t>(out.size()));
        set32(out, 8 + 8 * i, static_cast<uint32_t>(blocks[i].size()));
        out.insert(out.end(), blocks[i].begin(), blocks[i].end());
    }
    return out;
}

bool read_container(const std::vector<uint8_t> &d, std::vector<Block> &blocks) {
    blocks.clear();
    if (d.size() < 4)
        return false;
    const uint32_t count = le32(d.data());
    if (count == 0 || 4 + 8 * static_cast<uint64_t>(count) > d.size())
        return false;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t at = le32(d.data() + 4 + 8 * i), size = le32(d.data() + 8 + 8 * i);
        Block b;
        if (static_cast<uint64_t>(at) + size > d.size() || !read_block(d.data() + at, size, b))
            return false;
        blocks.push_back(std::move(b));
    }
    std::vector<std::vector<uint8_t>> built;
    for (const Block &b : blocks)
        built.push_back(build_block(b, b.texts));
    return build_container(built) == d;
}

struct ContainerRow {
    size_t block;
    uint32_t offset;
    std::string id; /* the part after the file's name */
    std::string context;
    int names = 1; /* the words that name the text */
};

/* The rows of a container: each text once, named by the first word that names it. The string "-1"
 * of a record names a tier of the Database that does not exist and is no row. */
std::vector<ContainerRow> container_rows(const std::vector<Block> &blocks) {
    std::vector<ContainerRow> rows;
    for (size_t k = 0; k < blocks.size(); k++) {
        const Block &b = blocks[k];
        std::map<uint32_t, size_t> first; /* offset, row */
        for (const Slot &s : b.slots) {
            const uint32_t at = le32(b.bytes.data() + s.at);
            auto text = b.texts.find(at);
            if (text == b.texts.end() || (b.records && text->second == "-1") || !shows_something(text->second))
                continue;
            auto known = first.find(at);
            if (known != first.end()) {
                rows[known->second].names++;
                continue;
            }
            first[at] = rows.size();
            rows.push_back({k, at, std::to_string(k) + ":" + s.name, s.what});
        }
    }
    for (ContainerRow &r : rows)
        if (r.names > 1)
            r.context += ", shared by " + std::to_string(r.names) + " places";
    return rows;
}

/* ---- Narrations ----
 *
 * mnu\pse\us\EP1.mes and EP2.mes, the narrations of the first two episodes that the Data menu plays
 * (NarrEv.c): a "#MESSAGE n" line starts the text of cut n, which runs to the next '#' or the end of
 * the file, its lines ended by CR LF. A row is the text without the line breaks at its end, which
 * stay (a line without its CR LF is not shown). Each message must fit the game's text block of
 * 0x7EC bytes, a header of 4 bytes before each line and a zero at the end. The other message
 * files of the folder are Japanese tests that the release never plays. */
const char *const kNarrations[] = {"EP1.mes", "EP2.mes"};
const size_t kNarrationRoom = 0x7EC;

struct Narration {
    long message;
    size_t start, end; /* the text's bytes in the file */
};

std::vector<Narration> narrations_of(const std::string &file) {
    std::vector<Narration> out;
    const std::string mark = "#MESSAGE";
    for (size_t at = file.find(mark); at != std::string::npos; at = file.find(mark, at + 1)) {
        const long message = std::strtol(file.c_str() + at + mark.size(), nullptr, 10);
        const size_t line = file.find('\n', at);
        if (line == std::string::npos)
            break;
        size_t end = file.find('#', line + 1);
        if (end == std::string::npos)
            end = file.size();
        size_t text_end = end;
        while (text_end > line + 1 && (file[text_end - 1] == '\r' || file[text_end - 1] == '\n'))
            text_end--;
        out.push_back({message, line + 1, text_end});
    }
    return out;
}

/* The bytes the game's text block takes for a message (narrEvCopyEntryText). */
size_t narration_size(const std::string &message) {
    size_t size = 1;
    for (size_t at = 0;;) {
        const size_t line = message.find("\r\n", at);
        if (line == std::string::npos)
            break;
        size += 4 + (line - at);
        at = line + 2;
    }
    return size;
}

/* ---- Captions ----
 *
 * evt\us\*.txt, mov\us\*.txt and mov\us\bat\*.txt (game_movie.c): a line that starts with a time
 * (captionParseTime) holds a caption after the spaces or tabs that follow the time, up to the end of
 * its line. "\n" in it starts a new line on the screen, "[base/ruby]" sets ruby. A file that starts
 * with "mono" (the opening's crawl) has records of three times and three frame values before the
 * text, which ends at the first control byte, and records with no second and third time name a
 * picture. Other lines (a ';' comment, "end") are no captions. */
struct CaptionFolder {
    const char *folder; /* below the language folder of mov or evt */
    const char *root;
    const char *table;
};

const CaptionFolder kCaptionFolders[] = {
    {"evt", "", "captions/evt/"},
    {"mov", "", "captions/mov/"},
    {"mov", "bat\\", "captions/bat/"},
};

struct Caption {
    size_t start, end; /* the text's bytes in the file */
    bool mono;
};

/* captionParseTime: digits with ':' between them, ended by ',' (taken) or a space, a tab, CR or LF,
 * then the spaces and tabs after it. Returns the place after it, or npos where the game's reader
 * would not end (a letter in a time). */
size_t caption_time(const std::string &f, size_t at, int &value) {
    if (at < f.size() && f[at] == '+')
        at++;
    int total = 0, colons = 0;
    for (;;) {
        int digits = 0;
        const size_t before = at;
        while (at < f.size() && f[at] >= '0' && f[at] <= '9')
            digits = digits * 10 + (f[at++] - '0');
        total += digits;
        if (at < f.size() && f[at] == ':') {
            colons++;
            total = total * 15 * (colons != 1 ? 2 : 4);
            at++;
        }
        if (at >= f.size())
            return std::string::npos;
        if (f[at] == ',') {
            at++;
            break;
        }
        if (f[at] == ' ' || f[at] == '\t' || f[at] == '\r' || f[at] == '\n')
            break;
        if (at == before)
            return std::string::npos;
    }
    while (at < f.size() && (f[at] == ' ' || f[at] == '\t'))
        at++;
    value = total;
    return at;
}

std::vector<Caption> captions_of(const std::string &f) {
    std::vector<Caption> out;
    const bool mono = f.compare(0, 4, "mono") == 0;
    for (size_t line = 0; line < f.size();) {
        size_t eol = f.find('\n', line);
        if (eol == std::string::npos)
            eol = f.size();
        size_t stop = eol > line && f[eol - 1] == '\r' ? eol - 1 : eol;
        const bool timed = line < stop && ((f[line] >= '0' && f[line] <= '9') || f[line] == '+');
        if (timed && !mono) {
            int frames = 0;
            const size_t text = caption_time(f, line, frames);
            if (text != std::string::npos && text <= stop) {
                const size_t cr = f.find('\r', text);
                out.push_back({text, cr != std::string::npos && cr < stop ? cr : stop, false});
            }
        } else if (timed) {
            size_t at = line;
            int times[3] = {0, 0, 0}, frame = 0;
            for (int k = 0; k < 3 && at != std::string::npos; k++)
                at = caption_time(f, at, times[k]);
            for (int k = 0; k < 3 && at != std::string::npos; k++)
                at = at < f.size() && f[at] == ',' ? at + 1 : caption_time(f, at, frame);
            if (at != std::string::npos && !(times[1] == 0 && times[2] == 0)) {
                size_t end = at;
                while (end < f.size() && static_cast<uint8_t>(f[end]) >= 0x20)
                    end++;
                out.push_back({at, end, true});
            }
        }
        line = eol + 1;
    }
    return out;
}

/* Why a caption's text cannot stand in its line, or empty. */
std::string caption_refusal(const std::string &bytes, bool mono) {
    for (unsigned char c : bytes)
        if (c == '\r' || c == '\n' || c == 0 || (mono && c < 0x20))
            return "a caption is one line: \\n in the text starts another line on the screen";
    if (!bytes.empty() && bytes.back() == '\\')
        return "a caption cannot end with a backslash, which takes the next character";
    for (size_t at = bytes.find('['); !mono && at != std::string::npos; at = bytes.find('[', at + 1)) {
        const size_t slash = bytes.find('/', at);
        if (slash == std::string::npos || bytes.find(']', slash) == std::string::npos)
            return "a [ in a caption starts ruby, written [base/ruby]";
    }
    return std::string();
}

/* ---- The puzzle game ----
 *
 * mg1\us\Message.Dat (loadingScreenRun of minigame_main.c): 1,024 32-bit offsets of texts from
 * 0x2800, the alignments and the default places of the messages, then the texts from 0x2800, each
 * with its zero, in the order of their numbers. The entries after the last text are 0. Texts 0x24B
 * and 0x24D are tables of the passwords (password.c, text_util.c), no rows.
 * mg1\jp\Message.Dat: 1,024 16-bit offsets from 0x0800, no alignment or default-position tables,
 * password tables at 0x248 and 0x24A. */
const size_t kPuzzleTexts = 1024, kPuzzleData = 0x2800, kPuzzleDataJp = 0x800;
const size_t kPuzzleTables[] = {0x24B, 0x24D};
const size_t kPuzzleTablesJp[] = {0x248, 0x24A};

std::vector<uint8_t> build_puzzle(const std::vector<uint8_t> &d, const std::vector<std::string> &texts) {
    const bool jp = current_language == "jp";
    const size_t base = jp ? kPuzzleDataJp : kPuzzleData;
    std::vector<uint8_t> out(d.begin(), d.begin() + base);
    for (size_t i = 0; i < texts.size(); i++) {
        const size_t rel = out.size() - base;
        if (jp)
            set16(out, 2 * i, static_cast<uint16_t>(rel));
        else
            set32(out, 4 * i, static_cast<uint32_t>(rel));
        out.insert(out.end(), texts[i].begin(), texts[i].end());
        out.push_back(0);
    }
    return out;
}

bool read_puzzle(const std::vector<uint8_t> &d, std::vector<std::string> &texts) {
    texts.clear();
    const bool jp = current_language == "jp";
    const size_t base = jp ? kPuzzleDataJp : kPuzzleData;
    if (d.size() < base)
        return false;
    size_t used = 0;
    for (size_t i = 0; i < kPuzzleTexts; i++)
        if (jp ? le16(d.data() + 2 * i) : le32(d.data() + 4 * i))
            used = i + 1;
    for (size_t i = 0; i < used; i++) {
        std::string text;
        const size_t off = jp ? le16(d.data() + 2 * i) : le32(d.data() + 4 * i);
        if (!c_string(d.data(), d.size(), base + off, text))
            return false;
        texts.push_back(text);
    }
    return true;
}

bool puzzle_row(const std::vector<std::string> &texts, size_t n) {
    const bool jp = current_language == "jp";
    for (size_t t : (jp ? kPuzzleTablesJp : kPuzzleTables))
        if (t == n)
            return false;
    return n < texts.size() && shows_something(texts[n]);
}

/* The texts the puzzle game draws with its own sprites instead of the font (x3_recordTextShow of
 * hud.c): the messages 0x37A to 0x3A4 of the US file, and every entry of the program's table for the
 * puzzle game but the ones its windows show. (The Japanese release has those messages in the program.) */
const size_t kSpriteFirst = 0x37A, kSpriteLast = 0x3A4;
const char *const kWindowEntries[] = {
    "board_play_this_stage_s_gimmickspeed_is",
    "board_play_the_japanese_edition_with_a",
    "g_stage_file_error_text",
    "g_result_times_text",
    "g_result_scores_text",
    "options_empty",
    "options_nohint",
    "minigame_main_start",
    "minigame_main_t863d082f",
    "minigame_main_time_rank_n1st_h1_m1",
    "minigame_main_nums_rank_n1st_num1_pts",
    "minigame_main_lf_l_nr_n_bls",
    "minigame_main_xx_yy_zz",
};

bool sprite_message(size_t n) {
    return current_language != "jp" && n >= kSpriteFirst && n <= kSpriteLast;
}

bool sprite_entry(const std::string &unit, const std::string &key) {
    if (unit != "ov04")
        return false;
    for (const char *entry : kWindowEntries)
        if (key == entry)
            return false;
    return true;
}

/* Why the sprites cannot show a text, empty when they can. A small ASCII letter takes its capital. */
std::string sprite_refusal(const std::string &bytes) {
    for (size_t i = 0; i < bytes.size(); i++) {
        const char c = bytes[i];
        const bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (letter || (c >= '0' && c <= '9') || (c && std::strchr(" /:.!?()>-+*", c)))
            continue;
        const bool pair =
            i + 1 < bytes.size() && font_pair(static_cast<uint8_t>(c), static_cast<uint8_t>(bytes[i + 1]));
        return "the puzzle game draws this text with its own sprites, not with the font, and has none for \"" +
               decode_text(bytes.substr(i, pair ? 2 : 1), false) +
               "\" (it has A to Z, 0 to 9, the space and / : . ! ? ( ) > - + *)";
    }
    return std::string();
}

/* ---- The program's text tables ---- */

struct Unit {
    const char *unit;
    const char *table;
    const char *what;
};

const Unit kUnits[] = {
    {"main", "menus.csv", "the main program"},
    {"ov04", "puzzle.csv", "the puzzle game"},
};

/* The entries the program copies into character arrays of a fixed size (X3_TEXT_ARRAY_CELL). */
struct Cell {
    const char *unit;
    const char *key;
    int size;
};

const Cell kCells[] = {
#include "x3_text_cells.inc"
};

int cell_size(const std::string &unit, const std::string &key) {
    for (const Cell &c : kCells)
        if (unit == c.unit && key == c.key)
            return c.size;
    return 0;
}

std::vector<zgc::TableEntry> merged_table(ZfsSystem *files, const std::string &key) {
    std::vector<std::string> layers;
    for (int depth = 0; depth < 8; depth++) {
        ZfsFile *f = zfs_open_layer(files, key.c_str(), depth);
        if (!f)
            break;
        std::string text(static_cast<size_t>(zfs_size(f)), '\0');
        if (!text.empty() && zfs_read(f, 0, &text[0], static_cast<int64_t>(text.size())) != Z_OK)
            text.clear();
        zfs_close(f);
        layers.push_back(std::move(text));
    }
    std::vector<zgc::TableEntry> entries;
    std::map<std::string, size_t> at;
    for (size_t k = layers.size(); k-- > 0;) {
        for (zgc::TableEntry &e : zgc::parse_text_table(layers[k])) {
            auto known = at.find(e.key);
            if (known != at.end()) {
                const std::string source = entries[known->second].source;
                entries[known->second] = e;
                entries[known->second].source = source;
            } else {
                at[e.key] = entries.size();
                entries.push_back(std::move(e));
            }
        }
    }
    return entries;
}

std::string table_key(const Unit &u) {
    return std::string("text\\") + u.unit + ".en.txt";
}

} // namespace

std::string decode_text(const std::string &text_bytes, bool crlf) {
    if (current_language == "jp") {
        if (!crlf)
            return zgc::decode_game_text(jis_font(), text_bytes);
        std::string out;
        size_t pos = 0;
        while (pos < text_bytes.size()) {
            const size_t next = text_bytes.find("\r\n", pos);
            const size_t end = next == std::string::npos ? text_bytes.size() : next;
            std::string piece = zgc::decode_game_text(jis_font(), text_bytes.substr(pos, end - pos));
            for (size_t k = 0; k < piece.size(); k++) {
                if (piece[k] == '\n')
                    out += "{0a}";
                else
                    out += piece[k];
            }
            if (next == std::string::npos)
                break;
            out += '\n';
            pos = next + 2;
        }
        return out;
    }
    const Charset &set = charset();
    std::string out;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(text_bytes.data());
    const size_t size = text_bytes.size();
    for (size_t i = 0; i < size;) {
        const uint8_t b = p[i];
        if (crlf && b == '\r' && i + 1 < size && p[i + 1] == '\n') {
            out += '\n';
            i += 2;
        } else if ((b == '\n' && !crlf) || b == '\t') {
            out += static_cast<char>(b);
            i++;
        } else if (b < 0x20 || b == 0x7F) {
            /* A control code with its operands, or the code alone when its operands are printable
             * characters, so that letters after a code stay readable. */
            size_t n = b == 0x7F ? 1 : control_size(p + i, size - i);
            bool printable = true;
            for (size_t k = 1; k < n; k++)
                printable = printable && p[i + k] >= 0x20 && p[i + k] < 0x7F;
            if (printable)
                n = 1;
            put_tag(out, p + i, n);
            i += n;
        } else if (b == '{' || b == '}') {
            out += static_cast<char>(b);
            out += static_cast<char>(b);
            i++;
        } else if (b < 0x80) {
            out += static_cast<char>(b);
            i++;
        } else if (i + 1 < size && font_pair(b, p[i + 1])) {
            const uint16_t code = static_cast<uint16_t>(b << 8 | p[i + 1]);
            auto c = set.pair_char.find(code);
            if (c != set.pair_char.end())
                put_utf8(out, c->second);
            else
                put_tag(out, p + i, 2);
            i += 2;
        } else {
            const uint32_t c = Charset::single(b);
            if (c)
                put_utf8(out, c);
            else
                put_tag(out, p + i, 1);
            i++;
        }
    }
    return out;
}

bool encode_text(const std::string &text, bool crlf, std::string &out, std::string &error) {
    if (current_language == "jp") {
        if (!crlf)
            return zgc::encode_game_text(jis_font(), text, out, error);
        out.clear();
        size_t pos = 0;
        while (pos <= text.size()) {
            const size_t next = text.find('\n', pos);
            const size_t end = next == std::string::npos ? text.size() : next;
            std::string piece;
            if (!zgc::encode_game_text(jis_font(), text.substr(pos, end - pos), piece, error))
                return false;
            out += piece;
            if (next == std::string::npos)
                break;
            out += "\r\n";
            pos = next + 1;
        }
        return true;
    }
    const Charset &set = charset();
    out.clear();
    std::vector<size_t> singles; /* where a character became one byte from 0x80 */
    for (size_t i = 0; i < text.size();) {
        const char ch = text[i];
        if (ch == '{') {
            if (i + 1 < text.size() && text[i + 1] == '{') {
                out += '{';
                i += 2;
                continue;
            }
            const size_t end = text.find('}', i + 1);
            if (end == std::string::npos) {
                error = "a { is not closed (write {{ for the character {)";
                return false;
            }
            const std::string tag = text.substr(i + 1, end - i - 1);
            std::string tagged;
            for (size_t k = 0; k < tag.size();) {
                if (tag[k] == ' ') {
                    k++;
                    continue;
                }
                if (k + 1 >= tag.size() || hex_value(tag[k]) < 0 || hex_value(tag[k + 1]) < 0 ||
                    (k + 2 < tag.size() && tag[k + 2] != ' ')) {
                    tagged.clear();
                    break;
                }
                tagged += static_cast<char>(hex_value(tag[k]) * 16 + hex_value(tag[k + 1]));
                k += 2;
            }
            if (tagged.empty()) {
                error = "{" + tag +
                        "} is no tag: a tag holds bytes in hexadecimal, such as {0c 80 80 80} (write {{ and }} for "
                        "the characters { and })";
                return false;
            }
            out += tagged;
            i = end + 1;
            continue;
        }
        if (ch == '}') {
            if (i + 1 < text.size() && text[i + 1] == '}') {
                out += '}';
                i += 2;
                continue;
            }
            error = "a } stands alone (write }} for the character })";
            return false;
        }
        uint32_t c = 0;
        size_t n = 0;
        if (!get_utf8(text, i, c, n)) {
            error = "the text is not UTF-8";
            return false;
        }
        if (c == '\n') {
            out += crlf ? "\r\n" : "\n";
        } else if (c == '\t') {
            out += '\t';
        } else if (c < 0x20 || c == 0x7F) {
            char why[96];
            std::snprintf(why, sizeof(why), "the control character U+%04X is no text (write it as a tag {%02x})",
                          static_cast<unsigned>(c), static_cast<unsigned>(c));
            error = why;
            return false;
        } else if (c < 0x80) {
            out += static_cast<char>(c);
        } else {
            auto pair = set.char_pair.find(c);
            auto single = set.char_byte.find(c);
            if (pair != set.char_pair.end()) {
                out += static_cast<char>(pair->second >> 8);
                out += static_cast<char>(pair->second & 0xFF);
            } else if (single != set.char_byte.end()) {
                singles.push_back(out.size());
                out += static_cast<char>(single->second);
            } else {
                std::string shown;
                put_utf8(shown, c);
                char why[160];
                std::snprintf(why, sizeof(why), "the font of the game cannot draw the character %s (U+%04X)",
                              shown.c_str(), static_cast<unsigned>(c));
                error = why;
                return false;
            }
        }
        i += n;
    }
    /* A letter of one byte that the font reads together with the next byte as one of its pairs. */
    for (size_t at : singles)
        if (at + 1 < out.size() && font_pair(static_cast<uint8_t>(out[at]), static_cast<uint8_t>(out[at + 1]))) {
            std::string shown;
            put_utf8(shown, static_cast<uint8_t>(out[at]));
            error = "the font reads the character " + shown +
                    " with the character after it as one of its symbols (write it as a tag, such as {" +
                    std::string(1, kHex[static_cast<uint8_t>(out[at]) >> 4]) +
                    std::string(1, kHex[static_cast<uint8_t>(out[at]) & 15]) + "})";
            return false;
        }
    return true;
}

namespace {

/* The export of each kind of file, in the order of the tables. */
using RowFn = void (*)(void *, const ZGameTextRow *);

int export_script(ZfsSystem *files, const std::string &path, RowFn row, void *user) {
    std::string name, why;
    const ScriptKind *kind = script_kind_of_path(path, name);
    std::vector<uint8_t> data;
    Script script;
    if (!kind || !read_file(files, path, data) || !read_script(data, script, why))
        return 0;
    const std::string table = kind->table + name + ".csv";
    int count = 0;
    for (const ScriptRow &r : script_rows(script)) {
        emit(row, user, table, name + ":" + std::to_string(r.string), r.context,
             decode_text(script.strings[r.string], false), path);
        count++;
    }
    return count;
}

int export_txd(ZfsSystem *files, const TxdFile &t, RowFn row, void *user) {
    const std::string path = language_path("mnu", t.name);
    std::vector<uint8_t> data;
    std::vector<std::string> texts;
    if (!read_file(files, path, data) || !read_txd(t, data, texts))
        return 0;
    const std::string name = file_stem(t.name);
    int count = 0;
    for (size_t k = 0; k < texts.size(); k++) {
        if (!shows_something(texts[k]) || (t.counted && replaced_message(k)))
            continue;
        emit(row, user, t.table, name + ":" + std::to_string(k), std::string(t.what) + " " + std::to_string(k),
             decode_text(texts[k], t.crlf), path);
        count++;
    }
    return count;
}

int export_container(ZfsSystem *files, const ContainerFile &c, RowFn row, void *user) {
    const std::string path = language_path("mnu", c.name);
    std::vector<uint8_t> data;
    std::vector<Block> blocks;
    if (!read_file(files, path, data) || !read_container(data, blocks))
        return 0;
    const std::string name = file_stem(c.name);
    int count = 0;
    for (const ContainerRow &r : container_rows(blocks)) {
        emit(row, user, c.table, name + ":" + r.id, "block " + std::to_string(r.block) + ", " + r.context,
             decode_text(blocks[r.block].texts.at(r.offset), false), path);
        count++;
    }
    return count;
}

int export_narration(ZfsSystem *files, const char *file_name, RowFn row, void *user) {
    const std::string path = language_path("mnu\\pse", file_name);
    std::vector<uint8_t> data;
    if (!read_file(files, path, data))
        return 0;
    const std::string file(data.begin(), data.end()), name = file_stem(file_name);
    int count = 0;
    for (const Narration &n : narrations_of(file)) {
        const std::string text = file.substr(n.start, n.end - n.start);
        if (!shows_something(text))
            continue;
        emit(row, user, "narration/" + name + ".csv", name + ":" + std::to_string(n.message),
             "cut " + std::to_string(n.message), decode_text(text, true), path);
        count++;
    }
    return count;
}

/* The caption folder of a path and the movie's name, null for no caption file. */
const CaptionFolder *caption_folder_of_path(const std::string &path, std::string &name) {
    const std::string lower = lower_text(path);
    const CaptionFolder *found = nullptr;
    for (const CaptionFolder &c : kCaptionFolders) {
        const std::string folder = lower_text(language_path(c.folder, c.root));
        if (starts_with(lower, folder) && ends_with(lower, ".txt") &&
            lower.find('\\', folder.size()) == std::string::npos) {
            found = &c;
            name = path.substr(folder.size(), path.size() - folder.size() - 4);
        }
    }
    return found;
}

std::string caption_path(const CaptionFolder &c, const std::string &name) {
    return language_path(c.folder, c.root) + name + ".txt";
}

int export_captions(ZfsSystem *files, const std::string &path, RowFn row, void *user) {
    std::string name;
    const CaptionFolder *folder = caption_folder_of_path(path, name);
    std::vector<uint8_t> data;
    if (!folder || !read_file(files, path, data))
        return 0;
    const std::string file(data.begin(), data.end());
    const std::string table = folder->table + name + ".csv";
    const std::vector<Caption> captions = captions_of(file);
    int count = 0;
    for (size_t k = 0; k < captions.size(); k++) {
        const std::string text = file.substr(captions[k].start, captions[k].end - captions[k].start);
        if (!shows_something(text))
            continue;
        const size_t line = file.rfind('\n', captions[k].start);
        const size_t time = line == std::string::npos ? 0 : line + 1;
        const size_t time_end = file.find_first_of(" \t,", time);
        emit(row, user, table, name + ":" + std::to_string(k + 1),
             "at " + file.substr(time, (time_end == std::string::npos ? captions[k].start : time_end) - time),
             decode_text(text, false), path);
        count++;
    }
    return count;
}

int export_puzzle(ZfsSystem *files, RowFn row, void *user) {
    const std::string path = language_path("mg1", "Message.Dat");
    std::vector<uint8_t> data;
    std::vector<std::string> texts;
    if (!read_file(files, path, data) || !read_puzzle(data, texts))
        return 0;
    int count = 0;
    for (size_t k = 0; k < texts.size(); k++) {
        if (!puzzle_row(texts, k))
            continue;
        emit(row, user, "puzzle/Message.csv", "Message:" + std::to_string(k), "message " + std::to_string(k),
             decode_text(texts[k], false), path);
        count++;
    }
    return count;
}

/* The bytes of a row's text in the font's encoding, false with the reason in why. */
bool row_bytes(const ZGameTextRow &r, bool crlf, std::string &bytes, std::string &why) {
    if (!encode_text(r.text, crlf, bytes, why))
        return false;
    if (bytes.find('\0') != std::string::npos) {
        why = "a text of the game cannot hold {00}, which ends it";
        return false;
    }
    return true;
}

std::string conversions_refusal(const std::string &bytes, const std::string &original) {
    if (zgc::text_conversions(bytes) == zgc::text_conversions(original))
        return std::string();
    return "the text has the conversions \"" + zgc::text_conversions(bytes) + "\" where the game passes \"" +
           zgc::text_conversions(original) + "\" (keep %d, %s and the others, in their order)";
}

std::string room_refusal(const std::string &path, size_t size, size_t room) {
    return path + " would be " + std::to_string(size) + " bytes, more than the game's buffer of " +
           std::to_string(room) + " for it";
}

} // namespace

int text_export(ZfsSystem *files, const char *const *paths, int path_count,
                void (*row)(void *user, const ZGameTextRow *row), void *user, char *error, size_t error_size) {
    (void)error;
    (void)error_size;
    if (!files || !row || (path_count > 0 && !paths))
        return Z_ERROR_INVALID_ARGUMENT;
    current_language = detect_language(files);
    std::vector<std::string> sorted;
    std::set<std::string> chosen;
    for (int i = 0; i < path_count; i++)
        if (paths[i]) {
            sorted.push_back(paths[i]);
            chosen.insert(lower_text(paths[i]));
        }
    std::sort(sorted.begin(), sorted.end());
    auto has = [&](const std::string &path) { return chosen.count(lower_text(path)) != 0; };
    int count = 0;
    for (const ScriptKind &kind : kScriptKinds)
        for (const std::string &path : sorted) {
            std::string name;
            if (script_kind_of_path(path, name) == &kind)
                count += export_script(files, path, row, user);
        }
    if (has(language_path("mnu", kTxdFiles[0].name)))
        count += export_txd(files, kTxdFiles[0], row, user);
    for (const ContainerFile &c : kContainerFiles)
        if (has(language_path("mnu", c.name)))
            count += export_container(files, c, row, user);
    for (size_t k = 1; k < sizeof(kTxdFiles) / sizeof(kTxdFiles[0]); k++)
        if (has(language_path("mnu", kTxdFiles[k].name)))
            count += export_txd(files, kTxdFiles[k], row, user);
    for (const char *narration : kNarrations)
        if (has(language_path("mnu\\pse", narration)))
            count += export_narration(files, narration, row, user);
    for (const CaptionFolder &folder : kCaptionFolders)
        for (const std::string &path : sorted) {
            std::string name;
            if (caption_folder_of_path(path, name) == &folder)
                count += export_captions(files, path, row, user);
        }
    if (has(language_path("mg1", "Message.Dat")))
        count += export_puzzle(files, row, user);
    for (const Unit &u : kUnits) {
        const std::string key = table_key(u);
        for (const zgc::TableEntry &e : merged_table(files, key)) {
            std::string context = u.what;
            if (!e.source.empty())
                context += ", " + e.source;
            emit(row, user, u.table, e.key, context, decode_text(e.bytes, false), key);
            count++;
        }
    }
    return count;
}

int text_import(ZfsSystem *files, const ZGameTextRow *rows, int count,
                void (*file)(void *user, const char *key, const void *data, size_t size),
                void (*problem)(void *user, int row, const char *text), void *user, char *error, size_t error_size) {
    (void)error;
    (void)error_size;
    if (!files || !file || count < 0 || (count > 0 && !rows))
        return Z_ERROR_INVALID_ARGUMENT;
    current_language = detect_language(files);
    auto refuse = [&](int index, const std::string &why) {
        if (problem)
            problem(user, index, why.c_str());
    };
    auto refuse_all = [&](const std::vector<int> &list, const std::string &why) {
        for (int i : list)
            refuse(i, why);
    };
    auto write = [&](const std::string &key, const std::vector<uint8_t> &data) {
        file(user, key.c_str(), data.data(), data.size());
    };
    std::map<std::string, std::vector<int>> by_table;
    for (int i = 0; i < count; i++) {
        if (!rows[i].file || !rows[i].id || !rows[i].text) {
            refuse(i, "the row has no table, id or text");
            continue;
        }
        by_table[rows[i].file].push_back(i);
    }
    for (const auto &table : by_table) {
        const std::string &name = table.first;
        const std::vector<int> &list = table.second;

        /* The program's text tables: the entries the rows change. */
        const Unit *unit = nullptr;
        for (const Unit &u : kUnits)
            if (name == u.table)
                unit = &u;
        if (unit) {
            const std::string key = table_key(*unit);
            std::map<std::string, zgc::TableEntry> entries;
            for (zgc::TableEntry &e : merged_table(files, key))
                entries[e.key] = e;
            std::string out = "# Entries of " + key + " that the text tables of mods change.\n";
            int changed = 0;
            for (int i : list) {
                auto at = entries.find(rows[i].id);
                if (at == entries.end()) {
                    refuse(i, "the table " + key + " has no entry " + rows[i].id);
                    continue;
                }
                std::string bytes, why;
                if (!row_bytes(rows[i], false, bytes, why)) {
                    refuse(i, why);
                    continue;
                }
                if (bytes == at->second.bytes)
                    continue;
                why = conversions_refusal(bytes, at->second.bytes);
                if (why.empty() && sprite_entry(unit->unit, rows[i].id))
                    why = sprite_refusal(bytes);
                const int size = cell_size(unit->unit, rows[i].id);
                if (why.empty() && size > 0 && bytes.size() > static_cast<size_t>(size))
                    why = "the text has " + std::to_string(bytes.size()) + " bytes and the game keeps it in " +
                          std::to_string(size);
                if (!why.empty()) {
                    refuse(i, why);
                    continue;
                }
                out += zgc::format_table_entry(rows[i].id, bytes) + "\n";
                changed++;
            }
            if (changed)
                file(user, key.c_str(), out.data(), out.size());
            continue;
        }

        /* A script: the strings the rows change, the code and the other sections as they are. */
        std::string script_name;
        if (const ScriptKind *kind = script_kind_of_table(name, script_name)) {
            const std::string path = language_path(kind->folder, script_name + ".sb");
            std::vector<uint8_t> data;
            Script script;
            std::string why;
            if (!read_file(files, path, data) || !read_script(data, script, why)) {
                refuse_all(list, why.empty() ? "the game has no script " + path : path + ": " + why);
                continue;
            }
            std::set<size_t> known;
            for (const ScriptRow &r : script_rows(script))
                known.insert(r.string);
            std::vector<std::string> strings = script.strings;
            std::vector<int> applied;
            for (int i : list) {
                const long n = id_number(rows[i].id, script_name);
                std::string bytes;
                if (n < 0 || !known.count(static_cast<size_t>(n))) {
                    refuse(i, "the script " + path + " shows no text " + rows[i].id);
                } else if (!row_bytes(rows[i], false, bytes, why)) {
                    refuse(i, why);
                } else if (bytes.empty()) {
                    refuse(i, "a text of a script has at least one byte");
                } else {
                    strings[static_cast<size_t>(n)] = bytes;
                    applied.push_back(i);
                }
            }
            if (strings == script.strings)
                continue;
            const std::vector<uint8_t> out = build_script(script, strings);
            if (out.size() > kind->room) {
                refuse_all(applied, room_refusal(path, out.size(), kind->room));
                continue;
            }
            write(path, out);
            continue;
        }

        /* A text table of the menus: written again whole, its texts in their order. */
        const TxdFile *txd = nullptr;
        for (const TxdFile &t : kTxdFiles)
            if (name == t.table)
                txd = &t;
        if (txd) {
            const std::string path = language_path("mnu", txd->name), stem = file_stem(txd->name);
            std::vector<uint8_t> data;
            std::vector<std::string> texts;
            if (!read_file(files, path, data) || !read_txd(*txd, data, texts)) {
                refuse_all(list, "the game has no menu texts " + path);
                continue;
            }
            std::vector<std::string> edited = texts;
            std::vector<int> applied;
            for (int i : list) {
                const long n = id_number(rows[i].id, stem);
                std::string bytes, why;
                if (n < 0 || static_cast<size_t>(n) >= texts.size() ||
                    !shows_something(texts[static_cast<size_t>(n)]) ||
                    (txd->counted && replaced_message(static_cast<size_t>(n)))) {
                    refuse(i, "the menu texts " + path + " have no text " + rows[i].id);
                } else if (!row_bytes(rows[i], txd->crlf, bytes, why)) {
                    refuse(i, why);
                } else if (!(why = conversions_refusal(bytes, texts[static_cast<size_t>(n)])).empty()) {
                    refuse(i, why);
                } else {
                    edited[static_cast<size_t>(n)] = bytes;
                    applied.push_back(i);
                }
            }
            if (edited == texts)
                continue;
            const std::vector<uint8_t> out = build_txd(*txd, edited);
            if (txd->room && out.size() > txd->room) {
                refuse_all(applied, room_refusal(path, out.size(), txd->room));
                continue;
            }
            write(path, out);
            continue;
        }

        /* A container of the menus: the blocks whose texts change are built again. */
        const ContainerFile *container = nullptr;
        for (const ContainerFile &c : kContainerFiles)
            if (name == c.table)
                container = &c;
        if (container) {
            const std::string path = language_path("mnu", container->name), stem = file_stem(container->name);
            std::vector<uint8_t> data;
            std::vector<Block> blocks;
            if (!read_file(files, path, data) || !read_container(data, blocks)) {
                refuse_all(list, "the game has no menu data " + path);
                continue;
            }
            std::map<std::string, std::pair<size_t, uint32_t>> ids; /* id, block and offset */
            for (const ContainerRow &r : container_rows(blocks))
                ids[stem + ":" + r.id] = {r.block, r.offset};
            std::vector<std::map<uint32_t, std::string>> texts;
            for (const Block &b : blocks)
                texts.push_back(b.texts);
            std::vector<int> applied;
            bool changed = false;
            for (int i : list) {
                auto at = ids.find(rows[i].id);
                std::string bytes, why;
                if (at == ids.end()) {
                    refuse(i, "the menu data " + path + " have no text " + rows[i].id);
                } else if (!row_bytes(rows[i], false, bytes, why)) {
                    refuse(i, why);
                } else {
                    std::string &text = texts[at->second.first][at->second.second];
                    changed = changed || text != bytes;
                    text = bytes;
                    applied.push_back(i);
                }
            }
            if (!changed)
                continue;
            std::vector<std::vector<uint8_t>> built;
            for (size_t k = 0; k < blocks.size(); k++)
                built.push_back(build_block(blocks[k], texts[k]));
            const std::vector<uint8_t> out = build_container(built);
            if (out.size() > container->room) {
                refuse_all(applied, room_refusal(path, out.size(), container->room));
                continue;
            }
            write(path, out);
            continue;
        }

        /* A narration: the texts of the cuts the rows change, the rest of the file as it is. */
        if (starts_with(name, "narration/") && ends_with(name, ".csv")) {
            const std::string stem = name.substr(10, name.size() - 14);
            const char *narration = nullptr;
            for (const char *n : kNarrations)
                if (file_stem(n) == stem)
                    narration = n;
            const std::string path = narration ? language_path("mnu\\pse", narration) : "";
            std::vector<uint8_t> data;
            if (!narration || !read_file(files, path, data)) {
                refuse_all(list, "the game has no narration " + stem);
                continue;
            }
            std::string text(data.begin(), data.end());
            const std::vector<Narration> messages = narrations_of(text);
            std::map<size_t, std::string> replaced; /* message, bytes */
            for (int i : list) {
                const long n = id_number(rows[i].id, stem);
                size_t k = 0;
                while (k < messages.size() && messages[k].message != n)
                    k++;
                std::string bytes, why;
                if (n < 0 || k == messages.size() ||
                    !shows_something(text.substr(messages[k].start, messages[k].end - messages[k].start))) {
                    refuse(i, "the narration " + path + " has no message " + rows[i].id);
                } else if (!row_bytes(rows[i], true, bytes, why)) {
                    refuse(i, why);
                } else if (bytes.find('#') != std::string::npos) {
                    refuse(i, "a # ends the text of a narration's cut");
                } else if (narration_size(bytes + "\r\n") > kNarrationRoom) {
                    refuse(i, "the message takes " + std::to_string(narration_size(bytes + "\r\n")) +
                                  " bytes of the game's text block of " + std::to_string(kNarrationRoom));
                } else {
                    replaced[k] = bytes;
                }
            }
            bool changed = false;
            for (auto at = replaced.rbegin(); at != replaced.rend(); ++at) {
                const Narration &m = messages[at->first];
                if (text.compare(m.start, m.end - m.start, at->second) == 0)
                    continue;
                text.replace(m.start, m.end - m.start, at->second);
                changed = true;
            }
            if (changed)
                file(user, path.c_str(), text.data(), text.size());
            continue;
        }

        /* Captions: the texts of the lines the rows change, every other byte as it is. */
        const CaptionFolder *folder = nullptr;
        std::string movie;
        for (const CaptionFolder &c : kCaptionFolders)
            if (starts_with(name, c.table) && ends_with(name, ".csv") &&
                name.find('/', std::strlen(c.table)) == std::string::npos) {
                folder = &c;
                movie = name.substr(std::strlen(c.table), name.size() - std::strlen(c.table) - 4);
            }
        if (folder) {
            const std::string path = caption_path(*folder, movie);
            std::vector<uint8_t> data;
            if (!read_file(files, path, data)) {
                refuse_all(list, "the game has no captions " + path);
                continue;
            }
            std::string text(data.begin(), data.end());
            const std::vector<Caption> captions = captions_of(text);
            std::map<size_t, std::string> replaced; /* caption, bytes */
            for (int i : list) {
                const long n = id_number(rows[i].id, movie);
                std::string bytes, why;
                if (n < 1 || static_cast<size_t>(n) > captions.size() ||
                    !shows_something(text.substr(captions[static_cast<size_t>(n) - 1].start,
                                                 captions[static_cast<size_t>(n) - 1].end -
                                                     captions[static_cast<size_t>(n) - 1].start))) {
                    refuse(i, "the captions " + path + " have no caption " + rows[i].id);
                } else if (!row_bytes(rows[i], false, bytes, why)) {
                    refuse(i, why);
                } else if (!(why = caption_refusal(bytes, captions[static_cast<size_t>(n) - 1].mono)).empty()) {
                    refuse(i, why);
                } else {
                    replaced[static_cast<size_t>(n) - 1] = bytes;
                }
            }
            bool changed = false;
            for (auto at = replaced.rbegin(); at != replaced.rend(); ++at) {
                const Caption &c = captions[at->first];
                if (text.compare(c.start, c.end - c.start, at->second) == 0)
                    continue;
                text.replace(c.start, c.end - c.start, at->second);
                changed = true;
            }
            if (changed)
                file(user, path.c_str(), text.data(), text.size());
            continue;
        }

        /* The puzzle game's messages: written again whole, the positions of the messages as they are. */
        if (name == "puzzle/Message.csv") {
            const std::string path = language_path("mg1", "Message.Dat");
            const std::string stem = name.substr(7, name.size() - 11);
            std::vector<uint8_t> data;
            std::vector<std::string> texts;
            if (!read_file(files, path, data) || !read_puzzle(data, texts)) {
                refuse_all(list, "the game has no puzzle messages " + path);
                continue;
            }
            std::vector<std::string> edited = texts;
            for (int i : list) {
                const long n = id_number(rows[i].id, stem);
                std::string bytes, why;
                if (n < 0 || !puzzle_row(texts, static_cast<size_t>(n)))
                    refuse(i, "the puzzle messages " + path + " have no text " + rows[i].id);
                else if (!row_bytes(rows[i], false, bytes, why))
                    refuse(i, why);
                else if (bytes != texts[static_cast<size_t>(n)] && sprite_message(static_cast<size_t>(n)) &&
                         !(why = sprite_refusal(bytes)).empty())
                    refuse(i, why);
                else
                    edited[static_cast<size_t>(n)] = bytes;
            }
            if (edited != texts)
                write(path, build_puzzle(data, edited));
            continue;
        }

        refuse_all(list, "the game has no text table " + name);
    }
    return Z_OK;
}

} // namespace x3
