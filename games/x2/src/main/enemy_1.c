#include "common.h"
#include "main/get_ladder.h"
#include "main/enemy_1.h"
#include "main/set_motion.h"
#include "main/pause_menu_page_uwamono.h"
#include "main/pad.h"
#include "shared.h"
#include "main/get.h"
#include "main/game_data.h"
#include "main/game_camera.h"
#include "main/xenoActor.h"
#include "main/xgl_font.h"
#include "main/xgl_2.h"
#include "main/xgl_render.h"
#include "main/undulate.h"
#include "main/init_uwamono_sys.h"
#include "main/enemy_system_init.h"
#include "main/sef.h"
#include "main/se_bank_load.h"
#include "x2_cheats.h"

/*
 * Starts a motion on the actor of one slot. A motion below 16 indexes the
 * state's motion table; the value splits into a mode slot (value / 100) and a
 * mode (value % 100). The actor is re-set to the channel value 4.0 and given
 * the mode unless it already holds that slot and mode.
 */
/*
 * Copies the point into the record's position when it lies within 0.1 of the
 * record and the mode is 1. Returns 0 when the point is out of reach, else 1.
 */

/*
 * Sets up the state of one slot. The record key decides whether state flag 1 is set,
 * two random byte sets are drawn from the pause and threat cycles, the
 * probe is reset and moved to the record's probe radius, and the slot enters
 * action 12.
 */
void x2_Enemy_Init(int slotIndex) {
    UwamonoRecord *record;
    UwamonoState *state;
    struct XenoActor *actor;
    MapCollisionObject *probe;
    s16 i;

    record = &x2_uwamonoRecords[slotIndex];
    actor = x2_uwamonoRecords[slotIndex].body.actor;
    state = x2_uwamonoRecords[slotIndex].body.motions;

    actor->direction.y = actor->rotation.y;
    if ((u32)(record->key - 0x18000) < 0x101F) {
        state->flags |= 1;
    } else {
        state->flags &= ~1;
    }
    i = 0;
    for (; i < 8; i++) {
        state->pickRow[1][i] = 0;
        state->pickRow[0][i] = 0;
    }
    state->pickIndex[0] = 0;
    state->pickIndex[1] = 0;
    if (state->pauseCycle == 1) {
        state->pauseCycle = 2;
    }
    if (state->threatCycle == 1) {
        state->threatCycle = 2;
    }
    if (state->pauseCycle >= 8) {
        state->pauseCycle = 7;
    }
    if (state->threatCycle >= 8) {
        state->threatCycle = 7;
    }
    if (state->pauseCycle != 0) {
        state->pickRow[0][x2_Get_Rnd(1, state->pauseCycle) % 8] = 1;
    }
    if (state->threatCycle != 0) {
        state->pickRow[1][x2_Get_Rnd(1, state->threatCycle) % 8] = 1;
    }
    probe = &actor->collision;
    x2_Enemy_ActionReady(slotIndex, 12);
    state->timer = 0;
    state->timerLimit = 0;
    x2_UnduParamInit(probe);
    actor->collision.flags = 2;
    actor->collision.probeEnabled = 2;
    {
        float radius = record->extent.x;

        actor->collision.radius = radius;
    }
    x2_UnduCheck(&actor->position, 0, &actor->collision);
    state->routeIndex = 0;
    state->stunTime = 0;
}

/*
 * Advances the action timer of one slot. When the timer reaches its limit the
 * actor drops flag 0x800000 and Enemy_ActionReady enters action 6 if state flag 1
 * is set, otherwise action 5.
 */
void x2_Enemy_Damage_Explosion(int slotIndex) {
    UwamonoBody *slot;
    UwamonoState *state;
    struct XenoActor *actor;
    u16 timer;
    int flagBit;

    slot = &x2_uwamonoRecords[slotIndex].body;
    state = slot->motions;
    actor = slot->actor;
    timer = state->timer;
    state->timer = (u16)(timer + 1);
    if ((s16)timer < state->timerLimit) {
        return;
    }
    actor->enemyFlags &= 0xFF7FFFFF;
    flagBit = 1;
    if (state->reactionFlags & flagBit) {
        x2_Enemy_ActionReady(slotIndex, 6);
        return;
    }
    /* PORT: Cheats — enemies ignore you: return to calm threat/homing instead of pursue. */
    if (x2_cheat_enemies_ignore() && (state->flags & 1)) {
        x2_Enemy_ActionReady(slotIndex, UWAMONO_MODE_THREAT);
        x2_Homing_Search(slotIndex);
        return;
    }
    x2_Enemy_ActionReady(slotIndex, 5);
}

/*
 * Counts down the stun time of one slot. When the count is no longer positive
 * the slot leaves the stun: its state flag 1 and actor flag 0x01000000 are
 * cleared, the effect record is released, and the slot returns to action 2.
 */
void x2_Enemy_Stiff(int slotIndex) {
    UwamonoBody *slot;
    UwamonoState *state;
    struct XenoActor *actor;
    int remaining;

    slot = &x2_uwamonoRecords[slotIndex].body;
    state = slot->motions;
    actor = slot->actor;
    remaining = state->stunTime - 1;
    state->stunTime = (u16)remaining;
    if ((s16)remaining <= 0) {
        state->stunTime = 0;
        state->reactionFlags &= 0xFE;
        actor->enemyFlags &= 0xFEFFFFFF;
        x2_sefDeleteEffectCf(state->effect);
        state->effect = 0;
        x2_Homing_Search(slotIndex);
        x2_Enemy_ActionReady(slotIndex, 2);
    }
}

/*
 * Advances the action timer of one slot and turns its actor toward the current
 * record. When the timer reaches its limit the slot enters action 5. The actor's
 * moving angle is then set from its position toward uwamonoRecords[uwamonoCurrentIndex].
 */
void x2_Enemy_Found(int slotIndex) {
    UwamonoState *state;
    struct XenoActor *actor;
    u16 timer;

    actor = x2_uwamonoRecords[slotIndex].body.actor;
    state = x2_uwamonoRecords[slotIndex].body.motions;
    timer = state->timer;
    state->timer = (u16)(timer + 1);
    if ((s16)timer >= state->timerLimit) {
        x2_Enemy_ActionReady(slotIndex, 5);
    }
    actor->direction.y = x2_Get_Angle(&actor->position, &x2_uwamonoRecords[x2_uwamonoCurrentIndex].position);
}

/* Declared without a prototype: Enemy_Chase passes the slot index, the definition takes none. */
extern const char x2_enemyCountDebugText[];
extern const char x2_enemyRandomDebugText[];
extern const float x2_uwamonoPi;
extern const float x2_enemyRouteHalfPi;
extern const char x2_enemySightingDebugFormat[];
extern const char x2_enemyNewTargetDebugFormat[];
extern const char x2_enemyAddDebugText[];
extern const char x2_uwamonoDebugText[];
extern const char x2_goStraightDebugText[];
extern const char x2_enemyDistanceDebugFormat[];

/*
 * Moves one slot toward its focus record along the ring of move points. While the
 * slot has a focus, the current move point is taken from the ring head and the
 * sweep and move tests choose the next point; without a focus the slot follows
 * the nearest route point and turns to face the focus record.
 */
void x2_Enemy_Chase(int slotIndex) {
    UwamonoRecord *record;
    Vector4 *ringCursor;
    struct XenoActor *actor;
    UwamonoState *state;
    DoublewordAlignedVector4 startPosition;
    Vector4 hit;
    Vector4 crossPoint;
    struct {
        int r, g, b, a;
    } color;
    DoublewordAlignedVector4 squarePoint;
    DoublewordAlignedVector4 destination;
    float speed;
    float dist;
    float limit;
    int crossResult;
    int moveResult;
    const char *fmt;

    record = &x2_uwamonoRecords[slotIndex];
    actor = x2_uwamonoRecords[slotIndex].body.actor;
    state = x2_uwamonoRecords[slotIndex].body.motions;

    if (x2_gameWork.fadeTimer > 0) {
        x2_Enemy_After_Battle(slotIndex);
        return;
    }
    x2_uwamonoDrawPursuitDebug(slotIndex);

    if (record->parent != -1) {
        state->chaseTarget = state->path[state->pathStep];
        destination = state->chaseTarget;
        if (x2_TM_Check_Before_Eyes(slotIndex, state->pursuitSpeed + 0.1f) == 0) {
            x2_XenoActorSetBlendFrames(actor, 4.0f);
            x2_XenoActorSetBlendLocal(actor);
            actor->motion[0].speed = 1.0f;
            x2_XenoActorCheckMode(actor, 0);
            return;
        }
    } else {
        destination = x2_uwamonoRecords[state->focusIndex].position;
    }

    dist = x2_Get_Distance(&actor->position, (&state->chaseTarget));
    if (dist >= 1.0f) {
        speed = state->pursuitSpeed * 3.0f;
        if (record->parent != -1) {
            speed = speed * 8.0f;
        }
    } else {
        speed = state->pursuitSpeed;
        if (record->parent != -1) {
            speed = speed * 16.0f;
        }
    }

    startPosition = actor->position;
    x2_Check_Undu(slotIndex, &actor->position, &destination, state->id, state->groundId, &hit, 0);
    crossResult = x2_CrossPointUwamono(&actor->position, &destination, actor->radius, &crossPoint);
    if (__builtin_fabsf(hit.x - destination.x) < 0.01f && __builtin_fabsf(hit.z - destination.z) < 0.01f &&
        crossResult == 0) {
        state->chaseTarget = destination;
        fmt = x2_enemySightingDebugFormat;
        x2_xglFontDebugPrintf(8, 100, fmt, (double)state->chaseTarget.x, (double)state->chaseTarget.y,
                           (double)state->chaseTarget.z);
    } else if (crossResult == 1) {
        if (x2_Check_MoveSquare(&destination, &actor->position, &squarePoint, actor->radius, state->id) == 1) {
            state->chaseTarget = squarePoint;
            x2_xglFontDebugPrintf(8, 112, x2_uwamonoDebugText);
        }
    } else {
        if (x2_Check_MoveSquare(&destination, &actor->position, &squarePoint, actor->radius, state->id) == 1) {
            state->chaseTarget = squarePoint;
            x2_xglFontDebugPrintf(8, 112, x2_enemyNewTargetDebugFormat, state->focusIndex);
        }
    }

    state->target = state->chaseTarget;
    color.r = 255;
    color.g = 255;
    color.b = 255;
    color.a = 128;
    moveResult = x2_uwamonoMoveAlongHeading(slotIndex, (&state->chaseTarget), speed);
    if (moveResult == 0 && (record->flags & 0x8000) != 0) {
        x2_Enemy_ActionReady(slotIndex, 2);
        x2_Homing_Search(slotIndex);
    }

    if (state->alert == 96) {
        if (x2_Check_MoveSquare(&crossPoint, &actor->position, &squarePoint, actor->radius, state->id) == 1) {
            state->chaseTarget = squarePoint;
            x2_xglFontDebugPrintf(8, 124, x2_uwamonoDebugText);
        } else {
            state->chaseTarget = crossPoint;
            x2_xglFontDebugPrintf(8, 124, x2_goStraightDebugText);
        }
    }

    if (record->parent == -1) {
        if (state->leashRange <= x2_Get_Distance(&actor->position, &x2_uwamonoRecords[state->focusIndex].position) ||
            state->areaSize - actor->radius <= x2_Get_Distance(&state->area, &actor->position) || state->alert == 88 ||
            state->alert == 64 || x2_uwamonoLadderState.state != 0 ||
            (x2_Get_Distance(&actor->position, (&state->chaseTarget)) < 0.01f && state->alert != 96 &&
             state->alert != 99)) {
            x2_uwamonoClampToStopRange(slotIndex);
            state->trailStep = 0;
            x2_vectorCopyPoint(state->trailPoints, &actor->position, actor->direction.y);
            state->trailCount = 1;
            x2_Enemy_ActionReady(slotIndex, 2);
            x2_Homing_Search(slotIndex);
            return;
        }
        if (x2_Get_Distance(&actor->position, (&state->chaseTarget)) < 0.05f) {
            if (x2_Check_MoveSquare(&state->probe, &actor->position, &squarePoint, actor->radius, state->id) == 1) {
                state->chaseTarget = squarePoint;
                x2_xglFontDebugPrintf(8, 112, x2_enemyAddDebugText);
                x2_uwamonoMoveAlongHeading(slotIndex, (&state->chaseTarget), speed);
            }
            actor->direction.y = x2_Get_Angle(&actor->position, &x2_uwamonoRecords[state->focusIndex].position);
        }
    } else {
        x2_xglFontDebugPrintf(8, 90, x2_enemyDistanceDebugFormat,
                           (double)x2_Get_Distance(&actor->position, (&state->chaseTarget)));
        limit = x2_uwamonoRecords[record->parent].extent.x * 0.0625f;
        if (limit <= x2_Get_Distance(&actor->position, (&state->chaseTarget))) {
            if ((state->pathTail + 1) % UWAMONO_RING_SIZE != state->pathStep) {
                state->path[state->pathTail] = x2_uwamonoRecords[record->parent].position;
                state->pathTail = (state->pathTail + 1) % UWAMONO_RING_SIZE;
            }
        }
        while (x2_Get_Distance(&actor->position, ringCursor = &state->chaseTarget) <= speed) {
            state->pathStep = (state->pathStep + 1) % UWAMONO_RING_SIZE;
            *ringCursor = state->path[state->pathStep];
            if ((state->pathStep + 1) % UWAMONO_RING_SIZE == state->pathTail) {
                break;
            }
        }
    }
}

void x2_Enemy_Route(int slotIndex) {
    UwamonoBody *slot;
    UwamonoState *state;
    struct XenoActor *actor;
    s16 pickKind;
    int pickCount;
    s16 pickRowIndex;
    int offset;
    float angle;
    float dist;

    slot = &x2_uwamonoRecords[slotIndex].body;
    state = slot->motions;
    actor = slot->actor;
    pickCount = 0;
    state->timer++;
    if ((s16)state->timer == 1) {
        if (!(actor->enemyFlags & 0x80000000)) {
            for (pickKind = 0; pickKind < 2; pickKind++) {
                if (pickKind == 0 && state->pauseCycle == 0) {
                    continue;
                }
                if (pickKind == 1 && state->threatCycle == 0) {
                    continue;
                }
                switch (pickKind) {
                case UWAMONO_MODE_INIT: pickCount = state->pauseCycle; break;
                case UWAMONO_MODE_PAUSE: pickCount = state->threatCycle; break;
                }
                offset = pickKind * 2 + 112;
                state->pickIndex[pickKind] = (s16)((state->pickIndex[pickKind] + 1) % pickCount);
                if (state->pickIndex[pickKind] == 0) {
                    if (pickCount >= 8) {
                        pickCount = 8;
                    }
                    for (pickRowIndex = 0; pickRowIndex < pickCount; pickRowIndex++) {
                        state->pickRow[pickKind][pickRowIndex] = 0;
                    }
                    state->pickRow[pickKind][x2_Get_Rnd(1, pickCount - 1)] = 1;
                }
                if (state->pickRow[pickKind][state->pickIndex[pickKind]] == 1) {
                    switch (pickKind) {
                    case UWAMONO_MODE_INIT: x2_Enemy_ActionReady(slotIndex, 1); break;
                    case UWAMONO_MODE_PAUSE: x2_Enemy_ActionReady(slotIndex, 2); break;
                    }
                    state->pickRow[0][state->pickIndex[pickKind]] =
                        state->pickRow[1][state->pickIndex[pickKind]] = 0;
                    return;
                }
            }
        }

        x2_xglFontDebugPrintf(8, 128, x2_enemyCountDebugText);
        if (state->routeIndex == 0) {
            x2_Set_Spline_By_Route(slotIndex, 0);
        }
        if (state->mode == UWAMONO_MODE_PAUSE && !(actor->enemyFlags & 0x80000000)) {
            x2_xglFontDebugPrintf(8, 136, x2_enemyRandomDebugText);
            offset = x2_Get_Rnd(0, 179);
            angle = x2_Get_Decimal_Surplus_for_Radius((actor->direction.y - x2_enemyRouteHalfPi) +
                                                   2.0f * (((float)offset / 360.0f) * x2_uwamonoPi) + x2_uwamonoPi);
            state->target.x = sinf(angle) * (state->areaSize - actor->radius) + state->area.x;
            state->target.z = cosf(angle) * (state->areaSize - actor->radius) + state->area.z;
            angle = x2_Get_Angle(&actor->position, &state->target);
            dist = x2_Get_Distance(&actor->position, &state->target);
            if (state->wanderStep < dist) {
                dist = state->wanderStep;
            }
            state->target.x = actor->position.x + sinf(angle) * dist;
            state->target.z = actor->position.z + cosf(angle) * dist;
            actor->direction.y = angle;
        } else {
            if (state->trailCount != 0) {
                state->routeIndex = (s16)((state->routeIndex + 1) % state->trailCount);
                if (actor->enemyFlags < 0 && state->routeIndex == 0) {
                    actor->enemyFlags &= 0x7FFFFFFF;
                    x2_Enemy_ActionReady(slotIndex, 1);
                }
            }
            state->target = state->trailPoints[state->routeIndex];
        }
    }

    if (x2_uwamonoMoveAlongHeading(slotIndex, &state->target, state->moveSpeed) == 0) {
        if (state->mode == UWAMONO_MODE_SCRIPT) {
            x2_uwamonoSetMotion(slotIndex, 0, 1.0f);
        } else {
            state->timer = 0;
        }
    }
    if (x2_uwamonoCopyPointIfNear(slotIndex, &state->target, 0) == 1) {
        state->timer = 0;
    }
}

/*
 * Steps one slot along its route. On timer tick 1 the slot takes the route point
 * before, at or after its current index, whichever of the three is farthest from the
 * player; it reaches that point when the timer is 1. Otherwise it keeps
 * moving toward its target and steps back when the move is complete.
 */
void x2_Enemy_Escape(int slotIndex) {
    UwamonoState *state;
    Vector4 neighbours[3];
    float neighbourDistance[3];
    float best;
    int bestIndex;
    s16 i;
    s16 routeLength;
    s16 currentIndex;

    best = 0.0f;
    bestIndex = -1;
    state = x2_uwamonoRecords[slotIndex].body.motions;
    state->timer++;
    if ((s16)state->timer == 1) {
        routeLength = state->trailCount;
        currentIndex = state->routeIndex;
        neighbours[0] = state->trailPoints[(currentIndex + routeLength - 1) % routeLength];
        neighbours[1] = state->trailPoints[currentIndex];
        neighbours[2] = state->trailPoints[(currentIndex + 1) % routeLength];
        for (i = 0; i < 3; i++) {
            neighbourDistance[i] = x2_Get_Distance(
                &((struct XenoActor *)x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor)->position, &neighbours[i]);
        }
        for (i = 0; i < 3; i++) {
            if (best <= neighbourDistance[i]) {
                best = neighbourDistance[i];
                bestIndex = i;
            }
        }
        state->routePrev = state->routeIndex;
        state->routeIndex = (state->routeIndex + state->trailCount + bestIndex - 1) % state->trailCount;
        state->target = state->trailPoints[state->routeIndex];
        if (bestIndex == 1) {
            state->timer = 0;
            return;
        }
    }
    if (x2_uwamonoMoveAlongHeading(slotIndex, &state->target, state->moveSpeed) == 0) {
        x2_uwamonoSetMotion(slotIndex, 0, 1.0f);
        state->timer = 1;
        state->routeIndex = state->routePrev;
        state->target = state->trailPoints[state->routeIndex];
    }
    if (x2_uwamonoCopyPointIfNear(slotIndex, &state->target, 1) == 1) {
        state->timer = 0;
    }
}

extern s16 x2_enemyRouteChaseDelayCount;

void x2_Enemy_Route_Chase(int slotIndex) {
    UwamonoBody *slot = &x2_uwamonoRecords[slotIndex].body;
    UwamonoState *state = slot->motions;
    struct XenoActor *actor = slot->actor;
    Vector4 splinePoint;
    float probeDistance[3];
    int splineSteps;
    int motion;
    s16 nearest;
    s16 j;

    if (state->trailCount > 0) {
        for (j = 0; j < 3; j++) {
            s16 loopCount = state->trailCount;
            splineSteps = loopCount * UWAMONO_SPLINE_STEPS;
            x2_GetBSplineLoop((s16)((state->trailStep + splineSteps + j - 1) % splineSteps), loopCount,
                           UWAMONO_SPLINE_STEPS, state->trailPoints, &splinePoint);
            probeDistance[j] = x2_Get_Distance(&state->probe, &splinePoint);
        }
        if (probeDistance[0] < probeDistance[1]) {
            nearest = probeDistance[0] < probeDistance[2] ? 0 : 2;
        } else {
            nearest = probeDistance[1] < probeDistance[2] ? 1 : 2;
        }
        state->trailStep = (s16)((state->trailStep + state->trailCount * UWAMONO_SPLINE_STEPS + nearest - 1) %
                                 (state->trailCount * UWAMONO_SPLINE_STEPS));
        x2_GetBSplineLoop(state->trailStep, state->trailCount, UWAMONO_SPLINE_STEPS, state->trailPoints, &splinePoint);
        if (nearest == 1) {
            actor->direction.y = x2_Get_Angle(&actor->position, &state->probe);
            x2_enemyRouteChaseDelayCount = x2_enemyRouteChaseDelayCount - 1;
        } else {
            x2_enemyRouteChaseDelayCount = 16;
            actor->direction.y = x2_Get_Angle(&actor->position, &splinePoint);
        }
        if (!(0.012f <= x2_Get_Distance(&actor->position, &splinePoint)) && x2_enemyRouteChaseDelayCount <= 0) {
            motion = 1;
        } else {
            motion = 2;
        }
        x2_uwamonoSetMotion(slotIndex, motion, 1.0f);
        actor->position.x = splinePoint.x;
        actor->position.z = splinePoint.z;
    }
}

/* JP: 目撃(%8f,%8f,%8f)
 * EN: Sighted (%8f,%8f,%8f) */
const char x2_enemySightingDebugFormat[24] = "\314\334\267\342(%8f,%8f,%8f)";

/* JP: 新規 %3d
 * EN: New %3d */
const char x2_enemyNewTargetDebugFormat[16] = "\277\267\265\254 %3d";

/* JP: 距離 %8f
 * EN: Distance %8f */
const char x2_enemyDistanceDebugFormat[16] = "\265\367\316\245 %8f";

/* JP: カウント
 * EN: Count */
const char x2_enemyCountDebugText[16] = "\245\253\245\246\245\363\245\310";

/* JP: ランダム
 * EN: Random */
const char x2_enemyRandomDebugText[24] = "\245\351\245\363\245\300\245\340";

void x2_Enemy_Pause(int slotIndex) {
    UwamonoState *state = x2_uwamonoRecords[slotIndex].body.motions;
    struct XenoActor *actor = x2_uwamonoRecords[slotIndex].body.actor;
    u16 timer;

    if (state->mode == UWAMONO_MODE_PURSUE || state->mode == UWAMONO_MODE_STIFF) {
        if (actor->enemyFlags & 0x400000) {
            actor->direction.y = x2_Get_Angle(&actor->position, &x2_uwamonoRecords[state->focusIndex].position);
        }
    }
    timer = state->timer;
    state->timer = (u16)(timer + 1);
    if (state->timerLimit - 1 > (s16)timer) {
        return;
    }
    switch (state->mode) {
    case UWAMONO_MODE_PURSUE:
    case UWAMONO_MODE_STIFF: x2_Enemy_ActionReady(slotIndex, 1); return;
    case UWAMONO_MODE_PAUSE:
        x2_Enemy_ActionReady(slotIndex, 3);
        state->trailStep = 0;
        state->routeIndex = 0;
        state->timer = 0;
        return;
    case UWAMONO_MODE_SCRIPT:
        x2_Enemy_ActionReady(slotIndex, 3);
        state->trailStep = 0;
        state->timer = 0;
        return;
    case UWAMONO_MODE_START: x2_Enemy_ActionReady(slotIndex, 10); return;
    case UWAMONO_MODE_SPLINE_START: x2_Enemy_ActionReady(slotIndex, 11); return;
    default: {
        int roll = x2_xglSRand() & 1;

        switch (roll) {
        case UWAMONO_MODE_INIT: x2_Enemy_ActionReady(slotIndex, 3); return;
        case UWAMONO_MODE_PAUSE: x2_Enemy_ActionReady(slotIndex, 2); return;
        }
        return;
    }
    }
}

/*
 * Ticks the timer of one slot. When the timer reaches its limit the action is
 * set to 3. Kind 8 also clears the step; any other kind clears the pending
 * count, and an actionFlags bit 0x10 advances the step by 2 first.
 */
void x2_Enemy_Threat(int slotIndex) {
    UwamonoBody *slot = &x2_uwamonoRecords[slotIndex].body;
    UwamonoState *state = slot->motions;
    u16 timer = state->timer;

    state->timer = (u16)(timer + 1);
    if (state->timerLimit - 1 > (s16)timer) {
        return;
    }
    if (state->mode == UWAMONO_MODE_SCRIPT) {
        x2_Enemy_ActionReady(slotIndex, 3);
        state->trailStep = 0;
        state->timer = 0;
        return;
    }
    x2_Enemy_ActionReady(slotIndex, 3);
    if (state->flags & 0x10) {
        do {
            state->trailStep += 2;
        } while (0);
        state->timer = 0;
    } else {
        state->timer = 0;
    }
    state->routeIndex = 0;
}

/*
 * Ticks the timer of one slot. At its limit the script cursor advances and the
 * action of actionTable for the pending count and the cursor is entered: -1 sets
 * action 3 and runs the expiry tail, any other value sets action 8.
 */
void x2_Enemy_Unique(int slotIndex) {
    UwamonoBody *slot = &x2_uwamonoRecords[slotIndex].body;
    UwamonoState *state = slot->motions;
    u16 timer = state->timer;
    s16 scriptAction;

    state->timer = (u16)(timer + 1);
    if (state->timerLimit - 1 > (s16)timer) {
        return;
    }
    state->motionCol = (u16)(state->motionCol + 1);
    scriptAction = state->actionMotions[state->routeIndex][(s16)state->motionCol];
    if (scriptAction != -1) {
        x2_Enemy_ActionReady(slotIndex, 8);
        return;
    }
    x2_Enemy_ActionReady(slotIndex, 3);
    if (state->flags & 0x10) {
        do {
            state->trailStep += 2;
        } while (0);
        state->timer = 0;
    } else {
        state->timer = 0;
    }
    state->routeIndex = 0;
}

extern const float x2_enemyChaseContactMargin;
extern const float x2_enemyChaseContactHeightScale;
extern const float x2_enemyEncounterMargin;
extern const float x2_enemyEncounterHeightScale;
extern char x2_enemyMotionSpeedDebugFormat[];
void x2_Enemy_Init(int slotIndex);
void x2_Enemy_Pause(int slotIndex);
void x2_Enemy_Threat(int slotIndex);
void x2_Enemy_Route(int slotIndex);
void x2_Enemy_Found(int slotIndex);
void x2_Enemy_Chase(int slotIndex);
void x2_Enemy_Stiff(int slotIndex);
void x2_Enemy_Unique(int slotIndex);
void x2_Enemy_Escape(int slotIndex);
void x2_Enemy_Route_Chase(int slotIndex);

void x2_ACT_updateEnemy(int index) {
    UwamonoRecord *record;
    UwamonoState *state;
    struct XenoActor *actor;
    struct XenoActor *player;

    record = &x2_uwamonoRecords[index];
    actor = x2_uwamonoRecords[index].body.actor;
    state = x2_uwamonoRecords[index].body.motions;
    player = x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor;
    if (x2_gameWork.control & 1) {
        return;
    }
    state->alert = 99;
    x2_uwamonoDrawPointPath(index);
    x2_uwamonoDrawStateLinks(index);
    if (state->noticeCooldown > 0) {
        state->noticeCooldown--;
    }
    if (x2_uwamonoCurrentIndex == index) {
        return;
    }
    if (record->flags & 0x2000000) {
        return;
    }
    if (state->targetPriority == 3) {
        x2_Actor_LookAt(index);
    }
    if (record->flags & 0xC00000) {
        actor->collision.block = x2_UnduDataGetHeader(0x100, -1);
        if (record->flags & 0x800000) {
            actor->motion[0].speed = 0.0f;
        } else {
            actor->motion[0].speed = 1.0f;
        }
        if (record->body.motions->mode == UWAMONO_MODE_INIT) {
            return;
        }
        if (x2_Get_Distance(&actor->position, &x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->position) <=
                actor->radius + x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->radius + x2_enemyChaseContactMargin &&
            __builtin_fabsf(actor->position.y - x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->position.y) <
                x2_uwamonoRecords[x2_uwamonoCurrentIndex].form * x2_enemyChaseContactHeightScale &&
            x2_gameWork.fadeTimer == 0) {
            x2_Check_Encount(index, 0, 0);
        }
        if (record->flags & 0x400) {
            actor->rotation.y = record->rotation.y =
                x2_Get_Cursol_by_Reduce_Speed_Angle_Loop(actor->rotation.y, actor->direction.y, 6.0f);
        }
        return;
    }
    if (record->body.motions->mode == UWAMONO_MODE_INIT) {
        return;
    }
    if (state->action != 6 && state->action != 9) {
        state->reactionFlags &= 0xFE;
        if (state->effect != 0) {
            x2_sefDeleteEffectCf(state->effect);
            state->effect = 0;
        }
    }
    /* PORT: Cheats — enemies ignore you: immediately calm enemies alerting or pursuing. */
    if (x2_cheat_enemies_ignore() && (state->flags & 1) && record->parent == -1 &&
        (state->action == UWAMONO_MODE_AIM || state->action == UWAMONO_MODE_PURSUE)) {
        actor->enemyFlags &= ~0x600000u;
        state->trailStep = 0;
        x2_vectorCopyPoint(state->trailPoints, &actor->position, actor->direction.y);
        state->trailCount = 1;
        x2_Enemy_ActionReady(index, UWAMONO_MODE_THREAT);
        x2_Homing_Search(index);
        if (x2_gameLinks.releaseHandle != 0) {
            x2_sefDeleteEffectCf(x2_gameLinks.releaseHandle);
            x2_gameLinks.releaseHandle = 0;
        }
    }
    switch (state->action) {
    case UWAMONO_MODE_INIT: x2_Enemy_Init(index);
    case UWAMONO_MODE_PAUSE: x2_Enemy_Pause(index); break;
    case UWAMONO_MODE_THREAT: x2_Enemy_Threat(index); break;
    case UWAMONO_MODE_ROUTE: x2_Enemy_Route(index); break;
    case UWAMONO_MODE_AIM: x2_Enemy_Found(index); break;
    case UWAMONO_MODE_PURSUE: x2_Enemy_Chase(index); break;
    case UWAMONO_MODE_STIFF: x2_Enemy_Stiff(index); break;
    case UWAMONO_MODE_SCRIPT: x2_Enemy_Unique(index); break;
    case UWAMONO_MODE_EXPLOSION: x2_Enemy_Damage_Explosion(index); break;
    case UWAMONO_MODE_ESCAPE: x2_Enemy_Escape(index); break;
    case UWAMONO_MODE_SPLINE: x2_Enemy_Route_Chase(index); break;
    }
    x2_DispPillar(&state->area, state->areaSize, 0.0f, 2);
    if (state->fanLength != 0.0f && !(record->flags & 0x2000000) && state->noticeCooldown <= 0 &&
        x2_uwamonoRecordsOverlap(x2_uwamonoCurrentIndex, index) == 1.0f) {
        if (x2_Check_InsideFan(index, &record->body.actor->position, actor->rotation.y, state->fanLength,
                            &x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->position, state->fanWidth, actor->radius,
                            state->id) == 1) {
            x2_Check_Discovery(index);
        }
        x2_uwamonoDrawFanEdge(&record->position, actor->rotation.y - state->fanWidth * 0.5f, state->fanLength, 1);
        x2_uwamonoDrawFanEdge(&record->position, actor->rotation.y + state->fanWidth * 0.5f, state->fanLength, 1);
    }
    if (x2_pxyTickScaleDouble != 0) {
        if ((x2_PadData[0].pressed & 4) || x2_gameWork.fadeTimer != 0) {
            if (state->action == 5) {
                x2_Enemy_After_Battle(index);
            }
        }
    }
    if (x2_Get_Distance(&actor->position, &player->position) <= actor->radius + player->radius + x2_enemyEncounterMargin &&
        __builtin_fabsf(actor->position.y - x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->position.y) <
            x2_uwamonoRecords[x2_uwamonoCurrentIndex].form * x2_enemyEncounterHeightScale &&
        x2_gameWork.fadeTimer == 0) {
        x2_Check_Encount(index, 0, 0);
    }
    actor->rotation.y = record->rotation.y =
        x2_Get_Cursol_by_Reduce_Speed_Angle_Loop(actor->rotation.y, actor->direction.y, 6.0f);
    x2_xglFontDebugPrintf(8, 160, x2_enemyMotionSpeedDebugFormat, (double)actor->motion[0].speed);
}

extern const char x2_uwamonoFallingDebugText[];

/*
 * Steps the record of one slot toward the target along the heading to it, at
 * the given speed. The step is swept against the map; a hit on a map unit or on
 * another record puts the record back where it was. Returns 1 when the record
 * moved freely (the actor then walks or runs by the step length), 0 otherwise.
 */
/* JP: おちてる？
 * EN: Falling? */
const char x2_uwamonoFallingDebugText[16] = "\244\252\244\301\244\306\244\353\241\251";

int x2_uwamonoMoveAlongHeading(int index, Vector4 *target, float speed) {
    UwamonoRecord *record = &x2_uwamonoRecords[index];
    DoublewordAlignedVector4 *position;
    struct {
        float x, y, z;
    } delta;
    Vector4 origin;
    DoublewordAlignedVector4 saved = record->position;
    UwamonoState *state = record->body.motions;
    struct XenoActor *actor = record->body.actor;
    AlignedVector4 swept;
    Vector4 step;
    float heading;
    float distance;
    int hit;
    float ground;
    float zero = 0.0f;

    origin.z = zero;
    origin.y = zero;
    origin.x = zero;
    origin.w = 1.0f;
    position = &record->position;
    heading = x2_Get_Angle(position, target);
    delta.x = sinf(heading) * speed;
    delta.y = zero;
    delta.z = cosf(heading) * speed;
    step.x = delta.x;
    step.y = delta.y;
    step.z = delta.z;
    step.w = 1.0f;
    distance = x2_Get_Distance(&origin, &step);
    position->x += step.x;
    record->position.w = 1.0f;
    record->position.y += step.y;
    record->position.z += step.z;
    if (x2_Check_Undu(index, &actor->position, position, state->id, state->groundId, &swept, 0x303) == 0) {
        actor->direction.y = heading;
        record->position = swept;
        actor->position = record->position;
        actor->position.y = record->position.y =
            x2_unduGetSlotHeight(index, position, state->id, state->groundId, 0);
        return 0;
    }
    hit = x2_HitCheckMapUnitPosSize(position, actor->radius);
    if (hit != -1) {
        actor->direction.y = heading;
        record->position = saved;
        actor->position = record->position;
        return 0;
    }
    if (x2_uwamonoFindOverlapRecord(index, position, 1.0f) != hit) {
        actor->direction.y = heading;
        if (state->action != 10) {
            record->position = saved;
            actor->position = record->position;
        }
        return 0;
    }
    actor->direction.y = heading;
    record->position = swept;
    actor->position = record->position;
    ground = x2_unduGetSlotHeight(index, position, state->id, state->groundId, 0);
    if (ground != -1000.0f) {
        record->position.y = ground;
        actor->position.y = ground;
    } else {
        x2_xglFontDebugPrintf(8, 128, x2_uwamonoFallingDebugText);
    }
    x2_XenoActorSetBlendLocal(actor);
    x2_uwamonoSetMotion(index, distance <= 0.135f ? 1 : 2, 1.0f);
    return 1;
}

/*
 * Copies the point into the record's position when it lies within 0.1 of the
 * record and the mode is 1. Returns 0 when the point is out of reach, else 1.
 */
int x2_uwamonoCopyPointIfNear(int index, const Vector4 *point, signed char copyFlag) {
    UwamonoRecord *record = &x2_uwamonoRecords[index];

    if (!(x2_Get_Distance(&record->position, point) < 0.1f)) {
        return 0;
    }
    if (copyFlag == 1) {
        record->position = *point;
    }
    return 1;
}

/*
 * Probes the point at the given length ahead of the slot's actor. A ready
 * record (kind 1 or 4) other than the slot's own that overlaps it and lies
 * within the two sizes of the point becomes the target (scan state 0).
 * Otherwise the map is probed at the point: scan state 64 when it finds no
 * ground, else 99. Returns 1 only in the last case.
 */
int x2_TM_Check_Before_Eyes(int slotIndex, float length) {
    UwamonoBody *slot;
    UwamonoRecord *slotRecord;
    struct XenoActor *actor;
    UwamonoState *state;
    Vector4 point;
    short i;
    int offset;

    slotRecord = &x2_uwamonoRecords[slotIndex];
    actor = x2_uwamonoRecords[slotIndex].body.actor;
    state = x2_uwamonoRecords[slotIndex].body.motions;
    x2_Get_Point_By_AngleLength(&actor->position, &point, actor->direction.y, length);
    for (i = 0; i < MAP_RECORD_COUNT; i++) {
        if (x2_uwamonoRecords[i].kind == 0 || x2_uwamonoRecords[i].kind == 5) {
            continue;
        }
        if (x2_uwamonoRecords[i].kind == 1 || x2_uwamonoRecords[i].kind == 4) {
            if (slotIndex != i && x2_uwamonoRecordsOverlap(slotIndex, i) != 0.0f) {
                if (x2_Get_Distance(&point, &x2_uwamonoRecords[i].position) <=
                    x2_uwamonoRecords[slotIndex].extent.x + x2_uwamonoRecords[i].extent.x) {
                    state->targetRecord = i;
                    state->scanState = UWAMONO_SCAN_RECORD;
                    return 0;
                }
            }
        }
    }
    actor->collision.block = x2_UnduDataGetHeader(state->id, state->groundId);
    actor->collision.radius = slotRecord->extent.x;
    actor->collision.probeEnabled = 2;
    actor->collision.flags = 0x303;
    if (x2_UnduCheck(&point, 0, &actor->collision) == -1000.0f) {
        state->scanState = UWAMONO_SCAN_NO_GROUND;
        return 0;
    }
    state->scanState = UWAMONO_SCAN_GROUND;
    return 1;
}

/*
 * Starts a motion on the actor of one slot. A motion below 16 indexes the
 * state's motion table; the value splits into a mode slot (value / 100) and a
 * mode (value % 100). The actor is re-set to the channel value 4.0 and given
 * the mode unless it already holds that slot and mode.
 */
void x2_uwamonoSetMotion(int slotIndex, int motion, float speed) {
    UwamonoBody *slot = &x2_uwamonoRecords[slotIndex].body;
    struct XenoActor *actor = slot->actor;
    UwamonoState *state = slot->motions;

    if (motion < 16) {
        motion = state->walk[motion];
    }
    actor->motion[0].speed = speed;
    if (actor->slot == motion / 100 && actor->mode == motion % 100) {
        return;
    }
    x2_XenoActorSetBlendFrames(actor, 4.0f);
    x2_XenoActorSetModeInSlot(actor, motion / 100, motion % 100);
}

static inline UwamonoRecord *uwamonoRecordAt(int index) {
    return &x2_uwamonoRecords[index];
}

void x2_Enemy_ActionReady(int slot_index, signed char action) {
    UwamonoRecord *record = uwamonoRecordAt(slot_index);
    UwamonoState *state = x2_uwamonoRecords[slot_index].body.motions;
    struct XenoActor *actor = x2_uwamonoRecords[slot_index].body.actor;

    if (record->kind != 1) {
        return;
    }
    state->action = action;
    state->timer = 0;
    x2_XenoActorSetBlendFrames(actor, 4.0f);
    x2_XenoActorSetBlendLocal(actor);
    switch (action) {
    case UWAMONO_MODE_ROUTE: x2_uwamonoSetMotion(slot_index, 1, 1.0f); break;
    case UWAMONO_MODE_PAUSE:
        state->timerLimit = state->pauseTime;
        x2_uwamonoSetMotion(slot_index, 0, 1.0f);
        break;
    case UWAMONO_MODE_START:
        if ((s16)state->pauseTime > 0) {
            state->timerLimit = state->pauseTime;
            x2_uwamonoSetMotion(slot_index, 0, 1.0f);
            state->action = 1;
        }
        break;
    case UWAMONO_MODE_THREAT:
        if ((s16)state->threatTime > 0) {
            state->timerLimit = state->threatTime;
            x2_uwamonoSetMotion(slot_index, 4, 1.0f);
        }
        break;
    case UWAMONO_MODE_AIM:
        state->timerLimit = 14;
        x2_uwamonoSetMotion(slot_index, 3, 1.0f);
        if (state->flags & 1) {
            if (x2_gameLinks.releaseHandle == 0) {
                x2_gameLinks.releaseHandle = x2_sefCreateEffectCf(0x10000021, 0, 0);
            }
        }
        if (state->seIds[0] != -1) {
            x2_seVoiceStartDefault(0x03000000 + state->seIds[x2_Get_Rnd(0, 2)]);
        }
        break;
    case UWAMONO_MODE_PURSUE:
        state->timerLimit = 30;
        state->unmodeled_007a = 0;
        actor->enemyFlags = (actor->enemyFlags | 0x200000) & 0x7FFFFFFF;
        x2_uwamonoSetMotion(slot_index, 2, 1.0f);
        break;
    case UWAMONO_MODE_SCRIPT: {
        state->timerLimit = state->actionLengths[state->routeIndex][state->motionCol];
        x2_uwamonoSetMotion(slot_index, state->actionMotions[state->routeIndex][state->motionCol], 1.0f);
        break;
    }
    case UWAMONO_MODE_EXPLOSION: {
        SefEffectRecord *effect;
        float formScale;

        state->reactionFlags |= 1;
        state->stunTime += 300;
        state->timerLimit = 30;
        actor->enemyFlags &= 0xFEFFFFFF;
        if (state->effect != 0) {
            x2_sefDeleteEffectCf(state->effect);
        }
        effect = x2_sefCreateEffectCf(0x10000037, 0, 0);
        x2_sefSetRecordOwner(effect, actor);
        state->effect = effect;
        formScale = x2_uwamonoRecords[x2_uwamonoCurrentIndex].form;
        effect->scale.z = formScale;
        effect->scale.y = formScale;
        effect->scale.x = formScale;
        actor->motion[0].speed = 0.0f;
        x2_XenoActorResetChannelFlags(actor);
        break;
    }
    case UWAMONO_MODE_STIFF: actor->motion[0].speed = 0.0f; break;
    default: break;
    }
}

/* JP: 上物
 * EN: Field object */
const char x2_uwamonoDebugText[8] = "\276\345\312\252";

/* JP: 直進
 * EN: Go straight */
const char x2_goStraightDebugText[8] = "\304\276\277\312";

/* JP: 追加
 * EN: Add */
const char x2_enemyAddDebugText[6] = "\304\311\262\303";

s16 x2_enemyRouteChaseDelayCount = 0;

char x2_enemyMotionSpeedDebugFormat[4] = "%8f";

const float x2_uwamonoPi = 3.14159274f;
const float x2_enemyRouteHalfPi = 1.57079637f;
const float x2_enemyChaseContactMargin = 0.300000012f;
const float x2_enemyChaseContactHeightScale = 1.70000005f;
const float x2_enemyEncounterMargin = 0.100000001f;
const float x2_enemyEncounterHeightScale = 1.70000005f;
