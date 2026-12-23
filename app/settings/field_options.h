/* Optional field conveniences shared by every game (Gameplay -> Field). */
#ifndef ZOHAR_APP_FIELD_OPTIONS_H
#define ZOHAR_APP_FIELD_OPTIONS_H

#include "zohar/zcfg.h"

struct FieldOptions {
    ZcfgOption *quick_heal = nullptr;          /* field.quick_heal: press R3 in the field to heal the party to max HP */
    ZcfgOption *quick_heal_priority = nullptr; /* field.quick_heal_priority: items or skills first */
    ZcfgOption *quick_heal_confirm = nullptr;  /* field.quick_heal_confirm: show confirmation dialog before healing */
    ZcfgOption *quick_heal_notice = nullptr;   /* field.quick_heal_notice: show the overlay notice after quick heal */
    ZcfgOption *fast_text = nullptr;           /* field.fast_text: press Confirm to finish revealing current text page */
    ZcfgOption *cheat_health = nullptr;        /* cheat.health: the party's HP and EP are kept full */
    ZcfgOption *cheat_money = nullptr;         /* cheat.money: the party's money is kept at the game's cap */
    ZcfgOption *cheat_points = nullptr;        /* cheat.points: every character's tech, ether and skill points are kept at the cap */
    ZcfgOption *cheat_level = nullptr;         /* cheat.level: every character is raised to level 99 */
    ZcfgOption *cheat_items = nullptr;         /* cheat.items: 99 of every item, once each time it is switched on */
};

void field_register_options(ZcfgRegistry *r, FieldOptions *out);

#endif
