/* Episode III's text as text tables (zgame.h, ZGameModding.text_export and text_import,
 * docs/x3/text.md).
 *
 * Without game data: the readable form of the font's bytes (x3::decode_text, x3::encode_text) on
 * texts made here, each decoded and encoded back byte for byte, and the characters the font cannot
 * draw refused.
 *
 * On the converted packs in out/x3: every row of every table is exported, and all of them imported
 * back unedited change nothing (every text encodes to its own bytes again, every file the import
 * would write is the game's, no row is refused). Then one row of each kind of table is edited, the
 * files the import gives are mounted above the packs, and a new export has the edited rows and every
 * other row as before. Rows the game must refuse (an id it does not have, a character its font
 * cannot draw, a brace not closed) are refused.
 *
 * Exit code 77 when the converted packs or the program's data pack are not there (the part without
 * data runs first). */
#include "x3_text_forms.h"

#include "ztest.h"
#include "zohar/zfs.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace {

struct Row {
    std::string file, id, context, text, source;
};

/* (stat of the Microsoft runtime fails for a file over 2 GB, which a pack may be.) */
bool exists(const std::string &path) {
    std::error_code error;
    return std::filesystem::exists(path, error);
}

ZfsSystem *open_game(const char *project, std::vector<std::string> &paths) {
    ZfsSystem *files = zfs_create(1);
    for (const char *name : {"main.zpk", "disc1.zpk", "disc2.zpk"}) {
        const std::string path = std::string(ZOHAR_X3_DATA_DIR) + "/" + name;
        ZpkPack *pack = nullptr;
        if (zfs_mount_pack(files, path.c_str(), 0, &pack) != Z_OK)
            continue;
        for (uint64_t i = 0, n = zpk_entry_count(pack); i < n; i++) {
            ZpkEntryInfo e;
            if (zpk_entry_info(pack, i, &e) == Z_OK && std::strcmp(e.key, ".manifest") != 0)
                paths.push_back(e.key);
        }
    }
    zfs_set_disc(files, ZFS_DISC_ALL);
    zfs_mount_pack(files, project, -1, nullptr);
    return files;
}

std::vector<Row> export_rows(ZfsSystem *files, const std::vector<std::string> &paths) {
    std::vector<const char *> list;
    for (const std::string &p : paths)
        list.push_back(p.c_str());
    std::vector<Row> rows;
    char error[512] = "";
    const int n = x3::text_export(
        files, list.data(), static_cast<int>(list.size()),
        [](void *user, const ZGameTextRow *r) {
            static_cast<std::vector<Row> *>(user)->push_back({r->file, r->id, r->context, r->text, r->source});
        },
        &rows, error, sizeof(error));
    ZTEST_CHECK_EQ(n, static_cast<int>(rows.size()));
    return rows;
}

struct Imported {
    std::vector<std::pair<std::string, std::string>> files;
    std::vector<std::pair<int, std::string>> problems;
};

Imported import_rows(ZfsSystem *files, const std::vector<Row> &rows) {
    std::vector<ZGameTextRow> list;
    for (const Row &r : rows)
        list.push_back({r.file.c_str(), r.id.c_str(), nullptr, r.text.c_str(), nullptr});
    Imported out;
    char error[512] = "";
    ZTEST_CHECK_EQ(x3::text_import(
                       files, list.data(), static_cast<int>(list.size()),
                       [](void *user, const char *key, const void *data, size_t size) {
                           static_cast<Imported *>(user)->files.push_back(
                               {key, std::string(static_cast<const char *>(data), size)});
                       },
                       [](void *user, int row, const char *text) {
                           static_cast<Imported *>(user)->problems.push_back({row, text});
                       },
                       &out, error, sizeof(error)),
                   Z_OK);
    return out;
}

/* The first row of a table whose name starts with prefix and whose text has room for the edit and no
 * conversion of printf, -1 for none. */
int first_row(const std::vector<Row> &rows, const std::string &prefix) {
    for (size_t i = 0; i < rows.size(); i++)
        if (rows[i].file.rfind(prefix, 0) == 0 && rows[i].text.size() >= 8 &&
            rows[i].text.find('%') == std::string::npos)
            return static_cast<int>(i);
    return -1;
}

void check_data(const char *project) {
    std::vector<std::string> paths;
    ZfsSystem *files = open_game(project, paths);
    const std::vector<Row> rows = export_rows(files, paths);
    std::map<std::string, size_t> tables;
    for (const Row &r : rows)
        tables[r.file]++;
    std::printf("x3: %zu rows in %zu tables\n", rows.size(), tables.size());
    ZTEST_CHECK(rows.size() > 10000);

    /* Unedited: no file and no problem. */
    const Imported same = import_rows(files, rows);
    ZTEST_CHECK_EQ(same.files.size(), 0u);
    ZTEST_CHECK_EQ(same.problems.size(), 0u);
    for (size_t k = 0; k < same.problems.size() && k < 10; k++)
        std::printf("x3: %s %s: %s\n", rows[static_cast<size_t>(same.problems[k].first)].file.c_str(),
                    rows[static_cast<size_t>(same.problems[k].first)].id.c_str(), same.problems[k].second.c_str());
    for (size_t k = 0; k < same.files.size() && k < 10; k++)
        std::printf("x3: rewritten unedited: %s\n", same.files[k].first.c_str());

    /* Edited: a row of each kind of table, and rows the game refuses. */
    std::vector<int> picked;
    for (const char *prefix : {"scenes/", "battles/", "menus/menutext.csv", "database/DBC.csv", "database/njDBcommon",
                               "menus/njDataText", "menus/synopsis", "narration/", "captions/evt/", "captions/mov/",
                               "captions/bat/", "puzzle/Message.csv", "menus.csv", "puzzle.csv"}) {
        const int i = first_row(rows, prefix);
        ZTEST_CHECK(i >= 0);
        if (i >= 0)
            picked.push_back(i);
        else
            std::printf("x3: no row of %s\n", prefix);
    }
    std::vector<Row> edits;
    for (int i : picked) {
        Row r = rows[static_cast<size_t>(i)];
        /* The first row of puzzle.csv is drawn with the sprites of the puzzle game, which have no é. */
        r.text = r.file == "puzzle.csv" ? "Edited!" : "Edited é";
        edits.push_back(r);
    }
    Row unknown = rows[static_cast<size_t>(picked[0])];
    unknown.id += "999";
    Row undrawable = rows[static_cast<size_t>(picked[0])];
    undrawable.text = "a snowman \xe2\x98\x83";
    Row tag = rows[static_cast<size_t>(picked[0])];
    tag.text = "a {tag";
    /* Texts of the puzzle game's sprites: small letters are taken, a letter the sprites lack is not. */
    const std::vector<Row> sprites = {{"puzzle/Message.csv", "Message:906", "", "Comenzar!", ""},
                                      {"puzzle/Message.csv", "Message:906", "", "BOT\xc3\x93N", ""},
                                      {"puzzle.csv", "actor_edit_world_clear", "", "MUNDO, FIN", ""}};
    const Imported sprite_import = import_rows(files, sprites);
    ZTEST_CHECK_EQ(sprite_import.files.size(), 1u);
    ZTEST_CHECK_EQ(sprite_import.problems.size(), 2u);
    for (const auto &p : sprite_import.problems) {
        ZTEST_CHECK(p.first > 0 && p.second.find("sprites") != std::string::npos);
        std::printf("x3: refused: %s: %s\n", sprites[static_cast<size_t>(p.first)].id.c_str(), p.second.c_str());
    }
    std::vector<Row> all = edits;
    all.push_back(unknown);
    all.push_back(undrawable);
    all.push_back(tag);
    const Imported changed = import_rows(files, all);
    ZTEST_CHECK_EQ(changed.problems.size(), 3u);
    for (const auto &p : changed.problems)
        std::printf("x3: refused: %s %s: %s\n", all[static_cast<size_t>(p.first)].file.c_str(),
                    all[static_cast<size_t>(p.first)].id.c_str(), p.second.c_str());
    ZTEST_CHECK_EQ(changed.files.size(), edits.size());

    /* The game's files the import changes, as they were. */
    std::map<std::string, std::string> originals;
    for (const auto &f : changed.files) {
        std::string bytes;
        if (ZfsFile *g = zfs_open(files, f.first.c_str())) {
            bytes.resize(static_cast<size_t>(zfs_size(g)));
            if (!bytes.empty())
                zfs_read(g, 0, &bytes[0], static_cast<int64_t>(bytes.size()));
            zfs_close(g);
        }
        originals[f.first] = bytes;
    }

    /* The files mounted above: the edited rows read back, every other row as before. */
    const std::string pack = "x3_text_forms.zpk";
    ZpkWriter *w = zpk_writer_create(pack.c_str(), ZPK_KIND_OVERRIDE, nullptr, 1);
    for (const auto &f : changed.files)
        zpk_writer_add(w, f.first.c_str(), f.second.data(), f.second.size(), 0, 0);
    ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
    ZTEST_CHECK_EQ(zfs_mount_pack(files, pack.c_str(), 100, nullptr), Z_OK);
    const std::vector<Row> after = export_rows(files, paths);
    ZTEST_CHECK_EQ(after.size(), rows.size());
    std::map<std::string, std::string> edited;
    for (const Row &r : edits)
        edited[r.file + " " + r.id] = r.text;
    size_t same_rows = 0, edited_rows = 0;
    for (size_t i = 0; i < after.size() && i < rows.size(); i++) {
        auto at = edited.find(after[i].file + " " + after[i].id);
        if (at != edited.end())
            edited_rows += after[i].text == at->second;
        else if (after[i].text == rows[i].text && after[i].id == rows[i].id)
            same_rows++;
        else
            std::printf("x3: changed: %s %s\n", after[i].file.c_str(), after[i].id.c_str());
    }
    ZTEST_CHECK_EQ(edited_rows, edits.size());
    ZTEST_CHECK_EQ(same_rows, rows.size() - edits.size());

    /* The edited rows given their game's text again write the game's files byte for byte (the
     * program's tables, which a mod holds as the entries it changes, aside). */
    std::vector<Row> back;
    for (int i : picked)
        back.push_back(rows[static_cast<size_t>(i)]);
    const Imported restored = import_rows(files, back);
    ZTEST_CHECK_EQ(restored.problems.size(), 0u);
    size_t same_files = 0, game_files = 0;
    for (const auto &f : restored.files) {
        if (f.first.rfind("text\\", 0) == 0)
            continue;
        game_files++;
        if (originals[f.first] == f.second)
            same_files++;
        else
            std::printf("x3: not the game's file again: %s\n", f.first.c_str());
    }
    ZTEST_CHECK(game_files > 0);
    ZTEST_CHECK_EQ(same_files, game_files);
    zfs_destroy(files);
    std::remove(pack.c_str());
}

void check_codec() {
    const struct {
        std::string bytes, text;
        bool crlf;
    } cases[] = {
        {"[Shion]Hello.\\n<f>", "[Shion]Hello.\\n<f>", false},
        {"M\xf6"
         "bius caf\xe9",
         "M\xc3\xb6"
         "bius caf\xc3\xa9",
         false},
        {"Erde Kaiser \xa6\xb2", "Erde Kaiser \xce\xa3", false},
        {"<\xa1\xdf><\xa1\xfb><\xa2\xa2><\xa2\xa4>", "<\xc3\x97><\xe2\x97\x8b><\xe2\x96\xa1><\xe2\x96\xb3>", false},
        {"\xa4\xa2\xd7\xa0", "{a4 a2}{d7}{a0}", false},
        {std::string("\x0c\x80\x80\x80Grey", 8), "{0c 80 80 80}Grey", false},
        {"\x19\x02x", "{19 02}x", false},
        {"{braces}", "{{braces}}", false},
        {"one\r\ntwo\nthree", "one\ntwo{0a}three", true},
        {"one\r\ntwo", "one{0d 0a}two", false},
        {"\xa3\xb1 \xad\xb5", "\xef\xbc\x91 \xe2\x85\xa0", false},
    };
    for (const auto &c : cases) {
        const std::string text = x3::decode_text(c.bytes, c.crlf);
        ZTEST_CHECK_STR(text.c_str(), c.text.c_str());
        std::string back, error;
        ZTEST_CHECK(x3::encode_text(text, c.crlf, back, error));
        ZTEST_CHECK(back == c.bytes);
    }
    std::string bytes, error;
    ZTEST_CHECK(!x3::encode_text("\xe2\x98\x83", false, bytes, error));
    ZTEST_CHECK(error.find("U+2603") != std::string::npos);
    /* A broken bar (the byte 0xa6) before a letter reads as one Greek pair of the font. */
    ZTEST_CHECK(!x3::encode_text("\xc2\xa6"
                                 "a",
                                 false, bytes, error));
    ZTEST_CHECK(!x3::encode_text("a } b", false, bytes, error));
    ZTEST_CHECK(!x3::encode_text("{zz}", false, bytes, error));
}

} // namespace

int main() {
    check_codec();
    if (!exists(ZOHAR_X3_DATA_DIR "/main.zpk") || !exists(X3_PROJECT_PACK)) {
        std::printf("skipped: the converted packs of Episode III are not there\n");
        if (ztest_failures)
            ZTEST_END();
        return 77;
    }
    check_data(X3_PROJECT_PACK);
    ZTEST_END();
}
