/* Audio device: plays a voice bank through the system's output at 48 kHz stereo.
 *
 * The device pulls from the bank on the audio thread. The count of frames played is the
 * time base of the frame clock while a stream or a movie plays. */
#ifndef ZOHAR_ZA_DEV_H
#define ZOHAR_ZA_DEV_H

#include "zohar/za.h"
#include "zohar/zbase.h"

ZOHAR_EXTERN_C_BEGIN

typedef struct ZaDevice ZaDevice;

#define ZA_DEV_SAMPLE_RATE 48000

/* Opens the default output and starts pulling from the bank. Returns null when the system
 * has no usable output: the game then runs silent and the caller renders the bank itself
 * to keep the sound driver's time moving. */
ZaDevice *za_dev_open(ZaBank *bank);
void za_dev_close(ZaDevice *d);
void za_dev_pause(ZaDevice *d, bool paused);
/* Output volume, 0.0 to 1.0. */
void za_dev_set_volume(ZaDevice *d, float volume);
/* Nanoseconds of sound handed to the system so far, minus what it still holds queued. */
uint64_t za_dev_played_ns(ZaDevice *d);
/* The same as a clock source for zrt_clock_set_audio_source (user is the device). */
uint64_t za_dev_clock_source(void *user);

/* Plays the sound of every system output faster by this ratio (1.0 for the recorded speed, 1.001
 * for a 60 Hz console's 59.94 Hz game played at 60 Hz). Pitch and tempo move together. The
 * time of za_dev_played_ns is the sound's own time, so the frame clock that follows it keeps
 * picture and sound together. Applies to open devices and to those opened later. Stepped
 * devices are not affected. The ratio is limited to 0.5 to 2. */
void za_dev_set_rate(double ratio);
double za_dev_rate(void);
/* Additional speed multiplier applied on top of za_dev_set_rate (1.0 normally, scaled during
 * speed-changed cutscenes and movies so voice and music stay synchronized). Clamped to 0.25 to 4. */
void za_dev_set_speed_scale(double scale);
double za_dev_speed_scale(void);
/* Effective playback rate applied to system outputs (rate * speed_scale, clamped). */
double za_dev_effective_rate(void);
/* Nanoseconds of sound rendered into the first active real-time output so far (smoothly
 * interpolated between output callbacks by the effective playback rate), or 0 when none is
 * open (for example in stepped mode or unit tests). */
uint64_t za_dev_rendered_ns(void);
/* Pauses every system output, and those opened later, or lets them play again. A paused output
 * hands nothing to the system and its played time stands still. Stepped devices are not
 * affected. */
void za_dev_pause_outputs(bool paused);

/* How the system outputs kept up, summed over every output since the start: the times the system
 * asked for sound, and those where mixing took longer than the sound it made, so that the output
 * ran dry meanwhile and played a gap. Running totals, read by differences. Any thread. */
typedef struct ZaDevOutputCounters {
    uint64_t requests;      /* calls of the system for more sound */
    uint64_t late_requests; /* of them, mixed slower than they play */
    uint64_t late_us;       /* the sum of the time by which those were late */
} ZaDevOutputCounters;
void za_dev_output_counters(ZaDevOutputCounters *out);

/* ---- Choice of the output device and of the buffer ----
 *
 * The outputs play on the system's default device, which they follow when the system changes it
 * (the platform library moves a default output to the new default device). A named device can be
 * chosen instead, also while sound plays: the output moves to it without restarting the game (the
 * sound that the old device still held, a few hundredths of a second, is dropped). When the chosen
 * device goes away the output falls back to the default device, and returns to the chosen one when
 * it is back; each move is reported as an event for the program to show. The program calls
 * za_dev_service now and then (a few times a second is enough) to notice devices that come and go.
 *
 * The stream the games give is always 48 kHz stereo. The platform library converts it to what the
 * device takes: a device of another sample rate is resampled, and one with more than two channels
 * gets the stereo mix on its front left and right channels, the other channels silent (the library's
 * own rule: checked with SDL 3.4 for 5.1 and 7.1). Neither stepped devices (--step) nor silent outputs (--hidden) have a
 * choice of device: sound written to a file never depends on it. */
#define ZA_DEV_NAME_MAX 160

typedef struct ZaDevOutput {
    char name[ZA_DEV_NAME_MAX]; /* the system's name of the device */
} ZaDevOutput;
/* The playback devices the system has now, up to max of them, in the system's order. Returns the
 * number written, or 0 when the system has no audio. Starts the platform's audio system when it
 * has not started (for the launcher). */
int za_dev_list_outputs(ZaDevOutput *out, int max);

/* Chooses the device by the name of za_dev_list_outputs ("" for the system's default, which is the
 * start value). Applies to open outputs at once and to those opened later. A name that no device
 * has is kept: the default plays meanwhile and the choice is taken up when the device appears. */
void za_dev_set_output(const char *name);

enum { ZA_DEV_LATENCY_NORMAL = 0, ZA_DEV_LATENCY_LOW = 1, ZA_DEV_LATENCY_HIGH = 2 };
/* The size of the output's buffer: normal leaves it to the platform library (what the outputs
 * always did), low asks for 512 frames (10.7 ms) and high for 4096 (85 ms). Applies to open outputs
 * at once, by opening them again, and to those opened later. Low can make the sound break up on a
 * slow machine, which the output counters (za_dev_output_counters) show. */
void za_dev_set_latency(int latency);

#define ZA_DEV_EVENT_FELL_BACK 1 /* the chosen device is gone: the default plays instead */
#define ZA_DEV_EVENT_RETURNED 2  /* the chosen device is back and plays again */
#define ZA_DEV_EVENT_FAILED 3    /* the chosen device could not be opened: the default plays */
typedef struct ZaDevEvent {
    int type;
    char name[ZA_DEV_NAME_MAX]; /* the chosen device */
} ZaDevEvent;
/* Takes the oldest event not yet taken. Returns false when there is none. Any thread. */
bool za_dev_poll_event(ZaDevEvent *out);

/* Looks at the devices the system has and moves the outputs to the chosen device, or to the default
 * when it is missing. Cheap when called often: it looks at most twice a second, unless force is
 * set. Call it from the thread that runs the game. No effect for stepped or silent outputs. */
void za_dev_service(bool force);

/* The name of the device the first system output plays on now, or "" when there is none or the
 * platform library does not say. */
void za_dev_active_output(char *name, int size);

/* ---- Silent output, for hidden runs ----
 * Chosen before the first za_dev_open, it makes the system outputs consume the mix at the real
 * rate without playing it anywhere: the platform library's null output takes the place of the
 * system's sound device, whatever the environment asks for. Timing is that of a played output
 * (the device asks for sound in blocks, za_dev_played_ns follows what it took). No effect once a
 * device is open. */
void za_dev_set_silent(bool silent);

/* ---- Stepped output, for deterministic runs ----
 * Chosen before za_dev_open, it makes the devices open no system output. Their banks are
 * mixed only by za_dev_step_to, so the sound and everything timed by it advance with the
 * program's own time instead of the wall clock. The mixed sound is dropped, or written to a
 * WAV file when wav_path is not null (the first device opened writes it). Returns Z_OK, or an
 * error when the file cannot be created. */
int za_dev_set_stepped(bool stepped, const char *wav_path);
/* Mixes every stepped device up to time_ns of program time, counted by the same clock for all
 * calls. A device opened at time t has mixed (time_ns - t) * ZA_DEV_SAMPLE_RATE / 10^9 frames,
 * rounded down, after the call, so no rounding error builds up from call to call. A paused
 * device lets the time go by without mixing. za_dev_played_ns gives the frames mixed. */
void za_dev_step_to(uint64_t time_ns);

ZOHAR_EXTERN_C_END

#endif
