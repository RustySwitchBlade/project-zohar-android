/* RetroAchievements for Episode III: the discs its set accepts, and the original console's memory as
 * the set reads it (zohar/zgame.h, ZGameAchievements). As for Episode I, the port answers for each
 * address the set reads from where it keeps the value now, and an address it does not know reads as
 * nothing, which turns off what reads it, never as zero. */
#ifndef X3_ACHIEVEMENTS_H
#define X3_ACHIEVEMENTS_H

#include "zohar/zgame.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const ZGameAchievements x3_achievements;

/* State that only one file of the game can see, handed to the achievements. */
int x3_achSelectedSlot(void); /* src/main/hudPanels.c */

#ifdef __cplusplus
}
#endif

#endif
