#include "common.h"
#include "shared.h"
#include "vu0_macro.h"
#include "x3_sb_ref.h"
#include "main/fieldAiSlots.h"
#include "main/m_math.h"
#include "main/mapProbeTransform.h"
#include "main/pathAgent.h"
#include "main/undulate.h"
#include "main/xenoActor.h"
#include "main/actorMotionLength.h"
#include "main/rg_dispmodel.h"
#include "main/xgl_light.h"
#include "main/xgl_2.h"
#include "main/xgl_matrix_stack.h"
#include "main/xzSegmentBox.h"
#include "x3_cheats.h"

/* The part of the buffer that the path agent tables took on the console, which x3_pathAgentSystemInitBuffer is given.
 */
#define PATH_TABLES_RESERVE_BYTES 0x3600
/* The path buffer of a slot (the way points of its path agent) and the slot buffer with its ten section records. */
#define SLOT_PATH_BUFFER_BYTES 0x900
#define SLOT_BUFFER_BYTES 1280

/*
 * Storage of the slot system. The console cut these out of one block of 32918 bytes and the scratchpad. They are
 * typed objects here, and the binding table holds real pointers to the bindings.
 */
static SlotBinding sBindings[SLOT_BINDING_COUNT];
static SlotBinding *gSlotBindingTable[SLOT_BINDING_COUNT];
static SlotRuntime sRuntimes[SLOT_RUNTIME_LIMIT];
static _Alignas(16) u8 sSlotBuffers[SLOT_RUNTIME_LIMIT][SLOT_BUFFER_BYTES];
static _Alignas(16) u8 sPathBuffers[SLOT_RUNTIME_LIMIT + 1][SLOT_PATH_BUFFER_BYTES];
static _Alignas(16) u8 sPlayerSection8[128];
static u8 sPlayerMotionTable[32];
static u8 sPathTablesReserve[PATH_TABLES_RESERVE_BYTES];
/* The work block of the handlers (at 0x70003F10 of the scratchpad on the console). */
static FieldAiWorkBlock sWorkBlock;

/* The actor a binding stands for. The binding keeps a reference number of it (x3_sb_ref). */
XenoActor *x3_slotBindingActor(const SlotBinding *binding) {
    return (XenoActor *)x3_sb_deref(binding->objectRef);
}

/* Sets the mesh of the path agents to requestedBlock, or to the first mesh of group 0x100 when it is 0. */
static void sysHandleSetOrCreate(MapRecordGroup *requestedBlock) {
    if (requestedBlock != 0) {
        x3_pathSystemSetBlock(requestedBlock);
        return;
    }
    x3_pathSystemSetBlock(x3_mapRecordGroupFind(0x100, -1));
}

/* Empty hook for a slot bind. */
void x3_slotBindNoop(s16 slotId) {}

/* Empty hook for a slot unbind. */
void x3_slotUnbindNoop(void) {}

/* Clears the primary handler, the callback and the eight saved handlers of a slot runtime. */
void x3_slotStateReset(SlotBinding *slotBinding) {
    SlotSavedValue *recordCursor;
    s32 i;
    SlotRuntime *slotRuntime;
    slotRuntime = slotBinding->runtime;
    if (slotRuntime != 0) {
        recordCursor = &slotRuntime->savedValues[7];
        slotRuntime->primary.handler = 0;
        slotRuntime->callback = 0;
        for (i = 0; i < 8; i++) {
            recordCursor->handler = 0;
            recordCursor--;
        }
    }
}

/* Clears the primary handler and the eight saved handlers of a slot runtime, from the last one down. */
void x3_slotSavedValuesClear(SlotBinding *slotBinding) {
    SlotSavedValue *recordCursor;
    s32 i;
    SlotRuntime *slotRuntime;

    slotRuntime = slotBinding->runtime;
    if (slotRuntime != 0) {
        slotRuntime->primary.handler = 0;
        recordCursor = &slotRuntime->savedValues[7];
        for (i = 0; i < 8; i++) {
            recordCursor->handler = 0;
            recordCursor--;
        }
    }
}

/* The section offset table read by accumulateTableBytes and slotSectionRecordsReset. */
unsigned char x3_gSectionOffsetBytes[16] = {64, 80, 64, 64, 64, 64, 64, 112, 64, 0, 0, 0, 0, 0, 0, 0};

/*
 * Resets the section records of one slot binding: for each of the 10 sections (sizes in gSectionOffsetBytes) clears two
 * halfwords of the record and, for section 1, fills 32 bytes counting down from 31. Then clears the slot's value
 * selector and its follow flag.
 */
void x3_slotSectionRecordsReset(SlotBinding *slotBinding) {
    SlotRuntime *runtime;
    s32 sectionIndex;
    s32 sectionOffset;
    u8 *record;
    u8 *fillAddress;
    s32 fillValue;

    runtime = slotBinding->runtime;
    if (runtime != 0) {
        sectionOffset = 0;
        for (sectionIndex = 0; sectionIndex < 10; sectionIndex++) {
            sectionOffset += x3_gSectionOffsetBytes[sectionIndex];
            record = runtime->sectionBase + sectionOffset;
            *(s16 *)(record + 12) = 0;
            *(s16 *)(record + 14) = 0;
            if (sectionIndex == 1) {
                fillAddress = runtime->sectionBase + sectionOffset + 55;
                fillValue = 31;
                do {
                    *fillAddress-- = fillValue;
                    fillValue--;
                } while (fillValue >= 0);
            }
        }
        runtime->valueSelector = 0;
        runtime->followFlag = 0;
    }
    slotBinding->stateFlags = 0;
}

/* Releases the obstacle handle of the player when set, then claims a new one with the 0x3260 request. */
void x3_playerObstacleRecreate(void) {
    if (x3_gFieldAiWork[0].channelHandle != -1) {
        x3_obstacleRelease(x3_gFieldAiWork[0].channelHandle);
    }
    x3_gFieldAiWork[0].channelHandle = x3_obstacleClaim(x3_gFieldAiWork[0].playerActor, 0x3260);
}

void x3_slotSetValueSelector(s32 slotNumber, s32 valueSelector);
void x3_slotApplyPendingFlags(s32 slotNumber);

/* Ends the pending value-selector update of a slot (flag bit 1) and clears its state flags. */
void x3_slotEndSelectorUpdate(s32 slotNumber) {
    SlotBinding *slotBinding;

    slotBinding = gSlotBindingTable[slotNumber];
    if (slotBinding->stateFlags != 0) {
        if (slotBinding->stateFlags & 1) {
            x3_slotSetValueSelector(slotNumber, slotBinding->runtime->valueSelector);
            x3_slotApplyPendingFlags(slotNumber);
        }
    }
    gSlotBindingTable[slotNumber]->stateFlags = 0;
    gSlotBindingTable[slotNumber]->runtime->followFlag = 0;
}

/* Per-frame update of the field AI block: recreates the player's obstacle when request bit 1 is set, mirrors request
 * bit 2 (an enemy chased) into flags bit 3 and counts the warning counter down, then clears the frame requests. */
s32 x3_fieldAiFrameUpdate(void) {
    if (x3_gFieldAiWork[0].frameRequests & 1) {
        x3_playerObstacleRecreate();
    }
    if (x3_gFieldAiWork[0].frameRequests & 2) {
        x3_gFieldAiWork[0].flags |= 8;
    } else {
        x3_gFieldAiWork[0].flags &= ~8;
    }
    if (x3_gFieldAiWork[0].warningFrames != 0) {
        x3_gFieldAiWork[0].warningFrames--;
    }
    x3_gFieldAiWork[0].frameRequests = 0;
    x3_gFieldAiWork->lastMover = 0;
    return 1;
}

/* Binds the field AI block to the work block: sets the mesh of the path agents from the player's actor, then records
 * the actor and the 2051 collision bits. */
void x3_fieldAiBindWorkBlock(void) {
    FieldAiWorkBlock *runtime;
    XenoActor *playerActor;

    runtime = x3_gFieldAiWork[0].workBlock;
    playerActor = x3_gFieldAiWork[0].playerActor;
    /* B35: the console reads the mesh word of a player actor that is not set yet from low memory and gets 0 */
    sysHandleSetOrCreate(playerActor != 0 ? playerActor->collision[0].block : 0);
    x3_pathAgentsTick();
    runtime->targetActor = playerActor;
    x3_mapCollisionObjectInit(&runtime->collision);
    runtime->collision.bits = 2051;
}

SlotBinding *x3_slotBindingFetch(s32 slotNumber);
SlotInstance *x3_slotSectionGet(s32 slotNumber, s32 valueSelector, s32 summedLength);

/* Caches the binding and the slot instances of slotNumber in the work block. */
void x3_slotCacheFill(s32 slotNumber) {
    FieldAiWorkBlock *cache;

    cache = x3_gFieldAiWork[0].workBlock;
    cache->actorRef = x3_slotBindingFetch(slotNumber);
    cache->subRecord = x3_pathAgentSteerOutput(cache->actorRef->channelHandle);
    cache->binding_AC = cache->actorRef->runtime;
    cache->actorSlot = x3_slotBindingActor(cache->actorRef);
    cache->slotNumber = slotNumber;
    cache->section9 = x3_slotSectionGet(slotNumber, 0, 9);
    cache->section8 = (u8 *)x3_slotSectionGet(cache->slotNumber, 0, 8);
    cache->stepThreshold = 0.1f;
    cache->requestRecord = (MoveRequest *)x3_slotSectionGet(cache->slotNumber, 0, 0);
    cache->behaviour = x3_slotSectionGet(cache->slotNumber, 0, 7);
    cache->section2 = (u8 *)x3_slotSectionGet(cache->slotNumber, 0, 2);
    ((SlotInstance *)cache->requestRecord)->scale = -1000.0f;
}

/* While flags bit 2 (player under script control) is set, copies the track handle, actor and motion table into the work
 * block, then calls playerScriptedMoveUpdate. */
void x3_fieldAiPlayerScriptedMove(void) {
    FieldAiWorkBlock *runtime;
    s32 subRecordIndex;

    if ((x3_gFieldAiWork[0].flags & 2) == 0) {
        return;
    }
    runtime = x3_gFieldAiWork[0].workBlock;
    subRecordIndex = x3_gFieldAiWork[0].subRecordIndex;
    runtime->subRecordIndex = subRecordIndex;
    runtime->actorSlot = x3_gFieldAiWork[0].playerActor;
    runtime->section8 = x3_gFieldAiWork[0].playerSection8;
    runtime->subRecord = x3_pathAgentSteerOutput((s16)subRecordIndex);
    x3_playerScriptedMoveUpdate();
}

/*
 * Lays out the slot system: the binding table, 128 bindings, one runtime record and path buffer per slot, then the
 * 1280-byte buffer of each slot. The console cut all of them out of one block, here each is an object of its own.
 */
void x3_slotMemoryLayoutInit(s32 layoutSlotCount) {
    s32 i;
    SlotBinding *binding;

    if (layoutSlotCount < 33) {
        x3_pathAgentSystemInitBuffer(sPathTablesReserve);
        x3_gFieldAiWork[0].memoryBase = sSlotBuffers[0];
        x3_gFieldAiWork[0].slotCount = layoutSlotCount;
        for (i = 0; i < SLOT_BINDING_COUNT; i++) {
            gSlotBindingTable[i] = &sBindings[i];
            sBindings[i].bindingBits = 0;
            sBindings[i].runtime = 0;
        }
        for (i = 0; i < layoutSlotCount; i++) {
            gSlotBindingTable[i]->runtime = &sRuntimes[i];
        }
        for (i = 0; i < layoutSlotCount; i++) {
            gSlotBindingTable[i]->channelHandle = x3_pathAgentAllocate(sPathBuffers[i], 128);
        }
        x3_gFieldAiWork[0].subRecordIndex = x3_pathAgentAllocate(sPathBuffers[layoutSlotCount], 128);
        x3_gFieldAiWork[0].playerSection8 = sPlayerSection8;
        x3_gFieldAiWork[0].playerMotionTable = sPlayerMotionTable;
        for (i = 0; i < 32; i++) {
            x3_gFieldAiWork[0].playerMotionTable[i] = i;
        }
        for (i = layoutSlotCount; i < 128; i++) {
            gSlotBindingTable[i]->channelHandle = -1;
        }
        for (i = 0; i < layoutSlotCount; i++) {
            binding = gSlotBindingTable[i];
            binding->runtime->sectionBase = sSlotBuffers[i];
            binding->runtime->bufferStart = sSlotBuffers[i];
            binding->runtime->bufferSize = SLOT_BUFFER_BYTES;
            x3_slotStateReset(binding);
            x3_slotSectionRecordsReset(gSlotBindingTable[i]);
        }
        x3_gFieldAiWork[0].workBlock = &sWorkBlock;
        x3_gFieldAiWork[0].channelHandle = -1;
        x3_gFieldAiWork[0].memorySize = sizeof(sSlotBuffers);
        x3_gFieldAiWork[0].frameRequests = 0;
        x3_gFieldAiWork[0].flags = 0;
        x3_gFieldAiWork[0].warningFrames = 0;
        x3_gFieldAiWork[0].playerActor = 0;
    }
}

void x3_pathAgentReset(s32 pointSegmentIndex);

/* Claims the first free slot binding below the slot count of the field AI, marks it with SLOT_BIND_BEHAVIOUR and
 * returns its index, or -1. The binding keeps a reference number of object. */
s32 x3_slotBindingClaimFirst(void *object) {
    s32 i;
    SlotBinding *slotBinding;

    for (i = 0; i < x3_gFieldAiWork[0].slotCount; i++) {
        slotBinding = gSlotBindingTable[i];
        if (slotBinding->bindingBits == 0) {
            x3_pathAgentReset(slotBinding->channelHandle);
            slotBinding->bindingBits = SLOT_BIND_BEHAVIOUR;
            slotBinding->objectRef = x3_sb_ref(object);
            x3_slotStateReset(slotBinding);
            x3_slotSectionRecordsReset(slotBinding);
            return i;
        }
    }
    return -1;
}

/* Claims a free slot binding (marked 0x30000000): first from the slot count up to 128, then from 0 up to that count.
 * Returns its index, or -1. objectRef is the reference number of the actor (x3_sb_ref). */
s32 x3_slotBindingClaim(s32 objectRef) {
    s32 i;
    SlotBinding *slotBinding;

    for (i = x3_gFieldAiWork[0].slotCount; i < 128; i++) {
        slotBinding = gSlotBindingTable[i];
        if (slotBinding->bindingBits == 0) {
            slotBinding->bindingBits = 0x30000000;
            slotBinding->objectRef = objectRef;
            x3_slotSectionRecordsReset(slotBinding);
            return i;
        }
    }
    for (i = 0; i < x3_gFieldAiWork[0].slotCount; i++) {
        slotBinding = gSlotBindingTable[i];
        if (slotBinding->bindingBits == 0) {
            slotBinding->bindingBits = 0x30000000;
            slotBinding->objectRef = objectRef;
            x3_slotSectionRecordsReset(slotBinding);
            return i;
        }
    }
    return -1;
}

/* Per-frame slot callback pass: for each active slot (bindingBits SLOT_BIND_BEHAVIOUR set, 0x20000000 clear, state 1)
 * it runs the slot callback, or else the stored primary and saved handlers; then slotEndSelectorUpdate for slots still
 * bound. */
void x3_slotRunCallbacks(void) {
    SlotBinding *slotBinding;
    s32 slotIndex;
    s32 savedIndex;
    SlotHandler callback;

    if (x3_fieldAiFrameUpdate() == 0) {
        return;
    }
    x3_fieldAiBindWorkBlock();
    for (slotIndex = 0; slotIndex < x3_gFieldAiWork[0].slotCount; slotIndex++) {
        slotBinding = gSlotBindingTable[slotIndex];
        if (!(slotBinding->bindingBits & SLOT_BIND_BEHAVIOUR)) {
            continue;
        }
        if (slotBinding->bindingBits & 0x20000000) {
            continue;
        }
        if ((slotBinding->bindingBits & 0xF) != 1) {
            continue;
        }
        x3_slotCacheFill(slotIndex);
        callback = slotBinding->runtime->callback;
        if (callback != 0) {
            callback();
        } else {
            SlotRuntime *runtime = slotBinding->runtime;
            SlotHandler primaryCallback = runtime->primary.handler;

            if (primaryCallback != 0) {
                x3_gFieldAiWork[0].currentRecord = runtime->primary.record;
                primaryCallback();
            }
            for (savedIndex = 0; savedIndex < 8; savedIndex++) {
                SlotHandler savedCallback = runtime->savedValues[savedIndex].handler;

                if (savedCallback != 0) {
                    x3_gFieldAiWork[0].currentRecord = runtime->savedValues[savedIndex].record;
                    savedCallback();
                }
            }
        }
    }
    for (slotIndex = 0; slotIndex < x3_gFieldAiWork[0].slotCount; slotIndex++) {
        if (gSlotBindingTable[slotIndex]->bindingBits & SLOT_BIND_BEHAVIOUR) {
            x3_slotEndSelectorUpdate(slotIndex);
        }
    }
    x3_fieldAiPlayerScriptedMove();
}

/* When bindingBits bit SLOT_BIND_BEHAVIOUR is set, resets the channel, the slot state and its section records (the
 * runtime must exist). */
void x3_slotFlagsNotify(s32 slotNumber) {
    s32 flag_bit;
    SlotBinding *slotBinding;

    slotBinding = gSlotBindingTable[slotNumber];
    flag_bit = slotBinding->bindingBits & SLOT_BIND_BEHAVIOUR;
    if (flag_bit != 0) {
        slotBinding->bindingBits = flag_bit;
        if (slotBinding->runtime != 0) {
            x3_pathAgentReset(slotBinding->channelHandle);
            x3_slotStateReset(gSlotBindingTable[slotNumber]);
            x3_slotSectionRecordsReset(gSlotBindingTable[slotNumber]);
        }
    }
}

/* Applies the pending flags of a slot: when bit SLOT_BIND_BEHAVIOUR is set the low nibble becomes 1, and bit 0x20000000
 * re-acquires the channel handle. */
void x3_slotApplyPendingFlags(s32 slotNumber) {
    SlotBinding *slotBinding;

    slotBinding = gSlotBindingTable[slotNumber];
    if (slotBinding->bindingBits & SLOT_BIND_BEHAVIOUR) {
        slotBinding->bindingBits = (slotBinding->bindingBits & ~0xF) | 1;
        if (slotBinding->bindingBits & 0x20000000) {
            if (slotBinding->channelHandle != -1) {
                x3_obstacleRelease(slotBinding->channelHandle);
            }
            slotBinding->channelHandle = x3_obstacleClaim(x3_slotBindingActor(slotBinding), 0x3260);
        }
    }
}

/* Applies the pending flags of every slot below the slot count of the field AI. */
void x3_slotBindingApplyAll(void) {
    s32 slotIndex;

    for (slotIndex = 0; slotIndex < x3_gFieldAiWork[0].slotCount; slotIndex++) {
        x3_slotApplyPendingFlags(slotIndex);
    }
}

/* When bindingBits bit SLOT_BIND_BEHAVIOUR is set, sets the low nibble of the binding word to 2. */
void x3_slotStateSetReady(s32 slotNumber) {
    SlotBinding *slotBinding;
    s32 bindingBits;

    slotBinding = gSlotBindingTable[slotNumber];
    bindingBits = slotBinding->bindingBits;
    if (bindingBits & SLOT_BIND_BEHAVIOUR) {
        slotBinding->bindingBits = (bindingBits & ~0xF) | 2;
    }
}

/* Moves every pending slot (bit SLOT_BIND_BEHAVIOUR) below the slot count of the field AI to state 2. */
void x3_slotMarkPendingReady(void) {
    s32 slotIndex;
    SlotBinding *slotBinding;

    for (slotIndex = 0; slotIndex < x3_gFieldAiWork[0].slotCount; slotIndex++) {
        slotBinding = gSlotBindingTable[slotIndex];
        if (slotBinding->bindingBits & SLOT_BIND_BEHAVIOUR) {
            slotBinding->bindingBits = (slotBinding->bindingBits & ~0xF) | 2;
        }
    }
}

/* Releases a slot binding: with bit 0x20000000 set, releases its obstacle, otherwise calls pathAgentReset; then zeroes
 * bindingBits. */
void x3_slotReleaseBinding(s32 slotNumber) {
    SlotBinding *slotBinding;

    slotBinding = gSlotBindingTable[slotNumber];
    if (slotBinding->bindingBits & 0x20000000) {
        if (slotBinding->channelHandle != -1) {
            x3_obstacleRelease(slotBinding->channelHandle);
            slotBinding->channelHandle = -1;
        }
    } else {
        x3_pathAgentReset(slotBinding->channelHandle);
    }
    slotBinding->bindingBits = 0;
}

/* Returns the scale of a slot instance. */
f32 x3_slotGetScale(s32 slotNumber) {
    return x3_slotSectionGet(slotNumber, 0, 0)->scale;
}

/* Sets the scale of a slot instance. */
void x3_slotSetScale(s32 slotNumber, f32 scale) {
    x3_slotSectionGet(slotNumber, 0, 0)->scale = scale;
}

void x3_slotSelectMovementRequest(SlotBinding *slotBinding);
void x3_slotBuildSectionHandlers(SlotBinding *binding);

/* Sets the valueSelector of a slot: clears its saved handlers, stores the selector, selects the movement request
 * handler and rebuilds the section handlers. */
void x3_slotSetValueSelector(s32 slotNumber, s32 valueSelector) {
    SlotBinding *slotBinding;
    SlotBinding *refreshedBinding;

    slotBinding = gSlotBindingTable[slotNumber];
    if (slotBinding->runtime != 0) {
        x3_slotSavedValuesClear(slotBinding);
        refreshedBinding = gSlotBindingTable[slotNumber];
        refreshedBinding->runtime->valueSelector = valueSelector;
        x3_slotSelectMovementRequest(refreshedBinding);
        x3_slotBuildSectionHandlers(gSlotBindingTable[slotNumber]);
    }
}

/* Arms a slot with the talk handler (npcTalkUpdate) as its override handler: sets request bit 1 of flags, bindingBits
 * 0x100000 and the instance to 1000 with zero unk_04 and unk_06. */
void x3_slotArmTalkHandler(s32 slotNumber) {
    SlotInstance *slotInstance;
    SlotBinding *slotBinding;
    s32 bindingBits;

    slotInstance = x3_slotSectionGet(slotNumber, 0, 8);
    x3_gFieldAiWork[0].flags |= 1;
    slotBinding = gSlotBindingTable[slotNumber];
    slotBinding->runtime->callback = x3_npcTalkUpdate;
    bindingBits = slotBinding->bindingBits;
    slotBinding->bindingBits = bindingBits | 0x100000;
    slotInstance->initialValue = 1000;
    slotInstance->unk_06 = 0;
    slotInstance->unk_04 = 0;
}

/* Initialises a slot instance with initialValue, unk_06 = -1, unk_04 = 0, the talk handler npcTalkUpdate as override
 * handler and bindingBits bit 0x100000. */
void x3_slotInstanceInit(s32 slotNumber, s32 initialValue) {
    SlotInstance *slotInstance;
    SlotBinding *slotBinding;
    slotInstance = x3_slotSectionGet(slotNumber, 0, 8);
    slotInstance->initialValue = initialValue;
    slotBinding = gSlotBindingTable[slotNumber];
    slotInstance->unk_06 = -1;
    slotBinding->runtime->callback = x3_npcTalkUpdate;
    slotBinding->bindingBits = slotBinding->bindingBits | 0x100000;
    slotInstance->unk_04 = 0;
}

/* Disarms the talk handler: clears bindingBits bit 0x100000 and the override handler of a slot, then clears bit 1 of
 * the AI flags (a talk is running). */
void x3_slotDisarmTalkHandler(s32 slotNumber) {
    SlotBinding *slotBinding;
    s32 bindingBits;
    s32 flags34;
    slotBinding = gSlotBindingTable[slotNumber];
    bindingBits = slotBinding->bindingBits & 0xFFEFFFFF;
    slotBinding->bindingBits = bindingBits;
    slotBinding->runtime->callback = 0;
    flags34 = x3_gFieldAiWork[0].flags & (~1);
    x3_gFieldAiWork[0].flags = flags34;
}

/* Arms the reaction-rule handler: sets the override handler of a slot to npcReactionRuleUpdate and bindingBits bit
 * 0x100000. */
void x3_slotArmReactionHandler(s32 slotNumber) {
    s32 bindingBits;
    SlotBinding *slotBinding;
    slotBinding = gSlotBindingTable[slotNumber];
    slotBinding->runtime->callback = x3_npcReactionRuleUpdate;
    bindingBits = slotBinding->bindingBits | 0x100000;
    slotBinding->bindingBits = bindingBits;
}

/* Disarms the override handler of a slot: clears bindingBits bit 0x100000 and the handler. */
void x3_slotDisarm(s32 slotNumber) {
    SlotBinding *slotBinding;

    slotBinding = gSlotBindingTable[slotNumber];
    slotBinding->bindingBits &= 0xFFEFFFFF;
    slotBinding->runtime->callback = 0;
}

void x3_xenoActorSetResetFlags(SlotBinding *slotBinding);

/* Arms the reset path of a slot with callback slotRecordClearVector and bit 0x200000, unless bit 0x100000 is already
 * set, then sets its reset flags. */
void x3_slotArmResetPath(s32 slotNumber) {
    SlotInstance *slotInstance;
    SlotBinding *slotBinding;
    s32 bindingBits;

    slotInstance = x3_slotSectionGet(slotNumber, 0, 8);
    slotBinding = gSlotBindingTable[slotNumber];
    bindingBits = slotBinding->bindingBits;
    slotBinding->runtime->callback = x3_slotRecordClearVector;
    if (!(bindingBits & 0x100000)) {
        slotBinding->bindingBits = bindingBits | 0x200000;
        slotInstance->unk_04 = 0;
    }
    x3_xenoActorSetResetFlags(gSlotBindingTable[slotNumber]);
}

void x3_sbNativeActorClearResetFlags(SlotBinding *slotBinding);

/* Clears the callback and bit 0x200000 of a slot, then its state bits. */
void x3_slotClearResetPath(s32 slotNumber) {
    SlotBinding *slotBinding;
    s32 bindingBits;

    slotBinding = gSlotBindingTable[slotNumber];
    bindingBits = slotBinding->bindingBits;
    slotBinding->runtime->callback = 0;
    slotBinding->bindingBits = bindingBits & 0xFFDFFFFF;
    x3_sbNativeActorClearResetFlags(slotBinding);
}

void x3_xenoActorActivateChannel(SlotBinding *slotBinding);

/* Puts a slot under script control: override handler npcScriptedMoveUpdate and bit 0x400000 (instance counters cleared
 * on the first activation). */
void x3_slotBeginScriptControl(s32 slotNumber) {
    SlotInstance *slotInstance;
    SlotBinding *slotBinding;
    s32 bindingBits;

    slotInstance = x3_slotSectionGet(slotNumber, 0, 8);
    slotBinding = gSlotBindingTable[slotNumber];
    bindingBits = slotBinding->bindingBits;
    slotBinding->runtime->callback = x3_npcScriptedMoveUpdate;
    if (!(bindingBits & 0x400000)) {
        slotBinding->bindingBits = bindingBits | 0x400000;
        slotInstance->unk_04 = 0;
        slotInstance->unk_08 = 0;
    }
    x3_xenoActorActivateChannel(gSlotBindingTable[slotNumber]);
}

void x3_xenoActorClearResetFlags(SlotBinding *slotBinding);

/* Gives a slot back to its behaviour: clears the override handler and bit 0x400000, then its channel reset flags. */
void x3_slotEndScriptControl(s32 slotNumber) {
    SlotBinding *slotBinding;
    s32 bindingBits;

    slotBinding = gSlotBindingTable[slotNumber];
    bindingBits = slotBinding->bindingBits;
    slotBinding->runtime->callback = 0;
    slotBinding->bindingBits = bindingBits & 0xFFBFFFFF;
    x3_xenoActorClearResetFlags(slotBinding);
}

/* Re-claims the stream channel of slot slotNumber when its 0x20000000 flag is set; clears 0x10000 afterwards. */
void x3_slotReclaimObstacle(s32 slotNumber) {
    SlotBinding *slotBinding;
    s16 channelHandle;

    slotBinding = gSlotBindingTable[slotNumber];
    if (slotBinding->bindingBits & 0x20000000) {
        if (slotBinding->channelHandle != -1) {
            x3_obstacleRelease(slotBinding->channelHandle);
        }
        channelHandle = x3_obstacleClaim(x3_slotBindingActor(slotBinding), 0x3260);
        slotBinding->channelHandle = channelHandle;
    }
    slotBinding->bindingBits &= ~0x10000;
}

/* Marks a slot pending with bit 0x10000, when bit 0x20000000 is set, its channel handle is released first. */
void x3_slotMarkPending(s32 slotNumber) {
    SlotBinding *slotBinding;
    s32 channelHandle;

    slotBinding = gSlotBindingTable[slotNumber];
    if ((slotBinding->bindingBits & 0x20000000) != 0) {
        channelHandle = slotBinding->channelHandle;
        if (channelHandle != -1) {
            x3_obstacleRelease(channelHandle);
            slotBinding->channelHandle = -1;
        }
    }
    slotBinding->bindingBits |= 0x10000;
}

/* While flags bit 2 (player under script control) is clear, sets it, releases the obstacle of the player and clears the
 * counters of the player's section 8 record. */
void x3_playerScriptControlBegin(void) {
    s32 channelHandle;
    SlotInstance *slotInstance;

    if ((x3_gFieldAiWork[0].flags & 2) == 0) {
        channelHandle = x3_gFieldAiWork[0].channelHandle;
        x3_gFieldAiWork[0].flags |= 2;
        slotInstance = (SlotInstance *)x3_gFieldAiWork[0].playerSection8;
        if (channelHandle != -1) {
            x3_obstacleRelease(channelHandle);
        }
        slotInstance->unk_04 = 0;
        slotInstance->unk_08 = 0;
    }
}

/* Clears flags bit 2, resets the path agent of the player and creates the player's obstacle again with the 0x3260
 * request. */
void x3_playerScriptControlEnd(void) {
    x3_gFieldAiWork[0].flags &= ~2;
    x3_pathAgentReset(x3_gFieldAiWork[0].subRecordIndex);
    if (x3_gFieldAiWork[0].channelHandle != -1) {
        x3_obstacleRelease(x3_gFieldAiWork[0].channelHandle);
    }
    x3_gFieldAiWork[0].channelHandle = x3_obstacleClaim(x3_gFieldAiWork[0].playerActor, 0x3260);
}

/* Stores the player's actor and sets request bit 1 (claim the player's obstacle again). */
void x3_fieldAiSetPlayerActor(XenoActor *actor) {
    x3_gFieldAiWork[0].frameRequests = x3_gFieldAiWork[0].frameRequests | 1;
    x3_gFieldAiWork[0].playerActor = actor;
}

/* Sets the warning counter (x3_gFieldAiWork[0].warningFrames): while it runs, no character notices the player. */
void x3_warningOffFramesSet(s32 pendingCount) {
    x3_gFieldAiWork[0].warningFrames = pendingCount;
}

/* Returns the warning counter (x3_gFieldAiWork[0].warningFrames). */
s32 x3_warningOffFramesGet(void) {
    return x3_gFieldAiWork[0].warningFrames;
}

/* Sums the first summedLength bytes of gSectionOffsetBytes (at most 10): the offset a record section starts from. */
s32 x3_accumulateTableBytes(s32 summedLength) {
    s32 runningSum;
    u32 summedIndex;

    runningSum = 0;
    summedIndex = 0;
    if (summedLength != 0) {
        do {
            runningSum += x3_gSectionOffsetBytes[summedIndex];
            summedIndex += 1;
        } while (summedIndex < 0xAU && summedIndex != summedLength);
    }
    return runningSum;
}

/* Opens a record section of a slot: the buffer is the section base plus accumulateTableBytes(summedLength), cursor 0.
 */
void x3_slotRecordOpenSection(SlotBinding *slotBinding, s32 valueSelector, s32 summedLength) {
    x3_gFieldAiWork[0].sectionBuffer = slotBinding->runtime->sectionBase + x3_accumulateTableBytes(summedLength);
    x3_gFieldAiWork[0].cursor = 0;
}

/* The 0x10-byte header written at the start of each slot record. */
typedef struct SectionRecordHeader {
    u8 unk_00[4];
    s32 unk_04;
    u8 unk_08[4];
    s16 recordId;
    s16 unk_0E;
} SectionRecordHeader;

/* Starts a slot record: opens the section of the slot and writes a 0x10-byte record header with recordId. */
void x3_slotRecordOpen(s32 slotNumber, s32 valueSelector, s32 summedLength, s32 recordId) {
    s32 cursor;
    SectionRecordHeader *recordHeader;
    x3_slotRecordOpenSection(gSlotBindingTable[slotNumber], valueSelector, summedLength);
    recordHeader = (SectionRecordHeader *)x3_gFieldAiWork[0].sectionBuffer;
    recordHeader->unk_04 = 0;
    recordHeader->recordId = recordId;
    cursor = x3_gFieldAiWork[0].cursor + 0x10;
    recordHeader->unk_0E = 0;
    x3_gFieldAiWork[0].cursor = cursor;
}

/* Begins a slot record (same as slotRecordOpen): opens a section for the slot and writes the 0x10-byte record header
 * with recordId. */
void x3_slotRecordOpenAt(s32 slotNumber, s32 valueSelector, s32 summedLength, s32 recordId) {
    x3_slotRecordOpen(slotNumber, valueSelector, summedLength, recordId);
}

/* Appends a 0x10-byte record header at the section cursor and advances the cursor by 0x10. */
void x3_slotRecordAppendHeader(SectionRecordHeader *recordHeader) {
    *(SectionRecordHeader *)(x3_gFieldAiWork[0].sectionBuffer + x3_gFieldAiWork[0].cursor) = *recordHeader;
    x3_gFieldAiWork[0].cursor = x3_gFieldAiWork[0].cursor + 0x10;
}

/* Writes one byte at the section cursor, advances it by 1 and returns the address written. */
s8 *x3_slotRecordPutByte(s32 value) {
    s8 *writeAddress;
    s32 cursor;
    writeAddress = (s8 *)(x3_gFieldAiWork[0].sectionBuffer + x3_gFieldAiWork[0].cursor);
    *writeAddress = value;
    cursor = x3_gFieldAiWork[0].cursor + 1;
    x3_gFieldAiWork[0].cursor = cursor;
    return writeAddress;
}

/* Writes one halfword at the section cursor and advances it by 2. */
void x3_slotRecordPutHalfword(s32 value) {
    s32 cursor;
    s16 *writeAddress;
    cursor = x3_gFieldAiWork[0].cursor + 2;
    writeAddress = (s16 *)(x3_gFieldAiWork[0].sectionBuffer + x3_gFieldAiWork[0].cursor);
    x3_gFieldAiWork[0].cursor = cursor;
    *writeAddress = value;
}

/* Writes one word at the section cursor, advances it by 4 and returns the address written. */
s32 *x3_slotRecordPutWord(s32 value) {
    s32 *writeAddress;
    s32 cursor;
    writeAddress = (s32 *)(x3_gFieldAiWork[0].sectionBuffer + x3_gFieldAiWork[0].cursor);
    *writeAddress = value;
    cursor = x3_gFieldAiWork[0].cursor + 4;
    x3_gFieldAiWork[0].cursor = cursor;
    return writeAddress;
}

/* Writes one float at the section cursor and advances it by 4. */
void x3_slotRecordPutFloat(f32 value) {
    s32 cursor;
    f32 *writeAddress;
    cursor = x3_gFieldAiWork[0].cursor + 4;
    writeAddress = (f32 *)(x3_gFieldAiWork[0].sectionBuffer + x3_gFieldAiWork[0].cursor);
    x3_gFieldAiWork[0].cursor = cursor;
    *writeAddress = value;
}

/* Copies a 16-byte sub-block (when given) to the section cursor and advances the cursor by 16. */
void x3_slotRecordAppendSubBlock(void *subBlockData) {
    s32 cursor;
    u8 *dst;
    dst = x3_gFieldAiWork[0].sectionBuffer + x3_gFieldAiWork[0].cursor;
    if (subBlockData != 0) {
        __builtin_memcpy(dst, subBlockData, 16);
    }
    cursor = x3_gFieldAiWork[0].cursor + 16;
    x3_gFieldAiWork[0].cursor = cursor;
}

/* Empty hook that the slot record writers call after a record (does nothing). */
void x3_slotRecordFlushNoop(void) {}

/* Returns the slot instance: the section base of the slot plus accumulateTableBytes(summedLength). The value selector
 * is always 0, there is one set of sections. */
SlotInstance *x3_slotSectionGet(s32 slotNumber, s32 valueSelector, s32 summedLength) {
    return (SlotInstance *)(gSlotBindingTable[slotNumber]->runtime->sectionBase +
                            x3_accumulateTableBytes(summedLength));
}

/* Returns the index of the first of the 128 slot bindings in use whose actor is the given one, or -1. */
s32 x3_slotFindActorBinding(const XenoActor *actor) {
    s32 i;
    SlotBinding *slotBinding;

    for (i = 0; i < 128; i++) {
        slotBinding = gSlotBindingTable[i];
        if (slotBinding->bindingBits != 0) {
            if (x3_slotBindingActor(slotBinding) == actor) {
                return i;
            }
        }
    }
    return -1;
}

/* Returns the slot binding pointer of slotNumber. */
SlotBinding *x3_slotBindingFetch(s32 slotNumber) {
    return gSlotBindingTable[slotNumber];
}

/* Returns the section base of a slot (the table value at its value selector). */
u8 *x3_slotSelectedTableValueGet(SlotBinding *slotBinding) {
    return slotBinding->runtime->sectionBase;
}

/* Returns the record of the saved handler savedValueIndex of a slot runtime. */
void *x3_slotRecordValueGet(SlotBinding *slotBinding, s32 savedValueIndex) {
    return slotBinding->runtime->savedValues[savedValueIndex].record;
}

/* Returns the record of the handler that runs now. */
MoveRequest *x3_fieldAiCurrentRecordGet(void) {
    return (MoveRequest *)x3_gFieldAiWork[0].currentRecord;
}

/* Returns the work block of the field AI. */
FieldAiWorkBlock *x3_fieldAiWorkBlockGet(void) {
    return x3_gFieldAiWork[0].workBlock;
}

/* Returns the current actor id (the last mover). */
s32 x3_lastMoverGet(void) {
    return x3_gFieldAiWork[0].lastMover;
}

/* Sets the current actor id (the last mover). */
void x3_lastMoverSet(s32 actorId) {
    x3_gFieldAiWork[0].lastMover = actorId;
}

/* Returns the actor of the player. */
XenoActor *x3_playerActorGet(void) {
    return x3_gFieldAiWork[0].playerActor;
}

/* Returns the 128-byte section 8 record of the player. */
u8 *x3_playerLookBlockGet(void) {
    return x3_gFieldAiWork[0].playerSection8;
}

/* Returns the motion table of the player. */
u8 *x3_playerMotionTableGet(void) {
    return x3_gFieldAiWork[0].playerMotionTable;
}

/* Returns bit 1 of the AI flags (a talk runs). */
s32 x3_fieldAiTalkRunning(void) {
    return x3_gFieldAiWork[0].flags & 1;
}

/* Returns bit 8 of the AI flags (a warning is on). */
s32 x3_fieldAiWarningOn(void) {
    return x3_gFieldAiWork[0].flags & 8;
}

/* Sets bit 2 of the frame requests of the field AI. */
void x3_npcRaiseWarning(void) {
    if (x3_cheat_enemies_ignore()) {
        return;
    }
    x3_gFieldAiWork[0].frameRequests = x3_gFieldAiWork[0].frameRequests | 2;
}

/* Empty hook. */
void x3_auxBufferNoop(void) {}

/* The positions and extents the section records of the handlers talk about. */
typedef struct XzPoint {
    f32 x;
    f32 y;
    f32 z;
} XzPoint;
s32 x3_xzDotWithinLimit(XzPoint *firstDirection, XzPoint *secondDirection, f32 threshold);
s32 x3_isOutsideRadiusXZ(const Vector4 *targetPosition, const Vector4 *objectPosition, f32 radius);
f32 x3_angleTurnTowardHeading(f32 deltaY, f32 deltaX, f32 currentAngle, f32 maxStep);
f32 x3_angleStepTowardTarget(f32 fromAngle, f32 toAngle, f32 maxStep);
void x3_XenoActorSetFocusTarget(XenoActor *actor, Vector4 *focusPoint);
int x3_walkMeshSegmentClear(Vector4 *segmentFrom, Vector4 *segmentTo, MapCollisionObject *walker, MapRecord **cursor);
struct RgDispModel *x3_RgDispModelFindByActor(XenoActor *actor);
struct RgDispModel *x3_RgDispModelFindByKey(s32 key);

/* The check of the work block views: the pointer part is the same for every handler. */
FIELDAI_WORK_VIEW_CHECK(FieldAiWorkBlock);

/* The vector unit sequence that the steering handlers share. It subtracts the second vector from the first and scales
 * all four lanes by the reciprocal square root of x*x + z*z, then replaces w with x*x + z*z added to the register
 * vf14.w that the sequence leaves from an earlier use. That register is taken as 0.0 here, no earlier code of the field
 * AI sets it. */
static void steerNormaliseXZ(Vector4 *destination, const Vector4 *minuend, const Vector4 *subtrahend) {
    Vector4 difference = zgs_vec_sub(zgs_vec_load(minuend), zgs_vec_load(subtrahend));
    float lengthSquared = difference.x * difference.x + difference.z * difference.z;
    float reciprocal = zgs_vec_quotient_root(1.0f, lengthSquared);

    destination->x = difference.x * reciprocal;
    destination->y = difference.y * reciprocal;
    destination->z = difference.z * reciprocal;
    destination->w = 0.0f + lengthSquared;
}

/* Movement request 1 (stand): binds the request record to the work block (unk_88); the first issue starts the path
 * agent with mode 0x1021 through pathAgentSetGoal. Same body as the Secondary and Tertiary binders. */
void x3_npcRequestStand(void) {
    u16 issuedBits;
    FieldAiWorkBlock *work;
    MoveRequest *request;

    work = x3_fieldAiWorkBlockGet();
    request = x3_fieldAiCurrentRecordGet();
    issuedBits = request->issuedBits;
    work->request = request;
    if (!(issuedBits & 1 & 0xFFFF)) {
        request->issuedBits = issuedBits | 1;
        x3_pathAgentSetGoal(work->actorRef->channelHandle, work->actorSlot, 0, 0x1021, 0.0f);
    }
}

/* Binds the actor request command to the runtime (unk_88). Same body as npcRequestStand. */
void x3_npcRequestStandSecond(void) {
    x3_npcRequestStand();
}

/* Binds the actor request command to the runtime (unk_88). Same body as npcRequestStand. */
void x3_npcRequestStandThird(void) {
    x3_npcRequestStand();
}

/* Movement request 4 (go to the point): once per issue (record bit 1), starts the path agent with mode 0x10105011 at
 * the vec10 point and scale 0.2, then calls slotBindNoop. */
void x3_npcRequestGoToPoint(void) {
    u16 issuedBits;
    FieldAiWorkBlock *work;
    MoveRequest *request;

    work = x3_fieldAiWorkBlockGet();
    request = work->requestRecord;
    issuedBits = request->issuedBits;
    if (!(issuedBits & 1 & 0xFFFF)) {
        request->issuedBits = issuedBits | 1;
        x3_pathAgentSetGoal(work->actorRef->channelHandle, work->actorSlot, &request->vec10.vector, 0x10105011,
                            request->unk_20);
        x3_pathAgentSetScale(work->actorRef->channelHandle, 0.2f);
    }
    x3_slotBindNoop(work->actorRef->channelHandle);
}

/* Movement request 5 (follow a slot): when record bit 1 is clear, starts the path agent of the slot number with mode
 * 0x10105041 and scale 0.2 and sets bit 1. */
void x3_npcRequestFollowSlot(void) {
    FieldAiWorkBlock *work;
    SlotBinding *slotBinding;
    s32 channelHandle;

    work = x3_fieldAiWorkBlockGet();
    if (!(work->requestRecord->issuedBits & 1)) {
        slotBinding = x3_slotBindingFetch(work->requestRecord->slotNumber);
        channelHandle = slotBinding->channelHandle;
        work->requestRecord->issuedBits |= 1;
        x3_pathAgentSetGoal(work->actorRef->channelHandle, work->actorSlot, &channelHandle, 0x10105041,
                            work->requestRecord->unk_20);
        x3_pathAgentSetScale(work->actorRef->channelHandle, 0.2f);
    }
    x3_slotBindNoop(work->actorRef->channelHandle);
}

/* Movement request 6 (follow the player): as request 4, with mode 0x10105021 and the player's actor as target. */
void x3_npcRequestFollowPlayer(void) {
    u16 issuedBits;
    FieldAiWorkBlock *work;
    MoveRequest *request;

    work = x3_fieldAiWorkBlockGet();
    request = work->requestRecord;
    issuedBits = request->issuedBits;
    if (!(issuedBits & 1 & 0xFFFF)) {
        request->issuedBits = issuedBits | 1;
        x3_pathAgentSetGoal(work->actorRef->channelHandle, work->actorSlot, work->targetActor, 0x10105021,
                            request->unk_20);
        x3_pathAgentSetScale(work->actorRef->channelHandle, 0.2f);
    }
    x3_slotBindNoop(work->actorRef->channelHandle);
}

/* Movement request 8 (circle round a slot): the first call starts the path agent and sets the start vector; later calls
 * step rotationAngle by rotationStep. */
void x3_npcRequestCircleSlot(void) {
    FieldAiWorkBlock *work;
    SlotBinding *binding;
    s32 handle;
    s16 angle;
    DoublewordVector4 vectorA;
    DoublewordVector4 vectorB;

    work = x3_fieldAiWorkBlockGet();
    if ((work->requestRecord->issuedBits & 1) == 0) {
        binding = x3_slotBindingFetch(work->requestRecord->slotNumber);
        handle = binding->channelHandle;
        work->requestRecord->issuedBits |= 1;
        x3_pathAgentSetGoal(work->actorRef->channelHandle, work->actorSlot, &handle, 0x10105041,
                            work->requestRecord->unk_20);
        x3_pathAgentSetScale(work->actorRef->channelHandle, 0.2f);
        vectorB.vector.x = 0.0f;
        vectorB.vector.y = 0.0f;
        vectorB.vector.z = work->requestRecord->unk_2C;
        vectorB.vector.w = 1.0f;
        vectorA = vectorB;
        x3_xglMatrixStackUnit();
        x3_xglMatrixStackRotY((f32)work->requestRecord->rotationAngle * 0.1f * 3.1415927f / 180.0f);
        x3_xglMatrixStackMulVector(&vectorA.vector, &vectorA.vector);
        x3_pathAgentQueueOffset(work->actorRef->channelHandle, &vectorA.vector);
        if (work->requestRecord->setFlag800 != 0) {
            x3_pathAgentSetOffsetTurns(work->actorRef->channelHandle, 1);
        } else {
            x3_pathAgentSetOffsetTurns(work->actorRef->channelHandle, 0);
        }
    } else if (work->requestRecord->rotationStep != 0) {
        vectorA.vector.x = 0.0f;
        vectorA.vector.y = 0.0f;
        vectorA.vector.z = work->requestRecord->unk_2C;
        vectorA.vector.w = 1.0f;
        vectorB = vectorA;
        work->requestRecord->rotationAngle =
            (u16)work->requestRecord->rotationAngle + (u16)work->requestRecord->rotationStep;
        x3_xglMatrixStackUnit();
        x3_xglMatrixStackRotY((f32)work->requestRecord->rotationAngle * 0.1f * 3.1415927f / 180.0f);
        x3_xglMatrixStackMulVector(&vectorB.vector, &vectorB.vector);
        x3_pathAgentStoreOffset(work->actorRef->channelHandle, &vectorB.vector);
        angle = work->requestRecord->rotationAngle;
        if (angle >= 3600) {
            work->requestRecord->rotationAngle = (s16)(work->requestRecord->rotationAngle - 3600);
        } else if (angle < -3599) {
            work->requestRecord->rotationAngle = (u16)work->requestRecord->rotationAngle + 3600;
        }
    }
    x3_slotBindNoop(work->actorRef->channelHandle);
}

/* Movement request 9 (circle round the player): rotates the start vector by the record angle, the first call starts the
 * path agent, later calls step the angle by the rotation step and wrap it at 0xE10 (3600 tenths of a degree). */
void x3_npcRequestCirclePlayer(void) {
    DoublewordVector4 start;
    DoublewordVector4 vector;
    u16 issuedBits;
    FieldAiWorkBlock *work;

    work = x3_fieldAiWorkBlockGet();
    issuedBits = work->requestRecord->issuedBits;
    if (!(issuedBits & 1 & 0xFFFF)) {
        work->requestRecord->issuedBits = issuedBits | 1;
        x3_pathAgentSetGoal(work->actorRef->channelHandle, work->actorSlot, work->targetActor, 0x10105021,
                            work->requestRecord->unk_20);
        x3_pathAgentSetScale(work->actorRef->channelHandle, 0.2f);
        vector.vector.x = 0.0f;
        vector.vector.y = 0.0f;
        vector.vector.z = work->requestRecord->unk_2C;
        vector.vector.w = 1.0f;
        start = vector;
        x3_xglMatrixStackUnit();
        x3_xglMatrixStackRotY((work->requestRecord->rotationAngle * 0.1f * 3.1415927f) / 180.0f);
        x3_xglMatrixStackMulVector(&start.vector, &start.vector);
        x3_pathAgentQueueOffset(work->actorRef->channelHandle, &start.vector);
        if (work->requestRecord->setFlag800 != 0) {
            x3_pathAgentSetOffsetTurns(work->actorRef->channelHandle, 1);
        } else {
            x3_pathAgentSetOffsetTurns(work->actorRef->channelHandle, 0);
        }
    } else if (work->requestRecord->rotationStep != 0) {
        start.vector.x = 0.0f;
        start.vector.y = 0.0f;
        start.vector.z = work->requestRecord->unk_2C;
        start.vector.w = 1.0f;
        vector = start;
        work->requestRecord->rotationAngle += work->requestRecord->rotationStep;
        x3_xglMatrixStackUnit();
        x3_xglMatrixStackRotY((work->requestRecord->rotationAngle * 0.1f * 3.1415927f) / 180.0f);
        x3_xglMatrixStackMulVector(&vector.vector, &vector.vector);
        x3_pathAgentStoreOffset(work->actorRef->channelHandle, &vector.vector);
        if (work->requestRecord->rotationAngle >= 0xE10) {
            work->requestRecord->rotationAngle -= 0xE10;
        } else if (work->requestRecord->rotationAngle < -0xE0F) {
            work->requestRecord->rotationAngle += 0xE10;
        }
    }
    x3_slotBindNoop(work->actorRef->channelHandle);
}

/* Movement request 7: as request 6, with the target actor named by the record. */
void x3_npcRequestFollowTarget(void) {
    u16 issuedBits;
    FieldAiWorkBlock *work;
    MoveRequest *request;

    work = x3_fieldAiWorkBlockGet();
    request = work->requestRecord;
    issuedBits = request->issuedBits;
    if (!(issuedBits & 1 & 0xFFFF)) {
        request->issuedBits = issuedBits | 1;
        /* B36: the console passes the address of the word at +0x24 of the record as the target actor, so the
         * walk reads the actor fields from inside the record. The port follows nobody. */
        x3_pathAgentSetGoal(work->actorRef->channelHandle, work->actorSlot, 0, 0x10105021, request->unk_20);
        x3_pathAgentSetScale(work->actorRef->channelHandle, 0.2f);
    }
    x3_slotBindNoop(work->actorRef->channelHandle);
}

typedef struct BindRequest {
    u8 unk_00[0xC];
    u16 bindState;
    u16 pendingBits;
} BindRequest;

/* Selects the movement request handler (section 0 record 1-9) for the bind state of the slot and records it in the slot
 * runtime. */
void x3_slotSelectMovementRequest(SlotBinding *slotBinding) {
    SlotRuntime *slotRuntime;
    BindRequest *request;
    SlotHandler handler = 0;

    slotRuntime = slotBinding->runtime;
    request = (BindRequest *)slotRuntime->sectionBase;
    request->pendingBits = 0;
    switch (request->bindState) {
    case 1: handler = x3_npcRequestStand; break;
    case 2: handler = x3_npcRequestStandSecond; break;
    case 3: handler = x3_npcRequestStandThird; break;
    case 4: handler = x3_npcRequestGoToPoint; break;
    case 5: handler = x3_npcRequestFollowSlot; break;
    case 6: handler = x3_npcRequestFollowPlayer; break;
    case 8: handler = x3_npcRequestCircleSlot; break;
    case 9: handler = x3_npcRequestCirclePlayer; break;
    case 7: handler = x3_npcRequestFollowTarget; break;
    }
    if (handler != 0) {
        slotRuntime->primary.record = request;
        slotRuntime->primary.handler = handler;
    }
}

/* Moves a value down toward 0.4 (pending decrease) or up toward 0.9 by 0.02 steps, then clears the pending flag. */
void x3_speedFactorStepDownUp(f32 *value, s32 *pendingDecrease) {
    if (*pendingDecrease != 0) {
        *value = *value - 0.02f;
        if (*value < 0.4f) {
            *value = 0.4f;
        }
    } else {
        *value = *value + 0.02f;
        if (0.9f < *value) {
            *value = 0.9f;
        }
    }
    *pendingDecrease = 0;
}

/* Moves a value up by 0.02, clamped to 1.0, and clears the pending flag. */
void x3_speedFactorStepUp(f32 *value, s32 *pendingFlag) {
    *value = *value + 0.02f;
    if (1.0f < *value) {
        *value = 1.0f;
    }
    *pendingFlag = 0;
}

/* Steering record 22 (stand): resets the active motion link to the movement request (zero step, speed factor recovering
 * toward 1.0) and copies the slot scale into the request record when the slot has one. */
void x3_npcSteerStand(void) {
    FieldAiWorkBlock *work;
    MoveRequest *request;
    f32 scale;
    f32 zero;
    XenoActor *slot;

    work = x3_fieldAiWorkBlockGet();
    request = x3_fieldAiCurrentRecordGet();
    zero = 0.0f;
    work->activeMotionLink = request;
    request->vec10.vector.x = zero;
    request->vec10.vector.y = zero;
    request->vec10.vector.z = zero;
    slot = work->actorSlot;
    scale = x3_UnduCheck((Vector4 *)&slot->position, 0, slot->collision);
    if (scale != -1000.0f) {
        work->requestRecord->unk_30 = scale;
    }
    x3_speedFactorStepUp(&work->activeMotionLink->vec10.vector.w, &work->binding_AC->followFlag);
}

/* Steering record 23: moves by the step of the record (sin/cos of the slot motion value, or toward the slot position),
 * slides along other characters and keeps on the ground, stores the step scale and speed and steps the speed factor. */
void x3_npcSteerStep(void) {
    FieldAiWorkBlock *state;
    MoveRequest *request;
    XenoActor *slot;
    f32 zero;
    f32 probeScale;
    f32 length;

    state = x3_fieldAiWorkBlockGet();
    state->activeMotionLink = x3_fieldAiCurrentRecordGet();
    zero = 0.0f;
    state->vec30.vector.x = state->vec30.vector.z = state->vec30.vector.w = zero;
    state->vec30.vector.y = zero;
    probeScale = zero;
    x3_floorKindMoveStream(&state->vec30.vector, &state->vec30.vector, state->actorSlot->collision);
    state->vec30.vector.x += state->activeMotionLink->vec10.vector.x;
    state->vec30.vector.z += state->activeMotionLink->vec10.vector.z;
    x3_slideSweepSlotPush(&state->vec30.vector, state, &state->vec30.vector);
    x3_behaviourClampToArea(state);
    if (state->offset.x == probeScale && state->offset.z == probeScale) {
        probeScale = x3_UnduCheck(&state->actorSlot->position, 0, state->actorSlot->collision);
        state->offset.z = zero;
        state->offset.x = zero;
        state->vec30.vector.x = x3_xglSin(state->actorSlot->rotation.y);
        state->vec30.vector.z = x3_xglCos(state->actorSlot->rotation.y);
    } else {
        slot = state->actorSlot;
        state->unk_10 = slot->position;
        probeScale = x3_UnduCheck(&slot->position, &state->offset, slot->collision);
        Vu0SubVectorXYZ12(&state->offset, &state->unk_10, &state->actorSlot->position);
    }
    if (probeScale != -1000.0f) {
        state->requestRecord->unk_30 = probeScale;
    }
    state->offset.y = 0.0f;
    length = x3_MMathCalcLength(&state->offset);
    request = state->activeMotionLink;
    request->vec10.vector.x = request->vec10.vector.y = request->vec10.vector.z = 0.0f;
    request->speed = length;
    x3_speedFactorStepDownUp(&state->activeMotionLink->vec10.vector.w, &state->binding_AC->followFlag);
}

/* Steering record 24: walks along the path of section 0 at the speed of the record (path variant for the steer flags
 * 0x4A00, plain variant otherwise), stores the step scale and steps the speed factor. */
void x3_npcSteerAlongPath(void) {
    FieldAiWorkBlock *state;
    XenoActor *slot;
    f32 zero;
    f32 probeScale;
    f32 length;
    MoveRequest *request;

    state = x3_fieldAiWorkBlockGet();
    state->activeMotionLink = x3_fieldAiCurrentRecordGet();
    if (state->subRecord->flags & 0x800) {
        x3_pathAgentRequestReplan(state->actorRef->channelHandle);
    }
    state->vec30.vector.y = 0;
    if (state->subRecord->flags & 0x4A00) {
        state->vec30.vector.x = 0;
        state->vec30.vector.z = 0;
        state->vec30.vector.w = 0;
        x3_floorKindMoveStream(&state->vec30.vector, &state->vec30.vector, state->actorSlot->collision);
        state->vec30.vector.x += state->activeMotionLink->vec10.vector.x;
        state->vec30.vector.z += state->activeMotionLink->vec10.vector.z;
        x3_slideSweepSlotPush(&state->vec30.vector, state, &state->vec30.vector);
        x3_behaviourClampToArea(state);
        if (state->offset.x == 0.0f && state->offset.z == 0.0f) {
            probeScale = x3_UnduCheck(&state->actorSlot->position, 0, state->actorSlot->collision);
            state->offset.z = 0;
            state->offset.x = 0;
            state->vec30.vector.x = x3_xglSin(state->actorSlot->rotation.y);
            state->vec30.vector.z = x3_xglCos(state->actorSlot->rotation.y);
        } else {
            state->unk_10 = state->actorSlot->position;
            probeScale = x3_UnduCheck(&state->actorSlot->position, &state->offset, state->actorSlot->collision);
            Vu0SubVectorXYZ(&state->offset, &state->unk_10, &state->actorSlot->position);
        }
        if (probeScale != -1000.0f) {
            state->requestRecord->unk_30 = probeScale;
        }
        if (state->subRecord->flags & 0x200) {
            state->activeMotionLink->issuedBits = 1;
        }
    } else {
        probeScale = state->activeMotionLink->unk_30;
        x3_xglVectorScaleXYZ(&state->vec30.vector, &state->subRecord->direction, probeScale);
        state->vec30.vector.w = probeScale;
        x3_floorKindMoveStream(&state->vec30.vector, &state->vec30.vector, state->actorSlot->collision);
        if (x3_fieldAiWarningOn()) {
            state->unk_10 = state->vec30.vector;
        }
        state->vec30.vector.x += state->activeMotionLink->vec10.vector.x;
        state->vec30.vector.z += state->activeMotionLink->vec10.vector.z;
        x3_slideSweepSlotPush(&state->vec30.vector, state, &state->vec30.vector);
        x3_behaviourClampToArea(state);
        if (x3_fieldAiWarningOn()) {
            state->vec30.vector = state->unk_10;
        }
        slot = state->actorSlot;
        state->unk_10 = slot->position;
        probeScale = x3_UnduCheck(&slot->position, &state->offset, slot->collision);
        Vu0SubVectorXYZ(&state->offset, &state->unk_10, &state->actorSlot->position);
        if (probeScale != -1000.0f) {
            state->requestRecord->unk_30 = probeScale;
        }
    }
    state->offset.y = 0.0f;
    length = x3_MMathCalcLength(&state->offset);
    request = state->activeMotionLink;
    zero = 0.0f;
    request->vec10.vector.z = zero;
    request->vec10.vector.y = zero;
    request->vec10.vector.x = zero;
    request->speed = length;
    x3_speedFactorStepDownUp(&state->activeMotionLink->vec10.vector.w, &state->binding_AC->followFlag);
}

/* Steering record 25: as record 24, slowing down between a near and a far distance from the target (ramp over
 * pathAgentGoalDistance), then sweeps and steps the speed factor. */
void x3_npcSteerAlongPathSlowing(void) {
    FieldAiWorkBlock *probeState;
    MoveRequest *linkCommand;
    f32 scale;
    f32 gain;
    f32 span;
    f32 probeScale;
    f32 length;
    f32 zeroValue;

    probeState = x3_fieldAiWorkBlockGet();
    probeState->activeMotionLink = x3_fieldAiCurrentRecordGet();
    scale = 0.0f;
    if (probeState->subRecord->flags & 0x800) {
        x3_pathAgentRequestReplan(probeState->actorRef->channelHandle);
    }
    probeState->vec30.vector.y = scale;
    if (probeState->subRecord->flags & 0xA00) {
        probeState->vec30.vector.x = scale;
        probeState->vec30.vector.z = scale;
        probeState->vec30.vector.w = scale;
        x3_floorKindMoveStream(&probeState->vec30.vector, &probeState->vec30.vector, probeState->actorSlot->collision);
        probeState->vec30.vector.x += probeState->activeMotionLink->vec10.vector.x;
        probeState->vec30.vector.z += probeState->activeMotionLink->vec10.vector.z;
        x3_slideSweepSlotPush(&probeState->vec30.vector, probeState, &probeState->vec30.vector);
        x3_behaviourClampToArea(probeState);
        probeState->unk_10 = probeState->actorSlot->position;
        probeScale =
            x3_UnduCheck(&probeState->actorSlot->position, &probeState->offset, probeState->actorSlot->collision);
        Vu0SubVectorXYZ(&probeState->offset, &probeState->unk_10, &probeState->actorSlot->position);
        if (probeScale != -1000.0f) {
            probeState->requestRecord->unk_30 = probeScale;
        }
        probeState->offset.y = 0.0f;
    } else {
        if (probeState->activeMotionLink->issuedBits == 0) {
            scale = x3_pathAgentGoalDistance(probeState->actorRef->channelHandle);
            if (scale < probeState->activeMotionLink->unk_34) {
                probeState->activeMotionLink->issuedBits = 1;
                scale = 0.0f;
            } else if (scale < probeState->activeMotionLink->unk_38) {
                gain = probeState->activeMotionLink->unk_34 * 0.9f;
                probeState->unk_54 = gain;
                span = probeState->activeMotionLink->unk_38 - gain;
                if (span == 0.0f) {
                    scale = 0.0f;
                } else {
                    scale = probeState->activeMotionLink->unk_30 * (zgs_console_div((scale - gain), span));
                }
            } else {
                scale = probeState->activeMotionLink->unk_30;
            }
        } else if (probeState->activeMotionLink->issuedBits == 1) {
            scale = x3_pathAgentGoalDistance(probeState->actorRef->channelHandle);
            if (probeState->activeMotionLink->unk_38 < scale) {
                probeState->activeMotionLink->issuedBits = 0;
            }
            scale = 0.0f;
        }
        x3_xglVectorScaleXYZ(&probeState->vec30.vector, &probeState->subRecord->direction, scale);
        probeState->vec30.vector.w = scale;
        x3_floorKindMoveStream(&probeState->vec30.vector, &probeState->vec30.vector, probeState->actorSlot->collision);
        probeState->vec30.vector.x += probeState->activeMotionLink->vec10.vector.x;
        probeState->vec30.vector.z += probeState->activeMotionLink->vec10.vector.z;
        x3_slideSweepSlotPush(&probeState->vec30.vector, probeState, &probeState->vec30.vector);
        x3_behaviourClampToArea(probeState);
        probeState->unk_10 = probeState->actorSlot->position;
        probeScale =
            x3_UnduCheck(&probeState->actorSlot->position, &probeState->offset, probeState->actorSlot->collision);
        Vu0SubVectorXYZ(&probeState->offset, &probeState->unk_10, &probeState->actorSlot->position);
        if (probeScale != -1000.0f) {
            probeState->requestRecord->unk_30 = probeScale;
        }
        probeState->offset.y = 0.0f;
    }
    length = x3_MMathCalcLength(&probeState->offset);
    linkCommand = probeState->activeMotionLink;
    zeroValue = 0.0f;
    linkCommand->vec10.vector.x = linkCommand->vec10.vector.y = linkCommand->vec10.vector.z = zeroValue;
    linkCommand->speed = length;
    x3_speedFactorStepDownUp(&probeState->activeMotionLink->vec10.vector.w, &probeState->binding_AC->followFlag);
}

/* Steering record 26: walks straight to the request point: normalizes the vector, scales and sweeps the step, checks
 * the stop radius of the own body and of the target, and updates the speed and the step counter. */
void x3_npcSteerStraightToPoint(void) {
    FieldAiWorkBlock *probeMotion;
    MoveRequest *request;
    XenoActor *slot;
    XenoActor *probeSlot;
    MoveRequest *link;
    f32 probeScale;
    f32 length;
    f32 zeroValue;

    probeMotion = x3_fieldAiWorkBlockGet();
    request = x3_fieldAiCurrentRecordGet();
    probeMotion->unk_50 = request->unk_30;
    probeMotion->activeMotionLink = request;
    probeMotion->unk_54 = probeMotion->actorSlot->radius * 0.5f;
    steerNormaliseXZ(&probeMotion->direction, (const Vector4 *)&request->unk_20, &probeMotion->actorSlot->position);
    probeMotion->vec30.vector.y = 0.0f;
    x3_xglVectorScaleXYZ(&probeMotion->vec30.vector, &probeMotion->direction, probeMotion->unk_50);
    probeMotion->vec30.vector.w = probeMotion->unk_50;
    x3_floorKindMoveStream(&probeMotion->vec30.vector, &probeMotion->vec30.vector, probeMotion->actorSlot->collision);
    probeMotion->vec30.vector.x += probeMotion->activeMotionLink->vec10.vector.x;
    probeMotion->vec30.vector.z += probeMotion->activeMotionLink->vec10.vector.z;
    x3_slideSweepSlotPush(&probeMotion->vec30.vector, probeMotion, &probeMotion->vec30.vector);
    x3_behaviourClampToArea(probeMotion);
    slot = probeMotion->actorSlot;
    probeMotion->unk_10 = slot->position;
    probeScale = x3_UnduCheck(&slot->position, &probeMotion->offset, slot->collision);
    probeSlot = probeMotion->actorSlot;
    Vu0SubVectorXYZ12(&probeMotion->offset, &probeMotion->unk_10, &probeSlot->position);
    if (probeScale != -1000.0f) {
        probeMotion->requestRecord->unk_30 = probeScale;
    }
    if (!(probeMotion->unk_54 * probeMotion->unk_54 < probeMotion->direction.w) ||
        probeSlot->collision[0].hitEdge != 0) {
        probeMotion->activeMotionLink->issuedBits = 1;
    } else if (probeMotion->binding_AC->followFlag == 1000) {
        if (!x3_isOutsideRadiusXZ(&probeMotion->targetActor->position,
                                  (const Vector4 *)&probeMotion->activeMotionLink->unk_20,
                                  probeMotion->targetActor->radius)) {
            probeMotion->activeMotionLink->issuedBits = 1;
        }
    } else if (probeMotion->binding_AC->followFlag != 0) {
        if (!x3_isOutsideRadiusXZ(
                &x3_slotBindingActor(x3_slotBindingFetch(probeMotion->binding_AC->followFlag - 1))->position,
                (const Vector4 *)&probeMotion->activeMotionLink->unk_20, probeMotion->targetActor->radius)) {
            probeMotion->activeMotionLink->issuedBits = 1;
        }
    }
    probeMotion->offset.y = 0.0f;
    length = x3_MMathCalcLength(&probeMotion->offset);
    link = probeMotion->activeMotionLink;
    zeroValue = 0.0f;
    link->vec10.vector.x = link->vec10.vector.y = link->vec10.vector.z = zeroValue;
    link->speed = length;
    x3_speedFactorStepDownUp(&probeMotion->activeMotionLink->vec10.vector.w, &probeMotion->binding_AC->followFlag);
}

/* Steering record 27: steers to the target of the record: the vector sequence normalizes (target - position) into the
 * direction, the step scale is stored, and the record is marked done when the actor is close to the target. */
void x3_npcSteerToTarget(void) {
    FieldAiWorkBlock *state;
    MoveRequest *request;
    f32 length;
    f32 probeScale;

    state = x3_fieldAiWorkBlockGet();
    state->activeMotionLink = x3_fieldAiCurrentRecordGet();
    state->unk_50 = state->activeMotionLink->unk_30;
    request = state->activeMotionLink;
    steerNormaliseXZ(&state->direction, (const Vector4 *)&request->unk_20, &state->actorSlot->position);
    state->vec30.vector.y = 0;
    x3_xglVectorScaleXYZ(&state->vec30.vector, &state->direction, state->unk_50);
    state->vec30.vector.w = state->unk_50;
    x3_floorKindMoveStream(&state->vec30.vector, &state->vec30.vector, state->actorSlot->collision);
    probeScale = x3_UnduCheck(&state->actorSlot->position, &state->vec30.vector, state->actorSlot->collision);
    if (probeScale != -1000.0f) {
        state->requestRecord->unk_30 = probeScale;
    }
    if (!(state->unk_50 * state->unk_50 < state->direction.w) || state->actorSlot->collision[0].hitEdge != 0) {
        state->activeMotionLink->issuedBits = 1;
    }
    state->vec30.vector.y = 0;
    length = x3_MMathCalcLength(&state->vec30.vector);
    request = state->activeMotionLink;
    request->vec10.vector.x = request->vec10.vector.y = request->vec10.vector.z = 0.0f;
    request->speed = length;
    x3_speedFactorStepDownUp(&state->activeMotionLink->vec10.vector.w, &state->binding_AC->followFlag);
}

/* The movement request of steering record 28: the centre, the radii and the angle of the ellipse. */
typedef struct EllipseRequest {
    u8 unk_00[0x10];
    f32 unk_10;
    f32 unk_14;
    f32 unk_18;
    f32 unk_1C;
    f32 unk_20;
    f32 unk_24;
    f32 unk_28;
    f32 unk_2C;
    f32 unk_30;
    f32 unk_34;
    s32 unk_38;
    f32 unk_3C;
} EllipseRequest;

/* Steering record 28: walks round the arc of the move request: turns the direction to the target by the request angle,
 * places it on the arc around the slot, steps the position by the request increments and stores the step scale. */
void x3_npcSteerAroundEllipse(void) {
    FieldAiWorkBlock *work;
    EllipseRequest *request;
    f32 angle;
    f32 cosValue;
    f32 sinValue;
    f32 length;
    f32 zero;
    EllipseRequest *moveRequest;

    work = x3_fieldAiWorkBlockGet();
    request = (EllipseRequest *)x3_fieldAiCurrentRecordGet();
    work->unk_50 = request->unk_30;
    work->unk_54 = 0.0f;
    work->offset.x = request->unk_20;
    work->offset.z = request->unk_24;
    work->unk_94 = request;
    Vu0SubVectorXYZ12(&work->unk_10, &work->actorSlot->position, &work->offset);
    x3_xglMatrixStackUnit();
    x3_xglMatrixStackRotY(-((EllipseRequest *)work->unk_94)->unk_34);
    x3_xglMatrixStackMulVector(&work->unk_10, &work->unk_10);
    work->unk_10.x = work->unk_10.x * ((EllipseRequest *)work->unk_94)->unk_2C;
    angle = atan2f(work->unk_10.z, work->unk_10.x);
    work->unk_50 = angle;
    if (((EllipseRequest *)work->unk_94)->unk_38 == 0) {
        work->unk_50 = work->unk_50 + 0.1f;
    } else {
        work->unk_50 = work->unk_50 - 0.1f;
    }
    cosValue = x3_xglCos(work->unk_50);
    work->offset.x = ((EllipseRequest *)work->unk_94)->unk_28 * cosValue;
    sinValue = x3_xglSin(work->unk_50);
    work->offset.z = ((EllipseRequest *)work->unk_94)->unk_2C * ((EllipseRequest *)work->unk_94)->unk_28 * sinValue;
    work->offset.y = 0;
    x3_xglMatrixStackUnit();
    x3_xglMatrixStackRotY(((EllipseRequest *)work->unk_94)->unk_34);
    x3_xglMatrixStackMulVector(&work->offset, &work->offset);
    work->offset.x = work->offset.x + ((EllipseRequest *)work->unk_94)->unk_20;
    work->offset.z = work->offset.z + ((EllipseRequest *)work->unk_94)->unk_24;
    steerNormaliseXZ(&work->direction, &work->offset, &work->actorSlot->position);
    work->vec30.vector.y = 0.0f;
    x3_xglVectorScaleXYZ(&work->vec30.vector, &work->direction, ((EllipseRequest *)work->unk_94)->unk_30);
    work->vec30.vector.w = ((EllipseRequest *)work->unk_94)->unk_30;
    x3_floorKindMoveStream(&work->vec30.vector, &work->vec30.vector, work->actorSlot->collision);
    work->vec30.vector.x = work->vec30.vector.x + ((EllipseRequest *)work->unk_94)->unk_10;
    work->vec30.vector.z = work->vec30.vector.z + ((EllipseRequest *)work->unk_94)->unk_18;
    x3_slideSweepSlotPush(&work->vec30.vector, work, &work->vec30.vector);
    x3_behaviourClampToArea(work);
    angle = x3_UnduCheck(&work->actorSlot->position, &work->vec30.vector, work->actorSlot->collision);
    if (angle != -1000.0f) {
        work->requestRecord->unk_30 = angle;
    }
    work->vec30.vector.y = 0.0f;
    length = x3_MMathCalcLength(&work->vec30.vector);
    moveRequest = (EllipseRequest *)work->unk_94;
    zero = 0.0f;
    moveRequest->unk_18 = zero;
    moveRequest->unk_14 = zero;
    moveRequest->unk_10 = zero;
    moveRequest->unk_3C = length;
    x3_speedFactorStepDownUp(&((EllipseRequest *)work->unk_94)->unk_1C, &work->binding_AC->followFlag);
}

/* The sight and hearing request of record 18. */
typedef struct SenseRequest {
    u8 unk_00[0xE];
    u16 issuedBits;
    f32 facingAngle;
    f32 radius;
    f32 limit;
} SenseRequest;

/* Sight and hearing check (section 5, record 18): inside the request radius and facing angle (and the model flags allow
 * it) the request issuedBits is set to 1, and cleared when the actor model disagrees with the key model. */
void x3_npcSenseCheck(void) {
    FieldAiWorkBlock *work;
    struct RgDispModel *keyModel;
    struct RgDispModel *actorModel;
    SenseRequest *sense;
    f32 distance;

    work = x3_fieldAiWorkBlockGet();
    keyModel = x3_RgDispModelFindByKey(0);
    if (x3_cheat_enemies_ignore() && work != 0 && work->actorRef != 0 &&
        (work->actorRef->bindingBits & 0x02000000) != 0) {
        work->request = x3_fieldAiCurrentRecordGet();
        sense = (SenseRequest *)work->request;
        if (sense != 0) {
            sense->issuedBits = 0;
        }
        return;
    }
    if (x3_warningOffFramesGet() != 0) {
        return;
    }
    work->request = x3_fieldAiCurrentRecordGet();
    sense = (SenseRequest *)work->request;
    sense->issuedBits = 0;
    if (work->actorSlot->position.y > work->targetActor->position.y + work->targetActor->extents.y) {
        return;
    }
    if (work->actorSlot->position.y + work->actorSlot->extents.y < work->targetActor->position.y) {
        return;
    }
    work->deltaX = work->targetActor->position.x - work->actorSlot->position.x;
    work->deltaZ = work->targetActor->position.z - work->actorSlot->position.z;
    work->distance = work->deltaX * work->deltaX + work->deltaZ * work->deltaZ;
    if (work->distance <= sense->radius * sense->radius) {
        distance = zgs_console_sqrt(work->distance);
        work->distance = zgs_console_div(1.0f, distance);
        work->offset.x = work->deltaX * work->distance;
        work->offset.z = work->deltaZ * work->distance;
        work->unk_10.x = x3_xglSin(work->actorSlot->rotation.y);
        work->unk_10.z = x3_xglCos(work->actorSlot->rotation.y);
        if (x3_xzDotWithinLimit((XzPoint *)&work->unk_10, (XzPoint *)&work->offset,
                                x3_xglCos(sense->facingAngle) + 1.0f)) {
            if (x3_walkMeshSegmentClear(&work->targetActor->position, &work->actorSlot->position,
                                        work->targetActor->collision, &work->actorSlot->collision[0].record)) {
                sense->issuedBits = 1;
            }
        }
    }
    /* B35: the console reads the flags of a missing key model (the player's) from low memory */
    if (keyModel == 0) {
        return;
    }
    if (work->actorRef->bindingBits & 0x2000000) {
        if (work->distance <= sense->limit) {
            if (keyModel->modelFlags & 0x8000) {
                sense->issuedBits = 1;
            }
        }
    }
    if (sense->issuedBits == 0) {
        return;
    }
    actorModel = x3_RgDispModelFindByActor(work->actorSlot);
    if (actorModel != 0) {
        if (keyModel->modelFlags & 0x100) {
            if (!(actorModel->modelFlags & 0x100)) {
                sense->issuedBits = 0;
            }
        } else if (actorModel->modelFlags & 0x100) {
            sense->issuedBits = 0;
        }
    }
}

/* Head target record 11: looks at the point of the request record unless the actorRef flag 0x02000000 (kind 4
 * character) is set. */
void x3_npcHeadLookAtPoint(void) {
    FieldAiWorkBlock *work;
    MoveRequest *request;

    work = x3_fieldAiWorkBlockGet();
    request = x3_fieldAiCurrentRecordGet();
    work->request = request;
    if (!(work->actorRef->bindingBits & 0x02000000)) {
        x3_XenoActorSetFocusTarget(work->actorSlot, &request->vec10.vector);
    }
}

/* Head target record 12: looks at the head of the slot named by the request mode (1000 = the player) and then points
 * the focus target at the actor. */
void x3_npcHeadLookAtSlot(void) {
    FieldAiWorkBlock *runtime;
    MoveRequest *command;
    s32 mode;

    runtime = x3_fieldAiWorkBlockGet();
    command = x3_fieldAiCurrentRecordGet();
    runtime->request = command;
    mode = *(s32 *)&command->vec10;
    runtime->unk_64 = mode;
    if (mode == 1000) {
        XenoActor *source = runtime->targetActor;
        runtime->offset = source->position;
        runtime->offset.y = runtime->offset.y + source->extents.y;
    } else {
        XenoActor *first;
        XenoActor *second;
        first = x3_slotBindingActor(x3_slotBindingFetch(mode));
        runtime->offset = first->position;
        second = x3_slotBindingActor(x3_slotBindingFetch(runtime->unk_64));
        runtime->offset.y = runtime->offset.y + second->extents.y;
    }
    if (runtime->actorRef->bindingBits & 0x2000000) {
        return;
    }
    x3_XenoActorSetFocusTarget(runtime->actorSlot, &runtime->offset);
}

/* Turning record 13: turns toward the direction of the step at a rate taken from the magnitude of the request float
 * (computed in double), through angleTurnTowardHeading. */
void x3_npcTurnWithSpeed(void) {
    FieldAiWorkBlock *runtime;
    MoveRequest *command;
    double requestValue;
    f32 smoothedValue;

    runtime = x3_fieldAiWorkBlockGet();
    command = x3_fieldAiCurrentRecordGet();
    runtime->request = command;
    requestValue = (double)command->vec10.vector.x;
    if (requestValue < 0.0) {
        requestValue = ZGS_DOUBLE(0.0 - requestValue);
    }
    runtime->stepRate = ZGS_DOUBLE_TO_FLOAT(requestValue);
    smoothedValue = x3_angleTurnTowardHeading(runtime->vec30.vector.x, runtime->vec30.vector.z,
                                              runtime->actorSlot->rotation.y, runtime->stepRate);
    runtime->actorSlot->rotation.y = smoothedValue;
}

/* The turn request of record 15: the rate and the slot to face. */
typedef struct ActorRequest {
    u8 unk_00[0x10];
    f32 stepRate;
    s32 targetId;
} ActorRequest;

/* Turning record 15: offset = target position - actor position, the target being the player when targetId is 1000, else
 * the slot bound to targetId, then turns the actor motionValue toward offset at stepRate. */
void x3_npcTurnTowardSlot(void) {
    FieldAiWorkBlock *work;
    ActorRequest *actorRequest;
    XenoActor *targetSlot;
    XenoActor *actorSlot;
    s32 targetId;

    work = x3_fieldAiWorkBlockGet();
    actorRequest = (ActorRequest *)x3_fieldAiCurrentRecordGet();
    work->request = actorRequest;
    work->stepRate = actorRequest->stepRate;
    targetId = actorRequest->targetId;
    work->unk_64 = targetId;
    if (targetId == 1000) {
        targetSlot = work->targetActor;
    } else {
        targetSlot = x3_slotBindingActor(x3_slotBindingFetch(targetId));
    }
    actorSlot = work->actorSlot;
    Vu0SubVectorXYZ(&work->offset, &targetSlot->position, &actorSlot->position);
    work->actorSlot->rotation.y =
        x3_angleTurnTowardHeading(work->offset.x, work->offset.z, actorSlot->rotation.y, work->stepRate);
}

/* Turning record 14: turns toward the step direction at three times the link speed, clamped to [0.15, 0.35] radian per
 * frame, no turn below link speed 0.0001. */
void x3_npcTurnThreeTimesSpeed(void) {
    FieldAiWorkBlock *work;
    MoveRequest *actorLink;
    f32 linkSpeed;
    f32 maxSpeed;
    f32 minSpeed;
    f32 outputRate;
    f32 scaled;
    f32 clamped;

    work = x3_fieldAiWorkBlockGet();
    outputRate = 0.0001f;
    minSpeed = 0.15f;
    actorLink = (MoveRequest *)work->binding_AC->savedValues[0].record;
    maxSpeed = 0.35f;
    linkSpeed = actorLink->speed;
    work->activeMotionLink = actorLink;
    work->stepRate = linkSpeed;
    if (!(linkSpeed < outputRate)) {
        scaled = linkSpeed * 3.0f;
        work->stepRate = scaled;
        if (maxSpeed <= scaled) {
            work->stepRate = maxSpeed;
        }
        clamped = work->stepRate;
        if (clamped <= minSpeed) {
            work->stepRate = minSpeed;
            clamped = minSpeed;
        }
        work->actorSlot->rotation.y =
            x3_angleTurnTowardHeading(work->vec30.vector.x, work->vec30.vector.z, work->actorSlot->rotation.y, clamped);
    }
}

/* Turning record 16: eases the motion value with the link speed: below 0.0001 it first calls npcTurnTowardSlot (turn
 * toward the slot or the player), then steps the value by three times the rate. */
void x3_npcTurnTowardTarget(void) {
    FieldAiWorkBlock *work;
    MoveRequest *motionLink;
    f32 linkSpeed;

    work = x3_fieldAiWorkBlockGet();
    motionLink = (MoveRequest *)work->binding_AC->savedValues[0].record;
    linkSpeed = motionLink->speed;
    work->activeMotionLink = motionLink;
    work->stepRate = linkSpeed;
    if (linkSpeed < 0.0001f) {
        x3_npcTurnTowardSlot();
    }
    work->stepRate = work->stepRate * 3.0f;
    work->actorSlot->rotation.y = x3_angleTurnTowardHeading(work->vec30.vector.x, work->vec30.vector.z,
                                                            work->actorSlot->rotation.y, work->stepRate);
}

/* The record of turning record 17: the angle to reach and the step. */
typedef struct ActorParams {
    u8 unk_00[0x10];
    f32 unk_10;
    f32 unk_14;
} ActorParams;

/* Turning record 17: stores the motion parameters of the actor binding in the work block and steps the facing angle
 * toward a fixed angle. */
void x3_npcTurnToFixedAngle(void) {
    FieldAiWorkBlock *work;
    ActorParams *actorParams;
    XenoActor *actorSlot;

    work = x3_fieldAiWorkBlockGet();
    actorSlot = work->actorSlot;
    actorParams = (ActorParams *)work->binding_AC->savedValues[2].record;
    work->request = actorParams;
    /* The call of the console had the actor as a first argument that the function does not read. */
    work->actorSlot->rotation.y =
        x3_angleStepTowardTarget(actorParams->unk_10, actorSlot->rotation.y, actorParams->unk_14);
}

/* The record of a slot section with its counters. */
typedef struct SlotRecord {
    u8 unk_00[0xE];
    u16 pendingFlag;
    u16 slotOffset;
    u16 used;
    u16 limit;
} SlotRecord;

/* The motion table entry n of the section 2 record of the slot (its bytes from +0x18). */
static inline u8 motionEntryByte(const u8 *section2, s32 entryNumber) {
    return section2[0x18 + entryNumber];
}

/* Sets the one motion of an actor: the blend length of the motion, capped at 10. */
static void motionPlay(FieldAiWorkBlock *runtime, s32 entryIndex) {
    s32 level;

    runtime->unk_64 = entryIndex;
    level = x3_actorMotionLength(runtime->actorSlot, entryIndex);
    runtime->unk_54 = (f32)level;
    if (10.0f < runtime->unk_54) {
        runtime->unk_54 = 10.0f;
    }
    x3_XenoActorSetMotion(runtime->actorSlot, runtime->unk_54, runtime->unk_64);
}

/* Motion record 19: samples the speed, sets the display-model flag 0x10000 unless the speed is at or below 0.002, and
 * picks one of three motion table entries (byte 24, 25 or 26 of the section) as the motion, with a blend of its length
 * (actorMotionLength), capped at 10. */
void x3_npcMotionBySpeed(void) {
    FieldAiWorkBlock *runtime;
    struct RgDispModel *actorModel;

    runtime = x3_fieldAiWorkBlockGet();
    actorModel = x3_RgDispModelFindByActor(runtime->actorSlot);
    runtime->activeMotionLink = (MoveRequest *)runtime->binding_AC->savedValues[0].record;
    runtime->linkValue = runtime->activeMotionLink->speed;
    if (runtime->actorRef->bindingBits & 0x4000000) {
        runtime->unk_50 = 0.2f;
    } else {
        runtime->unk_50 = 0.06f;
    }
    if (runtime->linkValue <= 0.002f) {
        if (actorModel != 0) {
            actorModel->stateBits = actorModel->stateBits & ~0x10000;
        }
        motionPlay(runtime, motionEntryByte(runtime->section2, 0));
    } else if (runtime->linkValue <= runtime->unk_50) {
        if (actorModel != 0) {
            actorModel->stateBits = actorModel->stateBits | 0x10000;
        }
        motionPlay(runtime, motionEntryByte(runtime->section2, 1));
    } else {
        if (actorModel != 0) {
            actorModel->stateBits = actorModel->stateBits | 0x10000;
        }
        motionPlay(runtime, motionEntryByte(runtime->section2, 2));
    }
}

/* Motion record 20: plays one motion table entry (byte 24 at the record offset, blend capped at 10) for a number of
 * frames: below the limit it sets the u16 at +14, otherwise it raises the limit at +20. */
void x3_npcMotionForFrames(void) {
    FieldAiWorkBlock *runtime;
    SlotRecord *slot;
    SlotRecord *afterSlot;
    u8 *entry;
    u16 used;
    u16 limit;

    runtime = x3_fieldAiWorkBlockGet();
    slot = (SlotRecord *)runtime->section2;
    entry = (u8 *)slot + slot->slotOffset;
    motionPlay(runtime, entry[24]);
    afterSlot = (SlotRecord *)runtime->section2;
    used = afterSlot->used;
    limit = afterSlot->limit;
    if (used < limit) {
        afterSlot->pendingFlag = 1;
    } else {
        afterSlot->limit = limit + 1;
    }
}

/* Motion record 21: as record 20, but the entry is chosen between bytes 24, 25 and 26 by speed while it counts, the
 * record counters are updated as in npcMotionForFrames. */
void x3_npcMotionForFramesBySpeed(void) {
    FieldAiWorkBlock *runtime;
    SlotRecord *slot;
    SlotRecord *afterSlot;
    u8 *entry;
    struct RgDispModel *actorModel;
    u16 used;
    u16 limit;

    runtime = x3_fieldAiWorkBlockGet();
    actorModel = x3_RgDispModelFindByActor(runtime->actorSlot);
    slot = (SlotRecord *)runtime->section2;
    entry = (u8 *)slot + slot->slotOffset;
    runtime->unk_64 = entry[24];
    runtime->linkValue = runtime->activeMotionLink->speed;
    if (runtime->actorRef->bindingBits & 0x4000000) {
        runtime->unk_50 = 0.2f;
    } else {
        runtime->unk_50 = 0.06f;
    }
    if (runtime->linkValue <= 0.002f) {
        if (actorModel != 0) {
            actorModel->stateBits = actorModel->stateBits & ~0x10000;
        }
        entry = (u8 *)slot + runtime->unk_64;
        motionPlay(runtime, entry[24]);
    } else if (runtime->linkValue <= runtime->unk_50) {
        if (actorModel != 0) {
            actorModel->stateBits = actorModel->stateBits | 0x10000;
        }
        motionPlay(runtime, motionEntryByte(runtime->section2, 1));
    } else {
        if (actorModel != 0) {
            actorModel->stateBits = actorModel->stateBits | 0x10000;
        }
        motionPlay(runtime, motionEntryByte(runtime->section2, 2));
    }
    afterSlot = (SlotRecord *)runtime->section2;
    limit = afterSlot->limit;
    used = afterSlot->used;
    if (used < limit) {
        afterSlot->pendingFlag = 1;
    } else {
        afterSlot->limit = limit + 1;
    }
}

/* The reaction rules of a slot (section 6). */
typedef struct SlotProximity {
    u8 unk_00[0x10];
    f32 thresholdSquared;
    s32 action;
    s16 counters[10];
    u8 slotNumbers[5];
    u8 count;
} SlotProximity;

/* Reaction rules (section 6, record 29): for each rule slot of the record (slot 0 is the actor own slot) closer than
 * the threshold: action 1 moves the actor above that slot and sets its focus, action 2 arms the reaction-rule handler
 * npcReactionRuleUpdate (the character watches that slot). The first hit returns. */
void x3_npcReactionRuleCheck(void) {
    FieldAiWorkBlock *work;
    SlotProximity *proximity;
    XenoActor *sourceSlot;
    s32 count;
    s32 i;
    s32 slotNumber;

    work = x3_fieldAiWorkBlockGet();
    proximity = (SlotProximity *)x3_slotSectionGet(work->slotNumber, 0, 6);
    if (proximity->action == 0) {
        return;
    }
    count = proximity->count;
    for (i = 0; i < count; i++) {
        slotNumber = proximity->slotNumbers[i];
        proximity->counters[i] = 0;
        if (slotNumber == 0) {
            sourceSlot = work->targetActor;
        } else {
            sourceSlot = x3_slotBindingActor(x3_slotBindingFetch(slotNumber));
        }
        if (x3_MMathCalcDistSquared(&sourceSlot->position, &work->actorSlot->position) < proximity->thresholdSquared) {
            switch (proximity->action) {
            case 1:
                work->offset = sourceSlot->position;
                work->offset.y += sourceSlot->extents.y;
                if (!(work->actorRef->bindingBits & 0x2000000)) {
                    x3_XenoActorSetFocusTarget(work->actorSlot, &work->offset);
                }
                break;
            case 2: x3_slotArmReactionHandler(work->slotNumber); break;
            }
            return;
        }
    }
}

/* gFieldAiWork is the control block of the field AI. */
FieldAi x3_gFieldAiWork[1];
u16 x3_gStreamChannelHalfwords[725];
u32 x3_gStreamSectionBuffer[15893];
u8 x3_gStreamPadBytes[6];
static u8 sStreamCodeBytes[7];
static u8 sStreamLookupBytes[161];
static u16 sStreamLookupHalfwords[163];
static unsigned char sStreamBlockBytes[1464];
static unsigned char sStreamWorkBuffer[2496];
