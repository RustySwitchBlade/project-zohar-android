#include "common.h"
#include "ov01/ov01_slot.h"
#include "ov01/obj_slot.h"
#include <stddef.h>

/* Entries in the two-entry callback slot table. */
#define OV01_CALLBACK_SLOT_COUNT 2

typedef struct CallbackSlot CallbackSlot;

typedef void (*SlotCallback)(CallbackSlot *slot);

/*
 * One entry of the two-entry table at ov01CallbackSlotTable (0x60 bytes on 32-bit PS2; widened on
 * 64-bit to hold struct SaveStack whose cells hold 64-bit function pointers). Bit 0x1 of flags
 * is the claim bit (ov01SlotClaim). update runs while flags & 2 is clear and
 * is called from the update sweep ov01CallbackSlotsRunUpdate; draw runs while flags & 4 is
 * clear. ov01CallbackSlotsRunDraw (draw sweep) has no caller inside this overlay.
 */
struct CallbackSlot {
    int flags;
    SlotCallback update;
    SlotCallback draw;
    unsigned char unmodeled_0C[sizeof(struct SaveStack) - offsetof(struct SaveStack, cells)];
};

_Static_assert(sizeof(struct SaveStack) <= sizeof(CallbackSlot),
               "CallbackSlot must be large enough to hold struct SaveStack");
_Static_assert(offsetof(struct SaveStack, step) == offsetof(CallbackSlot, update),
               "SaveStack.step must align with CallbackSlot.update");
_Static_assert(offsetof(struct SaveStack, draw) == offsetof(CallbackSlot, draw),
               "SaveStack.draw must align with CallbackSlot.draw");

static CallbackSlot ov01CallbackSlotTable[OV01_CALLBACK_SLOT_COUNT];

void x2_ov01SlotClear(void *slot) {
    CallbackSlot *callback = slot;

    callback->flags = 0;
    callback->update = 0;
    callback->draw = 0;
}

/* Claims a slot whose claim bit is clear: sets flags to 1 and returns 1. */
int x2_ov01SlotClaim(int *flags) {
    if (!(*flags & OV01_SLOT_CLAIM)) {
        *flags = OV01_SLOT_CLAIM;
        return 1;
    }
    return 0;
}

/* Releases one slot: clears the claim bit and both callbacks. Same body as ov01SlotClear. */
void x2_ov01SlotRelease(void *slot) {
    CallbackSlot *callback = (CallbackSlot *)slot;

    callback->flags = 0;
    callback->update = 0;
    callback->draw = 0;
}

/* Returns nonzero while the claim bit 0x1 of *flags is set. */
int x2_ov01SlotInUse(int *flags) {
    if ((*flags & OV01_SLOT_CLAIM) != 0) {
        return 1;
    }
    return 0;
}

void x2_ov01CallbackSlotsClear(void) {
    int i;

    for (i = 0; i < OV01_CALLBACK_SLOT_COUNT; i++) {
        x2_ov01SlotClear(&ov01CallbackSlotTable[i]);
    }
}

/* Update sweep over the two-entry table: runs each slot's update unless flags & 2. */
void x2_ov01CallbackSlotsRunUpdate(void) {
    SlotCallback update;
    int i;

    for (i = 0; i < OV01_CALLBACK_SLOT_COUNT; i++) {
        update = ov01CallbackSlotTable[i].update;
        if (update != 0 && !(ov01CallbackSlotTable[i].flags & OV01_SLOT_SKIP_UPDATE)) {
            update(&ov01CallbackSlotTable[i]);
        }
    }
}

/* Draw sweep over the two-entry table: runs each slot's draw unless flags & 4. */
void x2_ov01CallbackSlotsRunDraw(void) {
    SlotCallback draw;
    int i;

    for (i = 0; i < OV01_CALLBACK_SLOT_COUNT; i++) {
        draw = ov01CallbackSlotTable[i].draw;
        if (draw != 0 && !(ov01CallbackSlotTable[i].flags & OV01_SLOT_SKIP_DRAW)) {
            draw(&ov01CallbackSlotTable[i]);
        }
    }
}

/* Claims the first free slot of the table: returns it, or 0 when both slots are claimed. */
void *x2_ov01CallbackSlotClaim(void) {
    int i;

    for (i = 0; i < OV01_CALLBACK_SLOT_COUNT; i++) {
        if (x2_ov01SlotClaim(&ov01CallbackSlotTable[i].flags)) {
            return &ov01CallbackSlotTable[i];
        }
    }
    return 0;
}

void x2_ov01CallbackSlotRelease(void *slot) {
    x2_ov01SlotRelease(slot);
}
