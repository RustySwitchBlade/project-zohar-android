#include "update_options.h"

void update_register_options(ZcfgRegistry *r, UpdateOptions *out) {
    ZcfgMeta now = {"settings.launcher.check_updates", ZCFG_APPLY_NOW};
#if defined(__ANDROID__)
    /* The releases that the check finds are the ones for a computer, and the package has no permission to use
     * the network: no check at the start, and no row for it (settings_rows.cpp). */
    const bool check = false;
#else
    const bool check = true;
#endif
    out->check = zcfg_register_bool(r, "launcher.check_updates", check, &now);
    now.description_key = nullptr;
    out->skipped = zcfg_register_string(r, "launcher.update_skipped", "", &now);
}
