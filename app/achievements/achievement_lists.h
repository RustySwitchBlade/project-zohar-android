/* The launcher's achievement lists: each episode's set and what the player has unlocked of it,
 * fetched from RetroAchievements and kept in <data>/achievements/<game>.list, which the
 * Achievements screen shows (settings_rows.cpp). Fetching starts no play session on the site and
 * runs no game. The module takes one client at a time, so a sign-in cancels a fetch.
 *
 * Main thread only. */
#ifndef ZOHAR_APP_ACHIEVEMENT_LISTS_H
#define ZOHAR_APP_ACHIEVEMENT_LISTS_H

/* Starts fetching every episode's list. False when nobody is signed in or it cannot start. */
bool achievement_lists_fetch(int log);
/* Whether a fetch is on its way. */
bool achievement_lists_busy(void);
/* Takes in the answers. True when a list was written since the last call. Every frame while busy. */
bool achievement_lists_turn(void);
void achievement_lists_cancel(void);

#endif
