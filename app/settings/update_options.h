/* The settings of the launcher's update check (update.h): whether it looks for a new release at each start
 * (off by default: the program contacts nothing unless the user asks), and the release the user chose to skip. */
#ifndef ZOHAR_APP_UPDATE_OPTIONS_H
#define ZOHAR_APP_UPDATE_OPTIONS_H

#include "zohar/zcfg.h"

struct UpdateOptions {
    ZcfgOption *check = nullptr;   /* launcher.check_updates */
    ZcfgOption *skipped = nullptr; /* launcher.update_skipped: the version skipped, "" for none (not listed) */
};

void update_register_options(ZcfgRegistry *r, UpdateOptions *out);

#endif
