/* The cheaper ways of drawing made for phones: each keeps the picture as good as the same, and each has a
 * switch of its own for measuring. Internal to the renderer. */
#ifndef ZOHAR_ZR_PHONE_H
#define ZOHAR_ZR_PHONE_H

#include <cstdlib>

/* Whether the phones' ways are taken where nothing else is said: on Android, and on a computer with ZOHAR_PHONE_WAYS=1,
 * to test there what a phone draws. */
inline bool zr_phone_ways(void) {
    if (const char *value = std::getenv("ZOHAR_PHONE_WAYS"))
        return value[0] != '0';
#ifdef __ANDROID__
    return true;
#else
    return false;
#endif
}

/* Whether the way named by an environment variable is taken: as the variable says (0 or 1), otherwise as
 * zr_phone_ways. Callers keep the answer: a way never changes while the program runs. */
inline bool zr_phone_way(const char *name) {
    if (const char *value = std::getenv(name))
        return value[0] != '0';
    return zr_phone_ways();
}

#endif
