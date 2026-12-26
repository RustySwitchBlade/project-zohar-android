/* The conversion of any game's disc through its converter (zgame.h, app/conversion.h), as the
 * launcher and zconv run it: which game, release, program and disc a disc is, identified by its
 * structure (a known variant of the catalog, an untested variant of the same program, another
 * program of the game's family, a disc of another game or of no game, a broken disc), a stop in
 * the middle and a run that continues it, a second disc converted beside the first, a disc of
 * another program converted over the data of the first, a conversion done again, and what of a
 * game's data is in its folder. The discs are small folders written by the test in the layouts of
 * the three games. */
#include "conversion.h"
#include "../base/services/disc/zd_internal.h"
#include "packed_files.h"
#include "synthetic_iso.h"
#include "x1_convert.h"
#include "x2_convert.h"
#include "x3_convert.h"
#include "x3_effect_twin.h"
#include "zohar/zfs.h"
#include "ztest.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

void write_file(const std::filesystem::path &path, const std::vector<uint8_t> &data) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
}

/* An archive group: its directory piece and one data piece. Episode I stores each name whole,
 * Episode II as a change of the name before it, here always the form that carries the whole
 * name (a count byte of zero, the name, a zero byte). */
struct Group {
    bool whole_names;
    std::vector<uint8_t> directory, data;
    uint32_t next_sector = 1;
    explicit Group(bool whole) : whole_names(whole) { directory.push_back(1); }
    void name(const char *text) {
        if (!whole_names)
            directory.push_back(0);
        directory.insert(directory.end(), text, text + std::strlen(text));
        if (!whole_names)
            directory.push_back(0);
    }
    size_t name_size(const char *text) const { return std::strlen(text) + (whole_names ? 0 : 2); }
    void folder(int up, const char *text) {
        directory.push_back(static_cast<uint8_t>(0x80 | (2 + name_size(text))));
        directory.push_back(static_cast<uint8_t>(up));
        name(text);
    }
    void add(const char *text, const std::vector<uint8_t> &stored) {
        directory.push_back(static_cast<uint8_t>(1 + name_size(text)));
        name(text);
        for (int i = 0; i < 3; i++)
            directory.push_back(static_cast<uint8_t>(next_sector >> (8 * i)));
        for (int i = 0; i < 4; i++)
            directory.push_back(static_cast<uint8_t>(stored.size() >> (8 * i)));
        size_t at = data.size();
        data.resize(at + (stored.size() + 2047) / 2048 * 2048, 0);
        std::memcpy(&data[at], stored.data(), stored.size());
        next_sector += static_cast<uint32_t>((stored.size() + 2047) / 2048);
    }
    void write(const std::filesystem::path &dir, int group) {
        directory.push_back(0);
        directory.resize(2048, 0);
        write_file(dir / ("ARCHIVE." + std::to_string(group) + "0"), directory);
        write_file(dir / ("ARCHIVE." + std::to_string(group) + "1"), data);
    }
};

void boot(const std::filesystem::path &dir, const char *boot_file) {
    std::filesystem::create_directories(dir);
    std::string cnf = std::string("BOOT2 = cdrom0:\\") + boot_file + ";1\r\n";
    write_file(dir / "SYSTEM.CNF", std::vector<uint8_t>(cnf.begin(), cnf.end()));
    write_file(dir / boot_file, synthetic_iso::pattern(4000, 9));
}

/* A disc of Episode I's layout: three groups. With needed, group 0 holds the files the game's
 * code reads on its way to the title screen. */
void episode1_disc(const std::filesystem::path &dir, const char *boot_file, bool needed = true, bool group2 = true) {
    boot(dir, boot_file);
    Group g0(true), g1(true), g2(true);
    g0.add("font1.tex", synthetic_iso::pattern(9000, 1));
    if (needed) {
        g0.add("logo_msi.ipu", synthetic_iso::pattern(300, 21));
        g0.add("namco.ipu", synthetic_iso::pattern(300, 22));
        g0.add("title.jpg", synthetic_iso::pattern(300, 23));
        g0.folder(0, "endou");
        g0.add("cfwin.xtx", synthetic_iso::pattern(300, 24));
        g0.folder(1, "sound");
        g0.folder(0, "sed");
        g0.add("REGIST.SED", synthetic_iso::pattern(300, 25));
        g0.add("REGIST.SWD", synthetic_iso::pattern(300, 26));
        g0.add("REGIST2.SWD", synthetic_iso::pattern(300, 27));
        g0.folder(2, "yajima");
        g0.add("title_obj.xtx", synthetic_iso::pattern(300, 28));
        g0.folder(1, "chr");
    } else {
        g0.folder(0, "chr");
    }
    g0.add("pc01.chr", synthetic_iso::pattern(7000, 2));
    g0.write(dir, 0);
    g1.folder(0, "sce");
    g1.add("ev01.evt", synthetic_iso::pattern(3000, 3));
    g1.write(dir, 1);
    if (group2) {
        g2.folder(0, "snd");
        g2.add("v.vds", synthetic_iso::pattern(5000, 4));
        g2.write(dir, 2);
    }
}

/* A disc of Episode II's layout: the common group, with the files the game's code reads on its way
 * to the title screen, and one story group. */
void episode2_disc(const std::filesystem::path &dir, const char *boot_file, int story_group, uint32_t seed = 0,
                   bool japanese_fonts = false) {
    boot(dir, boot_file);
    Group common(false), story(false);
    common.add("credit.bin", synthetic_iso::pattern(300, 31 + seed));
    common.add(japanese_fonts ? "font0.tex" : "font0.us", synthetic_iso::pattern(6000, 5));
    common.add(japanese_fonts ? "font1.tex" : "font1.us", synthetic_iso::pattern(6000, 32));
    common.folder(0, "sound");
    common.folder(0, "vsf");
    common.add("SYS_SE.prj", synthetic_iso::pattern(300, 33));
    common.add("SYS_SE.vsf", synthetic_iso::pattern(300, 34));
    common.folder(2, "yajima");
    common.add("M-01.adx", synthetic_iso::pattern(300, 35));
    common.add("diskchg.jpg", synthetic_iso::pattern(8000, 6));
    common.add("synopsis.bin", synthetic_iso::pattern(12000, 7));
    common.add("title.bin", synthetic_iso::pattern(300, 36));
    common.add("titlebg2.bin", synthetic_iso::pattern(300, 37));
    common.add("titleobj.xtx", synthetic_iso::pattern(300, 38));
    common.write(dir, 0);
    story.folder(0, "map");
    story.add(story_group == 1 ? "cf7001.bin" : "cf8001.bin", synthetic_iso::pattern(20000, 8 + story_group));
    story.add("story.adx", synthetic_iso::pattern(30000, 10 + story_group));
    story.write(dir, story_group);
}

/* A disc of Episode III's layout: the common group, with the files the game's code reads on its way
 * to the title screen, and one story group. */
void episode3_disc(const std::filesystem::path &dir, const char *boot_file, int story_group, uint32_t seed = 0,
                   bool japanese = false) {
    boot(dir, boot_file);
    Group common(false), story(false);
    common.folder(0, "mnu");
    common.add("credit.bin", synthetic_iso::pattern(300, 41 + seed));
    common.folder(0, japanese ? "jp" : "us");
    common.add("font1.bin", synthetic_iso::pattern(6000, 42));
    common.add("menutext.txd", synthetic_iso::pattern(300, 43));
    common.add("devchk.txd", synthetic_iso::pattern(300, 44));
    common.add("titleobj.xtx", synthetic_iso::pattern(300, 45));
    common.add("title1.png", synthetic_iso::pattern(8000, 46));
    common.folder(2, "snd");
    common.folder(0, "dat");
    common.add("Master.dap", synthetic_iso::pattern(6000, 47));
    common.folder(2, "mov");
    common.add("titlebg1.sfd", synthetic_iso::pattern(12000, 48));
    common.write(dir, 0);
    story.folder(0, "mov");
    story.add(story_group == 1 ? "s000300.sfd" : "s080022.sfd", synthetic_iso::pattern(20000, 50 + story_group));
    story.add("story.adx", synthetic_iso::pattern(30000, 52 + story_group));
    story.write(dir, story_group);
}

const ZGameDiscSpec kX1Discs[] = {{"disc 1", "SLUS_204.69", "SLUS-20469", 59940, nullptr, nullptr, "SLPS-29002"}};
const ZGameDiscSpec kX2Discs[] = {{"disc 1", "SLUS_208.92", "SLUS-20892", 59940, "disc1.zpk", nullptr, "SLPS-25368"},
                                  {"disc 2", "SLUS_211.33", "SLUS-21133", 59940, "disc2.zpk", nullptr, "SLPS-25369"}};
const ZGameDiscSpec kX3Discs[] = {
    {"disc 1", "SLUS_213.89", "SLUS-21389", 59940, "disc1.zpk", "render1.zpk", "SLPS-25640"},
    {"disc 2", "SLUS_214.17", "SLUS-21417", 59940, "disc2.zpk", "render2.zpk", "SLPS-25641"}};

ZGameModule module(const char *id, const ZGameDiscSpec *discs, int count, const ZGameConverter *converter) {
    ZGameModule m = {};
    m.id = id;
    m.label = id;
    m.discs = discs;
    m.disc_count = count;
    m.main_pack = "main.zpk";
    m.converter = converter;
    return m;
}

bool has(const char *text, const char *part) {
    return std::strstr(text, part) != nullptr;
}

} // namespace

int main(int argc, char **argv) {
    std::filesystem::path dir = std::filesystem::path(argc > 1 ? argv[1] : ".") / "test_game_convert_work";
    std::filesystem::remove_all(dir);
    const std::vector<const ZGameConverter *> games = {&x1_game_converter, &x2_game_converter, &x3_game_converter};
    const ZGameModule x1 = module("x1", kX1Discs, 1, &x1_game_converter);
    const ZGameModule x2 = module("x2", kX2Discs, 2, &x2_game_converter);
    const ZGameModule x3 = module("x3", kX3Discs, 2, &x3_game_converter);

    episode1_disc(dir / "x1", "SLUS_204.69");
    episode1_disc(dir / "x1_japan", "SLPS_290.02");           /* another program the code plays */
    episode1_disc(dir / "x1_reloaded", "SLPS_290.05", false); /* a program the code does not play */
    episode1_disc(dir / "x1_no_title", "SLUS_204.69", false);
    episode1_disc(dir / "x1_no_group2", "SLUS_204.69", true, false);
    episode2_disc(dir / "x2_disc1", "SLUS_208.92", 1);
    episode2_disc(dir / "x2_disc2", "SLUS_211.33", 2);
    episode2_disc(dir / "x2_mixed", "SLUS_208.92", 2); /* disc 1's boot program with disc 2's story */
    episode2_disc(dir / "x2_japan_disc1", "SLPS_253.68", 1, 100, true);
    episode2_disc(dir / "x2_japan_disc2", "SLPS_253.69", 2, 100, true);
    episode2_disc(dir / "x2_europe_disc1", "SLES_820.34", 1, 101);
    episode3_disc(dir / "x3_disc1", "SLUS_213.89", 1);
    episode3_disc(dir / "x3_disc2", "SLUS_214.17", 2);
    episode3_disc(dir / "x3_mixed", "SLUS_213.89", 2); /* disc 1's boot program with disc 2's story */
    episode3_disc(dir / "x3_japan_disc1", "SLPS_256.40", 1, 100, true);
    episode3_disc(dir / "x3_japan_disc2", "SLPS_256.41", 2, 100, true);
    episode3_disc(dir / "x3_asia_disc1", "SCAJ_201.79", 1, 101, true);
    episode2_disc(dir / "other_game", "SLUS_999.99", 1);
    write_file(dir / "not_a_disc.iso", synthetic_iso::pattern(5000, 12));

    /* ---- Which game, release, program and disc, by the structure ---- */
    {
        /* The program the code follows, with data the catalog does not name: untested, convertible. */
        DiscMatch m;
        match_disc((dir / "x1").string(), games, m);
        ZTEST_CHECK(m.disc != nullptr);
        ZTEST_CHECK_EQ(m.game, 0);
        ZTEST_CHECK_EQ(m.identity.disc, 0);
        ZTEST_CHECK_STR(m.identity.release, "SLUS-20469");
        ZTEST_CHECK_STR(m.identity.program, "SLUS-20469");
        ZTEST_CHECK(m.identity.supported && m.identity.complete);
        ZTEST_CHECK(m.identity.variant[0] == 0 && has(m.identity.notes, "against SLUS-20469"));
    }
    {
        /* The same disc named by a catalog that holds its hashes: a known variant. */
        int error = 0;
        ZdDisc *disc = zd_open((dir / "x1").string().c_str(), &error);
        x1::DiscIdentity id;
        ZTEST_CHECK_EQ(x1::identify(disc, id), Z_OK);
        const std::string boot = x1::hash_text(id.boot_hash), d0 = x1::hash_text(id.directory_hash[0]),
                          d1 = x1::hash_text(id.directory_hash[1]), d2 = x1::hash_text(id.directory_hash[2]);
        const x1::Variant catalog[] = {
            {"Test variant", "SLUS_204.69", boot.c_str(), {d0.c_str(), d1.c_str(), d2.c_str()}, {0, 0, 0}}};
        ZTEST_CHECK_EQ(x1::identify(disc, id, catalog, 1), Z_OK);
        ZTEST_CHECK(id.complete && id.supported && id.variant == "Test variant" && id.difference.empty());
        zd_close(disc);
        disc = zd_open((dir / "x2_disc2").string().c_str(), &error);
        x2::DiscIdentity id2;
        ZTEST_CHECK_EQ(x2::identify(disc, id2), Z_OK);
        const std::string boot2 = x2::hash_text(id2.boot_hash), c0 = x2::hash_text(id2.directory_hash[0]),
                          c1 = x2::hash_text(id2.directory_hash[1]);
        const x2::Variant catalog2[] = {
            {"Test disc 2", "SLUS_211.33", boot2.c_str(), 2, {c0.c_str(), c1.c_str()}, {0, 0}}};
        ZTEST_CHECK_EQ(x2::identify(disc, id2, catalog2, 1), Z_OK);
        ZTEST_CHECK(id2.complete && id2.supported && id2.variant == "Test disc 2");
        zd_close(disc);
        disc = zd_open((dir / "x3_disc2").string().c_str(), &error);
        x3::DiscIdentity id3;
        ZTEST_CHECK_EQ(x3::identify(disc, id3), Z_OK);
        const std::string boot3 = x3::hash_text(id3.boot_hash), e0 = x3::hash_text(id3.directory_hash[0]),
                          e1 = x3::hash_text(id3.directory_hash[1]);
        const x3::Variant catalog3[] = {
            {"Test x3 disc 2", "SLUS_214.17", boot3.c_str(), 2, {e0.c_str(), e1.c_str()}, {0, 0}}};
        ZTEST_CHECK_EQ(x3::identify(disc, id3, catalog3, 1), Z_OK);
        ZTEST_CHECK(id3.complete && id3.supported && id3.variant == "Test x3 disc 2");
        zd_close(disc);
    }
    {
        /* The Japanese program: recognised, complete and played. */
        DiscMatch m;
        match_disc((dir / "x1_japan").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 0);
        ZTEST_CHECK_STR(m.identity.release, "SLPS-29002");
        ZTEST_CHECK_STR(m.identity.program, "SLPS-29002");
        ZTEST_CHECK(m.identity.complete && m.identity.supported);
    }
    {
        /* Another program of the family: recognised and complete, its own files not checked, not
         * a program the code plays. */
        DiscMatch m;
        match_disc((dir / "x1_reloaded").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 0);
        ZTEST_CHECK_STR(m.identity.program, "SLPS-29005");
        ZTEST_CHECK(m.identity.complete && !m.identity.supported);
    }
    {
        /* Broken discs: a file the code needs is missing, an archive group is missing. */
        DiscMatch m;
        match_disc((dir / "x1_no_title").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 0);
        ZTEST_CHECK(!m.identity.complete && has(m.identity.notes, "data\\title.jpg is missing"));
        DiscMatch g;
        match_disc((dir / "x1_no_group2").string(), games, g);
        ZTEST_CHECK_EQ(g.game, 0);
        ZTEST_CHECK(!g.identity.complete && has(g.identity.notes, "archive group 20 cannot be read"));
    }
    {
        DiscMatch m;
        match_disc((dir / "x2_disc2").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 1);
        ZTEST_CHECK_EQ(m.identity.disc, 1);
        ZTEST_CHECK_STR(m.identity.release, "SLUS-21133");
        ZTEST_CHECK_STR(m.identity.program, "SLUS-20892"); /* the program of the release's first disc */
        ZTEST_CHECK(m.identity.complete && m.identity.supported && m.identity.variant[0] == 0);
    }
    {
        /* The wrong story on a disc is a broken disc. */
        DiscMatch m;
        match_disc((dir / "x2_mixed").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 1);
        ZTEST_CHECK_EQ(m.identity.disc, 0);
        ZTEST_CHECK(!m.identity.complete && has(m.identity.notes, "archive group 20"));
    }
    {
        /* The Japanese program of Episode II: recognised, complete and played. */
        DiscMatch m;
        match_disc((dir / "x2_japan_disc1").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 1);
        ZTEST_CHECK_EQ(m.identity.disc, 0);
        ZTEST_CHECK_STR(m.identity.release, "SLPS-25368");
        ZTEST_CHECK_STR(m.identity.program, "SLPS-25368");
        ZTEST_CHECK(m.identity.complete && m.identity.supported);
        DiscMatch m2;
        match_disc((dir / "x2_japan_disc2").string(), games, m2);
        ZTEST_CHECK_EQ(m2.game, 1);
        ZTEST_CHECK_EQ(m2.identity.disc, 1);
        ZTEST_CHECK_STR(m2.identity.release, "SLPS-25369");
        ZTEST_CHECK_STR(m2.identity.program, "SLPS-25368");
        ZTEST_CHECK(m2.identity.complete && m2.identity.supported);
    }
    {
        /* Another program of Episode II's family: recognised and complete, not played. */
        DiscMatch m;
        match_disc((dir / "x2_europe_disc1").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 1);
        ZTEST_CHECK_EQ(m.identity.disc, 0);
        ZTEST_CHECK_STR(m.identity.program, "SLES-82034");
        ZTEST_CHECK(m.identity.complete && !m.identity.supported);
    }
    {
        DiscMatch m;
        match_disc((dir / "x3_disc2").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 2);
        ZTEST_CHECK_EQ(m.identity.disc, 1);
        ZTEST_CHECK_STR(m.identity.release, "SLUS-21417");
        ZTEST_CHECK_STR(m.identity.program, "SLUS-21389"); /* the program of the release's first disc */
        ZTEST_CHECK(m.identity.complete && m.identity.supported && m.identity.variant[0] == 0);
    }
    {
        /* The wrong story on an Episode III disc is a broken disc. */
        DiscMatch m;
        match_disc((dir / "x3_mixed").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 2);
        ZTEST_CHECK_EQ(m.identity.disc, 0);
        ZTEST_CHECK(!m.identity.complete && has(m.identity.notes, "archive group 20"));
    }
    {
        /* The Japanese discs of Episode III: complete and played by the module's code. */
        DiscMatch m;
        match_disc((dir / "x3_japan_disc1").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 2);
        ZTEST_CHECK_EQ(m.identity.disc, 0);
        ZTEST_CHECK_STR(m.identity.release, "SLPS-25640");
        ZTEST_CHECK_STR(m.identity.program, "SLPS-25640");
        ZTEST_CHECK(m.identity.complete && m.identity.supported);
        DiscMatch m2;
        match_disc((dir / "x3_japan_disc2").string(), games, m2);
        ZTEST_CHECK_EQ(m2.game, 2);
        ZTEST_CHECK_EQ(m2.identity.disc, 1);
        ZTEST_CHECK_STR(m2.identity.release, "SLPS-25641");
        ZTEST_CHECK_STR(m2.identity.program, "SLPS-25640");
        ZTEST_CHECK(m2.identity.complete && m2.identity.supported);
    }
    {
        /* Another program of Episode III's family: recognised and complete, not played. */
        DiscMatch m;
        match_disc((dir / "x3_asia_disc1").string(), games, m);
        ZTEST_CHECK_EQ(m.game, 2);
        ZTEST_CHECK_EQ(m.identity.disc, 0);
        ZTEST_CHECK_STR(m.identity.program, "SCAJ-20179");
        ZTEST_CHECK(m.identity.complete && !m.identity.supported);
    }
    {
        /* A disc of a game the program does not have, and a file that is not a disc. */
        DiscMatch m;
        match_disc((dir / "other_game").string(), games, m);
        ZTEST_CHECK(m.disc != nullptr);
        ZTEST_CHECK_EQ(m.game, -1);
        DiscMatch none;
        match_disc((dir / "not_a_disc.iso").string(), games, none);
        ZTEST_CHECK(none.disc == nullptr);
        ZTEST_CHECK(!none.packed);
        ZTEST_CHECK_EQ(none.game, -1);
        /* A packed file whose image cannot be read, and the first part of a zip that is not complete. */
        write_file(dir / "packed.rar", {'R', 'a', 'r', '!', 0x1A, 7, 1, 0});
        std::vector<uint8_t> start(5000, 7);
        std::copy_n("PK\3\4", 4, start.begin());
        write_file(dir / "packed.zip", start);
        DiscMatch packed, part;
        match_disc((dir / "packed.rar").string(), games, packed);
        ZTEST_CHECK(packed.disc == nullptr && packed.packed && packed.open_error != Z_ERROR_CORRUPT);
        match_disc((dir / "packed.zip").string(), games, part);
        ZTEST_CHECK(part.disc == nullptr && part.packed);
        ZTEST_CHECK_EQ(part.open_error, Z_ERROR_CORRUPT);
    }
    {
        /* Each converter refuses another game's disc, whatever the caller allows. */
        DiscMatch m;
        match_disc((dir / "x1").string(), games, m);
        ZGameConvertJob job = {};
        std::string folder = (dir / "refused").string();
        job.folder = folder.c_str();
        job.skip_checks = true;
        ZTEST_CHECK_EQ(x2_game_converter.convert_disc(m.disc, &job), Z_ERROR_NOT_FOUND);
        job = {};
        job.folder = folder.c_str();
        job.skip_checks = true;
        ZTEST_CHECK_EQ(x3_game_converter.convert_disc(m.disc, &job), Z_ERROR_NOT_FOUND);
        DiscMatch other;
        match_disc((dir / "x2_disc1").string(), games, other);
        job = {};
        job.folder = folder.c_str();
        job.skip_checks = true;
        ZTEST_CHECK_EQ(x1_game_converter.convert_disc(other.disc, &job), Z_ERROR_NOT_FOUND);
        job = {};
        job.folder = folder.c_str();
        job.skip_checks = true;
        ZTEST_CHECK_EQ(x3_game_converter.convert_disc(other.disc, &job), Z_ERROR_NOT_FOUND);
        DiscMatch third;
        match_disc((dir / "x3_disc1").string(), games, third);
        job = {};
        job.folder = folder.c_str();
        job.skip_checks = true;
        ZTEST_CHECK_EQ(x1_game_converter.convert_disc(third.disc, &job), Z_ERROR_NOT_FOUND);
        job = {};
        job.folder = folder.c_str();
        job.skip_checks = true;
        ZTEST_CHECK_EQ(x2_game_converter.convert_disc(third.disc, &job), Z_ERROR_NOT_FOUND);
        ZTEST_CHECK(!std::filesystem::exists(dir / "refused" / "main.zpk"));
    }
    {
        /* A disc that is not complete is not converted, unless the checks are skipped. */
        const std::filesystem::path folder = dir / "data_broken";
        std::filesystem::create_directories(folder);
        DiscMatch m;
        match_disc((dir / "x1_no_title").string(), games, m);
        ConvertControl control;
        ConvertResult result = convert_game_disc(m, &x1_game_converter, folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Incomplete && has(result.detail.c_str(), "title.jpg"));
        ZTEST_CHECK(!std::filesystem::exists(folder / "main.zpk"));
        control.skip_checks = true;
        result = convert_game_disc(m, &x1_game_converter, folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK(game_data_state(&x1, folder.string()).main);
        DiscMatch g;
        match_disc((dir / "x1_no_group2").string(), games, g);
        result = convert_game_disc(g, &x1_game_converter, (dir / "data_broken2").string(), ConvertControl{});
        ZTEST_CHECK(result.outcome == ConvertOutcome::Incomplete);
    }

    /* ---- Episode II: an untested variant, disc 2 first with a stop, then disc 1 ---- */
    const std::filesystem::path x2_folder = dir / "data" / "x2";
    std::filesystem::create_directories(x2_folder);
    {
        GameDataState state = game_data_state(&x2, x2_folder.string());
        ZTEST_CHECK(!state.main && !state.render && !state.any_disc() && !state.can_start() && !state.identified);
        ZTEST_CHECK_EQ(state.discs.size(), 2);
    }
    {
        DiscMatch m;
        match_disc((dir / "x2_disc2").string(), games, m);
        ConvertControl control;

        /* Stopped after a few files: nothing opens, and the next run continues. */
        int files = 0;
        control.progress = [&](const ZGameConvertProgress &p) { files += std::strcmp(p.stage, "convert") == 0; };
        control.stop_requested = [&]() { return files >= 2; };
        ConvertResult result = convert_game_disc(m, &x2_game_converter, x2_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Stopped);
        ZTEST_CHECK(!std::filesystem::exists(x2_folder / "main.zpk") && !std::filesystem::exists(x2_folder / "disc2.zpk"));
        ZTEST_CHECK(!game_data_state(&x2, x2_folder.string()).main);

        control.stop_requested = nullptr;
        std::vector<std::string> stages;
        control.progress = [&](const ZGameConvertProgress &p) {
            if (stages.empty() || stages.back() != p.stage)
                stages.push_back(p.stage);
        };
        result = convert_game_disc(m, &x2_game_converter, x2_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK_EQ(result.files_resumed, 2);
        ZTEST_CHECK_EQ(result.packs.size(), 2); /* the common pack and disc 2's */
        ZTEST_CHECK(result.render_built);
        ZTEST_CHECK((stages == std::vector<std::string>{"convert", "verify", "render"}));

        GameDataState state = game_data_state(&x2, x2_folder.string());
        ZTEST_CHECK(state.main && state.render && state.render_current);
        ZTEST_CHECK(!state.discs[0] && state.discs[1]);
        ZTEST_CHECK(state.can_start() && state.any_disc() && !state.every_disc());
        ZTEST_CHECK(state.identified && !state.unsupported());
        ZTEST_CHECK_STR(state.identity.program, "SLUS-20892");
        ZTEST_CHECK(state.identity.variant[0] == 0); /* untested data */
    }
    {
        /* Disc 1 beside it: the common pack is kept, and the render pack, built from it, stays. */
        DiscMatch m;
        match_disc((dir / "x2_disc1").string(), games, m);
        ZTEST_CHECK_EQ(m.identity.disc, 0);
        ConvertControl control;
        auto render_written = std::filesystem::last_write_time(x2_folder / "render.zpk");
        ConvertResult result = convert_game_disc(m, &x2_game_converter, x2_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK_EQ(result.packs.size(), 1);
        ZTEST_CHECK(result.packs.size() == 1 && std::filesystem::path(result.packs[0]) == x2_folder / "disc1.zpk");
        ZTEST_CHECK(!result.render_built);
        ZTEST_CHECK(std::filesystem::last_write_time(x2_folder / "render.zpk") == render_written);
        GameDataState state = game_data_state(&x2, x2_folder.string());
        ZTEST_CHECK(state.every_disc() && state.can_start());

        /* The same disc again: its packs are there, so they are only checked. */
        result = convert_game_disc(m, &x2_game_converter, x2_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK_EQ(result.packs.size(), 2);
        ZTEST_CHECK_EQ(result.files_written, 0);
        ZTEST_CHECK(!result.render_built);
        ZTEST_CHECK(game_data_state(&x2, x2_folder.string()).can_start());

        /* The files of the two halves of the story are in the packs of their discs. */
        ZfsSystem *fs = zfs_create(1);
        ZTEST_CHECK_EQ(zfs_mount_pack(fs, (x2_folder / "disc1.zpk").string().c_str(), 0, nullptr), Z_OK);
        ZTEST_CHECK_EQ(zfs_mount_pack(fs, (x2_folder / "disc2.zpk").string().c_str(), 0, nullptr), Z_OK);
        zfs_set_disc(fs, 1);
        ZfsFile *f = zfs_open(fs, "map\\cf7001.bin");
        ZTEST_CHECK(f != nullptr);
        zfs_close(f);
        zfs_set_disc(fs, 2);
        f = zfs_open(fs, "map\\cf8001.bin");
        ZTEST_CHECK(f != nullptr);
        zfs_close(f);
        zfs_destroy(fs);
    }
    {
        /* A render pack stopped in its build leaves none, and the game cannot start until it is
         * built again. A render pack of other data is not current. */
        ConvertControl control;
        control.stop_requested = []() { return true; };
        ConvertResult result = build_game_render_pack(&x2_game_converter, x2_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::RenderStopped);
        ZTEST_CHECK(!std::filesystem::exists(x2_folder / "render.zpk"));
        GameDataState state = game_data_state(&x2, x2_folder.string());
        ZTEST_CHECK(state.main && state.every_disc() && !state.render && !state.can_start());
        control.stop_requested = nullptr;
        result = build_game_render_pack(&x2_game_converter, x2_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready && result.render_built);
        ZTEST_CHECK(game_data_state(&x2, x2_folder.string()).can_start());
    }
    {
        /* The Japanese discs of Episode II in a folder of their own: converted and started. */
        const std::filesystem::path folder = dir / "data" / "x2_japan";
        std::filesystem::create_directories(folder);
        DiscMatch m;
        match_disc((dir / "x2_japan_disc1").string(), games, m);
        ConvertResult result = convert_game_disc(m, &x2_game_converter, folder.string(), ConvertControl{});
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        GameDataState state = game_data_state(&x2, folder.string());
        ZTEST_CHECK(state.can_start() && !state.unsupported());
        ZTEST_CHECK_STR(state.identity.program, "SLPS-25368");
    }
    {
        /* A disc of another program over them, in a folder of its own copy: its common pack replaces
         * the other's, the disc packs of the other program go, and the data are not started. */
        const std::filesystem::path folder = dir / "data" / "x2_other_program";
        std::filesystem::copy(x2_folder, folder, std::filesystem::copy_options::recursive);
        DiscMatch m;
        match_disc((dir / "x2_europe_disc1").string(), games, m);
        ConvertResult result = convert_game_disc(m, &x2_game_converter, folder.string(), ConvertControl{});
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK(std::filesystem::exists(folder / "disc1.zpk") && !std::filesystem::exists(folder / "disc2.zpk"));
        GameDataState state = game_data_state(&x2, folder.string());
        ZTEST_CHECK(state.can_start() && state.unsupported());
        ZTEST_CHECK_STR(state.identity.program, "SLES-82034");
    }

    /* ---- Episode III: an untested variant, disc 2 first with a stop, then disc 1 ---- */
    const std::filesystem::path x3_folder = dir / "data" / "x3";
    std::filesystem::create_directories(x3_folder);
    {
        GameDataState state = game_data_state(&x3, x3_folder.string());
        ZTEST_CHECK(!state.main && !state.render && !state.any_disc() && !state.can_start() && !state.identified);
        ZTEST_CHECK_EQ(state.discs.size(), 2);
    }
    {
        DiscMatch m;
        match_disc((dir / "x3_disc2").string(), games, m);
        ConvertControl control;

        /* Stopped after a few files: nothing opens, and the next run continues. */
        int files = 0;
        control.progress = [&](const ZGameConvertProgress &p) { files += std::strcmp(p.stage, "convert") == 0; };
        control.stop_requested = [&]() { return files >= 2; };
        ConvertResult result = convert_game_disc(m, &x3_game_converter, x3_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Stopped);
        ZTEST_CHECK(!std::filesystem::exists(x3_folder / "main.zpk") && !std::filesystem::exists(x3_folder / "disc2.zpk"));
        ZTEST_CHECK(!game_data_state(&x3, x3_folder.string()).main);

        control.stop_requested = nullptr;
        std::vector<std::string> stages;
        control.progress = [&](const ZGameConvertProgress &p) {
            if (stages.empty() || stages.back() != p.stage)
                stages.push_back(p.stage);
        };
        result = convert_game_disc(m, &x3_game_converter, x3_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK_EQ(result.files_resumed, 2);
        ZTEST_CHECK_EQ(result.packs.size(), 2); /* the common pack and disc 2's */
        ZTEST_CHECK(result.render_built);
        ZTEST_CHECK((stages == std::vector<std::string>{"convert", "verify", "render"}));
        ZTEST_CHECK(std::filesystem::exists(x3_folder / "render.zpk") &&
                    std::filesystem::exists(x3_folder / "render2.zpk") &&
                    !std::filesystem::exists(x3_folder / "render1.zpk"));

        GameDataState state = game_data_state(&x3, x3_folder.string());
        ZTEST_CHECK(state.main && state.render && state.render_current);
        ZTEST_CHECK(!state.discs[0] && state.discs[1]);
        ZTEST_CHECK(state.can_start() && state.any_disc() && !state.every_disc());
        ZTEST_CHECK(state.identified && !state.unsupported());
        ZTEST_CHECK_STR(state.identity.program, "SLUS-21389");
        ZTEST_CHECK(state.identity.variant[0] == 0); /* untested data */
    }
    {
        /* Disc 1 beside it: the common pack and its render pack stay, and disc 1's render pack is built. */
        DiscMatch m;
        match_disc((dir / "x3_disc1").string(), games, m);
        ZTEST_CHECK_EQ(m.identity.disc, 0);
        ConvertControl control;
        auto render_written = std::filesystem::last_write_time(x3_folder / "render.zpk");
        auto render2_written = std::filesystem::last_write_time(x3_folder / "render2.zpk");
        ConvertResult result = convert_game_disc(m, &x3_game_converter, x3_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK_EQ(result.packs.size(), 1);
        ZTEST_CHECK(result.packs.size() == 1 && std::filesystem::path(result.packs[0]) == x3_folder / "disc1.zpk");
        ZTEST_CHECK(result.render_built);
        ZTEST_CHECK(std::filesystem::exists(x3_folder / "render1.zpk"));
        ZTEST_CHECK(std::filesystem::last_write_time(x3_folder / "render.zpk") == render_written);
        ZTEST_CHECK(std::filesystem::last_write_time(x3_folder / "render2.zpk") == render2_written);
        GameDataState state = game_data_state(&x3, x3_folder.string());
        ZTEST_CHECK(state.every_disc() && state.can_start());

        /* The same disc again: its packs are there, so they are only checked, and every render pack stays. */
        result = convert_game_disc(m, &x3_game_converter, x3_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK_EQ(result.packs.size(), 2);
        ZTEST_CHECK_EQ(result.files_written, 0);
        ZTEST_CHECK(!result.render_built);
        ZTEST_CHECK(game_data_state(&x3, x3_folder.string()).can_start());

        /* Stopped while the data are checked: the next run writes nothing again, and needs no room for it. */
        const std::filesystem::path stopped = dir / "data" / "x3_stopped_check";
        std::filesystem::create_directories(stopped);
        bool checking = false;
        control.progress = [&](const ZGameConvertProgress &p) {
            checking = checking || !std::strcmp(p.stage, "verify");
        };
        control.stop_requested = [&]() { return checking; };
        result = convert_game_disc(m, &x3_game_converter, stopped.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::RenderStopped);
        ZTEST_CHECK(result.files_written > 0);
        control = {};
        control.test_free_bytes = 100000;
        result = convert_game_disc(m, &x3_game_converter, stopped.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK_EQ(result.files_written, 0);
        ZTEST_CHECK_EQ(result.packs.size(), 2);
        ZTEST_CHECK(result.render_built && game_data_state(&x3, stopped.string()).can_start());

        /* The files of the two halves of the story are in the packs of their discs. */
        ZfsSystem *fs = zfs_create(1);
        ZTEST_CHECK_EQ(zfs_mount_pack(fs, (x3_folder / "disc1.zpk").string().c_str(), 0, nullptr), Z_OK);
        ZTEST_CHECK_EQ(zfs_mount_pack(fs, (x3_folder / "disc2.zpk").string().c_str(), 0, nullptr), Z_OK);
        zfs_set_disc(fs, 1);
        ZfsFile *f = zfs_open(fs, "mov\\s000300.sfd");
        ZTEST_CHECK(f != nullptr);
        zfs_close(f);
        zfs_set_disc(fs, 2);
        f = zfs_open(fs, "mov\\s080022.sfd");
        ZTEST_CHECK(f != nullptr);
        zfs_close(f);
        zfs_destroy(fs);
    }
    {
        /* A render pack stopped in its build leaves none, and the game cannot start until it is
         * built again. */
        ConvertControl control;
        control.stop_requested = []() { return true; };
        ConvertResult result = build_game_render_pack(&x3_game_converter, x3_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::RenderStopped);
        ZTEST_CHECK(!std::filesystem::exists(x3_folder / "render.zpk"));
        GameDataState state = game_data_state(&x3, x3_folder.string());
        ZTEST_CHECK(state.main && state.every_disc() && !state.render && !state.can_start());
        control.stop_requested = nullptr;
        result = build_game_render_pack(&x3_game_converter, x3_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready && result.render_built);
        ZTEST_CHECK(game_data_state(&x3, x3_folder.string()).can_start());
    }
    {
        /* A disc of another program over them, in a folder of its own copy: its common pack replaces
         * the other's, the disc packs of the other program go, and the data are not started. */
        const std::filesystem::path folder = dir / "data" / "x3_other_program";
        std::filesystem::copy(x3_folder, folder, std::filesystem::copy_options::recursive);
        DiscMatch m;
        match_disc((dir / "x3_asia_disc1").string(), games, m);
        ConvertResult result = convert_game_disc(m, &x3_game_converter, folder.string(), ConvertControl{});
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK(std::filesystem::exists(folder / "disc1.zpk") && !std::filesystem::exists(folder / "disc2.zpk"));
        GameDataState state = game_data_state(&x3, folder.string());
        ZTEST_CHECK(state.can_start() && state.unsupported());
        ZTEST_CHECK_STR(state.identity.program, "SCAJ-20179");
    }

    /* ---- Episode III from a packed file: damaged and stopped, continued, then a good copy ---- */
    {
        const std::vector<uint8_t> image = packed_files::two_layer_image(dir / "x3_disc2", '2');
        const std::vector<packed_files::Item> files = {{"Disc 2.iso", image}};
        const std::vector<uint8_t> good = packed_files::make_7z(files, {0x21}, {0}, packed_files::plain_lzma2(files));
        std::vector<uint8_t> bad = good;
        /* A byte of font1.bin in the common pack: nothing but the checksum of the whole image shows it. */
        const size_t at = 22 * 2048 + 100;
        bad[32 + at + 3 * (at / 5000 + 1)] ^= 1; /* behind the 7z's own header and those of the plain chunks */
        zd::PackedSizes sizes;
        sizes.ahead = 24 << 10;
        sizes.back = 6 << 10;
        sizes.piece = 4 << 10;
        sizes.start = 17 * 2048;
        sizes.keep = 8 << 10;
        zd::packed_sizes(sizes);
        const std::filesystem::path folder = dir / "data" / "x3_packed", packed = dir / "x3.7z";
        std::filesystem::create_directories(folder);
        const auto left = [&]() {
            size_t count = 0;
            for (const auto &item : std::filesystem::directory_iterator(folder))
                count += item.is_regular_file();
            return count;
        };
        int files_seen = 0, stop_at = 0;
        ConvertControl control;
        control.progress = [&](const ZGameConvertProgress &p) {
            files_seen += std::strcmp(p.stage, "convert") == 0;
            if (p.files_done + 1 >= p.files_total && stop_at == 0)
                stop_at = files_seen;
        };
        control.stop_requested = [&]() { return stop_at != 0 && files_seen >= stop_at; };
        const std::vector<std::string> expected = packed_files::pack_entries(x3_folder / "main.zpk");
        /* Begun with the damaged copy, or with the good one, and continued with a copy that is not damaged: only
         * the same file is continued. */
        for (const bool same : {false, true}) {
            write_file(packed, same ? good : bad);
            files_seen = stop_at = 0;
            {
                DiscMatch m;
                match_disc(packed.string(), games, m);
                ZTEST_CHECK(convert_game_disc(m, &x3_game_converter, folder.string(), control).outcome ==
                            ConvertOutcome::Stopped);
                ZTEST_CHECK(left() > 0);
            }
            if (!same)
                write_file(packed, good);
            DiscMatch m;
            match_disc(packed.string(), games, m);
            const ConvertResult result = convert_game_disc(m, &x3_game_converter, folder.string(), ConvertControl{});
            ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
            ZTEST_CHECK_EQ(result.files_resumed > 0, same);
            ZTEST_CHECK(packed_files::pack_entries(folder / "main.zpk") == expected);
            std::filesystem::remove_all(folder);
            std::filesystem::create_directories(folder);
        }
        {
            /* A damaged disc of another program over finished data: they stay as they were. A good one that is stopped
             * leaves them too, and what it left goes when the first disc is converted again. */
            const std::vector<uint8_t> asia = packed_files::two_layer_image(dir / "x3_asia_disc1", '1');
            const std::vector<packed_files::Item> asia_files = {{"Disc 1.iso", asia}};
            const std::vector<uint8_t> asia_good =
                packed_files::make_7z(asia_files, {0x21}, {0}, packed_files::plain_lzma2(asia_files));
            std::vector<uint8_t> asia_bad = asia_good;
            asia_bad[32 + at + 3 * (at / 5000 + 1)] ^= 1;
            std::filesystem::copy(x3_folder, folder, std::filesystem::copy_options::recursive);
            const size_t before = left();
            const std::vector<std::string> disc1 = packed_files::pack_entries(folder / "disc1.zpk");
            for (const bool damaged : {true, false}) {
                write_file(packed, damaged ? asia_bad : asia_good);
                files_seen = stop_at = 0;
                DiscMatch m;
                match_disc(packed.string(), games, m);
                ZTEST_CHECK(m.disc != nullptr && m.game == 2);
                const ConvertResult result =
                    convert_game_disc(m, &x3_game_converter, folder.string(), damaged ? ConvertControl{} : control);
                ZTEST_CHECK(result.outcome == (damaged ? ConvertOutcome::Damaged : ConvertOutcome::Stopped));
                ZTEST_CHECK(packed_files::pack_entries(folder / "disc1.zpk") == disc1);
                ZTEST_CHECK(game_data_state(&x3, folder.string()).can_start());
                ZTEST_CHECK_EQ(left() > before, !damaged);
            }
            DiscMatch m;
            match_disc((dir / "x3_disc1").string(), games, m);
            ZTEST_CHECK(convert_game_disc(m, &x3_game_converter, folder.string(), ConvertControl{}).outcome ==
                        ConvertOutcome::Ready);
            ZTEST_CHECK_EQ(left(), before);
            std::filesystem::remove_all(folder);
            std::filesystem::create_directories(folder);
        }
        write_file(packed, bad);
        files_seen = stop_at = 0;
        {
            /* Stopped at the last file of the story: neither pack has its name yet. */
            DiscMatch m;
            match_disc(packed.string(), games, m);
            ZTEST_CHECK(m.disc != nullptr && m.game == 2);
            const ConvertResult result = convert_game_disc(m, &x3_game_converter, folder.string(), control);
            ZTEST_CHECK(result.outcome == ConvertOutcome::Stopped);
            ZTEST_CHECK(!std::filesystem::exists(folder / "main.zpk") && left() > 0);
        }
        {
            /* Continued to the end, where the checksum is wrong: nothing is left of it. */
            DiscMatch m;
            match_disc(packed.string(), games, m);
            const ConvertResult result = convert_game_disc(m, &x3_game_converter, folder.string(), ConvertControl{});
            ZTEST_CHECK(result.outcome == ConvertOutcome::Damaged);
            ZTEST_CHECK_EQ(left(), 0);
        }
        write_file(packed, good);
        {
            /* A quick look says which disc it is, and nothing of what it cannot know. When not even the name of the
             * boot program lies in what it reads, the disc is opened the long way. */
            zd::PackedSizes quick = sizes;
            for (const size_t sectors : {60u, 30u}) {
                quick.quick = sectors * 2048;
                zd::packed_sizes(quick);
                DiscMatch m;
                match_disc(packed.string(), games, m, true);
                ZTEST_CHECK(m.disc != nullptr && m.game == 2 && m.identity.disc == 1 && m.identity.supported);
                ZTEST_CHECK_EQ(m.partial, sectors == 60);
                ZTEST_CHECK_EQ(m.identity.complete, sectors != 60);
            }
            zd::packed_sizes(sizes);
        }
        {
            DiscMatch m;
            match_disc(packed.string(), games, m);
            ZTEST_CHECK(m.identity.complete && !m.partial);
            const ConvertResult result = convert_game_disc(m, &x3_game_converter, folder.string(), ConvertControl{});
            ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
            ZTEST_CHECK_EQ(result.packs.size(), 2);
            ZTEST_CHECK_EQ(result.files_resumed, 0);
            ZTEST_CHECK(expected.size() > 5 && packed_files::pack_entries(folder / "main.zpk") == expected);
            ZTEST_CHECK(packed_files::pack_entries(folder / "disc2.zpk") ==
                        packed_files::pack_entries(x3_folder / "disc2.zpk"));
        }
        zd::packed_sizes({});
    }

    /* ---- Episode I: one disc, stopped and continued ---- */
    const std::filesystem::path x1_folder = dir / "data" / "x1";
    std::filesystem::create_directories(x1_folder);
    {
        DiscMatch m;
        match_disc((dir / "x1").string(), games, m);
        ConvertControl control;
        int files = 0;
        control.progress = [&](const ZGameConvertProgress &p) { files += std::strcmp(p.stage, "convert") == 0; };
        control.stop_requested = [&]() { return files >= 3; };
        ConvertResult result = convert_game_disc(m, &x1_game_converter, x1_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Stopped);
        ZTEST_CHECK(!game_data_state(&x1, x1_folder.string()).main);
        control.stop_requested = nullptr;
        result = convert_game_disc(m, &x1_game_converter, x1_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK_EQ(result.files_resumed, 3);
        ZTEST_CHECK_EQ(result.packs.size(), 1);
        ZTEST_CHECK(result.render_built);
        GameDataState state = game_data_state(&x1, x1_folder.string());
        ZTEST_CHECK(state.main && state.render_current && state.every_disc() && state.can_start());
        ZTEST_CHECK_EQ(state.entries, 13); /* twelve files and the manifest */
        ZTEST_CHECK(state.identified && !state.unsupported());
        ZTEST_CHECK_STR(state.identity.program, "SLUS-20469");

        /* Data whose check was stopped are checked before the graphics are built, and not kept when they are damaged.
         */
        const std::filesystem::path stopped = dir / "data" / "x1_stopped_check";
        std::filesystem::create_directories(stopped);
        bool checking = false;
        ConvertControl stop;
        stop.progress = [&](const ZGameConvertProgress &p) { checking = checking || !std::strcmp(p.stage, "verify"); };
        stop.stop_requested = [&]() { return checking; };
        ZTEST_CHECK(convert_game_disc(m, &x1_game_converter, stopped.string(), stop).outcome ==
                    ConvertOutcome::RenderStopped);
        for (const bool damaged : {false, true}) {
            if (damaged) {
                std::filesystem::remove(stopped / "render.zpk");
                std::fstream pack(stopped / "main.zpk", std::ios::binary | std::ios::in | std::ios::out);
                pack.seekp(200);
                pack.write("damaged!", 8);
            }
            checking = false;
            stop.stop_requested = nullptr;
            result = build_game_render_pack(&x1_game_converter, stopped.string(), stop);
            ZTEST_CHECK(checking);
            ZTEST_CHECK(result.outcome == (damaged ? ConvertOutcome::NotVerified : ConvertOutcome::Ready));
            ZTEST_CHECK_EQ(std::filesystem::exists(stopped / "main.zpk"), !damaged);
        }

        /* Converted again: the main pack is written anew with the same identity, so the render
         * pack stays current. */
        result = convert_game_disc(m, &x1_game_converter, x1_folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        ZTEST_CHECK(!result.render_built);
    }
    {
        /* The Japanese disc in a folder of its own: converted and started. */
        const std::filesystem::path folder = dir / "data" / "x1_japan";
        std::filesystem::create_directories(folder);
        DiscMatch m;
        match_disc((dir / "x1_japan").string(), games, m);
        ConvertResult result = convert_game_disc(m, &x1_game_converter, folder.string(), ConvertControl{});
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        GameDataState state = game_data_state(&x1, folder.string());
        ZTEST_CHECK(state.can_start() && !state.unsupported());
        ZTEST_CHECK_STR(state.identity.program, "SLPS-29002");
    }
    {
        /* Another program's disc in a folder of its own: converted, and not started. */
        const std::filesystem::path folder = dir / "data" / "x1_reloaded";
        std::filesystem::create_directories(folder);
        DiscMatch m;
        match_disc((dir / "x1_reloaded").string(), games, m);
        ConvertResult result = convert_game_disc(m, &x1_game_converter, folder.string(), ConvertControl{});
        ZTEST_CHECK(result.outcome == ConvertOutcome::Ready);
        GameDataState state = game_data_state(&x1, folder.string());
        ZTEST_CHECK(state.can_start() && state.unsupported());
        ZTEST_CHECK_STR(state.identity.program, "SLPS-29005");
    }
    {
        /* Episode I's render pack in Episode II's or Episode III's folder was built from other data. */
        std::filesystem::copy_file(x1_folder / "render.zpk", x2_folder / "render.zpk",
                                   std::filesystem::copy_options::overwrite_existing);
        GameDataState state = game_data_state(&x2, x2_folder.string());
        ZTEST_CHECK(state.render && !state.render_current && !state.can_start());
        std::filesystem::copy_file(x1_folder / "render.zpk", x3_folder / "render.zpk",
                                   std::filesystem::copy_options::overwrite_existing);
        state = game_data_state(&x3, x3_folder.string());
        ZTEST_CHECK(state.render && !state.render_current && !state.can_start());
    }

    {
        /* Too little room on the drive: nothing is written. */
        const std::filesystem::path folder = dir / "data" / "x1_no_room";
        DiscMatch m;
        match_disc((dir / "x1_japan").string(), games, m);
        ConvertControl control;
        control.test_free_bytes = 1000;
        ConvertResult result = convert_game_disc(m, &x1_game_converter, folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::NoSpace);
        ZTEST_CHECK(result.bytes_needed > 1000 && result.bytes_free == 1000);
        ZTEST_CHECK(!std::filesystem::exists(folder / "main.zpk") && !std::filesystem::exists(folder / "main.zpk.part"));
    }

    /* ---- The room a conversion still needs ---- */
    for (const bool third : {false, true}) {
        /* Disc 2 stopped in its own pack: that counts for disc 2. Disc 1 is spared the common pack alone. */
        const ZGameConverter *game = third ? &x3_game_converter : &x2_game_converter;
        const std::string name = third ? "x3" : "x2";
        const std::filesystem::path folder = dir / "data" / (name + "_room");
        std::filesystem::create_directories(folder);
        DiscMatch one, two;
        match_disc((dir / (name + "_disc1")).string(), games, one);
        match_disc((dir / (name + "_disc2")).string(), games, two);
        ZTEST_CHECK(one.disc && two.disc);
        ZTEST_CHECK_EQ(game->bytes_done(two.disc, folder.string().c_str()), 0);
        write_file(folder / "main.zpk.part", std::vector<uint8_t>(500));
        write_file(folder / "disc2.zpk.part", std::vector<uint8_t>(70));
        write_file(folder / "other.part", std::vector<uint8_t>(9000));
        ZTEST_CHECK_EQ(game->bytes_done(one.disc, folder.string().c_str()), 500);
        ZTEST_CHECK_EQ(game->bytes_done(two.disc, folder.string().c_str()), 570);
        std::filesystem::remove(folder / "main.zpk.part");
        std::filesystem::copy_file((third ? x3_folder : x2_folder) / "main.zpk", folder / "main.zpk");
        const uint64_t common = std::filesystem::file_size(folder / "main.zpk");
        ZTEST_CHECK_EQ(game->bytes_done(one.disc, folder.string().c_str()), common);
        ZTEST_CHECK_EQ(game->bytes_done(two.disc, folder.string().c_str()), common + 70);
        /* A common pack of other data is written again, beside the old one. */
        std::filesystem::copy_file(x1_folder / "main.zpk", folder / "main.zpk",
                                   std::filesystem::copy_options::overwrite_existing);
        ZTEST_CHECK_EQ(game->bytes_done(one.disc, folder.string().c_str()), 0);
        ConvertControl control;
        control.test_free_bytes = 0;
        ConvertResult result = convert_game_disc(one, game, folder.string(), control);
        ZTEST_CHECK(result.outcome == ConvertOutcome::NoSpace);
    }

    /* ---- The check of a written pack ---- */
    {
        ConvertControl control;
        std::string error;
        ZTEST_CHECK_EQ(verify_pack((x2_folder / "disc1.zpk").string(), control, error), Z_OK);
        ZTEST_CHECK_EQ(verify_pack((x3_folder / "disc1.zpk").string(), control, error), Z_OK);
        /* Episode III disc render packs carry a .twins1/.twins2 marker entry: both the fixed
         * entry_count (including the marker) and existing packs built before the fix must verify. */
        {
            const uint8_t id[16] = {3};
            const std::string legacy_render = (dir / "legacy_render1.zpk").string();
            ZpkWriter *w = zpk_writer_create(legacy_render.c_str(), ZPK_KIND_RENDER, id, 0);
            ZTEST_CHECK(w != nullptr);
            if (w) {
                const char payload[] = "twin";
                const char manifest[] = "entry_count = 1\n";
                ZTEST_CHECK_EQ(zpk_writer_add(w, "a", payload, 4, 1, 0), Z_OK);
                ZTEST_CHECK_EQ(zpk_writer_add(w, ".manifest", manifest, sizeof(manifest) - 1, 0, 0), Z_OK);
                ZTEST_CHECK_EQ(zpk_writer_add(w, ".twins1", "", 0, 1, 0), Z_OK);
                ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
            }
            ZTEST_CHECK_EQ(verify_pack(legacy_render, control, error), Z_OK);

            const std::string fixed_render = (dir / "fixed_render1.zpk").string();
            w = zpk_writer_create(fixed_render.c_str(), ZPK_KIND_RENDER, id, 0);
            ZTEST_CHECK(w != nullptr);
            if (w) {
                const char payload[] = "twin";
                const char manifest[] = "entry_count = 2\n";
                ZTEST_CHECK_EQ(zpk_writer_add(w, "a", payload, 4, 1, 0), Z_OK);
                ZTEST_CHECK_EQ(zpk_writer_add(w, ".manifest", manifest, sizeof(manifest) - 1, 0, 0), Z_OK);
                ZTEST_CHECK_EQ(zpk_writer_add(w, ".twins1", "", 0, 1, 0), Z_OK);
                ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
            }
            ZTEST_CHECK_EQ(verify_pack(fixed_render, control, error), Z_OK);

            const std::string bad_render = (dir / "bad_render.zpk").string();
            w = zpk_writer_create(bad_render.c_str(), ZPK_KIND_RENDER, id, 0);
            ZTEST_CHECK(w != nullptr);
            if (w) {
                const char payload[] = "twin";
                const char manifest[] = "entry_count = 1\n";
                ZTEST_CHECK_EQ(zpk_writer_add(w, "a", payload, 4, 0, 0), Z_OK);
                ZTEST_CHECK_EQ(zpk_writer_add(w, "b", payload, 4, 0, 0), Z_OK);
                ZTEST_CHECK_EQ(zpk_writer_add(w, ".manifest", manifest, sizeof(manifest) - 1, 0, 0), Z_OK);
                ZTEST_CHECK_EQ(zpk_writer_finish(w), Z_OK);
            }
            ZTEST_CHECK(verify_pack(bad_render, control, error) != Z_OK);
        }
        std::ifstream in(x2_folder / "disc1.zpk", std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        for (size_t i = 300; i < 340 && i < bytes.size(); i++)
            bytes[i] ^= 0xFF;
        write_file(dir / "damaged.zpk", bytes);
        ZTEST_CHECK(verify_pack((dir / "damaged.zpk").string(), control, error) != Z_OK);
        ZTEST_CHECK(!error.empty());
    }

    /* ---- Episode III common and nested map effect packages (ef\esp\<lang>\*, efNNNN.esp) ---- */
    {
        ZTEST_CHECK(x3::is_common_effect_package("ef\\esp\\us\\cfdef.esp"));
        ZTEST_CHECK(x3::is_common_effect_package("ef\\esp\\us\\default.esp"));
        ZTEST_CHECK(x3::is_common_effect_package("ef\\esp\\jp\\cfdef.esp"));
        ZTEST_CHECK(x3::is_common_effect_package("ef\\esp\\jp\\default.esp"));
        ZTEST_CHECK(x3::is_common_effect_package("ef\\esp\\default.esp"));
        ZTEST_CHECK(x3::is_common_effect_package("ef\\esp\\cfdef.esp"));
        ZTEST_CHECK(!x3::is_common_effect_package("ef\\esp\\ce301.esp"));
        ZTEST_CHECK(!x3::is_common_effect_package("ef\\map\\us\\ef1010.esp"));
        ZTEST_CHECK(!x3::is_common_effect_package("ef\\esp\\us\\sub\\cfdef.esp"));

        ZTEST_CHECK(x3::is_nested_effect_package("ef\\map\\us\\ef1010.esp"));
        ZTEST_CHECK(x3::is_nested_effect_package("ef\\map\\ef8680.esp"));
        ZTEST_CHECK(!x3::is_nested_effect_package("ef\\esp\\default.esp"));
        ZTEST_CHECK(!x3::is_nested_effect_package("ef\\esp\\ce301.esp"));
        ZTEST_CHECK(!x3::is_nested_effect_package("ef\\esd\\us\\ce001_999.esd"));

        auto put16 = [](std::vector<uint8_t> &b, size_t at, uint16_t v) {
            b[at] = static_cast<uint8_t>(v);
            b[at + 1] = static_cast<uint8_t>(v >> 8);
        };
        auto put32 = [](std::vector<uint8_t> &b, size_t at, uint32_t v) {
            for (int i = 0; i < 4; i++)
                b[at + i] = static_cast<uint8_t>(v >> (8 * i));
        };
        auto chunk_header = [&](uint32_t byte_size, uint32_t data_size, uint16_t kind, uint16_t id, uint16_t w,
                                uint16_t h, uint16_t bits, const char *name) {
            std::vector<uint8_t> hdr(0x40, 0);
            put32(hdr, 0, byte_size);
            put32(hdr, 4, data_size);
            put16(hdr, 8, kind);
            put16(hdr, 10, id);
            put16(hdr, 12, w);
            put16(hdr, 14, h);
            put16(hdr, 16, bits);
            std::memcpy(hdr.data() + 0x14, name, std::min<size_t>(std::strlen(name), 0x40 - 0x14 - 1));
            return hdr;
        };
        auto append = [](std::vector<uint8_t> &dst, const std::vector<uint8_t> &src) {
            dst.insert(dst.end(), src.begin(), src.end());
        };

        /* Build one inner effect file (16x16 4-bit image + 4-bit palette) wrapped in a kind-10 chunk. */
        std::vector<uint8_t> inner;
        const uint32_t img_bytes = 0x40 + 128; /* 16*16*4/8 = 128 */
        const uint32_t pal_bytes = 0x40 + 64;  /* 8*2*4 = 64 */
        const uint32_t inner_size = 0x40 + img_bytes + pal_bytes + 0x40;
        append(inner, chunk_header(inner_size, 0, 1, 0, 0, 0, 0, "ce001_999.esd"));
        std::vector<uint8_t> img = chunk_header(img_bytes, 128, 4, 1, 16, 16, 4, "label.bmp");
        img.resize(img_bytes, 0x11);
        append(inner, img);
        std::vector<uint8_t> pal = chunk_header(pal_bytes, 64, 3, 2, 8, 2, 4, "label.clt");
        pal.resize(pal_bytes, 0x80);
        append(inner, pal);
        append(inner, chunk_header(0, 0, 0, 0, 0, 0, 0, ""));

        std::vector<uint8_t> outer;
        const uint32_t outer_size = 0x40 + (0x40 + inner_size) + 0x40;
        append(outer, chunk_header(outer_size, 0, 1, 0, 0, 0, 0, "ef1010.esp"));
        append(outer, chunk_header(0x40 + inner_size, inner_size, 10, 1, 0, 0, 0, "ce001_999.esd"));
        append(outer, inner);
        append(outer, chunk_header(0, 0, 0, 0, 0, 0, 0, ""));

        std::vector<std::pair<size_t, size_t>> parts;
        x3::nested_effect_parts(outer.data(), outer.size(), parts);
        ZTEST_CHECK_EQ(parts.size(), 1u);
        ZTEST_CHECK_EQ(parts[0].first, 0x80u);
        ZTEST_CHECK_EQ(parts[0].second, inner_size);

        const std::filesystem::path nested_dir = dir / "x3_nested_effect";
        std::filesystem::create_directories(nested_dir);
        const std::string main_pack = (nested_dir / "main.zpk").string();
        const uint8_t id[16] = {1, 2, 3, 4};
        ZpkWriter *writer = zpk_writer_create(main_pack.c_str(), ZPK_KIND_MAIN, id, 1);
        ZTEST_CHECK(writer != nullptr);
        ZTEST_CHECK_EQ(zpk_writer_add(writer, "ef\\map\\us\\ef1010.esp", outer.data(), outer.size(), 0, 0), Z_OK);
        ZTEST_CHECK_EQ(zpk_writer_finish(writer), Z_OK);

        x3::ConvertOptions opts;
        opts.output_dir = nested_dir.string();
        x3::RenderPackReport rpt;
        ZTEST_CHECK_EQ(x3::build_render_pack(main_pack, opts, rpt), Z_OK);
        ZTEST_CHECK_EQ(rpt.effect_twins, 1u);
        ZTEST_CHECK_EQ(rpt.effect_pictures, 1u);

        int open_err = 0;
        ZpkPack *render = zpk_open((nested_dir / "render.zpk").string().c_str(), &open_err);
        ZTEST_CHECK(render != nullptr);
        const std::string lookup = "twin:" + zgc::effect_lookup_name(zgc::effect_lookup_key(inner.data(), inner.size()));
        ZTEST_CHECK(zpk_find(render, lookup.c_str(), 0) >= 0);
        ZTEST_CHECK(zpk_find(render, "twin:ef\\map\\us\\ef1010.esp#0", 0) >= 0);
        zpk_close(render);
    }

    ZTEST_END();
}
