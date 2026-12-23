/* RetroAchievements disc set matching (achievements.h): exact variant matches take priority, and
 * uncatalogued variants that keep a supported release program (such as undubs of Episodes I, II,
 * or III) fall back to matching by program. */
#include "achievement_options.h"
#include "achievements.h"
#include "ui_strings.h"

#include "zohar/zcfg.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "ztest.h"

#include <filesystem>
#include <string>
#include <vector>

namespace {

const ZGameAchievementDisc kX1Discs[] = {
    {"SLUS-20469", 0, "ec63a5dd23ee76bc5e270d5af5840a2b"},
    {"Undub v1.0b", 0, "ec63a5dd23ee76bc5e270d5af5840a2b"},
};

const ZGameAchievementDisc kX2Discs[] = {
    {"SLUS-20892, SLUS-21133", 0, "1ed66275ae625a901408161803875a19"},
    {"SLUS-20892", 0, "1ed66275ae625a901408161803875a19"},
    {"SLUS-21133", 0, "3fbbc0056dca779ccfcce9941badb1e6"},
};

const ZGameAchievementDisc kX3Discs[] = {
    {"SLUS-21389, SLUS-21417", 0, "717edfb946efc9b078216d0aa8fdf04d"},
    {"SLUS-21389", 0, "717edfb946efc9b078216d0aa8fdf04d"},
    {"SLUS-21417", 0, "74814a149ccbe11243ce74ce792f8e74"},
};

ZGameAchievements make_game(const ZGameAchievementDisc *discs, int count) {
    ZGameAchievements g = {};
    g.discs = discs;
    g.disc_count = count;
    return g;
}

void test_disc_hash_matching() {
    const ZGameAchievements x1 = make_game(kX1Discs, 2);
    const ZGameAchievements x2 = make_game(kX2Discs, 3);
    const ZGameAchievements x3 = make_game(kX3Discs, 3);

    /* Exact catalogued variants keep their exact hashes, including Disc 2 only conversions. */
    ZTEST_CHECK(achievements_disc_hash(&x1, "SLUS-20469", "SLUS-20469", 0) == "ec63a5dd23ee76bc5e270d5af5840a2b");
    ZTEST_CHECK(achievements_disc_hash(&x1, "Undub v1.0b", "SLUS-20469", 0) == "ec63a5dd23ee76bc5e270d5af5840a2b");
    ZTEST_CHECK(achievements_disc_hash(&x2, "SLUS-20892, SLUS-21133", "SLUS-20892", 0) ==
                "1ed66275ae625a901408161803875a19");
    ZTEST_CHECK(achievements_disc_hash(&x2, "SLUS-20892", "SLUS-20892", 0) == "1ed66275ae625a901408161803875a19");
    ZTEST_CHECK(achievements_disc_hash(&x2, "SLUS-21133", "SLUS-20892", 0) == "3fbbc0056dca779ccfcce9941badb1e6");
    ZTEST_CHECK(achievements_disc_hash(&x3, "SLUS-21389, SLUS-21417", "SLUS-21389", 0) ==
                "717edfb946efc9b078216d0aa8fdf04d");
    ZTEST_CHECK(achievements_disc_hash(&x3, "SLUS-21389", "SLUS-21389", 0) == "717edfb946efc9b078216d0aa8fdf04d");
    ZTEST_CHECK(achievements_disc_hash(&x3, "SLUS-21417", "SLUS-21389", 0) == "74814a149ccbe11243ce74ce792f8e74");

    /* Uncatalogued undubs (empty variant) keeping a supported NA program match via program. */
    ZTEST_CHECK(achievements_disc_hash(&x1, "", "SLUS-20469", 0) == "ec63a5dd23ee76bc5e270d5af5840a2b");
    ZTEST_CHECK(achievements_disc_hash(&x2, "", "SLUS-20892", 0) == "1ed66275ae625a901408161803875a19");
    ZTEST_CHECK(achievements_disc_hash(&x3, "", "SLUS-21389", 0) == "717edfb946efc9b078216d0aa8fdf04d");
    ZTEST_CHECK(achievements_disc_hash(&x1, "Undub v2.0", "SLUS-20469", 0) == "ec63a5dd23ee76bc5e270d5af5840a2b");

    /* Releases without a RetroAchievements set still report no match. */
    ZTEST_CHECK(achievements_disc_hash(&x1, "SLPS-29002", "SLPS-29002", 0).empty());
    ZTEST_CHECK(achievements_disc_hash(&x1, "", "SLPS-29002", 0).empty());
    ZTEST_CHECK(achievements_disc_hash(&x2, "SLPS-25368", "SLPS-25368", 0).empty());
    ZTEST_CHECK(achievements_disc_hash(&x2, "", "SLES-82034", 0).empty());
    ZTEST_CHECK(achievements_disc_hash(&x3, "", "SLPS-25640", 0).empty());

    /* Missing identity, null tables or mismatched disc index return empty. */
    ZTEST_CHECK(achievements_disc_hash(&x1, "", "", 0).empty());
    ZTEST_CHECK(achievements_disc_hash(&x1, "", "SLUS-20469", 1).empty());
    ZTEST_CHECK(achievements_disc_hash(nullptr, "SLUS-20469", "SLUS-20469", 0).empty());
    const ZGameAchievements empty_game = make_game(nullptr, 0);
    ZTEST_CHECK(achievements_disc_hash(&empty_game, "SLUS-20469", "SLUS-20469", 0).empty());
}

void test_start_with_undub_program(const std::string &root) {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    zp_set_data_root(root.c_str());

    ui_strings_register();
    ZcfgRegistry *r = zcfg_registry_create();
    AchievementOptions options;
    achievement_register_options(r, &options);
    zcfg_set_bool(options.enabled, true);

    const ZGameAchievements x1_ach = make_game(kX1Discs, 2);
    ZGameModule game = {};
    game.id = "x1";
    game.achievements = &x1_ach;

    const std::string unknown_disc = ui_text("achievements.unknown_disc");
    const int log = zlog_channel("achievements.test");

    /* Japanese release: no set matches, so unknown_disc is shown. */
    {
        AchievementsStart start;
        start.options = &options;
        start.game = &game;
        start.variant = "SLPS-29002";
        start.program = "SLPS-29002";
        start.log = log;
        AchievementsRun *run = achievements_start(start);
        ZTEST_CHECK(run != nullptr);
        const std::vector<AchievementPopup> popups = achievements_take_popups(run);
        ZTEST_CHECK(popups.size() == 1);
        ZTEST_CHECK(popups[0].text == unknown_disc);
        achievements_stop(run);
    }

    /* Uncatalogued NA undub: matches via program and never reports unknown_disc. */
    {
        AchievementsStart start;
        start.options = &options;
        start.game = &game;
        start.variant = "";
        start.program = "SLUS-20469";
        start.log = log;
        AchievementsRun *run = achievements_start(start);
        ZTEST_CHECK(run != nullptr);
        const std::vector<AchievementPopup> popups = achievements_take_popups(run);
        for (const AchievementPopup &popup : popups)
            ZTEST_CHECK(popup.text != unknown_disc);
        achievements_stop(run);
    }

    zcfg_registry_destroy(r);
}

} // namespace

int main(int argc, char **argv) {
    const std::string root = std::string(argc > 1 ? argv[1] : ".") + "/test_achievements_disc_root/";
    test_disc_hash_matching();
    test_start_with_undub_program(root);
    ZTEST_END();
}
