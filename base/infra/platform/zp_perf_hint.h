/* Has Android run the threads that make a picture on time.
 *
 * The program tells the system how long its two parts, the game's threads and the render thread, worked on each
 * picture and how long they may take. The system raises the processor's clock, and picks faster cores, for as long as
 * they are late and no longer (hint sessions, Android 13 and later). Elsewhere every call is empty.
 *
 * Switches, read once:
 *   ZOHAR_PERF_HINT=0        no hints; 1 (the default) the processor; 2 the graphics chip's time as well
 *   ZOHAR_PERF_HINT_SHARE=N  the part of a picture's time that each part may work, in percent (50 to 100, default 85)
 *   ZOHAR_PERF_HINT_LOG=1    every five seconds the work of both parts and the processor time of each thread
 *                            (also with ZOHAR_PERF_HINT=0, to compare)
 *   ZOHAR_THREAD_PRIORITY=N  the nice value of these threads (-20 to 19, default -8); 0 leaves them as they are
 *   ZOHAR_SCREEN_RATE=N      the pictures a second asked of the screen (60, 120); not set: nothing is asked */
#ifndef ZOHAR_ZP_PERF_HINT_H
#define ZOHAR_ZP_PERF_HINT_H

#include <cstdint>

enum ZpPerfPart {
    ZP_PERF_GAME = 0,   /* the threads that pass the baton, the main thread among them: one runs at a time */
    ZP_PERF_RENDER = 1, /* the thread that draws the frames */
    ZP_PERF_PARTS = 2
};

#ifdef __ANDROID__

/* The calling thread works for a part from now on, until it ends. Call it once, at the thread's start. */
void zp_perf_hint_thread(ZpPerfPart part);
/* How long a picture lasts. 0: nothing is reported (another speed, no fixed rate). */
void zp_perf_hint_period(uint64_t period_ns);
/* Around a part's work on one picture. An end without a begin does nothing. */
void zp_perf_hint_begin(ZpPerfPart part);
void zp_perf_hint_end(ZpPerfPart part);
/* The game stood still: what has been measured of the present picture counts for nothing. */
void zp_perf_hint_forget(void);
/* What the graphics chip took for a picture, whenever one was timed. */
void zp_perf_hint_graphics(uint64_t ns);
/* The window's surface (ANativeWindow), each time there is a new one. */
void zp_perf_hint_window(void *native_window);
/* Around a wait inside the work: it is taken off. Returns a mark for the second call. */
uint64_t zp_perf_hint_wait_begin(void);
void zp_perf_hint_wait_end(uint64_t mark);

#else

inline void zp_perf_hint_thread(ZpPerfPart) {}
inline void zp_perf_hint_period(uint64_t) {}
inline void zp_perf_hint_begin(ZpPerfPart) {}
inline void zp_perf_hint_end(ZpPerfPart) {}
inline void zp_perf_hint_forget(void) {}
inline void zp_perf_hint_graphics(uint64_t) {}
inline void zp_perf_hint_window(void *) {}
inline uint64_t zp_perf_hint_wait_begin(void) { return 0; }
inline void zp_perf_hint_wait_end(uint64_t) {}

#endif

/* A wait for as long as the object lives. */
struct ZpPerfWait {
    uint64_t mark = zp_perf_hint_wait_begin();
    ZpPerfWait() = default;
    ZpPerfWait(const ZpPerfWait &) = delete;
    ZpPerfWait &operator=(const ZpPerfWait &) = delete;
    ~ZpPerfWait() { zp_perf_hint_wait_end(mark); }
};

#endif
