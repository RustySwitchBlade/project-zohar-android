#include "common.h"
#include "shared.h"
#include "main/runtime_enepc.h"
#include "main/runtime_uwamono_door.h"
#include "main/runtime.h"
#include "ov01/sb_vm.h"
#include "ov01/sb_natives.h"
#include "main/get_ladder.h"
#include "main/game_camera.h"
#include "main/uwamono_objx.h"
#include "main/init_uwamono_sys.h"
#include "main/sef.h"
#include "main/srs_file.h"
#include "main/uwamono_record.h"

/* Bytes per uwamonoSlotTable entry and per uwamonoRecords record. */

/* Record motion kind (+0x5C0): 1 moves between two points, anything else rotates. */
enum { UWAMONO_MOTION_MOVE = 1 };


/* The two doublewords of a vector the original copies with ld/sd. */
#define UWAMONO_WORDS(vector) (((DoublewordVector4 *)&(vector))->words)

int x2_uwamonoSetDoorAll(SbThread *thread) {
    short suppliedCount = 0;
    int recordIndex;
    int shortKey;
    int argIndex;
    float motionDelta[3];
    float scaledValue;
    UwamonoRecord *record;
    UwamonoRecord *linkedRecord;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 13) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    shortKey = x2_vmArgGet(thread, 1);
    recordIndex = x2_uwamonoFindIndexByShortKey(shortKey);
    if (recordIndex == -1) {
        return 1;
    }
    record = &x2_uwamonoRecords[recordIndex];
    if (record->partnerLink != -1) {
        linkedRecord = &x2_uwamonoRecords[record->partnerLink];
    } else {
        linkedRecord = record;
    }

    for (argIndex = 1; argIndex < 13; argIndex++) {
        if (x2_vmArgTagIsZero(thread, argIndex) == 0) {
            suppliedCount++;
        }
    }
    if (suppliedCount == 2) {
        if (x2_vmArgTagIsZero(thread, 3) == 0) {
            int doorState = x2_vmArgGet(thread, 3);

            linkedRecord->timer = doorState;
            record->timer = doorState;
            return 1;
        }
        if (x2_vmArgTagIsZero(thread, 12) == 0) {
            int openerKind = x2_vmArgGet(thread, 12);

            linkedRecord->openerKind = openerKind;
            record->openerKind = openerKind;
            return 1;
        }
    }

    {
        int motionKind;

        if (x2_vmArgTagIsZero(thread, 2) != 0) {
            motionKind = (unsigned char)record->motionKind;
        } else {
            motionKind = x2_vmArgGet(thread, 2);
        }
        record->motionKind = motionKind;
    }
    {
        int doorState;

        if (x2_vmArgTagIsZero(thread, 3) != 0) {
            doorState = (unsigned short)record->timer;
        } else {
            doorState = x2_vmArgGet(thread, 3);
        }
        linkedRecord->timer = doorState;
        record->timer = doorState;
    }

    if (x2_vmArgTagIsZero(thread, 8) != 0) {
        scaledValue = record->openDistance;
    } else {
        scaledValue = (float)x2_vmArgGet(thread, 8) / 100.0f;
    }
    linkedRecord->openDistance = scaledValue;
    record->openDistance = scaledValue;

    if (x2_vmArgTagIsZero(thread, 9) != 0) {
        scaledValue = record->extent.y;
    } else {
        scaledValue = (float)x2_vmArgGet(thread, 9) / 100.0f;
    }
    record->extent.y = scaledValue;

    {
        float extent;

        if (x2_vmArgTagIsZero(thread, 10) != 0) {
            extent = record->extent.x;
        } else {
            extent = (float)x2_vmArgGet(thread, 10) / 100.0f * 0.5f;
        }
        record->extent.x = extent;
    }

    if (x2_vmArgTagIsZero(thread, 11) != 0) {
        scaledValue = record->swingLength;
    } else {
        scaledValue = (float)x2_vmArgGet(thread, 11) / 100.0f;
    }
    record->swingLength = scaledValue;

    {
        int openerKind;

        if (x2_vmArgTagIsZero(thread, 12) != 0) {
            openerKind = (unsigned char)record->openerKind;
        } else {
            openerKind = x2_vmArgGet(thread, 12);
        }
        linkedRecord->openerKind = openerKind;
        record->openerKind = openerKind;
    }
    {
        int value624;

        if (x2_vmArgTagIsZero(thread, 13) != 0) {
            value624 = record->moveSound;
        } else {
            value624 = x2_vmArgGet(thread, 13);
        }
        linkedRecord->moveSound = value624;
        record->moveSound = value624;
    }

    if (x2_vmArgTagIsZero(thread, 5) != 0 && x2_vmArgTagIsZero(thread, 6) != 0 && x2_vmArgTagIsZero(thread, 7) != 0) {
        float rotationY = record->rotation.y;
        float halfPi = 1.5707964f;
        double sine = sinf(rotationY + halfPi);
        double cosine;
        double reach = record->swingLength;

        if (reach < 0.0) {
            reach = -reach;
        }
        motionDelta[0] = ZGS_DOUBLE_TO_FLOAT(sine * reach);
        motionDelta[1] = 0.0f;
        cosine = cosf(record->rotation.y + halfPi);
        reach = record->swingLength;
        if (reach < 0.0) {
            reach = -reach;
        }
        motionDelta[2] = ZGS_DOUBLE_TO_FLOAT(cosine * reach);
    } else {
        motionDelta[0] = (float)x2_vmArgGet(thread, 5) / 100.0f;
        motionDelta[1] = (float)x2_vmArgGet(thread, 6) / 100.0f;
        motionDelta[2] = (float)x2_vmArgGet(thread, 7) / 100.0f;
    }

    record->openState = 1;
    record->moveTicks = -1;
    if (record->timer == 0 && record->partnerLink != -1) {
        x2_uwamonoRecords[record->partnerLink].timer = 0;
    }

    if (record->motionKind == UWAMONO_MOTION_MOVE) {
        record->closedPosition.vector.x = record->position.x;
        record->closedPosition.vector.y = record->position.y;
        record->closedPosition.vector.z = record->position.z;
        record->openPosition.vector.x = record->position.x + motionDelta[0];
        record->openPosition.vector.y = record->position.y + motionDelta[1];
        record->openPosition.vector.z = record->position.z + motionDelta[2];
        x2_uwamonoClearMoveResetWord(recordIndex);
        x2_uwamonoAddMoveStep(recordIndex, 20.0f, 1.0f);
        x2_uwamonoAddMoveStep(recordIndex, 5.0f, 0.5f);
        x2_uwamonoAddMoveStep(recordIndex, 55.0f, 5.0f);
        x2_uwamonoAddMoveStep(recordIndex, 5.0f, 3.0f);
        x2_uwamonoAddMoveStep(recordIndex, 5.0f, 2.0f);
        x2_uwamonoAddMoveStep(recordIndex, 5.0f, 1.0f);
        x2_uwamonoAddMoveStep(recordIndex, 5.0f, 0.5f);
    } else {
        u64 copyWord;

        record->closedRotation.x = record->rotation.x;
        record->closedRotation.y = record->rotation.y;
        record->closedRotation.z = record->rotation.z;
        /* Both move points start at the position, copied as doublewords. Two
           statements are no-ops kept for the original store order: the low word
           is read back from the first copy (the index is always 0) and the high
           word is stored back to the position between the last two stores. */
        copyWord = UWAMONO_WORDS(record->position)[0];
        UWAMONO_WORDS(record->openPosition)[0] = copyWord;
        copyWord = UWAMONO_WORDS(record->openPosition)[(recordIndex & 0xFF) >> 8];
        UWAMONO_WORDS(record->closedPosition)[0] = copyWord;
        UWAMONO_WORDS(record->openPosition)[1] = UWAMONO_WORDS(record->position)[1];
        UWAMONO_WORDS(record->closedPosition)[1] = UWAMONO_WORDS(record->openPosition)[1];
        record->openRotation.x = record->rotation.x + (motionDelta[0] + motionDelta[0]);
        record->openRotation.y = record->rotation.y + (motionDelta[1] + motionDelta[1]);
        UWAMONO_WORDS(record->position)[1] = UWAMONO_WORDS(record->openPosition)[1];
        record->openRotation.z = record->rotation.z + (motionDelta[2] + motionDelta[2]);
        x2_uwamonoClearRotateResetWord(recordIndex);
        x2_uwamonoAddRotateStep(recordIndex, 20.0f, 1.0f);
        x2_uwamonoAddRotateStep(recordIndex, 5.0f, 0.5f);
        x2_uwamonoAddRotateStep(recordIndex, 55.0f, 5.0f);
        x2_uwamonoAddRotateStep(recordIndex, 5.0f, 3.0f);
        x2_uwamonoAddRotateStep(recordIndex, 5.0f, 2.0f);
        x2_uwamonoAddRotateStep(recordIndex, 5.0f, 1.0f);
        x2_uwamonoAddRotateStep(recordIndex, 5.0f, 0.5f);
    }
    return 1;
}

int x2_uwamonoSetKowaremonoAll(SbThread *thread) {
    int recordIndex;
    int shortKey;
    int value;
    float scale;
    int effectKey;
    int enemyLink;
    int itemLink;
    UwamonoRecord *record;

    if (x2_VM_PLUGIN_CNT_GET(thread) < 9) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    shortKey = x2_vmArgGet(thread, 1);
    recordIndex = x2_uwamonoFindIndexByShortKey(shortKey);
    if (recordIndex == -1) {
        return 1;
    }
    {
        record = &x2_uwamonoRecords[recordIndex];
        if (x2_vmArgTagIsZero(thread, 2) != 0) {
            value = (unsigned char)record->searchMode;
        } else {
            value = x2_vmArgGet(thread, 2);
        }
        record->searchMode = value;
        if (x2_vmArgGetHigh(thread, 3) == 3) {
            if (x2_vmArgTagIsZero(thread, 3) != 0) {
                effectKey = record->effectId;
            } else {
                effectKey = x2_srsEffectNameToID(x2_vmKeyedEntryGet(thread, x2_vmArgGet(thread, 3)));
            }
            record->effectId = effectKey;
        } else {
            if (x2_vmArgTagIsZero(thread, 3) != 0) {
                effectKey = record->effectId;
            } else {
                effectKey = x2_vmArgGet(thread, 3);
            }
            record->effectId = effectKey;
        }
        x2_sefStartEffectKeyDefault(0, record->effectId);
        if (x2_vmArgTagIsZero(thread, 4) != 0) {
            value = record->searchFlag;
        } else {
            value = x2_vmArgGet(thread, 4);
        }
        record->searchFlag = value;
        if (x2_vmArgTagIsZero(thread, 5) != 0) {
            enemyLink = record->enemyLink;
        } else {
            enemyLink = x2_uwamonoFindIndexByShortKey(x2_vmArgGet(thread, 5));
        }
        record->enemyLink = enemyLink;
        if (x2_vmArgTagIsZero(thread, 6) != 0) {
            itemLink = record->itemLink;
        } else {
            itemLink = x2_uwamonoFindIndexByShortKey(x2_vmArgGet(thread, 6));
        }
        record->itemLink = itemLink;
        if (x2_vmArgTagIsZero(thread, 7) != 0) {
            value = record->level;
        } else {
            value = x2_vmArgGet(thread, 7);
        }
        record->level = value;
        if (x2_vmArgTagIsZero(thread, 8) != 0) {
            value = record->triggerSound;
        } else {
            value = x2_vmArgGet(thread, 8);
        }
        record->triggerSound = value;
        if (x2_vmArgTagIsZero(thread, 9) != 0) {
            scale = record->focusOffset.x;
        } else {
            scale = (float)x2_vmArgGet(thread, 9) / 100.0f;
        }
        record->focusOffset.x = scale;
        if (x2_vmArgTagIsZero(thread, 10) != 0) {
            scale = record->focusOffset.y;
        } else {
            scale = (float)x2_vmArgGet(thread, 10) / 100.0f;
        }
        record->focusOffset.y = scale;
        if (x2_vmArgTagIsZero(thread, 11) != 0) {
            scale = record->focusOffset.z;
        } else {
            scale = (float)x2_vmArgGet(thread, 11) / 100.0f;
        }
        record->focusOffset.z = scale;
        if (x2_vmArgTagIsZero(thread, 12) == 0) {
            record->cellMask = 0;
            record->cellMask |= (x2_vmArgGet(thread, 12) & 1);
            record->cellMask |= (((x2_vmArgGet(thread, 12) / 10) & 1) * 2);
            record->cellMask |= (((x2_vmArgGet(thread, 12) / 100) & 1) * 4);
            record->cellMask |= (((x2_vmArgGet(thread, 12) / 1000) & 1) * 8);
            record->cellMask |= (((x2_vmArgGet(thread, 12) / 10000) & 1) * 0x10);
            record->cellMask |= (((x2_vmArgGet(thread, 12) / 100000) & 1) << 5);
            record->cellMask |= (((x2_vmArgGet(thread, 12) / 1000000) & 1) << 6);
            record->cellMask |= (((x2_vmArgGet(thread, 12) / 10000000) & 1) << 7);
        }
        /* Structured if/else folds the itemLink argument of the pair move to -1; the original reloads it, so the jump
         * stays. */
        while (record->itemLink != -1) {
            x2_uwamonoRecords[record->itemLink].flags &= ~2;
            x2_uwamonoRecords[record->itemLink].flags |= 0x02000000;
            goto linkBDone;
        }
        if ((record->kind == MAP_KIND_MODEL) && ((unsigned int)(record->type - 4) < 3U)) {
            /* The original also passed record->itemLink, which uwamonoStartPairMove does not take. */
            x2_uwamonoStartPairMove(recordIndex, 3, 1);
        }
    linkBDone:
        if (record->enemyLink != -1) {
            x2_uwamonoRecords[record->enemyLink].flags &= ~2;
            x2_uwamonoRecords[record->enemyLink].flags |= 0x02000000;
        }
        return 1;
    }
}

/*
 * Dispatches script argument 2 of this id to one of three helpers after the
 * index lookup on argument 1. Returns 1 when the call was handled.
 */
int x2_uwamonoSendSignal(SbThread *thread) {
    int recordIndex;
    int signalId;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 2) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    recordIndex = x2_uwamonoFindIndexByShortKey(x2_vmArgGet(thread, 1));
    signalId = x2_vmArgGet(thread, 2);
    recordIndex = recordIndex | ((signalId & 0xFF) >> 8);
    if (recordIndex != -1) {
        if ((unsigned int)signalId < 8) {
            switch (signalId) {
            case 0:
            case 1:
            case 2: x2_uwamonoSetPairMode(recordIndex, signalId); break;
            case 3:
            case 4:
            case 5: break;
            /* For 6 and 7 the original also passed signalId, which neither function takes. */
            case 6: x2_uwamonoTriggerRecord(recordIndex); break;
            case 7: x2_uwamonoMoveSelection(1); break;
            }
        }
        return 1;
    }
    return 0;
}

/* In uwamonoSetCollisionSize and setCollisionScale the extent.y/z/w words of a record are addressed as byte offsets
 * from uwamonoRecords: the field-address forms (&uwamonoRecords[i].extent.y) schedule the address arithmetic
 * differently. */
typedef union WordUnion {
    float f;
    int i;
} WordUnion;

int x2_uwamonoSetCollisionSize(SbThread *thread) {
    int recordIndex;
    int shortKey;
    int again;

    if (x2_VM_PLUGIN_CNT_GET(thread) == 4) {
        goto start;
    }
    x2_sbSlotJumpRequest(thread, 2);
    return 0;
    /* Tried without the jumps: the plain if + do/for-while(again) forms compile to the same body but reorg then fills
     * the delay slot of the count test differently (beq instead of beql with the li a1,1 copied from the target) and
     * the arg setup order of the first vmArgGet changes; entering the loop by jump keeps `start:` a block of its own,
     * so these two jumps stay. */
    for (;;) {
    start:
        shortKey = x2_vmArgGet(thread, 1);
    retry:
        again = 0;
        recordIndex = x2_uwamonoFindIndexByShortKey(shortKey);
        if (recordIndex == -1) {
            return 1;
        }
        {
            /* The form's size of the record. */
        float *scaleRecord = &x2_uwamonoRecords[recordIndex].extent.x;
            float scaleValue;

            if (x2_vmArgTagIsZero(thread, 2) != 0) {
                scaleValue = *scaleRecord;
            } else {
                float factor = (float)x2_vmArgGet(thread, 2);

                scaleValue = factor / 100.0f * 0.5f;
            }
            *scaleRecord = scaleValue;
        }
        {
            float *extentY = &x2_uwamonoRecords[recordIndex].extent.y;
            float value;

            if (x2_vmArgTagIsZero(thread, 3) != 0) {
                value = *extentY;
            } else {
                value = (float)x2_vmArgGet(thread, 3) / 100.0f;
            }
            *extentY = value;
        }
        {
            float *extentZ = &x2_uwamonoRecords[recordIndex].extent.z;
            float value;

            if (x2_vmArgTagIsZero(thread, 4) != 0) {
                value = *extentZ;
            } else {
                float factor = (float)x2_vmArgGet(thread, 4);

                value = factor / 100.0f * 0.5f;
            }
            *extentZ = value;
        }
        {
            WordUnion *word = (WordUnion *)&x2_uwamonoRecords[recordIndex].extent.w;
            UwamonoRecord *record = &x2_uwamonoRecords[recordIndex];
            struct XenoActor *actorBody;

            word->f = 1.0f;
            actorBody = x2_uwamonoRecords[recordIndex].body.actor;
            if (actorBody != 0) {
                actorBody->radius = x2_uwamonoRecords[recordIndex].extent.x;
                actorBody->height = record->extent.y;
            }
        }
        if (again) {
            goto retry;
        }
        return 1;
    }
}

int x2_setCollisionScale(SbThread *thread) {
    int recordIndex;
    UwamonoRecord *records;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 4) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    records = x2_uwamonoRecords;
    recordIndex = x2_uwamonoFindIndexByShortKey(x2_vmArgGet(thread, 1));
    if (recordIndex == -1) {
        return 1;
    }
    {
        /* The form's size of the record. */
        float *scaleRecord = &x2_uwamonoRecords[recordIndex].extent.x;
        float value;

        if (x2_vmArgTagIsZero(thread, 2) != 0) {
            value = *scaleRecord;
        } else {
            float factor = (float)x2_vmArgGet(thread, 2);

            value = *scaleRecord * factor / 100.0f;
        }
        *scaleRecord = value;
    }
    {
        float *extentY = &x2_uwamonoRecords[recordIndex].extent.y;
        float value;

        if (x2_vmArgTagIsZero(thread, 3) != 0) {
            value = *extentY;
        } else {
            value = *extentY * (float)x2_vmArgGet(thread, 3) / 100.0f;
        }
        *extentY = value;
    }
    {
        float *extentZ = &x2_uwamonoRecords[recordIndex].extent.z;
        float value;

        if (x2_vmArgTagIsZero(thread, 4) != 0) {
            value = *extentZ;
        } else {
            value = *extentZ * (float)x2_vmArgGet(thread, 4) / 100.0f;
        }
        *extentZ = value;
    }
    {
        struct XenoActor *actorBody;

        records = &x2_uwamonoRecords[recordIndex];
        records->extent.w = 1.0f;
        do {
            actorBody = x2_uwamonoRecords[recordIndex].body.actor;
            if (actorBody != 0) {
                actorBody->radius = x2_uwamonoRecords[recordIndex].extent.x;
            }
        } while (0);
    }
    return 1;
}

extern SbNativeMethod x2_uwamonoNativeTable[];
extern char x2_uwamonoModuleName[];

/* Registers the uwamono native table uwamonoNativeTable with the module name uwamonoModuleName. */
void x2_uwamonoRegisterNatives(void) {
    x2_sbNativeOwnerAdd(x2_uwamonoModuleName, x2_uwamonoNativeTable);
}

char x2_uwamonoModuleName[8] = "uwamono";

/* .data of this file (0x3E6FF0): the uwamono script natives. */

/* Native table of the uwamono module. */
SbNativeMethod x2_uwamonoNativeTable[6] = {
    {"setDoorAll", x2_uwamonoSetDoorAll},        {"setKowaremonoAll", x2_uwamonoSetKowaremonoAll},
    {"SendSignal", x2_uwamonoSendSignal},        {"setCollisionSize", x2_uwamonoSetCollisionSize},
    {"setCollisionScale", x2_setCollisionScale}, {0, 0}};
