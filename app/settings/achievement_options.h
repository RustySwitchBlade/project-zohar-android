/* The settings of the achievements (RetroAchievements): whether they are on, and what shows of them
 * over the game. The account is no setting: its token is in the system's vault (zach.h). */
#ifndef ZOHAR_APP_ACHIEVEMENT_OPTIONS_H
#define ZOHAR_APP_ACHIEVEMENT_OPTIONS_H

#include "zohar/zcfg.h"

/* Where the popups show. */
enum {
    ACHIEVEMENT_AT_TOP_LEFT = 0,
    ACHIEVEMENT_AT_TOP_CENTER,
    ACHIEVEMENT_AT_TOP_RIGHT,
    ACHIEVEMENT_AT_BOTTOM_LEFT,
    ACHIEVEMENT_AT_BOTTOM_CENTER,
    ACHIEVEMENT_AT_BOTTOM_RIGHT,
    ACHIEVEMENT_AT_COUNT
};

struct AchievementOptions {
    ZcfgOption *enabled = nullptr;      /* achievements.enabled */
    ZcfgOption *popups = nullptr;       /* achievements.popups: unlocks and the other popups */
    ZcfgOption *position = nullptr;     /* achievements.popup_position: ACHIEVEMENT_AT_ */
    ZcfgOption *indicators = nullptr;   /* achievements.indicators: the badges of running challenges */
    ZcfgOption *indicator_position = nullptr; /* achievements.indicator_position: ACHIEVEMENT_AT_ */
    ZcfgOption *progress = nullptr;     /* achievements.progress: the card of the progress just made */
    ZcfgOption *progress_position = nullptr;  /* achievements.progress_position: ACHIEVEMENT_AT_ */
    ZcfgOption *sound = nullptr;        /* achievements.sound: the sound of an unlock */
    ZcfgOption *user = nullptr;         /* achievements.user: who is signed in, "" for nobody (not listed) */
};

void achievement_register_options(ZcfgRegistry *r, AchievementOptions *out);

#endif
