#include "update_options.h"

void update_register_options(ZcfgRegistry *r, UpdateOptions *out) {
    ZcfgMeta now = {"settings.launcher.check_updates", ZCFG_APPLY_NOW};
    out->check = zcfg_register_bool(r, "launcher.check_updates", true, &now);
    now.description_key = nullptr;
    out->skipped = zcfg_register_string(r, "launcher.update_skipped", "", &now);
}
