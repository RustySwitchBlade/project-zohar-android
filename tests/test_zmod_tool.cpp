/* zmod, the modding tool (tools/zmod/zmod_tool.h), on a small game made here: new, extract into the
 * kind folders (with --raw also the files and members) and of the text tables, its patterns and its
 * second run, diff of an edited tree into a mod (a member, a picture enlarged by a whole factor, a
 * form of the game's export hook, a row of a text table; a picture saved again with the same pixels
 * is no change), check of a sound, of a text table and of a faulty mod, pack, the mod mounted with
 * its generated layer, the rows of two mods merged in one layer with their conflict, and a glyph
 * patch of a mod. */
#include "zmod_tool.h"

#include "ztest.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zmod.h"
#include "zohar/zr.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <vector>

namespace fs = std::filesystem;

#define CHECK_TEXT(a, b) ZTEST_CHECK(std::string(a) == std::string(b))

namespace {

std::string read_text(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void write_text(const fs::path &path, const std::string &text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string read_entry(ZfsSystem *files, const char *path) {
    ZfsFile *f = zfs_open(files, path);
    if (!f)
        return "<none>";
    std::string text(static_cast<size_t>(zfs_size(f)), '\0');
    zfs_read(f, 0, text.data(), static_cast<int64_t>(text.size()));
    zfs_close(f);
    return text;
}

/* ---- The game: data\box.bin of 4-byte members, data\pic.xtx with a twin of two pictures,
 * data\plain.txt with a form words.wav (the text in capitals), data\script.bin of strings, one a
 * line ---- */

bool t_is_container(const char *path) {
    return std::strcmp(path, "data\\box.bin") == 0;
}

int t_split(const char *path, const void *data, size_t size, void (*member)(void *, int, const void *, size_t),
            void *user, char *error, size_t error_size) {
    (void)path;
    if (size % 4 != 0) {
        std::snprintf(error, error_size, "not whole members");
        return Z_ERROR_FORMAT;
    }
    for (size_t i = 0; i < size / 4; i++)
        member(user, static_cast<int>(i), static_cast<const uint8_t *>(data) + i * 4, 4);
    return static_cast<int>(size / 4);
}

int t_join(const char *path, const void *original, size_t size, const ZGameBytes *members, int count,
           void (*out)(void *, const void *, size_t), void *user, char *error, size_t error_size) {
    (void)path;
    (void)original;
    if (static_cast<size_t>(count) != size / 4) {
        std::snprintf(error, error_size, "other count");
        return Z_ERROR_FORMAT;
    }
    for (int i = 0; i < count; i++)
        out(user, members[i].data, members[i].size);
    return Z_OK;
}

bool t_feeds_twins(const char *path) {
    return t_is_container(path);
}

int t_build_twins(ZGameTwinJob *job) {
    (void)job;
    return Z_OK;
}

std::string capitals(const void *data, size_t size) {
    std::string text(static_cast<const char *>(data), size);
    for (char &c : text)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

int t_export_forms(ZfsSystem *files, const char *path, const void *data, size_t size,
                   void (*form)(void *, const char *, const void *, size_t), void *user, char *error,
                   size_t error_size) {
    (void)files;
    (void)error;
    (void)error_size;
    if (std::strcmp(path, "data\\plain.txt") != 0)
        return 0;
    const std::string text = capitals(data, size);
    form(user, "words.wav", text.data(), text.size());
    return 1;
}

int t_import_forms(ZfsSystem *files, const char *path, const void *data, size_t size, const ZGameFormFile *forms,
                   int count, void (*replace)(void *, const void *, size_t),
                   void (*entry)(void *, const char *, const void *, size_t), void *user, char *error,
                   size_t error_size) {
    (void)files;
    (void)data;
    (void)size;
    (void)entry;
    if (std::strcmp(path, "data\\plain.txt") != 0 || count != 1 || std::strcmp(forms[0].name, "words.wav") != 0) {
        std::snprintf(error, error_size, "no such form");
        return Z_ERROR_UNSUPPORTED;
    }
    replace(user, forms[0].data, forms[0].size);
    return Z_OK;
}

std::vector<std::string> script_lines(const std::string &text) {
    std::vector<std::string> lines;
    std::string line;
    for (char c : text) {
        if (c == '\n') {
            lines.push_back(line);
            line.clear();
        } else {
            line += c;
        }
    }
    return lines;
}

/* The text of this game: the lines of data\script.bin in the table scenes/script.csv, id script:<n>.
 * The font draws no '~'. */
int t_text_export(ZfsSystem *files, const char *const *paths, int path_count, void (*row)(void *, const ZGameTextRow *),
                  void *user, char *error, size_t error_size) {
    (void)paths;
    (void)path_count;
    (void)error;
    (void)error_size;
    const std::vector<std::string> lines = script_lines(read_entry(files, "data\\script.bin"));
    for (size_t i = 0; i < lines.size(); i++) {
        const std::string id = "script:" + std::to_string(i), context = "line " + std::to_string(i + 1);
        ZGameTextRow r = {"scenes/script.csv", id.c_str(), context.c_str(), lines[i].c_str(), "data\\script.bin"};
        row(user, &r);
    }
    return static_cast<int>(lines.size());
}

int t_text_import(ZfsSystem *files, const ZGameTextRow *rows, int count,
                  void (*file)(void *, const char *, const void *, size_t), void (*problem)(void *, int, const char *),
                  void *user, char *error, size_t error_size) {
    (void)error;
    (void)error_size;
    std::vector<std::string> lines = script_lines(read_entry(files, "data\\script.bin"));
    bool changed = false;
    for (int i = 0; i < count; i++) {
        const std::string id = rows[i].id;
        const size_t n = id.rfind("script:", 0) == 0 ? std::strtoul(id.c_str() + 7, nullptr, 10) : lines.size();
        if (std::strcmp(rows[i].file, "scenes/script.csv") != 0 || n >= lines.size()) {
            problem(user, i, "no such text");
            continue;
        }
        if (std::strchr(rows[i].text, '~')) {
            problem(user, i, "the font cannot draw ~");
            continue;
        }
        changed = changed || lines[n] != rows[i].text;
        lines[n] = rows[i].text;
    }
    if (changed) {
        std::string bytes;
        for (const std::string &l : lines)
            bytes += l + "\n";
        file(user, "data\\script.bin", bytes.data(), bytes.size());
    }
    return Z_OK;
}

/* A glyph patch of this game is the font file itself. */
int t_glyph_patch(ZfsSystem *files, const char *patch_path, void (*file)(void *, const char *, const void *, size_t),
                  void (*note)(void *, const char *), void *user, char *error, size_t error_size) {
    (void)files;
    (void)note;
    (void)error;
    (void)error_size;
    const std::string text = read_text(patch_path);
    file(user, "data\\font.bin", text.data(), text.size());
    file(user, "twin:data\\font.bin", "0123456789abcdef", 16);
    return Z_OK;
}

/* The data table of this game: data\stats.bin holds records of two bytes, hp and price, in the
 * table stats.csv with ids from 1. */
int t_table_export(ZfsSystem *files, void (*table)(void *, const ZGameTable *), void *user, char *error,
                   size_t error_size) {
    (void)error;
    (void)error_size;
    const std::string bytes = read_entry(files, "data\\stats.bin");
    std::vector<std::string> cells;
    for (size_t r = 0; r + 1 < bytes.size(); r += 2) {
        cells.push_back(std::to_string(r / 2 + 1));
        cells.push_back(std::to_string(static_cast<uint8_t>(bytes[r])));
        cells.push_back(std::to_string(static_cast<uint8_t>(bytes[r + 1])));
    }
    std::vector<const char *> list;
    for (const std::string &c : cells)
        list.push_back(c.c_str());
    const char *columns[] = {"id", "hp", "price"};
    ZGameTable t = {"stats.csv", "data\\stats.bin", columns, 3, list.data(), static_cast<int>(cells.size() / 3)};
    table(user, &t);
    return 1;
}

int t_table_import(ZfsSystem *files, const ZGameTableCell *cells, int count,
                   void (*file)(void *, const char *, const void *, size_t), void (*problem)(void *, int, const char *),
                   void *user, char *error, size_t error_size) {
    (void)error;
    (void)error_size;
    std::string bytes = read_entry(files, "data\\stats.bin");
    bool changed = false;
    for (int i = 0; i < count; i++) {
        const size_t row = std::strtoul(cells[i].id, nullptr, 10);
        const int column = std::strcmp(cells[i].column, "hp") == 0      ? 0
                           : std::strcmp(cells[i].column, "price") == 0 ? 1
                                                                        : -1;
        const long value = std::strtol(cells[i].value, nullptr, 10);
        if (std::strcmp(cells[i].table, "stats.csv") != 0 || row < 1 || row * 2 > bytes.size() || column < 0) {
            problem(user, i, "no such cell");
            continue;
        }
        if (value < 0 || value > 255) {
            problem(user, i, "outside 0 to 255");
            continue;
        }
        bytes[(row - 1) * 2 + static_cast<size_t>(column)] = static_cast<char>(value);
        changed = true;
    }
    if (changed)
        file(user, "data\\stats.bin", bytes.data(), bytes.size());
    return Z_OK;
}

bool t_accept_file(ZfsSystem *files, const char *path) {
    if (!files || !path)
        return false;
    static const char kPrefix[] = "data\\movie\\mpeg2\\";
    static const char kSuffix[] = ".cap";
    const size_t prefix_len = sizeof(kPrefix) - 1;
    const size_t suffix_len = sizeof(kSuffix) - 1;
    std::string p(path);
    std::string lower = p;
    for (char &c : lower)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    if (lower.size() <= prefix_len + suffix_len || lower.rfind(kPrefix, 0) != 0 ||
        lower.compare(lower.size() - suffix_len, suffix_len, kSuffix) != 0)
        return false;
    const std::string name = p.substr(prefix_len, p.size() - prefix_len - suffix_len);
    if (name.empty() || name.find('\\') != std::string::npos || name.find('/') != std::string::npos)
        return false;
    const std::string pss = "data\\movie\\mpeg2\\" + name + ".pss";
    ZfsFile *f = zfs_open(files, pss.c_str());
    if (!f)
        return false;
    zfs_close(f);
    return true;
}

int t_check_file(ZfsSystem *files, const char *path, const void *data, size_t size,
                 void (*replace)(void *user, const void *data, size_t size), void *user, char *note, size_t note_size,
                 char *error, size_t error_size) {
    (void)files;
    if (!path)
        return Z_OK;
    std::string lower(path);
    for (char &c : lower)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    if (lower.size() < 4 || lower.compare(lower.size() - 4, 4, ".cap") != 0)
        return Z_OK;
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < size; i++) {
        if (bytes[i] == 0) {
            std::snprintf(error, error_size, "contains NUL byte");
            return Z_ERROR_FORMAT;
        }
    }
    std::string converted;
    bool did_convert = false;
    for (size_t i = 0; i < size; i++) {
        if (bytes[i] == 0xC3 && i + 1 < size && bytes[i + 1] == 0xA9) {
            converted += "#28";
            i++;
            did_convert = true;
        } else {
            converted.push_back(static_cast<char>(bytes[i]));
        }
    }
    if (did_convert) {
        bytes = reinterpret_cast<const uint8_t *>(converted.data());
        size = converted.size();
    }
    bool has_prev = false;
    int64_t prev_time = 0;
    size_t pos = 0;
    int line_no = 0;
    while (pos < size) {
        line_no++;
        const size_t line_start = pos;
        while (pos < size && bytes[pos] != '\r' && bytes[pos] != '\n')
            pos++;
        const size_t line_end = pos;
        if (pos < size)
            pos += (bytes[pos] == '\r' && pos + 1 < size && bytes[pos + 1] == '\n') ? 2 : 1;
        if (line_start == line_end || bytes[line_start] == ';')
            continue;
        size_t p = line_start;
        if (bytes[p] < '0' || bytes[p] > '9') {
            std::snprintf(error, error_size, "line %d: missing timestamp", line_no);
            return Z_ERROR_FORMAT;
        }
        int colons = 0;
        int64_t frames = 0;
        for (;;) {
            if (p >= line_end || bytes[p] < '0' || bytes[p] > '9') {
                std::snprintf(error, error_size, "line %d: invalid timestamp", line_no);
                return Z_ERROR_FORMAT;
            }
            int64_t value = 0;
            while (p < line_end && bytes[p] >= '0' && bytes[p] <= '9') {
                if (value < 1000000)
                    value = value * 10 + (bytes[p] - '0');
                p++;
            }
            frames += value;
            if (p < line_end && bytes[p] == ':') {
                colons++;
                if (colons > 2) {
                    std::snprintf(error, error_size, "line %d: too many colons", line_no);
                    return Z_ERROR_FORMAT;
                }
                const int64_t scaled = frames * 15;
                frames = colons == 1 ? scaled * 4 : scaled * 2;
                p++;
                continue;
            }
            break;
        }
        if (p < line_end && bytes[p] != ' ' && bytes[p] != '\t') {
            std::snprintf(error, error_size, "line %d: invalid timestamp", line_no);
            return Z_ERROR_FORMAT;
        }
        if (frames >= 65535) {
            std::snprintf(error, error_size, "line %d: timestamp out of range", line_no);
            return Z_ERROR_FORMAT;
        }
        if (has_prev && frames < prev_time) {
            std::snprintf(error, error_size, "line %d: backwards timestamp", line_no);
            return Z_ERROR_FORMAT;
        }
        prev_time = frames;
        has_prev = true;
    }
    if (did_convert) {
        if (replace)
            replace(user, converted.data(), converted.size());
        if (note && note_size)
            std::snprintf(note, note_size, "converted raw UTF-8");
    }
    return Z_OK;
}

const ZGameModding kModding = {3,
                               t_is_container,
                               t_split,
                               t_join,
                               t_feeds_twins,
                               t_build_twins,
                               t_export_forms,
                               t_import_forms,
                               t_text_export,
                               t_text_import,
                               t_glyph_patch,
                               t_table_export,
                               t_table_import,
                               t_accept_file,
                               t_check_file};

const ZGameDiscSpec kDiscs[] = {{"disc 1", "BOOT", "TEST-00001", 59940, nullptr, nullptr, nullptr}};

ZGameModule make_game() {
    ZGameModule game = {};
    game.id = "t1";
    game.label = "test";
    game.discs = kDiscs;
    game.disc_count = 1;
    game.main_pack = "main.zpk";
    game.modding = &kModding;
    return game;
}

/* A texture set twin of pictures of 4 x 2 pixels, each pixel of its picture's colour. */
std::string make_twin(const uint8_t key[16], int pictures) {
    const size_t header = 32, record = 48, pixels = 4 * 2 * 4;
    std::string twin(header + record * static_cast<size_t>(pictures) + pixels * static_cast<size_t>(pictures), '\0');
    auto put32 = [&](size_t at, uint32_t v) {
        for (int i = 0; i < 4; i++)
            twin[at + static_cast<size_t>(i)] = static_cast<char>(v >> (8 * i));
    };
    put32(0, 0x3158545Au);
    put32(4, 1);
    std::memcpy(&twin[8], key, 16);
    put32(24, static_cast<uint32_t>(twin.size()));
    put32(28, static_cast<uint32_t>(pictures));
    for (int p = 0; p < pictures; p++) {
        const size_t r = header + record * static_cast<size_t>(p);
        const size_t offset = header + record * static_cast<size_t>(pictures) + pixels * static_cast<size_t>(p);
        twin[r] = 4;
        twin[r + 2] = 2;
        put32(r + 4, 3);
        put32(r + 16, static_cast<uint32_t>(offset));
        put32(r + 44, 0xFFFFFFFFu);
        for (size_t i = 0; i < 8; i++) {
            twin[offset + i * 4 + 0] = static_cast<char>(40 * (p + 1));
            twin[offset + i * 4 + 1] = static_cast<char>(i * 10);
            twin[offset + i * 4 + 2] = 7;
            twin[offset + i * 4 + 3] = static_cast<char>(i == 0 ? 0x80 : 0x40);
        }
    }
    return twin;
}

void make_pack(const fs::path &path, uint32_t kind, const std::vector<std::pair<std::string, std::string>> &entries) {
    fs::create_directories(path.parent_path());
    ZpkWriter *w = zpk_writer_create(path.string().c_str(), kind, nullptr, 1);
    for (const auto &e : entries)
        zpk_writer_add(w, e.first.c_str(), e.second.data(), e.second.size(), 0, 0);
    zpk_writer_finish(w);
}

const ZGameModule kGame = make_game();

int run(std::initializer_list<std::string> words, const std::vector<std::string> &common) {
    std::vector<std::string> all = {"zmod"};
    all.insert(all.end(), words.begin(), words.end());
    all.insert(all.end(), common.begin(), common.end());
    all.push_back("--quiet");
    std::vector<char *> argv;
    for (std::string &w : all)
        argv.push_back(w.data());
    const ZGameModule *games[] = {&kGame};
    return zmod_tool_run(static_cast<int>(argv.size()), argv.data(), games, 1);
}

/* Writes a picture of width by height with every pixel the colour given, alpha on the console's scale. */
void write_picture(const fs::path &path, int width, int height, uint8_t red) {
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4, 0x40);
    for (size_t i = 0; i < rgba.size(); i += 4)
        rgba[i] = red;
    zr_image_write_png(path.string().c_str(), width, height, rgba.data());
}

} // namespace

int main(int argc, char **argv) {
    const fs::path root = fs::path(argc > 1 ? argv[1] : ".") / "zmod_tool_work";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path packs = root / "packs";
    const std::string pic = "XTX pic file";
    uint8_t key[16];
    zfs_content_key(pic.data(), pic.size(), key);
    char hex[33];
    for (int i = 0; i < 16; i++)
        std::snprintf(hex + i * 2, 3, "%02x", key[i]);
    make_pack(packs / "main.zpk", ZPK_KIND_MAIN,
              {{"data\\box.bin", "AAAABBBBCCCC"},
               {"data\\pic.xtx", pic},
               {"data\\plain.txt", "some words"},
               {"data\\script.bin", "first line\nsecond line\n"},
               {"data\\font.bin", "the font"},
               {"data\\stats.bin", std::string("\x0a\x14\x1e\x28\x32\x3c", 6)},
               {"data\\movie\\mpeg2\\intro.pss", "PSS movie"}});
    make_pack(packs / "render.zpk", ZPK_KIND_RENDER,
              {{hex, make_twin(key, 2)}, {"twin:data\\pic.xtx", std::string(reinterpret_cast<char *>(key), 16)}});
    const std::vector<std::string> common = {"--data-dir", (root / "user").string(), "--pack",
                                             (packs / "main.zpk").string()};
    const fs::path mods = root / "user" / "mods" / "t1";

    /* new */
    ZTEST_CHECK_EQ(run({"new", "fresh", "--name", "A fresh mod", "--author", "Me"}, common), 0);
    {
        ZmodInfo info;
        zmod_read((mods / "fresh").string().c_str(), "t1", &info);
        ZTEST_CHECK(info.valid);
        ZTEST_CHECK_STR(info.manifest.name, "A fresh mod");
        ZTEST_CHECK_STR(info.manifest.author, "Me");
    }
    ZTEST_CHECK_EQ(run({"new", "fresh"}, common), 1); /* there already */
    ZTEST_CHECK_EQ(run({"new", "Bad Id"}, common), 2);

    /* extract: everything, then a pattern */
    const fs::path tree = root / "tree";
    const fs::path pictures = tree / "textures" / "data" / "pic.xtx";
    ZTEST_CHECK_EQ(run({"extract", tree.string()}, common), 0);
    ZTEST_CHECK(fs::exists(pictures / "00.png"));
    ZTEST_CHECK(fs::exists(pictures / "01.png"));
    ZTEST_CHECK(!fs::exists(pictures / "02.png"));
    ZTEST_CHECK(read_text(pictures / "index.txt").find("01.png 4 x 2") != std::string::npos);
    CHECK_TEXT(read_text(tree / "sounds" / "data" / "plain.txt" / "words.wav"), "SOME WORDS");
    ZTEST_CHECK(!fs::exists(tree / "files")); /* no file as the game reads it without --raw */
    ZTEST_CHECK(!fs::exists(tree / "data"));
    ZTEST_CHECK_EQ(run({"extract", tree.string(), "--raw"}, common), 0);
    CHECK_TEXT(read_text(tree / "files" / "data" / "box.bin"), "AAAABBBBCCCC");
    CHECK_TEXT(read_text(tree / "files" / "data" / "box.bin#1"), "BBBB");
    CHECK_TEXT(read_text(tree / "files" / "data" / "box.bin#2"), "CCCC");
    const auto written = fs::last_write_time(tree / "files" / "data" / "box.bin#1");
    const auto form_written = fs::last_write_time(tree / "sounds" / "data" / "plain.txt" / "words.wav");
    ZTEST_CHECK_EQ(run({"extract", tree.string(), "--raw"}, common), 0); /* again: kept */
    ZTEST_CHECK(fs::last_write_time(tree / "files" / "data" / "box.bin#1") == written);
    ZTEST_CHECK(fs::last_write_time(tree / "sounds" / "data" / "plain.txt" / "words.wav") == form_written);
    ZTEST_CHECK_EQ(run({"extract", tree.string(), "--verify"}, common), 0);
    const fs::path some = root / "some";
    ZTEST_CHECK_EQ(run({"extract", some.string(), "data/pic*", "--raw"}, common), 0);
    ZTEST_CHECK(fs::exists(some / "files" / "data" / "pic.xtx"));
    ZTEST_CHECK(fs::exists(some / "textures" / "data" / "pic.xtx" / "00.png"));
    ZTEST_CHECK(!fs::exists(some / "files" / "data" / "box.bin"));
    ZTEST_CHECK(!fs::exists(some / "sounds"));

    /* edit and diff */
    write_text(tree / "files" / "data" / "box.bin#1", "bbbb");
    write_picture(pictures / "01.png", 8, 4, 200); /* twice the size */
    {
        /* 00.png saved again: other bytes, the same pixels */
        const fs::path p = pictures / "00.png";
        const std::string png = read_text(p);
        int w = 0, h = 0;
        uint8_t *rgba = nullptr;
        ZTEST_CHECK_EQ(zr_image_read_png(png.data(), png.size(), &w, &h, nullptr, nullptr, &rgba), Z_OK);
        zr_image_write_png_as_is(p.string().c_str(), w, h, rgba);
        zr_image_free_png(rgba);
        write_text(p, read_text(p) + std::string(4, '\0')); /* bytes after the picture's end */
    }
    write_text(tree / "sounds" / "data" / "plain.txt" / "words.wav", "OTHER WORDS");
    write_text(tree / "data" / "stray.bak", "a backup");           /* outside the kind folders */
    write_text(tree / "files" / "data" / "stray.bak", "a backup"); /* no file of the game */
    const fs::path mod = root / "made";
    ZTEST_CHECK_EQ(run({"diff", tree.string(), mod.string(), "--id", "made", "--name", "Made"}, common), 0);
    CHECK_TEXT(read_text(mod / "files" / "data" / "box.bin#1"), "bbbb");
    ZTEST_CHECK(fs::exists(mod / "textures" / "data" / "pic.xtx" / "01.png"));
    ZTEST_CHECK(!fs::exists(mod / "textures" / "data" / "pic.xtx" / "00.png"));
    ZTEST_CHECK(!fs::exists(mod / "textures" / "data" / "pic.xtx" / "index.txt"));
    ZTEST_CHECK(!fs::exists(mod / "files" / "data" / "box.bin"));
    ZTEST_CHECK(!fs::exists(mod / "files" / "data" / "box.bin#0"));
    ZTEST_CHECK(!fs::exists(mod / "files" / "data" / "stray.bak"));
    ZTEST_CHECK(!fs::exists(mod / "data"));
    CHECK_TEXT(read_text(mod / "sounds" / "data" / "plain.txt" / "words.wav"), "OTHER WORDS");
    {
        ZmodInfo info;
        zmod_read(mod.string().c_str(), "t1", &info);
        ZTEST_CHECK(info.valid);
        ZTEST_CHECK_STR(info.manifest.id, "made");
    }
    /* a file edited back to the game's leaves the mod at the next diff */
    write_text(tree / "files" / "data" / "box.bin#2", "XXXX");
    ZTEST_CHECK_EQ(run({"diff", tree.string(), mod.string()}, common), 0);
    ZTEST_CHECK(fs::exists(mod / "files" / "data" / "box.bin#2"));
    write_text(tree / "files" / "data" / "box.bin#2", "CCCC");
    ZTEST_CHECK_EQ(run({"diff", tree.string(), mod.string()}, common), 0);
    ZTEST_CHECK(!fs::exists(mod / "files" / "data" / "box.bin#2"));

    /* check */
    ZTEST_CHECK_EQ(run({"check", mod.string()}, common), 0);
    const fs::path bad = root / "bad";
    fs::copy(mod, bad, fs::copy_options::recursive, ec);
    write_picture(bad / "textures" / "data" / "pic.xtx" / "02.png", 4, 2, 1); /* no picture 2 */
    write_text(bad / "files" / "data" / "box.bin#7", "late");                 /* past the last member */
    write_text(bad / "files" / "data" / "nothing.bin", "?");                  /* no such file */
    ZTEST_CHECK_EQ(run({"check", bad.string()}, common), 1);
    fs::remove_all(bad, ec);
    fs::copy(mod, bad, fs::copy_options::recursive, ec);
    write_text(bad / "data" / "box.bin#1", "bbbb"); /* outside the kind folders */
    ZTEST_CHECK_EQ(run({"check", bad.string()}, common), 1);
    fs::remove_all(bad, ec);
    fs::copy(mod, bad, fs::copy_options::recursive, ec);
    write_picture(bad / "textures" / "data" / "pic.xtx" / "01.png", 6, 2, 1); /* not a whole factor */
    ZTEST_CHECK_EQ(run({"check", bad.string()}, common), 1);
    fs::remove_all(bad, ec);
    fs::copy(mod, bad, fs::copy_options::recursive, ec);
    write_text(bad / "sounds" / "data" / "plain.txt" / "other.wav", "?"); /* a form the import refuses */
    ZTEST_CHECK_EQ(run({"check", bad.string()}, common), 1);

    /* pack */
    const fs::path zpk = root / "made.zpk";
    ZTEST_CHECK_EQ(run({"pack", mod.string(), zpk.string()}, common), 0);
    {
        ZmodInfo info;
        zmod_read(zpk.string().c_str(), "t1", &info);
        ZTEST_CHECK(info.valid && info.pack);
        ZTEST_CHECK_EQ(run({"check", zpk.string()}, common), 0);
    }

    /* the mod mounted with its layer: the member, the picture and the imported form are seen */
    {
        ZmodList *list = zmod_list_create();
        zmod_list_add(list, zpk.string().c_str(), "t1");
        const std::string main_pack = (packs / "main.zpk").string(), cache = (root / "cache").string();
        ZmodLayerJob job = {};
        job.game = &kGame;
        job.mods = list;
        job.main_pack = main_pack.c_str();
        job.cache_folder = cache.c_str();
        ZTEST_CHECK_EQ(zmod_layer_prepare(&job), Z_OK);
        ZTEST_CHECK(job.needed);
        ZfsSystem *files = zfs_create(1);
        zfs_mount_pack(files, main_pack.c_str(), 0, nullptr);
        zfs_mount_pack(files, (packs / "render.zpk").string().c_str(), 0, nullptr);
        ZTEST_CHECK_EQ(zmod_mount(files, list, zlog_channel("test")), 1);
        ZTEST_CHECK_EQ(zfs_mount_pack(files, job.path, ZMOD_LAYER_PRIORITY, nullptr), Z_OK);
        CHECK_TEXT(read_entry(files, "data\\box.bin"), "AAAAbbbbCCCC");
        CHECK_TEXT(read_entry(files, "data\\plain.txt"), "OTHER WORDS");
        CHECK_TEXT(read_entry(files, "data\\pic.xtx.edit\\01.png"),
                   read_text(mod / "textures" / "data" / "pic.xtx" / "01.png"));
        CHECK_TEXT(read_entry(files, "data\\pic.xtx.edit\\00.png"), "<none>");
        zfs_destroy(files);
        zmod_list_destroy(list);
    }

    /* extract with the active mods: the setting names the mod, which lies in the mods folder */
    fs::copy(mod, mods / "made", fs::copy_options::recursive, ec);
    write_text(root / "user" / "config" / "settings.toml", "[files.mods]\nt1 = \"made\"\n");
    ZTEST_CHECK_EQ(run({"list"}, common), 0);
    ZTEST_CHECK_EQ(run({"info", "data/box.bin"}, common), 0);
    ZTEST_CHECK_EQ(run({"info", "data/none.bin"}, common), 1);
    const fs::path modded = root / "modded";
    ZTEST_CHECK_EQ(run({"extract", modded.string(), "data/box.bin", "data/pic.xtx", "--with-mods", "--raw"}, common),
                   0);
    CHECK_TEXT(read_text(modded / "files" / "data" / "box.bin#1"), "bbbb");
    CHECK_TEXT(read_text(modded / "textures" / "data" / "pic.xtx" / "01.png"),
               read_text(mod / "textures" / "data" / "pic.xtx" / "01.png"));
    /* a second mod over the same member conflicts with the active one */
    const fs::path second = root / "second";
    write_text(second / "mod.toml", "id = \"second\"\nname = \"Second\"\nversion = \"1\"\ngame = \"t1\"\n");
    write_text(second / "files" / "data" / "box.bin#1", "2222");
    ZTEST_CHECK_EQ(run({"check", second.string()}, common), 0);

    /* DDS textures: diff copies .dds and companion _n.dds/_r.dds, check validates valid DDS and
     * refuses invalid DDS (e.g. BC4 as diffuse or wrong size), and extract --with-mods writes .dds. */
    {
        auto make_dds = [](int w, int h, uint32_t dxgi_fmt, size_t payload_bytes) {
            std::string out(148 + payload_bytes, '\0');
            auto put32 = [&](size_t off, uint32_t v) {
                out[off + 0] = static_cast<char>(v & 0xFFu);
                out[off + 1] = static_cast<char>((v >> 8) & 0xFFu);
                out[off + 2] = static_cast<char>((v >> 16) & 0xFFu);
                out[off + 3] = static_cast<char>((v >> 24) & 0xFFu);
            };
            out[0] = 'D';
            out[1] = 'D';
            out[2] = 'S';
            out[3] = ' ';
            put32(4 + 0, 124u);
            put32(4 + 4, 0x1007u);
            put32(4 + 8, static_cast<uint32_t>(h));
            put32(4 + 12, static_cast<uint32_t>(w));
            put32(4 + 72, 32u);
            put32(4 + 76, 0x4u);
            out[84] = 'D';
            out[85] = 'X';
            out[86] = '1';
            out[87] = '0';
            put32(4 + 104, 0x1000u);
            put32(128 + 0, dxgi_fmt);
            put32(128 + 4, 3u);
            put32(128 + 12, 1u);
            return out;
        };
        /* Picture 0 of data/pic.xtx is 4 x 2 -> 2x is 8 x 4 (2 x 1 BC blocks). */
        const std::string bc7_2x = make_dds(8, 4, 98u, 2 * 16);
        const std::string bc5_2x = make_dds(8, 4, 83u, 2 * 16);
        const std::string bc4_2x = make_dds(8, 4, 80u, 2 * 8);
        const fs::path dds_tree = root / "dds_tree";
        ZTEST_CHECK_EQ(run({"extract", dds_tree.string(), "data/pic.xtx"}, common), 0);
        write_text(dds_tree / "textures" / "data" / "pic.xtx" / "00.dds", bc7_2x);
        write_text(dds_tree / "textures" / "data" / "pic.xtx" / "00_n.dds", bc5_2x);
        write_text(dds_tree / "textures" / "data" / "pic.xtx" / "00_r.dds", bc4_2x);
        const fs::path dds_mod = root / "dds_mod";
        ZTEST_CHECK_EQ(run({"diff", dds_tree.string(), dds_mod.string(), "--id", "ddsmod"}, common), 0);
        ZTEST_CHECK(fs::exists(dds_mod / "textures" / "data" / "pic.xtx" / "00.dds"));
        ZTEST_CHECK(fs::exists(dds_mod / "textures" / "data" / "pic.xtx" / "00_n.dds"));
        ZTEST_CHECK(fs::exists(dds_mod / "textures" / "data" / "pic.xtx" / "00_r.dds"));
        ZTEST_CHECK_EQ(run({"check", dds_mod.string()}, common), 0);

        /* Bad DDS diffuse: BC4 (single channel) must fail check. */
        const fs::path bad_dds = root / "bad_dds";
        fs::copy(dds_mod, bad_dds, fs::copy_options::recursive, ec);
        write_text(bad_dds / "textures" / "data" / "pic.xtx" / "00.dds", bc4_2x);
        ZTEST_CHECK_EQ(run({"check", bad_dds.string()}, common), 1);

        /* Bad DDS size: 12 x 4 is not a whole factor of 4 x 2. */
        fs::remove_all(bad_dds, ec);
        fs::copy(dds_mod, bad_dds, fs::copy_options::recursive, ec);
        write_text(bad_dds / "textures" / "data" / "pic.xtx" / "00.dds", make_dds(12, 4, 98u, 3 * 16));
        ZTEST_CHECK_EQ(run({"check", bad_dds.string()}, common), 1);

        /* Bad extension/content mismatch: DDS bytes in 00.png or PNG bytes in 00.dds must fail check. */
        fs::remove_all(bad_dds, ec);
        fs::copy(dds_mod, bad_dds, fs::copy_options::recursive, ec);
        fs::remove(bad_dds / "textures" / "data" / "pic.xtx" / "00.dds", ec);
        write_text(bad_dds / "textures" / "data" / "pic.xtx" / "00.png", bc7_2x);
        ZTEST_CHECK_EQ(run({"check", bad_dds.string()}, common), 1);

        /* Uppercase picture file name (00.DDS) must fail check (runtime lookups are lowercase). */
        fs::remove_all(bad_dds, ec);
        fs::copy(dds_mod, bad_dds, fs::copy_options::recursive, ec);
        fs::remove(bad_dds / "textures" / "data" / "pic.xtx" / "00.dds", ec);
        write_text(bad_dds / "textures" / "data" / "pic.xtx" / "00.DDS", bc7_2x);
        ZTEST_CHECK_EQ(run({"check", bad_dds.string()}, common), 1);

        /* extract --with-mods writes 00.dds when the active mod provides 00.dds. */
        fs::copy(dds_mod, mods / "ddsmod", fs::copy_options::recursive, ec);
        write_text(root / "user" / "config" / "settings.toml", "[files.mods]\nt1 = \"ddsmod\"\n");
        const fs::path dds_out = root / "dds_extracted";
        ZTEST_CHECK_EQ(run({"extract", dds_out.string(), "data/pic.xtx", "--with-mods"}, common), 0);
        CHECK_TEXT(read_text(dds_out / "textures" / "data" / "pic.xtx" / "00.dds"), bc7_2x);
        /* Restore settings.toml for subsequent tests. */
        write_text(root / "user" / "config" / "settings.toml", "[files.mods]\nt1 = \"made\"\n");
    }

    /* text tables: the extraction wrote the game's lines; a row edited in the tree goes into the mod
     * alone, and an extraction again keeps the edit */
    const fs::path table = tree / "text" / "scenes" / "script.csv";
    {
        const std::string csv = read_text(table);
        CHECK_TEXT(csv, "\xEF\xBB\xBF" "id,context,original,text\r\nscript:0,line 1,first line,first line\r\nscript:1,line 2,second "
                        "line,second line\r\n");
        write_text(table, "id,context,original,text\r\nscript:0,line 1,first line,first line\r\nscript:1,line 2,second "
                          "line,\"other, line\"\r\n");
        ZTEST_CHECK_EQ(run({"extract", tree.string()}, common), 0);
        ZTEST_CHECK(read_text(table).find("\"other, line\"") != std::string::npos);
    }
    const fs::path texts = root / "texts";
    ZTEST_CHECK_EQ(run({"diff", tree.string(), texts.string(), "--id", "texts"}, common), 0);
    CHECK_TEXT(read_text(texts / "text" / "scenes" / "script.csv"),
               "\xEF\xBB\xBF" "id,context,original,text\r\nscript:1,line 2,second line,\"other, line\"\r\n");
    write_text(texts / "text" / "glyphs" / "font.txt", "the new font");
    ZTEST_CHECK_EQ(run({"check", texts.string()}, common), 0);
    {
        /* a row the game refuses: its table and line */
        const fs::path refused = root / "refused";
        fs::copy(texts, refused, fs::copy_options::recursive, ec);
        write_text(refused / "text" / "scenes" / "script.csv",
                   "id,context,original,text\r\nscript:0,,first line,a ~ line\r\nscript:9,,x,y\r\n");
        ZTEST_CHECK_EQ(run({"check", refused.string()}, common), 1);
        write_text(refused / "text" / "scenes" / "script.csv", "id,original,text\r\n");
        ZTEST_CHECK_EQ(run({"check", refused.string()}, common), 1);
    }
    /* a second mod changes the other row and the same one: the rows merge in one layer, the higher
     * mod's row wins and the row is a conflict */
    const fs::path rows = root / "rows";
    write_text(rows / "mod.toml", "id = \"rows\"\nname = \"Rows\"\nversion = \"1\"\ngame = \"t1\"\n");
    write_text(rows / "text" / "scenes" / "script.csv",
               "id,context,original,text\r\nscript:0,,first line,FIRST\r\nscript:1,,second line,SECOND\r\n");
    {
        ZmodList *list = zmod_list_create();
        zmod_list_add(list, texts.string().c_str(), "t1");
        zmod_list_add(list, rows.string().c_str(), "t1");
        struct Found {
            int text = 0;
            std::string id;
            int winner = -1;
        } found;
        ZTEST_CHECK_EQ(zmod_conflicts(
                           list, &kModding, nullptr,
                           [](void *user, const ZmodConflict *c) {
                               Found &f = *static_cast<Found *>(user);
                               f.text += c->kind == ZMOD_CONFLICT_TEXT;
                               f.id = c->id ? c->id : "";
                               f.winner = c->winner;
                           },
                           &found),
                       1);
        ZTEST_CHECK_EQ(found.text, 1);
        CHECK_TEXT(found.id, "script:1");
        ZTEST_CHECK_EQ(found.winner, 1);
        const std::string main_pack = (packs / "main.zpk").string(), cache = (root / "cache").string();
        ZmodLayerJob job = {};
        job.game = &kGame;
        job.mods = list;
        job.main_pack = main_pack.c_str();
        job.cache_folder = cache.c_str();
        ZTEST_CHECK_EQ(zmod_layer_prepare(&job), Z_OK);
        ZTEST_CHECK(job.needed);
        ZTEST_CHECK_EQ(job.texts, 2u);
        ZTEST_CHECK_EQ(job.text_files, 1u);
        ZTEST_CHECK_EQ(job.glyph_patches, 1u);
        ZfsSystem *files = zfs_create(1);
        zfs_mount_pack(files, main_pack.c_str(), 0, nullptr);
        ZTEST_CHECK_EQ(zmod_mount(files, list, zlog_channel("test")), 2);
        ZTEST_CHECK_EQ(zfs_mount_pack(files, job.path, ZMOD_LAYER_PRIORITY, nullptr), Z_OK);
        CHECK_TEXT(read_entry(files, "data\\script.bin"), "FIRST\nSECOND\n");
        CHECK_TEXT(read_entry(files, "data\\font.bin"), "the new font");
        CHECK_TEXT(read_entry(files, "twin:data\\font.bin"), "0123456789abcdef");
        zfs_destroy(files);
        zmod_list_destroy(list);
    }

    /* data tables: the extraction wrote the game's records; a cell edited in the tree puts its row
     * into the mod; the import refuses a value out of range and a row the game does not have */
    const fs::path stats = tree / "tables" / "stats.csv";
    CHECK_TEXT(read_text(stats), "\xEF\xBB\xBF"
                                 "id,hp,price\r\n1,10,20\r\n2,30,40\r\n3,50,60\r\n");
    write_text(stats, "id,hp,price\r\n1,10,20\r\n2,30,99\r\n3,50,60\r\n");
    ZTEST_CHECK_EQ(run({"extract", tree.string()}, common), 0); /* a table already there is kept */
    ZTEST_CHECK(read_text(stats).find("2,30,99") != std::string::npos);
    const fs::path cells_mod = root / "cells";
    ZTEST_CHECK_EQ(run({"diff", tree.string(), cells_mod.string(), "--id", "cells"}, common), 0);
    CHECK_TEXT(read_text(cells_mod / "tables" / "stats.csv"), "\xEF\xBB\xBF"
                                                              "id,hp,price\r\n2,30,99\r\n");
    ZTEST_CHECK_EQ(run({"check", cells_mod.string()}, common), 0);
    {
        const fs::path refused = root / "refused-cells";
        fs::copy(cells_mod, refused, fs::copy_options::recursive, ec);
        write_text(refused / "tables" / "stats.csv", "id,price\r\n2,300\r\n9,1\r\n");
        ZTEST_CHECK_EQ(run({"check", refused.string()}, common), 1);
        write_text(refused / "tables" / "stats.csv", "hp,price\r\n2,3\r\n"); /* no id column */
        ZTEST_CHECK_EQ(run({"check", refused.string()}, common), 1);
    }
    /* two mods: the cells merge in one layer, a cell equal to the game's changes nothing, and the
     * cell both change is the one conflict, the higher mod's winning */
    const fs::path upper = root / "upper";
    write_text(upper / "mod.toml", "id = \"upper\"\nname = \"Upper\"\nversion = \"1\"\ngame = \"t1\"\n");
    write_text(upper / "tables" / "stats.csv", "id,hp,price\r\n1,10,21\r\n2,30,77\r\n");
    write_text(cells_mod / "tables" / "stats.csv", "id,hp,price\r\n1,11,20\r\n2,30,99\r\n");
    {
        ZmodList *list = zmod_list_create();
        zmod_list_add(list, cells_mod.string().c_str(), "t1");
        zmod_list_add(list, upper.string().c_str(), "t1");
        const std::string main_pack = (packs / "main.zpk").string(), cache = (root / "cache").string();
        ZfsSystem *game = zfs_create(1);
        zfs_mount_pack(game, main_pack.c_str(), 0, nullptr);
        struct Found {
            int cells = 0;
            std::string id, column;
            int winner = -1;
        } found, plain;
        auto collect = [](void *user, const ZmodConflict *c) {
            Found &f = *static_cast<Found *>(user);
            f.cells += c->kind == ZMOD_CONFLICT_TABLE;
            f.id = c->id ? c->id : "";
            f.column = c->column ? c->column : "";
            f.winner = c->winner;
        };
        ZTEST_CHECK_EQ(zmod_conflicts(list, &kModding, game, collect, &found), 1);
        ZTEST_CHECK_EQ(found.cells, 1);
        CHECK_TEXT(found.id, "2");
        CHECK_TEXT(found.column, "price");
        ZTEST_CHECK_EQ(found.winner, 1);
        /* without the game's values, the cells the mods give different values are conflicts */
        ZTEST_CHECK_EQ(zmod_conflicts(list, &kModding, nullptr, collect, &plain), 3);
        zfs_destroy(game);
        ZmodLayerJob job = {};
        job.game = &kGame;
        job.mods = list;
        job.main_pack = main_pack.c_str();
        job.cache_folder = cache.c_str();
        ZTEST_CHECK_EQ(zmod_layer_prepare(&job), Z_OK);
        ZTEST_CHECK(job.needed);
        ZTEST_CHECK_EQ(job.cells, 3u);
        ZTEST_CHECK_EQ(job.table_files, 1u);
        ZfsSystem *files = zfs_create(1);
        zfs_mount_pack(files, main_pack.c_str(), 0, nullptr);
        ZTEST_CHECK_EQ(zmod_mount(files, list, zlog_channel("test")), 2);
        ZTEST_CHECK_EQ(zfs_mount_pack(files, job.path, ZMOD_LAYER_PRIORITY, nullptr), Z_OK);
        CHECK_TEXT(read_entry(files, "data\\stats.bin"), std::string("\x0b\x15\x1e\x4d\x32\x3c", 6));
        zfs_destroy(files);
        zmod_list_destroy(list);
    }

    /* companion cutscene captions (.cap): accepted when matching .pss exists, copied by diff,
     * validated by check (and rejected when .pss is absent or syntax is malformed). */
    {
        const std::string good_cap =
            "; Intro subtitles\r\n\r\n00:00:15 Hello\\nWorld\r\n00:02:00 \r\n180 Third line\r\n";
        const fs::path cap_tree = root / "cap_tree";
        write_text(cap_tree / "files" / "data" / "movie" / "mpeg2" / "intro.cap", good_cap);
        write_text(cap_tree / "files" / "data" / "movie" / "mpeg2" / "missing.cap", good_cap);
        const fs::path cap_mod = root / "cap_mod";
        ZTEST_CHECK_EQ(run({"diff", cap_tree.string(), cap_mod.string(), "--id", "caps"}, common), 0);
        CHECK_TEXT(read_text(cap_mod / "files" / "data" / "movie" / "mpeg2" / "intro.cap"), good_cap);
        ZTEST_CHECK(!fs::exists(cap_mod / "files" / "data" / "movie" / "mpeg2" / "missing.cap"));
        ZTEST_CHECK_EQ(run({"check", cap_mod.string()}, common), 0);

        /* packed .zpk with valid .cap also passes check */
        const fs::path cap_zpk = root / "caps.zpk";
        ZTEST_CHECK_EQ(run({"pack", cap_mod.string(), cap_zpk.string()}, common), 0);
        ZTEST_CHECK_EQ(run({"check", cap_zpk.string()}, common), 0);

        /* .cap for nonexistent .pss must fail check */
        const fs::path bad_cap = root / "bad_cap";
        auto reset_bad_cap = [&]() {
            fs::remove_all(bad_cap, ec);
            write_text(bad_cap / "mod.toml", "id = \"badcap\"\nname = \"Bad Cap\"\nversion = \"1\"\ngame = \"t1\"\n");
        };
        reset_bad_cap();
        write_text(bad_cap / "files" / "data" / "movie" / "mpeg2" / "missing.cap", good_cap);
        ZTEST_CHECK_EQ(run({"check", bad_cap.string()}, common), 1);

        /* .cap in a subdirectory under mpeg2/ must fail check */
        reset_bad_cap();
        write_text(bad_cap / "files" / "data" / "movie" / "mpeg2" / "sub" / "intro.cap", good_cap);
        ZTEST_CHECK_EQ(run({"check", bad_cap.string()}, common), 1);

        /* malformed .cap: backwards timestamp */
        reset_bad_cap();
        write_text(bad_cap / "files" / "data" / "movie" / "mpeg2" / "intro.cap",
                   "00:02:00 Second\n00:01:00 First\n");
        ZTEST_CHECK_EQ(run({"check", bad_cap.string()}, common), 1);

        /* malformed .cap: timestamp >= 65535 (16-bit end sentinel) */
        reset_bad_cap();
        write_text(bad_cap / "files" / "data" / "movie" / "mpeg2" / "intro.cap", "65535 Too late\n");
        ZTEST_CHECK_EQ(run({"check", bad_cap.string()}, common), 1);
        reset_bad_cap();
        write_text(bad_cap / "files" / "data" / "movie" / "mpeg2" / "intro.cap", "36:24:15 Too late\n");
        ZTEST_CHECK_EQ(run({"check", bad_cap.string()}, common), 1);

        /* malformed .cap: missing timestamp on a non-comment line */
        reset_bad_cap();
        write_text(bad_cap / "files" / "data" / "movie" / "mpeg2" / "intro.cap",
                   "; comment\n00:01:00 First\nNo timestamp here\n");
        ZTEST_CHECK_EQ(run({"check", bad_cap.string()}, common), 1);

        /* raw UTF-8 in .cap: zmod check converts and rewrites the file in a mod folder */
        reset_bad_cap();
        const fs::path utf8_cap = bad_cap / "files" / "data" / "movie" / "mpeg2" / "intro.cap";
        write_text(utf8_cap, "00:01:00 C'est l'\xC3\xA9t\xC3\xA9\n");
        ZTEST_CHECK_EQ(run({"check", bad_cap.string()}, common), 0);
        CHECK_TEXT(read_text(utf8_cap), "00:01:00 C'est l'#28t#28\n");

        /* malformed .cap: embedded NUL byte */
        reset_bad_cap();
        write_text(bad_cap / "files" / "data" / "movie" / "mpeg2" / "intro.cap",
                   std::string("00:01:00 Hi\0there\n", 18));
        ZTEST_CHECK_EQ(run({"check", bad_cap.string()}, common), 1);
    }

    ZTEST_CHECK_EQ(run({"nonsense"}, common), 2);
    ZTEST_END();
}
