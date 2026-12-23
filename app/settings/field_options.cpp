/* Optional field conveniences, see field_options.h. */
#include "field_options.h"

namespace {

const char *const kQuickHealPriority[] = {"items", "skills"};

} // namespace

void field_register_options(ZcfgRegistry *r, FieldOptions *out) {
    ZcfgMeta now = {nullptr, ZCFG_APPLY_NOW};
    out->quick_heal = zcfg_register_bool(r, "field.quick_heal", false, &now);
    out->quick_heal_priority = zcfg_register_enum(r, "field.quick_heal_priority", 0, kQuickHealPriority, 2, &now);
    out->quick_heal_confirm = zcfg_register_bool(r, "field.quick_heal_confirm", true, &now);
    out->quick_heal_notice = zcfg_register_bool(r, "field.quick_heal_notice", true, &now);
    out->fast_text = zcfg_register_bool(r, "field.fast_text", false, &now);
    out->cheat_health = zcfg_register_bool(r, "cheat.health", false, &now);
    out->cheat_money = zcfg_register_bool(r, "cheat.money", false, &now);
    out->cheat_points = zcfg_register_bool(r, "cheat.points", false, &now);
    out->cheat_level = zcfg_register_bool(r, "cheat.level", false, &now);
    out->cheat_items = zcfg_register_bool(r, "cheat.items", false, &now);
}
