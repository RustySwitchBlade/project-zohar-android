/* The mod module (zmod.h) on mods made here: the layout of a mod folder both ways, manifests,
 * discovery in a mods folder, the active list and its order, the files of a mod, conflicts, mounting
 * of folders and packs, and the generated layer with a game whose
 * hooks are simple enough to check by hand: a container of 4-byte members and a twin that is the
 * hash of its file. */
#include "zohar/zmod.h"

#include "ztest.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"

#include <xxhash.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

void write_file(const fs::path &path, const std::string &text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string manifest(const char *id, const char *game, const char *version = "1.0") {
    return std::string("id = \"") + id + "\"\nname = \"Mod " + id + "\"\nversion = \"" + version + "\"\ngame = \"" +
           game + "\"\nauthor = \"Someone\"\ndescription = \"A test mod.\"\n";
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

/* ---- A game for the layer: data\box.bin holds 4-byte members, data\\pic.xtx has a twin ---- */

bool test_is_container(const char *path) {
    return std::strcmp(path, "data\\box.bin") == 0;
}

int test_split(const char *path, const void *data, size_t size, void (*member)(void *, int, const void *, size_t),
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

int test_join(const char *path, const void *original, size_t size, const ZGameBytes *members, int count,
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

bool test_feeds_twins(const char *path) {
    const size_t n = std::strlen(path);
    return test_is_container(path) || (n > 4 && std::strcmp(path + n - 4, ".xtx") == 0);
}

int built_twin_jobs = 0;

int test_build_twins(ZGameTwinJob *job) {
    built_twin_jobs++;
    for (int i = 0; i < job->changed_count; i++) {
        const std::string bytes = read_entry(job->files, job->changed[i]);
        const std::string twin = "twin of " + bytes;
        const std::string key = std::string("twin:") + job->changed[i];
        if (zpk_writer_add(job->writer, key.c_str(), twin.data(), twin.size(), 0, 0) != Z_OK)
            return Z_ERROR_IO;
        job->paths_written++;
    }
    return Z_OK;
}

/* The form "<path>.edit/notes.txt" of data\\pic.xtx: the file becomes "XTX" and the note, and its twin
 * entry is the import's. */
int test_import_forms(ZfsSystem *files, const char *path, const void *data, size_t size, const ZGameFormFile *forms,
                      int count, void (*replace)(void *, const void *, size_t),
                      void (*entry)(void *, const char *, const void *, size_t), void *user, char *error,
                      size_t error_size) {
    (void)files;
    (void)data;
    (void)size;
    if (std::strcmp(path, "data\\pic.xtx") != 0 || count != 1 || std::strcmp(forms[0].name, "notes.txt") != 0) {
        std::snprintf(error, error_size, "no such form");
        return Z_ERROR_UNSUPPORTED;
    }
    const std::string bytes = "XTX" + std::string(static_cast<const char *>(forms[0].data), forms[0].size);
    replace(user, bytes.data(), bytes.size());
    entry(user, "twin:data\\pic.xtx", "imported twin", 13);
    return Z_OK;
}

const ZGameModding kModding = {7,       test_is_container, test_split, test_join, test_feeds_twins, test_build_twins,
                               nullptr, test_import_forms, nullptr,    nullptr,   nullptr,          nullptr,
                               nullptr, nullptr,           nullptr};

void make_pack(const fs::path &path, uint32_t kind, const std::vector<std::pair<std::string, std::string>> &entries) {
    fs::create_directories(path.parent_path());
    ZpkWriter *w = zpk_writer_create(path.string().c_str(), kind, nullptr, 1);
    for (const auto &e : entries)
        zpk_writer_add(w, e.first.c_str(), e.second.data(), e.second.size(), 0, 0);
    zpk_writer_finish(w);
}

struct Lines {
    std::vector<std::string> lines;
};

void add_line(void *user, const char *text) {
    static_cast<Lines *>(user)->lines.push_back(text);
}

/* The conflicts, their path and key kept: the strings live only during the call. */
struct Conflicts {
    std::vector<ZmodConflict> list;
    std::vector<std::string> paths, keys;
};

void add_conflict(void *user, const ZmodConflict *c) {
    Conflicts &all = *static_cast<Conflicts *>(user);
    all.list.push_back(*c);
    all.paths.push_back(c->path);
    all.keys.push_back(c->key);
}

struct Files {
    std::vector<std::string> keys, places;
};

void add_file(void *user, const char *key, const char *place, uint64_t size) {
    (void)size;
    static_cast<Files *>(user)->keys.push_back(key);
    static_cast<Files *>(user)->places.push_back(place);
}

void add_packed(void *user, const char *path, const char *key) {
    static_cast<Lines *>(user)->lines.push_back(std::string(path) + " " + (key ? key : "-"));
}

std::string key_of(const char *path, int *kind = nullptr) {
    char key[512];
    const int found = zmod_key_of_path(path, key, sizeof(key));
    if (kind)
        *kind = found;
    return key;
}

std::string place_of(const char *key, int kind = 0, int *found = nullptr) {
    char place[512];
    const int k = zmod_path_of_key(key, kind, place, sizeof(place));
    if (found)
        *found = k;
    return place;
}

} // namespace

int main(int argc, char **argv) {
    const fs::path root = fs::path(argc > 1 ? argv[1] : ".") / "zmod_work";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    /* ---- The layout of a mod folder, both ways ---- */
    {
        struct Case {
            const char *place, *key;
            int kind;
        };
        const Case cases[] = {
            {"textures/data/chara/kosmos.xtx/03.png", "data\\chara\\kosmos.xtx.edit\\03.png", ZMOD_KIND_TEXTURES},
            {"textures/data/chara/kosmos.xtx/03.dds", "data\\chara\\kosmos.xtx.edit\\03.dds", ZMOD_KIND_TEXTURES},
            {"textures/data/chara/kosmos.xtx/03_n.dds", "data\\chara\\kosmos.xtx.edit\\03_n.dds", ZMOD_KIND_TEXTURES},
            {"textures/data/scene/ST0210.a#2/01.png", "data\\scene\\ST0210.a#2.edit\\01.png", ZMOD_KIND_TEXTURES},
            {"textures/data/chara/kosmos.lex#set/00.png", "data\\chara\\kosmos.lex#set.edit\\00.png",
             ZMOD_KIND_TEXTURES},
            {"textures/data/effect/e01.bin@2048/00.png", "data\\effect\\e01.bin@2048.edit\\00.png", ZMOD_KIND_TEXTURES},
            {"textures/mdl/chr/pc/C3kosmos01.chr~txy#0/17.png", "mdl\\chr\\pc\\C3kosmos01.chr|txy#0.edit\\17.png",
             ZMOD_KIND_TEXTURES},
            {"textures/font0.us/00.png", "font0.us.edit\\00.png", ZMOD_KIND_TEXTURES},
            {"models/data/char/pc/shion.lex/model.gltf", "data\\char\\pc\\shion.lex.edit\\model.gltf",
             ZMOD_KIND_MODELS},
            {"models/data/scene/cf2030.a#7/model@1024.bin", "data\\scene\\cf2030.a#7.edit\\model@1024.bin",
             ZMOD_KIND_MODELS},
            {"models/data/char/pc/shion.lex/model.glb", "data\\char\\pc\\shion.lex.edit\\model.glb", ZMOD_KIND_MODELS},
            {"sounds/data/sound/sed/BOSS004C.SWD/00.wav", "data\\sound\\sed\\BOSS004C.SWD.edit\\00.wav",
             ZMOD_KIND_SOUNDS},
            {"sounds/sound/bgm.hd/bank1/07.wav", "sound\\bgm.hd.edit\\bank1\\07.wav", ZMOD_KIND_SOUNDS},
            {"movies/data/movie/mpeg2/1004_1.pss/movie.mkv", "data\\movie\\mpeg2\\1004_1.pss.edit\\movie.mkv",
             ZMOD_KIND_MOVIES},
            {"text/ov01.en.txt", "text\\ov01.en.txt", ZMOD_KIND_TEXT},
            {"text/scenes/ST0210.csv", "text\\scenes\\ST0210.csv", ZMOD_KIND_TEXT},
            {"tables/battle/items.csv", "tables\\battle\\items.csv", ZMOD_KIND_TABLES},
            {"files/data/scene/ST0210.evt", "data\\scene\\ST0210.evt", ZMOD_KIND_FILES},
            {"files/data/scene/ST0210.a#3", "data\\scene\\ST0210.a#3", ZMOD_KIND_FILES},
            {"files/cf/cf0010.txt", "cf\\cf0010.txt", ZMOD_KIND_FILES},
            {"files/twin/data/font1.tex", "twin:data\\font1.tex", ZMOD_KIND_FILES},
            {"files/twin/mdl/chr/pc/C3kosmos01.chr~txy#0", "twin:mdl\\chr\\pc\\C3kosmos01.chr|txy#0", ZMOD_KIND_FILES},
            {"files/0123456789abcdef0123456789abcdef", "0123456789abcdef0123456789abcdef", ZMOD_KIND_FILES},
            /* A form whose name says no kind lies below files/ with its forms folder. */
            {"files/data/base.evt.edit/xeno/Enepc.txt", "data\\base.evt.edit\\xeno\\Enepc.txt", ZMOD_KIND_FILES},
        };
        for (const Case &k : cases) {
            int kind = 0;
            ZTEST_CHECK_STR(key_of(k.place, &kind).c_str(), k.key);
            ZTEST_CHECK_EQ(kind, k.kind);
            ZTEST_CHECK_STR(place_of(k.key, 0, &kind).c_str(), k.place);
            ZTEST_CHECK_EQ(kind, k.kind);
        }
        /* '\\' between the parts of a place works as '/'. */
        ZTEST_CHECK_STR(key_of("textures\\data\\x.xtx\\00.png").c_str(), "data\\x.xtx.edit\\00.png");
        /* index.txt goes with the files beside it. */
        int kind = 0;
        ZTEST_CHECK_STR(key_of("sounds/data/a.swd/index.txt", &kind).c_str(), "data\\a.swd.edit\\index.txt");
        ZTEST_CHECK_EQ(kind, ZMOD_KIND_SOUNDS);
        ZTEST_CHECK_STR(key_of("textures/data/a.swd/index.txt", &kind).c_str(), "data\\a.swd.edit\\index.txt");
        ZTEST_CHECK_EQ(kind, ZMOD_KIND_TEXTURES);
        ZTEST_CHECK_STR(place_of("data\\a.swd.edit\\index.txt", ZMOD_KIND_SOUNDS).c_str(),
                        "sounds/data/a.swd/index.txt");
        ZTEST_CHECK_STR(place_of("data\\a.swd.edit\\index.txt").c_str(), "textures/data/a.swd/index.txt");
        /* No file of the layout: outside the kind folders, a key at another kind's place, a form
         * without a game path or without a name, a climb out of the folder. */
        const char *none[] = {"data/scene/ST0210.evt",
                              "mod.toml",
                              "textures/data/x.xtx/model.gltf",
                              "models/data/x.lex/00.png",
                              "files/data/x.xtx.edit/03.png",
                              "textures/data/x/00.png",
                              "textures/data/x.xtx",
                              "files",
                              "files/../x.bin",
                              "Textures/data/x.xtx/00.png",
                              "files/text/ov01.en.txt",
                              "files/tables/battle/items.csv",
                              "textures//data/x.xtx/00.png"};
        for (const char *path : none) {
            ZTEST_CHECK_STR(key_of(path, &kind).c_str(), "");
            ZTEST_CHECK_EQ(kind, ZMOD_KIND_NONE);
        }
        /* A form of an owner whose folders hold a '.' has no place of its kind: it lies below files/. */
        ZTEST_CHECK_STR(place_of("a.b\\x.xtx.edit\\00.png").c_str(), "files/a.b/x.xtx.edit/00.png");
        ZTEST_CHECK_STR(key_of("files/a.b/x.xtx.edit/00.png").c_str(), "a.b\\x.xtx.edit\\00.png");
        ZTEST_CHECK_STR(zmod_kind_folder(ZMOD_KIND_TEXTURES), "textures");
        ZTEST_CHECK(zmod_kind_folder(ZMOD_KIND_NONE) == nullptr);
        ZTEST_CHECK_EQ(zmod_form_kind("bank0/03.WAV"), ZMOD_KIND_SOUNDS);
        ZTEST_CHECK_EQ(zmod_form_kind("03.DDS"), ZMOD_KIND_TEXTURES);
        ZTEST_CHECK_EQ(zmod_form_kind("03_n.dds"), ZMOD_KIND_TEXTURES);
        ZTEST_CHECK_EQ(zmod_form_kind("index.txt"), ZMOD_KIND_NONE);
        ZTEST_CHECK_EQ(zmod_form_kind("ST2510.txt"), ZMOD_KIND_FILES);
        ZTEST_CHECK_STR(zmod_kind_folder(ZMOD_KIND_TABLES), "tables");
        ZTEST_CHECK(zmod_is_data_table("tables\\battle\\items.csv"));
        ZTEST_CHECK(!zmod_is_data_table("text\\battle.csv"));
    }

    /* ---- The CSV form of data tables ---- */
    {
        struct Read {
            std::vector<std::string> columns;
            std::vector<std::vector<std::string>> rows;
            std::vector<int> lines;
        };
        auto parse = [](const std::string &text, Read &out, std::string &error) {
            char why[256] = "";
            const int n = zmod_table_parse(
                text.data(), text.size(),
                [](void *user, const char *const *names, int count) {
                    static_cast<Read *>(user)->columns.assign(names, names + count);
                },
                [](void *user, const char *const *cells, int count, int line) {
                    static_cast<Read *>(user)->rows.emplace_back(cells, cells + count);
                    static_cast<Read *>(user)->lines.push_back(line);
                },
                &out, why, sizeof(why));
            error = why;
            return n;
        };
        Read r;
        std::string error;
        ZTEST_CHECK_EQ(
            parse("\xEF\xBB\xBFid,name,price\r\n1,\"Med, Kit\",20\r\n\r\n2,\"two\nlines \"\"q\"\"\",30\n", r, error),
            2);
        ZTEST_CHECK_EQ(r.columns.size(), 3u);
        ZTEST_CHECK_STR(r.rows[0][1].c_str(), "Med, Kit");
        ZTEST_CHECK_STR(r.rows[1][1].c_str(), "two\nlines \"q\"");
        ZTEST_CHECK_EQ(r.lines[1], 4);
        /* written back, the same records */
        std::string csv;
        const char *header[] = {"id", "name", "price"};
        zmod_table_format(
            header, 3, true, [](void *u, const char *d, size_t n) { static_cast<std::string *>(u)->append(d, n); },
            &csv);
        const char *row[] = {"1", "Med, Kit", " 20"};
        zmod_table_format(
            row, 3, false, [](void *u, const char *d, size_t n) { static_cast<std::string *>(u)->append(d, n); }, &csv);
        ZTEST_CHECK_STR(csv.c_str(), "\xEF\xBB\xBFid,name,price\r\n1,\"Med, Kit\",\" 20\"\r\n");
        /* Information columns and the names beside references. */
        ZTEST_CHECK(zmod_table_column_is_info("[name]"));
        ZTEST_CHECK(!zmod_table_column_is_info("name"));
        char value[32];
        zmod_table_cell_value("12 (Med Kit)", value, sizeof(value));
        ZTEST_CHECK_STR(value, "12");
        zmod_table_cell_value("Med Kit", value, sizeof(value));
        ZTEST_CHECK_STR(value, "Med Kit");
        ZTEST_CHECK(zmod_table_cells_equal("12", "12 (Med Kit)"));
        ZTEST_CHECK(zmod_table_cells_equal("12 (Medkit)", "12 (Med Kit)"));
        ZTEST_CHECK(!zmod_table_cells_equal("13", "12 (Med Kit)"));
        ZTEST_CHECK(!zmod_table_cells_equal("12", "Med Kit"));
        const char *faults[] = {
            "name,id\r\n1,2\r\n",   "id,a,a\r\n", "id,a\r\n1\r\n",     "id,a\r\n1,2\r\n1,3\r\n", "id,a\r\n,2\r\n",
            "id,a\r\n1,\"open\r\n", "",           "id,a\r\n\xff,1\r\n"};
        for (const char *fault : faults) {
            Read wrong;
            ZTEST_CHECK_EQ(parse(fault, wrong, error), Z_ERROR_FORMAT);
            ZTEST_CHECK(!error.empty());
        }
    }

    /* ---- Manifests ---- */
    {
        ZmodManifest m;
        char error[256] = "";
        const std::string good = manifest("better-floors_2", "x1", "2.1");
        ZTEST_CHECK_EQ(zmod_parse_manifest(good.data(), good.size(), &m, error, sizeof(error)), Z_OK);
        ZTEST_CHECK_STR(m.id, "better-floors_2");
        ZTEST_CHECK_STR(m.version, "2.1");
        ZTEST_CHECK_STR(m.game, "x1");
        ZTEST_CHECK_STR(m.author, "Someone");
        ZTEST_CHECK_EQ(m.font_shadow, 0);
        ZTEST_CHECK_EQ(m.font_margin, -1);
        ZTEST_CHECK_EQ(m.caption_background, -1);
        const std::string with_cap_bg = good + "caption_background = true\n";
        ZTEST_CHECK_EQ(zmod_parse_manifest(with_cap_bg.data(), with_cap_bg.size(), &m, error, sizeof(error)), Z_OK);
        ZTEST_CHECK_EQ(m.caption_background, 85);
        const std::string no_cap_bg = good + "caption_background = false\n";
        ZTEST_CHECK_EQ(zmod_parse_manifest(no_cap_bg.data(), no_cap_bg.size(), &m, error, sizeof(error)), Z_OK);
        ZTEST_CHECK_EQ(m.caption_background, 0);
        const std::string pct_cap_bg = good + "caption_background = 75\n";
        ZTEST_CHECK_EQ(zmod_parse_manifest(pct_cap_bg.data(), pct_cap_bg.size(), &m, error, sizeof(error)), Z_OK);
        ZTEST_CHECK_EQ(m.caption_background, 75);
        const std::string full_cap_bg = good + "caption_background = 100\n";
        ZTEST_CHECK_EQ(zmod_parse_manifest(full_cap_bg.data(), full_cap_bg.size(), &m, error, sizeof(error)), Z_OK);
        ZTEST_CHECK_EQ(m.caption_background, 100);
        const std::string no_shadow = good + "font_shadow = false\n";
        ZTEST_CHECK_EQ(zmod_parse_manifest(no_shadow.data(), no_shadow.size(), &m, error, sizeof(error)), Z_OK);
        ZTEST_CHECK_EQ(m.font_shadow, -1);
        ZTEST_CHECK_EQ(m.font_margin, -1);
        const std::string with_shadow = good + "font_shadow = true\n";
        ZTEST_CHECK_EQ(zmod_parse_manifest(with_shadow.data(), with_shadow.size(), &m, error, sizeof(error)), Z_OK);
        ZTEST_CHECK_EQ(m.font_shadow, 1);
        const std::string margin0 = good + "font_margin = 0\n";
        ZTEST_CHECK_EQ(zmod_parse_manifest(margin0.data(), margin0.size(), &m, error, sizeof(error)), Z_OK);
        ZTEST_CHECK_EQ(m.font_margin, 0);
        const std::string margin1 = good + "font_margin = 1\n";
        ZTEST_CHECK_EQ(zmod_parse_manifest(margin1.data(), margin1.size(), &m, error, sizeof(error)), Z_OK);
        ZTEST_CHECK_EQ(m.font_margin, 1);
        const std::string margin4 = good + "font_margin = 4\n";
        ZTEST_CHECK_EQ(zmod_parse_manifest(margin4.data(), margin4.size(), &m, error, sizeof(error)), Z_OK);
        ZTEST_CHECK_EQ(m.font_margin, 4);
        const char *bad[] = {
            "name = \"a\"\nversion = \"1\"\ngame = \"x1\"\n",               /* no id */
            "id = \"Big\"\nname = \"a\"\nversion = \"1\"\ngame = \"x1\"\n", /* upper case in the id */
            "id = \"a,b\"\nname = \"a\"\nversion = \"1\"\ngame = \"x1\"\n", /* a comma */
            "id = \"a\"\nname = \"a\"\nversion = 1\ngame = \"x1\"\n",       /* a number */
            "id = \"a\"\nname = \"a\"\nversion = \"1\"\n",                  /* no game */
            "id = \"a\"\nname = \"a\"\nversion = \"1\"\ngame = \"x1\"\nfont_shadow = \"no\"\n", /* not bool */
            "id = \"a\"\nname = \"a\"\nversion = \"1\"\ngame = \"x1\"\nfont_margin = -1\n",     /* negative */
            "id = \"a\"\nname = \"a\"\nversion = \"1\"\ngame = \"x1\"\nfont_margin = 5\n",      /* out of range */
            "id = \"a\"\nname = \"a\"\nversion = \"1\"\ngame = \"x1\"\nfont_margin = \"2\"\n",  /* not int */
            "id = \"a\"\nname = \"a\"\nversion = \"1\"\ngame = \"x1\"\nfont_margin = 1.5\n",    /* float */
            "id = \"a\"\nname = \"a\"\nversion = \"1\"\ngame = \"x1\"\ncaption_background = \"yes\"\n", /* not bool/int */
            "id = \"a\"\nname = \"a\"\nversion = \"1\"\ngame = \"x1\"\ncaption_background = -1\n",    /* negative */
            "id = \"a\"\nname = \"a\"\nversion = \"1\"\ngame = \"x1\"\ncaption_background = 101\n",   /* out of range */
            "id = \"a\" name",                                              /* not TOML */
        };
        for (const char *text : bad) {
            error[0] = 0;
            ZTEST_CHECK_EQ(zmod_parse_manifest(text, std::strlen(text), &m, error, sizeof(error)), Z_ERROR_FORMAT);
            ZTEST_CHECK(error[0] != 0);
        }
        const std::string long_name =
            "id = \"a\"\nname = \"" + std::string(200, 'n') + "\"\nversion = \"1\"\ngame = \"x1\"\n";
        ZTEST_CHECK_EQ(zmod_parse_manifest(long_name.data(), long_name.size(), &m, error, sizeof(error)),
                       Z_ERROR_FORMAT);

        /* Priority resolution of font_shadow, font_margin and caption_background across active mods. */
        const fs::path fs_mods = root / "font-shadow-mods";
        write_file(fs_mods / "off" / "mod.toml",
                   manifest("off", "x1") + "font_shadow = false\nfont_margin = 2\ncaption_background = true\n");
        write_file(fs_mods / "neutral" / "mod.toml", manifest("neutral", "x1"));
        write_file(fs_mods / "on" / "mod.toml",
                   manifest("on", "x1") + "font_shadow = true\nfont_margin = 0\ncaption_background = false\n");
        write_file(fs_mods / "wide" / "mod.toml", manifest("wide", "x1") + "font_margin = 4\n");
        ZmodList *fs_list = zmod_list_create();
        ZTEST_CHECK(zmod_list_font_shadow(fs_list));
        ZTEST_CHECK_EQ(zmod_list_font_margin(fs_list), 0);
        ZTEST_CHECK_EQ(zmod_list_caption_background(fs_list), 0);
        ZTEST_CHECK_EQ(zmod_list_add(fs_list, (fs_mods / "off").string().c_str(), "x1"), Z_OK);
        ZTEST_CHECK(!zmod_list_font_shadow(fs_list));
        ZTEST_CHECK_EQ(zmod_list_font_margin(fs_list), 2);
        ZTEST_CHECK_EQ(zmod_list_caption_background(fs_list), 85);
        /* A higher mod that leaves font_shadow/font_margin/caption_background unspecified keeps the lower mod's settings. */
        ZTEST_CHECK_EQ(zmod_list_add(fs_list, (fs_mods / "neutral").string().c_str(), "x1"), Z_OK);
        ZTEST_CHECK(!zmod_list_font_shadow(fs_list));
        ZTEST_CHECK_EQ(zmod_list_font_margin(fs_list), 2);
        ZTEST_CHECK_EQ(zmod_list_caption_background(fs_list), 85);
        /* A higher mod that explicitly sets font_shadow = true / font_margin = 0 / caption_background = false overrides them. */
        ZTEST_CHECK_EQ(zmod_list_add(fs_list, (fs_mods / "on").string().c_str(), "x1"), Z_OK);
        ZTEST_CHECK(zmod_list_font_shadow(fs_list));
        ZTEST_CHECK_EQ(zmod_list_font_margin(fs_list), 0);
        ZTEST_CHECK_EQ(zmod_list_caption_background(fs_list), 0);
        /* A higher mod that sets font_margin = 4 overrides 0 without affecting font_shadow or caption_background. */
        ZTEST_CHECK_EQ(zmod_list_add(fs_list, (fs_mods / "wide").string().c_str(), "x1"), Z_OK);
        ZTEST_CHECK(zmod_list_font_shadow(fs_list));
        ZTEST_CHECK_EQ(zmod_list_font_margin(fs_list), 4);
        ZTEST_CHECK_EQ(zmod_list_caption_background(fs_list), 0);
        zmod_list_destroy(fs_list);
    }

    /* ---- Discovery and the active list ---- */
    const fs::path mods = root / "mods" / "t1";
    write_file(mods / "a" / "mod.toml", manifest("a", "t1"));
    write_file(mods / "a" / "files" / "data" / "pic.xtx", "AAAA");
    write_file(mods / "a" / "files" / "data" / "box.bin#1", "a111");
    write_file(mods / "a" / "textures" / "data" / "box.bin#1" / "03.png", "png a");
    write_file(mods / "a" / "textures" / "data" / "pic.xtx" / "00.png", "png pic a");
    write_file(mods / "a" / "textures" / "data" / "pic.xtx" / "index.txt", "00.png 4 x 4");
    write_file(mods / "a" / "files" / "data" / "plain.txt", "plain a");
    write_file(mods / "a" / "text" / "ov01.en.txt", "a table");
    write_file(mods / "a" / "data" / "stray.bin", "outside the kind folders");
    write_file(mods / "b" / "mod.toml", manifest("b", "x2"));
    write_file(mods / "e" / "data" / "x.txt", "no manifest");
    write_file(mods / "notes.txt", "not a mod");
    write_file(root / "pack-source" / "mod.toml", manifest("c", "t1"));
    make_pack(mods / "c.zpk", ZPK_KIND_OVERRIDE,
              {{"mod.toml", manifest("c", "t1")},
               {"data\\box.bin#1", "c111"},
               {"data\\box.bin#2", "c222"},
               {"data\\box.bin#1.edit\\03.png", "png c"},
               {"data\\box.bin#1.edit\\index.txt", "00.png 4 x 4"},
               {"data\\plain.txt", "plain c"}});
    write_file(mods / "d" / "mod.toml", manifest("d", "t1"));
    write_file(mods / "d" / "files" / "data" / "box.bin", "DDDDDDDDDDDDDDDD");
    write_file(mods / "d" / "files" / "twin" / "data" / "pic.xtx", "a path entry");

    ZmodList *found = zmod_list_create();
    ZTEST_CHECK_EQ(zmod_discover(found, mods.string().c_str(), "t1"), 5); /* a, b, c.zpk, d, e */
    ZTEST_CHECK_EQ(zmod_list_count(found), 5);
    ZTEST_CHECK(zmod_list_at(found, 0)->valid && !zmod_list_at(found, 0)->pack);
    ZTEST_CHECK(!zmod_list_at(found, 1)->valid); /* a mod of x2 */
    ZTEST_CHECK(std::strstr(zmod_list_at(found, 1)->error, "x2") != nullptr);
    ZTEST_CHECK(zmod_list_at(found, 2)->valid && zmod_list_at(found, 2)->pack);
    ZTEST_CHECK(!zmod_list_at(found, 4)->valid); /* no mod.toml */
    ZTEST_CHECK_EQ(zmod_discover(found, (root / "nothing").string().c_str(), "t1"), 0);

    Lines problems;
    ZmodList *active = zmod_list_create();
    ZTEST_CHECK_EQ(zmod_activate(found, " d , a,missing,b,a, c", active, add_line, &problems), 3);
    ZTEST_CHECK_EQ(zmod_list_count(active), 3);
    ZTEST_CHECK_STR(zmod_list_at(active, 0)->manifest.id, "d");
    ZTEST_CHECK_STR(zmod_list_at(active, 1)->manifest.id, "a");
    ZTEST_CHECK_STR(zmod_list_at(active, 2)->manifest.id, "c");
    ZTEST_CHECK_EQ(problems.lines.size(), 3); /* missing, b not valid, a twice */

    /* ---- The files of a mod, by key and place ---- */
    {
        Files files;
        ZTEST_CHECK_EQ(zmod_files(zmod_list_at(active, 0), add_file, &files), 2);
        ZTEST_CHECK(files.keys.size() == 2 && files.keys[0] == "data\\box.bin" &&
                    files.keys[1] == "twin:data\\pic.xtx");
        ZTEST_CHECK(files.places.size() == 2 && files.places[0] == "files/data/box.bin" &&
                    files.places[1] == "files/twin/data/pic.xtx");
        Files a;
        ZTEST_CHECK_EQ(zmod_files(zmod_list_at(active, 1), add_file, &a), 8);
        ZTEST_CHECK(a.keys[0].empty() && a.places[0] == "data/stray.bin"); /* no file of the layout */
        Files packed;
        ZTEST_CHECK_EQ(zmod_files(zmod_list_at(active, 2), add_file, &packed), 5); /* mod.toml left out */
        /* The place of a pack's index.txt is its folder's kind. */
        bool index = false;
        for (const std::string &p : packed.places)
            index = index || p == "textures/data/box.bin#1/index.txt";
        ZTEST_CHECK(index);
    }

    /* ---- Conflicts ---- */
    {
        Conflicts c;
        ZTEST_CHECK_EQ(zmod_conflicts(active, &kModding, nullptr, add_conflict, &c), 6);
        int members = 0, images = 0, files = 0, whole = 0;
        for (const ZmodConflict &k : c.list) {
            members += k.kind == ZMOD_CONFLICT_MEMBER;
            images += k.kind == ZMOD_CONFLICT_IMAGE;
            files += k.kind == ZMOD_CONFLICT_FILE;
            whole += k.kind == ZMOD_CONFLICT_FILE_AND_MEMBER;
        }
        ZTEST_CHECK_EQ(members, 1); /* box.bin#1 in a and c: c wins */
        ZTEST_CHECK_EQ(images, 1);  /* the index.txt of the same folder is none */
        ZTEST_CHECK_EQ(files, 1);   /* plain.txt */
        ZTEST_CHECK_EQ(whole, 3);   /* d's whole box.bin under a's #1 and c's #1 and #2 */
        for (size_t i = 0; i < c.list.size(); i++) {
            const ZmodConflict &k = c.list[i];
            if (k.kind == ZMOD_CONFLICT_MEMBER) {
                ZTEST_CHECK(k.winner == 2 && k.loser == 1);
                ZTEST_CHECK_STR(c.paths[i].c_str(), "files/data/box.bin#1");
                ZTEST_CHECK_STR(c.keys[i].c_str(), "data\\box.bin#1");
            }
            if (k.kind == ZMOD_CONFLICT_IMAGE) {
                ZTEST_CHECK_STR(c.paths[i].c_str(), "textures/data/box.bin#1/03.png");
                ZTEST_CHECK_STR(c.keys[i].c_str(), "data\\box.bin#1.edit\\03.png");
            }
            if (k.kind == ZMOD_CONFLICT_FILE_AND_MEMBER)
                ZTEST_CHECK(k.loser == 0); /* the members are above the whole file */
        }
        /* Without the game's hooks a member path is a file of its own. */
        Conflicts plain;
        zmod_conflicts(active, nullptr, nullptr, add_conflict, &plain);
        for (const ZmodConflict &k : plain.list)
            ZTEST_CHECK(k.kind == ZMOD_CONFLICT_FILE || k.kind == ZMOD_CONFLICT_IMAGE);
    }

    /* ---- Mounting: the order of the list is the order of the stack ---- */
    {
        ZfsSystem *files = zfs_create(1);
        ZTEST_CHECK_EQ(zmod_mount(files, active, zlog_channel("test")), 3);
        ZTEST_CHECK(read_entry(files, "data\\plain.txt") == "plain c");
        ZTEST_CHECK(read_entry(files, "data\\box.bin") == "DDDDDDDDDDDDDDDD");
        ZTEST_CHECK(read_entry(files, "data\\box.bin#1.edit\\03.png") == "png c");
        /* The places of a folder are read by their keys. */
        ZTEST_CHECK(read_entry(files, "data\\pic.xtx") == "AAAA");
        ZTEST_CHECK(read_entry(files, "data\\pic.xtx.edit\\00.png") == "png pic a");
        ZTEST_CHECK(read_entry(files, "text\\ov01.en.txt") == "a table");
        ZTEST_CHECK(read_entry(files, "twin:data\\pic.xtx") == "a path entry");
        ZTEST_CHECK(read_entry(files, "data\\stray.bin") == "<none>");
        ZTEST_CHECK(read_entry(files, "files\\data\\pic.xtx") == "<none>");
        ZTEST_CHECK(zfs_has_extension(files, ".png", ZFS_OVERRIDE_PRIORITY));
        zfs_destroy(files);
    }

    /* ---- A folder packed mounts as the folder: its keys, the stray file left out ---- */
    {
        Lines packed;
        char error[256] = "";
        const std::string pack = (root / "a.zpk").string();
        ZTEST_CHECK_EQ(
            zmod_pack_folder((mods / "a").string().c_str(), pack.c_str(), add_packed, &packed, error, sizeof(error)),
            8); /* mod.toml and seven files */
        bool stray = false, picture = false;
        for (const std::string &line : packed.lines) {
            stray = stray || line == "data/stray.bin -";
            picture = picture || line == "textures/data/pic.xtx/00.png data\\pic.xtx.edit\\00.png";
        }
        ZTEST_CHECK(stray && picture);
        ZmodList *one = zmod_list_create();
        zmod_list_add(one, pack.c_str(), "t1");
        ZfsSystem *files = zfs_create(1);
        ZTEST_CHECK_EQ(zmod_mount(files, one, zlog_channel("test")), 1);
        ZTEST_CHECK(read_entry(files, "data\\pic.xtx.edit\\00.png") == "png pic a");
        ZTEST_CHECK(read_entry(files, "data\\box.bin#1") == "a111");
        ZTEST_CHECK(read_entry(files, "data\\stray.bin") == "<none>");
        Files listed;
        ZTEST_CHECK_EQ(zmod_files(zmod_list_at(one, 0), add_file, &listed), 7);
        bool place = false;
        for (const std::string &p : listed.places)
            place = place || p == "textures/data/pic.xtx/00.png";
        ZTEST_CHECK(place);
        zfs_destroy(files);
        zmod_list_destroy(one);
    }

    /* ---- The generated layer ---- */
    const fs::path game = root / "data" / "t1";
    make_pack(game / "main.zpk", ZPK_KIND_MAIN,
              {{"data\\box.bin", "0000111122223333"}, {"data\\pic.xtx", "XTX0"}, {"data\\plain.txt", "plain"}});
    const ZGameDiscSpec discs[] = {{"disc 1", "BOOT", "SET-1", 59940, nullptr, nullptr, nullptr}};
    ZGameModule module = {};
    module.id = "t1";
    module.discs = discs;
    module.disc_count = 1;
    module.main_pack = "main.zpk";
    module.modding = &kModding;
    const std::string main_pack = (game / "main.zpk").string();
    const std::string cache = (game / "modcache").string();
    auto prepare = [&](const ZmodList *list, ZmodLayerJob &job) {
        job = ZmodLayerJob();
        job.game = &module;
        job.mods = list;
        job.main_pack = main_pack.c_str();
        job.cache_folder = cache.c_str();
        return zmod_layer_prepare(&job);
    };
    {
        /* Members over the game's container: a's #1 below c's #1 and #2. */
        ZmodList *two = zmod_list_create();
        zmod_list_add(two, (mods / "a").string().c_str(), "t1");
        zmod_list_add(two, (mods / "c.zpk").string().c_str(), "t1");
        ZmodLayerJob job;
        built_twin_jobs = 0;
        ZTEST_CHECK_EQ(prepare(two, job), Z_OK);
        ZTEST_CHECK(job.needed && job.built);
        ZTEST_CHECK_EQ(job.containers, 1);
        ZTEST_CHECK_EQ(built_twin_jobs, 1);
        ZfsSystem *files = zfs_create(1);
        zfs_mount_pack(files, main_pack.c_str(), 0, nullptr);
        zmod_mount(files, two, zlog_channel("test"));
        ZTEST_CHECK_EQ(zfs_mount_pack(files, job.path, ZMOD_LAYER_PRIORITY, nullptr), Z_OK);
        ZTEST_CHECK(read_entry(files, "data\\box.bin") == "0000c111c2223333");
        /* The twins of the recomposed container and of the changed file, read through the mods. */
        ZTEST_CHECK(read_entry(files, "twin:data\\box.bin") == "twin of 0000c111c2223333");
        ZTEST_CHECK(read_entry(files, "twin:data\\pic.xtx") == "twin of AAAA");
        ZTEST_CHECK(read_entry(files, "twin:data\\plain.txt") == "<none>"); /* feeds no twin */
        zfs_destroy(files);
        const std::string first = job.path;

        /* The same mods again: the layer is in the cache. */
        built_twin_jobs = 0;
        ZTEST_CHECK_EQ(prepare(two, job), Z_OK);
        ZTEST_CHECK(job.needed && !job.built && first == job.path);
        ZTEST_CHECK_EQ(built_twin_jobs, 0);

        /* A whole file above the members hides them; below them it is their base. */
        ZmodList *over = zmod_list_create();
        zmod_list_add(over, (mods / "a").string().c_str(), "t1");
        zmod_list_add(over, (mods / "d").string().c_str(), "t1");
        ZTEST_CHECK_EQ(prepare(over, job), Z_OK);
        ZTEST_CHECK(job.needed && job.path != first);
        ZTEST_CHECK_EQ(job.containers, 0);
        ZmodList *under = zmod_list_create();
        zmod_list_add(under, (mods / "d").string().c_str(), "t1");
        zmod_list_add(under, (mods / "a").string().c_str(), "t1");
        ZTEST_CHECK_EQ(prepare(under, job), Z_OK);
        ZTEST_CHECK_EQ(job.containers, 1);
        files = zfs_create(1);
        zfs_mount_pack(files, job.path, ZMOD_LAYER_PRIORITY, nullptr);
        ZTEST_CHECK(read_entry(files, "data\\box.bin") == "DDDDa111DDDDDDDD");
        zfs_destroy(files);

        /* A changed file of a mod is another layer; the folder keeps four. */
        for (int i = 0; i < 6; i++) {
            write_file(mods / "a" / "files" / "data" / "pic.xtx", "AAA" + std::to_string(i));
            ZTEST_CHECK_EQ(prepare(two, job), Z_OK);
            ZTEST_CHECK(job.built);
        }
        int layers = 0;
        for (const auto &entry : fs::directory_iterator(cache))
            layers += entry.path().extension() == ".zpk";
        ZTEST_CHECK_EQ(layers, 4);
        ZTEST_CHECK(fs::exists(job.path));

        /* Mods that change nothing the layer holds need none. */
        ZmodList *plain = zmod_list_create();
        write_file(root / "plain-mod" / "mod.toml", manifest("plain", "t1"));
        write_file(root / "plain-mod" / "files" / "data" / "plain.txt", "other text");
        zmod_list_add(plain, (root / "plain-mod").string().c_str(), "t1");
        ZTEST_CHECK_EQ(prepare(plain, job), Z_OK);
        ZTEST_CHECK(!job.needed);

        /* An editable form: imported into a whole file of the layer and an entry that takes the place of
         * the builder's. */
        write_file(root / "form-mod" / "mod.toml", manifest("form", "t1"));
        write_file(root / "form-mod" / "files" / "data" / "pic.xtx.edit" / "notes.txt", "edit");
        write_file(root / "form-mod" / "textures" / "data" / "pic.xtx" / "00.png", "a picture, read at run time");
        ZmodList *form = zmod_list_create();
        zmod_list_add(form, (root / "form-mod").string().c_str(), "t1");
        ZTEST_CHECK_EQ(prepare(form, job), Z_OK);
        ZTEST_CHECK(job.needed && job.built);
        ZTEST_CHECK_EQ(job.forms, 1);
        files = zfs_create(1);
        zfs_mount_pack(files, job.path, ZMOD_LAYER_PRIORITY, nullptr);
        ZTEST_CHECK(read_entry(files, "data\\pic.xtx") == "XTXedit");
        ZTEST_CHECK(read_entry(files, "twin:data\\pic.xtx") == "imported twin");
        ZTEST_CHECK(read_entry(files, "data\\pic.xtx.edit\\00.png") == "<none>");
        zfs_destroy(files);
        zmod_list_destroy(form);

        /* A member past the end of its container is left out with a note. */
        write_file(root / "far-mod" / "mod.toml", manifest("far", "t1"));
        write_file(root / "far-mod" / "files" / "data" / "box.bin#9", "9999");
        ZmodList *far = zmod_list_create();
        zmod_list_add(far, (root / "far-mod").string().c_str(), "t1");
        Lines notes;
        job = ZmodLayerJob();
        job.game = &module;
        job.mods = far;
        job.main_pack = main_pack.c_str();
        job.cache_folder = cache.c_str();
        job.note = add_line;
        job.user = &notes;
        ZTEST_CHECK_EQ(zmod_layer_prepare(&job), Z_OK);
        ZTEST_CHECK_EQ(job.containers, 0);
        ZTEST_CHECK_EQ(notes.lines.size(), 1);
        /* Cross-extension conflict: PNG in lower mod vs DDS in higher mod for the same twin picture,
         * and DDS pictures are runtime-only (not passed to the form importer). */
        write_file(root / "dds-lo" / "mod.toml", manifest("dds-lo", "t1"));
        write_file(root / "dds-lo" / "textures" / "data" / "pic.xtx" / "00.png", "png lo");
        write_file(root / "dds-hi" / "mod.toml", manifest("dds-hi", "t1"));
        write_file(root / "dds-hi" / "textures" / "data" / "pic.xtx" / "00.dds", "dds hi");
        write_file(root / "dds-hi" / "textures" / "data" / "pic.xtx" / "00_n.dds", "dds normal hi");
        ZmodList *dds_pair = zmod_list_create();
        zmod_list_add(dds_pair, (root / "dds-lo").string().c_str(), "t1");
        zmod_list_add(dds_pair, (root / "dds-hi").string().c_str(), "t1");
        {
            Conflicts dc;
            ZTEST_CHECK_EQ(zmod_conflicts(dds_pair, &kModding, nullptr, add_conflict, &dc), 1);
            ZTEST_CHECK_EQ(dc.list.size(), 1u);
            ZTEST_CHECK_EQ(dc.list[0].kind, ZMOD_CONFLICT_IMAGE);
            ZTEST_CHECK(dc.list[0].winner == 1 && dc.list[0].loser == 0);
            ZTEST_CHECK_STR(dc.paths[0].c_str(), "textures/data/pic.xtx/00.dds");
            ZTEST_CHECK_STR(dc.keys[0].c_str(), "data\\pic.xtx.edit\\00.dds");
            ZTEST_CHECK_EQ(prepare(dds_pair, job), Z_OK);
            ZTEST_CHECK(!job.needed);
        }
        zmod_list_destroy(dds_pair);

        zmod_list_destroy(far);
        zmod_list_destroy(plain);
        zmod_list_destroy(under);
        zmod_list_destroy(over);
        zmod_list_destroy(two);
    }
    zmod_list_destroy(active);
    zmod_list_destroy(found);
    ZTEST_END();
}
