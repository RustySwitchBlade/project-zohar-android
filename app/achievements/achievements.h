/* RetroAchievements during a game session: signs in with the kept token, loads the set of the disc
 * the data were converted from, checks it once per logic frame and says what happens.
 *
 * Unlocks count in casual mode only: that is what RetroAchievements allows a port. Nothing of this
 * runs while the setting achievements.enabled is off, and the module is not even loaded then.
 *
 * Main thread only, at the program's turn while the game's threads wait. */
#ifndef ZOHAR_APP_ACHIEVEMENTS_H
#define ZOHAR_APP_ACHIEVEMENTS_H

#include "achievement_options.h"
#include "achievement_popup.h"

#include "zohar/zgame.h"

#include <cstdint>
#include <string>
#include <vector>

struct AchievementsRun;

struct AchievementsStart {
    const AchievementOptions *options = nullptr;
    const ZGameModule *game = nullptr;
    std::string variant;   /* the catalog's name of the data (ZGameDataIdentity.variant) */
    std::string program;   /* the program the data belong to (ZGameDataIdentity.program) */
    int disc = 0;          /* the disc the play is on, from 0 */
    std::string dump_path; /* for developers: where the set's definitions are written, "" for nowhere */
    int log = 0;
};

/* The RetroAchievements hash of the disc's set, or "" when no set matches. Matches by catalog
 * variant first, then falls back to the release's program label so uncatalogued versions that keep
 * a supported program (such as undubs of Episodes I, II, or III) still load their set. */
std::string achievements_disc_hash(const ZGameAchievements *game, const std::string &variant,
                                   const std::string &program, int disc);

/* Null while achievements are off, or for a game without them. */
AchievementsRun *achievements_start(const AchievementsStart &start);
void achievements_stop(AchievementsRun *a);
/* Once per turn: checks the set when logic frames went by since the last turn, and hands over the
 * answers of the server. */
void achievements_turn(AchievementsRun *a, uint64_t logic_frames);
/* The indicators that show now, none where their settings are off. */
AchievementIndicators achievements_indicators(const AchievementsRun *a);
/* What to tell the player since the last call. */
std::vector<AchievementPopup> achievements_take_popups(AchievementsRun *a);

#endif
