/* The play log: what a report of a problem needs to know of the play before it, in the log of the run. One line
 * for a picture that took far longer than its time, and one line every half minute with the speed, the load, where
 * the play is and, on Android, the heat and the battery. On by default on Android, where the reports come from
 * (android/: ReportActivity), and off elsewhere (the setting debug.play_log). Main thread only. */
#ifndef ZOHAR_APP_PLAY_LOG_H
#define ZOHAR_APP_PLAY_LOG_H

#include "zohar/zcfg.h"
#include "zohar/zgame.h"
#include "zohar/zr.h"

struct PlayLog;

/* The channel play is made for it. */
PlayLog *play_log_create(ZrContext *render, const ZGameModule *game, const ZcfgOption *on);
void play_log_destroy(PlayLog *p);
/* Once per main turn. */
void play_log_turn(PlayLog *p);
/* The play stands still from now on, for the reason given: the time until play_log_resume counts for nothing. */
void play_log_pause(PlayLog *p, const char *why);
void play_log_resume(PlayLog *p);

#endif
