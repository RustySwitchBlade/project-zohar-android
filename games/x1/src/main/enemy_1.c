#include "common.h"
#include "main/enemy_1.h"
#include "main/field_step.h"
#include "main/xgl_thread.h"
#include "enemy_1.h"
#include "x1_original_defect.h"
#include "x1_cheats.h"
#include "zohar/zlog.h"

#include <string.h>

/* Floor attribute bits that select an entry of EfTab_* (footstep effects). */
#define GROUND_EFFECT_COUNT 15
#define GROUND_EFFECT_ATTR_MASK 0x8f00

#define ENEMY_ROUTE_MARK_COUNT 8
#define ENEMY_WALL_DIRECTION_COUNT 16 /* compass directions Check_Wall reports */
#define ENEMY_RANGE_CIRCLE_SEGMENTS 64
#define ENEMY_CONTACT_PADDING 0.3f

#define ENEMY_CONTACT_HEIGHT 1.9f
#define ENEMY_FALL_ACCEL -0.02f
#define INSIDE_FAN_WOOO_ANGLE_OFFSET 3.1415927f
#define INSIDE_FAN_ANGLE_OFFSET 3.1415927f
#define ENEMY_HIT_PADDING 0.3f
#define ENEMY_HIT_HEIGHT 1.9f
#define ENEMY_AIR_FALL_ACCEL -0.02f
#define ENEMY_CHASE_MIN_DISTANCE 0.1f
#define ESCAPE_TARGET_POSITION_EPSILON 0.01f
#define ESCAPE_HEIGHT_FOLLOW_RATE 0.01f
#define CHASE_LOST_DISTANCE 0.01f
#define LAST_PLAYER_REACHED_DISTANCE 0.01f

/* Reset distances and speeds of the escape and route-chase moves. */
#define ESCAPE_RESET_DISTANCE 0.012f

#define ESCAPE_SPEED 0.06666667f
#define ROUTE_CHASE_RESET_DISTANCE 0.012f
#define ROUTE_CHASE_SPEED 0.06666667f

/* Route look-back distances and turn angles. */
#define ROUTE_NEAR_LOOKBACK_DISTANCE 0.01f

#define ROUTE_HALF_TURN_RADIANS 3.1415927f
#define ROUTE_DIRECTION_FULL_TURN 6.2831855f
#define ROUTE_FAR_LOOKBACK_DISTANCE 0.12f
#define ROUTE_RANDOM_HALF_TURN_RADIANS 3.1415927f
#define ROUTE_RETREAT_FULL_TURN 6.2831855f
#define ENEMY_DRIFT_DAMPING 0.9f

DoublewordVector4 x1_EnemyTarget = {.vector = {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 0.0f}};

/* Per-actor work records, indexed by Actor.number. */
EnemyWorkEntry x1_enepc[ENEMY_COUNT] = {{0}};

/* JP: 目撃
 * EN: Witnessed */
const char x1_witnessedText[5] = "\314\334\267\342";

/* JP: 上物
 * EN: Field object */
const char x1_fieldObjectText[5] = "\276\345\312\252";

/* JP: 新規
 * EN: New */
const char x1_newText[5] = "\277\267\265\254";

/* JP: 直進
 * EN: Go straight */
const char x1_goStraightText[5] = "\304\276\277\312";

/* JP: 追加
 * EN: Add */
const char x1_addText[5] = "\304\311\262\303";

static unsigned short CoolDown_0 = 0;

static unsigned short CoolDown_1 = 0;

/* The point Check_Straight writes, which it takes as two doublewords. */
typedef union StraightCheckPoint {
    Vector4 vector;
    x1_u64 words[2];
} StraightCheckPoint;

/* The ground height of a point on a map layer. */
static float groundHeight(const Vector4 *position, int map_index, int attr_mask) {
    return x1_Get_Height(position, map_index, attr_mask);
}

/* A point as the three coordinates the spline helpers of main/get.c take. */
static Vector3 splinePoint(const Vector4 *point) {
    Vector3 result;

    result.x = point->x;
    result.y = point->y;
    result.z = point->z;
    return result;
}

void *x1_AdrsEnemyPreset = 0;

void *x1_AdrsEnemySpline = 0;

void *x1_AdrsEnemyExclamation = 0;

void *x1_AdrsEnemyQuestion = 0;

void *x1_AdrsEnemySphere = 0;

void *x1_AdrsEnemySquare = 0;

EnemyPreset *x1_AdrsEnemy = 0;

/* Partial representation of the original two-byte object. No original consumer
 * establishes its signedness or semantic type; this scalar preserves zero bits. */
u16 x1_MostNearActor = 0;

/* Partial representation of the original four-byte object. Its semantic type
 * remains unknown; no numeric, floating-point or pointer interpretation is claimed. */
u32 x1_MostNear = 0;

/* Returns the index of the effect code that matches the attribute's masked bits, or -1. */
int x1_Get_EffectCode(int attr) {
    int effect[GROUND_EFFECT_COUNT] = {
        0x8100, 0x8200, 0x8300, 0x8400, 0x8500, 0x8600, 0x8700, 0x8800,
        0x8900, 0x8a00, 0x8b00, 0x8c00, 0x8d00, 0x8e00, 0x8f00,
    };
    short i;

    attr &= GROUND_EFFECT_ATTR_MASK;
    for (i = 0; i < GROUND_EFFECT_COUNT; i++) {
        if (attr == effect[i]) {
            return i;
        }
    }
    return -1;
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const char x1_finalInitMethodName[11] = "Final_init";

/*
 * Initializes an enemy actor from its preset or placement parameters: builds its
 * route and homing targets and sets its spline, motion and undulation.
 */
void x1_Enemy_Init(Actor *self) {
    EnemyParams *params = &self->enemy;
    EnemyWorkEntry *work = &x1_enepc[self->number];
    short i;
    short j;
    unsigned char kind;

    /* Loads the work record from the preset table, or from the placement data when there is no preset. */
    if (params->preset_index == -1) {
        work->initial_motion_id = 30;
        work->locator_start_frame = 5;
        work->locator_end_frame = 25;
        {
            float distance = params->locator_distance;

            work->pause_kind = params->move_kind;
            work->locator_distance = distance;
        }
        self->body_radius = params->body_radius;
        work->value_0c = params->value_108;
    } else {
        params->stiff_duration = x1_AdrsEnemy[params->preset_index].stiff_duration;
        params->route_step_length = x1_AdrsEnemy[params->preset_index].route_step_length;
        params->pause_interval = x1_AdrsEnemy[params->preset_index].pause_interval;
        params->chase_distance = x1_AdrsEnemy[params->preset_index].chase_distance;
        params->threat_duration = x1_AdrsEnemy[params->preset_index].threat_duration;
        params->move_speed = x1_AdrsEnemy[params->preset_index].move_speed;
        params->threat_interval = x1_AdrsEnemy[params->preset_index].threat_interval;
        params->chase_speed = x1_AdrsEnemy[params->preset_index].chase_speed;
        work->value_4c = x1_AdrsEnemy[params->preset_index].value_2c;
        params->sight_angle = x1_AdrsEnemy[params->preset_index].sight_angle;
        work->initial_motion_id = x1_AdrsEnemy[params->preset_index].initial_motion_id;
        params->sight_distance = x1_AdrsEnemy[params->preset_index].sight_distance;
        work->locator_start_frame = x1_AdrsEnemy[params->preset_index].locator_start_frame;
        params->hearing_distance = x1_AdrsEnemy[params->preset_index].hearing_distance;
        work->locator_end_frame = x1_AdrsEnemy[params->preset_index].locator_end_frame;
        work->locator_distance = x1_AdrsEnemy[params->preset_index].locator_distance;
        work->pause_kind = x1_AdrsEnemy[params->preset_index].move_kind;
        self->body_radius = x1_AdrsEnemy[params->preset_index].body_radius;
        work->value_0c = x1_AdrsEnemy[params->preset_index].value_108;
        work->state_flags = x1_AdrsEnemy[params->preset_index].state_flags;
        work->chase_frame_limit = x1_AdrsEnemy[params->preset_index].chase_frame_limit;
        work->value_3858 = x1_AdrsEnemy[params->preset_index].value_3858;
    }
    work->wall_attribute = params->wall_attribute;
    work->event_type = params->event_type;
    self->target_angle = self->rotation.y;
    /* Expands the route values into route points. */
    if (work->route_point_count == 0) {
        const float *route_values = x1_EnemyRouteValues(params);

        work->route_point_count = params->route_value_count / 3;
        for (i = 0; i < work->route_point_count; i++) {
            work->route_points[i].x = route_values[i * 3];
            work->route_points[i].y = route_values[i * 3 + 1];
            work->route_points[i].z = route_values[i * 3 + 2];
        }
    }
    /* Back-and-forth routes append the inner points in reverse order. */
    if (work->pause_kind == ENEMY_MOVE_ROUTE_BACK_AND_FORTH_B ||
        work->pause_kind == ENEMY_MOVE_ROUTE_BACK_AND_FORTH_A) {
        for (i = 0; i < work->route_point_count - 2; i++) {
            work->route_points[work->route_point_count + i].x = work->route_points[work->route_point_count - i - 2].x;
            work->route_points[work->route_point_count + i].z = work->route_points[work->route_point_count - i - 2].z;
        }
        work->route_point_count = work->route_point_count * 2 - 2;
        if (work->pause_kind == ENEMY_MOVE_ROUTE_BACK_AND_FORTH_B)
            work->pause_kind = ENEMY_MOVE_ROUTE_B;
        if (work->pause_kind == ENEMY_MOVE_ROUTE_BACK_AND_FORTH_A)
            work->pause_kind = ENEMY_MOVE_ROUTE_A;
    }
    for (j = 0; j < work->route_point_count; j++) {
        for (i = 0; i < 4; i++) {
            work->action_motion_table[j][i] = -1;
            work->motion_id_table[j][i] = 0;
        }
    }
    if (work->homing_count == 0) {
        if (params->homing_value_count != 0) {
            const Vector4 *homing_values = x1_EnemyHomingValues(params);

            work->homing_count = 0;
            for (i = 0; i < params->homing_value_count / 4; i++) {
                x1_Homing_Add(self->number, homing_values[i].x, homing_values[i].y, homing_values[i].z,
                              (short)(int)(homing_values[i].w));
            }
        }
    }
    /* Route moves follow the route; every other kind uses a random spline. */
    kind = work->pause_kind;
    if (kind != ENEMY_MOVE_ROUTE_B && kind != ENEMY_MOVE_ROUTE_A && kind != ENEMY_MOVE_ROUTE_THEN_ESCAPE &&
        kind != ENEMY_MOVE_ROUTE_THEN_ROUTE_CHASE)
        x1_Set_Spline_By_Random(self);
    else
        x1_Set_Spline_By_Route(self, 0);
    for (i = 0; i < ENEMY_ROUTE_MARK_COUNT; i++) {
        work->route_marks[1][i] = 0;
        work->route_marks[0][i] = 0;
    }
    work->route_cursor[0] = 0;
    work->route_cursor[1] = 0;
    if (params->pause_interval != 0)
        work->route_marks[0][x1_Get_Rnd(0, params->pause_interval) % ENEMY_ROUTE_MARK_COUNT] = 1;
    if (params->threat_interval != 0)
        work->route_marks[1][x1_Get_Rnd(0, params->threat_interval) % ENEMY_ROUTE_MARK_COUNT] = 1;
    if (self->inUseId >= 0x4000 && self->inUseId <= 0x4f22)
        work->map_index = 772;
    else
        work->map_index = 768;
    if (params->ex_motion_resource != -1) {
        x1_ACT_initExMotion(self, 0, x1_GameResource[params->ex_motion_resource].address);
    }
    x1_Enemy_ActionReady(self, ENEMY_ACT_READY);
    work->hit_limit = 0;
    if (x1_GameLoopState.controlled_actor == self)
        x1_CallMethod_I(x1_finalInitMethodName, 100);
    else
        x1_CallMethod_I(x1_finalInitMethodName, work->event_type);
    x1_UnduParamInit(&self->ground_query);
    self->status_flags = 2;
    x1_UnduCheck(&self->position.x, 0, &self->ground_query);
    self->status_flags |= 0x1000;
}

/*
 * Handles an explosion hit: updates the target angle and, once the hit limit is
 * reached, switches to the stiff or chase action.
 */
void x1_Enemy_Damage_Explosion(Actor *x1_actor) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];
    unsigned short count;
    short limit;
    int stiff;

    work->goback_x = 0.0f;
    work->goback_z = 0.0f;
    x1_TM_Enemy_Move_Step(x1_actor->number, &work->step_limit, work->goback_x);
    x1_actor->target_angle = x1_Get_Angle(&x1_actor->position, &x1_GameLoopState.controlled_actor->position);

    count = work->hit_count;
    limit = work->hit_limit;
    work->hit_count = count + 1;
    if ((short)count >= limit) {
        x1_actor->flags &= ~ACTOR_FLAG_AILMENT_ACTIVE;
        stiff = work->stiff_flag;
        if (stiff & ENEMY_STIFF_ACTIVE_BIT)
            x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_STIFF);
        else if (x1_cheat_enemies_ignore()) {
            x1_actor->flags &= ~ACTOR_FLAG_FACE_PLAYER;
            work->spline_parameter = 0;
            x1_Homing_Search(x1_actor);
            if (work->pause_kind == ENEMY_MOVE_STAND_A || work->pause_kind == ENEMY_MOVE_STAND_B)
                x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_PAUSE);
            else
                x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_THREAT);
        } else
            x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_CHASE);
    }
}

/*
 * Counts an electric hit. Once the hit limit is reached, clears the spline
 * parameter, searches for a homing target and switches to the threat action.
 */
void x1_Enemy_Damage_Electric(Actor *x1_actor) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];
    int count = work->hit_count + 1;
    short limit = work->hit_limit;

    work->hit_count = count;
    if ((short)count >= limit) {
        u32 flags = x1_actor->flags;

        work->spline_parameter = 0;
        x1_actor->flags = flags & ~ACTOR_FLAG_AILMENT_ACTIVE;
        x1_Homing_Search(x1_actor);
        x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_THREAT);
    }
}

/*
 * Counts a seal hit. Once the hit limit is reached, clears the spline parameter,
 * searches for a homing target and switches to the pause action.
 */
void x1_Enemy_Damage_Seal(Actor *x1_actor) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];
    int count = work->hit_count + 1;
    short limit = work->hit_limit;

    work->hit_count = count;
    if ((short)count >= limit) {
        u32 flags = x1_actor->flags;

        work->spline_parameter = 0;
        x1_actor->flags = flags & ~ACTOR_FLAG_AILMENT_ACTIVE;
        x1_Homing_Search(x1_actor);
        x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_PAUSE);
    }
}

/*
 * Counts down the stiff timer. When it runs out, ends the stiff state and returns
 * to the threat action; until then the animation speed is held at zero.
 */
void x1_Enemy_Stiff(Actor *x1_actor) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];
    int timer = work->stiff_timer - 1;

    work->stiff_timer = timer;
    if ((short)timer <= 0) {
        work->stiff_flag &= ~ENEMY_STIFF_ACTIVE_BIT;
        work->stiff_timer = 0;
        x1_actor->animation.slot.speed = work->stiff_saved_speed;
        x1_actor->flags &= ~ACTOR_FLAG_STIFF_ACTIVE;
        x1_sefDeleteEffectCf(work->stiff_effect);
        work->stiff_effect = 0;
        x1_Homing_Search(x1_actor);
        x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_THREAT);
    } else {
        x1_actor->animation.slot.speed = 0.0f;
    }
}

/*
 * Counts a sighting. Once the hit limit is reached, switches to the chase action.
 * Turns the actor toward the player unless its inUseId is 0x2201.
 */
void x1_Enemy_Found(Actor *x1_actor) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];
    unsigned short count = work->hit_count;

    work->hit_count = count + 1;
    if ((short)count >= work->hit_limit)
        x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_CHASE);

    if (x1_actor->inUseId != 0x2201) {
        Actor *player = x1_GameLoopState.controlled_actor;
        x1_actor->target_angle = x1_Get_Angle(&x1_actor->position, &player->position);
    }
}

/*
 * Runs the tentacle's attack range. Inside the locator frames it draws the range
 * circle, checks the map and starts an encounter when the player is within it.
 */
void x1_Enemy_Tentacle(Actor *self) {
    EnemyWorkEntry *work = &x1_enepc[self->number];
    short count;
    Vector4 point;
    Vector4 mark;
    float distance;
    float radius;
    int unit;
    short i;

    if (work->locator_start_frame <= (short)work->hit_count && (short)work->hit_count <= work->locator_end_frame) {
        distance = x1_Get_Distance(&self->position, &x1_GameLoopState.controlled_actor->position);
        radius = self->body_radius + zgs_console_div((work->locator_distance - self->body_radius) *
                                                         ((short)work->hit_count - work->locator_start_frame),
                                                     work->locator_end_frame - work->locator_start_frame);
        self->target_angle = x1_Get_Angle(&self->position, &x1_GameLoopState.controlled_actor->position);

        if (x1_FLAG_FRAME_60) {
            for (i = 0; i < ENEMY_RANGE_CIRCLE_SEGMENTS; i++) {
                float angle = i * 6.2831855f * 0.015625f;

                mark.x = self->position.x + sinf(angle) * radius;
                mark.y = self->position.y + 1.0f;
                mark.z = self->position.z + cosf(angle) * radius;
                mark.w = 1.0f;
                x1_Debug_Mark(&mark, x1_AdrsEnemySphere);
            }
        }

        x1_Get_Point_By_AngleLength(&self->position, &point, self->rotation.y, radius);
        unit = x1_CrossCheckMapUnit(&self->position, &point);
        if (unit != -1)
            x1_SendBrokenSignal(&x1_MapUnit[unit]);

        if (x1_GameLoopState.controlled_actor->flash_timer == 0 && distance < radius)
            x1_Check_Encount(self, 0, 0);
        else
            x1_GameLoopState.encount.encounter_side = -1;
    }

    count = work->hit_count;
    work->hit_count++;
    if (count >= work->hit_limit)
        x1_Enemy_ActionReady(self, 1);
}

/*
 * Chases the escape target at run or walk speed, checking the way to it. Ends the
 * chase when the player is out of range or lost, or when the frame limit is spent.
 */
void x1_Enemy_Chase(Actor *self) {
    EnemyWorkEntry *work = &x1_enepc[self->number];
    EnemyParams *params = &self->enemy;
    AlignedVector4 x1_start;
    Vector4 hit;
    Vector4 cross_point;
    int color[4];
    DoublewordVector4 square;
    float distance;
    float speed;
    int crossed;

    distance = x1_Get_Distance(&self->position, &work->escape_target.position);
    if (ENEMY_CHASE_MIN_DISTANCE <= distance && !(work->stiff_flag & 2)) {
        speed = params->chase_speed;
        x1_Set_Motion(self, x1_Get_DefaultMotion(self, ENEMY_DEFAULT_MOTION_RUN), MOTION_BLEND_DEFAULT);
    } else {
        speed = params->chase_speed / 1.5f;
        x1_Set_Motion(self, x1_Get_DefaultMotion(self, ENEMY_DEFAULT_MOTION_WALK), MOTION_BLEND_DEFAULT);
    }

    /* Finds how far the enemy can move toward the player, and any wall crossing on the way. */
    x1_start = self->position;
    x1_Check_Undu(&self->position, &work->escape_target.position, work->map_index, &hit, 1, 0, 0);
    crossed = x1_CrossPointUwamono(&self->position, &work->escape_target.position, self->body_radius, &cross_point);
    if (__builtin_fabsf(hit.x - work->escape_target.position.x) < ESCAPE_TARGET_POSITION_EPSILON &&
        __builtin_fabsf(hit.z - work->escape_target.position.z) < ESCAPE_TARGET_POSITION_EPSILON && crossed == 0) {
        work->last_player_position = work->escape_target.position_pair;
        x1_xglFontDebugPrintf(8, 100, x1_witnessedText);
    } else if (crossed == 1) {
        work->last_player_position.vector = cross_point;
        x1_xglFontDebugPrintf(8, 112, x1_fieldObjectText);
    } else {
        if (x1_Check_MoveSquare(&work->escape_target.position, &self->position, &square.vector, work->map_index,
                                self->body_radius) == 1) {
            work->last_player_position = square;
            x1_xglFontDebugPrintf(8, 112, x1_newText);
        }
    }

    color[0] = 255;
    color[1] = 255;
    color[2] = 255;
    color[3] = 128;
    x1_TM_Enemy_Move_Step(self->number, &work->last_player_position.vector, speed);
    if ((work->state_flags & ENEMY_STATE_FLAG_AIRBORNE) != 0) {
        self->position.y += (work->escape_target.position.y - self->position.y) * ESCAPE_HEIGHT_FOLLOW_RATE;
    }

    if (work->move_result == ENEMY_MOVE_RESULT_MAP_UNIT) {
        if (x1_Check_MoveSquare(&cross_point, &self->position, &square.vector, work->map_index, self->body_radius) == 1) {
            work->last_player_position = square;
            x1_xglFontDebugPrintf(8, 124, x1_fieldObjectText);
        } else {
            work->last_player_position.vector = cross_point;
            x1_xglFontDebugPrintf(8, 124, x1_goStraightText);
        }
    }

    /* Out of range, lost or out of frames: back to the threat action. Otherwise keep following. */
    if (distance >= params->chase_distance || work->move_result == ENEMY_MOVE_RESULT_TERRITORY_B ||
        (work->chase_frame++ >= (work->chase_frame_limit < 0 ? -work->chase_frame_limit : work->chase_frame_limit) &&
         work->chase_frame_limit != 0) ||
        (x1_Get_Distance(&self->position, &work->last_player_position.vector) < CHASE_LOST_DISTANCE &&
         work->move_result != ENEMY_MOVE_RESULT_MAP_UNIT && work->move_result != ENEMY_MOVE_RESULT_FREE)) {
        work->spline_parameter = 0;
        x1_Homing_Search(self);
        x1_Enemy_ActionReady(self, ENEMY_ACT_THREAT);
    } else if (x1_Get_Distance(&self->position, &work->last_player_position.vector) < LAST_PLAYER_REACHED_DISTANCE) {
        if (x1_Check_MoveSquare(&work->escape_target.position, &self->position, &square.vector, work->map_index,
                                self->body_radius) == 1) {
            work->last_player_position = square;
            x1_xglFontDebugPrintf(8, 112, x1_addText);
            x1_TM_Enemy_Move_Step(self->number, &work->last_player_position.vector, speed);
        }
        self->target_angle = x1_Get_Angle(&self->position, &x1_actor[work->target_number].position);
    }
}

/*
 * The pause and threat marks are two rows of ENEMY_ROUTE_MARK_COUNT bytes at +0x54 of the work
 * record, and the original indexes a row with a cursor that runs up to the pause or threat
 * interval of the enemy's parameters (up to 24 in the presets of the disc), which can exceed the
 * row. The original's plain byte loads and stores then continue into the next members: row 0
 * into row 1, row 1 into the two cursors (+0x64), encounter_side, encounter_value, stiff_flag
 * (+0x68 to +0x6b), chase_frame_limit, chase_frame, map_index, mark, mark_timer (+0x6c to
 * +0x77), the unmodelled bytes at +0x78 and the spline points from +0x80. The record keeps the
 * original's layout there, so RouteMarkByte reaches the byte at that place through the member
 * that holds it (multi-byte members little-endian, as on the console), and a long interval
 * rewrites the enemy's cursors, encounter state, chase timers and collision layer as it does on
 * the console.
 */
#define ROUTE_MARK_SPLINE_OFFSET 44 /* spline_points at +0x80 */
#define ROUTE_MARK_END_OFFSET (ROUTE_MARK_SPLINE_OFFSET + (int)sizeof(((EnemyWorkEntry *)0)->spline_coordinates))

static int RouteMarkByteOffset(int row, int index) {
    static int reported;
    int offset = row * ENEMY_ROUTE_MARK_COUNT + index;

    if ((index < 0 || index >= ENEMY_ROUTE_MARK_COUNT) && !reported) {
        reported = 1;
        X1_ORIGINAL_DEFECT(A1, "Enemy_Route: a mark cursor beyond its row reaches the next members of the work record");
    }
    return offset;
}

/* Byte number byte (0 is the lowest) of a little-endian value, sign-extended as a byte load. */
static int RouteMarkValueByte(unsigned int value, int byte) {
    return (signed char)(value >> (8 * byte));
}

static unsigned int RouteMarkValueWithByte(unsigned int value, int byte, int store) {
    return (value & ~(0xFFu << (8 * byte))) | (((unsigned int)store & 0xFFu) << (8 * byte));
}

/* The halfword member that holds byte offset of the range +0x64 to +0x77, or null. */
static short *RouteMarkHalfword(EnemyWorkEntry *work, int offset) {
    switch (offset / 2) {
    case 8: return &work->route_cursor[0];
    case 9: return &work->route_cursor[1];
    case 12: return &work->chase_frame_limit;
    case 13: return &work->chase_frame;
    case 16: return &work->mark;
    case 17: return &work->mark_timer;
    default: return 0;
    }
}

/*
 * The original's byte access at +0x54 + offset of the work record: reads the byte, or with
 * write set stores store there first. Returns the byte as a signed byte load gives it.
 */
static int RouteMarkByte(EnemyWorkEntry *work, int offset, int write, int store) {
    unsigned int value;
    short *halfword;

    if (offset < 0 || offset >= ROUTE_MARK_END_OFFSET) {
        static int reported;

        if (!reported) {
            reported = 1;
            X1_ORIGINAL_DEFECT(A1, "Enemy_Route: a mark cursor beyond the spline points of the work record");
        }
        return 0;
    }
    if (offset < 16) {
        signed char *mark = &work->route_marks[offset / ENEMY_ROUTE_MARK_COUNT][offset % ENEMY_ROUTE_MARK_COUNT];

        if (write)
            *mark = (signed char)store;
        return *mark;
    }
    halfword = RouteMarkHalfword(work, offset);
    if (halfword) {
        value = (unsigned short)*halfword;
        if (write) {
            value = RouteMarkValueWithByte(value, offset % 2, store);
            *halfword = (short)value;
        }
        return RouteMarkValueByte(value, offset % 2);
    }
    switch (offset) {
    case 20:
        if (write)
            work->encounter_side = (signed char)store;
        return work->encounter_side;
    case 21:
        if (write)
            work->encounter_value = (signed char)store;
        return work->encounter_value;
    case 22:
        if (write)
            work->stiff_flag = (unsigned char)store;
        return (signed char)work->stiff_flag;
    case 23:
        if (write)
            work->unmodeled_06b = (unsigned char)store;
        return (signed char)work->unmodeled_06b;
    default:
        break;
    }
    if (offset < 32) {
        value = (unsigned int)work->map_index;
        if (write) {
            value = RouteMarkValueWithByte(value, offset - 28, store);
            work->map_index = (int)value;
        }
        return RouteMarkValueByte(value, offset - 28);
    }
    if (offset < ROUTE_MARK_SPLINE_OFFSET) {
        unsigned char *member = &work->unmodeled_078[offset - 36];

        if (write)
            *member = (unsigned char)store;
        return (signed char)*member;
    }
    {
        int word = (offset - ROUTE_MARK_SPLINE_OFFSET) / 4;
        int byte = (offset - ROUTE_MARK_SPLINE_OFFSET) % 4;
        float *member = &work->spline_coordinates[word / 4][word % 4];

        memcpy(&value, member, sizeof(value));
        if (write) {
            value = RouteMarkValueWithByte(value, byte, store);
            memcpy(member, &value, sizeof(value));
        }
        return RouteMarkValueByte(value, byte);
    }
}

int x1_Enemy_RouteMarkGet(EnemyWorkEntry *work, int row, int index) {
    return RouteMarkByte(work, RouteMarkByteOffset(row, index), 0, 0);
}

static void RouteMarkSet(EnemyWorkEntry *work, int row, int index, int value) {
    RouteMarkByte(work, RouteMarkByteOffset(row, index), 1, value);
}

/*
 * Advances a route enemy along its spline: checks the pause and threat marks at
 * each route point, moves it, turns it at blocked walls and sets its walk or run motion.
 */
void x1_Enemy_Route(Actor *self) {
    EnemyWorkEntry *work = &x1_enepc[self->number];
    EnemyParams *params = &self->enemy;
    Vector4 point;
    Vector4 origin;
    Vector4 target;
    Vector4 hit;
    signed char directions[ENEMY_WALL_DIRECTION_COUNT];
    int saved_parameter = work->spline_parameter;
    short length = 0;
    short i;
    short available;
    short index;
    float distance;
    float angle;
    short motion;
    signed char moved;

    if (work->spline_point_count <= 0)
        return;

    work->unique_pattern = saved_parameter / 128;
    if (work->spline_point_count * 128 - 384 <= saved_parameter && (self->flags & ACTOR_FLAG_HOMING) != 0) {
        if (work->pause_kind != ENEMY_MOVE_ROUTE_B) {
            x1_Set_Spline_By_Random(self);
        } else {
            x1_Set_Spline_By_Route(self, 0);
        }
        self->flags &= 0x7fffffff;
    }

    /* At each route point, the pause and threat marks can switch the action. */
    if ((work->spline_parameter % 128) == 0 && (self->flags & ACTOR_FLAG_HOMING) == 0) {
        for (i = 0; i < 2; i++) {
            if (work->action_motion_table[work->spline_parameter / 128][0] != -1) {
                work->unique_step = 0;
                x1_Enemy_ActionReady(self, ENEMY_ACT_UNIQUE);
                return;
            }
            if ((i != 0 || params->pause_interval != 0) && (i != 1 || params->threat_interval != 0)) {
                switch (i) {
                case 0: length = params->pause_interval; break;
                case 1: length = params->threat_interval; break;
                }
                work->route_cursor[i] = (work->route_cursor[i] + 1) % length;
                if (x1_Enemy_RouteMarkGet(work, i, work->route_cursor[i]) == 1) {
                    switch (i) {
                    case 0: x1_Enemy_ActionReady(self, ENEMY_ACT_PAUSE); break;
                    case 1: x1_Enemy_ActionReady(self, ENEMY_ACT_THREAT); break;
                    }
                    /* The chained store of the original indexes both rows with the cursor
                     * read once and writes row 1 first, then row 0. */
                    {
                        int cursor = work->route_cursor[i];

                        RouteMarkSet(work, 1, cursor, 0);
                        RouteMarkSet(work, 0, cursor, 0);
                    }
                    return;
                }
                if (work->route_cursor[i] == 0) {
                    short mark;

                    for (mark = 0; mark < length; mark++)
                        RouteMarkSet(work, i, mark, 0);
                    RouteMarkSet(work, i, x1_Get_Rnd(0, length - 1), 1);
                }
            }
        }
    }

    /* Reads the current spline point. While alerted, the parameter also advances. */
    if (work->state_flags & ENEMY_STATE_FLAG_ALERT_RAISE) {
        x1_GetBSplineLoop(work->spline_parameter, work->spline_point_count, 128, work->spline_points, &point);
        if (work->fast_point_count == 0)
            work->spline_parameter += work->spline_parameter % 2 + 2;
        else
            work->spline_parameter += work->spline_parameter % 8 + 16;
    } else {
        x1_GetBSplineLoopDummy(work->spline_parameter, work->spline_point_count, 128, work->spline_points, &point, self);
    }

    distance = x1_Get_Distance(&self->position, &point);
    if (work->spline_point_count << 7 <= work->spline_parameter)
        work->spline_parameter = 0;
    if (ROUTE_NEAR_LOOKBACK_DISTANCE <= distance)
        self->target_angle = x1_Get_Angle(&self->position, &point);

    {
        int airborne = work->state_flags & ENEMY_STATE_FLAG_AIRBORNE;

        work->goback_x = point.x - self->position.x;
        work->goback_z = point.z - self->position.z;
        self->position.x = point.x;
        self->position.z = point.z;
        if (airborne)
            self->position.y = point.y;
    }

    /* Moves the enemy. When blocked, a non-route enemy turns toward a free wall direction. */
    moved = x1_TM_Check_Move(self);
    if (!moved) {
        if ((int)self->flags < 0) {
            x1_Homing_Search(self);
        } else if (work->pause_kind == ENEMY_MOVE_ROUTE_B || work->pause_kind == ENEMY_MOVE_ROUTE_A) {
            work->spline_parameter = saved_parameter;
        } else {
            available = 0;
            x1_Check_Wall(1.0f, self->body_radius, &origin.x, directions, -16, work->map_index, self->number,
                          work->wall_attribute);
            for (i = 0; i < ENEMY_WALL_DIRECTION_COUNT; i++) {
                if (directions[i] == 0)
                    directions[available++] = i;
            }
            if (available == 0)
                angle = x1_xglSRand() % 360 / 180.0f * ROUTE_HALF_TURN_RADIANS;
            else
                angle = directions[x1_xglSRand() % available] * ROUTE_DIRECTION_FULL_TURN * 0.0625f;
            {
                Vector3 start = splinePoint(&self->position);

                x1_BSpline_Init(work->spline_points, &start);
            }
            work->spline_parameter = 0;
        }
        x1_Set_Motion(self, x1_Get_DefaultMotion(self, ENEMY_DEFAULT_MOTION_IDLE), MOTION_BLEND_DEFAULT);
    } else {
        if (ROUTE_FAR_LOOKBACK_DISTANCE <= distance)
            motion = x1_Get_DefaultMotion(self, ENEMY_DEFAULT_MOTION_RUN);
        else
            motion = x1_Get_DefaultMotion(self, ENEMY_DEFAULT_MOTION_WALK);
        x1_Set_Motion(self, motion, MOTION_BLEND_DEFAULT);
    }

    /* Wander moves extend the spline with a new point two route points ahead. */
    if ((work->pause_kind == ENEMY_MOVE_WANDER_A || work->pause_kind == ENEMY_MOVE_WANDER_B) && (int)self->flags >= 0 &&
        (work->spline_parameter % 128) == 0) {
        if (work->fast_point_count > 0)
            work->fast_point_count--;
        index = (work->spline_parameter / 128 + 2) % work->spline_point_count;
        origin.x = work->spline_coordinates[index][0];
        origin.y = work->spline_coordinates[index][1];
        origin.z = work->spline_coordinates[index][2];
        available = 0;
        x1_Check_Wall(1.0f, self->body_radius, &origin.x, directions, -16, work->map_index, self->number,
                      work->wall_attribute);
        for (i = 0; i < ENEMY_WALL_DIRECTION_COUNT; i++) {
            if (directions[i] == 0)
                directions[available++] = i;
        }
        if (available == 0)
            angle = x1_xglSRand() % 360 / 180.0f * ROUTE_RANDOM_HALF_TURN_RADIANS;
        else
            angle = directions[x1_xglSRand() % available] * ROUTE_RETREAT_FULL_TURN * 0.0625f;
        target.x = origin.x + sinf(angle) * params->route_step_length;
        target.y = self->position.y;
        target.z = origin.z + cosf(angle) * params->route_step_length;
        target.w = 1.0f;
        {
            StraightCheckPoint reached;
            Vector3 added;

            x1_Check_Straight(&origin, &target, 16, reached.words, self->body_radius, work->map_index, self->number,
                              work->wall_attribute);
            hit = reached.vector;
            if (work->state_flags & ENEMY_STATE_FLAG_AIRBORNE)
                hit.y = groundHeight(&hit, work->map_index, 0) + x1_Get_Rnd(30, 50) / 10.0f;
            added = splinePoint(&hit);
            x1_BSpline_Add(work->spline_parameter, work->spline_point_count, 128, work->spline_points, &added, 3);
        }
    }
}

/*
 * Steps an escaping enemy along its spline toward the sample point farthest from the
 * escape target. The cooldown decides between run and walk.
 */
void x1_Enemy_Escape(Actor *x1_actor) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];
    Vector4 point;
    float distance[3];
    short i;
    int length;
    int cooldown;
    short motion;

    if (work->spline_point_count <= 0)
        return;

    for (i = 0; i < 3; i++) {
        length = work->spline_point_count * 32;
        x1_GetBSplineLoop((work->spline_parameter + length + i - 1) % length, work->spline_point_count, 32,
                       work->spline_points, &point);
        distance[i] = x1_Get_Distance(&work->escape_target.position, &point);
    }

    if (distance[0] < distance[1])
        i = distance[1] < distance[2] ? 2 : 1;
    else
        i = distance[0] < distance[2] ? 2 : 0;

    work->spline_parameter =
        (work->spline_parameter + work->spline_point_count * 32 + i - 1) % (work->spline_point_count * 32);
    x1_GetBSplineLoop(work->spline_parameter, work->spline_point_count, 32, work->spline_points, &point);

    if (i == 1) {
        x1_actor->target_angle = x1_Get_Angle(&x1_actor->position, &work->escape_target.position);
        cooldown = CoolDown_0;
        CoolDown_0 = cooldown - 1;
    } else {
        CoolDown_0 = 16;
        x1_actor->target_angle = x1_Get_Angle(&x1_actor->position, &point);
    }

    if (ESCAPE_RESET_DISTANCE <= x1_Get_Distance(&x1_actor->position, &point) || (short)CoolDown_0 > 0) {
        motion = x1_Get_DefaultMotion(x1_actor, ENEMY_DEFAULT_MOTION_RUN);
    } else {
        motion = x1_Get_DefaultMotion(x1_actor, ENEMY_DEFAULT_MOTION_WALK);
    }
    x1_Set_Motion(x1_actor, motion, MOTION_BLEND_DEFAULT);

    x1_actor->animation.slot.speed = ESCAPE_SPEED;
    work->goback_x = point.x - x1_actor->position.x;
    work->goback_z = point.z - x1_actor->position.z;
    x1_actor->position.x = point.x;
    x1_actor->position.z = point.z;
}

/*
 * Steps a route-chasing enemy along its spline toward the sample point nearest to the
 * escape target. The cooldown decides between run and walk.
 */
void x1_Enemy_Route_Chase(Actor *self) {
    EnemyWorkEntry *work = &x1_enepc[self->number];
    Vector4 point;
    float distance[3];
    short i;
    int length;
    int cooldown;
    short motion;

    if (work->spline_point_count <= 0)
        return;

    for (i = 0; i < 3; i++) {
        length = work->spline_point_count * 32;
        x1_GetBSplineLoop((work->spline_parameter + length + i - 1) % length, work->spline_point_count, 32,
                       work->spline_points, &point);
        distance[i] = x1_Get_Distance(&work->escape_target.position, &point);
    }

    if (distance[0] < distance[1])
        i = distance[0] < distance[2] ? 0 : 2;
    else
        i = distance[1] < distance[2] ? 1 : 2;

    work->spline_parameter =
        (work->spline_parameter + work->spline_point_count * 32 + i - 1) % (work->spline_point_count * 32);
    x1_GetBSplineLoop(work->spline_parameter, work->spline_point_count, 32, work->spline_points, &point);

    if (i == 1) {
        self->target_angle = x1_Get_Angle(&self->position, &work->escape_target.position);
        cooldown = CoolDown_1;
        CoolDown_1 = cooldown - 1;
    } else {
        CoolDown_1 = 16;
        self->target_angle = x1_Get_Angle(&self->position, &point);
    }

    if (ROUTE_CHASE_RESET_DISTANCE <= x1_Get_Distance(&self->position, &point) || (short)CoolDown_1 > 0) {
        motion = x1_Get_DefaultMotion(self, ENEMY_DEFAULT_MOTION_RUN);
    } else {
        motion = x1_Get_DefaultMotion(self, ENEMY_DEFAULT_MOTION_WALK);
    }
    x1_Set_Motion(self, motion, MOTION_BLEND_DEFAULT);

    self->animation.slot.speed = ROUTE_CHASE_SPEED;
    work->goback_x = point.x - self->position.x;
    work->goback_z = point.z - self->position.z;
    self->position.x = point.x;
    self->position.z = point.z;
}

/*
 * Turns a standing enemy toward the player when it faces the player. Once the hit
 * limit is reached, starts the action that follows its pause kind.
 */
void x1_Enemy_Pause(Actor *x1_actor) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];
    unsigned short count;
    int limit;

    if (work->pause_kind == ENEMY_MOVE_STAND_A || work->pause_kind == ENEMY_MOVE_STAND_B) {
        if (x1_actor->flags & ACTOR_FLAG_FACE_PLAYER) {
            x1_actor->target_angle = x1_Get_Angle(&x1_actor->position, &x1_GameLoopState.controlled_actor->position);
        }
    }

    count = work->hit_count;
    limit = work->hit_limit - 1;
    work->hit_count = count + 1;
    if ((short)count >= limit) {
        switch (work->pause_kind) {
        case ENEMY_MOVE_STAND_A:
        case ENEMY_MOVE_STAND_B: x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_PAUSE); break;
        case ENEMY_MOVE_WANDER_A:
        case ENEMY_MOVE_WANDER_B:
        case ENEMY_MOVE_ROUTE_A:
        case ENEMY_MOVE_ROUTE_B:
        case ENEMY_MOVE_ROUTE_BACK_AND_FORTH_B:
            x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_ROUTE);
            if (work->state_flags & ENEMY_STATE_FLAG_ALERT_RAISE)
                work->spline_parameter += 2;
            break;
        case ENEMY_MOVE_ROUTE_THEN_ESCAPE: x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_ESCAPE); break;
        case ENEMY_MOVE_ROUTE_THEN_ROUTE_CHASE:
            x1_Enemy_ActionReady(x1_actor, x1_cheat_enemies_ignore() ? ENEMY_ACT_ROUTE : ENEMY_ACT_ROUTE_CHASE);
            break;
        default: {
            unsigned short direction = x1_xglSRand() & 1;

            switch (direction) {
            case 0: x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_ROUTE); break;
            case 1: x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_THREAT); break;
            }
            break;
        }
        }
    }
}

/* Counts the threat hits; once the hit limit is reached, returns to the route action. */
void x1_Enemy_Threat(Actor *x1_actor) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];
    unsigned short count = work->hit_count;
    int limit = work->hit_limit - 1;

    work->hit_count = count + 1;
    if ((short)count >= limit) {
        x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_ROUTE);
        if (work->state_flags & ENEMY_STATE_FLAG_ALERT_RAISE)
            work->spline_parameter += 2;
    }
}

/*
 * Counts unique-move hits. Once the hit limit is reached, runs the next unique step
 * while the pattern has one, otherwise returns to the route action.
 */
void x1_Enemy_Unique(Actor *x1_actor) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];
    unsigned short count = work->hit_count;
    int limit = work->hit_limit - 1;

    work->hit_count = count + 1;
    if ((short)count >= limit) {
        int step = work->unique_step + 1;

        work->unique_step = step;
        if (work->action_motion_table[work->unique_pattern][(short)step] != -1) {
            x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_UNIQUE);
        } else {
            x1_Enemy_ActionReady(x1_actor, ENEMY_ACT_ROUTE);
            if (work->state_flags & ENEMY_STATE_FLAG_ALERT_RAISE)
                work->spline_parameter += 2;
        }
    }
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const char x1_animTimeFormat[20] = "%3d AnimTime  = %8f";

const char x1_animStartFormat[20] = "%3d AnimStart = %8f";

const char x1_animFinalFormat[20] = "%3d AnimFinal = %8f";

const char x1_animSpeedFormat[20] = "%3d AnimSped  = %8f";

const char x1_animNumberFormat[20] = "%3d AnimNumb  = %3d";

const char x1_animBlendFormat[20] = "%3d Hokan     = %8f";

/* The fall of an enemy that a script froze: it drops under gravity until it stands on the
 * ground below it. */
static void ScriptedFall(Actor *self, EnemyWorkEntry *work, EnemyParams *params) {
    float height;

    if (work->freeze_state != ENEMY_FREEZE_SCRIPTED || params->gravity_mode != 0) {
        return;
    }
    self->data_header = x1_UnduDataGetHeader(work->map_index, 0x8000);
    height = groundHeight(&self->position, work->map_index, 16);
    self->translate_y = height;
    work->fall_speed += ENEMY_FALL_ACCEL;
    self->position.y += work->fall_speed;
    if (self->position.y < height) {
        self->position.y = height;
        work->fall_speed = 0.0f;
    }
}

/*
 * Per-frame update of an enemy actor: applies its light and floor effects, handles
 * freeze and scale, runs the handler of its current action, then checks sight,
 * ailments, sound and facing.
 */
void x1_ACT_updateEnemy(Actor *self) {
    Vector4 marker;
    int color[4];
    AlignedVector4 pillar;
    EnemyParams *params = &self->enemy;
    EnemyWorkEntry *work = &x1_enepc[self->number];
    int effect_code;
    float angle;
    short i;
    int type;
    unsigned short id;

    x1_ActStepBegin(self);
    color[2] = 255;
    color[3] = 128;
    marker.y = 2.0f;
    marker.w = 1.0f;
    color[0] = 0;
    color[1] = 0;
    marker.x = 0.0f;
    marker.z = 0.0f;
    /* Debug readout of the animation values, for the debug actor only. */
    if (self->number == x1_DebugActor) {
        x1_xglFontDebugPrintf(8, 52, x1_animTimeFormat, self->number, (double)self->animation.slot.frame);
        if (self->number == x1_DebugActor) {
            x1_xglFontDebugPrintf(8, 62, x1_animStartFormat, self->number, (double)self->animation.slot.reverseLimit);
            if (self->number == x1_DebugActor) {
                x1_xglFontDebugPrintf(8, 72, x1_animFinalFormat, self->number, (double)self->animation.slot.forwardLimit);
                if (self->number == x1_DebugActor) {
                    x1_xglFontDebugPrintf(8, 82, x1_animSpeedFormat, self->number, (double)self->animation.slot.speed);
                    if (self->number == x1_DebugActor) {
                        x1_xglFontDebugPrintf(8, 92, x1_animNumberFormat, self->number, self->animation.slot.currentDataId);
                        if (self->number == x1_DebugActor)
                            x1_xglFontDebugPrintf(8, 102, x1_animBlendFormat, self->number,
                                               (double)self->animation.blendDuration);
                    }
                }
            }
        }
    }
    if (x1_FLAG_FRAME_60) {
        pillar = self->position;
        pillar.x = self->body_radius;
        pillar.y = 0.0f;
        x1_DispPillar(&self->position, &pillar, color);
    }
    work->move_result = ENEMY_MOVE_RESULT_FREE;
    if (params->gravity_mode != 1) {
        if (groundHeight(&self->position, work->map_index, 16) != GROUND_HEIGHT_NONE)
            self->saved_position = self->position;
    }
    if (work->sense_block_timer > 0)
        work->sense_block_timer--;
    if (!(self->flags & ACTOR_FLAG_COLLIDABLE) || self->inUseId <= 0 || self == x1_GameLoopState.controlled_actor)
        return;

    /* The light level sets the translucency flag and the draw transparency. */
    if (work->applied_light_level != params->light_level) {
        if (params->light_level == ENEMY_LIGHT_LEVEL_FULL) {
            self->flags &= ~ACTOR_FLAG_TRANSLUCENT;
        } else if (work->applied_light_level == ENEMY_LIGHT_LEVEL_FULL) {
            self->flags |= ACTOR_FLAG_TRANSLUCENT;
            self->drawEnv.flags |= 3;
            self->drawEnv.alpha = ACTOR_TRANSLUCENT_ALPHA;
        }
        self->drawEnv.transparency = (float)params->light_level / 1000.0f;
    }
    work->applied_light_level = params->light_level;
    x1_GameIdLightSet(self, 0);

    /* Starts or stops the effect for the floor attribute under the enemy. For a floor without an
     * effect (-1) the original read the halfword before the code table, the high half of the last
     * entry of EneTerritoryID, which is 0, so that test fails there. */
    if (self->inUseId != 16646 && self->inUseId != 20594) {
        effect_code = x1_Get_EffectCode(x1_Get_Attr(&self->position, 0, 0));
        if (work->action == ENEMY_ACT_CHASE || work->action == 3 || work->action == ENEMY_ACT_ROUTE ||
            work->action == 8 || work->action == ENEMY_ACT_TENTACLE || work->action == ENEMY_ACT_ESCAPE ||
            work->action == ENEMY_ACT_ROUTE_CHASE || (effect_code != -1 && x1_EfTab_Code[effect_code] == 1)) {
            if (effect_code != -1) {
                SchedulerState *effect;

                if (x1_EfTab_Intr[effect_code] != -1)
                    self->effect_timer++;
                if ((x1_EfTab_Intr[effect_code] != -1 && self->effect_timer >= x1_EfTab_Intr[effect_code]) ||
                    self->effect_timer == -1) {
                    effect = x1_sefCreateEffectCf(x1_EfTab_Code[effect_code], 0, 0);
                    self->effects[self->effect_slot] = effect;
                    if (effect != 0) {
                        float size = params->body_radius * x1_EfTab_Scal[effect_code];

                        effect->caster = self;
                        self->effect_timer = 0;
                        self->effect_slot = (self->effect_slot + 1) % ACTOR_EFFECT_SLOT_COUNT;
                        effect->scale.z = size;
                        effect->scale.y = size;
                        effect->scale.x = size;
                    }
                }
            } else {
                for (i = 0; i < ACTOR_EFFECT_SLOT_COUNT; i++) {
                    if (self->effects[i])
                        x1_sefDeleteEffectCf(self->effects[i]);
                }
                self->effect_timer = -1;
            }
        }
    }

    if (work->target_number == 0)
        work->escape_target.position_pair = x1_EnemyTarget;
    else
        x1_Get_EnemyIDPos(&x1_actor[work->target_number].position, &work->escape_target.position);
    x1_Start_Enemy_Command(self);
    if (work->freeze_state == ENEMY_FREEZE_SLOW) {
        x1_ACT_updateSequence(self);
        return;
    }
    if (work->escape_target.scale_frame != -1 && (unsigned char)work->freeze_state < ENEMY_FREEZE_STOP) {
        short frame = work->escape_target.scale_frame;
        short count = work->escape_target.scale_frame_count;
        float scale;

        work->escape_target.scale = work->escape_target.scale_to -
                                    zgs_console_div((work->escape_target.scale_to - work->escape_target.scale_from) *
                                                        (float)(count * count - frame * frame),
                                                    (float)(count * count));
        x1_ACT_setMotion(self, self->animation.slot.currentDataId);
        work->escape_target.scale_frame++;
        if (work->escape_target.scale_frame >= work->escape_target.scale_frame_count)
            work->escape_target.scale_frame = -1;
        scale = work->escape_target.scale;
        self->scale.x = self->scale.y = self->scale.z = scale;
        self->scale.w = 1.0f;
    }
    if (self->look_at_timer == 2)
        x1_Actor_LookAt(self);
    if (self->inUseId == 8705)
        x1_Check_Locater(self);

    /* Frozen enemies only run the script, contact, scale and motion updates, then return. */
    if (work->freeze_state != ENEMY_FREEZE_RELEASE) {
        if (work->freeze_state < ENEMY_FREEZE_STOP)
            x1_Script_Action(self);
        if (x1_Get_Distance(&self->position, &x1_GameLoopState.controlled_actor->position) <=
                self->body_radius + x1_GameLoopState.controlled_actor->body_radius + ENEMY_CONTACT_PADDING &&
            __builtin_fabsf(self->position.y - x1_GameLoopState.controlled_actor->position.y) < ENEMY_CONTACT_HEIGHT &&
            x1_GameLoopState.controlled_actor->flash_timer == 0 && x1_enepc[x1_GameLoopState.controlled_actor->number].encount_lock == 0 &&
            x1_FLAG_FRAME_60 == 0)
            x1_Check_Encount(self, 0, 0);
        {
            float scale = work->escape_target.scale;

            self->scale.x = self->scale.y = self->scale.z = scale;
            self->scale.w = 1.0f;
        }
        /* In a frame shorter than a logic frame the fall goes before the motion update, so that
         * the step layer sees it as part of the logic frame's move and shows it along the
         * frame. The motion update gives the logical position back. */
        if (x1_Step.dt < 1.0f) {
            ScriptedFall(self, work, params);
        }
        x1_ActStepMotion(self);
        if (!(x1_Step.dt < 1.0f)) {
            ScriptedFall(self, work, params);
        }
        if (work->mark != 0)
            x1_Disp_EnemyMark(self);
        self->data_header = x1_UnduDataGetHeader(0, 0x8000);
        return;
    }

    if (self->inUseId != 8705)
        x1_Check_Locater(self);
    if (x1_cheat_enemies_ignore() &&
        (work->action == ENEMY_ACT_FOUND || work->action == ENEMY_ACT_CHASE || work->action == ENEMY_ACT_TENTACLE ||
         work->action == ENEMY_ACT_ROUTE_CHASE)) {
        work->spline_parameter = 0;
        self->flags &= ~ACTOR_FLAG_FACE_PLAYER;
        x1_Homing_Search(self);
        x1_Enemy_ActionReady(
            self, (work->pause_kind == ENEMY_MOVE_STAND_A || work->pause_kind == ENEMY_MOVE_STAND_B) ? ENEMY_ACT_PAUSE
                                                                                                     : ENEMY_ACT_THREAT);
    }
    /* Runs the handler of the current action. */
    switch (work->action) {
    case ENEMY_ACT_INIT: x1_Enemy_Init(self);
    case ENEMY_ACT_PAUSE: x1_Enemy_Pause(self); break;
    case ENEMY_ACT_THREAT: x1_Enemy_Threat(self); break;
    case ENEMY_ACT_ROUTE: x1_Enemy_Route(self); break;
    case ENEMY_ACT_FOUND: x1_Enemy_Found(self); break;
    case ENEMY_ACT_CHASE: x1_Enemy_Chase(self); break;
    case ENEMY_ACT_TENTACLE: x1_Enemy_Tentacle(self); break;
    case ENEMY_ACT_STIFF: x1_Enemy_Stiff(self); break;
    case ENEMY_ACT_UNIQUE: x1_Enemy_Unique(self); break;
    case ENEMY_ACT_DAMAGE_EXPLOSION: x1_Enemy_Damage_Explosion(self); break;
    case ENEMY_ACT_DAMAGE_ELECTRIC: x1_Enemy_Damage_Electric(self); break;
    case ENEMY_ACT_DAMAGE_SEAL: x1_Enemy_Damage_Seal(self); break;
    case ENEMY_ACT_ESCAPE: x1_Enemy_Escape(self); break;
    case ENEMY_ACT_ROUTE_CHASE: x1_Enemy_Route_Chase(self); break;
    }

    /* Sight check: the fan test (Wooo variant for the two special kinds) that calls Check_Discovery. */
    if (params->sight_distance != 0.0f) {
        if (!(self->flags & ACTOR_FLAG_HIDDEN) && work->sense_block_timer <= 0 && x1_enepc[0].encount_lock == 0) {
            if (params->sight_angle < 0.0f) {
                if (self->inUseId == 8705 || self->inUseId == 16646) {
                    if (x1_Check_InsideFan_Wooo(&self->position, &work->escape_target.position,
                                                self->rotation.y + INSIDE_FAN_WOOO_ANGLE_OFFSET, params->sight_distance,
                                                __builtin_fabsf(params->sight_angle)) == 1)
                        x1_Check_Discovery(self);
                } else if (x1_Check_InsideFan(self->rotation.y + INSIDE_FAN_ANGLE_OFFSET, params->sight_distance,
                                           __builtin_fabsf(params->sight_angle), self->body_radius, &self->position,
                                           &work->escape_target.position, work->map_index) == 1) {
                    x1_Check_Discovery(self);
                }
            } else {
                if (self->inUseId == 8705 || self->inUseId == 16646) {
                    if (x1_Check_InsideFan_Wooo(&self->position, &work->escape_target.position, self->rotation.y,
                                                params->sight_distance, __builtin_fabsf(params->sight_angle)) == 1)
                        x1_Check_Discovery(self);
                } else if (x1_Check_InsideFan(self->rotation.y, params->sight_distance,
                                           __builtin_fabsf(params->sight_angle), self->body_radius, &self->position,
                                           &work->escape_target.position, work->map_index) == 1) {
                    x1_Check_Discovery(self);
                }
            }
        }
    }
    if (x1_FLAG_FRAME_60 && (x1_PadData[0].pressed & PAD_L2)) {
        Vector3 start = splinePoint(&self->position);

        angle = self->target_angle;
        work->spline_parameter = 0;
        x1_BSpline_Init(work->spline_points, &start);
        x1_Enemy_ActionReady(self, ENEMY_ACT_THREAT);
        x1_Homing_Search(self);
    }

    /* Active ailments switch the enemy to the matching damage action. */
    if ((unsigned short)self->inUseId - 0x4000 < 0xf23u) {
        if (self->flags & ACTOR_FLAG_AILMENT_ACTIVE) {
            if (self->flags & ACTOR_FLAG_STIFF_ACTIVE) {
                if (work->action != ENEMY_ACT_DAMAGE_EXPLOSION && work->action != ENEMY_ACT_STIFF)
                    x1_Enemy_ActionReady(self, ENEMY_ACT_DAMAGE_EXPLOSION);
            }
            if (self->flags & ACTOR_FLAG_ELECTRIC_ACTIVE) {
                if (work->action != ENEMY_ACT_DAMAGE_ELECTRIC)
                    x1_Enemy_ActionReady(self, ENEMY_ACT_DAMAGE_ELECTRIC);
            }
            if (self->flags & ACTOR_FLAG_SEAL_ACTIVE) {
                if (work->action != ENEMY_ACT_DAMAGE_SEAL)
                    x1_Enemy_ActionReady(self, ENEMY_ACT_DAMAGE_SEAL);
            }
        }
    }
    /* Footstep sound for type 1 enemies; other enemies play their move and chase sounds. */
    id = self->inUseId;
    type = x1_RES_GetEnemySeType(id);
    if (type == 1) {
        if (self->animation.slot.currentDataId == 1 || self->animation.slot.currentDataId == 3)
            x1_Sound_FootStep(self);
    } else {
        int bank = x1_RES_GetEnemySeBank(self->inUseId);
        if (bank >= 0) {
            if (work->action != ENEMY_ACT_ROUTE) {
                x1_xglSoundEffectStopID(bank + 2, self->number + 1);
            } else if (x1_SCRIPT_getCfTime() >= 3) {
                x1_xglSoundEffectPosID(bank + ENEMY_SE_WALK, &self->position.x, 1, self->number + 1);
            }
            if (work->action != ENEMY_ACT_CHASE) {
                x1_xglSoundEffectStopID(bank + 4, self->number + 1);
            } else {
                x1_xglSoundEffectPosID(bank + 4, &self->position.x, 1, self->number + 1);
            }
        }
    }
    if (work->elec_timer > 0) {
        if (--work->elec_timer <= 0) {
            work->elec_timer = 0;
            work->stiff_flag &= ~ENEMY_STIFF_ELECTRIC;
            x1_sefDeleteEffectCf(work->stiff_effect);
            work->stiff_effect = 0;
            x1_xglSoundEffectStopID(SE_ID_DAMAGE_ELECTRIC, 0);
        }
    }
    if (work->status_4_timer > 0) {
        if (--work->status_4_timer == 0) {
            work->stiff_flag &= ~ENEMY_STIFF_SEAL;
            x1_xglSoundEffectStopID(SE_ID_DAMAGE_SEAL, 0);
        }
    }
    if (x1_FLAG_FRAME_60) {
        if (x1_PadData[0].buttons & PAD_L2)
            x1_GameLoopState.controlled_actor = &x1_actor[x1_NowTester];
        else
            x1_GameLoopState.controlled_actor = &x1_actor[0];
    }
    if (x1_Get_Distance(&self->position, &x1_GameLoopState.controlled_actor->position) <=
            self->body_radius + x1_GameLoopState.controlled_actor->body_radius + ENEMY_HIT_PADDING &&
        __builtin_fabsf(self->position.y - x1_GameLoopState.controlled_actor->position.y) < ENEMY_HIT_HEIGHT &&
        x1_GameLoopState.controlled_actor->flash_timer == 0 && x1_enepc[x1_GameLoopState.controlled_actor->number].encount_lock == 0 &&
        x1_FLAG_FRAME_60 == 0)
        x1_Check_Encount(self, 0, 0);
    x1_Script_Action(self);
    if (work->state_flags & ENEMY_STATE_FLAG_BELT)
        x1_Move_BeltConveyer(self);
    if (work->turn_lock != 1 && work->action != ENEMY_ACT_STIFF) {
        if (work->stiff_flag & ENEMY_STIFF_ELECTRIC)
            self->rotation.y = x1_Get_Cursol_by_Reduce_Speed_Angle_Loop(self->rotation.y, self->target_angle, 36.0f);
        else
            self->rotation.y = x1_Get_Cursol_by_Reduce_Speed_Angle_Loop(self->rotation.y, self->target_angle, 6.0f);
    }
    {
        float scale = work->escape_target.scale;

        self->scale.x = self->scale.y = self->scale.z = scale;
        self->scale.w = 1.0f;
    }
    if (params->gravity_mode != 1) {
        if (groundHeight(&self->position, work->map_index, 16) == GROUND_HEIGHT_NONE)
            self->position = self->saved_position;
    }
    x1_ActStepMotion(self);
    if (params->gravity_mode == 0) {
        float height = groundHeight(&self->position, work->map_index, 16);

        self->translate_y = height;
        work->fall_speed += ENEMY_AIR_FALL_ACCEL;
        if (!(work->state_flags & ENEMY_STATE_FLAG_AIRBORNE))
            self->position.y += work->fall_speed;
        if (self->position.y < height) {
            self->position.y = height;
            work->fall_speed = 0.0f;
        }
    }
    if (work->mark != 0)
        x1_Disp_EnemyMark(self);
}

/*
 * Steps enemy actor_number `speed` units toward `step_limit`, plus its drift,
 * without passing the limit, and checks the move. Returns TM_Check_Move's result.
 */
unsigned char x1_TM_Enemy_Move_Step(int actor_number, Vector4 *step_limit, float speed) {
    Actor *self = &x1_actor[actor_number];
    EnemyWorkEntry *work = &x1_enepc[actor_number];
    Vector4 old = self->position;

    x1_Get_One_Step(speed, &self->position, step_limit, &work->goback_vector);
    work->goback[0] += work->drift[0];
    work->goback[2] += work->drift[2];

    if (old.x < step_limit->x) {
        if (step_limit->x < self->position.x + work->goback[0])
            work->goback[0] = step_limit->x - self->position.x;
    }
    if (old.z < step_limit->z) {
        if (step_limit->z < self->position.z + work->goback[2])
            work->goback[2] = step_limit->z - self->position.z;
    }

    work->drift[0] *= ENEMY_DRIFT_DAMPING;
    work->drift[2] *= ENEMY_DRIFT_DAMPING;
    self->position.x += work->goback[0];
    self->position.z += work->goback[2];
    self->target_angle = atan2f(work->goback[0], work->goback[2]);
    return x1_TM_Check_Move(self);
}

void x1_TM_Check_Move_at_GoBack(Actor *x1_actor) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];

    x1_actor->position.x -= work->goback_x;
    x1_actor->position.z -= work->goback_z;
}

/*
 * Checks the enemy's position against the ground, its territory, other actors and
 * map units. A blocked move is undone by the goback step and move_result records the
 * reason. Returns 1 when the move is free.
 */
int x1_TM_Check_Move(Actor *self) {
    EnemyWorkEntry *work = &x1_enepc[self->number];
    float height = groundHeight(&self->position, work->map_index, 0x10);
    int attr = x1_Get_Attr(&self->position, work->map_index, 0x10);
    AlignedVector4 x1_start;
    AlignedVector4 end;
    Vector4 hit;
    signed char blocker;

    if (height == GROUND_HEIGHT_NONE) {
        x1_TM_Check_Move_at_GoBack(self);
        work->move_result = ENEMY_MOVE_RESULT_NO_GROUND;
        return 0;
    }

    end = self->position;
    x1_start = self->position;
    end.y = height;
    x1_start.x -= work->goback_x;
    x1_start.z -= work->goback_z;
    if (!x1_Check_Undu(&x1_start, &end, work->map_index, &hit, 1, 0, 0x10)) {
        x1_TM_Check_Move_at_GoBack(self);
        work->move_result = ENEMY_MOVE_RESULT_NO_GROUND;
        return 0;
    }

    /* Territory limit: leaving the territory is refused, except for a locked chase. */
    if (attr != x1_EneTerritoryID[work->wall_attribute] && work->wall_attribute != 0 && work->action != 8 &&
        (int)self->flags >= 0) {
        if (work->state_flags & ENEMY_STATE_FLAG_TERRITORY_LOCK) {
            if (work->action != ENEMY_ACT_CHASE) {
                x1_TM_Check_Move_at_GoBack(self);
                work->move_result = ENEMY_MOVE_RESULT_TERRITORY_A;
                return 0;
            }
        } else {
            x1_TM_Check_Move_at_GoBack(self);
            work->move_result = ENEMY_MOVE_RESULT_TERRITORY_B;
            return 0;
        }
    }

    /* Another actor in the way blocks the move. */
    blocker = x1_Check_Actor(&self->position, self->number);
    if (blocker != -1) {
        x1_TM_Check_Move_at_GoBack(self);
        work->move_result = blocker;
        return 0;
    }

    if ((int)self->flags >= 0 && x1_HitCheckMapUnitPosSize(&self->position, self->body_radius) != -1) {
        int unit = x1_HitCheckMapUnitPosSize(&self->position, self->body_radius);

        if (unit >= 0 && unit < MAP_UNIT_COUNT && (x1_CheckBrokenMapUnit(&x1_MapUnit[unit]) & 2)) {
            x1_SendBrokenSignal(&x1_MapUnit[x1_HitCheckMapUnitPosSize(&self->position, self->body_radius)]);
        }
        x1_TM_Check_Move_at_GoBack(self);
        work->move_result = ENEMY_MOVE_RESULT_MAP_UNIT;
        return 0;
    }

    work->move_result = ENEMY_MOVE_RESULT_FREE;
    return 1;
}

/*
 * Looks at the point `length` ahead of the enemy. Returns the index of a collidable
 * actor within reach of it, or the ground or free result when there is none.
 */
char x1_TM_Check_Before_Eyes(Actor *self, float length) {
    EnemyWorkEntry *work = &x1_enepc[self->number];
    Vector4 point;
    short i;

    x1_Get_Point_By_AngleLength(&self->position, &point, self->rotation.y, length);

    for (i = 0; i < ACTOR_COUNT; i++) {
        if (x1_actor[i].inUseId <= 0)
            continue;
        if (x1_actor[i].kind == 1)
            continue;
        if (!(x1_actor[i].flags & ACTOR_FLAG_COLLIDABLE))
            continue;
        if (self->number == i)
            continue;
        if (x1_Get_Distance(&point, &x1_actor[i].position) <= self->body_radius + x1_actor[i].body_radius) {
            return i;
        }
    }

    if (groundHeight(&self->position, work->map_index, 0) == GROUND_HEIGHT_NONE)
        return ENEMY_MOVE_RESULT_NO_GROUND;
    return ENEMY_MOVE_RESULT_FREE;
}

void x1_Set_EnemyMark(Actor *x1_actor, short mark) {
    EnemyWorkEntry *work = &x1_enepc[x1_actor->number];

    work->mark = mark;
    work->mark_timer = 0;
}

void x1_Disp_EnemyMark(Actor *x1_actor) {
    EnemyMarkSet mark[16];

    mark[15].none = 0;
    mark[15].exclamation = x1_AdrsEnemyExclamation;
    mark[15].question = x1_AdrsEnemyQuestion;
    mark[15].sphere = x1_AdrsEnemySphere;
    mark[14] = mark[15];
}
