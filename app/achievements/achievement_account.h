/* Signing in to RetroAchievements and out, for the Achievements category of the settings, in the
 * launcher and over a game. The password goes to the server once and is forgotten; the token the
 * server gives back goes to the system's vault (zach.h), and the user name to the setting
 * achievements.user. Neither the password nor the token is ever written to a log.
 *
 * The module is loaded for the sign-in only, and its client is destroyed when the answer is in.
 * Main thread only. */
#ifndef ZOHAR_APP_ACHIEVEMENT_ACCOUNT_H
#define ZOHAR_APP_ACHIEVEMENT_ACCOUNT_H

#include "zohar/zcfg.h"

#include <cstddef>
#include <string>

/* Overwrites a password or token so that the compiler cannot skip the write as a dead store. */
inline void wipe_secret(char *text, size_t size) {
    volatile char *p = text;
    for (size_t i = 0; i < size; i++)
        p[i] = 0;
}

inline void wipe_secret(std::string &text) {
    if (!text.empty())
        wipe_secret(&text[0], text.size());
    text.clear();
}

enum AccountState {
    ACCOUNT_IDLE = 0,    /* nothing asked */
    ACCOUNT_WORKING,     /* waiting for the server */
    ACCOUNT_SIGNED_IN,   /* the last sign-in succeeded */
    ACCOUNT_FAILED,      /* the last sign-in failed: account_message says why */
    ACCOUNT_EXPIRED      /* the check found a kept sign-in that the server no longer takes */
};

/* Starts a sign-in. user_option is achievements.user, which gets the name when it succeeds. */
void account_sign_in(ZcfgOption *user_option, const std::string &user, const std::string &password, int log);
/* Checks the kept sign-in with the server, as the launcher opens. Ends in ACCOUNT_SIGNED_IN, in
 * ACCOUNT_EXPIRED when a kept sign-in has expired (the token is forgotten, the user name stays), or
 * in ACCOUNT_IDLE when no sign-in is kept or the server cannot be reached: the game says so when it starts. */
void account_check(ZcfgOption *user_option, int log);
/* Hands the answer over when it is in, and returns the state. Every frame while ACCOUNT_WORKING. */
int account_turn(void);
/* Why the last sign-in failed, in the interface language. */
std::string account_message(void);
/* Gives up a sign-in that is on its way. */
void account_cancel(void);
/* Forgets the token and the name. */
void account_sign_out(ZcfgOption *user_option, int log);

#endif
