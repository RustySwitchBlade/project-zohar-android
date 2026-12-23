#include "common.h"
#include "shared.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "vu0_macro.h"
#include "quadword.h"
#include "engine/zgs_vec.h"
#include "main/undulate.h"
#include "main/xgl_pad.h"
#include "main/xgl_font.h"
#include "main/sefEffectRuntime.h"
#include "main/mapProbeTransform.h"
#include "main/xenoActor.h"
#include "main/xeno_actor_motion.h"
#include "main/gameLoop.h"
#include "main/gameLoopRuntime.h"
#include "main/rg_dispmodel.h"
#include "main/mapUnitKinds.h"
#include "main/m_math.h"
#include "main/soundCue.h"
#include "main/stageState.h"
#include "main/interactTargets.h"
#include "main/playerController.h"
#include "main/xgl_thread.h"
#include "x3_original_defect.h"
#include "x3_step_audit.h"
#include "x3_cheats.h"

/* The player is the map unit of key 0 (kind 1) of the table (rg_dispmodel.h). Its controller state is the player block
 * RgDispModel.block.player (mapUnitKinds.h): the stick or d-pad deflection (inputMagnitude) drives the walk animation
 * mode, the engine sound and step thumps of an E.S. and the movement vector. The unit's actor is RgDispModel.actor and
 * the pad is the record of port 0. */

/* Argument block of the sound effect start calls: SefSpawnRequest (sefEffectRuntime.h), sefRequestInitPlaced fills the
 * defaults and sefSpawnEffectFromRequest starts it. The owner of the effect is its sourceActor, the other unit its
 * target, and the held models children 0 and 1. */
typedef struct FootstepEffectEntry {
    s32 surfaceKey;
    s32 effectId;
} FootstepEffectEntry;

void x3_sefHandleSetAlpha(struct SefEffectObject *object, f32 value);
void x3_sefEffectHandleRelease(struct SefEffectObject *effectObject);

const FootstepEffectEntry x3_gEsEngineEffectTable[4] = {
    {0x0000000D, 0x1014D003},
    {0x0000000E, 0x1014B003},
    {0x0000000F, 0x1014A003},
    {0x00000010, 0x1014C003},
};

/* Starts the engine sound effect of the E.S. whose id is in characterId (table gEsEngineEffectTable, keyed by E.S. id
 * 13 to 16), silent until faded in. */
void x3_esEngineSoundStart(RgDispModel *actor) {
    s32 footstepEffectId;
    SefSpawnRequest effectArgs;
    PlayerKindBlock *control;
    s32 i;

    footstepEffectId = 0;
    control = &actor->block.player;
    if ((actor->modelFlags & 0x100) == 0) {
        return;
    }
    control->thumpTimer = 0;
    for (i = 0; i < 4; i++) {
        if (control->characterId == x3_gEsEngineEffectTable[i].surfaceKey) {
            footstepEffectId = x3_gEsEngineEffectTable[i].effectId;
            break;
        }
    }
    if (footstepEffectId == 0) {
        return;
    }
    x3_sefRequestInitPlaced(&effectArgs);
    effectArgs.sourceActor = actor->actor;
    effectArgs.effectKey = footstepEffectId;
    control->effectObject = (struct SefEffectObject *)x3_sefSpawnEffectFromRequest(&effectArgs);
    x3_sefHandleSetAlpha(control->effectObject, 0.0f);
}

/* Engine sound update of an E.S.: repeats the step thump every 30 frames while moving and fades the engine effect with
 * the input magnitude. */
void x3_esEngineSoundUpdate(RgDispModel *actor) {
    SefSpawnRequest effectArgs;
    PlayerKindBlock *control;

    control = &actor->block.player;
    if ((actor->modelFlags & 0x100) == 0) {
        return;
    }
    if (control->inputMagnitude <= 0.0f) {
        control->thumpTimer = 0;
    } else {
        if (control->effectObject == 0) {
            x3_esEngineSoundStart(actor);
        }
        control->thumpTimer = control->thumpTimer - 1;
        if (control->thumpTimer <= 0) {
            control->thumpTimer = 30;
            x3_sefRequestInitPlaced(&effectArgs);
            effectArgs.effectKey = 0x10064033;
            effectArgs.sourceActor = actor->actor;
            x3_sefSpawnEffectFromRequest(&effectArgs);
        }
    }
    if (control->effectObject == 0) {
        return;
    }
    if (control->inputMagnitude < control->fadeLevel) {
        control->fadeLevel = control->fadeLevel - 0.05f;
        if (control->fadeLevel < control->inputMagnitude) {
            control->fadeLevel = control->inputMagnitude;
        }
    } else {
        control->fadeLevel = control->fadeLevel + 0.05f;
        if (control->inputMagnitude < control->fadeLevel) {
            control->fadeLevel = control->inputMagnitude;
        }
    }
    if (control->fadeLevel <= 0.0f) {
        x3_sefEffectHandleRelease(control->effectObject);
        control->effectObject = 0;
    } else {
        x3_sefHandleSetAlpha(control->effectObject, control->fadeLevel);
    }
}

/* Releases the footstep effect object of the actor and clears the pointer. */
void x3_playerEngineSoundStop(RgDispModel *actor) {
    PlayerKindBlock *playerControl;
    struct SefEffectObject *effectObject;

    playerControl = &actor->block.player;
    effectObject = playerControl->effectObject;
    if (effectObject != 0) {
        x3_sefEffectHandleRelease(effectObject);
        playerControl->effectObject = 0;
    }
}

/* Returns the nearest kind-6 actor within 5.0 units and 80 degrees of the actor facing, or 0. */
RgDispModel *x3_playerFindNearestTarget(RgDispModel *actor) {
    RgDispModel *nearest;
    RgDispModel *candidate;
    f32 nearestDistance;
    f32 distance;

    nearestDistance = 5.0f;
    nearest = 0;
    for (candidate = 0; (candidate = x3_RgDispModelNextByKind(6, candidate)) != 0;) {
        if ((candidate->modelFlags & 0x80) != 0) {
            distance = x3_MMathCalcDist((const Vector4 *)&actor->position, (const Vector4 *)&candidate->position);
            if (distance > nearestDistance) {
                continue;
            }
            if (x3_actorFacingError(actor->actor, (const Vector4 *)&candidate->position) > 1.3962634f) {
                continue;
            }
            nearestDistance = distance;
            nearest = candidate;
        }
    }
    return nearest;
}

/*
 * Looks ahead of the actor: casts a ray along its facing direction, at most three game units long and cut short by
 * the actors of kind 0x21D0 in front of it, and stores the end point (snapped by UnduCheck) in targetPoint.
 */
void x3_playerProbeForwardPoint(RgDispModel *actor) {
    Matrix4 facingMatrix;
    Vector4 direction;
    Vector4 directionToOther;
    XenoActor *model = actor->actor;
    MapCollisionObject *collision = model->collision;
    MapRecord *savedRecord;
    MapRecord *savedPreviousRecord;
    s32 savedKind;
    PlayerKindBlock *control;
    RgDispModel *otherActor;
    XenoActor *otherModel;
    f32 reach;
    f32 alignment;
    f32 clearance;

    reach = x3_gGameLoopRuntimeStorage.scale16C * 3.0f;
    savedRecord = collision->record;
    savedPreviousRecord = collision->previousRecord;
    savedKind = collision->kind;
    control = &actor->block.player;
    x3_MMathRotateMatrixY(&facingMatrix, 0, model->rotation.y);
    /* the direction (0, 0, 1, 1): vmove.xyw $vf1, $vf0 / vaddw.z $vf1, $vf0, $vf0w / sqc2 $vf1, 0(destination) */
    zgs_vec_store(&direction, zgs_vec_make(0.0f, 0.0f, 0.0f + 1.0f, 1.0f));
    x3_MMathApplyMatrix(&direction, &facingMatrix, &direction);
    actor->modelFlags &= 0x7fffffff;
    otherActor = 0;
    while ((otherActor = x3_RgDispModelNextByKind(0x21d0, otherActor)) != 0) {
        if (otherActor->modelFlags & 0xc) {
            continue;
        }
        otherModel = otherActor->actor;
        if (otherModel == 0) {
            continue;
        }
        if (__builtin_fabsf(model->position.y - otherModel->position.y) > x3_gGameLoopRuntimeStorage.scale16C * 0.4f) {
            continue;
        }
        /* destination.xyz = left.xyz - right.xyz: lqc2 $vf1 / lqc2 $vf2 / vsub.xyz $vf1, $vf1, $vf2 / sqc2 $vf1 */
        Vu0SubVectorXYZ(&directionToOther, &otherModel->position, &model->position);
        x3_MMathNormalizeVector2(&directionToOther, &directionToOther);
        alignment = x3_MMathVectorDotProduct(&direction, &directionToOther);
        if (alignment > 0.0f) {
            alignment *= 1.5f;
            clearance = x3_MMathCalcDistXZ((const Vector4 *)&model->position, (const Vector4 *)&otherModel->position) -
                        otherModel->extents.w * alignment;
            if (clearance < reach) {
                reach = clearance;
            }
        }
    }
    /* the copy: lq $8, 0(source) / sq $8, 0(destination) */
    QuadwordCopyT0(&control->targetPoint, &model->position);
    /* the direction (0, 0, reach, 1): mfc1 $8, reach / qmtc2 $8, $vf1 / vmove.xyw $vf2, $vf0 / vaddx.z $vf2, $vf0, $vf1x
     * / sqc2 $vf2, 0(destination) */
    zgs_vec_store(&direction, zgs_vec_make(0.0f, 0.0f, 0.0f + reach, 1.0f));
    x3_MMathApplyMatrix(&direction, &facingMatrix, &direction);
    control->targetPoint.y = x3_UnduCheck((Vector4 *)&control->targetPoint, &direction, collision);
    if ((collision->kind & ~0xff) == 0x200) {
        actor->modelFlags |= 0x80000000;
    }
    collision->record = savedRecord;
    collision->previousRecord = savedPreviousRecord;
    collision->kind = savedKind;
}

s32 x3_trapShotTableFind(s32 characterId, s32 waitState);

/* Starts the visual effect of the field action, selected by trapShotTableFind from the character id and the requested
 * mode, between the unit and the other unit. */
void x3_playerActionEffectStart(RgDispModel *actor, RgDispModel *partner) {
    PlayerKindBlock *control;
    SefSpawnRequest effectArgs;

    control = &actor->block.player;
    x3_sefRequestInitPlaced(&effectArgs);
    effectArgs.effectKey = x3_trapShotTableFind(control->characterId, control->requestedMode);
    if (effectArgs.effectKey != 0) {
        effectArgs.sourceActor = actor->actor;
        effectArgs.target = partner->actor;
        effectArgs.children[0] = control->linkedA;
        effectArgs.children[1] = control->linkedB;
        x3_sefSpawnEffectFromRequest(&effectArgs);
    }
}

void x3_seVoiceStartDefault(unsigned int handle);

/* Plays the voice pair of a cue: kind 0 picks one of three random voices (0x5A to 0x5C), any other kind plays 0x5D. */
void x3_playerVoicePlay(s32 cueKind) {
    s32 voice;

    if (cueKind == 0) {
        voice = (x3_MMathMakeRandomInt() % 3) + 0x5A;
    } else {
        voice = 0x5D;
    }
    x3_seVoiceStartDefault(voice);
    x3_seVoiceStartDefault((cueKind != 0) ? 0x5F : 0x5E);
}

void x3_mapUnitStateEdgeUpdate(RgDispModel *slot);

/* Sets the "input just started" or "input just stopped" bit of the state bits from the two last input magnitudes. */
void x3_playerMoveEdgeFlagsUpdate(RgDispModel *actor) {
    PlayerKindBlock *playerControl;
    s32 cleanedFlags;

    playerControl = &actor->block.player;
    if (!(actor->modelFlags & 0x400000)) {
        x3_mapUnitStateEdgeUpdate(actor);
        if ((actor->previousModelFlags & 0x400000) && (playerControl->previousMagnitude > 0.0f)) {
            actor->stateBits = actor->stateBits | 0x80000;
        }
    } else {
        cleanedFlags = actor->stateBits;
        cleanedFlags = cleanedFlags & 0xFFF2FFFF;
        actor->stateBits = cleanedFlags;
        if (playerControl->previousMagnitude > 0.0f) {
            if (playerControl->inputMagnitude <= 0.0f) {
                actor->stateBits = cleanedFlags | 0x80000;
            }
        } else if (playerControl->inputMagnitude > 0.0f) {
            actor->stateBits = cleanedFlags | 0x40000;
        }
    }
}

/* Set while the confirm button of the idle player was pressed (bit 28 of the unit flags). */
#define PLAYER_FLAG_CONFIRM_LATCH (1u << 28)

void x3_playerIdleMotionUpdate(RgDispModel *actor);
void x3_playerPadMoveVectorUpdate(RgDispModel *actor);
void x3_playerTargetActionUpdate(RgDispModel *actor);
void x3_playerWalkModeUpdate(RgDispModel *actor);
void x3_playerTrapAimUpdate(RgDispModel *actor);
void x3_playerButtonLatchUpdate(RgDispModel *actor);
void x3_playerFocusTargetUpdate(RgDispModel *actor);
void x3_playerModeOneUpdate(RgDispModel *actor);
void x3_playerModeTwoUpdate(RgDispModel *actor);
void x3_playerModeEndWhenDone(RgDispModel *actor);
void x3_scGroundEffectUpdate(RgDispModel *actor);
void x3_playerMotionApply(RgDispModel *actor);
void x3_XenoActorCheckMode(XenoActor *actor, int motionSlot);
void x3_XenoActorWrapRotation(XenoActor *model);

/*
 * PORT: the player's own step on the pictures between two logic frames. The player update of a
 * logic frame (x3_playerFrameUpdate -> x3_playerWalkModeUpdate / x3_playerModeOneUpdate) runs
 * the original's whole step, and the game reads only its result. When the player moves or turns
 * during that step, the logic frame keeps the pose before and after; a picture at r below 1 shows
 * the player at the part r of its way via x3_XenoActorStepPlace, turning the shorter way round
 * (with quarter-turn or larger snaps shown at once). If anything moves the player after its own
 * step, x3_playerStepShow stands aside and lets the actor's own step interpolate it.
 */
static unsigned int playerStepChecks;

static struct {
    int kept;
    unsigned long long logic;
    XenoActor *actor;
    Vector4 startPosition;
    Vector4 startRotation;
    Vector4 endPosition;
    Vector4 endRotation;
} playerStep;

static void playerStepPoseAt(float r, Vector4 *positionOut, Vector4 *rotationOut) {
    Vector4 position, rotation;
    float turn;

    if (r >= 1.0f) {
        *positionOut = playerStep.endPosition;
        *rotationOut = playerStep.endRotation;
        return;
    }
    position = playerStep.startPosition;
    position.x += (playerStep.endPosition.x - position.x) * r;
    position.y += (playerStep.endPosition.y - position.y) * r;
    position.z += (playerStep.endPosition.z - position.z) * r;
    rotation = playerStep.endRotation;
    turn = playerStep.endRotation.y - playerStep.startRotation.y;
    /* The turn goes the shorter way round. */
    while (turn > 3.1415927f) {
        turn -= 6.2831855f;
    }
    while (turn < -3.1415927f) {
        turn += 6.2831855f;
    }
    /* More than a quarter turn in one logic frame is shown at once, not as a spin through the faces between. */
    if (turn <= 1.5707964f && turn >= -1.5707964f) {
        rotation.y = playerStep.startRotation.y + turn * r;
    }
    *positionOut = position;
    *rotationOut = rotation;
}

static void playerStepRecord(XenoActor *model, const Vector4 *startPos, const Vector4 *startRot) {
    if (memcmp(startPos, &model->position, sizeof(Vector4)) == 0 &&
        memcmp(startRot, &model->rotation, sizeof(Vector4)) == 0) {
        return;
    }
    playerStep.kept = 1;
    playerStep.logic = x3_xglStepLogicFrame();
    playerStep.actor = model;
    playerStep.startPosition = *startPos;
    playerStep.startRotation = *startRot;
    playerStep.endPosition = model->position;
    playerStep.endRotation = model->rotation;
}

void x3_playerStepShow(float r) {
    RgDispModel *player;
    XenoActor *actor;
    Vector4 position, rotation;

    if (!zstep_active() || !playerStep.kept || playerStep.logic != x3_xglStepLogicFrame() || r >= 1.0f) {
        return;
    }
    player = x3_RgDispModelFindByKey(0);
    if (player == 0 || player->actor == 0 || player->actor != playerStep.actor) {
        return;
    }
    actor = player->actor;
    if (memcmp(&actor->position, &playerStep.endPosition, sizeof(Vector4)) != 0 ||
        memcmp(&actor->rotation, &playerStep.endRotation, sizeof(Vector4)) != 0) {
        return;
    }
    playerStepPoseAt(r, &position, &rotation);
    x3_XenoActorStepPlace(actor, &position, &rotation);
}

void x3_playerStepAudit(unsigned long long logic, float reached) {
    RgDispModel *player;
    XenoActor *actor;
    Vector4 position, rotation;
    float dx, dy, dz, place, turn;

    if (!playerStep.kept || playerStep.logic + 1 != logic) {
        return;
    }
    player = x3_RgDispModelFindByKey(0);
    if (player == 0 || player->actor == 0 || player->actor != playerStep.actor) {
        return;
    }
    actor = player->actor;
    if (memcmp(&actor->position, &playerStep.endPosition, sizeof(Vector4)) != 0 ||
        memcmp(&actor->rotation, &playerStep.endRotation, sizeof(Vector4)) != 0) {
        return;
    }
    playerStepPoseAt(reached >= 1.0f ? 1.0f : reached, &position, &rotation);
    dx = position.x - playerStep.endPosition.x;
    dy = position.y - playerStep.endPosition.y;
    dz = position.z - playerStep.endPosition.z;
    place = zgs_console_sqrt(dx * dx + dy * dy + dz * dz);
    turn = fabsf(rotation.y - playerStep.endRotation.y);
    x3_step_pose_count(X3_STEP_POSE_PLAYER, ++playerStepChecks);
    if (fabsf(reached - 1.0f) > 1.0e-4f || place > 1.0e-3f || turn > 1.0e-4f) {
        x3_step_pose_mismatch(X3_STEP_POSE_PLAYER, 0, playerStep.logic, reached, place, turn);
    }
}

/* Per-frame update of the player actor: runs the handler of its movement mode, then syncs flags, footsteps and modes.
 */
void x3_playerFrameUpdate(RgDispModel *actor) {
    PlayerKindBlock *control;
    f32 zeroLevel;

    /* PORT: the move of this logic frame is not kept until the player step makes one. */
    playerStep.kept = 0;
    control = &actor->block.player;
    actor->stateBits &= ~0x2;
    x3_playerPadMoveVectorUpdate(actor);
    switch (control->mode) {
    case 0:
        if ((x3_gGameLoopRuntimeStorage.loopFlags & 0x800) != 0) {
            control->requestedMode = 0;
            break;
        }
        x3_playerIdleMotionUpdate(actor);
        x3_playerTargetActionUpdate(actor);
        x3_playerWalkModeUpdate(actor);
        x3_playerTrapAimUpdate(actor);
        x3_playerButtonLatchUpdate(actor);
        x3_playerFocusTargetUpdate(actor);
        break;
    case 1: x3_playerModeOneUpdate(actor); break;
    case 2: x3_playerModeTwoUpdate(actor); break;
    case 3:
    case 4:
    case 5:
        control->inputMagnitude = 0.0f;
        x3_playerModeEndWhenDone(actor);
        break;
    case 6:
        zeroLevel = 0.0f;
        control->mode = 0;
        control->previousMagnitude = zeroLevel;
        control->inputMagnitude = zeroLevel;
        break;
    }
    x3_playerMoveEdgeFlagsUpdate(actor);
    x3_scGroundEffectUpdate(actor);
    x3_esEngineSoundUpdate(actor);
    x3_playerMotionApply(actor);
    if ((actor->actor->collision->kind & ~0xFF) != 512) {
        return;
    }
    x3_XenoActorWrapRotation(actor->actor);
}

/* Reads the pad: builds the movement vector (stick or d-pad, rotated by the camera yaw) and its magnitude. */
void x3_playerPadMoveVectorUpdate(RgDispModel *actor) {
    PlayerKindBlock *control = &actor->block.player;
    Vector4 *moveVector = (Vector4 *)&control->moveVector;
    PadRecord *pad = x3_padGetPortData(0);
    s32 padHeld = pad->held;
    s32 stickX = pad->position[2];
    s32 stickY = pad->position[3];
    s32 leftX = pad->leftX;
    s32 leftY = pad->leftY;
    control->previousMagnitude = control->inputMagnitude;
    control->inputMagnitude = 0;
    Vu0SetOrigin(moveVector);
    if (!(actor->modelFlags & 0x400000)) {
        return;
    }
    if (x3_gGameLoopRuntimeStorage.loopFlags & 0x800) {
        return;
    }
    control->previousCameraYaw = control->cameraYaw;
    control->cameraYaw = x3_gGameLoopRuntimeStorage.camera->travel.rotation.y;
    if (control->previousMagnitude > 0.0f) {
        control->cameraYaw =
            control->previousCameraYaw + x3_MMathCalcRotNear(control->previousCameraYaw, control->cameraYaw) * 0.1f;
    }
    x3_MMathRotateMatrixY(&control->cameraMatrix, 0, control->cameraYaw);
    if (leftX | leftY) {
        moveVector->x = stickX * 0.0078125f;
        moveVector->z = stickY * 0.0078125f;
        x3_MMathApplyMatrix(moveVector, &control->cameraMatrix, moveVector);
        control->inputMagnitude = x3_MMathCalcLengthXZ(moveVector);
        if (control->inputMagnitude > 1.0f) {
            x3_MMathDivVectorS(moveVector, moveVector, control->inputMagnitude);
            control->inputMagnitude = 1.0f;
        }
        if (padHeld & 1) {
            if (control->inputMagnitude > 0.2842f) {
                control->inputMagnitude = 0.2842f;
            }
        }
        x3_MMathNormalizeVector2(moveVector, moveVector);
        /* destination.xyz = source.xyz * value: lqc2 $vf1 / mfc1 $8 / qmtc2 $8, $vf2 / vmulx.xyz $vf1, $vf1, $vf2x /
         * sqc2 $vf1 */
        Vu0SefScaleVectorXYZ(moveVector, moveVector, control->moveSpeed * control->inputMagnitude);
    }
    if (control->inputMagnitude <= 0.0f) {
        Vu0SetOrigin(moveVector);
        if (padHeld & 0x8000) {
            moveVector->x = -0.2842f;
        }
        if (padHeld & 0x2000) {
            moveVector->x = 0.2842f;
        }
        if (padHeld & 0x1000) {
            moveVector->z = -0.2842f;
        }
        if (padHeld & 0x4000) {
            moveVector->z = 0.2842f;
        }
        x3_MMathApplyMatrix(moveVector, &control->cameraMatrix, moveVector);
        control->inputMagnitude = x3_MMathCalcLengthXZ(moveVector);
        if (control->inputMagnitude > 0.2842f) {
            x3_MMathDivVectorS(moveVector, moveVector, control->inputMagnitude);
            control->inputMagnitude = 0.2842f;
        }
        x3_MMathNormalizeVector2(moveVector, moveVector);
        Vu0SefScaleVectorXYZ(moveVector, moveVector, control->moveSpeed * control->inputMagnitude);
    }
}

/* Idle motion: counts idle frames while live, after 300 frames requests the idle motion (mode 0xC), then clears it once
 * the model is done. */
void x3_playerIdleMotionUpdate(RgDispModel *actor) {
    PlayerKindBlock *playerControl;
    s32 frames;
    s32 belowLimit;

    playerControl = &actor->block.player;
    if (actor->modelFlags & 0x400000) {
        if (!(playerControl->inputMagnitude > 0.0f)) {
            frames = playerControl->turnFramesLeft + 1;
            belowLimit = frames < 0x12D;
            playerControl->turnFramesLeft = frames;
            if (frames == 0x12C) {
                playerControl->requestedMode = 0xC;
                return;
            }
            if ((belowLimit == 0) && (x3_XenoActorIsDone(actor->actor) != 0)) {
                playerControl->turnFramesLeft = 0;
                playerControl->requestedMode = 0;
            }
        } else {
            playerControl->turnFramesLeft = 0;
        }
    }
}

s32 x3_breakableShakeClassGet(RgDispModel *slot);
void x3_breakableCountdownStart(RgDispModel *slot, s32 value);

/* Target selection on the pad: buttons 4 and 8 step through the list of targets, button 0x80 starts the field action
 * (talk or examine) on the chosen target. */
void x3_playerTargetActionUpdate(RgDispModel *actor) {
    PadRecord *pad = x3_padGetPortData(0);
    u16 padHeld = pad->held;
    u16 padPressed = pad->pressed;
    PlayerKindBlock *control = &actor->block.player;
    InteractCandidate *cueEntry;
    s32 cueId;
    s32 talkKind;
    RgDispModel *talkTarget;
    XenoActor *linkedA;
    XenoActor *linkedB;

    if ((actor->modelFlags & 0x400000) == 0) {
        return;
    }
    if (padHeld & 2) {
        return;
    }
    if (padPressed & 0x20) {
        return;
    }
    if (padPressed & 0xC) {
        cueEntry = x3_interactTargetFind(control->talkEntry, (padPressed & 4) ? 1 : 2);
        cueId = cueEntry ? cueEntry->slotEventKind : 0;
        control->talkEntry = cueId;
        if (cueId) {
            x3_seVoiceStartDefault(14);
            return;
        }
    }
    if (!(padPressed & 0x80) || control->talkEntry == 0 || (control->talkEntry & 0x20000000)) {
        return;
    }
    cueEntry = x3_interactTargetFind(control->talkEntry, 0);
    if (cueEntry == 0) {
        return;
    }
    talkTarget = x3_RgDispModelFindByKey(cueEntry->slotEventKind & 0xFFFFFF);
    talkKind = 3;
    control->requestedMode = x3_breakableShakeClassGet(talkTarget);
    control->mode = (control->requestedMode == talkKind) ? 1 : 2;
    actor->actor->rotation.y = x3_MMathCalcDir((const Vector4 *)&actor->position, (const Vector4 *)&talkTarget->position);
    if (control->requestedMode == talkKind) {
        control->countdown = (actor->modelFlags & 0x100) ? 15 : 10;
        x3_playerVoicePlay(0);
    } else {
        control->countdown = 50;
        x3_playerVoicePlay(1);
    }
    x3_breakableCountdownStart(talkTarget, (s16)control->countdown);
    x3_playerActionEffectStart(actor, talkTarget);
    if (control->requestedMode == 4) {
        linkedA = control->linkedA;
        if (linkedA != 0) {
            linkedA->drawFlags &= ~4;
            if (control->characterId != 4 && control->characterId != 6) {
                x3_XenoActorSetMode(linkedA, 6);
            }
        }
        linkedB = control->linkedB;
        if (linkedB != 0) {
            linkedB->drawFlags &= ~4;
            if (control->characterId != 4 && control->characterId != 6) {
                x3_XenoActorSetMode(linkedB, 5);
            }
        }
    }
}

/* While live and pad bit 2 is held, runs playerProbeForwardPoint and copies its target point to the linked actor,
 * button 0x80 then starts the request trapCreate. */
void x3_playerTrapAimUpdate(RgDispModel *actor) {
    PlayerKindBlock *control;
    XenoActor *linked;
    XenoActor *aimActor;
    s32 itemCount;
    s32 activeSnapshot;
    s32 isLive;
    TrapRequest spawnRequest;
    u16 padPressed;
    u16 padHeld;

    control = &actor->block.player;
    linked = control->linkedNode;
    activeSnapshot = actor->modelFlags;
    isLive = activeSnapshot & 0x400000;
    padHeld = x3_padGetPortData(0)->held;
    padPressed = x3_padGetPortData(0)->pressed;
    linked->drawFlags |= 4;
    if (isLive == 0) {
        return;
    }
    if ((activeSnapshot & 0x100000) == 0) {
        return;
    }
    if (x3_gGameLoopRuntimeStorage.trapCount != 0) {
        return;
    }
    itemCount = x3_itemCountGet(0, 56);
    if (itemCount <= 0) {
        return;
    }
    if ((padHeld & 0x2) == 0) {
        return;
    }
    x3_playerProbeForwardPoint(actor);
    aimActor = control->linkedNode;
    aimActor->drawFlags &= ~4;
    QuadwordCopyT0(&aimActor->position, &control->targetPoint);
    if ((padPressed & 0x80) == 0) {
        return;
    }
    if (actor->modelFlags < 0) {
        x3_seVoiceStartDefault(3);
        return;
    }
    control->mode = 3;
    control->requestedMode = 7;
    QuadwordCopyT0(&spawnRequest.position, &control->targetPoint);
    spawnRequest.startDelay = 10;
    spawnRequest.groundId = actor->id;
    x3_trapCreate(&spawnRequest);
    if (!x3_cheat_no_item_consume()) {
        x3_itemCountSet(0, 56, itemCount - 1);
    }
}

/* Clears flag 0x10000000 every frame and sets it again when pad button 0x100 is pressed while the actor is idle. */
void x3_playerButtonLatchUpdate(RgDispModel *actor) {
    PlayerKindBlock *control = &actor->block.player;
    u16 pressed;
    u16 held;

    held = x3_padGetPortData(0)->held;
    pressed = x3_padGetPortData(0)->pressed;
    actor->modelFlags &= ~PLAYER_FLAG_CONFIRM_LATCH;
    if (actor->modelFlags & 0x400000) {
        if (control->inputMagnitude > 0.0f) {
            return;
        }
        if (x3_gGameLoopRuntimeStorage.loopFlags & 0x4008) {
            return;
        }
        if (held & 0xC) {
            return;
        }
        if (pressed & 0x20) {
            return;
        }
        if (pressed & 0x100) {
            actor->modelFlags |= PLAYER_FLAG_CONFIRM_LATCH;
        }
    }
}

f32 x3_srsAtan2(f32 x, f32 y);
s32 x3_actorSlideMove(Vector4 *out, XenoActor *actor, Vector4 *dir, SlideProbeHit *hit);
s32 x3_mapUnitFollowGround(RgDispModel *slot, f32 targetY);

/* Movement mode 0: sets requestedMode from inputMagnitude (1 below 0.5, 2 above) and turns the model toward moveVector.
 */
void x3_playerWalkModeUpdate(RgDispModel *actor) {
    PlayerKindBlock *control = &actor->block.player;
    XenoActor *model = actor->actor;
    AlignedVector4 probe;
    f32 angle;
    f32 turn;
    int trackStep;
    Vector4 startPos;
    Vector4 startRot;

    if ((u32)(control->mode - 1) < 2U) {
        control->inputMagnitude = 0.0f;
        Vu0SetOrigin(&control->moveVector);
        return;
    }

    trackStep = zstep_active() && !x3_StepDrawRun;
    if (trackStep) {
        startPos = model->position;
        startRot = model->rotation;
    }

    QuadwordCopyT0(&probe, &control->moveVector);
    if (!(actor->modelFlags & 0x80000)) {
        probe.w = control->moveSpeed;
        x3_floorKindMoveAlways((Vector4 *)&probe, (Vector4 *)&probe, model->collision);
        x3_actorSlideMove((Vector4 *)&probe, model, (Vector4 *)&probe, &control->probeBlock);
        angle = x3_UnduCheck(&model->position, (const Vector4 *)&probe, model->collision);
        x3_mapUnitFollowGround(actor, angle);
    }

    actor->modelFlags &= 0xFFFF7FFF;
    if (control->inputMagnitude <= 0.0f) {
        if (control->requestedMode != 0xC) {
            control->requestedMode = 0;
        }
    } else {
        if (control->inputMagnitude < 0.5f) {
            control->requestedMode = 1;
        } else {
            control->requestedMode = 2;
            actor->modelFlags |= 0x8000;
        }
        if (!(actor->modelFlags & 0x40000)) {
            angle = x3_srsAtan2(control->moveVector.x, control->moveVector.z);
            turn = x3_MMathCalcRotNear(model->rotation.y, angle);
            if (0.261799395f < turn) {
                turn = 0.261799395f;
            }
            if (turn < -0.261799395f) {
                turn = -0.261799395f;
            }
            model->rotation.y += turn;
        }
        x3_footstepCommand(0, -1, 0, 0);
    }
    if (actor->modelFlags & 0x40000) {
        control->requestedMode = 2;
    }
    if (trackStep) {
        playerStepRecord(model, &startPos, &startRot);
    }
}

/* Movement mode 1: ends when the model is done or, after input or button 0x80, when the countdown runs out. */
void x3_playerModeOneUpdate(RgDispModel *actor) {
    PlayerKindBlock *control = &actor->block.player;
    XenoActor *model;
    AlignedVector4 probe;
    u16 padPressed;
    s32 countdown;
    s32 done;
    f32 angle;
    int trackStep;
    Vector4 startPos;
    Vector4 startRot;

    padPressed = x3_padGetPortData(0)->pressed;
    model = actor->actor;
    trackStep = zstep_active() && !x3_StepDrawRun;
    if (trackStep) {
        startPos = model->position;
        startRot = model->rotation;
    }
    if (!(actor->modelFlags & 0x80000)) {
        Vu0SetOrigin(&probe);
        probe.w = control->moveSpeed;
        x3_floorKindMoveAlways((Vector4 *)&probe, (Vector4 *)&probe, model->collision);
        x3_actorSlideMove((Vector4 *)&probe, model, (Vector4 *)&probe, &control->probeBlock);
        angle = x3_UnduCheck(&model->position, (const Vector4 *)&probe, model->collision);
        x3_mapUnitFollowGround(actor, angle);
        model = actor->actor;
    }
    if (trackStep) {
        playerStepRecord(model, &startPos, &startRot);
    }

    countdown = control->countdown;
    countdown -= 1;
    control->countdown = countdown;
    done = 0;
    if (x3_XenoActorIsDone(model)) {
        done = 1;
    }
    if (control->inputMagnitude > 0.0f || (padPressed & 0x80) != 0) {
        countdown = control->countdown;
        if ((s16)countdown < 0) {
            done = 1;
        }
    }
    control->inputMagnitude = 0.0f;
    if (done) {
        control->mode = 0;
        control->requestedMode = 0;
    }
}

/* Movement mode 2: like mode 1, and on completion sets draw flag 4 of the two linked actors. */
void x3_playerModeTwoUpdate(RgDispModel *actor) {
    PlayerKindBlock *control = &actor->block.player;
    u16 padPressed;
    s32 countdown;
    s32 done;

    padPressed = x3_padGetPortData(0)->pressed;
    countdown = control->countdown;
    countdown -= 1;
    control->countdown = countdown;
    done = x3_XenoActorIsDone(actor->actor) != 0;
    if (control->inputMagnitude > 0.0f || (padPressed & 0x80) != 0) {
        if ((s16)control->countdown < 0) {
            done = 1;
        }
    }
    control->inputMagnitude = 0.0f;
    if (done) {
        control->mode = 0;
        control->requestedMode = 0;
        if (control->linkedA != 0) {
            control->linkedA->drawFlags |= 4;
        }
        if (control->linkedB != 0) {
            control->linkedB->drawFlags |= 4;
        }
    }
}

/* Clears the movement mode to 0 once the actor model reports done. */
void x3_playerModeEndWhenDone(RgDispModel *actor) {
    PlayerKindBlock *control = &actor->block.player;

    if (x3_XenoActorIsDone(actor->actor) != 0) {
        control->mode = 0;
        control->requestedMode = 0;
    }
}

/* Applies the requested movement mode when it differs from the applied one: sets channel value 12, enables the channel
 * and checks the mode. */
void x3_playerMotionApply(RgDispModel *actor) {
    PlayerKindBlock *control = &actor->block.player;
    XenoActor *model;
    u16 requested;

    model = actor->actor;
    requested = control->requestedMode;
    if (control->appliedMode != control->requestedMode) {
        control->appliedMode = requested;
        x3_XenoActorSetBlendFrames(model, 12.0f);
        x3_XenoActorRequestLocalBlend(model);
        x3_XenoActorCheckMode(model, control->requestedMode);
    }
}

s32 x3_xrgObjectHasHumanSkeleton(XenoActor *self);
void x3_XenoActorSetFocusTarget(XenoActor *actor, Vector4 *focusPoint);

/* Sets the focus target of the actor model: the nearest target's translation (matrix 29 for kind 0x1E parts, else
 * matrix 1 with y times 1.7), offset by its position. */
void x3_playerFocusTargetUpdate(RgDispModel *actor) {
    AlignedVector4 focusPoint;
    RgDispModel *focusCandidate;
    Matrix4 *matrices;
    XenoActor *targetModel;

    if (!(actor->modelFlags & 0x400000)) {
        return;
    }
    if (actor->modelFlags & 0x100) {
        return;
    }
    focusCandidate = x3_playerFindNearestTarget(actor);
    if (focusCandidate == 0) {
        return;
    }
    if (focusCandidate->actor == 0) {
        return;
    }
    /* B58: an actor without a model has no matrices. The original read its matrix through the null pointer. */
    if (focusCandidate->actor->pGlobalMat == 0) {
        X3_ORIGINAL_DEFECT(B58, "the player looks at a person without a model");
        return;
    }
    if (x3_xrgObjectHasHumanSkeleton(focusCandidate->actor)) {
        targetModel = focusCandidate->actor;
        matrices = &((Matrix4 *)targetModel->pGlobalMat)[29];
        /* the translation row (matrix word 0x30) with w = 1: lqc2 $vf1, 0x30(matrix) / vmove.w $vf1, $vf0 /
         * sqc2 $vf1, 0(destination) */
        zgs_vec_store(&focusPoint, zgs_vec_with_w(zgs_vec_row(*matrices, 3), 1.0f));
        Vu0AddVectorXYZ(&focusPoint, &focusPoint, &targetModel->position);
        x3_XenoActorSetFocusTarget(actor->actor, (Vector4 *)&focusPoint);
    } else {
        matrices = &((Matrix4 *)focusCandidate->actor->pGlobalMat)[1];
        zgs_vec_store(&focusPoint, zgs_vec_with_w(zgs_vec_row(*matrices, 3), 1.0f));
        focusPoint.y *= 1.7f;
        Vu0AddVectorXYZ(&focusPoint, &focusPoint, &focusCandidate->actor->position);
        x3_XenoActorSetFocusTarget(actor->actor, (Vector4 *)&focusPoint);
    }
}

s32 x3_mapSoundAreaProbe(Vector4 *position, f32 *outDistance);

/* Debug overlay: prints the focused actor's position, rotation angle, attribute word and the MV and SEID values. The
 * strings are the original's, with the font control codes at the start. */
void x3_pointObjectOverlayDraw(RgDispModel *pointObject) {
    char text[0x40];
    f32 probeDistance;
    TerminalKindBlock *focusState;
    Vector4 *position;
    f32 angle;
    s32 displayedValue; /* the angle in degrees, then the SE id */

    focusState = &pointObject->block.terminal;
    position = &pointObject->actor->position;
    sprintf(text, "\022\010\010X:%.2f Y:%.2f Z:%.2f", position->x, position->y, position->z);
    x3_xglFontDebugPrintf(8, 0x80, text);
    angle = pointObject->actor->rotation.y;
    displayedValue = (s32)(angle * 57.29578f) % 360;
    if (displayedValue < 0) {
        displayedValue += 360;
    }
    sprintf(text, "\022\010\010R:%.2f(%d)", angle, displayedValue);
    x3_xglFontDebugPrintf(8, 0x88, text);
    sprintf(text, "\022\010\010ATTR:%08X", pointObject->actor->collision->kind);
    x3_xglFontDebugPrintf(8, 0x90, text);
    displayedValue = x3_mapSoundAreaProbe((Vector4 *)&pointObject->position, &probeDistance);
    sprintf(text, "\022\010\010MV:%.2f SEID:%2d", focusState->rate, displayedValue);
    x3_xglFontDebugPrintf(8, 0x98, text);
}

RgDispModel *x3_RgDispModelAlloc(s32 key);
XenoActor *x3_XenoActorAlloc(void);
void x3_mapUnitRelease(RgDispModel *slot);
s32 x3_actorModelLoad(XenoActor *model, s32 value);
void x3_terminalUpdate(RgDispModel *owner);
void x3_pickupBindGround(RgDispModel *actor, s32 id);

typedef struct PointIdTable {
    s32 ids[4];
} PointIdTable;

const PointIdTable x3_gSavePointModelIds = {
    {0x02040189, 0x0204018A, 0x0204018B, 0x0204018C},
};

/* Creates the point object of a request (save point family, unit kind 0x8000) and gives it a model sized by the game
 * scale, 0 when it cannot. */
int x3_servicePointCreate(PointRequest *pointRequest) {
    PointIdTable idTable = x3_gSavePointModelIds;
    RgDispModel *pointObject;
    RgDispModel *playerActor;
    TerminalKindBlock *focusState;
    XenoActor *model;
    f32 halfExtent;

    if ((u32)pointRequest->index >= 4) {
        return 0;
    }
    pointObject = x3_RgDispModelAlloc(pointRequest->id);
    if (pointObject == 0) {
        return 0;
    }
    focusState = &pointObject->block.terminal;
    playerActor = x3_RgDispModelFindByKey(0);
    if (playerActor != 0 && (playerActor->modelFlags & 0x100)) {
        pointObject->modelFlags |= 0x100;
    }
    pointObject->lookupKey = pointRequest->id;
    focusState->row = pointRequest->index;
    focusState->voiceArgument = pointRequest->argument;
    pointObject->halfScale0 = x3_gGameLoopRuntimeStorage.scale16C * 0.5f;
    pointObject->spawnKind = 0x8000;
    pointObject->update = x3_terminalUpdate;
    focusState->modelKey = idTable.ids[pointRequest->index];
    focusState->waitFrames = 75;
    focusState->scale = x3_gGameLoopRuntimeStorage.scale16C;
    focusState->rate = 0.10471975f;
    focusState->flags = 0;
    focusState->spawnCountdown = 0;
    model = x3_XenoActorAlloc();
    pointObject->actor = model;
    if (model == 0) {
        x3_mapUnitRelease(pointObject);
        return 0;
    }
    model->drawFlags |= 0x24000;
    zgs_vec_store(&model->extents, zgs_vec_origin());
    model->shape = 0;
    halfExtent = focusState->scale * 0.5f;
    model->extents.w = halfExtent;
    model->extents.y = halfExtent;
    model->extents.x = halfExtent;
    zgs_vec_store(&model->position, zgs_vec_origin());
    zgs_vec_store(&model->rotation, zgs_vec_origin());
    /* the scale (s, s, s, 1): mfc1 $8, value / qmtc2 $8, $vf1 / vaddx.xyz $vf2, $vf0, $vf1x / vmove.w $vf2, $vf0 /
     * sqc2 $vf2, 0(destination) */
    MapUnitSetUniform(&model->scale, focusState->scale);
    x3_actorModelLoad(model, focusState->modelKey);
    x3_pickupBindGround(pointObject, -1);
    return 1;
}
