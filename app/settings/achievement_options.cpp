#include "achievement_options.h"

namespace {

const char *const kPositions[ACHIEVEMENT_AT_COUNT] = {"top_left",    "top_center",    "top_right",
                                                      "bottom_left", "bottom_center", "bottom_right"};

/* On a phone the gamepad on the screen lies over the corners: all in the middle at the bottom, where they stack. */
#if defined(__ANDROID__)
const int kPopupsAt = ACHIEVEMENT_AT_BOTTOM_CENTER, kOthersAt = ACHIEVEMENT_AT_BOTTOM_CENTER;
#else
const int kPopupsAt = ACHIEVEMENT_AT_TOP_LEFT, kOthersAt = ACHIEVEMENT_AT_BOTTOM_RIGHT;
#endif

} // namespace

void achievement_register_options(ZcfgRegistry *r, AchievementOptions *out) {
    ZcfgMeta now = {nullptr, ZCFG_APPLY_NOW};
    ZcfgMeta restart = {"settings.achievements.enabled", ZCFG_APPLY_RESTART};
    out->enabled = zcfg_register_bool(r, "achievements.enabled", false, &restart);
    now.description_key = "settings.achievements.popups";
    out->popups = zcfg_register_bool(r, "achievements.popups", true, &now);
    now.description_key = "settings.achievements.popup_position";
    out->position = zcfg_register_enum(r, "achievements.popup_position", kPopupsAt, kPositions,
                                       ACHIEVEMENT_AT_COUNT, &now);
    now.description_key = "settings.achievements.indicators";
    out->indicators = zcfg_register_bool(r, "achievements.indicators", true, &now);
    now.description_key = "settings.achievements.indicator_position";
    out->indicator_position = zcfg_register_enum(r, "achievements.indicator_position", kOthersAt,
                                                 kPositions, ACHIEVEMENT_AT_COUNT, &now);
    now.description_key = "settings.achievements.progress";
    out->progress = zcfg_register_bool(r, "achievements.progress", true, &now);
    now.description_key = "settings.achievements.progress_position";
    out->progress_position = zcfg_register_enum(r, "achievements.progress_position", kOthersAt,
                                                kPositions, ACHIEVEMENT_AT_COUNT, &now);
    now.description_key = "settings.achievements.sound";
    out->sound = zcfg_register_bool(r, "achievements.sound", true, &now);
    now.description_key = nullptr;
    out->user = zcfg_register_string(r, "achievements.user", "", &now);
}
