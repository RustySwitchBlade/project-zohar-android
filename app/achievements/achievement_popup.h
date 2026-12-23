/* The popups of the achievements over the game, up to three at once, and their sounds. The overlay
 * draws them (zdbg.h); this side keeps their time and plays the sound of each as it appears.
 *
 * Main thread only. */
#ifndef ZOHAR_APP_ACHIEVEMENT_POPUP_H
#define ZOHAR_APP_ACHIEVEMENT_POPUP_H

#include "zohar/zdbg.h"

#include <cstdint>
#include <string>
#include <vector>

enum AchievementSound { ACHIEVEMENT_SILENT = 0, ACHIEVEMENT_SOUND_UNLOCK };

struct AchievementPopup {
    std::string title, text;
    int sound = ACHIEVEMENT_SILENT; /* AchievementSound */
    std::string icon;               /* a badge file, "" for none */
};

/* What shows in the bottom right corner while it lasts: the icon of each challenge that runs and a
 * card for the progress just made. Icons are files of the badges folder. */
struct AchievementIndicators {
    std::vector<std::string> challenges;
    bool progress = false;
    std::string progress_title, progress_text, progress_icon;
    int indicator_place = 5, progress_place = 5; /* the places of the settings, 0 to 5 */
};

/* Queues one; it shows as soon as there is room for it. */
void achievement_popup_add(const AchievementPopup &popup, bool sound_on);
/* Hands the overlay what shows now: the popups at the place achievements.popup_position names, and
 * the indicators. Every turn. */
void achievement_popup_turn(ZdbgOverlay *overlay, uint64_t now_ns, int place, const AchievementIndicators &indicators);
void achievement_popup_clear(void);

#endif
