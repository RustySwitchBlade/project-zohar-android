#include "common.h"
#include "ov01/mons_slot_run.h"
#include "ov01/unit_side_table.h"
#include "main/xenoActor.h"
#include "ov01/unit_cmd.h"
#include "ov01/mons_slot.h"
#include "ov01/data_file_load.h"

#include "shared.h"

/* Entries of monsActiveSlots, the table of record pointers that monsSlotInsert fills. */
#define MONS_ACTIVE_SLOT_COUNT 2
/*
 * Two-entry table of MonsSlot records and its count
 *. monsSlotInsert fills a free entry and bumps the
 * count, monsSlotRemove clears one and drops the count.
 */
static struct MonsSlot *monsActiveSlots[MONS_ACTIVE_SLOT_COUNT];
static int monsActiveCount;

struct MonsSlot *x2_monsSlotNew(void);
void x2_monsSlotEmptyUpdate(void);
int x2_monsSlotInsert(struct MonsSlot *record);
int x2_monsSlotRemove(struct MonsSlot *slot);

/*
 * monsSlotReset: empties the two-entry table and
 * sets its count to 0. Called by ov01SceneInit.
 */
void x2_monsSlotReset(void) {
    memset(monsActiveSlots, 0, MONS_ACTIVE_SLOT_COUNT * sizeof(struct MonsSlot *));
    monsActiveCount = 0;
}

/*
 * monsSlotCreate: makes a new MonsSlot with
 * monsSlotNew and inserts it with monsSlotInsert. Returns the record, or 0
 * when monsSlotNew fails. Callers: ov01StreamOpen, ov01StepOpenHandles.
 */
struct MonsSlot *x2_monsSlotCreate(void) {
    struct MonsSlot *slot;

    slot = x2_monsSlotNew();
    if (slot != 0) {
        x2_monsSlotInsert(slot);
    }
    return slot;
}

/*
 * monsSlotNew: allocates a MonsSlot with the empty
 * callback monsSlotEmptyUpdate, creates an actor with XenoActorAlloc and stores it
 * at +0x90, then hides it (bit 0x4 of +0xBC) and puts it at the origin.
 */
struct MonsSlot *x2_monsSlotNew(void) {
    struct XenoActor *actor;
    struct MonsSlot *slot;
    unsigned int stateFlags;

    slot = x2_monsSlotClaim();
    if (slot == 0) {
        return 0;
    }
    slot->callback = x2_monsSlotEmptyUpdate;
    slot->draw = 0;
    slot->initWord0C = 0;
    actor = x2_XenoActorAlloc();
    slot->actor = actor;
    stateFlags = actor->drawFlags;
    actor->position.x = actor->position.y = actor->position.z = 0.0F;
    actor->drawFlags = stateFlags | ACTOR_STATE_HIDDEN;
    return slot;
}

/*
 * monsSlotRelease: releases the actor (XenoActorRelease),
 * removes the record from the table (monsSlotRemove) and calls monsSlotRecordRelease
 * first. Called by eventPairEnd.
 */
void x2_monsSlotRelease(struct MonsSlot *slot) {
    x2_monsSlotRecordRelease(slot);
    x2_XenoActorRelease(slot->actor);
    x2_monsSlotRemove(slot);
}

/*
 * monsSlotCopyParams: gives the record's actor the buffers of the model and texture files of
 * the stream's first map. Returns 1, or 0 when either argument is null. Caller: ov01StepBindAndShow
 * (scene_load.c).
 */
int x2_monsSlotCopyParams(struct MonsSlot *slot, struct DataStreamEntry *stream) {
    struct XenoActor *actor;

    if (slot == 0 || stream == 0) {
        return 0;
    }
    actor = slot->actor;
    actor->rsrc[XAct_Rsrc_MDL] = stream->maps[0].pxy.buffer;
    actor->rsrc[XAct_Rsrc_TEX] = stream->maps[0].txy.buffer;
    return 1;
}

void x2_monsSlotEmptyUpdate(void) {}

/*
 * monsActiveSlotsGet: hands back the two-entry table
 * and returns its length, 2. Callers: flowSpecProc, unitTransformBegin,
 * scenarioMtd, eventPairBegin, eventPairEnd, unitBodySetFog.
 */
int x2_monsActiveSlotsGet(struct MonsSlot ***table) {
    *table = monsActiveSlots;
    return MONS_ACTIVE_SLOT_COUNT;
}

/*
 * monsSlotInsert: stores the record in the first
 * free entry of the table and increments the count. Returns 1 when stored,
 * 0 when the table is full.
 */
int x2_monsSlotInsert(struct MonsSlot *record) {
    int entry;

    for (entry = 0; entry < MONS_ACTIVE_SLOT_COUNT; entry++) {
        if (monsActiveSlots[entry] == 0) {
            monsActiveSlots[entry] = record;
            monsActiveCount++;
            return 1;
        }
    }
    return 0;
}

/*
 * monsSlotRemove: clears the entry that holds the
 * record and decrements the count. Returns 1 when found, 0 otherwise.
 */
int x2_monsSlotRemove(struct MonsSlot *slot) {
    int entry;

    for (entry = 0; entry < MONS_ACTIVE_SLOT_COUNT; entry++) {
        if (monsActiveSlots[entry] == slot) {
            monsActiveSlots[entry] = 0;
            monsActiveCount--;
            return 1;
        }
    }
    return 0;
}
