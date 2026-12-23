/*
 * Episode III: the point that the player character looks at, also with a person nearby whose place has no model
 * for it.
 */
#include "common.h"
#include "shared.h"
#include "main/rg_dispmodel.h"
#include "main/xenoActor.h"
#include "zohar/zdbg_problems.h"
#include "zohar/zlog.h"
#include "ztest.h"

#include <string.h>

void x3_playerFocusTargetUpdate(RgDispModel *actor);

static RgDispModel player, person;
static XenoActor player_actor, person_actor;
static Matrix4 matrices[30];
static s32 human_skeleton;
static int focus_count;
static Vector4 focus;

static int problem_count_of(const char *id) {
    ZdbgProblemInfo info;
    int i;

    for (i = 0; zdbg_problem_info(i, &info); i++) {
        if (strcmp(info.id, id) == 0) {
            return info.count;
        }
    }
    return 0;
}

/* The unit list, the facing and the model's own functions, replaced: one person, in front of the player. */
RgDispModel *x3_RgDispModelNextByKind(s32 kinds, RgDispModel *previous) {
    (void)kinds;
    return previous == 0 ? &person : 0;
}

f32 x3_actorFacingError(XenoActor *actor, const Vector4 *point) {
    (void)actor;
    (void)point;
    return 0.0f;
}

s32 x3_xrgObjectHasHumanSkeleton(XenoActor *self) {
    (void)self;
    return human_skeleton;
}

void x3_XenoActorSetFocusTarget(XenoActor *actor, Vector4 *focusPoint) {
    ZTEST_CHECK(actor == &player_actor);
    focus = *focusPoint;
    focus_count++;
}

int main(void) {
    player.modelFlags = 0x400000;
    player.actor = &player_actor;
    person.modelFlags = 0x80;
    person.position.x = 1.0f;

    /* A person without an actor: nothing to look at and no defect reported. */
    x3_playerFocusTargetUpdate(&player);
    ZTEST_CHECK_EQ(focus_count, 0);
    ZTEST_CHECK_EQ((int)zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG), 0);

    /* A person whose actor has no model: nothing to look at and B58 is reported. */
    person.actor = &person_actor;
    x3_playerFocusTargetUpdate(&player);
    ZTEST_CHECK_EQ(focus_count, 0);
    ZTEST_CHECK_EQ((int)zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG), 1);
    ZTEST_CHECK_EQ(problem_count_of("original.B58"), 1);

    /* With a non-human model: the translation of matrix 1, y times 1.7, at the actor's position. */
    person_actor.pGlobalMat = (void *)matrices;
    matrices[1][3][0] = 2.0f;
    matrices[1][3][1] = 10.0f;
    person_actor.position.x = 1.0f;
    x3_playerFocusTargetUpdate(&player);
    ZTEST_CHECK_EQ(focus_count, 1);
    ZTEST_CHECK_EQ((int)focus.x, 3);
    ZTEST_CHECK_EQ((int)(focus.y + 0.5f), 17);
    ZTEST_CHECK_EQ((int)zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG), 1);

    /* With a human skeleton: the translation of matrix 29 (unscaled y), at the actor's position. */
    human_skeleton = 1;
    matrices[29][3][0] = 4.0f;
    matrices[29][3][1] = 6.0f;
    x3_playerFocusTargetUpdate(&player);
    ZTEST_CHECK_EQ(focus_count, 2);
    ZTEST_CHECK_EQ((int)focus.x, 5);
    ZTEST_CHECK_EQ((int)focus.y, 6);
    ZTEST_CHECK_EQ((int)zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG), 1);

    ZTEST_END();
}
