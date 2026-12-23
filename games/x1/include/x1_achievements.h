/* RetroAchievements for Episode I: the disc its set accepts, and the original console's memory as the
 * set reads it (zohar/zgame.h, ZGameAchievements). The set tests values at the addresses they had on
 * the console. The port keeps those values in its own variables, so x1_achievements_read answers for
 * each address the set reads from where the port keeps the value now, laid out as the original had
 * it. An address it does not know reads as nothing, which turns off what reads it, never as zero. */
#ifndef X1_ACHIEVEMENTS_H
#define X1_ACHIEVEMENTS_H

#include "zohar/zgame.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const ZGameAchievements x1_achievements;

#ifdef __cplusplus
}
#endif

#endif
