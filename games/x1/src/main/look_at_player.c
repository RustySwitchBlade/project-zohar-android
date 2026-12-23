#include "x1_step_audit.h"
#include "main/xgl_thread.h"
#include "common.h"
#include "shared.h"
#include "debug_break.h"
#include "main/near_dir.h"
#include "main/field_step.h"
#include "main/get_ladder.h"
#include "main/get.h"
#include "main/game_loop_state.h"
#include "main/look_at_player.h"
#include "main/set_motion.h"
#include "main/xgl_sound.h"
#include "main/act_2.h"
#include "main/enemy_1.h"
#include "x1_original_defect.h"
#include "zohar/zlog.h"
#include "main/exm_2.h"
#include "main/game_radar.h"
#include "main/init_uwamono_sys.h"
#include "main/maptbl.h"
#include "main/res_get_path.h"
#include "main/sef.h"
#include "main/Undulate.h"
#include "main/xgl_2.h"
#include "main/xgl_cd.h"
#include "main/xgl_mc.h"
#include "main/xgl_pad.h"
#include "x1_nml.h"

#define DEFAULT_VECTOR_RATE 0.0007999999798f

/* HitCheckActor's minimum body radius and maximum vertical separation. */
#define HIT_CHECK_MIN_BODY_RADIUS (0.0099999997764825821f)

#define HIT_CHECK_MAX_HEIGHT_DIFFERENCE (1.8999999761581421f)
#define NYURU_REACH_MARGIN (0.0099999997764825821f)

#define ACTOR_ATTR_WALK_ONLY 0x10 /* running is capped to walking speed */

/* GameLoopState.flags bits read by the player movement. */
#define GAME_LOOP_FLAG_MOTION_FROZEN 0x4000  /* keep the current motion */
#define GAME_LOOP_FLAG_INPUT_DISABLED 0x8000 /* ignore the pad, no locator check */
#define GAME_LOOP_FLAG_REUSE_STICK 0x100000  /* repeat the stick values of the last frame */

#define STICK_DIGITAL_MAGNITUDE 127
/* The left stick in XglPadRecord.axis (+0x66 and +0x67 of the pad record). */
#define PLAYER_STICK_X 2
#define PLAYER_STICK_Y 3
#define STICK_RANGE 128.0f
#define WALK_THRESHOLD_DEFAULT 32
#define RUN_THRESHOLD_DEFAULT 96

/*
 * GameCfPlayerLoadResource: the player's block, the first block of the
 * resource table, holds the player's files at fixed offsets. The original
 * area started at 0x01000000, so the files lay at fixed addresses, which
 * main/chr.c (Chr.setPlayer) reads as the same offsets. A cached copy is
 * recognised by each file's leading tag.
 */
#define PLAYER_RESOURCE_SIZE 0x12a000
#define PLAYER_LEX_OFFSET 0x0
#define PLAYER_XTX_OFFSET 0x70800
#define PLAYER_JNT_OFFSET 0xb1000
#define PLAYER_ALT_LEX_OFFSET 0xb4000
#define PLAYER_ALT_JNT_OFFSET 0xe6000
#define PLAYER_FPK_OFFSET 0xe7000
#define TAG_LEX 0x78656c
#define TAG_XTX 0x585458
#define TAG_JNT 0x544e4a
#define TAG_FPK 0x4b5046

/* The locator flags Player_System_Init gives the player actor. */
enum { LOCATOR_FLAGS_PLAYER_INIT = 0x70000 };

typedef struct LookAtSavedPartyPrefix {
    unsigned char unmodeled_00[0x100a4];
    u16 player_character_id;
} LookAtSavedPartyPrefix;

extern EnemyWorkEntry x1_enepc[16];
extern GameResourceEntry x1_GameResource[GAME_RESOURCE_COUNT];
extern Actor x1_actor[ACTOR_COUNT];
extern MapUnitRecord x1_MapUnit[64];
extern XglPadRecord x1_PadData[2];
extern short x1_EfTab_Code[15];
extern short x1_EfTab_Intr[15];
extern short x1_EfTab_Loop[15];
void *x1_GameResourceGetFreeAddr(void);
void x1_RES_GetLeaderSeName(char *name);
char *x1_RES_GetMotBaseName(int id);
void x1_xglSoundSendEffect(void *first, void *second, int id);
void x1_xglSoundLoadEffect(const char *name, void *address, int id);
int x1_xglFlagsGet(int flag, int value);
int x1_Get_MostNear_Actor(Actor *player_actor);
void x1_Actor_LookAt(Actor *player_actor);
void x1_PlayerLookAtAim(void);
int x1_Check_EnemyBurn(void);
int x1_Check_EnemyElec(void);
int x1_Check_EnemyFound(void);
void x1_xglSoundEffectStopID(int id, int arg);
void x1_sefDeleteEffectCf(void *effect);
int x1_Ladder_Main(Actor *player_actor);
int x1_SCRIPT_getCfTime(void);
void x1_Enemy_FindByEar(Actor *player_actor, const Vector4 *position);
int x1_HitCheckMapUnitWithNyuru(Actor *player_actor);
static short HitCheckActor(Actor *player_actor);
static int NyuruActor(Actor *player_actor, Actor *other);
float x1_UnduCheck(float *sample, void *output, UnduParam *query);
void x1_ShootMapUnit(void);
void x1_GameIdLightSet(Actor *player_actor, UnduParam *query);
void x1_Set_Shadow(Actor *player_actor);
void x1_Check_Locater(Actor *player_actor);
void x1_Actor_LookAt_Init(Actor *player_actor);
extern void x1_UnduParamInit(UnduParam *query);

/* Player-movement speed thresholds and vector scaling rate GameCfPlayerMove
 * compares/applies each frame; GameCfPlayerMoveInit restores their defaults. */
static int WALK_THRESHOLD_I;

static float WALK_THRESHOLD_F;

static int RUN_THRESHOLD_I;

static float RUN_THRESHOLD_F;

static float VECTOR_RATE;

static u16 GameCfPlayerLoadResource_preCID;

static u8 GameCfPlayerLoadResource_preCurry;

/*
 * Updates the player's look-at each frame. With no locked target, the player
 * looks at the nearest visible actor; with a locked target, it aims at that.
 */
void x1_LookAt_Player(Actor *player_actor) {
    int nearest_actor_index;
    signed char look_at_target;

    nearest_actor_index = x1_Get_MostNear_Actor(player_actor);
    if (player_actor->look_at_timer == 2) {
        x1_Actor_LookAt(player_actor);
        return;
    }
    if (x1_GameLoopState.flags & GAME_LOOP_FLAG_INPUT_DISABLED) {
        x1_Actor_LookAt_Release(player_actor, 0);
        return;
    }
    look_at_target = x1_GameLoopState.aim_unit_index;
    if (look_at_target != -1) {
        x1_PlayerLookAtAim();
        return;
    }

    x1_Actor_LookAt_Release(player_actor, 0);
    if (nearest_actor_index != look_at_target && !(x1_actor[nearest_actor_index].flags & ACTOR_FLAG_HIDDEN)) {
        x1_actor[player_actor->number].look_at_target = nearest_actor_index;
        x1_Actor_LookAt_Set(player_actor, 1, &x1_actor[nearest_actor_index].position);
        x1_Actor_LookAt(player_actor);
        return;
    }
    x1_Actor_LookAt_Release(player_actor, 1);
}

/* Resets the player actor's state, sequence, effect slots, ladder data and look-at. */
void x1_Player_System_Init(Actor *player_actor) {
    SequenceState *sequence;
    EnemyWorkEntry *enemy_work;
    Actor *player;
    int i;

    enemy_work = &x1_enepc[player_actor->number];
    player_actor->signal = 0;
    player_actor->java_object = 0;
    /* args shares +0xc0 with the menu control; the store goes through the
     * record's own address, which keeps ActorJavaArgs' alias set (a field
     * path through the union would be alias set 0 and reorder the stores). */
    (&player_actor->args)->locator_flags = LOCATOR_FLAGS_PLAYER_INIT;
    player_actor->frame_counter = 0;
    player_actor->scale.x = player_actor->scale.y = player_actor->scale.z = player_actor->scale.w = 1.0f;
    sequence = &x1_actSequence[player_actor->number].state;
    sequence->flags = 0;
    sequence->state_flags = 0;
    sequence->cleared_on_init = 0;
    sequence->cleared_on_init_run[0] = 0;
    sequence->cleared_on_init_run[1] = 0;
    sequence->cleared_on_init_run[2] = 0;
    sequence->cleared_on_init_run[3] = 0;
    sequence->handler[0] = 0;
    sequence->handler[1] = 0;
    sequence->handler[2] = 0;
    sequence->handler[3] = 0;
    x1_UnduParamInit(&player_actor->ground_query);
    player_actor->status_flags = 0x1910;
    for (i = ACTOR_EFFECT_SLOT_COUNT - 1; i >= 0; i--) {
        player_actor->effects[i] = 0;
    }
    player_actor->effect_timer = -1;
    player_actor->effect_slot = 0;
    if (x1_GameLoopState.found_effect != 0) {
        x1_sefDeleteEffectCf(x1_GameLoopState.found_effect);
    }
    x1_GameLoopState.found_effect = 0;
    player = x1_GameLoopState.controlled_actor;
    player->flash_timer = 0;
    enemy_work->encount_lock = 0;
    for (i = 0; i < LADDER_COUNT; i++) {
        x1_GameLoopState.ladder_direction[i] = 0;
        x1_GameLoopState.ladder_height[i] = 0;
        x1_GameLoopState.ladder_bottom_exit[i] = 1;
    }
    x1_Actor_LookAt_Init(player_actor);
}

void x1_GameCfPlayerMoveParamSet(float walkThreshold, float runThreshold, float vectorRate) {
    int walkThresholdInt;
    int runThresholdInt;

    walkThresholdInt = x1_F2I(walkThreshold);
    WALK_THRESHOLD_F = walkThreshold;
    WALK_THRESHOLD_I = walkThresholdInt;
    runThresholdInt = x1_F2I(runThreshold);
    RUN_THRESHOLD_F = runThreshold;
    VECTOR_RATE = vectorRate;
    RUN_THRESHOLD_I = runThresholdInt;
}

void x1_GameCfPlayerMoveInit(void) {
    WALK_THRESHOLD_I = WALK_THRESHOLD_DEFAULT;
    WALK_THRESHOLD_F = 32.0f;
    RUN_THRESHOLD_I = RUN_THRESHOLD_DEFAULT;
    RUN_THRESHOLD_F = 96.0f;
    VECTOR_RATE = DEFAULT_VECTOR_RATE;
}

/* 1 while the player moves by its own steps on every piece: set by the logic frame's move. */
static int sPlayerSteps;

/* 1 while the player's step of the logic frame is complete and its pieces take none: the logic
 * frame took her whole step (PlayerWholeStep), or a script held her after the logic frame's move
 * and put her elsewhere (PlayerEndStep). */
static int sPlayerStepDone;

/* The floor that the player's last step found under her (GROUND_HEIGHT_NONE: none), and her fall
 * speed, turn and heading as that step left them: what PlayerEndStep ends the step with. */
static float sPlayerFloor;
static float sPlayerFallLeft;
static float sPlayerTurnLeft;
static float sPlayerHeadingLeft;

/*
 * PORT: whether the logic frame takes the player's whole step, as the original does, and the
 * picture shows it along the frame as it shows the steps of the other movers (field_step.c). The
 * steps on every piece are there for the stick, which each piece reads again. While a script holds
 * the player (GAME_LOOP_FLAG_INPUT_DISABLED: Runtime.setPlayerControl(false), a talk, the scene's
 * player_lock) no piece reads the stick, so the original's whole step misses no reading of it, and
 * the steps on the pieces only met what the logic frame changes once: a lift writes its floor into
 * the floor height table once per logic frame (tya_elevator_task.c), and the player's steps on the
 * pieces jumped up to that floor on one piece of each logic frame while the lift was shown
 * gliding, and fell onto it in bursts on the way down. When the player already overlaps a map unit
 * or actor (such as an entrance that places her slightly inside a closed door's collision box,
 * e.g. cf0220 / Segment Address 10 and cf2150 / Segment Address 3), a full logic-frame step is
 * needed to clear the overlap as on the original console; shorter piece steps remain inside the
 * collision box and are rejected back to the starting position on every piece. The choice is made
 * once per logic frame, at the player's move. The developer's switch X1_STEP_PLAYER_WHOLE takes
 * whole steps always.
 */
static int PlayerWholeStep(Actor *player) {
    return x1_step_player_whole() || (x1_GameLoopState.flags & GAME_LOOP_FLAG_INPUT_DISABLED) != 0 ||
           x1_HitCheckMapUnit(player) != -1 || HitCheckActor(player) != -1;
}

/* What the stick asks of the player in a frame: the logic frame's choice of motion reads it. */
typedef struct PlayerDrive {
    float speed;
    int stick_speed;
    float run_scale;
} PlayerDrive;

/*
 * Turns the stick (or the d-pad) into a walk or run speed and a heading, and adds the
 * velocity it asks for to the player's. The velocity is one of a whole logic frame.
 */
static void PlayerSteer(Actor *player, signed char stick_x, signed char stick_y, unsigned int buttons,
                        PlayerDrive *drive) {
    float speed = 0.0f;
    int terrain_bits;

    float length;
    float angle;

    if (buttons & (PAD_LEFT | PAD_RIGHT | PAD_UP | PAD_DOWN)) {
        stick_x = (buttons & PAD_LEFT) ? -STICK_DIGITAL_MAGNITUDE
                  : (buttons & PAD_RIGHT) ? STICK_DIGITAL_MAGNITUDE
                  : 0;
        stick_y = (buttons & PAD_UP) ? -STICK_DIGITAL_MAGNITUDE
                  : (buttons & PAD_DOWN) ? STICK_DIGITAL_MAGNITUDE
                  : 0;
    } else {
        float raw_x = x1_I2F(stick_x);
        float raw_y = x1_I2F(stick_y);

        /* Radial deadzone matching WALK_THRESHOLD_F: removes per-axis cardinal snapping
         * while preventing sub-threshold stick drift (including in camera_mode == 2). */
        if (raw_x * raw_x + raw_y * raw_y < WALK_THRESHOLD_F * WALK_THRESHOLD_F) {
            stick_x = 0;
            stick_y = 0;
        }
    }
    if (x1_GameLoopState.flags & GAME_LOOP_FLAG_REUSE_STICK) {
        stick_x = player->stick_x;
        stick_y = player->stick_y;
    } else {
        player->stick_x = stick_x;
        player->stick_y = stick_y;
    }
    if (x1_GameLoopState.camera_mode != 2) {
        float x = x1_I2F(stick_x);
        float y = x1_I2F(stick_y);

        length = __builtin_sqrtf(x * x + y * y);
        angle = atan2f(x, y) + x1_CfCameraDefine[0].angles.values[1];
    } else {
        length = -x1_I2F(stick_y);
        angle = player->rotation.y - x1_I2F(stick_x) * 0.001f;
    }
    if (STICK_RANGE <= length) {
        length = STICK_RANGE;
    }
    if (WALK_THRESHOLD_F <= length) {
        player->target_angle = angle;
        if (player->attribute_flags & ACTOR_ATTR_WALK_ONLY) {
            if (RUN_THRESHOLD_F <= length) {
                length = RUN_THRESHOLD_F - 0.1f;
            }
        }
        if (buttons & PAD_R2) {
            length = (RUN_THRESHOLD_F - 0.1f) / 1.5f;
        }
        drive->stick_speed = x1_F2I(length);
        speed = length * VECTOR_RATE;
        terrain_bits = player->attribute_flags & ACTOR_ATTR_FLOOR_MASK;
        if (!(terrain_bits & ACTOR_ATTR_FLOOR_DIR_MASK)) {
            static float rate[4] = {1.0f, 2.0f, 0.5f, 3.0f};

            speed *= rate[(u32)terrain_bits >> ACTOR_ATTR_FLOOR_SPEED_SHIFT];
        }
    } else {
        drive->stick_speed = 0;
        speed = 0.0f;
    }
    player->rotation.w = speed;
    player->velocity.x += x1_xglSin(player->target_angle) * speed;
    player->velocity.y += 0.0f;
    player->velocity.z += x1_xglCos(player->target_angle) * speed;
    {
        static float rate[4] = {1.0f, 2.0f, 0.5f, 3.0f};
        static u8 idx[16] = {0, 1, 3, 2, 5, 0, 4, 0, 7, 8, 0, 0, 6, 0, 0, 0};
        static float vec[9][2] = {
            {0.0f, 0.0f},  {0.0f, 1.0f},   {1.0f, 1.0f},  {1.0f, 0.0f},  {1.0f, -1.0f},
            {0.0f, -1.0f}, {-1.0f, -1.0f}, {-1.0f, 0.0f}, {-1.0f, 1.0f},
        };

        terrain_bits = player->attribute_flags & ACTOR_ATTR_FLOOR_MASK;
        if (terrain_bits & ACTOR_ATTR_FLOOR_DIR_MASK) {
            float scale = VECTOR_RATE * STICK_RANGE * rate[(u32)terrain_bits >> ACTOR_ATTR_FLOOR_SPEED_SHIFT];
            float *direction =
                vec[idx[((u32)terrain_bits & ACTOR_ATTR_FLOOR_DIR_MASK) >> ACTOR_ATTR_FLOOR_DIR_SHIFT]];

            player->velocity.x += scale * direction[0];
            player->velocity.z += scale * direction[1];
        }
        drive->run_scale = rate[(u32)terrain_bits >> ACTOR_ATTR_FLOOR_SPEED_SHIFT];
    }
    drive->speed = speed;
}

/*
 * Moves the player by dt of a logic frame: the stick's velocity and the fall, the collisions
 * with actors and map units and with the ground, the turn toward the heading, and the
 * transform. With dt 1 it is the original's step of a whole logic frame.
 */
static void PlayerAdvance(Actor *player, float dt) {
    AlignedVector4 position_before_move;
    UnduParam query_before_move;
    const Vector4 *before_move;
    float fall;
    float speed_after_fall;
    int hit;

    /* Apply the frame's motion, then resolve collisions with actors and map units. */
    player->velocity.x += player->acceleration.x;
    player->velocity.z += player->acceleration.z;
    /* The fall of the part: the same heights on the logic frame boundaries as a whole step. */
    fall = zstep_fall(player->velocity.y, player->acceleration.y, dt);
    speed_after_fall = dt == 1.0f ? fall : player->velocity.y + player->acceleration.y * dt;
    player->velocity.y = fall;
    position_before_move = player->position;
    query_before_move = player->ground_query;
    before_move = &position_before_move;
    /* From here to the ground check the velocity is the way of the part, as it is the way of the
     * whole step in the original: the pushes out of units and actors take it back from the
     * position, and that of a whole step would throw the player back by the parts not made. */
    if (dt != 1.0f) {
        player->velocity.x *= dt;
        player->velocity.z *= dt;
    }
    player->position.x += player->velocity.x;
    player->position.z += player->velocity.z;
    x1_HitCheckMapUnitWithNyuru(player);
    hit = HitCheckActor(player);
    if (hit != -1) {
        NyuruActor(player, &x1_actor[hit]);
    }
    player->velocity.x = player->position.x - before_move->x;
    player->velocity.z = player->position.z - before_move->z;
    player->status_flags = (player->status_flags & 0xfff8) | 2;
    player->position.x = before_move->x;
    player->position.z = before_move->z;
    {
        float floor_height = x1_UnduCheck(&player->position.x, &player->velocity, &player->ground_query);

        if (dt != 1.0f) {
            /* The velocity goes back from the part's displacement to one of a whole logic frame. */
            player->velocity.x = zgs_console_div(player->velocity.x, dt);
            player->velocity.z = zgs_console_div(player->velocity.z, dt);
            player->velocity.y = speed_after_fall;
        }
        /* Reject an overhead-ceiling snap when the player was already on a known floor (not a script warp). */
        if (floor_height != GROUND_HEIGHT_NONE && query_before_move.queryCursor != 0 &&
            (query_before_move.attrMask & UNDU_QUERY_SAME_LEVEL) && !(query_before_move.attrMask & 0x1000) &&
            floor_height > position_before_move.y + query_before_move.limit) {
            player->position = position_before_move;
            player->ground_query = query_before_move;
            sPlayerFloor = position_before_move.y;
        } else {
            sPlayerFloor = floor_height;
            if (floor_height != GROUND_HEIGHT_NONE && player->position.y < floor_height) {
                player->position.y = floor_height;
                player->velocity.y = 0.0f;
            }
        }
    }
    if (x1_HitCheckMapUnit(player) != -1) {
        player->position = position_before_move;
        player->ground_query = query_before_move;
    }
    /* Turn toward the target heading, then rebuild the player's transform. */
    player->rotation.y = x1_Get_Cursol_by_Reduce_Speed_Angle_Loop(
        player->rotation.y, player->target_angle, dt == 1.0f ? 4.0f : zgs_console_div(1.0f, zstep_blend(0.25f, dt)));
    x1_xglMatrixStackUnit();
    x1_xglMatrixStackTrans(&player->position.x);
    x1_xglMatrixStackRotZ(player->rotation.z);
    x1_xglMatrixStackRotY(player->rotation.y);
    x1_xglMatrixStackRotX(player->rotation.x);
}

/*
 * Where the player was when the event lines were checked last, and where its own steps have left
 * it since. The check of a line takes the way from previous_position to the player. The original
 * moves the player once per check, so that way starts where the frame found it. With steps on
 * every piece the player has gone on after the check, and the way must start at the check, or a
 * line crossed on those pieces is never seen. A player that something else has put elsewhere (a
 * script, an entrance) has no such way, as in the original.
 */
static Vector4 sPlayerChecked;
static Vector4 sPlayerLeft;
static const Actor *sPlayerWho;

static int PlayerStandsWhereLeft(const Actor *player) {
    return sPlayerWho == player && sPlayerLeft.x == player->position.x && sPlayerLeft.y == player->position.y &&
           sPlayerLeft.z == player->position.z;
}

static void PlayerStepFrom(Actor *player) {
    const Vector4 *from = PlayerStandsWhereLeft(player) ? &sPlayerChecked : &player->position;

    player->previous_position.x = from->x;
    player->previous_position.y = from->y;
    player->previous_position.z = from->z;
    sPlayerWho = 0;
}

/*
 * Advances the player by one frame: flash and ladder state, stick-driven
 * velocity, collision with actors and map units, then the transform.
 */
void x1_GameCfPlayerMove(void) {
    Actor *player = x1_GameLoopState.controlled_actor;
    float run_scale = 1.0f;
    float speed;
    int stick_speed;
    int terrain_bits;
    int ground_effect;
    int whole;
    PlayerDrive drive = {0.0f, 0, 1.0f};

    sPlayerSteps = 0;
    sPlayerStepDone = 0;
    x1_ActStepBegin(player);
    if (x1_Check_EnemyBurn() == 0 && x1_xglSoundEffectCheckID(SE_ID_DAMAGE_EXPLOSION) != 0) {
        x1_xglSoundEffectStopID(SE_ID_DAMAGE_EXPLOSION, 0);
    }
    if (x1_Check_EnemyElec() == 0 && x1_xglSoundEffectCheckID(SE_ID_DAMAGE_ELECTRIC) != 0) {
        x1_xglSoundEffectStopID(SE_ID_DAMAGE_ELECTRIC, 0);
    }
    if (x1_Check_EnemyFound() == 0) {
        if (x1_GameLoopState.found_effect != 0) {
            x1_sefDeleteEffectCf(x1_GameLoopState.found_effect);
        }
        x1_GameLoopState.found_effect = 0;
    }
    /* Blink the player while its flash timer runs. */
    if (player->flash_timer != 0) {
        if (--player->flash_timer <= 0) {
            player->flash_timer = 0;
            player->flags &= ~ACTOR_FLAG_TRANSLUCENT;
        } else {
            unsigned short phase = player->flash_timer;

            if (!(phase & 1) || (short)phase >= 19) {
                player->flags |= ACTOR_FLAG_TRANSLUCENT;
                player->drawEnv.flags |= 3;
                player->drawEnv.alpha = ACTOR_TRANSLUCENT_ALPHA;
                player->drawEnv.transparency = 0.5f;
            } else {
                player->flags &= ~ACTOR_FLAG_TRANSLUCENT;
            }
        }
    }
    /* While Ladder_Main handles the frame, normal ground movement is skipped. */
    if (x1_Ladder_Main(player) == 1) {
        player->flags &= ~0x20;
        return;
    }
    /* On the ground the player's own steps move it on every piece: nothing is left to show
     * along a recorded step. A whole step is shown along the record (PlayerWholeStep). */
    whole = PlayerWholeStep(player);
    if (!whole) {
        x1_ActStepCancel(player);
    }
    speed = 0.0f;
    stick_speed = 0;
    player->flags |= 0x20;
    player->acceleration.y = -0.05f;
    PlayerStepFrom(player);
    player->velocity.x = 0.0f;
    player->velocity.z = 0.0f;
    player->acceleration.x = 0.0f;
    player->acceleration.z = 0.0f;
    /* Turn the stick (or d-pad) into a walk or run speed and a heading. */
    if (!(x1_GameLoopState.flags & GAME_LOOP_FLAG_INPUT_DISABLED) && x1_SCRIPT_getCfTime() >= 3) {
        XglPadRecord *pad = &x1_PadData[0];

        PlayerSteer(player, pad->position[PLAYER_STICK_X], pad->position[PLAYER_STICK_Y], pad->buttons, &drive);
        speed = drive.speed;
        stick_speed = drive.stick_speed;
        run_scale = drive.run_scale;
    }
    /* Choose the idle, walk or run motion from the stick magnitude. */
    if (!(x1_GameLoopState.flags & GAME_LOOP_FLAG_MOTION_FROZEN)) {
        int abs_speed = stick_speed;

        if (abs_speed < 0) {
            abs_speed = -abs_speed;
        }

        if (abs_speed < WALK_THRESHOLD_I) {
            if (player->animation.slot.currentDataId != 0x1b) {
                x1_ACT_setMotion2(player, MOTION_ID_IDLE, MOTION_BLEND_DEFAULT);
            }
            player->animation.slot.speed = 0.033333335f;
        } else if (abs_speed < RUN_THRESHOLD_I) {
            x1_ACT_setMotion2(player, MOTION_ID_WALK, MOTION_BLEND_DEFAULT);
            player->animation.slot.speed = zgs_console_div(speed * 0.5f, run_scale);
        } else {
            x1_ACT_setMotion2(player, MOTION_ID_RUN, MOTION_BLEND_DEFAULT);
            player->animation.slot.speed = zgs_console_div(speed * 0.23333335f, run_scale);
            x1_Enemy_FindByEar(player, &player->position);
        }
    }
    /* Spawn the ground effect of the floor under the player while it moves or the floor loops one. */
    speed = __builtin_fabsf(speed);
    ground_effect = x1_Get_EffectCode(x1_Get_Attr(&player->position, 0, 0));
    /* The original read the entry before the loop table for a floor without an effect (-1). */
    if (0.01f < speed || (ground_effect != -1 && x1_EfTab_Loop[ground_effect] == 1)) {
        if (ground_effect != -1) {
            if (x1_EfTab_Intr[ground_effect] != -1) {
                player->effect_timer++;
            }
            if ((x1_EfTab_Intr[ground_effect] != -1 && player->effect_timer >= x1_EfTab_Intr[ground_effect]) ||
                player->effect_timer == -1) {
                SchedulerState *effect = x1_sefCreateEffectCf(x1_EfTab_Code[ground_effect], 0, 0);

                player->effects[player->effect_slot] = effect;
                if (effect != 0) {
                    effect->caster = player;
                    player->effect_timer = 0;
                    player->effect_slot = (player->effect_slot + 1) % ACTOR_EFFECT_SLOT_COUNT;
                }
            }
        } else {
            player->effect_timer = ground_effect;
        }
    }
    /* A whole step: the logic frame's, which the record shows along the frame. Otherwise the step
     * of this piece of the logic frame, and the pieces that follow take theirs from
     * x1_GameCfPlayerPiece, each with the stick as it is then. */
    if (whole) {
        PlayerAdvance(player, 1.0f);
        sPlayerStepDone = 1;
    } else {
        PlayerAdvance(player, x1_Step.dt);
        sPlayerSteps = 1;
        sPlayerChecked = player->position;
        sPlayerLeft = player->position;
        sPlayerWho = player;
        sPlayerFallLeft = player->velocity.y;
        sPlayerTurnLeft = player->rotation.y;
        sPlayerHeadingLeft = player->target_angle;
    }
    if (x1_GameLoopState.shoot_control & 1) {
        x1_ShootMapUnit();
    }
    x1_LookAt_Player(player);
    x1_ActStepMotion(player);
    x1_GameIdLightSet(player, 0);
    x1_Set_Shadow(player);
    x1_Get_EnemyIDPos(&player->position, &x1_EnemyTarget.vector);
    if (!(x1_GameLoopState.flags & GAME_LOOP_FLAG_INPUT_DISABLED)) {
        x1_Check_Locater(player);
    }
}

/* A logic frame that holds the player (an item window, a talk, the look-at sequence, a menu)
 * does not move it, and the pieces after it must not move it with the stick either: the player
 * would walk on with a frozen motion while the logic frame stands still. */
void x1_GameCfPlayerPieceStop(void) {
    sPlayerSteps = 0;
    sPlayerStepDone = 0;
}

/* PORT: how near her turn is to the one her last step left when a script has not set it: a turn
 * written back through degrees can differ in its last bits (PlayerEndStep). */
#define PLAYER_TURN_KEPT 1e-5f

/*
 * PORT: ends the player's step of the logic frame after a script has held her and put her
 * elsewhere: she is held and no longer stands where her last step left her, which is all that is
 * known here, so whatever moved her counts as such a placement. The scripts run after
 * the player's move (x1_GameModeCfMain), and the original took her whole step at the move: she
 * stays where the script has put her until the next logic frame, where the steps of the remaining
 * pieces would carry her on from there, against a floor that the original's step did not meet.
 * What the original's step did before the script and her steps on the pieces have not done yet is
 * added here at once: the rest of the fall and of its speed, ending on the floor that her last
 * step found under her where she stood then, and the rest of the turn towards the heading she had
 * then (zstep_fall and zstep_blend add up over the pieces).
 * A height, a fall speed or a turn that differs from what her last step left counts as set by the
 * script and stays as it is. The turn is compared within PLAYER_TURN_KEPT, because a script that
 * reads her turn and writes it back passes it through degrees (Chr.getRotate, Chr.setRotate),
 * which can move the value's last bits: such a turn is the one her step left, not a new one. A
 * turn that a script sets that near to it is taken for her step's as well.
 * A value that was set cannot be told from one that was changed by some amount (Chr.setTranslate
 * writes all of the script object's position either way). Had something changed her height while
 * she fell, her turn or her fall speed by some amount in such a logic frame instead, the rest of
 * the logic frame's fall, turn or gain in speed would be missing from that value, where the steps
 * on the remaining pieces made it.
 */
static void PlayerEndStep(Actor *player) {
    const float rest = 1.0f - x1_StepPhase;
    float fall;
    int landed;

    if (!(rest > 0.0f)) {
        return;
    }
    fall = zstep_fall(sPlayerFallLeft, player->acceleration.y, rest);
    landed = sPlayerFloor != GROUND_HEIGHT_NONE && sPlayerLeft.y + fall < sPlayerFloor;
    if (player->position.y == sPlayerLeft.y) {
        player->position.y = landed ? sPlayerFloor : sPlayerLeft.y + fall;
    }
    if (player->velocity.y == sPlayerFallLeft) {
        player->velocity.y = landed ? 0.0f : sPlayerFallLeft + player->acceleration.y * rest;
    }
    if (__builtin_fabsf(player->rotation.y - sPlayerTurnLeft) < PLAYER_TURN_KEPT) {
        player->rotation.y = x1_Get_Cursol_by_Reduce_Speed_Angle_Loop(player->rotation.y, sPlayerHeadingLeft,
                                                                      zgs_console_div(1.0f, zstep_blend(0.25f, rest)));
    }
}

/*
 * A piece of a frame that starts no logic frame: the player goes on by the piece's length, with
 * the stick as it is now. What the logic frame decides once (the motion, the ground effects,
 * the triggers) stays its own. After a whole step (PlayerWholeStep) the record shows the player,
 * and the piece takes no step; nor does it after a script has held her and put her elsewhere
 * since the logic frame's move (PlayerEndStep).
 */
void x1_GameCfPlayerPiece(void) {
    Actor *player = x1_GameLoopState.controlled_actor;
    PlayerDrive drive = {0.0f, 0, 1.0f};

    if (player == 0 || !(x1_Step.dt > 0.0f)) {
        return;
    }
    if (sPlayerSteps && (x1_GameLoopState.flags & GAME_LOOP_FLAG_INPUT_DISABLED) && sPlayerWho == player &&
        !PlayerStandsWhereLeft(player)) {
        PlayerEndStep(player);
        sPlayerSteps = 0;
        sPlayerStepDone = 1;
    }
    if (sPlayerStepDone) {
        /* PORT: the blends of the lights at the part of the logic frame reached (none with
         * X1_STEP_PLAYER_WHOLE, x1_GameIdLightSet), and the shadow towards the nearest enemy that
         * casts one, as the steps on the pieces update them. After a whole step both run before
         * x1_FieldStepPiece, on the positions that the piece before showed: the shadow's
         * direction lags one piece. */
        x1_GameIdLightSet(player, 0);
        x1_Set_Shadow(player);
        return;
    }
    if (!sPlayerSteps) {
        return;
    }
    if (!PlayerStandsWhereLeft(player)) {
        /* Something else has put the player here: the way to the next check starts here. */
        sPlayerChecked = player->position;
        sPlayerWho = player;
    }
    player->acceleration.y = -0.05f;
    player->velocity.x = 0.0f;
    player->velocity.z = 0.0f;
    player->acceleration.x = 0.0f;
    player->acceleration.z = 0.0f;
    if (!(x1_GameLoopState.flags & GAME_LOOP_FLAG_INPUT_DISABLED) && x1_SCRIPT_getCfTime() >= 3) {
        signed char stick[4];
        unsigned int buttons;

        x1_xglPadReadNow(0, stick, &buttons);
        PlayerSteer(player, stick[PLAYER_STICK_X], stick[PLAYER_STICK_Y], buttons, &drive);
    }
    PlayerAdvance(player, x1_Step.dt);
    sPlayerLeft = player->position;
    sPlayerFallLeft = player->velocity.y;
    sPlayerTurnLeft = player->rotation.y;
    sPlayerHeadingLeft = player->target_angle;
    if (player->look_at_target != -1) {
        x1_Actor_LookAt(player);
    }
    x1_GameIdLightSet(player, 0);
    x1_Set_Shadow(player);
}

/* Returns the index of the first other actor whose body overlaps the player's, or -1. */
static short HitCheckActor(Actor *player_actor) {
    short i;
    float dx;
    float dz;
    float distance;
    float minimum_body_radius;
    float maximum_height_difference;
    Vector4 *pos;

    minimum_body_radius = HIT_CHECK_MIN_BODY_RADIUS;
    maximum_height_difference = HIT_CHECK_MAX_HEIGHT_DIFFERENCE;
    for (i = 0; i < ACTOR_COUNT; i++) {
        if (!x1_CheckActorExist(&x1_actor[i])) {
            continue;
        }
        if (player_actor->number == i) {
            continue;
        }
        pos = &x1_actor[i].position;
        if (x1_actor[i].body_radius < minimum_body_radius) {
            continue;
        }
        if (maximum_height_difference < __builtin_fabsf(player_actor->position.y - pos->y)) {
            continue;
        }
        dx = player_actor->position.x - pos->x;
        dz = player_actor->position.z - pos->z;
        distance = __builtin_sqrtf(dx * dx + dz * dz);
        if (distance <= player_actor->body_radius + x1_actor[i].body_radius) {
            return i;
        }
    }
    return -1;
}

/*
 * Moves the player to the edge of `other`'s body. Returns 0 and restores the
 * previous position when the new spot collides with an actor or map unit.
 */
static int NyuruActor(Actor *player_actor, Actor *other) {
    float angle;
    float reach;
    Vector4 contact;
    int hit;

    angle = x1_Get_Angle(&player_actor->position, &other->position);
    player_actor->position.x -= player_actor->velocity.x;
    player_actor->position.z -= player_actor->velocity.z;
    reach = player_actor->body_radius + other->body_radius + NYURU_REACH_MARGIN;
    contact.x = other->position.x - reach * x1_xglSin(angle);
    contact.z = other->position.z - reach * x1_xglCos(angle);
    player_actor->velocity.x = contact.x - player_actor->position.x;
    player_actor->velocity.z = contact.z - player_actor->position.z;
    player_actor->position.x += player_actor->velocity.x;
    player_actor->position.z += player_actor->velocity.z;
    hit = HitCheckActor(player_actor);
    if (hit != -1) {
        player_actor->position.x -= player_actor->velocity.x;
        player_actor->position.z -= player_actor->velocity.z;
        return 0;
    }
    if (x1_HitCheckMapUnit(player_actor) != hit) {
        player_actor->position.x -= player_actor->velocity.x;
        player_actor->position.z -= player_actor->velocity.z;
        return 0;
    }
    return 1;
}

/* Aims the player's look-at at the locked map unit, 1.0 above its position. */
void x1_PlayerLookAtAim(void) {
    int look_at_target;
    void *player_actor;
    AlignedVector4 target_position;

    look_at_target = x1_GameLoopState.aim_unit_index;
    player_actor = x1_GameLoopState.controlled_actor;
    target_position = x1_MapUnit[look_at_target].position;
    target_position.y += 1.0f;
    x1_Actor_LookAt_Set(player_actor, 0, &target_position);
    x1_Actor_LookAt(player_actor);
}

/* The player's block: the first block of the resource table once GameCfPlayerLoadResource took it, or null. */
unsigned char *x1_GameCfPlayerBlock(void) {
    if (x1_GameResource[0].size != PLAYER_RESOURCE_SIZE) {
        return 0;
    }
    return x1_GameResource[0].address;
}

/* The leading word of the file at offset in the player's block. */
static int playerBlockTag(const unsigned char *block, int offset) {
    int tag;

    __builtin_memcpy(&tag, block + offset, sizeof(tag));
    return tag;
}

/*
 * Reads the file path into the player's block at offset, where capacity bytes
 * are free. The original read the file without a limit. A file that does not
 * fit would run into the next file of the block, or out of the block, so it is
 * not read here.
 */
static void playerBlockRead(const char *path, unsigned char *block, int offset, int capacity) {
    int size = x1_xglCdGetFileSize(path);

    if (size > capacity) {
        printf("GameCfPlayerLoadResource: %s has %d bytes, its place in the player's block %d\n", path, size,
               capacity);
        return;
    }
    x1_xglCdReadFile(path, block + offset, 0, 1);
    /* The scene renderer draws the player's model and texture set through their twins,
     * as it does for the files that the resource loader reads. */
    x1_nml_twin_register_file(path, block + offset);
}

/*
 * Loads the player's model, motion and sound files into the player's block.
 * With use_cache == 0, returns early when the block already holds this
 * player and costume.
 */
void x1_GameCfPlayerLoadResource(int use_cache) {
    char path[256];
    char leader_se_name[64];
    char *name_end;
    unsigned short player_id;
    unsigned char curry;
    void *player;
    unsigned char *block;
    int header_0;
    int header_2;

    player_id = ((LookAtSavedPartyPrefix *)x1_SaveData)->player_character_id;
    curry = 0;
    player = x1_GameLoopState.controlled_actor;
    if (x1_GameResource[1].address == 0) {
        x1_GameResourceAlloc(PLAYER_RESOURCE_SIZE);
    } else if (x1_GameResource[0].size != PLAYER_RESOURCE_SIZE) {
        DEBUG_BREAK();
    }
    if (x1_GameResource[2].address == 0) {
        x1_GameResourceAlloc(0);
    }
    block = x1_GameCfPlayerBlock();
    if (player_id == 1) {
        if (x1_xglFlagsGet(0x19, 1) != 0) {
            if (x1_xglFlagsGet(0x1a, 1) == 0) {
                player_id = 9;
            }
        }
        if (x1_xglFlagsGet(0x73, 1) != 0) {
            curry = (x1_xglFlagsGet(0x7b, 1) == 0);
        }
    }
    x1_RES_GetLeaderSeName(leader_se_name);
    x1_xglSoundSendEffect(0, 0, 2);
    x1_xglSoundLoadEffect(leader_se_name, x1_GameResourceGetFreeAddr(), 2);
    /* The original wrote to its fixed addresses whatever the table held. Without the block nothing is read. */
    if (block == 0) {
        printf("GameCfPlayerLoadResource: the first resource block is not the player's block\n");
        return;
    }

    if (use_cache == 0) {
        header_0 = playerBlockTag(block, PLAYER_LEX_OFFSET);
        if (header_0 == TAG_LEX) {
            if (playerBlockTag(block, PLAYER_XTX_OFFSET) == TAG_XTX) {
                header_2 = playerBlockTag(block, PLAYER_JNT_OFFSET);
                if (header_2 == TAG_JNT) {
                    if (playerBlockTag(block, PLAYER_ALT_LEX_OFFSET) == header_0) {
                        if (playerBlockTag(block, PLAYER_ALT_JNT_OFFSET) == header_2 &&
                            (playerBlockTag(block, PLAYER_FPK_OFFSET) & 0xffffff) == TAG_FPK &&
                            GameCfPlayerLoadResource_preCID == player_id) {
                            if (GameCfPlayerLoadResource_preCurry == curry) {
                                return;
                            }
                        }
                    }
                }
            }
        }
    }

    GameCfPlayerLoadResource_preCID = player_id;
    GameCfPlayerLoadResource_preCurry = curry;
    x1_RES_GetMdlFileName(path, player_id);
    name_end = path;
    if (path[0] != 0) {
        do {
            name_end++;
        } while (*name_end != 0);
    }
    __builtin_strcpy(name_end, ".lex");
    playerBlockRead(path, block, PLAYER_LEX_OFFSET, PLAYER_XTX_OFFSET - PLAYER_LEX_OFFSET);
    __builtin_strcpy(name_end, ".xtx");
    playerBlockRead(path, block, PLAYER_XTX_OFFSET, PLAYER_JNT_OFFSET - PLAYER_XTX_OFFSET);
    __builtin_strcpy(name_end, ".jnt");
    playerBlockRead(path, block, PLAYER_JNT_OFFSET, PLAYER_ALT_LEX_OFFSET - PLAYER_JNT_OFFSET);
    x1_RES_GetMdlFileName(path, player_id | 0x10000);
    name_end = path;
    if (path[0] != 0) {
        do {
            name_end++;
        } while (*name_end != 0);
    }
    __builtin_strcpy(name_end, ".lex");
    playerBlockRead(path, block, PLAYER_ALT_LEX_OFFSET, PLAYER_ALT_JNT_OFFSET - PLAYER_ALT_LEX_OFFSET);
    __builtin_strcpy(name_end, ".jnt");
    playerBlockRead(path, block, PLAYER_ALT_JNT_OFFSET, PLAYER_FPK_OFFSET - PLAYER_ALT_JNT_OFFSET);
    if (curry == 0) {
        sprintf(path, "data\\motion\\%s.fpk", x1_RES_GetMotBaseName(player_id));
    } else {
        __builtin_strcpy(path, "data\\motion\\shion_curry.fpk");
    }
    playerBlockRead(path, block, PLAYER_FPK_OFFSET, PLAYER_RESOURCE_SIZE - PLAYER_FPK_OFFSET);
    /* The developers' shop test (ShopTest) leaves the shop with no field and so no controlled
     * actor. The original then set the motion, model wrapper and hand of a null actor: it
     * wrote the actor's motion slot words into the console's kernel memory near address 0.
     * The port reports it once and leaves the actor alone. */
    if (player == 0) {
        static int reported;

        if (!reported) {
            reported = 1;
            X1_ORIGINAL_DEFECT(B8, "GameCfPlayerLoadResource: no controlled actor to give the player's motion");
        }
        return;
    }
    x1_ACT_setMotion2(player, 0, 8);
    x1_ACT_setModelWrapper(player, 0);
    x1_ACT_setHumanHand(player, 0);
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const char x1_ResShion6HName[16] = "shion6_h";

const char x1_ResShion5HShion1HName[24] = "+shion5_h,shion1_h";

const char x1_ResShion4HShionHName[24] = "+shion4_h,shion_h";

const char x1_ResShion3HName[16] = "shion3_h";

const char x1_ResShion2HName[16] = "shion2_h";

const char x1_ResShion1HShion5HName[24] = "+shion1_h,shion5_h";

const char x1_ResKosmosH6Name[16] = "kosmos_h6";

const char x1_ResKosmosH5Name[16] = "kosmos_h5";

const char x1_ResKosmosH4Name[16] = "kosmos_h4";

const char x1_ResKosmosH3Name[16] = "kosmos_h3";

const char x1_ResKosmosH2Name[16] = "kosmos_h2";

const char x1_ResKosmosH1Name[16] = "kosmos_h1";

const char x1_ResShitanHName[16] = "shitan_h";

const char x1_ResKosmosHName[16] = "kosmos_h";

const char x1_ResShionHShion4HName[24] = "+shion_h,shion4_h";

const char x1_ResShion5Shion1Name[16] = "+shion5,shion1";

const char x1_ResShion1Shion5Name[16] = "+shion1,shion5";

const char x1_ResShionChName[16] = "shion_ch";

const char x1_ResShionShion4Name[16] = "+shion,shion4";

const char x1_ResAlbelt3HName[16] = "albelt3_h";

const char x1_ResHammerHHammerName[24] = "+hammer_h,hammer";

const char x1_ResTonnyHTonnyName[16] = "+tonny_h,tonny";

const char x1_ResGaignunHName[16] = "gaignun_h";

const char x1_ResAndrewHAndrew6Name[24] = "+andrew_h,andrew6";

const char x1_ResAndrewHAndrew5Name[24] = "+andrew_h,andrew5";

const char x1_ResAndrewHAndrew4Name[24] = "+andrew_h,andrew4";

const char x1_ResAndrewHAndrew3Name[24] = "+andrew_h,andrew3";

const char x1_ResAndrewHAndrew2Name[24] = "+andrew_h,andrew2";

const char x1_ResAndrewHAndrew1Name[24] = "+andrew_h,andrew1";

const char x1_ResAndrewHAndrewName[24] = "+andrew_h,andrew";

const char x1_ResVirgil3HName[16] = "virgil3_h";

const char x1_ResVirgil1HName[16] = "virgil1_h";

const char x1_ResAlbelt2HName[16] = "albelt2_h";

const char x1_ResVirgil4HName[16] = "virgil4_h";

const char x1_ResVirgil2HName[16] = "virgil2_h";

const char x1_ResKebin1HName[16] = "kebin1_h";

const char x1_ResMatehwsHMatehwsName[24] = "+matehws_h,matehws";

const char x1_ResVirgilHName[16] = "virgil_h";

const char x1_ResAlbeltHName[16] = "albelt_h";

const char x1_ResMarglisHName[16] = "marglis_h";

const char x1_ResJoachim1Name[16] = "joachim1";

const char x1_ResCecilia1Name[16] = "cecilia1";

const char x1_ResAndDaugName[16] = "and_daug";

const char x1_ResAndWifeName[16] = "and_wife";

const char x1_ResMoriyamaName[16] = "moriyama";

const char x1_ResStepMamName[16] = "step_mam";

const char x1_ResMatehws1Name[16] = "matehws1";

const char x1_ResGaignun1Name[16] = "gaignun1";

const char x1_ResMarglis1Name[16] = "marglis1";

const char x1_ResBrealW1Name[16] = "breal_w1";

const char x1_ResBrealM4Name[16] = "breal_m4";

const char x1_ResBrealM3Name[16] = "breal_m3";

const char x1_ResBrealM2Name[16] = "breal_m2";

const char x1_ResBrealM1Name[16] = "breal_m1";

const char x1_ResKingCatName[16] = "king_cat";

const char x1_ResPilotNoName[16] = "pilot_no";

const char x1_ResInnGirlName[16] = "inn_girl";

const char x1_ResBreadChName[16] = "bread_ch";

const char x1_ResKidswB2Name[16] = "kidsw_b2";

const char x1_ResKidswB1Name[16] = "kidsw_b1";

const char x1_ResKidswA2Name[16] = "kidsw_a2";

const char x1_ResKidswA1Name[16] = "kidsw_a1";

const char x1_ResKidsmB2Name[16] = "kidsm_b2";

const char x1_ResKidsmB1Name[16] = "kidsm_b1";

const char x1_ResKidsmA2Name[16] = "kidsm_a2";

const char x1_ResKidsmA1Name[16] = "kidsm_a1";

const char x1_ResGrFinalName[16] = "gr_final";

const char x1_ResEwpHg01Name[16] = "ewp_hg01";

const char x1_ResBossBossPath[16] = "boss\\boss_";

const char x1_ResFereFerePath[16] = "fere\\fere_";

const char x1_ResFesoFesoPath[16] = "feso\\feso_";

const char x1_ResFeroFeroPath[16] = "fero\\fero_";

const char x1_ResFemaFemaPath[16] = "fema\\fema_";

const char x1_ResUtroUtroPath[16] = "utro\\utro_";

const char x1_ResUtsoUtsoPath[16] = "utso\\utso_";

const char x1_ResUtreUtrePath[16] = "utre\\utre_";

const char x1_ResUtmaUtmaPath[16] = "utma\\utma_";

const char x1_ResGunoGunoPath[16] = "guno\\guno_";

const char x1_ResMobj000MobjPath[16] = "mobj000\\mobj_";

const char x1_ResAobj000AccPath[16] = "aobj000\\acc_";

const char x1_ResMusobjMusPath[16] = "musobj\\mus_";

const char x1_ResMufobjMufPath[16] = "mufobj\\muf_";

const char x1_ResMuxobjMuxPath[16] = "muxobj\\mux_";

const char x1_ResTreobjTrePath[16] = "treobj\\tre_";

const char x1_ResMuwobjMuwPath[16] = "muwobj\\muw_";

const char x1_ResMuobjMUPath[16] = "muobj\\MU_";

const char x1_ResGuno307Name[16] = "guno_307";

const char x1_ResGuno325Name[16] = "guno_325";

const char x1_ResGuno324Name[16] = "guno_324";

const char x1_ResGuno323Name[16] = "guno_323";

const char x1_ResGuno305Name[16] = "guno_305";

const char x1_ResGuno304Name[16] = "guno_304";

const char x1_ResGuno303Name[16] = "guno_303";

const char x1_ResGuno302Name[16] = "guno_302";

const char x1_ResGuno301Name[16] = "guno_301";

const char x1_ResGuno001CfName[16] = "guno001_cf";

const char x1_ResYoungwCfName[16] = "youngw_cf";

const char x1_ResYoungmCfName[16] = "youngm_cf";

const char x1_ResWomanCfName[16] = "woman_cf";

const char x1_ResSoldiermCfName[16] = "soldierm_cf";

const char x1_ResSoldierwCfName[16] = "soldierw_cf";

const char x1_ResMiddlewCfName[16] = "middlew_cf";

const char x1_ResMiddlemCfName[16] = "middlem_cf";

const char x1_ResAllenCfName[16] = "allen_cf";

const char x1_ResShitanCfName[16] = "shitan_cf";

const char x1_ResZiggyCfName[16] = "ziggy_cf";

const char x1_ResChaosCfName[16] = "chaos_cf";

const char x1_ResKosmosCfName[16] = "kosmos_cf";

const char x1_ResShionCfName[16] = "shion_cf";

const char x1_ResDataSceneItaiPath[24] = "data\\scene\\itai\\";

const char x1_ResDataSceneYagiPath[24] = "data\\scene\\yagi\\";

const char x1_ResDataSceneSugisawaPath[24] = "data\\scene\\sugisawa\\";

const char x1_ResDataSceneSatoPath[24] = "data\\scene\\sato\\";

const char x1_ResDataSceneKeiichiPath[24] = "data\\scene\\keiichi\\";

const char x1_ResDataSceneKuramotoPath[24] = "data\\scene\\kuramoto\\";

const char x1_ResDataSceneYajimaPath[24] = "data\\scene\\yajima\\";

const char x1_ResDataSceneNakaharaPath[24] = "data\\scene\\nakahara\\";

const char x1_ResDataSceneNvYonePath[24] = "data\\scene\\nv-yone\\";

const char x1_ResDataSceneKojiPath[24] = "data\\scene\\koji\\";

const char x1_ResDataSceneKonishiPath[24] = "data\\scene\\konishi\\";

const char x1_ResDataSceneSakisakoPath[24] = "data\\scene\\sakisako\\";

const char x1_ResDataSceneKojimaPath[24] = "data\\scene\\kojima\\";

const char x1_ResDataSceneFujiPath[24] = "data\\scene\\fuji\\";

const char x1_ResDataSceneGashPath[24] = "data\\scene\\gash\\";

const char x1_ResDataSceneEventPath[24] = "data\\scene\\event\\";

const char x1_ResDataSceneCfPath[16] = "data\\scene\\cf\\";

const char x1_ResDataSceneCheckPath[24] = "data\\scene\\check\\";

const char x1_ResDataSceneTestPath[24] = "data\\scene\\test\\";

const char x1_ResDataScenePath[16] = "data\\scene\\";

const char x1_ResMomo6Name[8] = "momo6";

const char x1_ResMomo5HName[8] = "momo5_h";

const char x1_ResMomo5Name[8] = "momo5";

const char x1_ResJr4Name[8] = "jr4";

const char x1_ResJr1HName[8] = "jr1_h";

const char x1_ResZiggyHName[8] = "ziggy_h";

const char x1_ResJrHName[8] = "jr_h";

const char x1_ResMomoHName[8] = "momo_h";

const char x1_ResChaosHName[8] = "chaos_h";

const char x1_ResShitan2Name[8] = "shitan2";

const char x1_ResShitan1Name[8] = "shitan1";

const char x1_ResZiggy1Name[8] = "ziggy1";

const char x1_ResJr3Name[8] = "jr3";

const char x1_ResJr2Name[8] = "jr2";

const char x1_ResJr1Name[8] = "jr1";

const char x1_ResMomo4Name[8] = "momo4";

const char x1_ResMomo3Name[8] = "momo3";

const char x1_ResMomo2Name[8] = "momo2";

const char x1_ResMomo1Name[8] = "momo1";

const char x1_ResChaos2Name[8] = "chaos2";

const char x1_ResChaos1Name[8] = "chaos1";

const char x1_ResKosmos5Name[8] = "kosmos5";

const char x1_ResKosmos3Name[8] = "kosmos3";

const char x1_ResKosmos2Name[8] = "kosmos2";

const char x1_ResKosmos1Name[8] = "kosmos1";

const char x1_ResShionName[8] = "shion";

const char x1_ResShion3Name[8] = "shion3";

const char x1_ResShion2Name[8] = "shion2";

const char x1_ResShitanName[8] = "shitan";

const char x1_ResZiggyName[8] = "ziggy";

const char x1_ResJrName[8] = "jr";

const char x1_ResMomoName[8] = "momo";

const char x1_ResChaosName[8] = "chaos";

const char x1_ResKosmosName[8] = "kosmos";

const char x1_ResAndrew9Name[8] = "andrew9";

const char x1_ResFeb1Name[8] = "feb1";

const char x1_ResAndrew8Name[8] = "andrew8";

const char x1_ResAndrew7Name[8] = "andrew7";

const char x1_ResAndrew6Name[8] = "andrew6";

const char x1_ResAndrew5Name[8] = "andrew5";

const char x1_ResEllyHName[8] = "elly_h";

const char x1_ResFriedHName[8] = "fried_h";

const char x1_ResKebinHName[8] = "kebin_h";

const char x1_ResAllenHName[8] = "allen_h";

const char x1_ResCath1Name[8] = "cath1";

const char x1_ResChiefName[8] = "chief";

const char x1_ResVanName[8] = "van";

const char x1_ResElly2Name[8] = "elly2";

const char x1_ResKJoachName[8] = "k_joach";

const char x1_ResShalronName[8] = "shalron";

const char x1_ResHynlinName[8] = "hynlin";

const char x1_ResTogashiName[8] = "togashi";

const char x1_ResPelegriName[8] = "pelegri";

const char x1_ResShiMamName[8] = "shi_mam";

const char x1_ResShiDadName[8] = "shi_dad";

const char x1_ResCathName[8] = "cath";

const char x1_ResCeciliaName[8] = "cecilia";

const char x1_ResLapisName[8] = "lapis";

const char x1_ResMiyukiName[8] = "miyuki";

const char x1_ResVoyagerName[8] = "voyager";

const char x1_ResHelmerName[8] = "helmer";

const char x1_ResAbelName[8] = "abel";

const char x1_ResShelleyName[8] = "shelley";

const char x1_ResMaryName[8] = "mary";

const char x1_ResSellersName[8] = "sellers";

const char x1_ResJoachimName[8] = "joachim";

const char x1_ResYuriName[8] = "yuri";

const char x1_ResFebName[8] = "feb";

const char x1_ResAndrew4Name[8] = "andrew4";

const char x1_ResAndrew3Name[8] = "andrew3";

const char x1_ResAndrew2Name[8] = "andrew2";

const char x1_ResAndrew1Name[8] = "andrew1";

const char x1_ResAndrewName[8] = "andrew";

const char x1_ResHammerName[8] = "hammer";

const char x1_ResTonnyName[8] = "tonny";

const char x1_ResMatehwsName[8] = "matehws";

const char x1_ResEllyName[8] = "elly";

const char x1_ResFriedName[8] = "fried";

const char x1_ResVirgil4Name[8] = "virgil4";

const char x1_ResVirgil3Name[8] = "virgil3";

const char x1_ResVirgil2Name[8] = "virgil2";

const char x1_ResVirgil1Name[8] = "virgil1";

const char x1_ResVirgilName[8] = "virgil";

const char x1_ResKebin2Name[8] = "kebin2";

const char x1_ResKebin1Name[8] = "kebin1";

const char x1_ResKebinName[8] = "kebin";

const char x1_ResAllen1Name[8] = "allen1";

const char x1_ResAllenName[8] = "allen";

const char x1_ResAlbelt1Name[8] = "albelt1";

const char x1_ResAlbeltName[8] = "albelt";

const char x1_ResGaignunName[8] = "gaignun";

const char x1_ResMarglisName[8] = "marglis";

const char x1_ResBrealWName[8] = "breal_w";

const char x1_ResBrealMName[8] = "breal_m";

const char x1_ResEsoldName[8] = "esold";

const char x1_ResRwW2Name[8] = "rw_w2";

const char x1_ResRwW1Name[8] = "rw_w1";

const char x1_ResRwWName[8] = "rw_w";

const char x1_ResRwM2Name[8] = "rw_m2";

const char x1_ResRwM1Name[8] = "rw_m1";

const char x1_ResRwMName[8] = "rw_m";

const char x1_ResSuukiName[8] = "suuki";

const char x1_ResEngOffName[8] = "eng_off";

const char x1_ResEngName[8] = "eng";

const char x1_ResSoldName[8] = "sold";

const char x1_ResPilotName[8] = "pilot";

const char x1_ResOffW1Name[8] = "off_w1";

const char x1_ResOffWName[8] = "off_w";

const char x1_ResOffM3Name[8] = "off_m3";

const char x1_ResOffM2Name[8] = "off_m2";

const char x1_ResOffM1Name[8] = "off_m1";

const char x1_ResOffMName[8] = "off_m";

const char x1_ResVecW1Name[8] = "vec_w1";

const char x1_ResVecWName[8] = "vec_w";

const char x1_ResVecM2Name[8] = "vec_m2";

const char x1_ResVecM1Name[8] = "vec_m1";

const char x1_ResVecMName[8] = "vec_m";

const char x1_ResSpaceName[8] = "space";

const char x1_ResUSoldsName[8] = "u_solds";

const char x1_ResRealW2Name[8] = "real_w2";

const char x1_ResRealW1Name[8] = "real_w1";

const char x1_ResRealWName[8] = "real_w";

const char x1_ResRealM2Name[8] = "real_m2";

const char x1_ResRealM1Name[8] = "real_m1";

const char x1_ResRealMName[8] = "real_m";

const char x1_ResUSpaceName[8] = "u_space";

const char x1_ResUSoldName[8] = "u_sold";

const char x1_ResGoveW2Name[8] = "gove_w2";

const char x1_ResGoveW1Name[8] = "gove_w1";

const char x1_ResGoveWName[8] = "gove_w";

const char x1_ResCommi5Name[8] = "commi5";

const char x1_ResCommi4Name[8] = "commi4";

const char x1_ResCommi3Name[8] = "commi3";

const char x1_ResCommi2Name[8] = "commi2";

const char x1_ResCommi1Name[8] = "commi1";

const char x1_ResCommiName[8] = "commi";

const char x1_ResAssM4Name[8] = "ass_m4";

const char x1_ResAssM3Name[8] = "ass_m3";

const char x1_ResKanchoName[8] = "kancho";

const char x1_ResGoveM2Name[8] = "gove_m2";

const char x1_ResGoveM1Name[8] = "gove_m1";

const char x1_ResGoveMName[8] = "gove_m";

const char x1_ResAssWName[8] = "ass_w";

const char x1_ResAssM2Name[8] = "ass_m2";

const char x1_ResAssM1Name[8] = "ass_m1";

const char x1_ResAssMName[8] = "ass_m";

const char x1_ResHyakuName[8] = "hyaku";

const char x1_ResDu2Name[8] = "du2";

const char x1_ResDu1Name[8] = "du1";

const char x1_ResDuName[8] = "du";

const char x1_ResPolWName[8] = "pol_w";

const char x1_ResPolMName[8] = "pol_m";

const char x1_ResUticW2Name[8] = "utic_w2";

const char x1_ResUticW1Name[8] = "utic_w1";

const char x1_ResUticWName[8] = "utic_w";

const char x1_ResUticM2Name[8] = "utic_m2";

const char x1_ResUticM1Name[8] = "utic_m1";

const char x1_ResUticMName[8] = "utic_m";

const char x1_ResContName[8] = "cont";

const char x1_ResEngOjiName[8] = "eng_oji";

const char x1_ResScotName[8] = "scot";

const char x1_ResInnOjiName[8] = "inn_oji";

const char x1_ResSpyName[8] = "spy";

const char x1_ResBartenName[8] = "barten";

const char x1_ResGoroName[8] = "goro";

const char x1_ResMouthName[8] = "mouth";

const char x1_ResCleObaName[8] = "cle_oba";

const char x1_ResKingName[8] = "king";

const char x1_ResRobotName[8] = "robot";

const char x1_ResCleChName[8] = "cle_ch";

const char x1_ResNurseName[8] = "nurse";

const char x1_ResDoctorName[8] = "doctor";

const char x1_ResBarMName[8] = "bar_m";

const char x1_ResBarOjiName[8] = "bar_oji";

const char x1_ResBreadName[8] = "bread";

const char x1_ResGirlB2Name[8] = "girl_b2";

const char x1_ResGirlB1Name[8] = "girl_b1";

const char x1_ResGirlBName[8] = "girl_b";

const char x1_ResGirlA2Name[8] = "girl_a2";

const char x1_ResGirlA1Name[8] = "girl_a1";

const char x1_ResGirlAName[8] = "girl_a";

const char x1_ResKidswBName[8] = "kidsw_b";

const char x1_ResKidswAName[8] = "kidsw_a";

const char x1_ResBabaB2Name[8] = "baba_b2";

const char x1_ResBabaB1Name[8] = "baba_b1";

const char x1_ResBabaBName[8] = "baba_b";

const char x1_ResBabaA2Name[8] = "baba_a2";

const char x1_ResBabaA1Name[8] = "baba_a1";

const char x1_ResBabaAName[8] = "baba_a";

const char x1_ResObaB2Name[8] = "oba_b2";

const char x1_ResObaB1Name[8] = "oba_b1";

const char x1_ResObaBName[8] = "oba_b";

const char x1_ResObaA2Name[8] = "oba_a2";

const char x1_ResObaA1Name[8] = "oba_a1";

const char x1_ResObaAName[8] = "oba_a";

const char x1_ResWmanB2Name[8] = "wman_b2";

const char x1_ResWmanB1Name[8] = "wman_b1";

const char x1_ResWmanBName[8] = "wman_b";

const char x1_ResWmanA2Name[8] = "wman_a2";

const char x1_ResWmanA1Name[8] = "wman_a1";

const char x1_ResWmanAName[8] = "wman_a";

const char x1_ResBoyB2Name[8] = "boy_b2";

const char x1_ResBoyB1Name[8] = "boy_b1";

const char x1_ResBoyBName[8] = "boy_b";

const char x1_ResBoyA2Name[8] = "boy_a2";

const char x1_ResBoyA1Name[8] = "boy_a1";

const char x1_ResBoyAName[8] = "boy_a";

const char x1_ResKidsmBName[8] = "kidsm_b";

const char x1_ResKidsmAName[8] = "kidsm_a";

const char x1_ResJijiB2Name[8] = "jiji_b2";

const char x1_ResJijiB1Name[8] = "jiji_b1";

const char x1_ResJijiBName[8] = "jiji_b";

const char x1_ResJijiA2Name[8] = "jiji_a2";

const char x1_ResJijiA1Name[8] = "jiji_a1";

const char x1_ResJijiAName[8] = "jiji_a";

const char x1_ResOjiB2Name[8] = "oji_b2";

const char x1_ResOjiB1Name[8] = "oji_b1";

const char x1_ResOjiBName[8] = "oji_b";

const char x1_ResOjiA2Name[8] = "oji_a2";

const char x1_ResOjiA1Name[8] = "oji_a1";

const char x1_ResOjiAName[8] = "oji_a";

const char x1_ResManB2Name[8] = "man_b2";

const char x1_ResManB1Name[8] = "man_b1";

const char x1_ResManBName[8] = "man_b";

const char x1_ResManA2Name[8] = "man_a2";

const char x1_ResManA1Name[8] = "man_a1";

const char x1_ResManAName[8] = "man_a";

const char x1_ResFile06Name[8] = "06";

const char x1_ResFile05Name[8] = "05";

const char x1_ResFile04Name[8] = "04";

const char x1_ResFile03Name[8] = "03";

const char x1_ResFile02Name[8] = "02";

const char x1_ResFile01Name[8] = "01";

const char x1_ResFile09Name[8] = "_09";

const char x1_ResFile08Name[8] = "_08";

const char x1_ResFile07Name[8] = "_07";

const char x1_ResSuffix06Name[8] = "_06";

const char x1_ResFile02HoName[8] = "_02_ho";

const char x1_ResFile01Ho2Name[8] = "_01_ho2";

const char x1_ResFile01HoName[8] = "_01_ho";

const char x1_ResFile01CvName[8] = "_01_cv";

const char x1_ResSuffix05Name[8] = "_05";

const char x1_ResSuffix04Name[8] = "_04";

const char x1_ResSuffix03Name[8] = "_03";

const char x1_ResSuffix02Name[8] = "_02";

const char x1_ResSuffix01Name[8] = "_01";

const char x1_ResGrLegName[8] = "gr_leg";

const char x1_ResGrBodyName[8] = "gr_body";

const char x1_ResGrHandName[8] = "gr_hand";

const char x1_ResGrHeadName[8] = "gr_head";

const char x1_ResUkunSName[8] = "ukunS";

const char x1_ResUkunBName[8] = "ukunB";

const char x1_ResTs01Name[8] = "ts_01";

const char x1_ResVx1MName[8] = "vx_1m";

const char x1_ResUknGName[8] = "ukn_g";

const char x1_ResBw04Name[8] = "bw04";

const char x1_ResBw03Name[8] = "bw03";

const char x1_ResBw02Name[8] = "bw02";

const char x1_ResBw01Name[8] = "bw01";

const char x1_ResHw06Name[8] = "hw06";

const char x1_ResHw05Name[8] = "hw05";

const char x1_ResHw04Name[8] = "hw04";

const char x1_ResHw03Name[8] = "hw03";

const char x1_ResHw02Name[8] = "hw02";

const char x1_ResHw01Name[8] = "hw01";

const char x1_ResRd17Name[8] = "rd17";

const char x1_ResRd16Name[8] = "rd16";

const char x1_ResRd15Name[8] = "rd15";

const char x1_ResRd14Name[8] = "rd14";

const char x1_ResRd13Name[8] = "rd13";

const char x1_ResRd12Name[8] = "rd12";

const char x1_ResRd11Name[8] = "rd11";

const char x1_ResRd10Name[8] = "rd10";

const char x1_ResRd09Name[8] = "rd09";

const char x1_ResRd08Name[8] = "rd08";

const char x1_ResRd07Name[8] = "rd07";

const char x1_ResRd06Name[8] = "rd06";

const char x1_ResRd05Name[8] = "rd05";

const char x1_ResRd04Name[8] = "rd04";

const char x1_ResRd03Name[8] = "rd03";

const char x1_ResRd02Name[8] = "rd02";

const char x1_ResRd01Name[8] = "rd01";

const char x1_ResSw01Name[8] = "sw01";

const char x1_ResJrHg08Name[8] = "jr_hg08";

const char x1_ResJrHg07Name[8] = "jr_hg07";

const char x1_ResJrHg06Name[8] = "jr_hg06";

const char x1_ResGun05Name[8] = "gun05";

const char x1_ResGun04Name[8] = "gun04";

const char x1_ResGun03Name[8] = "gun03";

const char x1_ResGun02Name[8] = "gun02";

const char x1_ResGun01Name[8] = "gun01";

const char x1_ResSw05Name[8] = "sw05";

const char x1_ResSw04Name[8] = "sw04";

const char x1_ResSw03Name[8] = "sw03";

const char x1_ResSw02Name[8] = "sw02";

const char x1_ResMboxName[8] = "mbox";

const char x1_ResMsp02RName[8] = "msp02r";

const char x1_ResHb00RName[8] = "hb00r";

const char x1_ResGlg00RName[8] = "glg00r";

const char x1_ResDeff00Name[8] = "deff00";

const char x1_ResSol00Name[8] = "sol00";

const char x1_ResWire00Name[8] = "wire00";

const char x1_ResSmp01Name[8] = "smp01";

const char x1_ResEcm02Name[8] = "ecm02";

const char x1_ResEcm01Name[8] = "ecm01";

const char x1_ResEad00Name[8] = "ead00";

const char x1_ResBw00Name[8] = "bw00";

const char x1_ResBbc00Name[8] = "bbc00";

const char x1_ResVsd00Name[8] = "vsd00";

const char x1_ResFsd00Name[8] = "fsd00";

const char x1_ResShb00Name[8] = "shb00";

const char x1_ResMsp03Name[8] = "msp03";

const char x1_ResMsp01Name[8] = "msp01";

const char x1_ResAmp02Name[8] = "amp02";

const char x1_ResLgc00Name[8] = "lgc00";

const char x1_ResBp00Name[8] = "bp00";

const char x1_ResEac00Name[8] = "eac00";

const char x1_ResCb00Name[8] = "cb00";

const char x1_ResBl00Name[8] = "bl00";

const char x1_ResMsp02Name[8] = "msp02";

const char x1_ResMsp00Name[8] = "msp00";

const char x1_ResHb00Name[8] = "hb00";

const char x1_ResGlg00Name[8] = "glg00";

const char x1_ResGnd00Name[8] = "gnd00";

const char x1_ResFl00Name[8] = "fl00";

const char x1_ResPbk00Name[8] = "pbk00";

const char x1_ResLsr00Name[8] = "lsr00";

const char x1_ResDrl01Name[8] = "drl01";

const char x1_ResDrl00Name[8] = "drl00";

const char x1_ResBs00Name[8] = "bs00";

const char x1_ResBam00Name[8] = "bam00";

const char x1_ResRf02Name[8] = "rf02";

const char x1_ResRf01Name[8] = "rf01";

const char x1_ResRf00Name[8] = "rf00";

const char x1_ResMg01Name[8] = "mg01";

const char x1_ResMg00Name[8] = "mg00";

const char x1_ResHmr02Name[8] = "hmr02";

const char x1_ResDlc00Name[8] = "dlc00";

const char x1_ResHmr00Name[8] = "hmr00";

const char x1_ResHg01Name[8] = "hg01";

const char x1_ResHg00Name[8] = "hg00";

const char x1_ResWct00Name[8] = "wct00";

const char x1_ResBd01Name[8] = "bd01";

const char x1_ResBd00Name[8] = "bd00";

const char x1_ResAx00Name[8] = "ax00";

const char x1_ResAcc036Name[8] = "acc036";

const char x1_ResAcc035Name[8] = "acc035";

const char x1_ResAcc034Name[8] = "acc034";

const char x1_ResAcc033Name[8] = "acc033";

const char x1_ResAcc032Name[8] = "acc032";

const char x1_ResAcc031Name[8] = "acc031";

const char x1_ResAcc030Name[8] = "acc030";

const char x1_ResAcc029Name[8] = "acc029";

const char x1_ResAcc028Name[8] = "acc028";

const char x1_ResAcc018Name[8] = "acc018";

const char x1_ResWingName[8] = "wing";

const char x1_ResFile114Name[8] = "114";

const char x1_ResEmptyName[8] = "";

const char x1_ResFile325Name[8] = "325";

const char x1_ResFile324Name[8] = "324";

const char x1_ResFile323Name[8] = "323";

const char x1_ResFile322Name[8] = "322";

const char x1_ResFile321Name[8] = "321";

const char x1_ResFile320Name[8] = "320";

const char x1_ResFile319Name[8] = "319";

const char x1_ResFile318Name[8] = "318";

const char x1_ResFile317Name[8] = "317";

const char x1_ResFile316Name[8] = "316";

const char x1_ResFile315Name[8] = "315";

const char x1_ResFile314Name[8] = "314";

const char x1_ResFile313Name[8] = "313";

const char x1_ResFile312Name[8] = "312";

const char x1_ResFile311Name[8] = "311";

const char x1_ResFile310Name[8] = "310";

const char x1_ResFile309Name[8] = "309";

const char x1_ResFile308Name[8] = "308";

const char x1_ResFile307Name[8] = "307";

const char x1_ResFile306Name[8] = "306";

const char x1_ResFile305Name[8] = "305";

const char x1_ResFile304Name[8] = "304";

const char x1_ResFile303Name[8] = "303";

const char x1_ResFile302Name[8] = "302";

const char x1_ResFile301Name[8] = "301";

const char x1_ResFile025Name[8] = "025";

const char x1_ResFile024Name[8] = "024";

const char x1_ResFile023Name[8] = "023";

const char x1_ResFile022Name[8] = "022";

const char x1_ResFile021Name[8] = "021";

const char x1_ResFile020Name[8] = "020";

const char x1_ResFile019Name[8] = "019";

const char x1_ResFile018Name[8] = "018";

const char x1_ResFile017Name[8] = "017";

const char x1_ResFile016Name[8] = "016";

const char x1_ResFile015Name[8] = "015";

const char x1_ResFile014Name[8] = "014";

const char x1_ResFile013Name[8] = "013";

const char x1_ResFile012Name[8] = "012";

const char x1_ResFile011Name[8] = "011";

const char x1_ResFile010Name[8] = "010";

const char x1_ResFile009Name[8] = "009";

const char x1_ResFile008Name[8] = "008";

const char x1_ResFile007Name[8] = "007";

const char x1_ResFile006Name[8] = "006";

const char x1_ResFile005Name[8] = "005";

const char x1_ResFile004Name[8] = "004";

const char x1_ResFile003Name[8] = "003";

const char x1_ResFile002Name[8] = "002";

const char x1_ResFile001Name[8] = "001";

const char x1_ResFile033Name[8] = "033";

const char x1_ResFile032Name[8] = "032";

const char x1_ResFile031Name[8] = "031";

const char x1_ResFile030Name[8] = "030";

const char x1_ResFile029Name[8] = "029";

const char x1_ResFile028Name[8] = "028";

const char x1_ResFile027Name[8] = "027";

const char x1_ResFile026Name[8] = "026";

const char x1_ResFile180Name[8] = "180";

const char x1_ResFile179Name[8] = "179";

const char x1_ResFile178Name[8] = "178";

const char x1_ResFile177Name[8] = "177";

const char x1_ResFile176Name[8] = "176";

const char x1_ResFile175Name[8] = "175";

const char x1_ResFile174Name[8] = "174";

const char x1_ResFile173Name[8] = "173";

const char x1_ResFile172Name[8] = "172";

const char x1_ResFile171Name[8] = "171";

const char x1_ResFile170Name[8] = "170";

const char x1_ResFile169Name[8] = "169";

const char x1_ResFile168Name[8] = "168";

const char x1_ResFile167Name[8] = "167";

const char x1_ResFile166Name[8] = "166";

const char x1_ResFile165Name[8] = "165";

const char x1_ResFile164Name[8] = "164";

const char x1_ResFile163Name[8] = "163";

const char x1_ResFile162Name[8] = "162";

const char x1_ResFile161Name[8] = "161";

const char x1_ResFile160Name[8] = "160";

const char x1_ResFile159Name[8] = "159";

const char x1_ResFile158Name[8] = "158";

const char x1_ResFile157Name[8] = "157";

const char x1_ResFile156Name[8] = "156";

const char x1_ResFile155Name[8] = "155";

const char x1_ResFile154Name[8] = "154";

const char x1_ResFile153Name[8] = "153";

const char x1_ResFile152Name[8] = "152";

const char x1_ResFile151Name[8] = "151";

const char x1_ResFile150Name[8] = "150";

const char x1_ResFile149Name[8] = "149";

const char x1_ResFile148Name[8] = "148";

const char x1_ResFile147Name[8] = "147";

const char x1_ResFile146Name[8] = "146";

const char x1_ResFile145Name[8] = "145";

const char x1_ResFile144Name[8] = "144";

const char x1_ResFile143Name[8] = "143";

const char x1_ResFile142Name[8] = "142";

const char x1_ResFile141Name[8] = "141";

const char x1_ResFile140Name[8] = "140";

const char x1_ResFile139Name[8] = "139";

const char x1_ResFile138Name[8] = "138";

const char x1_ResFile137Name[8] = "137";

const char x1_ResFile136Name[8] = "136";

const char x1_ResFile135Name[8] = "135";

const char x1_ResFile134Name[8] = "134";

const char x1_ResFile133Name[8] = "133";

const char x1_ResFile132Name[8] = "132";

const char x1_ResFile131Name[8] = "131";

const char x1_ResFile130Name[8] = "130";

const char x1_ResFile129Name[8] = "129";

const char x1_ResFile128Name[8] = "128";

const char x1_ResFile127Name[8] = "127";

const char x1_ResFile126Name[8] = "126";

const char x1_ResFile125Name[8] = "125";

const char x1_ResFile124Name[8] = "124";

const char x1_ResFile123Name[8] = "123";

const char x1_ResFile122Name[8] = "122";

const char x1_ResFile121Name[8] = "121";

const char x1_ResFile120Name[8] = "120";

const char x1_ResFile119Name[8] = "119";

const char x1_ResFile118Name[8] = "118";

const char x1_ResFile117Name[8] = "117";

const char x1_ResFile116Name[8] = "116";

const char x1_ResFile115Name[8] = "115";

const char x1_ResFile113Name[8] = "113";

const char x1_ResFile112Name[8] = "112";

const char x1_ResFile111Name[8] = "111";

const char x1_ResFile110Name[8] = "110";

const char x1_ResFile109Name[8] = "109";

const char x1_ResFile108Name[8] = "108";

const char x1_ResFile107Name[8] = "107";

const char x1_ResFile106Name[8] = "106";

const char x1_ResFile105Name[8] = "105";

const char x1_ResFile104Name[8] = "104";

const char x1_ResFile103Name[8] = "103";

const char x1_ResFile102Name[8] = "102";

const char x1_ResFile101Name[8] = "101";

const char x1_ResFile100Name[8] = "100";

const char x1_ResFile099Name[8] = "099";

const char x1_ResFile098Name[8] = "098";

const char x1_ResFile097Name[8] = "097";

const char x1_ResFile096Name[8] = "096";

const char x1_ResFile095Name[8] = "095";

const char x1_ResFile094Name[8] = "094";

const char x1_ResFile093Name[8] = "093";

const char x1_ResFile092Name[8] = "092";

const char x1_ResFile091Name[8] = "091";

const char x1_ResFile090Name[8] = "090";

const char x1_ResFile089Name[8] = "089";

const char x1_ResFile088Name[8] = "088";

const char x1_ResFile087Name[8] = "087";

const char x1_ResFile086Name[8] = "086";

const char x1_ResFile085Name[8] = "085";

const char x1_ResFile084Name[8] = "084";

const char x1_ResFile083Name[8] = "083";

const char x1_ResFile082Name[8] = "082";

const char x1_ResFile081Name[8] = "081";

const char x1_ResFile080Name[8] = "080";

const char x1_ResFile079Name[8] = "079";

const char x1_ResFile078Name[8] = "078";

const char x1_ResFile077Name[8] = "077";

const char x1_ResFile076Name[8] = "076";

const char x1_ResFile075Name[8] = "075";

const char x1_ResFile074Name[8] = "074";

const char x1_ResFile073Name[8] = "073";

const char x1_ResFile072Name[8] = "072";

const char x1_ResFile071Name[8] = "071";

const char x1_ResFile070Name[8] = "070";

const char x1_ResFile069Name[8] = "069";

const char x1_ResFile068Name[8] = "068";

const char x1_ResFile067Name[8] = "067";

const char x1_ResFile066Name[8] = "066";

const char x1_ResFile065Name[8] = "065";

const char x1_ResFile064Name[8] = "064";

const char x1_ResFile063Name[8] = "063";

const char x1_ResFile062Name[8] = "062";

const char x1_ResFile061Name[8] = "061";

const char x1_ResFile060Name[8] = "060";

const char x1_ResFile059Name[8] = "059";

const char x1_ResFile058Name[8] = "058";

const char x1_ResFile057Name[8] = "057";

const char x1_ResFile056Name[8] = "056";

const char x1_ResFile055Name[8] = "055";

const char x1_ResFile054Name[8] = "054";

const char x1_ResFile053Name[8] = "053";

const char x1_ResFile052Name[8] = "052";

const char x1_ResFile051Name[8] = "051";

const char x1_ResFile050Name[8] = "050";

const char x1_ResFile049Name[8] = "049";

const char x1_ResFile048Name[8] = "048";

const char x1_ResFile047Name[8] = "047";

const char x1_ResFile046Name[8] = "046";

const char x1_ResFile045Name[8] = "045";

const char x1_ResFile044Name[8] = "044";

const char x1_ResFile043Name[8] = "043";

const char x1_ResFile042Name[8] = "042";

const char x1_ResFile041Name[8] = "041";

const char x1_ResFile040Name[8] = "040";

const char x1_ResFile039Name[8] = "039";

const char x1_ResFile038Name[8] = "038";

const char x1_ResFile037Name[8] = "037";

const char x1_ResFile036Name[8] = "036";

const char x1_ResFile035Name[8] = "035";

const char x1_ResFile034Name[8] = "034";

const char x1_ResFile000Name[8] = "000";

const char x1_ResCitiPath[8] = "citi\\";

const char x1_ResPplPath[8] = "ppl\\";

const char x1_ResNpcPath[8] = "npc\\";

const char x1_ResPcPath[8] = "pc\\";

const char x1_ResEtcPath[8] = "etc\\";

const char x1_ResAgAgPath[8] = "ag\\ag";

const char x1_ResAgName[8] = "ag";

const char x1_ResVxVxPath[8] = "vx\\vx_";

const char x1_ResVxName[8] = "vx_";

const char x1_ResPcChoPath[8] = "pc\\cho_";

const char x1_ResChoName[8] = "cho_";

const char x1_ResEnemyPath[8] = "enemy\\";

const char x1_ResRoboPath[8] = "robo\\";

const char x1_ResPcSonPath[8] = "pc\\son_";

const char x1_ResSonName[8] = "son_";

const char x1_ResPcStnPath[8] = "pc\\stn_";

const char x1_ResStnName[8] = "stn_";

const char x1_ResPcJrPath[8] = "pc\\jr_";

const char x1_ResJrPrefixName[8] = "jr_";

const char x1_ResPcZigPath[8] = "pc\\zig_";

const char x1_ResZigName[8] = "zig_";

const char x1_ResPcMmoPath[8] = "pc\\mmo_";

const char x1_ResMmoName[8] = "mmo_";

const char x1_ResPcKosPath[8] = "pc\\kos_";

const char x1_ResKosName[8] = "kos_";

const char x1_ResBossName[8] = "boss_";

const char x1_ResSeparatorName[8] = "_";

const char x1_ResFereName[8] = "fere_";

const char x1_ResFesoName[8] = "feso_";

const char x1_ResFeroName[8] = "fero_";

const char x1_ResFemaName[8] = "fema_";

const char x1_ResUtroName[8] = "utro_";

const char x1_ResUtsoName[8] = "utso_";

const char x1_ResUtreName[8] = "utre_";

const char x1_ResUtmaName[8] = "utma_";

const char x1_ResGunoName[8] = "guno_";

const char x1_ResMusName[8] = "mus_";

const char x1_ResMufName[8] = "muf_";

const char x1_ResMuxName[8] = "mux_";

const char x1_ResTreName[8] = "tre_";

const char x1_ResMuwName[8] = "muw_";

const char x1_ResMuName[8] = "mu_";

const char x1_ResAidName[8] = "aid_";

const char x1_ResObjPath[8] = "obj\\";

const char x1_ResMidName[8] = "mid_";

const char x1_ResEidName[8] = "eid_";

const char x1_ResWeaponPath[8] = "weapon\\";

const char x1_ResWidName[8] = "wid_";

const char x1_ResRidName[8] = "rid_";

const char x1_ResCharPath[8] = "char\\";

const char x1_ResCidName[8] = "cid_";

const char x1_ResOldmCfName[8] = "oldm_cf";

const char x1_ResOldwCfName[8] = "oldw_cf";

const char x1_ResJrCfName[8] = "jr_cf";

const char x1_ResMomoCfName[8] = "momo_cf";

const char x1_ResZ8Name[8] = "Z8";

const char x1_ResJRName[8] = "JR";

const char x1_ResMOName[8] = "MO";

const char x1_ResCSName[8] = "CS";

const char x1_ResKMName[8] = "KM";

const char x1_ResSOName[8] = "SO";

const char x1_ResSaveName[8] = "save";

const char x1_ResDiskName[8] = "disk";

const char x1_ResNpcseName[8] = "npcse";

const char x1_ResEneseName[8] = "enese";

const char x1_ResMpeg2Name[8] = "mpeg2";

const char x1_ResLoadsmdName[8] = "loadsmd";

const char x1_ResLoadseName[8] = "loadse";

const char x1_ResDummyName[8] = "dummy";

const char x1_ResPlayerName[8] = "player";

const char x1_ResScriptName[8] = "script";

const char x1_ResLoadeneName[8] = "loadene";

const char x1_ResLoadtexName[8] = "loadtex";

const char x1_ResLoadmotName[8] = "loadmot";

const char x1_ResLoadactName[8] = "loadact";

const char x1_ResLoadmapName[8] = "loadmap";

const char x1_ResResetName[8] = "reset";
