/* The field's movers between two logic frames (main/field_step.c) at picture rates above the logic
 * rate, on made-up actors and map units in the order of the field loop (x1_Game, GameModeCfMain):
 * the records begin, the player's mover runs, the scripts write, the camera reads the player, the
 * map units run their own updates and are marked, and the transforms are shown along the logic
 * frame, then the pieces that start no logic frame advance them. The pieces are the step service's (zohar/zstep.h).
 *
 *   - The upper lift of cf1510, ridden down from cf1490 (ST1510, Mapunits.idle): on its first
 *     logic frame the script moves the player from the entrance, far below, onto the lift, and
 *     it writes the player and the lift on every logic frame, down by 0.553 on the first and a
 *     little less on each one after. The player is written after its motion update, under the
 *     look-at sequence from the second logic frame on. The first logic frame is a jump, under
 *     the player's own mover. On the second the player makes the move of the lift, which moved
 *     on the first logic frame too: it rides the lift and is no placement, and from then on the
 *     player and the game camera are shown on the lift on every picture.
 *   - A carry that sets off from rest at full speed, with the lift under the actor setting off
 *     in the same logic frame, is placed on its first logic frame only and shown along every
 *     logic frame after it.
 *   - An actor put elsewhere twice, back or across, is placed on both logic frames.
 *   - A jump is a placement. After it the actor counts as at rest, so the first step after it
 *     that no moving map unit makes is a placement too, also beside a moving lift and with a
 *     unit that a script puts where the actor is. A jump onto a moving lift is placed and the
 *     ride after it is not, also when the lift's own update carries the player. When a script
 *     writes the player before the lift's own update moves the lift, the first step after the
 *     jump stays a placement, as on main: the camera looks at that move while the
 *     lift has not moved yet.
 *
 * The scripts write the player and the lift as Chr.setTranslate and Unit.setTranslate do: they
 * record the write (x1_ActStepScriptTransform, x1_UnitStepScriptTransform), and what a script
 * writes in one logic frame and not in the one before shows at once.
 *
 * field_step.c is compiled into the test: the actor table, the map units, the step and the game
 * loop state are the test's, and the motion update poses nothing. No game data is read. */
#include "main/act_1.h"
#include "main/act_2.h"
#include "main/exm_2.h"
#include "main/field_step.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/xgl_thread.h"
#include "zohar/zstep.h"
#include "ztest.h"

#include <math.h>
#include <string.h>

#undef printf

#define LOGIC_RATE 29970     /* millihertz */
#define FIELD_STEP_JUMP 2.0f /* main/game.c */

Actor x1_actor[ACTOR_COUNT];
MapUnitRecord x1_MapUnit[MAP_UNIT_COUNT];
ZstepPiece x1_Step;
GameLoopState x1_GameLoopState;

void x1_ACT_updateMotionLogic(Actor *actor) {
    (void)actor;
}

void x1_ACT_updateMotionShown(Actor *actor) {
    (void)actor;
}

/* The script's write of a position, as the natives record it (main/chr.c, main/unit.c). */
extern void x1_ActStepScriptTransform(const Actor *x1_actor, unsigned int mask);
extern void x1_UnitStepScriptTransform(const MapUnitRecord *unit, unsigned int mask);
#define SCRIPT_POSITION 0x07u

static Actor *player;
static MapUnitRecord *lift;
static int owner;
static Vector4 camera; /* where the game camera looks: the player as the picture shows it */

/* A new scene with the player and the lift at fresh identities, so that no record of a scene
 * before goes on. */
static void scene(unsigned int picture_millihertz, float x, float y, float z, float lift_y) {
    int i;

    memset(x1_actor, 0, sizeof(x1_actor));
    memset(x1_MapUnit, 0, sizeof(x1_MapUnit));
    for (i = 0; i < MAP_UNIT_COUNT; i++)
        x1_MapUnit[i].serial = -1;
    owner++;
    player = &x1_actor[0];
    player->number = 0;
    player->inUseId = owner;
    player->position.x = x;
    player->position.y = y;
    player->position.z = z;
    player->scale.x = player->scale.y = player->scale.z = 1.0f;
    lift = &x1_MapUnit[0];
    lift->serial = owner;
    lift->position.x = x;
    lift->position.y = lift_y;
    lift->position.z = z;
    lift->scale.x = lift->scale.y = lift->scale.z = 1.0f;
    x1_GameLoopState.kind = GAME_MODE_CF_MAIN;
    zstep_set_rates(LOGIC_RATE, picture_millihertz);
}

/* Chr.setTranslate on the player and Unit.setTranslate on the lift. */
static void script_put_player(float x, float y, float z) {
    player->position.x = x;
    player->position.y = y;
    player->position.z = z;
    x1_ActStepScriptTransform(player, SCRIPT_POSITION);
}

static void script_put_lift(float x, float y, float z) {
    lift->position.x = x;
    lift->position.y = y;
    lift->position.z = z;
    x1_UnitStepScriptTransform(lift, SCRIPT_POSITION);
}

/* What runs in the logic frames of a test: from which logic frame on the look-at sequence moves
 * the player instead of its own steps, what the scripts write in each, and what the lift's own
 * update does after the camera has read the player (x1_MAP_updateUnit), 0 for nothing. */
typedef struct {
    int sequence_from;
    void (*scripts)(int frame);
    void (*unit_update)(int frame);
} Story;

/* One logic frame on the piece that starts it. Returns whether the player was placed. */
static int logic_frame(const Story *story, int frame) {
    int placed;

    x1_FieldStepTick();
    x1_ActStepBeginAll(FIELD_STEP_JUMP);
    x1_ActStepBegin(player);
    if (frame < story->sequence_from) {
        /* x1_GameCfPlayerMove: the player's own steps are taken on every piece. */
        x1_ActStepCancel(player);
    }
    x1_ActStepMotion(player);
    story->scripts(frame);
    x1_ActStepShownPosition(player, &camera);
    x1_UnitStepBegin(lift);
    if (story->unit_update != 0)
        story->unit_update(frame);
    x1_UnitStepMark(lift);
    placed = x1_ActStepPlaced(player);
    x1_FieldStepShow();
    return placed;
}

/* One rendered frame: its pieces. Counts the logic frames it starts in frame and the player's
 * placements in placed. */
static void picture(const Story *story, int *frame, int *placed) {
    ZstepPiece pieces[2];
    const int count = zstep_frame_begin(pieces);
    int i;

    for (i = 0; i < count; i++) {
        x1_Step = pieces[i];
        if (x1_Step.tick) {
            *placed += logic_frame(story, *frame);
            (*frame)++;
        } else {
            x1_FieldStepPiece();
            x1_ActStepShownPosition(player, &camera);
        }
    }
}

/* ST1510's ride down: l7 = 2 * (33.2 / 120 / 120) * (120 - l3) on logic frame l3, with the player
 * written one above the lift, at its place. */
static void upper_lift(int frame) {
    const float frames = 120.0f;
    const float pace = 33.2f / frames / frames;
    float step;

    if (frame >= 120)
        return;
    step = 2.0f * pace * (frames - (float)frame);
    script_put_player(lift->position.x, lift->position.y - step + 1.0f, lift->position.z);
    script_put_lift(lift->position.x, lift->position.y - step, lift->position.z);
}

static void test_upper_lift(unsigned int picture_millihertz) {
    const Story story = {1, upper_lift, 0};
    int frame = 0;
    int placed = 0;
    int off = 0;
    int pictures = 0;

    /* The entrance of cf1510 lies 160 below the lift's place at the top. The first logic frame,
     * the teleport, is the player's own mover's: its pictures are not checked. */
    scene(picture_millihertz, 0.0f, 0.0f, -14.0f, 160.0f);
    while (frame < 124) {
        picture(&story, &frame, &placed);
        if (frame >= 2 && frame <= 121) {
            pictures++;
            if (fabsf(player->position.y - lift->position.y - 1.0f) > 1e-4f ||
                fabsf(camera.y - lift->position.y - 1.0f) > 1e-4f)
                off++;
        }
    }
    printf("upper lift at %.2f pictures a second: %d placements, %d of %d pictures off the lift from the second "
           "logic frame on\n",
           picture_millihertz / 1000.0, placed, off, pictures);
    ZTEST_CHECK_EQ(placed, 0);
    ZTEST_CHECK_EQ(off, 0);
}

/* From logic frame 2 on, 30 logic frames of 0.6 down. */
static void carry_from_rest(int frame) {
    if (frame < 2 || frame >= 32)
        return;
    script_put_player(player->position.x, player->position.y - 0.6f, player->position.z);
    script_put_lift(lift->position.x, lift->position.y - 0.6f, lift->position.z);
}

static void test_carry_from_rest(void) {
    const Story story = {0, carry_from_rest, 0};
    int frame = 0;
    int placed = 0;
    int off = 0;

    scene(120000, 0.0f, 101.0f, 0.0f, 100.0f);
    while (frame < 34) {
        picture(&story, &frame, &placed);
        if (frame >= 4 && fabsf(player->position.y - lift->position.y - 1.0f) > 1e-4f)
            off++;
    }
    printf("a carry from rest at 0.6 a logic frame: %d placements, %d pictures off the lift from its second "
           "logic frame on\n",
           placed, off);
    ZTEST_CHECK_EQ(placed, 1);
    ZTEST_CHECK_EQ(off, 0);
}

/* Logic frames 2 and 3 put the player elsewhere: by put_first, then by put_second. */
static Vector4 put_first;
static Vector4 put_second;

static void put_twice(int frame) {
    const Vector4 *way = frame == 2 ? &put_first : frame == 3 ? &put_second : 0;

    if (way != 0)
        script_put_player(player->position.x + way->x, player->position.y, player->position.z + way->z);
}

static int placed_twice(float x1, float z1, float x2, float z2) {
    const Story story = {0, put_twice, 0};
    int frame = 0;
    int placed = 0;

    put_first.x = x1;
    put_first.z = z1;
    put_second.x = x2;
    put_second.z = z2;
    scene(120000, 0.0f, 0.0f, 0.0f, 100.0f);
    while (frame < 6)
        picture(&story, &frame, &placed);
    return placed;
}

static void test_placed_twice(void) {
    ZTEST_CHECK_EQ(placed_twice(1.0f, 0.0f, -1.0f, 0.0f), 2);
    ZTEST_CHECK_EQ(placed_twice(1.0f, 0.0f, 0.0f, 0.8f), 2);
}

/* Logic frame 2 puts the player 5 up and logic frame 3 moves it 0.6 aside, while the lift goes
 * down by 0.55 on every logic frame or, when the lift follows, is put where the player is. Or
 * logic frame 2 puts the player onto the moving lift and it rides from then on: written by the
 * script after the lift, by the lift's own update, or by the script where the lift's own update
 * is about to move the lift. */
enum { JUMP_THEN_STEP, JUMP_THEN_STEP_FOLLOWED, JUMP_ONTO_LIFT, JUMP_ONTO_LIFT_BY_UNIT, JUMP_ONTO_LIFT_BEFORE_UNIT };
static int jump_kind;

static void jump(int frame) {
    if (jump_kind == JUMP_ONTO_LIFT_BY_UNIT)
        return;
    if (jump_kind == JUMP_ONTO_LIFT_BEFORE_UNIT) {
        if (frame >= 2)
            script_put_player(player->position.x, lift->position.y - 0.55f + 1.0f, player->position.z);
        return;
    }
    if (jump_kind == JUMP_ONTO_LIFT) {
        script_put_lift(lift->position.x, lift->position.y - 0.55f, lift->position.z);
        if (frame >= 2)
            script_put_player(player->position.x, lift->position.y + 1.0f, player->position.z);
        return;
    }
    if (frame == 2)
        script_put_player(player->position.x, player->position.y + 5.0f, player->position.z);
    if (frame == 3)
        script_put_player(player->position.x + 0.6f, player->position.y, player->position.z);
    if (jump_kind == JUMP_THEN_STEP_FOLLOWED)
        script_put_lift(player->position.x, player->position.y - 1.0f, lift->position.z);
    else
        script_put_lift(lift->position.x, lift->position.y - 0.55f, lift->position.z);
}

/* The lift's own update, for the lift that moves itself. */
static void lift_update(int frame) {
    if (jump_kind != JUMP_ONTO_LIFT_BY_UNIT && jump_kind != JUMP_ONTO_LIFT_BEFORE_UNIT)
        return;
    lift->position.y -= 0.55f;
    if (jump_kind == JUMP_ONTO_LIFT_BY_UNIT && frame >= 2)
        player->position.y = lift->position.y + 1.0f;
}

/* Returns the placements, and in off the pictures with the player off the lift after the jump
 * onto it. */
static int jumped(int kind, int *off) {
    const Story story = {0, jump, lift_update};
    int frame = 0;
    int placed = 0;

    jump_kind = kind;
    *off = 0;
    scene(120000, 0.0f, 0.0f, 0.0f, kind == JUMP_THEN_STEP_FOLLOWED ? -1.0f : 100.0f);
    while (frame < 8) {
        picture(&story, &frame, &placed);
        if (frame >= 4 && fabsf(player->position.y - lift->position.y - 1.0f) > 1e-4f)
            (*off)++;
    }
    return placed;
}

static void test_jump(void) {
    int off;

    ZTEST_CHECK_EQ(jumped(JUMP_THEN_STEP, &off), 2);
    ZTEST_CHECK_EQ(jumped(JUMP_THEN_STEP_FOLLOWED, &off), 2);
    ZTEST_CHECK_EQ(jumped(JUMP_ONTO_LIFT, &off), 1);
    ZTEST_CHECK_EQ(off, 0);
    ZTEST_CHECK_EQ(jumped(JUMP_ONTO_LIFT_BY_UNIT, &off), 1);
    ZTEST_CHECK_EQ(off, 0);
    /* The scope of the ride test, not a cut that the picture wants: the move is looked at before
     * the lift has moved, so the first step after the jump is placed. */
    ZTEST_CHECK_EQ(jumped(JUMP_ONTO_LIFT_BEFORE_UNIT, &off), 2);
}

int main(void) {
    test_upper_lift(59940);
    test_upper_lift(120000);
    test_upper_lift(144000);
    test_upper_lift(240000);
    test_carry_from_rest();
    test_placed_twice();
    test_jump();
    ZTEST_END();
}
