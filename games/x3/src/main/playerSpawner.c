#include "common.h"
#include "shared.h"
#include "vu0_macro.h"
#include "quadword.h"
#include "engine/zgs_vec.h"
#include "x3_sb_ref.h"
#include "main/undulate.h"
#include "main/xenoActor.h"
#include "main/gameLoop.h"
#include "main/gameLoopRuntime.h"
#include "main/rg_dispmodel.h"
#include "main/fieldAiSlots.h"
#include "main/mapUnitKinds.h"
#include "main/stageState.h"
#include "main/m_math.h"
#include "main/poolBlock.h"
#include "main/xc_decode.h"
#include "main/battle_stats.h"
#include "main/characterResourceTable.h"
#include "main/sefEffectRuntime.h"
#include "x3_original_defect.h"
#include "x3_cheats.h"

/* The player (kind 1), a person (kind 2) and a breakable object (kind 0x40) are map units of the table
 * (rg_dispmodel.h). Their blocks are members of RgDispModel.block (mapUnitKinds.h) and the unit's actor is
 * RgDispModel.actor. The collision object, the shape and the draw flags are members of the actor. */

extern unsigned char x3_gCharacterFaceTable[];

s32 x3_resourceKeyReplace(s32 value);
s32 x3_motionPackKeyFieldGet(s32 value);

void x3_personRelease(RgDispModel *owner);
void x3_personUpdate(RgDispModel *owner);
void x3_personBindGround(RgDispModel *owner, s32 groundId);
void x3_slotRecordOpen(s32 handle, s32 a, s32 b, s32 c);
void x3_slotRecordFlushNoop(void);
void x3_slotRecordOpenAt(s32 stream, s32 a, s32 b, s32 c);
void x3_slotApplyPendingFlags(s32 stream);
XenoActor *x3_XenoActorAlloc(void);
RgDispModel *x3_RgDispModelAlloc(s32 key);
s32 x3_actorModelLoad(XenoActor *model, s32 value);
s32 x3_actorModelSectionELoad(XenoActor *model, s32 value, s32 flag);
void x3_mapUnitRelease(RgDispModel *owner);
s32 x3_XenoActorRebuildBuffers(XenoActor *model);
void x3_XenoActorSetBlendFrames(XenoActor *model, f32 value);
void x3_XenoActorSetMode(XenoActor *model, s32 mode);
void x3_XenoActorSetFaceBlendFrames(XenoActor *model, f32 value);
void x3_XenoActorRequestLocalBlendB(XenoActor *model);
void x3_XenoActorSetFaceMode(XenoActor *model, s32 value);
void x3_sefEffectHandleRelease(struct SefEffectObject *effectObject);
void x3_slotSetValueSelector(s32 value, s32 which);

/* Creates a person or an object that moves like one (kind 2, no emitter is made): from the model key (argument 3 of
 * setNumber, E.S. keys 0x02060000 and 0x02070000 are large) it builds the unit with a 0.25 x 1.5 cylinder actor (4.5
 * x 8.0 for an E.S.), loads the model and a second resource, binds it to the ground (class 2) and gives it a character
 * slot. */
s32 x3_personCreate(ModelSlotRequest *spawnParams) {
    GameStateBlock *stateBlock;
    RgDispModel *spawnActor;
    XenoActor *actorModel;
    PersonKindBlock *spawnState;
    s32 valueTypeKey;
    stateBlock = x3_stateBlockGet();
    /* the two flag words were one 64-bit word on the console: 0x0400000001000000 */
    if ((x3_gGameLoopRuntimeStorage.loopFlags & 0x01000000) || (x3_gGameLoopRuntimeStorage.subFlags & 0x04000000)) {
        spawnParams->value = x3_resourceKeyReplace(spawnParams->value);
    }
    spawnActor = x3_RgDispModelAlloc(spawnParams->key);
    if (spawnActor == 0) {
        return 0;
    }
    spawnActor->modelFlags |= 0x10000;
    valueTypeKey = spawnParams->value & 0x7FFF0000;
    if (valueTypeKey == 0x02060000 || valueTypeKey == 0x02070000) {
        spawnActor->modelFlags |= 0x100;
    } else {
        spawnActor->modelFlags |= 0x80;
    }
    spawnState = &spawnActor->block.person;
    spawnActor->spawnKind = 2;
    spawnActor->lookupKey = spawnParams->key;
    spawnState->modelKey = spawnParams->value;
    spawnActor->update = x3_personUpdate;
    spawnActor->release = x3_personRelease;
    spawnActor->effectHandle = 0;
    spawnState->motionKey = x3_motionPackKeyFieldGet(spawnParams->value);
    actorModel = x3_XenoActorAlloc();
    spawnActor->actor = actorModel;
    if (actorModel == 0) {
        x3_mapUnitRelease(spawnActor);
        return 0;
    }
    actorModel->drawFlags |= 0x20008;
    if (!(x3_gGameLoopRuntimeStorage.displayFlags & 0x10)) {
        actorModel->drawFlags |= 0x4000;
    }
    if (stateBlock->committedRecord.sceneKind != 3) {
        actorModel->resetFlags |= 0x8000;
    }
    actorModel->shadowKind = 3;
    actorModel->shadowStrength = stateBlock->shadowStrength;
    actorModel->unmodeled_12c = 1.0f;
    actorModel->unmodeled_0f8 = 0;
    /* the extents start as the coprocessor's zero vector (sqc2 $vf0: 0, 0, 0, 1) */
    zgs_vec_store(&actorModel->extents, zgs_vec_origin());
    actorModel->shape = 0;
    actorModel->extents.x = actorModel->extents.w = (spawnActor->modelFlags & 0x100) ? 4.5f : 0.25f;
    actorModel->extents.y = (spawnActor->modelFlags & 0x100) ? 8.0f : 1.5f;
    zgs_vec_store(&actorModel->position, zgs_vec_origin());
    zgs_vec_store(&actorModel->rotation, zgs_vec_origin());
    /* the scale (1, 1, 1, 1): vmaxw.xyzw $vf1, $vf0, $vf0w / sqc2 $vf1, 0(destination) */
    MapUnitSetOne(&actorModel->scale);
    x3_actorModelLoad(actorModel, spawnState->modelKey);
    x3_actorModelSectionELoad(actorModel, spawnState->motionKey, 0);
    actorModel->rsrcNamed[9] = x3_gCharacterFaceTable;
    x3_XenoActorRebuildBuffers(actorModel);
    x3_XenoActorSetBlendFrames(actorModel, 12.0f);
    x3_XenoActorSetMode(actorModel, 0);
    x3_XenoActorSetFaceBlendFrames(actorModel, 12.0f);
    x3_XenoActorRequestLocalBlendB(actorModel);
    x3_XenoActorSetFaceMode(actorModel, 0);
    x3_personBindGround(spawnActor, -1);
    spawnActor->modelId = x3_slotBindingClaimFirst(actorModel);
    x3_slotRecordOpen(spawnActor->modelId, 0, 0, 1);
    x3_slotRecordFlushNoop();
    x3_slotRecordOpenAt(spawnActor->modelId, 0, 7, 40);
    x3_slotRecordFlushNoop();
    x3_slotSetValueSelector(spawnActor->modelId, 0);
    x3_slotApplyPendingFlags(spawnActor->modelId);
    return 1;
}

/* Ground binder of kind 2 (people, bits 0x2112, class 2): resets the collision object of the actor, binds the ground
 * mesh and saves the radius, the second argument is the keep id. */
void x3_personBindGround(RgDispModel *spawnActor, s32 groundId) {
    f32 startScale;
    MapRecordGroup *groundMesh;
    XenoActor *emitterModel;

    spawnActor->id = groundId;
    emitterModel = spawnActor->actor;
    if (emitterModel != 0) {
        x3_mapCollisionObjectInit(emitterModel->collision);
        emitterModel->collision->bits = 0x2112;
        emitterModel->collision->wallClass = 2;
        groundMesh = x3_mapRecordGroupFind(0x100, spawnActor->id);
        startScale = emitterModel->extents.x;
        emitterModel->collision->radius = startScale;
        emitterModel->collision->block = groundMesh;
    }
}

/* Release handler of a person (kind 2): frees the sef effect handle held by the unit. */
void x3_personRelease(RgDispModel *spawnActor) {
    PersonKindBlock *person = &spawnActor->block.person;

    if (person->stunEffect != 0) {
        x3_sefEffectHandleRelease(person->stunEffect);
        person->stunEffect = 0;
    }
}

f32 x3_slotGetScale(s32 handle);
s32 x3_mapUnitFollowGround(RgDispModel *owner, f32 scale);
void x3_sefHandleSetPosition(struct SefEffectObject *effect, const void *position);
void x3_slotClearResetPath(s32 handle);
void x3_mapUnitStateEdgeUpdate(RgDispModel *owner);
void x3_scGroundEffectUpdate(RgDispModel *owner);

/* Update handler of a person (kind 2): follows the ground, runs the stun of a trap (flag 0x2000), releases the effect
 * when its timer expires and updates the edge flags and the sound cues. */
void x3_personUpdate(RgDispModel *spawnActor) {
    PersonKindBlock *person = &spawnActor->block.person;
    f32 slotScale;

    slotScale = x3_slotGetScale(spawnActor->modelId);
    x3_mapUnitFollowGround(spawnActor, slotScale);
    if (spawnActor->modelFlags & 0x2000) {
        x3_sefHandleSetPosition(person->stunEffect, &spawnActor->position);
        person->stunCountdown -= 1;
        if (person->stunCountdown <= 0) {
            struct SefEffectObject *stunEffect = person->stunEffect;
            spawnActor->modelFlags &= ~0x2000;
            if (stunEffect != 0) {
                x3_sefEffectHandleRelease(stunEffect);
                person->stunEffect = 0;
            }
            x3_slotClearResetPath(spawnActor->modelId);
        }
    }
    x3_mapUnitStateEdgeUpdate(spawnActor);
    x3_scGroundEffectUpdate(spawnActor);
}

/* The output of actorExtentShapeFromName (ActorExtentShape of src/main/mapUnitTables.c): 32-bit words only. */
typedef struct SpawnDecodeOut {
    s32 modelKind;
    s32 unmodeled_04[3];
    Vector4 extents;
    s32 shakeClass;
    s32 breakEffect;
    s32 breakVoice;
    s32 keepsSlotFlags;
} SpawnDecodeOut;

s32 x3_actorExtentShapeFromName(SpawnDecodeOut *shape, char *name);
void x3_breakableObjectBindGround(RgDispModel *owner, s32 groundId);
void x3_breakableObjectUpdate(RgDispModel *owner);

/* Creates a breakable object with its own model (kind 0x40) from a model key: decodes a null name (a 1 x 1 x 1 box with
 * the default break values), loads the model, binds it to the ground (class 3, one probe on the spot) and registers it
 * in the stream binding table. */
int x3_breakableObjectCreate(ModelSlotRequest *spawnParams) {
    SpawnDecodeOut decodedRecord;
    RgDispModel *spawnActor = x3_RgDispModelAlloc(spawnParams->key);
    XenoActor *actorModel;
    BreakableObjectKindBlock *spawnState;
    if (spawnActor == 0) {
        return 0;
    }
    spawnState = &spawnActor->block.breakableObject;
    spawnActor->spawnKind = 0x40;
    spawnActor->lookupKey = spawnParams->key;
    spawnActor->update = x3_breakableObjectUpdate;
    spawnState->modelKey = spawnParams->value;
    spawnState->motionKey = 0;
    x3_actorExtentShapeFromName(&decodedRecord, 0);
    spawnState->shakeClass = decodedRecord.shakeClass;
    spawnState->breakEffect = decodedRecord.breakEffect;
    spawnState->breakVoice = decodedRecord.breakVoice;
    actorModel = x3_XenoActorAlloc();
    spawnActor->actor = actorModel;
    if (actorModel == 0) {
        x3_mapUnitRelease(spawnActor);
        return 0;
    }
    actorModel->drawFlags |= 8;
    if (x3_stateBlockGet()->committedRecord.sceneKind != 3) {
        actorModel->resetFlags |= 0x8000;
    }
    zgs_vec_store(&actorModel->extents, zgs_vec_origin());
    actorModel->shape = decodedRecord.modelKind;
    QuadwordCopyT0(&actorModel->extents, &decodedRecord.extents);
    zgs_vec_store(&actorModel->position, zgs_vec_origin());
    zgs_vec_store(&actorModel->rotation, zgs_vec_origin());
    MapUnitSetOne(&actorModel->scale);
    x3_actorModelLoad(actorModel, spawnState->modelKey);
    x3_actorModelSectionELoad(actorModel, spawnState->motionKey, 0);
    x3_XenoActorRebuildBuffers(actorModel);
    x3_XenoActorSetBlendFrames(actorModel, 12.0f);
    x3_XenoActorSetMode(actorModel, 0);
    x3_breakableObjectBindGround(spawnActor, -1);
    spawnActor->modelId = x3_slotBindingClaimFirst(actorModel);
    x3_slotSetValueSelector(spawnActor->modelId, 0);
    return 1;
}

extern f32 x3_gEmitterStartDelta[4];

/* Ground binder of kind 0x40 (breakable objects, bits 0, class 3): resets the collision object and probes once on the
 * spot. */
void x3_breakableObjectBindGround(RgDispModel *spawnActor, s32 groundId) {
    Vector4 probePosition;
    f32 startScale;
    MapRecordGroup *groundMesh;
    XenoActor *emitterModel;

    spawnActor->id = groundId;
    emitterModel = spawnActor->actor;
    if (emitterModel != 0) {
        x3_mapCollisionObjectInit(emitterModel->collision);
        emitterModel->collision->wallClass = 3;
        emitterModel->collision->bits = 0;
        groundMesh = x3_mapRecordGroupFind(0x100, spawnActor->id);
        startScale = emitterModel->extents.w;
        emitterModel->collision->block = groundMesh;
        emitterModel->collision->radius = startScale;
        x3_UnduCheck(&probePosition, (const Vector4 *)x3_gEmitterStartDelta, emitterModel->collision);
    }
}

f32 x3_standingHeightGet(XenoActor *emitter);
void x3_mapUnitSetPosition(RgDispModel *owner, AlignedVector4 *position);
s32 x3_sbEventMessagePost(s32 a, s32 b, s32 c);
s32 x3_breakableShakeClassGet(RgDispModel *owner);
void x3_breakableVibrationSet(s32 kind);
void x3_breakableDebrisStart(RgDispModel *owner, s32 handle);
void x3_seVoiceStartDefault(unsigned int handle);

/* Update handler of a breakable object (kind 0x40): follows the ground and runs the break countdown, at 0 it posts
 * event 0, throws the debris, plays the voice, wakes the unit hidden inside and releases the object. */
void x3_breakableObjectUpdate(RgDispModel *spawnActor) {
    BreakableObjectKindBlock *effectSlot = &spawnActor->block.breakableObject;
    XenoActor *emitterModel = spawnActor->actor;
    f32 slotScale;
    s32 actorFlags;
    s32 vibrationMode;
    s32 slotKindValue;

    if (spawnActor->ownerModel != 0) {
        return;
    }
    slotScale = x3_standingHeightGet(emitterModel);
    if (x3_mapUnitFollowGround(spawnActor, slotScale) != 0) {
        x3_mapUnitSetPosition(spawnActor, &emitterModel->position);
    }
    actorFlags = spawnActor->modelFlags;
    if ((actorFlags & 0x20) == 0) {
        return;
    }
    effectSlot->countdown -= 1;
    if (effectSlot->countdown > 0) {
        return;
    }
    if ((actorFlags & 0x800) == 0) {
        x3_sbEventMessagePost(0, spawnActor->lookupKey, 0);
        actorFlags = spawnActor->modelFlags;
    }
    if (actorFlags & 0x800000) {
        spawnActor->modelFlags = actorFlags & ~0x20;
        if ((spawnActor->stateBits & 1) == 0) {
            slotKindValue = x3_breakableShakeClassGet(spawnActor);
            vibrationMode = (slotKindValue == 3) ? 1 : 2;
            x3_breakableVibrationSet(vibrationMode);
        }
    } else {
        s32 breakEffect = effectSlot->breakEffect;
        spawnActor->modelFlags = actorFlags & ~0x200000;
        if (breakEffect != 0) {
            x3_breakableDebrisStart(spawnActor, breakEffect);
        }
        if (effectSlot->breakVoice != 0) {
            x3_seVoiceStartDefault(effectSlot->breakVoice);
        }
        if ((spawnActor->stateBits & 1) == 0) {
            slotKindValue = x3_breakableShakeClassGet(spawnActor);
            vibrationMode = (slotKindValue == 3) ? 1 : 2;
            x3_breakableVibrationSet(vibrationMode);
        }
        x3_mapUnitRelease(spawnActor);
    }
}

void x3_playerHeldModelsAttach(RgDispModel *owner);
void x3_playerBindGround(RgDispModel *owner, s32 groundId);
void x3_playerFrameUpdate(RgDispModel *owner);
void x3_playerRelease(RgDispModel *owner);
XenoActor *x3_trapAimMarkerCreate(void);
s32 x3_characterInfoHasFlag800(s32 kind);

/* Creates the player unit (kind 1, key 0): flags 0x410000 (control, follows the ground), update handler
 * playerFrameUpdate, release handler playerRelease, a cylinder actor of 0.64 x 1.5 (4.5 x 8.0 for an E.S.), the model
 * from the character bank of the leader, ground binding with class 1, the cast id and resource word in the kind block,
 * the held models, and the aim marker of a trap. */
RgDispModel *x3_playerSlotCreate(void) {
    GameStateBlock *stateBlock = x3_stateBlockGet();
    RgDispModel *spawnActor = x3_RgDispModelAlloc(0);
    XenoActor *actorModel;
    CharacterResourceEntry *gameOverEntry;
    PlayerKindBlock *spawnState;
    if (spawnActor == 0) {
        return 0;
    }
    spawnActor->modelFlags |= 0x410000;
    if (x3_characterInfoHasFlag800(x3_gGameLoopRuntimeStorage.cursorEntryId)) {
        spawnActor->modelFlags |= 0x100;
    }
    if (x3_gGameLoopRuntimeStorage.loopFlags & 0x20) {
        spawnActor->modelFlags |= 0x100000;
    }
    spawnActor->spawnKind = 1;
    spawnActor->update = x3_playerFrameUpdate;
    spawnActor->release = x3_playerRelease;
    spawnActor->effectHandle = 0;
    actorModel = x3_XenoActorAlloc();
    spawnActor->actor = actorModel;
    if (actorModel == 0) {
        x3_mapUnitRelease(spawnActor);
        return 0;
    }
    actorModel->drawFlags |= 8;
    actorModel->resetFlags |= 0x8000;
    actorModel->shadowKind = 1;
    actorModel->shadowStrength = stateBlock->shadowStrength;
    actorModel->unmodeled_12c = 1.0f;
    actorModel->unmodeled_0f8 = 0;
    zgs_vec_store(&actorModel->extents, zgs_vec_origin());
    actorModel->shape = 0;
    actorModel->extents.x = actorModel->extents.w = (spawnActor->modelFlags & 0x100) ? 4.5f : 0.64f;
    actorModel->extents.y = (spawnActor->modelFlags & 0x100) ? 8.0f : 1.5f;
    zgs_vec_store(&actorModel->position, zgs_vec_origin());
    zgs_vec_store(&actorModel->rotation, zgs_vec_origin());
    MapUnitSetOne(&actorModel->scale);
    if (x3_gGameLoopRuntimeStorage.loopFlags & 1) {
        spawnActor->modelFlags = (spawnActor->modelFlags | 8) & 0xFFBEFFFF;
        return spawnActor;
    }
    x3_actorModelLoad(actorModel, x3_gGameLoopRuntimeStorage.rosterSlot + 0xCF010100);
    x3_actorModelSectionELoad(actorModel, 0xCF010300, 1);
    spawnState = &spawnActor->block.player;
    actorModel->rsrcNamed[9] = x3_gCharacterFaceTable;
    x3_XenoActorRebuildBuffers(actorModel);
    x3_XenoActorSetBlendFrames(actorModel, 12.0f);
    x3_XenoActorSetMode(actorModel, 0);
    x3_XenoActorSetFaceBlendFrames(actorModel, 12.0f);
    x3_XenoActorRequestLocalBlendB(actorModel);
    x3_XenoActorSetFaceMode(actorModel, 0);
    x3_playerBindGround(spawnActor, -1);
    spawnState->characterId = x3_gGameLoopRuntimeStorage.cursorEntryId;
    gameOverEntry = x3_characterResourceGet(x3_gGameLoopRuntimeStorage.cursorEntryId);
    spawnState->mode = 0;
    spawnState->moveSpeed = x3_gGameLoopRuntimeStorage.scale16C * 0.16666667f;
    if (gameOverEntry == 0) {
        /* B24: no character is chosen for the field (a place entered directly whose scripts set none), the original
         * read the model key through the null entry. */
        X3_ORIGINAL_DEFECT(B24, "playerSlotCreate: no character is chosen for the field");
        spawnState->resourceWord = 0;
    } else {
        spawnState->resourceWord = gameOverEntry->modelKey;
    }
    x3_playerHeldModelsAttach(spawnActor);
    spawnState->linkedNode = x3_trapAimMarkerCreate();
    return spawnActor;
}

/* Ground binder of kind 1 (the player, bits 0x2132, class 1). */
void x3_playerBindGround(RgDispModel *spawnActor, s32 groundId) {
    f32 startScale;
    MapRecordGroup *groundMesh;
    XenoActor *emitterModel;

    spawnActor->id = groundId;
    emitterModel = spawnActor->actor;
    if (emitterModel != 0) {
        x3_mapCollisionObjectInit(emitterModel->collision);
        emitterModel->collision->bits = 0x2132;
        emitterModel->collision->wallClass = 1;
        groundMesh = x3_mapRecordGroupFind(0x100, spawnActor->id);
        startScale = emitterModel->extents.x;
        emitterModel->collision->radius = startScale;
        emitterModel->collision->block = groundMesh;
    }
}

void x3_warningOffFramesSet(s32 count);
void x3_XenoActorRelease(XenoActor *actor);
void x3_XenoActorSetSolverPasses(XenoActor *node, s32 value);

/* Rebuilds the player unit in place when the leader of the party changes: releases the held models and the effect,
 * reloads the model of the new leader, updates the E.S. flag and, when the size changed, the game scale and the
 * cylinder, then binds the ground again and attaches the new held models. */
s32 x3_playerRebuild(RgDispModel *spawnActor) {
    PlayerKindBlock *spawnState = &spawnActor->block.player;
    XenoActor *actorModel = spawnActor->actor;
    s32 typeId = x3_gGameLoopRuntimeStorage.cursorEntryId;
    s32 payloadKeyOffset = x3_gGameLoopRuntimeStorage.rosterSlot;
    s32 oldFlags = spawnActor->modelFlags;
    CharacterResourceEntry *gameOverEntry;
    f32 zeroFloat;
    x3_warningEffectRelease(); /* the release takes no argument: the original passed the unit that its callee ignored */
    x3_warningOffFramesSet(3);
    if (spawnState->linkedA != 0) {
        x3_XenoActorRelease(spawnState->linkedA);
        spawnState->linkedA = 0;
    }
    if (spawnState->linkedB != 0) {
        x3_XenoActorRelease(spawnState->linkedB);
        spawnState->linkedB = 0;
    }
    if (spawnState->effectObject != 0) {
        x3_sefEffectHandleRelease(spawnState->effectObject);
        spawnState->effectObject = 0;
    }
    if (x3_characterInfoHasFlag800(typeId)) {
        spawnActor->modelFlags |= 0x100;
    } else {
        spawnActor->modelFlags &= ~0x100;
    }
    spawnState->characterId = typeId;
    gameOverEntry = x3_characterResourceGet(typeId);
    if (gameOverEntry == 0) {
        /* B24: the original read the model key through the null entry. */
        X3_ORIGINAL_DEFECT(B24, "playerRebuild: the leader of the party names no character");
        return 0;
    }
    spawnState->mode = 0;
    spawnState->appliedMode = 0;
    spawnState->requestedMode = 0;
    spawnState->resourceWord = gameOverEntry->modelKey;
    zeroFloat = 0.0f;
    spawnState->previousMagnitude = zeroFloat;
    spawnState->inputMagnitude = zeroFloat;
    if (((spawnActor->modelFlags ^ oldFlags) & 0x100)) {
        if (x3_characterInfoHasFlag800(typeId)) {
            x3_gGameLoopRuntimeStorage.scale16C = 5.0f;
            actorModel->extents.x = 4.5f;
            actorModel->extents.y = 8.0f;
        } else {
            x3_gGameLoopRuntimeStorage.scale16C = 1.0f;
            actorModel->extents.x = 0.64f;
            actorModel->extents.y = 1.5f;
        }
        spawnState->moveSpeed = x3_gGameLoopRuntimeStorage.scale16C * 0.16666667f;
    }
    x3_actorModelLoad(actorModel, payloadKeyOffset + 0xCF010100);
    x3_actorModelSectionELoad(actorModel, 0xCF010300, 1);
    actorModel->rsrcNamed[9] = x3_gCharacterFaceTable;
    x3_XenoActorRebuildBuffers(actorModel);
    x3_XenoActorSetBlendFrames(actorModel, 12.0f);
    x3_XenoActorSetMode(actorModel, 0);
    x3_XenoActorSetFaceBlendFrames(actorModel, 1.0f);
    x3_XenoActorRequestLocalBlendB(actorModel);
    x3_XenoActorSetFaceMode(actorModel, 0);
    x3_XenoActorSetSolverPasses(actorModel, 0x1e);
    actorModel->visibility[0] &= ~4;
    x3_playerBindGround(spawnActor, spawnActor->id);
    x3_playerHeldModelsAttach(spawnActor);
    if (spawnState->linkedNode != 0) {
        /* the scale (s, s, s, 1): mfc1 $8, value / qmtc2 $8, $vf1 / vaddx.xyz $vf2, $vf0, $vf1x / vmove.w $vf2, $vf0 /
         * sqc2 $vf2, 0(destination) */
        MapUnitSetUniform(&spawnState->linkedNode->scale, x3_gGameLoopRuntimeStorage.scale16C);
    }
    return 0;
}

BattleStats *x3_battleEntrySlot(s32 key);
XenoActor *x3_heldModelAttach(XenoActor *owner, s32 key, s32 jointId, s32 mode);

/* Attaches the held models of the character: for cast ids below 13 two child actors on joints 0 and 1 of the skeleton,
 * for cast id 5 a single child on joint 3, the resource keys come from the record of the character. */
void x3_playerHeldModelsAttach(RgDispModel *spawnActor) {
    PlayerKindBlock *emitterSlot = &spawnActor->block.player;
    XenoActor *emitterModel = spawnActor->actor;
    BattleStats *slotCurve;

    slotCurve = x3_battleEntrySlot(emitterSlot->characterId);
    if (emitterSlot->characterId < 13) {
        if (emitterSlot->characterId == 5) {
            emitterSlot->linkedB = x3_heldModelAttach(emitterModel, slotCurve->weapons[1], 3, 5);
        } else {
            emitterSlot->linkedA = x3_heldModelAttach(emitterModel, slotCurve->weapons[0], 0, emitterSlot->characterId);
            emitterSlot->linkedB = x3_heldModelAttach(emitterModel, slotCurve->weapons[1], 1, emitterSlot->characterId);
        }
    }
}

void *x3_weaponModelKeyAt(s32 slotNumber);
s32 x3_XenoActorAttachChildToJoint(XenoActor *actor, XenoActor *child, s32 jointId);

/* Creates a held model from a resource key, locates its payload table and attaches it to a joint of the parent. */
XenoActor *x3_heldModelAttach(XenoActor *parentModel, s32 resourceKey, s32 jointId, s32 mode) {
    XcPayloadLinks *payloadTable;
    XenoActor *childModel;
    void *resourceBase;

    if (resourceKey == 0) {
        return 0;
    }
    resourceBase = x3_poolBlockFindByTag(0, 0, *(s32 *)x3_weaponModelKeyAt(resourceKey), -1);
    if (resourceBase == 0) {
        return 0;
    }
    childModel = x3_XenoActorAlloc();
    zgs_vec_store(&childModel->position, zgs_vec_origin());
    zgs_vec_store(&childModel->rotation, zgs_vec_origin());
    MapUnitSetOne(&childModel->scale);
    x3_xcLocatePayload(&payloadTable, resourceBase);
    /* the four sections are offsets from the table, the pointers replace the console's 32-bit addresses */
    childModel->rsrc[0] = payloadTable->firstPresent ? (u8 *)payloadTable + payloadTable->firstOffset : 0;
    childModel->rsrc[1] = payloadTable->secondPresent ? (u8 *)payloadTable + payloadTable->secondOffset : 0;
    childModel->rsrc[2] = payloadTable->thirdPresent ? (u8 *)payloadTable + payloadTable->thirdOffset : 0;
    childModel->rsrc[11] = payloadTable->fourthPresent ? (u8 *)payloadTable + payloadTable->fourthOffset : 0;
    childModel->rsrc[4] = parentModel->rsrc[4];
    x3_XenoActorAttachChildToJoint(parentModel, childModel, jointId);
    if (mode != 4 && mode != 6) {
        x3_XenoActorRebuildBuffers(childModel);
    }
    childModel->drawFlags |= 4;
    return childModel;
}

_Alignas(16) unsigned char x3_gCharacterFaceTable[32768] = {0};
_Alignas(16) unsigned char x3_gMenuAtlasBuffer[266240] = {0};
/* PORT: 256 KiB gives headroom above the console's 192 KiB (0x30000) for other releases' effect packages. */
_Alignas(16) char x3_gFieldEffectPackage[262144] = {0};
_Alignas(16) char x3_gSceneMode0File[262144] = {0};
unsigned char x3_gSystemMessageTable[16384] = {0};

s32 x3_trapCreate(TrapRequest *request);
void x3_breakableCountdownStart(RgDispModel *slot, s32 value);
void x3_playerActionEffectStart(RgDispModel *owner, RgDispModel *target);

/* Native setTrap: sets the player action state to 7 with a limit of 4, turns the player toward (x, y, z), creates the
 * trap through trapCreate (start delay of 10 frames, ground mesh id of the player) and takes one item 0x38 (category
 * 0), the trap item, from the inventory. */
s32 x3_trapSetStart(float x, float y, float z) {
    RgDispModel *ownerModel;
    PlayerKindBlock *spawnerState;
    TrapRequest spawnRequest;
    s32 itemCount;

    ownerModel = x3_RgDispModelFindByKey(0);
    spawnerState = &ownerModel->block.player;
    spawnerState->mode = 4;
    spawnerState->requestedMode = 7;
    spawnerState->aimPoint.x = x;
    spawnerState->aimPoint.y = y;
    spawnerState->aimPoint.z = z;
    spawnerState->aimPoint.w = 1.0f;
    ownerModel->actor->rotation.y = x3_MMathCalcDir((const Vector4 *)&ownerModel->position, (const Vector4 *)&spawnerState->aimPoint);
    /* the copy of the aim point: lq $8, 0(source) / sq $8, 0(destination) */
    QuadwordCopyT0(&spawnRequest.position, &spawnerState->aimPoint);
    spawnRequest.startDelay = 10;
    spawnRequest.groundId = ownerModel->id;
    x3_trapCreate(&spawnRequest);
    itemCount = x3_itemCountGet(0, 0x38);
    if (!x3_cheat_no_item_consume()) {
        x3_itemCountSet(0, 0x38, itemCount - 1);
    }
    return 1;
}

/* Native shootTrap: sets the player action state to 3 with a limit of 5, turns the player toward the first trap of the
 * table (kind 0x10000) and sets its fuse to 15 frames for an E.S. or 10 otherwise. */
s32 x3_trapShootAim(void) {
    RgDispModel *ownerModel;
    RgDispModel *targetModel;
    PlayerKindBlock *spawnerState;

    ownerModel = x3_RgDispModelFindByKey(0);
    targetModel = x3_RgDispModelNextByKind(0x10000, 0);
    if (targetModel == 0) {
        return 0;
    }
    spawnerState = &ownerModel->block.player;
    spawnerState->requestedMode = 3;
    spawnerState->mode = 5;
    ownerModel->actor->rotation.y = x3_MMathCalcDir((const Vector4 *)&ownerModel->position, (const Vector4 *)&targetModel->position);
    x3_breakableCountdownStart(targetModel, spawnerState->countdown = (ownerModel->modelFlags & 0x100) ? 15 : 10);
    x3_playerActionEffectStart(ownerModel, targetModel);
    return 1;
}

void *x3_residentFilePartGet(s32 kind);
s32 x3_actorModelLocate(XenoActor *actor, void *payloadBlock);

/* Creates the aim marker of a trap: an actor of system payload 0x16 (the model of a trap), hidden, at zero position and
 * rotation, scaled by the game scale of the place, releases it on failure. */
XenoActor *x3_trapAimMarkerCreate(void) {
    XenoActor *actor;
    void *effectHandle;

    actor = x3_XenoActorAlloc();
    effectHandle = x3_residentFilePartGet(0x16);
    if (x3_actorModelLocate(actor, effectHandle) == 0) {
        x3_XenoActorRelease(actor);
        return 0;
    }
    zgs_vec_store(&actor->position, zgs_vec_origin());
    zgs_vec_store(&actor->rotation, zgs_vec_origin());
    /* the scale (s, s, s, 1): mfc1 $8, value / qmtc2.ni $8, vf1 / vaddx.xyz vf2, vf0, vf1x / vmove.w vf2, vf0 /
     * sqc2 vf2, 0(destination) */
    MapUnitSetUniform(&actor->scale, x3_gGameLoopRuntimeStorage.scale16C);
    actor->drawFlags |= 4;
    return actor;
}

/* Release handler of the player: frees the three extra actors (the two held models and the aim marker) and the effect
 * held by the kind block. */
void x3_playerRelease(RgDispModel *host) {
    PlayerKindBlock *actorSlotBlock = &host->block.player;

    if (actorSlotBlock->linkedA != 0) {
        x3_XenoActorRelease(actorSlotBlock->linkedA);
    }
    if (actorSlotBlock->linkedB != 0) {
        x3_XenoActorRelease(actorSlotBlock->linkedB);
    }
    if (actorSlotBlock->linkedNode != 0) {
        x3_XenoActorRelease(actorSlotBlock->linkedNode);
    }
    if (actorSlotBlock->effectObject != 0) {
        x3_sefEffectHandleRelease(actorSlotBlock->effectObject);
    }
}
