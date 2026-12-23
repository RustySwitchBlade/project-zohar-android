/* The game's detectors, see x1_detectors.h. */
#include "x1_detectors.h"

#include "x1_debug_actions.h"
#include "x1_effect.h"
#include "x1_movie.h"
#include "x1_overlay.h"
#include "x1_script_debug.h"
#include "x1_script_mem.h"
#include "main/control_entry.h"
#include "main/find_native_method.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/jni.h"
#include "main/runtime.h"
#include "main/xgl_cd.h"
#include "main/xgl_pad.h"
#include "main/xgl_render.h"
#include "main/xgl_studio.h"
#include "main/xgl_thread.h"
#include "main/xheap.h"
#include "ssd/ssd_init.h"
#include "ssd/ssd_voic.h"

#include "zohar/zdbg_content.h"
#include "zohar/zdbg_problems.h"
#include "zohar/zdbg_stand_in.h"
#include "zohar/zlog.h"
#include "zohar/zrt.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

extern Actor x1_actor[ACTOR_COUNT];
extern XglPadRecord x1_PadData[2];

/* The game runs 30 logic frames per second: the thresholds are in logic frames. */
#define SECONDS(n) ((uint64_t)(n) * 30u)

/* The logic frames from a detector's last check to this one. The checks run once per main turn,
 * and above the logic rate a main turn comes once per drawn frame: several turns see the same
 * logic frame (four at 120 frames a second), and only the turn on which the count moves on
 * counts it. */
static uint64_t frames_since(uint64_t frame, uint64_t last) {
    return frame > last ? frame - last : 0;
}

/* ---- The problems ---- */

#define PROBLEM(name, id, severity)                                                                                    \
    static const ZdbgProblem name = {id, severity, "x1.problem." id, "x1.problem." id ".advice", 0}

PROBLEM(kWait, "x1.script.wait", ZDBG_WARNING);
PROBLEM(kStall, "x1.scene.stall", ZDBG_WARNING);
PROBLEM(kLoad, "x1.scene.load", ZDBG_WARNING);
PROBLEM(kBattle, "x1.battle.stall", ZDBG_WARNING);
PROBLEM(kHeap, "x1.heap.close", ZDBG_WARNING);
PROBLEM(kPool, "x1.pool.full", ZDBG_WARNING);
PROBLEM(kNan, "x1.nan", ZDBG_ERROR);
PROBLEM(kRunaway, "x1.runaway", ZDBG_WARNING);
PROBLEM(kFell, "x1.fell", ZDBG_WARNING);
PROBLEM(kSoftlock, "x1.softlock", ZDBG_WARNING);
PROBLEM(kVoices, "x1.sound.voices", ZDBG_NOTE);
PROBLEM(kMissingNative, "x1.missing_native", ZDBG_WARNING);

/* ---- Detectors fed by the game's code (x1_detector_hooks.c) ----
 *
 * Their checks arm the hooks for the next frames (x1_detectors.h). */

static int sHookIds[X1_HOOK_COUNT] = {X1_HOOK_GUARD, X1_HOOK_NO_YIELD, X1_HOOK_NATIVE, X1_HOOK_SAVE};

static void arm(void *user, const ZdbgDetectorContext *context) {
    x1_detectorHookArmedUntil[*(const int *)user] = context->frame + X1_HOOK_ARM_FRAMES + 1;
}

static void check_no_yield(void *user, const ZdbgDetectorContext *context) {
    arm(user, context);
    x1_detect_script_no_yield_turn();
}

/* ---- Natives without a function ---- */

static int sMissingNatives = -1; /* the run report's list "missing_natives" */
static unsigned long sNativeCalls;
static VMNativeHook sNextNativeHook;
static int sNativeHookSet;

static bool native_name(const void *method, char *out, size_t size, void *user) {
    (void)user;
    return x1_nativeMethodName((JavaMethod *)method, out, (int)size) != 0;
}

static const void *current_native(void *user) {
    (void)user;
    return x1_currentNativeMethod();
}

static int native_hook(JThread *thread, JavaMethod *method, VMSlot *arguments, VMSlot *result, int bound) {
    sNativeCalls++;
    if (!bound) {
        char name[96];

        /* A method of a script that was loaded again has a new record with the same name: the
         * list counts it under that name. */
        zdbg_missing_note(sMissingNatives, method, native_name, 0);
        if (x1_detector_hook_armed(X1_HOOK_NATIVE)) {
            if (!x1_nativeMethodName(method, name, sizeof(name)))
                snprintf(name, sizeof(name), "?");
            zdbg_problem(&kMissingNative, "%s", name);
        }
    }
    return sNextNativeHook ? sNextNativeHook(thread, method, arguments, result, bound) : 0;
}

void x1_detectors_hook_natives(void) {
    if (sNativeHookSet)
        return;
    sNativeHookSet = 1;
    sMissingNatives = zdbg_missing_list("missing_natives");
    zdbg_stand_in_set_context("natives", current_native, native_name, 0);
    sNextNativeHook = x1_setNativeHook(native_hook);
}

/* ---- Script waits that never end ----
 *
 * A thread that waits for an actor's motion, an actor's signal or the game's state waits for
 * something that the scene itself must bring about, not for the player. Such a wait that lasts
 * a minute of game time is reported once. Waits for frames, for another thread and for a window
 * (the player's answer) are not watched. */

#define WAIT_FRAMES SECONDS(60)
#define WAIT_SLOTS 64

typedef struct WaitSlot {
    X1DetectWait wait;
    uint64_t frames; /* counted frames in this wait */
    int reported;
    int seen;
} WaitSlot;

static WaitSlot sWaits[WAIT_SLOTS];
static uint64_t sWaitFrame;

static int watched_wait(int kind) {
    return kind == JTHREAD_WAIT_ACTOR_IDLE || kind == JTHREAD_WAIT_ACTOR_IDLE_2 || kind == JTHREAD_WAIT_SIGNAL ||
           kind == JTHREAD_WAIT_GAME;
}

static const char *wait_words(int kind) {
    switch (kind) {
    case JTHREAD_WAIT_ACTOR_IDLE:
    case JTHREAD_WAIT_ACTOR_IDLE_2: return "the motion of a character to end";
    case JTHREAD_WAIT_SIGNAL: return "a signal of a character";
    case JTHREAD_WAIT_GAME: return "the game's state";
    default: return "something";
    }
}

void x1_detect_waits_step(uint64_t frame, int counted, const X1DetectWait *waits, int count) {
    uint64_t elapsed = frames_since(frame, sWaitFrame);
    int i, j;

    sWaitFrame = frame;
    for (j = 0; j < WAIT_SLOTS; j++)
        sWaits[j].seen = 0;
    for (i = 0; i < count; i++) {
        const X1DetectWait *w = &waits[i];
        WaitSlot *slot = 0;

        if (!watched_wait(w->wait_kind))
            continue;
        for (j = 0; j < WAIT_SLOTS && !slot; j++) {
            if (sWaits[j].wait.thread == w->thread && sWaits[j].frames > 0)
                slot = &sWaits[j];
        }
        if (slot && (slot->wait.wait_kind != w->wait_kind || slot->wait.target != w->target ||
                     slot->wait.parameter != w->parameter)) {
            memset(slot, 0, sizeof(*slot));
            slot->wait = *w;
        }
        for (j = 0; j < WAIT_SLOTS && !slot; j++) {
            if (sWaits[j].frames == 0 && !sWaits[j].seen) {
                slot = &sWaits[j];
                memset(slot, 0, sizeof(*slot));
                slot->wait = *w;
            }
        }
        if (!slot)
            continue;
        slot->seen = 1;
        /* A new wait starts at one frame: a slot with none is free, and after a reset the logic
         * frames since the last check are all of them. A later turn adds the logic frames that
         * passed, none on another turn of the same logic frame. */
        if (slot->frames == 0)
            slot->frames = 1;
        else if (counted)
            slot->frames += elapsed;
        if (slot->frames >= WAIT_FRAMES && !slot->reported) {
            slot->reported = 1;
            zdbg_problem(&kWait, "%s has waited %llu s for %s (wait kind %d, value %d)", slot->wait.what,
                         (unsigned long long)(slot->frames / 30u), wait_words(w->wait_kind), w->wait_kind,
                         w->parameter);
        }
    }
    for (j = 0; j < WAIT_SLOTS; j++) {
        if (!sWaits[j].seen)
            memset(&sWaits[j], 0, sizeof(sWaits[j]));
    }
}

/* The pause screen of an event or of a movie is up. START in an event (PauseSkipCheck in script.c, called by the
 * scene's observers) or in a movie (game_movie.c) opens a screen that waits in a loop of its own for START, or for
 * Triangle to skip: the logic frames go on, no script runs and the play time stops. Unlike the field's pause it
 * does not set GAME_FLAG_PAUSE, and the mode stays the event's. Both loops raise scene_disabled before the screen's
 * first picture and lower it when the screen closes, on every way out; nothing else raises it. */
static int pause_screen_open(void) {
    return x1_sRender.scene_disabled != 0;
}

/* Game time for the waits, the stalls and the soft lock: the field or an event running, not paused (the field's
 * pause or the pause screen of an event), no movie, no screen of its own. The main menu, the save screen, a shop
 * and the U.M.N. set GAME_FLAG_UMN while they run their own loop, and minigameExec sets the same bit as
 * RUNTIME_GAME_FLAG_MINIGAME; the other overlays are the minigames. */
static int game_time_runs(void) {
    unsigned kind = x1_GameLoopState.kind;

    return x1_overlay_current() == 1 && !(x1_GameLoopState.flags & (GAME_FLAG_UMN | RUNTIME_GAME_FLAG_MINIGAME)) &&
           x1_GameLoopState.scheduler != 0 && (kind == GAME_MODE_CF_MAIN || kind == GAME_MODE_CF_EVENT) &&
           !(x1_GameLoopState.flags & GAME_FLAG_PAUSE) && !pause_screen_open() && !x1_movie_stream_open();
}

static void check_waits(void *user, const ZdbgDetectorContext *context) {
    static X1DetectWait waits[WAIT_SLOTS];
    const JThread *thread;
    int count = 0;

    (void)user;
    for (thread = x1_script_debug_first_thread(); thread != 0 && count < WAIT_SLOTS;
         thread = x1_script_debug_next_thread(thread)) {
        X1DetectWait *w = &waits[count];
        const JavaMethod *method;

        if ((thread->flags & JTHREAD_FLAG_FAULTED) || !(thread->flags & JTHREAD_FLAG_RUNNABLE) ||
            !(thread->flags & JTHREAD_FLAGS_BUSY))
            continue;
        w->thread = thread;
        w->wait_kind = thread->wait_kind & JTHREAD_WAIT_KIND_MASK;
        if (!watched_wait(w->wait_kind))
            continue;
        w->target = thread->wait_target.object;
        w->parameter = thread->wait_parameter;
        method = x1_script_debug_current_method(thread, 0);
        snprintf(w->what, sizeof(w->what), "a %s thread in %s.%s", x1_script_debug_kind_name(thread->kind),
                 x1_script_debug_class_name(method), x1_script_debug_method_name(method));
        count++;
    }
    x1_detect_waits_step(context->frame, game_time_runs(), waits, count);
}

/* ---- A scene that does nothing ----
 *
 * A script holds the scene (an event, or a script that holds the player in the field), and its
 * scripts call no native for a minute of game time while nothing asks the player for anything
 * (no thread waits for a window) and no movie plays: every thread waits for something that does
 * not come. With the player in control nothing has to happen, and a menu screen or a pause
 * screen stops the game's time (game_time_runs): the minute starts again when the scene goes on.
 * An automated run with end=1 has its own stall rule (x1_run_report.c), and it ends earlier,
 * when the player gets control. */

#define STALL_FRAMES SECONDS(60)

static struct {
    uint64_t frame;
    unsigned long calls;
    uint64_t quiet;
    int event_id;
    int reported;
} sStall;

void x1_detect_stall_step(uint64_t frame, int in_scene, unsigned long native_calls, int player_asked, int movie,
                          int event_id) {
    uint64_t elapsed = frames_since(frame, sStall.frame);

    sStall.frame = frame;
    if (event_id != sStall.event_id) {
        sStall.event_id = event_id;
        sStall.reported = 0;
        sStall.quiet = 0;
    }
    if (!in_scene || player_asked || movie || native_calls != sStall.calls) {
        sStall.calls = native_calls;
        sStall.quiet = 0;
        return;
    }
    sStall.quiet += elapsed;
    if (sStall.quiet >= STALL_FRAMES && !sStall.reported) {
        sStall.reported = 1;
        zdbg_problem(&kStall, "scene %s%04d: no script native was called for %llu s",
                     (event_id & 0x10000000) ? "ev" : "cf", event_id & 0xFFFF,
                     (unsigned long long)(sStall.quiet / 30u));
    }
}

/* A thread that waits for a window waits for the player. */
static int player_asked(void) {
    const JThread *thread;

    for (thread = x1_script_debug_first_thread(); thread != 0; thread = x1_script_debug_next_thread(thread)) {
        if ((thread->flags & JTHREAD_FLAG_RUNNABLE) && (thread->flags & JTHREAD_FLAGS_BUSY) &&
            (thread->wait_kind & JTHREAD_WAIT_KIND_MASK) == JTHREAD_WAIT_COMPONENT)
            return 1;
    }
    return 0;
}

static void check_stall(void *user, const ZdbgDetectorContext *context) {
    /* Only a scene that a script holds is watched: with the player in control nothing has to happen. */
    int held = x1_debug_gate_wait_reason() != 0;

    (void)user;
    x1_detect_stall_step(context->frame, held && game_time_runs(), sNativeCalls, player_asked(), x1_movie_stream_open(),
                         x1_GameLoopState.current_event_id);
}

/* ---- A scene that never finishes loading ----
 *
 * The file layer has a read or a stream in progress for 20 s of game time without a break,
 * outside movies. */

#define LOAD_FRAMES SECONDS(20)

static struct {
    uint64_t frame;
    uint64_t busy;
    int reported;
} sLoad;

void x1_detect_load_step(uint64_t frame, int in_scene, int reading, int movie, int event_id) {
    uint64_t elapsed = frames_since(frame, sLoad.frame);

    sLoad.frame = frame;
    if (!in_scene || !reading || movie) {
        sLoad.busy = 0;
        sLoad.reported = 0;
        return;
    }
    /* A read starts at one frame, as at 30 frames a second, and not at the logic frames since the
     * last check: after a reset those are all of them. */
    sLoad.busy = sLoad.busy != 0 ? sLoad.busy + elapsed : 1;
    if (sLoad.busy >= LOAD_FRAMES && !sLoad.reported) {
        sLoad.reported = 1;
        zdbg_problem(&kLoad, "scene %s%04d: the file layer has been reading for %llu s",
                     (event_id & 0x10000000) ? "ev" : "cf", event_id & 0xFFFF, (unsigned long long)(sLoad.busy / 30u));
    }
}

static void check_load(void *user, const ZdbgDetectorContext *context) {
    (void)user;
    x1_detect_load_step(context->frame, 1, x1_xglCdReading(), x1_movie_stream_open(),
                        x1_GameLoopState.current_event_id);
}

/* ---- A battle that does not go on ----
 *
 * The enemies' turn began and for a minute of game time no turn, command, effect or settlement
 * followed: the battle waits for something that does not come (register entry D1 shows such a
 * case, an effect that never ends). After a turn of the party the battle may wait for the
 * person's command, so only an enemy turn is watched. */

#define BATTLE_STALL_FRAMES SECONDS(60)

static struct {
    uint64_t progress;
    int reported;
} sBattle;

void x1_detect_battle_step(uint64_t frame, int in_battle, uint64_t progress_frame, int turn_side, int stage,
                           int monster_set) {
    if (progress_frame != sBattle.progress) {
        sBattle.progress = progress_frame;
        sBattle.reported = 0;
    }
    if (!in_battle || turn_side != 1 || frame < progress_frame || sBattle.reported)
        return;
    if (frame - progress_frame >= BATTLE_STALL_FRAMES) {
        sBattle.reported = 1;
        zdbg_problem(&kBattle,
                     "battle on stage %d with monster set %d: nothing went on for %llu s after an enemy turn began",
                     stage, monster_set, (unsigned long long)((frame - progress_frame) / 30u));
    }
}

static void check_battle(void *user, const ZdbgDetectorContext *context) {
    (void)user;
    x1_detect_battle_step(context->frame, x1_GameLoopState.kind == GAME_MODE_BATTLE, x1_detect_battle_progress_frame(),
                          x1_detect_battle_turn_side(), x1_GameLoopState.encount.map_number,
                          x1_GameLoopState.encount.monster_set_number);
}

/* ---- Heaps and pools of the original ---- */

#define HEAP_CLOSE 0.9

static const char *const kHeapNames[X1_HEAP_COUNT] = {"the script heap", "the work area"};
static const char *const kPoolNames[X1_POOL_COUNT] = {"the characters (actors)", "the effect schedulers",
                                                      "the effect lines", "the effect particles"};
static int sHeapReported[X1_HEAP_COUNT];
static int sPoolReported[X1_POOL_COUNT];
static int sPoolEvent[X1_POOL_COUNT];

void x1_detect_heap_step(int heap, double used, double limit) {
    if (heap < 0 || heap >= X1_HEAP_COUNT || limit <= 0.0)
        return;
    if (used >= limit * HEAP_CLOSE && !sHeapReported[heap]) {
        sHeapReported[heap] = 1;
        zdbg_problem(&kHeap, "%s: %.0f of %.0f bytes in use (%.0f %%)", kHeapNames[heap], used, limit,
                     100.0 * used / limit);
    }
}

void x1_detect_pool_step(int pool, int event_id, int in_use, int limit) {
    if (pool < 0 || pool >= X1_POOL_COUNT || limit <= 0)
        return;
    if (event_id != sPoolEvent[pool]) {
        sPoolEvent[pool] = event_id;
        sPoolReported[pool] = 0;
    }
    if (in_use >= limit && !sPoolReported[pool]) {
        sPoolReported[pool] = 1;
        zdbg_problem(&kPool, "%s: all %d in use in scene %s%04d", kPoolNames[pool], limit,
                     (event_id & 0x10000000) ? "ev" : "cf", event_id & 0xFFFF);
    }
}

static int actors_in_use(void) {
    int i, count = 0;

    for (i = 0; i < ACTOR_COUNT; i++) {
        if (x1_actor[i].inUseId != 0)
            count++;
    }
    return count;
}

static void heap_usage(int heap, double *used, double *limit) {
    if (heap == X1_HEAP_SCRIPT) {
        *used = (double)x1_script_heap_used();
        *limit = (double)x1_xheap_limit();
    } else {
        *used = (double)x1_work_area_used();
        *limit = (double)WORK_AREA_SIZE;
    }
}

static void pool_usage(int pool, int *in_use, int *limit) {
    X1EffectCounts effects;

    if (pool == X1_POOL_ACTORS) {
        *in_use = actors_in_use();
        *limit = ACTOR_COUNT;
        return;
    }
    x1_sefGetCounts(&effects);
    switch (pool) {
    case X1_POOL_EFFECTS:
        *in_use = effects.schedulers;
        *limit = SEF_SCHEDULER_COUNT;
        break;
    case X1_POOL_EFFECT_LINES:
        *in_use = effects.lines;
        *limit = SEF_LINE_COUNT;
        break;
    default:
        *in_use = X1_EFFECT_PARTICLE_HANDLES - effects.freeParticles;
        *limit = X1_EFFECT_PARTICLE_HANDLES;
        break;
    }
}

static void check_limits(void *user, const ZdbgDetectorContext *context) {
    int i;

    (void)user;
    (void)context;
    for (i = 0; i < X1_HEAP_COUNT; i++) {
        double used, limit;

        heap_usage(i, &used, &limit);
        x1_detect_heap_step(i, used, limit);
    }
    if (x1_GameLoopState.scheduler == 0)
        return;
    for (i = 0; i < X1_POOL_COUNT; i++) {
        int in_use, limit;

        pool_usage(i, &in_use, &limit);
        x1_detect_pool_step(i, x1_GameLoopState.current_event_id, in_use, limit);
    }
}

static double watch_heap(void *user) {
    double used, limit;

    heap_usage((int)(intptr_t)user, &used, &limit);
    return used;
}

static double watch_pool(void *user) {
    int in_use, limit;

    if (x1_GameLoopState.scheduler == 0 && (int)(intptr_t)user != X1_POOL_ACTORS)
        return 0.0;
    pool_usage((int)(intptr_t)user, &in_use, &limit);
    return (double)in_use;
}

/* ---- Invalid and runaway values ----
 *
 * The original's float unit has no infinity and no NaN: such a value in a position of the port
 * is a fault of the port, reported at once. A position beyond a million units for a second
 * means a character or a camera has run away. Other members are checked for invalid numbers
 * only: the console's float results (register entry A5) put its largest number in some of
 * them, the view matrix of a camera for one. */

#define RUNAWAY_LIMIT 1.0e6f
#define RUNAWAY_FRAMES 30
#define VALUE_SLOTS (ACTOR_COUNT + 32)

static struct {
    int event_id;
    unsigned char nan_reported[2][VALUE_SLOTS];
    unsigned char runaway_reported[2][VALUE_SLOTS];
    unsigned char far_now[2][VALUE_SLOTS];    /* far on this turn */
    unsigned char far_frames[2][VALUE_SLOTS]; /* logic frames far on every turn that checked it */
    uint64_t far_frame[2][VALUE_SLOTS];       /* the logic frame counted last in far_frames */
} sValues;

static void values_scene(int event_id) {
    if (event_id != sValues.event_id) {
        memset(&sValues, 0, sizeof(sValues));
        sValues.event_id = event_id;
    }
}

int x1_detect_values(uint64_t frame, int kind, int index, const char *member, const float *values, int count,
                     int event_id, int positions) {
    int i, sound = 1, far = 0;

    values_scene(event_id);
    if (kind < 0 || kind > 1 || index < 0 || index >= VALUE_SLOTS)
        return 1;
    for (i = 0; i < count; i++) {
        if (!isfinite(values[i])) {
            sound = 0;
            if (!sValues.nan_reported[kind][index]) {
                sValues.nan_reported[kind][index] = 1;
                zdbg_problem(&kNan, "%s %d: %s[%d] is %s", kind ? "camera" : "character", index, member, i,
                             isnan(values[i]) ? "NaN" : "infinite");
            }
            return 0;
        }
        if (positions && fabsf(values[i]) > RUNAWAY_LIMIT)
            far = 1;
    }
    if (far) {
        /* The second is counted in logic frames, this one included: above the logic rate several
         * turns see the same logic frame, and only the first of them counts it. */
        if (sValues.far_frames[kind][index] == 0 || sValues.far_frame[kind][index] != frame) {
            if (sValues.far_frames[kind][index] < 255)
                sValues.far_frames[kind][index]++;
            sValues.far_frame[kind][index] = frame;
        }
        sValues.far_now[kind][index] = 1;
        if (sValues.far_frames[kind][index] >= RUNAWAY_FRAMES && !sValues.runaway_reported[kind][index]) {
            sValues.runaway_reported[kind][index] = 1;
            zdbg_problem(&kRunaway, "%s %d: %s is beyond %.0f units for %d frames (%g, %g, %g)",
                         kind ? "camera" : "character", index, member, (double)RUNAWAY_LIMIT, RUNAWAY_FRAMES,
                         (double)values[0], count > 1 ? (double)values[1] : 0.0, count > 2 ? (double)values[2] : 0.0);
        }
        sound = 0;
    }
    return sound;
}

/* A turn that finds a value near again ends its count. A turn that checks nothing (no scene runs)
 * neither counts nor ends it, as at 30 frames a second. */
void x1_detect_values_end_turn(void) {
    int kind, index;

    for (kind = 0; kind < 2; kind++) {
        for (index = 0; index < VALUE_SLOTS; index++) {
            if (!sValues.far_now[kind][index])
                sValues.far_frames[kind][index] = 0;
            sValues.far_now[kind][index] = 0;
        }
    }
}

static void check_values(void *user, const ZdbgDetectorContext *context) {
    int event_id = x1_GameLoopState.current_event_id;
    int i, studio, row;

    (void)user;
    if (x1_GameLoopState.scheduler == 0)
        return;
    for (i = 0; i < ACTOR_COUNT; i++) {
        const Actor *actor = &x1_actor[i];

        if (actor->inUseId == 0)
            continue;
        x1_detect_values(context->frame, 0, i, "position", &actor->position.x, 3, event_id, 1);
        x1_detect_values(context->frame, 0, i, "velocity", &actor->velocity.x, 3, event_id, 0);
        x1_detect_values(context->frame, 0, i, "rotation", &actor->rotation.x, 3, event_id, 0);
        x1_detect_values(context->frame, 0, i, "global position", &actor->globalPosition.x, 3, event_id, 1);
    }
    for (studio = 0; studio < 4; studio++) {
        const StudioCamera *camera = x1_xglStudioSelectGetActiveCamera(studio);

        if (camera == 0)
            continue;
        x1_detect_values(context->frame, 1, studio * 8, "position", &camera->position.vector.x, 3, event_id, 1);
        x1_detect_values(context->frame, 1, studio * 8, "rotation", &camera->rotation.vector.x, 3, event_id, 0);
        for (row = 0; row < 4; row++)
            x1_detect_values(context->frame, 1, studio * 8, "view matrix", camera->viewMatrix[row], 4, event_id, 0);
    }
    x1_detect_values_end_turn();
}

/* ---- A fall out of the place ----
 *
 * In the field with the player in control, the player's height keeps moving away from the last
 * floor found under the player for three seconds and is far from it. Events move characters
 * freely and are not watched. */

#define FALL_FRAMES 90
#define FALL_DISTANCE 2000.0f

static struct {
    int event_id;
    uint64_t frame;  /* the logic frame of the last check */
    uint64_t frames; /* logic frames the player has kept moving away */
    float last_gap;
    int reported;
} sFall;

void x1_detect_fall_step(uint64_t frame, int in_control, int event_id, float height, float ground) {
    float gap = fabsf(height - ground);
    uint64_t elapsed = frames_since(frame, sFall.frame);

    if (event_id != sFall.event_id) {
        memset(&sFall, 0, sizeof(sFall));
        sFall.event_id = event_id;
    }
    sFall.frame = frame;
    if (!in_control || !isfinite(gap)) {
        sFall.frames = 0;
        sFall.last_gap = 0.0f;
        return;
    }
    /* The height is compared once per logic frame, on the turn on which the count of logic frames
     * moves on: the other turns of a logic frame show the player part of the way along it. A fall
     * starts at one frame, as at 30 frames a second, and not at the logic frames since the last
     * check: after a reset those are all of them. */
    if (elapsed == 0)
        return;
    if (gap > sFall.last_gap && gap > 1.0f)
        sFall.frames = sFall.frames != 0 ? sFall.frames + elapsed : 1;
    else
        sFall.frames = 0;
    sFall.last_gap = gap;
    if (sFall.frames >= FALL_FRAMES && gap >= FALL_DISTANCE && !sFall.reported) {
        sFall.reported = 1;
        zdbg_problem(&kFell, "scene %s%04d: the player is %.0f units from the last floor and still moving away",
                     (event_id & 0x10000000) ? "ev" : "cf", event_id & 0xFFFF, (double)gap);
    }
}

static void check_fall(void *user, const ZdbgDetectorContext *context) {
    const Actor *player = x1_GameLoopState.controlled_actor;
    int in_control;

    (void)user;
    in_control = x1_GameLoopState.scheduler != 0 && player != 0 && x1_debug_gate_wait_reason() == 0 &&
                 !(x1_GameLoopState.flags & GAME_FLAG_PAUSE);
    x1_detect_fall_step(context->frame, in_control, x1_GameLoopState.current_event_id,
                        in_control ? player->position.y : 0.0f, in_control ? player->translate_y : 0.0f);
}

/* ---- A soft lock ----
 *
 * In the field or an event, not paused, nothing loading and no movie, a script holds the player
 * (the player is not in control) and nothing asks the player for anything (no window waits for
 * an answer): the person pressed directions and other buttons at least ten times in all, and
 * for 30 s nothing changed: no character or camera moved, no script thread went on, the scene
 * and the game's flags stayed. With the player in control, buttons that do nothing (Circle
 * with nobody to talk to) are no sign of a lock: the recorded route presses them for 26 s. */

#define SOFTLOCK_FRAMES SECONDS(30)
#define SOFTLOCK_PRESSES 10

static struct {
    uint64_t frame;
    uint64_t signature;
    uint64_t still;
    int presses, direction_presses, button_presses;
    int reported;
} sSoft;

static int bit_count(unsigned value) {
    int count = 0;

    for (; value != 0; value &= value - 1)
        count++;
    return count;
}

void x1_detect_softlock_step(uint64_t frame, int field, unsigned buttons_pressed, unsigned directions_pressed,
                             uint64_t signature) {
    uint64_t elapsed = frames_since(frame, sSoft.frame);

    sSoft.frame = frame;
    if (!field || signature != sSoft.signature) {
        sSoft.signature = signature;
        sSoft.still = 0;
        sSoft.presses = sSoft.direction_presses = sSoft.button_presses = 0;
        sSoft.reported = 0;
        return;
    }
    /* The time in logic frames; the presses as the check hands them, each read of the pad once. */
    sSoft.still += elapsed;
    sSoft.direction_presses += bit_count(directions_pressed);
    sSoft.button_presses += bit_count(buttons_pressed);
    sSoft.presses = sSoft.direction_presses + sSoft.button_presses;
    if (sSoft.still >= SOFTLOCK_FRAMES && sSoft.presses >= SOFTLOCK_PRESSES && sSoft.direction_presses > 0 &&
        sSoft.button_presses > 0 && !sSoft.reported) {
        sSoft.reported = 1;
        zdbg_problem(&kSoftlock, "%d presses (%d of directions) in %llu s and nothing in the scene changed",
                     sSoft.presses, sSoft.direction_presses, (unsigned long long)(sSoft.still / 30u));
    }
}

static uint64_t mix(uint64_t hash, const void *bytes, size_t size) {
    const unsigned char *b = bytes;
    size_t i;

    for (i = 0; i < size; i++)
        hash = (hash ^ b[i]) * 0x100000001B3ull;
    return hash;
}

/* Everything a person could see change, and the scripts' progress. */
static uint64_t scene_signature(void) {
    uint64_t hash = 0xCBF29CE484222325ull;
    const JThread *thread;
    int i, studio;

    hash = mix(hash, &x1_GameLoopState.current_event_id, sizeof(x1_GameLoopState.current_event_id));
    hash = mix(hash, &x1_GameLoopState.kind, sizeof(x1_GameLoopState.kind));
    hash = mix(hash, &x1_GameLoopState.flags, sizeof(x1_GameLoopState.flags));
    for (i = 0; i < ACTOR_COUNT; i++) {
        const Actor *actor = &x1_actor[i];

        if (actor->inUseId == 0)
            continue;
        hash = mix(hash, &i, sizeof(i));
        hash = mix(hash, &actor->position, sizeof(float) * 3);
        hash = mix(hash, &actor->rotation, sizeof(float) * 3);
    }
    for (studio = 0; studio < 4; studio++) {
        const StudioCamera *camera = x1_xglStudioSelectGetActiveCamera(studio);

        if (camera != 0) {
            hash = mix(hash, &camera->position, sizeof(float) * 3);
            hash = mix(hash, &camera->rotation, sizeof(float) * 3);
        }
    }
    for (thread = x1_script_debug_first_thread(); thread != 0; thread = x1_script_debug_next_thread(thread)) {
        int frame_index = -1;
        const JavaMethod *method = x1_script_debug_current_method(thread, &frame_index);
        unsigned flags = thread->flags & (JTHREAD_FLAG_DONE | JTHREAD_FLAG_RUNNABLE | JTHREAD_FLAG_FAULTED);
        int kind = thread->wait_kind & JTHREAD_WAIT_KIND_MASK;

        hash = mix(hash, &thread, sizeof(thread));
        hash = mix(hash, &method, sizeof(method));
        hash = mix(hash, &flags, sizeof(flags));
        hash = mix(hash, &kind, sizeof(kind));
        if (thread->frames != 0 && frame_index >= 0 && frame_index < thread->frame_limit)
            hash = mix(hash, &thread->frames[frame_index].pc, sizeof(thread->frames[frame_index].pc));
    }
    return hash;
}

static void check_softlock(void *user, const ZdbgDetectorContext *context) {
    /* The render thread reads the game's pad record at the end of its pass in a round that holds
     * the start of a logic frame (xgl_render.c), and the record keeps that read on the rounds after
     * it. The turn after the round hands over the round's frame, so the presses count on the turn
     * whose handed frame holds a logic frame's start, once per read, at any frame rate. */
    int read = x1_xglStepHandedSpan().ticks != 0;
    int field;

    (void)user;
    field = game_time_runs() && !x1_xglCdReading() && x1_debug_gate_wait_reason() != 0 && !player_asked();
    x1_detect_softlock_step(context->frame, field, field && read ? x1_PadData[0].pressed : 0u,
                            field && read ? x1_PadData[0].direction_pressed : 0u, field ? scene_signature() : 0u);
}

/* ---- Sound voices ----
 *
 * A note that finds no free voice takes one that still sounds, or is dropped, in the original
 * driver as here. Only many of them in a second are worth a note: the person may miss a sound. */

#define VOICES_TAKEN_PER_SECOND 24u

static struct {
    uint64_t window_start;
    unsigned taken_at_start;
    int event_id;
    int reported;
} sVoices;

void x1_detect_voices_step(uint64_t frame) {
    unsigned taken = x1_detect_voices_taken_total();
    int event_id = x1_GameLoopState.current_event_id;

    if (event_id != sVoices.event_id) {
        sVoices.event_id = event_id;
        sVoices.reported = 0;
    }
    if (frame < sVoices.window_start || frame - sVoices.window_start >= SECONDS(1)) {
        sVoices.window_start = frame;
        sVoices.taken_at_start = taken;
        return;
    }
    if (taken - sVoices.taken_at_start >= VOICES_TAKEN_PER_SECOND && !sVoices.reported) {
        sVoices.reported = 1;
        zdbg_problem(&kVoices, "%u notes in one second found no free voice in scene %s%04d",
                     taken - sVoices.taken_at_start, (event_id & 0x10000000) ? "ev" : "cf", event_id & 0xFFFF);
    }
}

static void check_voices(void *user, const ZdbgDetectorContext *context) {
    (void)user;
    x1_detect_voices_step(context->frame);
}

static double watch_voices(void *user) {
    int i, count = 0;

    (void)user;
    for (i = 0; i < SSD_VOICE_COUNT; i++) {
        if (x1_SsdWork.voices[i].allocation.priority >= SSD_VOICE_PRIORITY_ACTIVE)
            count++;
    }
    return (double)count;
}

/* ---- Registration ---- */

void x1_detectors_reset(void) {
    memset(sWaits, 0, sizeof(sWaits));
    sWaitFrame = 0;
    memset(&sStall, 0, sizeof(sStall));
    memset(&sLoad, 0, sizeof(sLoad));
    memset(&sBattle, 0, sizeof(sBattle));
    memset(sHeapReported, 0, sizeof(sHeapReported));
    memset(sPoolReported, 0, sizeof(sPoolReported));
    memset(sPoolEvent, 0, sizeof(sPoolEvent));
    memset(&sValues, 0, sizeof(sValues));
    memset(&sFall, 0, sizeof(sFall));
    memset(&sSoft, 0, sizeof(sSoft));
    memset(&sVoices, 0, sizeof(sVoices));
    x1_detector_hooks_reset();
}

static void reset_detector(void *user) {
    (void)user;
    x1_detectors_reset();
}

/* The detectors, in the order of the registry. */
typedef struct DetectorEntry {
    const char *id;
    void (*check)(void *user, const ZdbgDetectorContext *context);
    void *user;
} DetectorEntry;

static const DetectorEntry kDetectors[] = {
    {"x1.script.guard", arm, &sHookIds[X1_HOOK_GUARD]},
    {"x1.script.no_yield", check_no_yield, &sHookIds[X1_HOOK_NO_YIELD]},
    {"x1.missing_native", arm, &sHookIds[X1_HOOK_NATIVE]},
    {"x1.save.read", arm, &sHookIds[X1_HOOK_SAVE]},
    {"x1.script.wait", check_waits, 0},
    {"x1.scene.stall", check_stall, 0},
    {"x1.scene.load", check_load, 0},
    {"x1.battle.stall", check_battle, 0},
    {"x1.limits", check_limits, 0},
    {"x1.values", check_values, 0},
    {"x1.fell", check_fall, 0},
    {"x1.softlock", check_softlock, 0},
    {"x1.sound.voices", check_voices, 0},
};

#define DETECTOR_COUNT ((int)(sizeof(kDetectors) / sizeof(kDetectors[0])))

static void add_detector(const DetectorEntry *entry) {
    ZdbgDetectorDesc d = {0};
    char key[64];

    /* The label's key is the id with "detector" in place of the game's prefix. */
    snprintf(key, sizeof(key), "x1.detector.%s", entry->id + 3);
    d.id = entry->id;
    d.label_key = key;
    d.audience = ZDBG_FOR_TESTER;
    d.period_turns = 1;
    d.check = entry->check;
    d.reset = reset_detector;
    d.user = entry->user;
    zdbg_add_detector(&d);
}

/* The developer action "x1.detectors name=ID on=0|1": switches one of the game's detectors, or
 * all of them with the name "all", from the command line or the console. */
static const ZdbgParam kSwitchParams[] = {
    {"name", ZDBG_PARAM_TEXT, 0, 0, 0, 0},
    {"on", ZDBG_PARAM_BOOL, 0, 0, 1, 0},
};

static int run_switch(void *user, const int *values, const char *const *texts, char *result, size_t size) {
    const char *name = texts[0];
    int i, count = 0;

    (void)user;
    for (i = 0; i < DETECTOR_COUNT; i++) {
        if (name[0] == 0 || strcmp(name, "all") == 0 || strcmp(name, kDetectors[i].id) == 0) {
            zdbg_detector_set_enabled(kDetectors[i].id, values[1] != 0);
            count++;
        }
    }
    if (count == 0) {
        snprintf(result, size, "The game has no detector %s.", name);
        return Z_ERROR_NOT_FOUND;
    }
    snprintf(result, size, "%d of the game's detectors switched %s.", count, values[1] ? "on" : "off");
    return Z_OK;
}

static void add_switch_action(void) {
    ZdbgActionDesc a = {0};

    a.id = "x1.detectors";
    a.label_key = "Switch the game's detectors";
    a.help_key = "x1.detectors name=x1.softlock on=0 switches one detector off; name=all switches all of them.";
    a.audience = ZDBG_FOR_DEVELOPER;
    a.params = kSwitchParams;
    a.param_count = 2;
    a.safe_point = ZDBG_AT_ANY_FRAME;
    a.run = run_switch;
    zdbg_add_action(&a);
}

static void add_watch(const char *id, const char *label_key, ZdbgUnit unit, double limit, double (*get)(void *),
                      intptr_t which) {
    ZdbgWatchDesc w = {0};

    w.id = id;
    w.label_key = label_key;
    w.group = ZDBG_GROUP_STATE;
    w.unit = unit;
    w.limit = limit;
    w.warn_at = limit * HEAP_CLOSE;
    w.error_at = limit;
    w.get = get;
    w.user = (void *)which;
    zdbg_add_watch(&w);
}

void x1_detectors_register(void) {
    int i;

    x1_detectors_hook_natives();
    for (i = 0; i < DETECTOR_COUNT; i++)
        add_detector(&kDetectors[i]);
    add_switch_action();

    add_watch("x1.script_heap", "x1.watch.script_heap", ZDBG_UNIT_BYTES, (double)x1_xheap_limit(), watch_heap,
              X1_HEAP_SCRIPT);
    add_watch("x1.work_area", "x1.watch.work_area", ZDBG_UNIT_BYTES, (double)WORK_AREA_SIZE, watch_heap, X1_HEAP_WORK);
    add_watch("x1.actors", "x1.watch.actors", ZDBG_UNIT_COUNT, ACTOR_COUNT, watch_pool, X1_POOL_ACTORS);
    add_watch("x1.effects", "x1.watch.effects", ZDBG_UNIT_COUNT, SEF_SCHEDULER_COUNT, watch_pool, X1_POOL_EFFECTS);
    add_watch("x1.effect_lines", "x1.watch.effect_lines", ZDBG_UNIT_COUNT, SEF_LINE_COUNT, watch_pool,
              X1_POOL_EFFECT_LINES);
    add_watch("x1.particles", "x1.watch.particles", ZDBG_UNIT_COUNT, X1_EFFECT_PARTICLE_HANDLES, watch_pool,
              X1_POOL_PARTICLES);
    add_watch("x1.voices", "x1.watch.voices", ZDBG_UNIT_COUNT, SSD_VOICE_COUNT, watch_voices, 0);
}
