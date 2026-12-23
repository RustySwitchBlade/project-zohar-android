/* The game's detectors (x1_detectors.h) and the reports of the original's defects
 * (x1_original_defect.h), without a window and without the game's data.
 *
 * Each detector is fed the case that must report and the case that must not, through its step
 * function (what the detector saw in one turn) or its hook, and the problems hub is read back:
 *   - a guard of the port, a script that never yields, a native without a function (also kept
 *     in the run report's list of missing natives), a save that
 *     cannot be read: each hook reports while its detector is on, and stops once the detector
 *     is switched off and its arming runs out
 *   - script waits for a character, a stalled scene, a load that does not end, a battle that does
 *     not go on after an enemy turn, the heaps and pools of the original, invalid and runaway
 *     positions, a fall, a soft lock, sounds that find no free voice
 *   - a stopped script is one problem, "script.stopped", and no defect of the original
 *   - a defect of the original reported with its register id is the problem "original.ID", a
 *     limit "limit.ID", and both are counted as before
 *   - the switch action turns every detector off and on
 * Every problem title and advice of the detectors has its English and its Spanish text. */
#include "x1_detectors.h"
#include "x1_original_defect.h"
#include "x1_overlay.h"
#include "x1_run_report.h"
#include "x1_script_mem.h"
#include "main/find_native_method.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/init_vm.h"
#include "main/jni.h"
#include "main/runtime.h"
#include "main/xgl_render.h"

#include "zohar/zdbg_content.h"
#include "zohar/zdbg_problems.h"
#include "zohar/zdbg_stand_in.h"
#include "zohar/zlog.h"
#include "zohar/zrt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef printf

#ifndef SOURCE_DIR
#define SOURCE_DIR "."
#endif

static int failures;
static int checks;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            printf("FAIL line %d: %s\n", __LINE__, #condition);                                                        \
        }                                                                                                              \
    } while (0)

/* Occurrences of a problem id so far, 0 when it never came. */
static int count_of(const char *id) {
    ZdbgProblemInfo info;
    int i;

    for (i = 0; zdbg_problem_info(i, &info); i++) {
        if (strcmp(info.id, id) == 0)
            return info.count;
    }
    return 0;
}

static void first_detail(const char *id, char *out, size_t size) {
    ZdbgProblemInfo info;
    int i;

    out[0] = 0;
    for (i = 0; zdbg_problem_info(i, &info); i++) {
        if (strcmp(info.id, id) == 0)
            zdbg_problem_detail(i, 0, out, size, 0);
    }
}

static void fresh(void) {
    zdbg_problems_clear();
    x1_detectors_reset();
}

/* One main turn of the program at a logic frame. */
static void turn(uint64_t frame) {
    ZdbgDetectorContext context = {0};

    context.frame = frame;
    context.deterministic = true;
    zdbg_detectors_run(&context);
}

/* ---- Hooks ---- */

static void test_hooks(void) {
    uint64_t now = zrt_clock_frame_count();
    JavaMethod method;
    SceneString name = {0};

    fresh();
    x1_detect_script_guard("peer reference 0x10 does not name an actor");
    CHECK(count_of("x1.script.guard") == 1);
    x1_detect_save_read_failed(3, 40000);
    CHECK(count_of("x1.save.read") == 1);

    /* A script that loops past the limit within one frame: reported once until the next turn. */
    memset(&method, 0, sizeof(method));
    name.bytes = "update";
    method.name = &name;
    x1_scriptLoopJumps = X1_SCRIPT_LOOP_JUMPS_LIMIT;
    x1_detect_script_no_yield(0, &method);
    x1_detect_script_no_yield(0, &method);
    CHECK(count_of("x1.script.no_yield") == 1);
    CHECK(x1_scriptLoopJumps == 0);

    /* Switched off: the turn no longer arms the hooks, and once the arming has run out (here at
     * once) they are silent. Switched on again: the next turn arms them. */
    turn(now);
    CHECK(zdbg_detector_set_enabled("x1.script.guard", false) == Z_OK);
    CHECK(zdbg_detector_set_enabled("x1.save.read", false) == Z_OK);
    CHECK(zdbg_detector_set_enabled("x1.script.no_yield", false) == Z_OK);
    x1_detectorHookArmedUntil[X1_HOOK_GUARD] = 0;
    x1_detectorHookArmedUntil[X1_HOOK_SAVE] = 0;
    x1_detectorHookArmedUntil[X1_HOOK_NO_YIELD] = 0;
    turn(now);
    x1_detect_script_guard("another refused request");
    x1_detect_save_read_failed(4, 40000);
    x1_detect_script_no_yield(0, &method);
    CHECK(count_of("x1.script.guard") == 1);
    CHECK(count_of("x1.save.read") == 1);
    CHECK(count_of("x1.script.no_yield") == 1);
    CHECK(zdbg_detector_set_enabled("x1.script.guard", true) == Z_OK);
    CHECK(zdbg_detector_set_enabled("x1.save.read", true) == Z_OK);
    CHECK(zdbg_detector_set_enabled("x1.script.no_yield", true) == Z_OK);
    turn(now);
    x1_detect_script_guard("a third refused request");
    x1_detect_script_no_yield(0, &method);
    CHECK(count_of("x1.script.guard") == 2);
    CHECK(count_of("x1.script.no_yield") == 2);
}

/* The native hook: a bound native is nothing, a native without a function is noted in the
 * report's list and reported. */
static void test_missing_native(void) {
    VMNativeHook hook = x1_setNativeHook(0);
    JavaMethod method;
    JavaClass owner;
    SceneString class_name = {0}, method_name = {0}, descriptor = {0};
    const char *name = 0;
    unsigned long count = 0;
    int list, i;

    x1_setNativeHook(hook);
    fresh();
    memset(&method, 0, sizeof(method));
    memset(&owner, 0, sizeof(owner));
    class_name.bytes = "xeno/util/Test";
    method_name.bytes = "nothing";
    descriptor.bytes = "()V";
    owner.name = &class_name;
    method.owner = &owner;
    method.name = &method_name;
    method.descriptor = &descriptor;
    CHECK(hook != 0);
    if (!hook)
        return;
    hook(0, &method, 0, 0, 1);
    CHECK(count_of("x1.missing_native") == 0);
    hook(0, &method, 0, 0, 0);
    hook(0, &method, 0, 0, 0);
    CHECK(count_of("x1.missing_native") == 2);
    list = zdbg_missing_list("missing_natives");
    for (i = 0; zdbg_missing_entry(list, i, &name, &count); i++) {
        if (strcmp(name, "Java_xeno_util_Test_nothing__") == 0)
            break;
    }
    CHECK(name != 0 && strcmp(name, "Java_xeno_util_Test_nothing__") == 0 && count == 2);
}

/* ---- Script faults and the original's defects ---- */

static void test_faults_and_defects(void) {
    uint64_t bugs = zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG);
    uint64_t limits = zdbg_assert_count(ZDBG_KIND_LIMIT);
    unsigned faults = x1_script_fault_count();
    char detail[256];

    fresh();
    x1_script_stopped("script Test.run at 12: array index 9 outside an array of 3");
    CHECK(count_of("script.stopped") == 1);
    CHECK(count_of("original.defect") == 0);
    CHECK(count_of("x1.script.guard") == 0);
    CHECK(zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG) == bugs);
    CHECK(x1_script_fault_count() == faults + 1);
    x1_script_fault("Input object with controller number %d", 7);
    CHECK(count_of("x1.script.guard") == 1);
    CHECK(count_of("script.stopped") == 1);
    CHECK(x1_script_fault_count() == faults + 2);
    CHECK(zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG) == bugs);

    X1_ORIGINAL_DEFECT(B5, "script: integer division by zero");
    X1_ORIGINAL_DEFECT(B5, "script: integer division by zero");
    X1_ORIGINAL_LIMIT(B3, "the script heap passed the size the game gave it");
    CHECK(count_of("original.B5") == 2);
    CHECK(count_of("limit.B3") == 1);
    CHECK(count_of("original.defect") == 0);
    CHECK(zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG) == bugs + 2);
    CHECK(zdbg_assert_count(ZDBG_KIND_LIMIT) == limits + 1);
    first_detail("original.B5", detail, sizeof(detail));
    CHECK(strncmp(detail, "B5: script: integer division by zero (", 38) == 0);
    /* A text without an id keeps the general problem. */
    zdbg_assert_fail(ZDBG_KIND_ORIGINAL_BUG, "x.c", 1, "a defect without an id");
    CHECK(count_of("original.defect") == 1);
}

/* ---- Script waits ---- */

static void test_waits(void) {
    X1DetectWait waits[2];
    uint64_t frame;
    char detail[256];
    int actor;
    int i;

    fresh();
    memset(waits, 0, sizeof(waits));
    waits[0].thread = &waits[0];
    waits[0].wait_kind = JTHREAD_WAIT_ACTOR_IDLE;
    waits[0].target = &actor;
    snprintf(waits[0].what, sizeof(waits[0].what), "a CHR thread in ST0210.walk");
    /* A wait for frames is not watched however long. */
    waits[1].thread = &waits[1];
    waits[1].wait_kind = JTHREAD_WAIT_FRAMES;
    waits[1].parameter = 1;
    for (frame = 1; frame <= 1790; frame++)
        x1_detect_waits_step(frame, 1, waits, 2);
    CHECK(count_of("x1.script.wait") == 0);
    /* Paused game time does not count. */
    for (; frame <= 2500; frame++)
        x1_detect_waits_step(frame, 0, waits, 2);
    CHECK(count_of("x1.script.wait") == 0);
    for (; frame <= 2520; frame++)
        x1_detect_waits_step(frame, 1, waits, 2);
    CHECK(count_of("x1.script.wait") == 1);
    first_detail("x1.script.wait", detail, sizeof(detail));
    CHECK(strstr(detail, "ST0210.walk") != 0);
    /* Reported once; a wait that ends and starts again counts from the start. */
    for (; frame <= 4000; frame++)
        x1_detect_waits_step(frame, 1, waits, 2);
    CHECK(count_of("x1.script.wait") == 1);
    x1_detect_waits_step(frame++, 1, waits, 0);
    for (; frame <= 5000; frame++)
        x1_detect_waits_step(frame, 1, waits, 1);
    CHECK(count_of("x1.script.wait") == 1);
    /* Above 30 frames a second the main turn comes several times in one logic frame (four at
     * 120): a minute is still 1800 logic frames. */
    fresh();
    for (frame = 1; frame < 1800; frame++) {
        for (i = 0; i < 4; i++)
            x1_detect_waits_step(frame, 1, waits, 1);
    }
    CHECK(count_of("x1.script.wait") == 0);
    x1_detect_waits_step(frame, 1, waits, 1);
    CHECK(count_of("x1.script.wait") == 1);
    /* A detector switched on again resets them all: a wait seen then starts at that turn, not at
     * the start of the session. */
    fresh();
    x1_detect_waits_step(5000, 1, waits, 1);
    CHECK(count_of("x1.script.wait") == 0);
}

/* ---- Stalled scene, load, battle ---- */

static void test_stalls(void) {
    uint64_t frame, start;
    unsigned long calls = 100;
    int i;

    fresh();
    /* Natives are called: no stall. */
    for (frame = 1; frame <= 2000; frame++)
        x1_detect_stall_step(frame, 1, calls++, 0, 0, 0x10001010);
    CHECK(count_of("x1.scene.stall") == 0);
    /* A window waits for the player: no stall however long. */
    for (; frame <= 4000; frame++)
        x1_detect_stall_step(frame, 1, calls, 1, 0, 0x10001010);
    CHECK(count_of("x1.scene.stall") == 0);
    /* A movie: no stall. */
    for (; frame <= 6000; frame++)
        x1_detect_stall_step(frame, 1, calls, 0, 1, 0x10001010);
    CHECK(count_of("x1.scene.stall") == 0);
    for (; frame <= 7900; frame++)
        x1_detect_stall_step(frame, 1, calls, 0, 0, 0x10001010);
    CHECK(count_of("x1.scene.stall") == 1);

    /* Overlay minigames (non-field overlay or RUNTIME_GAME_FLAG_MINIGAME) suppress x1.scene.stall. */
    {
        XglTaskScheduler sched;
        Actor player;
        JThread waiter;
        void *threads;
        char error[128];

        memset(&sched, 0, sizeof(sched));
        CHECK(zdbg_action_submit("x1.detectors name=all on=0", ZDBG_FROM_COMMAND_LINE, error, sizeof(error)) == Z_OK);
        CHECK(zdbg_action_submit("x1.detectors name=x1.scene.stall on=1", ZDBG_FROM_COMMAND_LINE, error,
                                 sizeof(error)) == Z_OK);
        zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);

        x1_GameLoopState.scheduler = &sched;
        x1_GameLoopState.kind = GAME_MODE_CF_MAIN;
        x1_GameLoopState.current_event_id = 0x210;
        x1_GameLoopState.flags = 0;

        /* Card game overlay (10): not field overlay, so stall does not fire. */
        fresh();
        x1_overlay_load(10);
        for (frame = 1; frame <= 2000; frame++)
            turn(frame);
        CHECK(count_of("x1.scene.stall") == 0);

        /* Field overlay (1) with RUNTIME_GAME_FLAG_MINIGAME set: stall does not fire. */
        fresh();
        x1_overlay_load(1);
        x1_GameLoopState.flags = RUNTIME_GAME_FLAG_MINIGAME;
        for (frame = 1; frame <= 2000; frame++)
            turn(frame);
        CHECK(count_of("x1.scene.stall") == 0);

        /* Field overlay (1) without minigame flag and without a player, a scene that a script holds:
         * stall fires after 60 s. */
        fresh();
        x1_GameLoopState.flags = 0;
        for (frame = 1; frame <= 2000; frame++)
            turn(frame);
        CHECK(count_of("x1.scene.stall") == 1);

        /* The player in control of the field: nothing has to happen, however long. */
        fresh();
        memset(&player, 0, sizeof(player));
        x1_GameLoopState.controlled_actor = &player;
        for (frame = 1; frame <= 4000; frame++)
            turn(frame);
        CHECK(count_of("x1.scene.stall") == 0);

        /* A script holds the player: watched, and reported after 60 s. */
        fresh();
        x1_GameLoopState.flags = GAME_FLAG_ENTERED_SCRIPT;
        for (frame = 1; frame <= 2000; frame++)
            turn(frame);
        CHECK(count_of("x1.scene.stall") == 1);

        /* A menu screen that the script opened (a shop, the U.M.N. mail) runs its own loop: not
         * reported however long. */
        fresh();
        x1_GameLoopState.flags = GAME_FLAG_ENTERED_SCRIPT | GAME_FLAG_UMN;
        for (frame = 1; frame <= 4000; frame++)
            turn(frame);
        CHECK(count_of("x1.scene.stall") == 0);

        /* An event holds the player too. */
        fresh();
        x1_GameLoopState.flags = 0;
        x1_GameLoopState.kind = GAME_MODE_CF_EVENT;
        x1_GameLoopState.current_event_id = 0x10001010;
        for (frame = 1; frame <= 2000; frame++)
            turn(frame);
        CHECK(count_of("x1.scene.stall") == 1);

        /* START in an event opens its pause screen, which waits for START or Triangle in a loop of
         * its own (PauseSkipCheck): no script runs and the play time stops, as in the field's pause,
         * but neither GAME_FLAG_PAUSE nor the mode says so. A pause of minutes is not reported. The
         * minute starts again when the event goes on, and an event that then does nothing is
         * reported a minute later. */
        fresh();
        x1_sRender.scene_disabled = 1;
        for (frame = 1; frame <= 4000; frame++)
            turn(frame);
        CHECK(count_of("x1.scene.stall") == 0);
        x1_sRender.scene_disabled = 0;
        for (start = frame; frame < start + 1799; frame++)
            turn(frame);
        CHECK(count_of("x1.scene.stall") == 0);
        turn(frame);
        CHECK(count_of("x1.scene.stall") == 1);

        /* The script waits share that game time: a thread that waits for the game's state while
         * the pause screen is up has waited no game time, and its minute goes on with the event. */
        CHECK(zdbg_action_submit("x1.detectors name=x1.script.wait on=1", ZDBG_FROM_COMMAND_LINE, error,
                                 sizeof(error)) == Z_OK);
        zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
        fresh();
        memset(&waiter, 0, sizeof(waiter));
        waiter.flags = JTHREAD_FLAG_RUNNABLE | JTHREAD_FLAG_WAITING;
        waiter.wait_kind = JTHREAD_WAIT_GAME;
        threads = x1_jthreadTop;
        x1_jthreadTop = &waiter;
        x1_sRender.scene_disabled = 1;
        for (frame = 1; frame <= 4000; frame++)
            turn(frame);
        CHECK(count_of("x1.script.wait") == 0);
        x1_sRender.scene_disabled = 0;
        for (start = frame; frame < start + 1798; frame++)
            turn(frame);
        CHECK(count_of("x1.script.wait") == 0);
        turn(frame);
        CHECK(count_of("x1.script.wait") == 1);
        x1_jthreadTop = threads;

        x1_GameLoopState.scheduler = 0;
        x1_GameLoopState.controlled_actor = 0;
        x1_GameLoopState.kind = 0;
        x1_GameLoopState.current_event_id = 0;
        x1_GameLoopState.flags = 0;
        CHECK(zdbg_action_submit("x1.detectors name=all on=1", ZDBG_FROM_COMMAND_LINE, error, sizeof(error)) == Z_OK);
        zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
        fresh();
    }

    /* Loads: reads that end, then a read that does not. */
    for (frame = 1; frame <= 3000; frame++)
        x1_detect_load_step(frame, 1, frame % 100 < 90, 0, 0x210);
    CHECK(count_of("x1.scene.load") == 0);
    for (; frame <= 3700; frame++)
        x1_detect_load_step(frame, 1, 1, frame < 3200, 0x210);
    CHECK(count_of("x1.scene.load") == 0);
    for (; frame <= 3900; frame++)
        x1_detect_load_step(frame, 1, 1, 0, 0x210);
    CHECK(count_of("x1.scene.load") == 1);

    /* Battles: after the party's turn the battle waits for the person; after an enemy turn it
     * must go on. */
    x1_detect_battle_event(X1_BATTLE_EVENT_UNIT, 0);
    x1_detect_battle_event(X1_BATTLE_EVENT_TURN, 0);
    for (frame = 1; frame <= 3000; frame++)
        x1_detect_battle_step(frame, 1, 0, x1_detect_battle_turn_side(), 40, 2);
    CHECK(count_of("x1.battle.stall") == 0);
    x1_detect_battle_event(X1_BATTLE_EVENT_TURN, 1);
    CHECK(x1_detect_battle_turn_side() == 1);
    for (frame = 100; frame <= 1800; frame++)
        x1_detect_battle_step(frame, 1, 100, 1, 40, 2);
    CHECK(count_of("x1.battle.stall") == 0);
    for (; frame <= 2000; frame++)
        x1_detect_battle_step(frame, 0, 100, 1, 40, 2);
    CHECK(count_of("x1.battle.stall") == 0);
    for (; frame <= 2000 + 10; frame++)
        x1_detect_battle_step(frame, 1, 100, 1, 40, 2);
    CHECK(count_of("x1.battle.stall") == 1);
    x1_detect_battle_event(X1_BATTLE_EVENT_SETTLEMENT, 0);
    CHECK(x1_detect_battle_turn_side() == -1);
    /* A battle that the enemies win in their own turn ends without a settlement, and the next
     * battle is one from its first frame on, before its units come: the end of the battle
     * forgets the enemy turn, which minutes later is not taken for a stall of the next one. */
    fresh();
    x1_detect_battle_event(X1_BATTLE_EVENT_TURN, 1);
    x1_detect_battle_end();
    CHECK(x1_detect_battle_turn_side() == -1);
    start = x1_detect_battle_progress_frame();
    for (frame = start; frame <= start + 4000; frame++)
        x1_detect_battle_step(frame, 0, x1_detect_battle_progress_frame(), x1_detect_battle_turn_side(), 40, 2);
    for (; frame <= start + 4100; frame++)
        x1_detect_battle_step(frame, 1, x1_detect_battle_progress_frame(), x1_detect_battle_turn_side(), 21, 0);
    CHECK(count_of("x1.battle.stall") == 0);
    /* An enemy turn of that battle that nothing follows: reported once, after a minute. */
    x1_detect_battle_event(X1_BATTLE_EVENT_TURN, 1);
    start = frame;
    for (; frame < start + 1800; frame++)
        x1_detect_battle_step(frame, 1, start, x1_detect_battle_turn_side(), 21, 0);
    CHECK(count_of("x1.battle.stall") == 0);
    for (; frame <= start + 3600; frame++)
        x1_detect_battle_step(frame, 1, start, x1_detect_battle_turn_side(), 21, 0);
    CHECK(count_of("x1.battle.stall") == 1);

    /* Above 30 frames a second the main turn comes several times in one logic frame (four at
     * 120): a minute without a native is still 1800 logic frames, and 20 s of reading 600. */
    fresh();
    x1_detect_stall_step(0, 1, calls, 0, 0, 0x10001010);
    for (frame = 1; frame < 1800; frame++) {
        for (i = 0; i < 4; i++)
            x1_detect_stall_step(frame, 1, calls, 0, 0, 0x10001010);
    }
    CHECK(count_of("x1.scene.stall") == 0);
    x1_detect_stall_step(frame, 1, calls, 0, 0, 0x10001010);
    CHECK(count_of("x1.scene.stall") == 1);
    for (frame = 1; frame < 600; frame++) {
        for (i = 0; i < 4; i++)
            x1_detect_load_step(frame, 1, 1, 0, 0x210);
    }
    CHECK(count_of("x1.scene.load") == 0);
    x1_detect_load_step(frame, 1, 1, 0, 0x210);
    CHECK(count_of("x1.scene.load") == 1);
    /* A detector switched on again resets them all: a read seen then starts at that turn. */
    fresh();
    x1_detect_load_step(5000, 1, 1, 0, 0x210);
    CHECK(count_of("x1.scene.load") == 0);
}

/* ---- Heaps, pools, values, fall, soft lock, voices ---- */

static void test_limits_and_values(void) {
    float sound[4] = {120.0f, -40.0f, 3000.0f, 1.0f};
    float far[3] = {2.0e6f, 0.0f, 0.0f};
    float bad[3] = {1.0f, 0.0f, 0.0f};
    float largest[4] = {3.4e38f, 0.0f, 0.0f, 1.0f};
    uint64_t logic = 0; /* the logic frame of each turn */
    int frame, i;

    fresh();
    x1_detect_heap_step(X1_HEAP_SCRIPT, 400000.0, 524288.0);
    CHECK(count_of("x1.heap.close") == 0);
    x1_detect_heap_step(X1_HEAP_SCRIPT, 480000.0, 524288.0);
    x1_detect_heap_step(X1_HEAP_SCRIPT, 490000.0, 524288.0);
    CHECK(count_of("x1.heap.close") == 1);
    x1_detect_pool_step(X1_POOL_ACTORS, 0x210, 63, 64);
    CHECK(count_of("x1.pool.full") == 0);
    x1_detect_pool_step(X1_POOL_ACTORS, 0x210, 64, 64);
    x1_detect_pool_step(X1_POOL_ACTORS, 0x210, 64, 64);
    CHECK(count_of("x1.pool.full") == 1);
    x1_detect_pool_step(X1_POOL_ACTORS, 0x230, 64, 64);
    CHECK(count_of("x1.pool.full") == 2);

    CHECK(x1_detect_values(++logic, 0, 3, "position", sound, 3, 0x210, 1) == 1);
    /* The console's largest number in a matrix is no runaway. */
    for (frame = 0; frame < 60; frame++) {
        x1_detect_values(++logic, 1, 0, "view matrix", largest, 4, 0x210, 0);
        x1_detect_values_end_turn();
    }
    CHECK(count_of("x1.runaway") == 0);
    /* Far for less than a second, then for a second. */
    for (frame = 0; frame < 20; frame++) {
        x1_detect_values(++logic, 0, 5, "position", far, 3, 0x210, 1);
        x1_detect_values_end_turn();
    }
    x1_detect_values_end_turn();
    CHECK(count_of("x1.runaway") == 0);
    for (frame = 0; frame < 40; frame++) {
        x1_detect_values(++logic, 0, 5, "position", far, 3, 0x210, 1);
        x1_detect_values_end_turn();
    }
    CHECK(count_of("x1.runaway") == 1);
    bad[1] = nanf("");
    CHECK(x1_detect_values(logic, 0, 7, "velocity", bad, 3, 0x210, 0) == 0);
    CHECK(x1_detect_values(logic, 0, 7, "velocity", bad, 3, 0x210, 0) == 0);
    CHECK(count_of("x1.nan") == 1);
    bad[1] = INFINITY;
    CHECK(x1_detect_values(logic, 1, 0, "position", bad, 3, 0x210, 1) == 0);
    CHECK(count_of("x1.nan") == 2);

    /* The fall: an event moves the player freely, a jump comes back, a fall goes on. */
    for (frame = 0; frame < 200; frame++)
        x1_detect_fall_step(++logic, 0, 0x210, -100.0f * (float)frame, 0.0f);
    for (frame = 0; frame < 60; frame++)
        x1_detect_fall_step(++logic, 1, 0x210, (float)(frame < 30 ? frame : 60 - frame) * 20.0f, 0.0f);
    CHECK(count_of("x1.fell") == 0);
    for (frame = 0; frame < 120; frame++)
        x1_detect_fall_step(++logic, 1, 0x210, -50.0f * (float)frame, 0.0f);
    CHECK(count_of("x1.fell") == 1);

    /* Above 30 frames a second the main turn comes several times in one logic frame (four at
     * 120): a runaway is still 30 logic frames far away, and a fall 90 logic frames of moving
     * away, also when the turns between show the player part of the way along a logic frame. */
    fresh();
    for (logic = 1; logic < 30; logic++) {
        for (i = 0; i < 4; i++) {
            x1_detect_values(logic, 0, 5, "position", far, 3, 0x210, 1);
            x1_detect_values_end_turn();
        }
    }
    CHECK(count_of("x1.runaway") == 0);
    x1_detect_values(logic, 0, 5, "position", far, 3, 0x210, 1);
    CHECK(count_of("x1.runaway") == 1);
    for (logic = 1; logic < 90; logic++) {
        for (i = 0; i < 4; i++)
            x1_detect_fall_step(logic, 1, 0x210, -50.0f * ((float)logic + 0.25f * (float)i), 0.0f);
    }
    CHECK(count_of("x1.fell") == 0);
    x1_detect_fall_step(logic, 1, 0x210, -50.0f * (float)logic, 0.0f);
    CHECK(count_of("x1.fell") == 1);
    /* A turn that checks no values (no scene runs) neither counts a far position nor ends its
     * count, as at 30 frames a second: 20 logic frames far, 100 unchecked, and far again reports
     * on the thirtieth logic frame far. */
    fresh();
    for (logic = 1; logic <= 20; logic++) {
        x1_detect_values(logic, 0, 5, "position", far, 3, 0x210, 1);
        x1_detect_values_end_turn();
    }
    for (logic = 121; logic < 130; logic++) {
        x1_detect_values(logic, 0, 5, "position", far, 3, 0x210, 1);
        x1_detect_values_end_turn();
    }
    CHECK(count_of("x1.runaway") == 0);
    x1_detect_values(logic, 0, 5, "position", far, 3, 0x210, 1);
    CHECK(count_of("x1.runaway") == 1);
}

static void test_softlock_and_voices(void) {
    uint64_t frame;
    int i;

    fresh();
    /* Presses with something changing, then presses of only one kind, then too few. */
    for (frame = 1; frame <= 1200; frame++)
        x1_detect_softlock_step(frame, 1, frame % 30 == 0 ? 0x20 : 0, frame % 40 == 0 ? 0x1 : 0, frame / 50);
    CHECK(count_of("x1.softlock") == 0);
    for (; frame <= 2400; frame++)
        x1_detect_softlock_step(frame, 1, frame % 30 == 0 ? 0x20 : 0, 0, 7);
    CHECK(count_of("x1.softlock") == 0);
    for (; frame <= 3600; frame++)
        x1_detect_softlock_step(frame, 1, frame == 3000 ? 0x20 : 0, frame == 3100 ? 0x1 : 0, 8);
    CHECK(count_of("x1.softlock") == 0);
    /* Outside the field: nothing. */
    for (; frame <= 4800; frame++)
        x1_detect_softlock_step(frame, 0, frame % 30 == 0 ? 0x20 : 0, frame % 40 == 0 ? 0x1 : 0, 9);
    CHECK(count_of("x1.softlock") == 0);
    for (; frame <= 6000; frame++)
        x1_detect_softlock_step(frame, 1, frame % 30 == 0 ? 0x20 : 0, frame % 40 == 0 ? 0x1 : 0, 10);
    CHECK(count_of("x1.softlock") == 1);
    /* Above 30 frames a second the main turn comes several times in one logic frame (four at
     * 120): 30 s are still 900 logic frames. The check hands a read of the pad once, on the turn
     * after it, which at 120 frames a second is the last turn before the count of logic frames
     * moves on: its presses count there, and six presses are not ten. */
    fresh();
    x1_detect_softlock_step(0, 1, 0, 0, 11);
    for (frame = 1; frame < 900; frame++) {
        for (i = 0; i < 4; i++)
            x1_detect_softlock_step(frame, 1, i == 3 && frame % 100 == 0 ? 0x20 : 0,
                                    i == 3 && frame % 150 == 0 ? 0x1 : 0, 11);
    }
    CHECK(count_of("x1.softlock") == 0);
    x1_detect_softlock_step(frame, 1, 0, 0, 11);
    CHECK(count_of("x1.softlock") == 1);
    fresh();
    x1_detect_softlock_step(0, 1, 0, 0, 12);
    for (frame = 1; frame <= 1200; frame++) {
        for (i = 0; i < 4; i++)
            x1_detect_softlock_step(frame, 1, i == 3 && frame % 300 == 0 ? 0x20 : 0,
                                    i == 3 && frame % 500 == 0 ? 0x1 : 0, 12);
    }
    CHECK(count_of("x1.softlock") == 0);

    /* Voices: a few notes take a sounding voice, then very many in one second. */
    for (frame = 1; frame <= 90; frame++) {
        if (frame % 10 == 0)
            x1_detect_voice_taken(0);
        x1_detect_voices_step(frame);
    }
    CHECK(count_of("x1.sound.voices") == 0);
    for (; frame <= 120; frame++) {
        for (i = 0; i < 3; i++)
            x1_detect_voice_taken(frame % 2);
        x1_detect_voices_step(frame);
    }
    CHECK(count_of("x1.sound.voices") == 1);
}

/* ---- Registration, the switch, the texts ---- */

static char *read_file(const char *path) {
    FILE *file = fopen(path, "rb");
    char *data;
    long size;

    if (!file)
        return 0;
    fseek(file, 0, SEEK_END);
    size = ftell(file);
    fseek(file, 0, SEEK_SET);
    data = malloc((size_t)size + 1);
    if (data && fread(data, 1, (size_t)size, file) != (size_t)size) {
        free(data);
        data = 0;
    }
    if (data)
        data[size] = 0;
    fclose(file);
    return data;
}

static void test_registration_and_texts(void) {
    static const char *const kProblems[] = {"x1.script.guard", "x1.script.no_yield", "x1.script.wait", "x1.scene.stall",
                                            "x1.scene.load",   "x1.battle.stall",    "x1.heap.close",  "x1.pool.full",
                                            "x1.nan",          "x1.runaway",         "x1.fell",        "x1.softlock",
                                            "x1.sound.voices", "x1.missing_native",  "x1.save.read"};
    static const char *const kDetectorIds[] = {
        "script.guard", "script.no_yield", "missing_native", "save.read", "script.wait", "scene.stall", "scene.load",
        "battle.stall", "limits",          "values",         "fell",      "softlock",    "sound.voices"};
    char *english = read_file(SOURCE_DIR "/app/lang/en.toml");
    char *spanish = read_file(SOURCE_DIR "/app/lang/es.toml");
    char key[96], error[128];
    size_t i;

    zdbg_content_clear();
    x1_detectors_register();
    CHECK(zdbg_detector_set_enabled("x1.softlock", false) == Z_OK);
    CHECK(zdbg_detector_set_enabled("x1.nothing", false) == Z_ERROR_NOT_FOUND);
    CHECK(zdbg_watch_find("x1.actors") >= 0 && zdbg_watch_find("x1.script_heap") >= 0);
    CHECK(zdbg_action_submit("x1.detectors name=all on=0", ZDBG_FROM_COMMAND_LINE, error, sizeof(error)) == Z_OK);
    CHECK(zdbg_action_submit("x1.detectors name=x1.fell on=1", ZDBG_FROM_COMMAND_LINE, error, sizeof(error)) == Z_OK);
    zdbg_actions_run_pending(ZDBG_AT_ANY_FRAME);
    {
        ZdbgActionRecord record;
        int n = zdbg_action_record_count();

        CHECK(n >= 2 && zdbg_action_record(n - 2, &record) && record.status == Z_OK &&
              strstr(record.result, "13 of the game's detectors switched off") != 0);
        CHECK(zdbg_action_record(n - 1, &record) && record.status == Z_OK &&
              strstr(record.result, "1 of the game's detectors switched on") != 0);
    }
    zdbg_content_clear();

    CHECK(english != 0 && spanish != 0);
    if (!english || !spanish)
        return;
    for (i = 0; i < sizeof(kProblems) / sizeof(kProblems[0]); i++) {
        snprintf(key, sizeof(key), "\"x1.problem.%s\"", kProblems[i]);
        CHECK(strstr(english, key) != 0 && strstr(spanish, key) != 0);
        snprintf(key, sizeof(key), "\"x1.problem.%s.advice\"", kProblems[i]);
        CHECK(strstr(english, key) != 0 && strstr(spanish, key) != 0);
    }
    for (i = 0; i < sizeof(kDetectorIds) / sizeof(kDetectorIds[0]); i++) {
        snprintf(key, sizeof(key), "\"x1.detector.%s\"", kDetectorIds[i]);
        CHECK(strstr(english, key) != 0 && strstr(spanish, key) != 0);
    }
    free(english);
    free(spanish);
}

int main(void) {
    zdbg_content_clear();
    x1_detectors_register();
    test_hooks();
    test_missing_native();
    test_faults_and_defects();
    test_waits();
    test_stalls();
    test_limits_and_values();
    test_softlock_and_voices();
    test_registration_and_texts();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
