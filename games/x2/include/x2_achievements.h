/* RetroAchievements for Episode II: the discs its set accepts, and the original console's memory as
 * the set reads it (zohar/zgame.h, ZGameAchievements). As for Episode I, the port answers for each
 * address the set reads from where it keeps the value now, and an address it does not know reads as
 * nothing, which turns off what reads it, never as zero. */
#ifndef X2_ACHIEVEMENTS_H
#define X2_ACHIEVEMENTS_H

#include "zohar/zgame.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const ZGameAchievements x2_achievements;

/* State that only one file of the game can see, handed to the achievements. */
struct BattleUnit;
void *x2_achBattlePool(int enemies);             /* src/ov01/calc.c: StatBlock[8] or StatBlock[5] */
struct BattleUnit *x2_achUnitSlot(int index);    /* src/ov01/unit_side_table.c: 0 to 8 */

#ifdef __cplusplus
}
#endif

#endif
