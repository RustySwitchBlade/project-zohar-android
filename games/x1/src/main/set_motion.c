#include "common.h"
#include "set_motion.h"
#include "main/game_loop_state.h"
#include "main/enemy_1.h"
#include "main/enemy_3.h"
#include "x1_original_defect.h"
#include "x1_cheats.h"
#include "zohar/zlog.h"
#include "main/get.h"
#include "main/Undulate.h"
#include "main/act_1.h"
#include "main/act_2.h"
#include "main/init_drill.h"
#include "main/res_get_path.h"
#include "main/ssd_1.h"
#include "main/xgl_2.h"
#include "main/xgl_pad.h"
#include "main/xgl_sound.h"

#define PLAYER_HISTORY_COUNT 64       /* positions PlayHis remembers, a ring indexed by PhCunt */
#define ENEMY_SENSE_BLOCK_FRAMES 60   /* frames an enemy ignores new sightings after Homing_Search */
#define ENEMY_STRAIGHT_CHECK_STEPS 32 /* sample count of the Check_Straight_ID walks */
#define HOMING_STEP_LENGTH 5.0f       /* distance between spline points added along a homing leg */
#define HOMING_SEARCH_RANGE 1000.0f   /* farthest homing position considered */

/* Set_Shadow's search range. The nearest distance still equals it when no
 * other enemy casts a shadow. */
#define SHADOW_NO_NEAREST_DISTANCE 5000.0f

/* The pressure byte Disp_Homing reads as "fully pressed": the fourth of the
 * pad record's pressure bytes (+0x43 of the original record). */
#define HOMING_MOVE_PRESSURE_INDEX 3

/* The encounter the field hands to the battle is GameLoopState.encount: Check_Encount fills it
 * and Enemy_After_Battle reads the enemy back. */

extern short x1_SelNum;
extern short x1_DebugActor;
extern Actor x1_actor[ACTOR_COUNT];
extern EnemyWorkEntry x1_enepc[ENEMY_COUNT];
extern XglPadRecord x1_PadData[2];
extern short x1_PhCunt;
extern float x1_TabEnemy_Ang[8];

extern void x1_EnemySound_Stop(struct Actor *x1_actor, signed char which);
extern void x1_xglSoundEffectStopDirect(int sound_id);
extern void x1_BSpline_Init(Vector4 *destination, const Vector3 *source);
extern int x1_Enemy_Command_LookAt(struct Actor *x1_actor, int target);
extern void x1_Enemy_Command_Freeze(struct Actor *x1_actor, int frozen);
extern void x1_UnduParamInit(UnduParam *param);
extern float x1_UnduCheck(const Vector4 *position, void *exclude, UnduParam *param);
extern int x1_Check_Straight_ID(const Vector4 *start, const Vector4 *end, short count, Vector4 *destination,
                                int map_index);
extern int x1_RES_GetEnemySeFoot(int sound_id);
extern void x1_TM_Script_Spline_Add(int number, float x, float y, float z);
/* Draws the marker model `entry` at position. The markers are the model files
 * Enemy_SystemInit loads (AdrsEnemySphere and the others). */
extern void x1_Debug_Mark(const Vector4 *position, void *entry);

/* Starts the four spline points of an enemy at the actor's position. */
static void spline_init_at(EnemyWorkEntry *state, const Actor *self) {
    Vector3 origin;

    origin.x = self->position.x;
    origin.y = self->position.y;
    origin.z = self->position.z;
    x1_BSpline_Init(state->spline_points, &origin);
}

static unsigned char idx_0[16];

static float vec_1[9][2];

static float rate_2_003B2008[4];

static unsigned char FootStep[0x180];

static unsigned char FootStep[0x180] = {
    0x02, 0x10, 0x01, 0x0c, 0x02, 0x10, 0x01, 0x0c, 0x02, 0x10, 0x01, 0x0c, 0x0f, 0x02, 0x04, 0x10, 0x02, 0x10, 0x01,
    0x0c, 0x02, 0x10, 0x01, 0x0c, 0x02, 0x10, 0x01, 0x0c, 0x02, 0x10, 0x04, 0x10, 0x02, 0x10, 0x01, 0x0c, 0x02, 0x10,
    0x03, 0x0d, 0x02, 0x10, 0x05, 0x10, 0x02, 0x10, 0x04, 0x10, 0x01, 0x0f, 0x05, 0x10, 0x02, 0x10, 0x03, 0x0d, 0x02,
    0x10, 0x04, 0x10, 0x02, 0x10, 0x01, 0x0c, 0x02, 0x10, 0x01, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x02, 0x10, 0x01, 0x0c,
    0x02, 0x10, 0x01, 0x0c, 0x02, 0x10, 0x01, 0x0c, 0x02, 0x10, 0x01, 0x0c, 0x01, 0x0f, 0x01, 0x08, 0x02, 0x10, 0x01,
    0x09, 0x04, 0x12, 0x04, 0x11, 0x02, 0x10, 0x05, 0x10, 0x02, 0x10, 0x05, 0x10, 0x02, 0x0e, 0x04, 0x10, 0x02, 0x10,
    0x04, 0x10, 0x01, 0x10, 0x01, 0x0a, 0x01, 0x10, 0x06, 0x12, 0x02, 0x0d, 0x01, 0x09, 0x01, 0x10, 0x04, 0x10, 0x02,
    0x10, 0x03, 0x0d, 0x02, 0x10, 0x01, 0x0c, 0x01, 0x0f, 0x05, 0x10, 0x02, 0x10, 0x01, 0x0c, 0x02, 0x0f, 0x01, 0x0c,
    0x02, 0x0e, 0x04, 0x10, 0x01, 0x0f, 0x01, 0x08, 0x01, 0x0f, 0x01, 0x08, 0x02, 0x10, 0x01, 0x0c, 0x02, 0x10, 0x05,
    0x10, 0x02, 0x10, 0x05, 0x10, 0x02, 0x10, 0x05, 0x10, 0x0f, 0x02, 0x04, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01, 0x10,
    0x04, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x10, 0x05, 0x10, 0x02,
    0x10, 0x04, 0x10, 0x01, 0x0e, 0x03, 0x0d, 0x01, 0x0e, 0x03, 0x0d, 0x01, 0x0e, 0x03, 0x0d, 0x01, 0x0e, 0x03, 0x0d,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x0e, 0x03, 0x0d, 0x01, 0x0e, 0x03, 0x0d, 0x01, 0x0e, 0x03, 0x0d, 0x01, 0x0e, 0x03,
    0x0d, 0x01, 0x0e, 0x03, 0x0d, 0x01, 0x0e, 0x03, 0x0d, 0x01, 0x0e, 0x03, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x01, 0x16,
    0x01, 0x0d, 0x11, 0x01, 0x05, 0x11, 0x03, 0x11, 0x04, 0x10, 0x03, 0x10, 0x04, 0x0f, 0x16, 0x09, 0x0d, 0x01, 0x1d,
    0x0e, 0x09, 0x05, 0x13, 0x04, 0x06, 0x12, 0x13, 0x04, 0x06, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x10, 0x01, 0x08, 0x01, 0x18, 0x08, 0x0c, 0x01, 0x10, 0x01, 0x08, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x12, 0x01, 0x0d, 0x01, 0x01, 0x11, 0x02, 0x0b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x10, 0x01, 0x03, 0x0c, 0x11, 0x01, 0x05, 0x11, 0x01, 0x10, 0x02, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x11,
    0x01, 0x0b, 0x01, 0x04, 0x11, 0x04, 0x10, 0x01, 0x17, 0x05, 0x14, 0x01, 0x17, 0x05, 0x14, 0x01, 0x17, 0x05, 0x14,
    0x01, 0x17, 0x05, 0x14};

static unsigned char idx_0[16] = {0, 1, 3, 2, 5, 0, 4, 0, 7, 8, 0, 0, 6, 0, 0, 0};

static float vec_1[9][2] = {
    {0.0f, 0.0f},  {0.0f, 1.0f},   {1.0f, 1.0f},  {1.0f, 0.0f},  {1.0f, -1.0f},
    {0.0f, -1.0f}, {-1.0f, -1.0f}, {-1.0f, 0.0f}, {-1.0f, 1.0f},
};

static float rate_2_003B2008[4] = {1.0f, 2.0f, 0.5f, 3.0f};

Vector4 x1_PlayHis[PLAYER_HISTORY_COUNT] = {{0.0f}};

Vector4 x1_BackPos = {0.0f, 0.0f, 0.0f, 0.0f};

float x1_TabEnemy_Ang[8] = {0.0f,
                         0.78539818525314331f,
                         1.5707963705062866f,
                         2.3561944961547852f,
                         3.1415927410125732f,
                         3.9269909858703613f,
                         4.7123889923095703f,
                         5.4977874755859375f};

float x1_LocaterAngle[16] = {
    -3.2f, -3.0f, -2.4f, -2.2f, -1.6f, -1.4f, -0.8f, -0.6f, -0.1f, 0.1f, 0.6f, 0.8f, 1.4f, 1.6f, 2.2f, 2.3f,
};

x1_s64 x1_EneTerritoryID[20] = {0LL,         134217728LL, 150994944LL, 167772160LL, 184549376LL, 201326592LL, 218103808LL,
                           234881024LL, 251658240LL, 0LL,         0LL,         402653184LL, 419430400LL, 436207616LL,
                           452984832LL, 469762048LL, 486539264LL, 503316480LL, 520093696LL, 0LL};

short x1_EfTab_Code[15] = {1492, 1493, 1494, 1555, 1416, 1554, 1627, 1724, 1746, 1658, 1726, 0, 0, 0, 0};

short x1_EfTab_Intr[15] = {5, 5, 13, 13, 5, 15, 5, 5, 5, 10, 5, 0, 0, 0, 0};

float x1_EfTab_Scal[15] = {4.0f, 4.0f, 8.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f};

short x1_EfTab_Loop[15] = {0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

/* The two ground query blocks the enemy code shares with main/get.c. */
UnduParam x1_UnduTemp = {0};

UnduParam x1_UnduTest = {0};

/* Check_Encount classifies the bearing between the player and an enemy:
 * within 70 degrees of straight ahead is the front, beyond 150 degrees the
 * back, in between the side. */
#define ENCOUNTER_FRONT_ARC 1.2217306f
#define ENCOUNTER_BACK_ARC 2.6179938f
#define ENCOUNTER_MONSTER_SET_COUNT 8

/* Bits of the enemy parameter word at +0x64 of the parameter record
 * (EnemyParams.locator_flags) that Before_Talk and After_Talk honour. */
#define TALK_FLAG_TALK_MOTION 0x1    /* switch to the talk motion and back */
#define TALK_FLAG_LOOK_AT_PLAYER 0x4 /* turn the head towards the player */
#define TALK_FLAG_FREEZE 0x10        /* hand the enemy to the script */

/*
 * Starts motion on actor through ACT_setMotion2. Enemies get the 0x20 mode bit.
 * With the custom blend flag, the mode also gets 0x10000000 and the enemy
 * entry's blend weight is copied into the actor's blend work.
 */
void x1_Set_Motion(struct Actor *x1_actor, int motion, unsigned int mode) {
    struct Actor *motion_actor = x1_actor;
    EnemyWorkEntry *enemy_entry = &x1_enepc[x1_actor->number];
    unsigned int flags;
    unsigned int motion_mode;
    unsigned int enemy_mode;
    int is_enemy_actor;

    if ((enemy_entry->state_flags & ENEMY_STATE_FLAG_CUSTOM_BLEND) != 0) {
        motion_mode = mode | 0x10000000;
        enemy_mode = motion_mode | 0x20;
        if (motion_actor != x1_GameLoopState.controlled_actor) {
            motion_mode = enemy_mode;
        }
        x1_ACT_setMotion2(x1_actor, motion, motion_mode);
        motion_actor->animation.blendWork[3] = enemy_entry->value_3858;
    } else {
        flags = mode | 0x20;
        if (motion_actor == x1_GameLoopState.controlled_actor) {
            flags = mode;
        }
        x1_ACT_setMotion2(x1_actor, motion, flags);
    }
    is_enemy_actor = x1_actor != x1_GameLoopState.controlled_actor;
    if (is_enemy_actor) {
        motion_actor->animation.blendDuration = 0.53333336f;
    }
}

/* Plays a walk or run footstep sound when the animation frame crosses a FootStep threshold. */
void x1_Sound_FootStep(struct Actor *x1_actor) {
    EnemyWorkEntry *enemy_entry = &x1_enepc[x1_actor->number];
    const unsigned char *thresholds;
    short foot_step_index;
    unsigned short motion;
    short previous_step;
    int current_step;
    int sound_index;
    int second_step;

    motion = x1_actor->animation.slot.currentDataId;
    second_step = 0;
    if (motion != MOTION_ID_WALK && motion != MOTION_ID_RUN) {
        return;
    }
    if ((x1_actor->animation.slot.flags & 2) != 0) {
        return;
    }

    foot_step_index = (short)x1_RES_GetEnemySeFoot(x1_actor->inUseId);
    sound_index = 0;
    thresholds = &FootStep[foot_step_index * 4];
    if (x1_actor->animation.slot.currentDataId == MOTION_ID_RUN) {
        thresholds += 2;
    }
    previous_step = x1_actor->last_step_distance;
    current_step = x1_F2I(x1_actor->animation.slot.frame / 0.033333335f);

    if ((previous_step < (short)thresholds[0] && (short)thresholds[0] <= current_step) ||
        (current_step < previous_step && previous_step < (short)thresholds[0])) {
        sound_index = FOOT_STEP_WALK_A;
        if (x1_actor->animation.slot.currentDataId == MOTION_ID_RUN) {
            sound_index = FOOT_STEP_RUN_A;
        }
        second_step = 0;
    }

    if ((previous_step < (short)thresholds[1] && (short)thresholds[1] <= current_step) ||
        (current_step < previous_step && previous_step < (short)thresholds[1])) {
        sound_index = FOOT_STEP_WALK_B;
        if (x1_actor->animation.slot.currentDataId == MOTION_ID_RUN) {
            sound_index = FOOT_STEP_RUN_B;
        }
        second_step = 1;
    }
    x1_actor->last_step_distance = current_step;
    if (sound_index == 0) {
        return;
    }

    if (x1_actor->animation.slot.currentDataId == MOTION_ID_WALK && enemy_entry->action == ENEMY_ACT_ROUTE) {
        int sound_number = ENEMY_SE_WALK_ALT;
        if (!second_step) {
            sound_number = ENEMY_SE_WALK;
        }
        x1_EnemySound(x1_actor, sound_number, 1, 1);
    }
    if (x1_actor->animation.slot.currentDataId == MOTION_ID_RUN) {
        if (enemy_entry->action == ENEMY_ACT_ROUTE) {
            x1_EnemySound(x1_actor, second_step ? ENEMY_SE_RUN_ALT : ENEMY_SE_RUN, 1, 1);
        }
        if (x1_actor->animation.slot.currentDataId == MOTION_ID_RUN && enemy_entry->action == ENEMY_ACT_CHASE) {
            x1_EnemySound(x1_actor, second_step ? ENEMY_SE_RUN_ALT : ENEMY_SE_RUN, 1, 1);
        }
    }
}

/*
 * Plays sound_index for actor from its enemy sound bank. Nothing plays when
 * the actor is hidden, or when play is not 1. When ignore_se_type is 0 and the
 * sound is a walk or run sound, the call returns early for banks whose
 * RES_GetEnemySeType is 1.
 */
void x1_EnemySound(struct Actor *x1_actor, short sound_index, signed char play, signed char ignore_se_type) {
    int bank;

    if ((sound_index == ENEMY_SE_WALK || sound_index == ENEMY_SE_RUN) && ignore_se_type == 0 &&
        x1_RES_GetEnemySeType(x1_actor->inUseId) == 1) {
        return;
    }
    if (x1_actor->flags & ACTOR_FLAG_HIDDEN) {
        return;
    }
    bank = x1_RES_GetEnemySeBank(x1_actor->inUseId);
    if (bank != -1 && play == 1) {
        x1_xglSoundEffectPosID(bank + (sound_index & 0xffff), &x1_actor->position.x, 1, x1_actor->number + 1);
    }
}

void x1_EnemySoundEnd(struct Actor *x1_actor, short sound_offset) {
    int bank = x1_RES_GetEnemySeBank(x1_actor->inUseId);

    if (bank >= 0) {
        x1_xglSoundEffectStopID(bank + (sound_offset & 0xffff), x1_actor->number + 1);
    }
}

/* Stops the enemy sounds of every enemy actor, then the three damage sound effects. */
void x1_EnemySound_StopAll(signed char which) {
    short actor_index;

    for (actor_index = 0; actor_index < ENEMY_COUNT; actor_index++) {
        x1_EnemySound_Stop(&x1_actor[actor_index], which);
    }
    x1_xglSoundEffectStopDirect(SE_ID_DAMAGE_ELECTRIC);
    x1_xglSoundEffectStopDirect(SE_ID_DAMAGE_EXPLOSION);
    x1_xglSoundEffectStopDirect(SE_ID_DAMAGE_SEAL);
}

/*
 * Stops channels 1-7 of the actor's enemy sound bank. which == 1 fades them
 * out with SsdFadeoutEffect; any other value stops them directly.
 */
void x1_EnemySound_Stop(struct Actor *x1_actor, signed char which) {
    int bank;
    short channel;
    int handle;

    bank = x1_RES_GetEnemySeBank(x1_actor->inUseId);
    if (bank < 0) {
        return;
    }
    for (channel = 1; channel < 8; channel++) {
        if (which == 1) {
            int bank_index = (bank + (channel & 0xffff)) >> 16;
            if (bank_index < 0 || bank_index >= SOUND_EFFECT_BANKS) {
                continue;
            }
            handle = x1_SoundWork.effect_banks[bank_index].handle;
            if (handle != SOUND_HANDLE_NONE) {
                x1_SsdFadeoutEffect((handle << 16) + (channel & 0xffff), 300, x1_actor->number + 1);
            }
        } else {
            x1_xglSoundEffectStopDirect(bank + (channel & 0xffff));
        }
    }
}

int x1_Get_JAVAReaction(struct Actor *x1_actor) {
    return x1_enepc[x1_actor->number].state_flags;
}

/* The motion id the enemy uses for one of the ENEMY_DEFAULT_MOTION kinds. */
short x1_Get_DefaultMotion(struct Actor *x1_actor, short motion_number) {
    return x1_actor->enemy.default_motion_table[motion_number];
}

/* Applies the talk flags when talk starts: talk motion, look at the player, freeze. */
void x1_Before_Talk(struct Actor *x1_actor) {
    unsigned int talk_flags = x1_actor->enemy.locator_flags;
    EnemyWorkEntry *enemy_state = &x1_enepc[x1_actor->number];

    if (talk_flags & TALK_FLAG_TALK_MOTION) {
        /* The motion running before the talk is the animation's current data
         * id (+0x704 of the original actor). The two stores after Set_Motion
         * are the halfwords at +0x706 and +0x712: the animation slot's
         * nextDataId and animQueuedFlags. */
        enemy_state->saved_motion = x1_actor->animation.slot.currentDataId;
        x1_Set_Motion(x1_actor, x1_Get_DefaultMotion(x1_actor, ENEMY_DEFAULT_MOTION_TALK), 1);
        x1_actor->animation.slot.nextDataId = 0;
        x1_actor->animation.slot.animQueuedFlags = 9;
    }
    if (talk_flags & TALK_FLAG_LOOK_AT_PLAYER) {
        x1_Enemy_Command_LookAt(x1_actor, ENEMY_TARGET_PLAYER);
    }
    if (talk_flags & TALK_FLAG_FREEZE) {
        x1_Enemy_Command_Freeze(x1_actor, ENEMY_FREEZE_SCRIPTED);
    }
}

/* Undoes the talk flags when talk ends: restores the saved motion, releases look-at and freeze. */
void x1_After_Talk(struct Actor *x1_actor) {
    EnemyWorkEntry *enemy_state = &x1_enepc[x1_actor->number];

    /* The flags are read again after each call, as the original does. */
    if (x1_actor->enemy.locator_flags & TALK_FLAG_TALK_MOTION) {
        x1_Set_Motion(x1_actor, enemy_state->saved_motion, MOTION_BLEND_DEFAULT);
    }
    if (x1_actor->enemy.locator_flags & TALK_FLAG_LOOK_AT_PLAYER) {
        x1_Enemy_Command_LookAt(x1_actor, ENEMY_LOOK_AT_RELEASE);
    }
    if (x1_actor->enemy.locator_flags & TALK_FLAG_FREEZE) {
        x1_Enemy_Command_Freeze(x1_actor, ENEMY_FREEZE_RELEASE);
    }
}

/* Returns 1 if an active enemy with the encounter flag is chasing, tentacling or found. */
int x1_Check_EnemyFound(void) {
    short enemy_index;

    for (enemy_index = 0; enemy_index < ENEMY_COUNT; enemy_index++) {
        if (x1_actor[enemy_index].inUseId > 0 && x1_actor[enemy_index].kind != 1 &&
            (x1_enepc[enemy_index].state_flags & ENEMY_STATE_FLAG_ENCOUNTER) &&
            (x1_enepc[enemy_index].action == ENEMY_ACT_CHASE || x1_enepc[enemy_index].action == ENEMY_ACT_TENTACLE ||
             x1_enepc[enemy_index].action == ENEMY_ACT_FOUND)) {
            return 1;
        }
    }
    return 0;
}

/* Returns 1 if an active enemy is in its explosion or stiff action. */
int x1_Check_EnemyBurn(void) {
    short enemy_index;

    for (enemy_index = 0; enemy_index < ENEMY_COUNT; enemy_index++) {
        if (x1_actor[enemy_index].inUseId > 0 && x1_actor[enemy_index].kind != 1) {
            EnemyWorkEntry *work = &x1_enepc[enemy_index];

            if (work->action == ENEMY_ACT_DAMAGE_EXPLOSION || work->action == ENEMY_ACT_STIFF) {
                return 1;
            }
        }
    }
    return 0;
}

/* Returns 1 if an active enemy is in its electric damage action or has the electric stiff flag. */
int x1_Check_EnemyElec(void) {
    short enemy_index;

    for (enemy_index = 0; enemy_index < ENEMY_COUNT; enemy_index++) {
        if (x1_actor[enemy_index].inUseId > 0 && x1_actor[enemy_index].kind != 1 &&
            (x1_enepc[enemy_index].action == ENEMY_ACT_DAMAGE_ELECTRIC ||
             (x1_enepc[enemy_index].stiff_flag & ENEMY_STIFF_ELECTRIC))) {
            return 1;
        }
    }
    return 0;
}

/*
 * Runs Check_Discovery for each actor other than enemy that is within its
 * hearing distance of sound_position. Does nothing while PAD_L3 is held.
 * The original walked all 64 actor slots and read enepc past its 16 records
 * for slots 16 to 63. Only the slots with a record are walked here.
 */
void x1_Enemy_FindByEar(Actor *enemy, const Vector4 *sound_position) {
    short index;

    if (x1_PadData[0].buttons & PAD_L3) {
        return;
    }
    for (index = 0; index < ENEMY_COUNT; index++) {
        if (enemy != &x1_actor[index]) {
            EnemyParams *hearing = &x1_actor[index].enemy;
            if (hearing->hearing_distance != 0.0f) {
                float distance = x1_Get_Distance3D(sound_position, &x1_actor[index].position);
                if (x1_enepc[index].freeze_state == 0 && x1_enepc[index].sense_block_timer <= 0 &&
                    distance < hearing->hearing_distance) {
                    x1_Check_Discovery(&x1_actor[index]);
                }
            }
        }
    }
}

/* Advances the active scripted move and turn of actor by one frame. */
void x1_Script_Action(struct Actor *x1_actor) {
    EnemyWorkEntry *script = &x1_enepc[x1_actor->number];

    if (script->state_flags & ENEMY_STATE_FLAG_SCRIPT_ACTIVE) {
        if (script->sac_move.frame != -1) {
            x1_Get_MiddlePoint(&script->sac_move.x1_start.x, &script->sac_move.target.x, script->sac_move.frame,
                            script->sac_move.duration, &x1_actor->position.x);
            script->sac_move.frame++;
            if (script->sac_move.frame >= script->sac_move.duration) {
                script->sac_move.frame = -1;
                spline_init_at(script, x1_actor);
            }
        }
        if (script->turn.frame != -1) {
            float heading =
                script->turn.start_angle +
                zgs_console_div((script->turn.target_angle - script->turn.start_angle) * (float)script->turn.frame,
                                (float)script->turn.duration);
            script->turn.frame++;
            x1_actor->rotation.y = heading;
            x1_actor->target_angle = heading;
            if (script->turn.frame >= script->turn.duration) {
                script->turn.frame = -1;
            }
        }
    }
}

/* Moves actor 8 along the belt conveyor floor direction that UnduCheck finds under it. */
void x1_Move_BeltConveyer(struct Actor *x1_actor) {
    unsigned long long flags;
    int surface_flags;
    int direction_mask;

    x1_UnduParamInit(&x1_UnduTemp);
    x1_UnduTemp.header = x1_UnduDataGetHeader(0, 0x8000);
    x1_UnduCheck(&x1_actor->position, 0, &x1_UnduTemp);
    if (x1_actor->number == 8) {
        flags = x1_UnduTemp.attribute;
        surface_flags = flags & ACTOR_ATTR_FLOOR_MASK;
        direction_mask = surface_flags & ACTOR_ATTR_FLOOR_DIR_MASK;
        if (direction_mask != 0) {
            unsigned char direction = idx_0[(unsigned int)direction_mask >> ACTOR_ATTR_FLOOR_DIR_SHIFT];
            float distance = rate_2_003B2008[(unsigned int)surface_flags >> ACTOR_ATTR_FLOOR_SPEED_SHIFT] * 0.1024f;
            float *direction_vector = vec_1[direction];
            x1_actor->position.x += distance * direction_vector[0];
            x1_actor->position.z += distance * direction_vector[1];
        }
    }
}

/*
 * Makes enemy react to spotting the player: it faces the player and starts a
 * tentacle or found action, chosen by pause_kind. Hidden enemies, enemies
 * already in a found, damage, stiff, tentacle, init or escape action, and a
 * flashing player are skipped.
 */
void x1_Check_Discovery(struct Actor *enemy) {
    EnemyWorkEntry *state = &x1_enepc[enemy->number];
    struct Actor *player;
    signed char detection_state;

    if (x1_cheat_enemies_ignore()) {
        return;
    }
    if (enemy->inUseId == 0) {
        return;
    }
    if ((int)enemy->flags < 0 && state->chase_frame_limit < 0) {
        return;
    }
    if (enemy->flags & ACTOR_FLAG_HIDDEN) {
        return;
    }
    player = x1_GameLoopState.controlled_actor;
    if (player->flash_timer) {
        return;
    }
    if ((unsigned char)state->action - ENEMY_ACT_FOUND < 2U) {
        return;
    }
    detection_state = state->action;
    if (detection_state == ENEMY_ACT_DAMAGE_EXPLOSION) {
        return;
    }
    if (detection_state == ENEMY_ACT_DAMAGE_ELECTRIC) {
        return;
    }
    if (detection_state == ENEMY_ACT_DAMAGE_SEAL) {
        return;
    }
    if (detection_state == ENEMY_ACT_STIFF) {
        return;
    }
    if (detection_state == ENEMY_ACT_TENTACLE) {
        return;
    }
    if (detection_state == ENEMY_ACT_INIT) {
        return;
    }
    if (detection_state == ENEMY_ACT_ESCAPE) {
        return;
    }
    enemy->flags |= ACTOR_FLAG_FACE_PLAYER;
    if (x1_FLAG_FRAME_60 != 0 && (x1_PadData[0].buttons & PAD_L3)) {
        return;
    }
    switch (state->pause_kind) {
    case 2:
    case 3:
    case 4:
    case 7: x1_Enemy_ActionReady(enemy, ENEMY_ACT_TENTACLE); break;
    case 6:
    case 13: break;
    case 5:
    case 8:
    case 9:
    case 10:
    case 11:
    case 12:
    default:
        x1_Enemy_ActionReady(enemy, ENEMY_ACT_FOUND);
        state->last_player_position.vector = x1_GameLoopState.controlled_actor->position;
        break;
    }
}

/*
 * Fills GameLoopState.encount for an encounter with enemy. With enable 0 the
 * encounter side comes from the player-enemy bearing (and nothing happens
 * unless the enemy has the encounter flag and no pause flags are set);
 * otherwise the side is command. A monster set is picked at random.
 */
void x1_Check_Encount(Actor *enemy, signed char enable, signed char command) {
    short facing[2];
    unsigned char sides[9] = {0, 3, 4, 1, 3, 4, 2, 3, 4};
    EnemyWorkEntry *state = &x1_enepc[enemy->number];
    EnemyParams *params = &enemy->enemy;
    short i;
    short count = 0;
    float angle;
    unsigned short monster_set;
    unsigned char entry_value;
    int options;

    if (!enable) {
        if (x1_cheat_no_encounters()) {
            return;
        }
        if (!(state->state_flags & ENEMY_STATE_FLAG_ENCOUNTER)) {
            return;
        }
        if (x1_GameLoopState.flags & 0x108000) {
            return;
        }
        /* Bearing of the enemy from the player (facing[0]), then the reverse (facing[1]). */
        angle = x1_Get_Angle_Relative(&x1_GameLoopState.controlled_actor->position, &enemy->position,
                                   x1_GameLoopState.controlled_actor->rotation.y);
        for (;;) {
            if (x1_Check_Angle(angle, -ENCOUNTER_FRONT_ARC, ENCOUNTER_FRONT_ARC) == 1) {
                facing[0] = 0;
                break;
            }
            if (x1_Check_Angle(angle, ENCOUNTER_FRONT_ARC, ENCOUNTER_BACK_ARC) == 1) {
                facing[0] = 1;
                break;
            }
            if (x1_Check_Angle(angle, -ENCOUNTER_BACK_ARC, ENCOUNTER_FRONT_ARC) == 1) {
                facing[0] = 1;
            } else {
                facing[0] = 2;
            }
            break;
        }
        angle = x1_Get_Angle_Relative(&enemy->position, &x1_GameLoopState.controlled_actor->position, enemy->rotation.y);
        for (;;) {
            if (x1_Check_Angle(angle, -ENCOUNTER_FRONT_ARC, ENCOUNTER_FRONT_ARC) == 1) {
                facing[1] = 0;
                break;
            }
            if (x1_Check_Angle(angle, ENCOUNTER_FRONT_ARC, ENCOUNTER_BACK_ARC) == 1) {
                facing[1] = 1;
                break;
            }
            if (x1_Check_Angle(angle, -ENCOUNTER_BACK_ARC, ENCOUNTER_FRONT_ARC) == 1) {
                facing[1] = 1;
            } else {
                facing[1] = 2;
            }
            break;
        }
        state->encounter_side = sides[facing[1] + facing[0] * 3];
        x1_GameLoopState.encount.encounter_side = state->encounter_side;
    } else {
        x1_GameLoopState.encount.encounter_side = command;
    }
    /* Counts the monster sets in use, then picks one at random. */
    for (i = 0; i < ENCOUNTER_MONSTER_SET_COUNT; i++) {
        if (params->monster_set_numbers[i] != -1) {
            count++;
        }
    }
    monster_set = params->monster_set_numbers[x1_Get_Rnd(0, count - 1)];
    x1_GameLoopState.encount.monster_set_number = monster_set;
    entry_value = state->encounter_value;
    x1_GameLoopState.encount.entry_value = (signed char)entry_value;
    /* Trigger flags from the enemy's stiff state. */
    options = state->stiff_flag;
    x1_GameLoopState.event_sub_id |= 1;
    x1_GameLoopState.encount.event_flags = params->encounter_event_flags;
    x1_GameLoopState.encount.enemy = enemy;
    x1_GameLoopState.encount.trigger_flags = 0;
    if (options & ENEMY_STIFF_ACTIVE_BIT) {
        x1_GameLoopState.encount.trigger_flags = 2;
    }
    if (options & ENEMY_STIFF_ELECTRIC) {
        x1_GameLoopState.encount.trigger_flags |= 1;
    }
    if (options & ENEMY_STIFF_SEAL) {
        x1_GameLoopState.encount.trigger_flags |= 4;
    }
}

/*
 * Ends a battle with the encounter enemy. A victory deactivates the enemy and
 * its linked actors. Otherwise the enemy's pause counter becomes 16. Every
 * chasing encounter enemy then gets a new spline and a threat action.
 */
void x1_Enemy_After_Battle(int victory) {
    Actor *encounter_actor = &x1_actor[x1_GameLoopState.encount.enemy->number];
    EnemyParams *params = &encounter_actor->enemy;
    short i;

    if (victory == 1) {
        if (params->linked_actors[0] != -2) {
            encounter_actor->inUseId = 0;
        }
        for (i = 0; i < 4; i++) {
            if (params->linked_actors[i] >= 0) {
                int linked = x1_Get_ActorNumber(params->linked_actors[i]);

                /* An event type no enemy has gives -1, which the original used as an index. */
                if (linked >= 0 && x1_actor[linked].inUseId != 0) {
                    x1_actor[linked].inUseId = 0;
                }
            }
        }
    } else {
        encounter_actor->pauseCounter = 16;
    }
    for (i = 0; i < ENEMY_COUNT; i++) {
        if (x1_actor[i].inUseId > 0 && x1_actor[i].kind != 1) {
            if (x1_enepc[i].state_flags & ENEMY_STATE_FLAG_ENCOUNTER) {
                if (x1_enepc[i].elec_timer != 0) {
                    x1_enepc[i].elec_timer = 1;
                }
                if (x1_enepc[i].action == ENEMY_ACT_STIFF) {
                    x1_enepc[i].stiff_timer = 0;
                }
                if (x1_enepc[i].status_4_timer != 0) {
                    x1_enepc[i].status_4_timer = 1;
                }
                if (x1_enepc[i].action == ENEMY_ACT_CHASE) {
                    x1_enepc[i].spline_parameter = 0;
                    spline_init_at(&x1_enepc[i], &x1_actor[i]);
                    x1_Enemy_ActionReady(&x1_actor[i], ENEMY_ACT_THREAT);
                    x1_Homing_Search(&x1_actor[i]);
                }
            }
        }
    }
}

/* Copies the enemy's route into its spline and places the walk parameter route_offset points past the end. */
void x1_Set_Spline_By_Route(struct Actor *x1_actor, short route_offset) {
    EnemyWorkEntry *state;
    short point;

    state = &x1_enepc[x1_actor->number];

    /* Only the three coordinates of each route point are copied. */
    for (point = 0; point < state->route_point_count; point++) {
        state->spline_points[point].x = state->route_points[point].x;
        state->spline_points[point].y = state->route_points[point].y;
        state->spline_points[point].z = state->route_points[point].z;
    }

    state->spline_point_count = state->route_point_count;
    state->spline_parameter = (state->route_point_count + route_offset) * ENEMY_SPLINE_UNITS_PER_POINT + 2;
}

/* Starts an enemy spline at actor's position, with four spline points. */
void x1_Set_Spline_By_Random(struct Actor *x1_actor) {
    EnemyWorkEntry *state;

    state = &x1_enepc[x1_actor->number];
    spline_init_at(state, x1_actor);
    state->spline_point_count = 4;
    state->fast_point_count = 1;
    state->spline_parameter = 0;
}

/*
 * Appends BackPos to the PlayHis ring unless the Check_Straight_ID walk from
 * the last entry to the enemy's escape target completes all its steps. The
 * entry before the first one is the last of the ring.
 */
void x1_Set_PlayerHistory(struct Actor *x1_actor) {
    Vector4 result;
    int last = (x1_PhCunt + PLAYER_HISTORY_COUNT - 1) % PLAYER_HISTORY_COUNT;

    if (x1_Check_Straight_ID(&x1_PlayHis[last], &x1_enepc[x1_actor->number].escape_target.position,
                             ENEMY_STRAIGHT_CHECK_STEPS, &result, ENEMY_MAP_INDEX_ENEMY) < ENEMY_STRAIGHT_CHECK_STEPS) {
        x1_PlayHis[x1_PhCunt] = x1_BackPos;
        x1_PhCunt = (x1_PhCunt + 1) % PLAYER_HISTORY_COUNT;
    }
}

/*
 * Starts a homing search for enemy: sets its sense block timer, then takes the
 * nearest homing node it can see straight to and walks the node links back to
 * node 0, adding spline points along that path.
 */
void x1_Homing_Search(Actor *enemy) {
    EnemyWorkEntry *state = &x1_enepc[enemy->number];
    float distances[ENEMY_HOMING_MAX];
    /* One entry more than the graph holds: the heading below reads the entry
     * after the last one when no node is in straight reach. */
    short order[ENEMY_HOMING_MAX + 1];
    Vector4 result;
    short i;
    short j;
    short parent = 0;
    short path_length;
    int steps_walked;
    float closest;
    float previous_x;
    float previous_y;
    float previous_z;
    float heading;
    float angle;
    short *order_base;

    state->sense_block_timer = ENEMY_SENSE_BLOCK_FRAMES;
    if (state->homing_count > 0) {
        /* Orders the nodes by distance from the enemy, nearest first. */
        for (i = 0; i < state->homing_count; i++) {
            distances[i] = x1_Get_Distance(&enemy->position, &state->homing_positions[i].vector);
        }
        for (i = 0; i < state->homing_count; i++) {
            closest = HOMING_SEARCH_RANGE;
            path_length = -1;
            for (j = 0; j < state->homing_count; j++) {
                if (distances[j] < closest && 0.0f < distances[j]) {
                    closest = distances[j];
                    path_length = j;
                }
            }
            if (path_length >= 0) {
                distances[path_length] = 0.0f;
            }
            order[i] = path_length;
        }
        for (i = 0; i < state->homing_count; i++) {
            if (x1_Check_Straight_ID(&enemy->position, &state->homing_positions[order[i]].vector,
                                     ENEMY_STRAIGHT_CHECK_STEPS, &result,
                                     ENEMY_MAP_INDEX_ENEMY) == ENEMY_STRAIGHT_CHECK_STEPS) {
                parent = order[i];
                break;
            }
        }
        order_base = order;
        order_base[0] = parent;
        steps_walked = 0;
        path_length = 1;
        if (parent != 0) {
            for (;;) {
                for (i = 0; i < state->homing_neighbour_count[parent]; i++) {
                    if (state->homing_neighbours[parent][i] < parent) {
                        parent = state->homing_neighbours[parent][i];
                    }
                }
                steps_walked++;
                if (parent == 0) {
                    order[path_length++] = 0;
                    break;
                }
                /* A node without a link to a lower one would repeat forever. The
                 * path never holds more nodes than the graph. */
                if (steps_walked > 0xfffe || path_length >= ENEMY_HOMING_MAX) {
                    break;
                }
                order[path_length++] = parent;
            }
        }
        /* Starts the spline at the enemy and adds points along the path. */
        heading = x1_Get_Angle(&enemy->position, &state->homing_positions[order[i]].vector);
        enemy->target_angle = heading;
        spline_init_at(state, enemy);
        state->spline_point_count = 3;
        state->spline_parameter = 16;
        previous_x = enemy->position.x;
        previous_y = enemy->position.y;
        previous_z = enemy->position.z;
        for (i = 0; i < path_length; i++) {
            float x = state->homing_positions[order[i]].elements[0];
            float y = state->homing_positions[order[i]].elements[1];
            float z = state->homing_positions[order[i]].elements[2];
            short steps = (short)(int)(__builtin_sqrtf((previous_x - x) * (previous_x - x) +
                                                       (previous_z - z) * (previous_z - z)) /
                                       HOMING_STEP_LENGTH);

            if (steps != 0) {
                steps++;
                for (j = 0; j < steps; j++) {
                    x1_TM_Script_Spline_Add(enemy->number,
                                            previous_x + zgs_console_div((x - previous_x) * (j + 1), steps),
                                            previous_y + zgs_console_div((y - previous_y) * (j + 1), steps),
                                            previous_z + zgs_console_div((z - previous_z) * (j + 1), steps));
                }
            } else {
                x1_TM_Script_Spline_Add(enemy->number, x, y, z);
            }
            previous_x = x;
            previous_y = y;
            previous_z = z;
        }
        angle = x1_Get_Angle(&state->spline_points[state->spline_point_count - 2],
                          &state->spline_points[state->spline_point_count - 1]);
        for (i = 0; i < 2; i++) {
            /* Two more points at the last node, the second one a little
             * further along the direction of arrival. */
            const float *tail = state->homing_positions[order[path_length - 1]].elements;
            float tail_x = tail[0] + sinf(angle) * 0.005f * i;
            float tail_z = tail[2] + cosf(angle) * 0.005f * i;

            x1_TM_Script_Spline_Add(enemy->number, tail_x, tail[1], tail_z);
        }
        enemy->flags |= ACTOR_FLAG_HOMING;
        x1_Enemy_ActionReady(enemy, ENEMY_ACT_ROUTE);
    }
}

/*
 * Adds the point (x, y, z) to the actor's homing graph. target_index is the
 * node it links to, or -1 for none.
 */
void x1_Homing_Add(int actor_index, float x, float y, float z, short target_index) {
    EnemyWorkEntry *state = &x1_enepc[x1_actor[actor_index].number];
    short position_index = state->homing_count;

    state->homing_positions[position_index].elements[0] = x;
    state->homing_positions[position_index].elements[1] = y;
    state->homing_positions[position_index].elements[2] = z;

    if (position_index != target_index) {
        state->homing_linked_target[position_index] = target_index;
        if (target_index != -1) {
            state->homing_neighbours[position_index][state->homing_neighbour_count[position_index]] = target_index;
            state->homing_neighbours[target_index][state->homing_neighbour_count[target_index]] = position_index;
            state->homing_neighbour_count[position_index]++;
            state->homing_neighbour_count[target_index]++;
        }
    }
    state->homing_count++;
}

/* Rebuilds the neighbour links of the actor's homing graph from its stored target links. */
void x1_Refresh_Homing(struct Actor *x1_actor) {
    EnemyWorkEntry *state;
    short positionCount;
    short positionIndex;
    int neighbourIndex;
    state = &x1_enepc[x1_actor->number];

    for (positionIndex = 0; positionIndex < ENEMY_HOMING_MAX; positionIndex++) {
        state->homing_neighbour_count[positionIndex] = 0;
        for (neighbourIndex = ENEMY_HOMING_NEIGHBOURS - 1; neighbourIndex >= 0; neighbourIndex--) {
            state->homing_neighbours[positionIndex][neighbourIndex] = -1;
        }
    }

    positionCount = state->homing_count;
    state->homing_count = 0;
    for (positionIndex = 0; positionIndex < positionCount; positionIndex++) {
        float x;
        float y;
        float z;
        short targetIndex;

        x = state->homing_positions[positionIndex].elements[0];
        y = state->homing_positions[positionIndex].elements[1];
        z = state->homing_positions[positionIndex].elements[2];
        targetIndex = state->homing_linked_target[positionIndex];
        x1_Homing_Add(x1_actor->number, x, y, z, targetIndex);
    }
}

/*
 * Debug editor for the homing graph of DebugActor. The pad selects, links,
 * moves, adds and deletes nodes, and the graph is drawn with Debug_Mark.
 * Does nothing while the player is DebugActor.
 */
void x1_Disp_Homing(void) {
    Actor *debug_actor = &x1_actor[x1_DebugActor];
    EnemyWorkEntry *state;
    short nearest = -1;
    float nearest_distance;
    short d;
    short i;
    short k;

    /* The enemy page of the debug menu can choose any of the 64 actors, and only the first 16
     * have an enemy record. The original edited and drew the bytes behind the table for the
     * others, every field frame. An actor without a record has no homing graph here. */
    if (debug_actor->number >= ENEMY_COUNT) {
        static int reported;

        if (!reported) {
            reported = 1;
            X1_ORIGINAL_DEFECT(B13, "Disp_Homing: the debug actor has no enemy record");
        }
        return;
    }
    state = &x1_enepc[debug_actor->number];

    if (x1_GameLoopState.controlled_actor->number != x1_DebugActor) {
        nearest_distance = HOMING_SEARCH_RANGE;
        for (i = 0; i < state->homing_count; i++) {
            float distance = x1_Get_Distance(&x1_GameLoopState.controlled_actor->position, &state->homing_positions[i].vector);

            if (distance < nearest_distance) {
                nearest_distance = distance;
                nearest = i;
            }
        }
        if (x1_PadData[0].pressed & PAD_R1) {
            x1_SelNum = -1;
        }
        if (x1_PadData[0].pressed & PAD_SQUARE) {
            if (x1_SelNum == nearest) {
                x1_SelNum = -1;
            } else if (x1_SelNum != -1) {
                state->homing_linked_target[x1_SelNum] = nearest;
                x1_Refresh_Homing(debug_actor);
            } else {
                x1_SelNum = nearest;
            }
        }
        if ((unsigned char)x1_PadData[0].pressure[HOMING_MOVE_PRESSURE_INDEX] == 255) {
            state->homing_positions[x1_SelNum].vector = x1_GameLoopState.controlled_actor->position;
        }
        /* Cross deletes the selected node and shifts the arrays down. */
        if ((x1_PadData[0].pressed & PAD_CROSS) && x1_SelNum != -1) {
            for (i = x1_SelNum; i < state->homing_count - 1; i++) {
                for (k = 0; k < 4; k++) {
                    state->homing_neighbours[i][k] = state->homing_neighbours[i + 1][k];
                }
                state->homing_neighbour_count[i] = state->homing_neighbour_count[i + 1];
                state->homing_linked_target[i] = state->homing_linked_target[i + 1];
                state->homing_positions[i] = state->homing_positions[i + 1];
            }
            state->homing_count--;
            for (d = 0; d < state->homing_count; d++) {
                short kept = 0;

                for (k = 0; k < state->homing_neighbour_count[d]; k++) {
                    if (x1_SelNum != state->homing_neighbours[d][k]) {
                        if (x1_SelNum < state->homing_neighbours[d][k]) {
                            state->homing_neighbours[d][kept++] = state->homing_neighbours[d][k] - 1;
                        } else {
                            state->homing_neighbours[d][kept++] = state->homing_neighbours[d][k];
                        }
                    }
                }
                state->homing_neighbour_count[d] = kept;
                if (x1_SelNum == state->homing_linked_target[d]) {
                    state->homing_linked_target[d] = -1;
                }
                if (x1_SelNum < state->homing_linked_target[d]) {
                    state->homing_linked_target[d]--;
                }
            }
            x1_SelNum = -1;
        }
        /* Circle inserts a node at the selected index and shifts the arrays up. */
        if ((x1_PadData[0].pressed & PAD_CIRCLE) && x1_SelNum != -1) {
            for (d = state->homing_count; d > x1_SelNum; d--) {
                for (k = 0; k < 4; k++) {
                    state->homing_neighbours[d][k] = state->homing_neighbours[d - 1][k];
                }
                state->homing_neighbour_count[d] = state->homing_neighbour_count[d - 1];
                state->homing_linked_target[d] = state->homing_linked_target[d - 1];
                state->homing_positions[d] = state->homing_positions[d - 1];
            }
            state->homing_count = state->homing_count + 1;
            state->homing_positions[x1_SelNum].vector = x1_GameLoopState.controlled_actor->position;
            state->homing_linked_target[x1_SelNum] = -1;
            state->homing_neighbour_count[x1_SelNum] = 0;
            for (i = 0; i < state->homing_count; i++) {
                for (k = 0; k < state->homing_neighbour_count[i]; k++) {
                    if (state->homing_neighbours[i][k] >= x1_SelNum) {
                        state->homing_neighbours[i][k]++;
                    }
                }
                if (state->homing_linked_target[i] >= x1_SelNum) {
                    state->homing_linked_target[i]++;
                }
            }
        }
        if (x1_PadData[0].pressed & PAD_L1) {
            for (d = 0; d < state->homing_count; d++) {
                for (k = 0; k < state->homing_neighbour_count[d]; k++) {
                }
            }
        }
        /* Marks each node: selected, nearest, unlinked, or linked. */
        for (d = 0; d < state->homing_count; d++) {
            if (d == x1_SelNum) {
                x1_Debug_Mark(&state->homing_positions[d].vector, x1_AdrsEnemyExclamation);
            } else if (d == nearest) {
                x1_Debug_Mark(&state->homing_positions[d].vector, x1_AdrsEnemyQuestion);
            } else if (state->homing_linked_target[d] == -1) {
                x1_Debug_Mark(&state->homing_positions[d].vector, x1_AdrsEnemySquare);
            } else {
                x1_Debug_Mark(&state->homing_positions[d].vector, x1_AdrsEnemySphere);
            }
        }
        /* Draws a marker between each pair of linked nodes. */
        for (d = 0; d < state->homing_count; d++) {
            for (k = 0; k < state->homing_neighbour_count[d]; k++) {
                Vector4 point;
                short from;
                short to;

                if (d < state->homing_neighbours[d][k]) {
                    to = state->homing_neighbours[d][k];
                    from = d;
                } else {
                    to = d;
                    from = state->homing_neighbours[d][k];
                }

                point.x = state->homing_positions[to].elements[0] +
                           (state->homing_positions[from].elements[0] - state->homing_positions[to].elements[0]) *
                               x1_Times * 0.015625f;
                point.y = state->homing_positions[to].elements[1] +
                           (state->homing_positions[from].elements[1] - state->homing_positions[to].elements[1]) *
                               x1_Times * 0.015625f;
                point.z = state->homing_positions[to].elements[2] +
                           (state->homing_positions[from].elements[2] - state->homing_positions[to].elements[2]) *
                               x1_Times * 0.015625f;
                x1_Debug_Mark(&point, x1_AdrsEnemySphere);
            }
        }
        x1_Times = (short)((x1_Times + 1) % 64);
    }
}

/*
 * Sets reference_actor's shadow offset toward the nearest other enemy that
 * casts a shadow, within 5000 units. Leaves the offset unchanged when none is found.
 */
void x1_Set_Shadow(struct Actor *reference_actor) {
    float nearest_y;
    float nearest_distance = SHADOW_NO_NEAREST_DISTANCE;
    Vector4 nearest_position;
    short actor_index;

    for (actor_index = 0; actor_index < ENEMY_COUNT; actor_index++) {
        EnemyWorkEntry *state = &x1_enepc[actor_index];

        if (reference_actor->number != actor_index && x1_actor[actor_index].inUseId > 0 &&
            x1_actor[actor_index].kind != 1 && state->casts_shadow) {
            float distance = x1_Get_Distance(&reference_actor->position, &x1_actor[actor_index].position);
            if (distance < nearest_distance) {
                nearest_distance = distance;
                nearest_position = x1_actor[actor_index].position;
            }
        }
    }

    if (nearest_distance != SHADOW_NO_NEAREST_DISTANCE) {
        struct Actor *shadow_actor = reference_actor;
        shadow_actor->shadow_offset.x = nearest_position.x - reference_actor->position.x;
        nearest_y = nearest_position.y;
        shadow_actor->shadow_offset.y = reference_actor->position.y - nearest_y;
        shadow_actor->shadow_offset.z = nearest_position.z - reference_actor->position.z;
        shadow_actor->shadow_offset.w = 1.0f;
    }
}

/*
 * Returns the index of the nearest active actor that is within 8 units of
 * reference_actor and inside its front fan, or -1 if there is none.
 */
int x1_Get_MostNear_Actor(struct Actor *reference_actor) {
    float nearest_distance = 5.0f;
    short actor_index;
    int nearest_index = -1;

    for (actor_index = 0; actor_index < ACTOR_COUNT; actor_index++) {
        if (reference_actor->number != actor_index && x1_actor[actor_index].inUseId > 0 &&
            x1_actor[actor_index].kind != 1 &&
            x1_Check_InsideFan(reference_actor->rotation.y, 5.0f, 180.0f, reference_actor->body_radius,
                               &reference_actor->position, &x1_actor[actor_index].position, -1)) {
            float distance = x1_Get_Distance3D(&reference_actor->position, &x1_actor[actor_index].position);
            if (distance < nearest_distance && distance <= 8.0f) {
                nearest_distance = distance;
                nearest_index = actor_index;
            }
        }
    }
    return nearest_index;
}

/*
 * Updates viewer's look-at point from its look target while the look timer is
 * 1 or 2. The target is the head position when the target is a human kind,
 * otherwise its position raised by the target's enemy entry height.
 */
void x1_Actor_LookAt(struct Actor *viewer) {
    EnemyWorkEntry *state = &x1_enepc[viewer->number];
    unsigned int remaining = (unsigned short)viewer->look_at_timer;
    int target_index;

    if (remaining - 1U >= 2U) {
        return;
    }
    target_index = viewer->look_at_target;
    if (target_index == -1) {
        return;
    }
    state->look_target.lookat_point = &state->lookat_position.x;
    if (x1_actor[target_index].humanKind != 0) {
        state->lookat_position.x = x1_actor[target_index].look_head_position.x;
        state->lookat_position.y = x1_actor[target_index].look_head_position.y;
        state->lookat_position.z = x1_actor[target_index].look_head_position.z;
    } else {
        state->lookat_position.x = x1_actor[target_index].position.x;
        /* A target without an enemy record (slots 16 to 63) has no height offset. The
         * original read the word past the 16 records. */
        state->lookat_position.y = x1_actor[target_index].position.y +
                                   (target_index < ENEMY_COUNT ? x1_enepc[target_index].value_0c : 0.0f);
        state->lookat_position.z = x1_actor[target_index].position.z;
    }
}

/*
 * Starts a look-at of target_position lasting duration. Returns 0 and changes
 * nothing when the current look timer is longer than duration; otherwise 1.
 */
int x1_Actor_LookAt_Set(struct Actor *x1_actor, signed char duration, const Vector4 *target_position) {
    EnemyWorkEntry *state;
    float *look_at_position;

    state = &x1_enepc[x1_actor->number];
    if (duration < x1_actor->look_at_timer) {
        return 0;
    }
    look_at_position = &state->lookat_position.x;
    look_at_position[0] = target_position->x;
    state->look_target.lookat_point = look_at_position;
    x1_actor->look_at_timer = duration;
    state->lookat_position.y = target_position->y;
    state->lookat_position.z = target_position->z;
    return 1;
}

/*
 * Releases the look-at of actor: clears its look timer and target. Returns 0
 * without releasing when the current look timer is longer than duration.
 */
int x1_Actor_LookAt_Release(struct Actor *x1_actor, signed char duration) {
    EnemyWorkEntry *state;

    state = &x1_enepc[x1_actor->number];
    if (duration < x1_actor->look_at_timer) {
        return 0;
    }
    if (state->look_target.lookat_point == 0) {
        return 1;
    }
    state->look_target.lookat_point = 0;
    x1_actor->look_at_timer = 0;
    x1_actor->look_at_target = -1;
    return 1;
}

/* Clears the look timer, look target and look-at point of actor. */
void x1_Actor_LookAt_Init(struct Actor *x1_actor) {
    x1_actor->look_at_timer = 0;
    x1_actor->look_at_target = -1;
    x1_enepc[x1_actor->number].look_target.lookat_point = 0;
}
