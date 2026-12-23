/* Optional field quick-heal for Episode III (the setting field.quick_heal, triggered by R3 in the field). */
#ifndef X3_QUICK_HEAL_H
#define X3_QUICK_HEAL_H

#include "engine/zgs_quick_heal.h"

/* Nonzero while the program's field.quick_heal setting is on. */
int x3_quick_heal_on(void);

/* Configured quick-heal priority: ZGAME_QUICK_HEAL_ITEMS_FIRST or ZGAME_QUICK_HEAL_SKILLS_FIRST. */
int x3_quick_heal_priority(void);

/* Heals every member of the current roster (characters or E.S. units) to maximum HP using
 * field-usable medicinal items and learned field healing ethers (characters only) in the given
 * priority order. Writes the summary to out (when non-null) and returns ZGAME_QUICK_HEAL_*. */
int x3_quick_heal_run(int priority, ZgsQuickHealResult *out);

/* Runs quick heal (showing the native in-game confirmation dialog when field.quick_heal_confirm
 * is on), plays the field sound effect for the outcome and reports the result to the session's
 * notice line. Returns 1 if the confirmation dialog ran (caller should apply post-menu waitFrames
 * and input cleanup), or 0 if it completed immediately. */
int x3_quick_heal_trigger(void);

#endif
